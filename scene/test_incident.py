"""Ruptura em pacote com mais de uma casa e abertura de ocorrências salvas."""
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import architecture
import bake
import district
import editing
import house
import incident
import neighborhood
import occurrence
import occurrence_editing
import project
import scans
import studio
import test_creature
import test_demolition
import test_legacy_fixture

ROOT = Path(__file__).resolve().parent
ENGINE = ROOT.parent


def _probe_binary(root):
    return test_creature.compile_probe(root / 'probe-build', test_demolition.PROBE_SOURCES, ('-iquote', ENGINE / 'src'))


def _materials():
    return test_demolition._materials()


def _impact_in_plan(plan, point, pd=5, radius=.46):
    x, y, z = point
    for entity in plan.building.entities.values():
        if entity.kind not in ('floor', 'wall'):
            continue
        c = entity.components
        height = y - 3 * c['floor']
        if entity.kind == 'floor':
            if not -c['thickness'] <= height <= 0:
                continue
            normal = 1
        else:
            normal = 2 if c['a'][1] == c['b'][1] else 0
        for box in entity.boxes:
            if entity.kind == 'wall' and not box.get('wallCore'):
                continue
            cx, cy, cz = box['center']
            sx, sy, sz = box['size']
            if (cx - sx / 2 - 1e-6 <= x <= cx + sx / 2 + 1e-6 and
                    cy - sy / 2 - 1e-6 <= y <= cy + sy / 2 + 1e-6 and
                    cz - sz / 2 - 1e-6 <= z <= cz + sz / 2 + 1e-6):
                return entity.id
    return None


def setUpModule():
    test_legacy_fixture.use()


class _Impact:
    def __init__(self, x, y, z, pd=5, centimeters=46, creature=0):
        self.x, self.y, self.z = float(x), float(y), float(z)
        self.pd, self.centimeters, self.creature = int(pd), int(centimeters), int(creature)


class _ProbeStructure:
    def __init__(self, client, est_path):
        self.client = client
        res = client.load(est_path)
        assert res['ok'], res.get('error')

    def rebuild(self, impacts, applied=0):
        res = self.client.rebuild(impacts, applied)
        assert res['ok'], res.get('error')
        event = {
            'fragments': res['fragments'],
        }
        if res['inert']:
            event['inert'] = res['inert']
        payload = []
        if res['changed']:
            event.update(
                hidden=res['hidden'],
                removed=res['removed'],
                bodies=res['bodies'],
                layers=res['layers'],
                broken_panes=res['broken_panes'],
            )
            payload = [res['slabs'], res['flights'], res['vertices'], res['indices']]
        return event, payload


class DistrictRuptureTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = TemporaryDirectory()
        cls.root = Path(cls.temp.name)
        cls.probe = _probe_binary(cls.root)
        cls.doc = editing.Document(project.DISTRICT, neighborhood=True)
        cls.plans, cls.layout = neighborhood.houses(cls.doc, 'B')
        materials = sorted({box['material'] for plan in cls.plans.values() for box in plan.boxes})
        cls.index = dict(layers=['procedural: ' + name for name in materials])
        cls.est = cls.root / 'district.estrutura'
        cls.est.write_text(json.dumps(bake.structure_data(cls.plans, cls.index['layers'], _materials())), encoding='utf-8')
        cls.points = {key: next(_Impact(*box['center']) for entity in plan.building.entities.values()
                                if entity.kind == 'wall' for box in entity.boxes
                                if box.get('wallCore') and _impact_in_plan(plan, box['center']))
                      for key, plan in cls.plans.items()}

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def rebuild(self, structure, houses, applied=0):
        return structure.rebuild([self.points[key] for key in houses], applied)

    def structure(self):
        client = test_demolition.ProbeClient(self.probe)
        self.addCleanup(client.close)
        return _ProbeStructure(client, self.est)

    def test_primary_house_leads_the_package(self):
        self.assertEqual(list(self.plans)[:2], ['B', 'A'])
        self.assertNotEqual(self.layout, neighborhood.houses(self.doc, 'A')[1])

    def test_each_house_keeps_its_own_damage(self):
        first = self.structure()
        only_a = self.rebuild(first, 'A')[0]
        only_b = self.rebuild(self.structure(), 'B')[0]
        both = self.rebuild(first, 'AB', 1)[0]
        self.assertTrue(only_a['hidden'] and only_b['hidden'])
        # Lotes e corpos de B vêm antes dos de A no pacote.
        self.assertLess(max(only_b['hidden']), min(only_a['hidden']))
        self.assertLess(max(only_b['removed']), min(only_a['removed']))
        for field in ('hidden', 'removed'):
            self.assertEqual(sorted(both[field]), sorted(only_a[field] + only_b[field]))
        # O segundo impacto só solta peças da casa atingida.
        self.assertEqual(both['fragments'], only_b['fragments'])

    def test_reload_restores_both_houses(self):
        played = self.structure()
        self.rebuild(played, 'A')
        live, geometry = self.rebuild(played, 'AB', 1)
        saved, restored = self.rebuild(self.structure(), 'AB', 2)
        self.assertEqual(restored, geometry)
        self.assertEqual(saved['fragments'], [])
        for field in ('hidden', 'removed', 'bodies', 'layers', 'broken_panes'):
            self.assertEqual(saved[field], live[field])


class CreatureBreachTest(unittest.TestCase):
    """Golpes de criatura no mesmo histórico dos tiros."""

    @classmethod
    def setUpClass(cls):
        cls.temp = TemporaryDirectory()
        cls.root = Path(cls.temp.name)
        cls.probe = _probe_binary(cls.root)
        plan = house.load(project.PLAN)
        cls.plans = {plan.building.id: plan}
        materials = sorted({box['material'] for box in plan.boxes})
        cls.index = dict(layers=['procedural: ' + name for name in materials])
        cls.est = cls.root / 'main.estrutura'
        cls.est.write_text(json.dumps(bake.structure_data(cls.plans, cls.index['layers'], _materials())), encoding='utf-8')
        cls.spots = {}
        for entity in plan.building.entities.values():
            if entity.kind != 'wall':
                continue
            for box in entity.boxes:
                if box.get('wallCore') and min(box['size'][1], max(box['size'][0], box['size'][2])) > 1.5:
                    cls.spots.setdefault(entity.components['damage']['core'], []).append(tuple(box['center']))

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def structure(self):
        client = test_demolition.ProbeClient(self.probe)
        self.addCleanup(client.close)
        return _ProbeStructure(client, self.est)

    def blow(self, core='wood', spot=0, pd=5, centimeters=70):
        return _Impact(*self.spots[core][spot], pd, centimeters, 1)

    def shot(self, core='wood', spot=0):
        return _Impact(*self.spots[core][spot])

    def ask(self, structure, impacts, applied=0):
        return structure.rebuild(impacts, applied)

    def test_each_level_follows_the_material(self):
        def opened(core, pd):
            structure, blow = self.structure(), self.blow(core, pd=pd)
            event, payload = self.ask(structure, [blow])
            if not payload:
                self.assertEqual(event['inert'], [0])
                return 'nada'
            plan = next(iter(self.plans.values()))
            wall = plan.building.entities[_impact_in_plan(plan, (blow.x, blow.y, blow.z))].components
            normal = 2 if wall['a'][1] == wall['b'][1] else 0
            point = (blow.x, blow.y, blow.z)
            left = any(all(abs(point[i] - box[i]) < box[i + 3] / 2 + (wall['thickness'] if i == normal else 0) for i in range(3))
                       for box in event['bodies'])
            return 'marca' if left else 'vao'
        self.assertEqual([opened('wood', pd) for pd in range(1, 6)], ['marca'] + ['vao'] * 4)
        self.assertEqual([opened('concrete', pd) for pd in range(1, 6)], ['nada', 'marca', 'marca', 'vao', 'vao'])

    def test_a_useless_blow_leaves_no_history(self):
        played, clean = self.structure(), self.structure()
        self.ask(played, [self.shot()])
        useless = self.blow('concrete', pd=1)
        event, payload = self.ask(played, [self.shot(), useless], 1)
        self.assertEqual((event, payload), (dict(fragments=[], inert=[1]), []))
        # Junto de um golpe que rompe, sai só o inútil; o seguinte continua do ponto certo.
        event, payload = self.ask(played, [self.shot(), useless, self.blow(spot=1)], 1)
        self.assertEqual(event.pop('inert'), [1])
        self.ask(clean, [self.shot()])
        self.assertEqual((event, payload), self.ask(clean, [self.shot(), self.blow(spot=1)], 1))
        after = [self.shot(), self.blow(spot=1), self.shot(spot=2)]
        self.assertEqual(self.ask(played, after, 2), self.ask(clean, after, 2))

    def test_reload_rebuilds_shots_and_blows_in_order(self):
        impacts = [self.shot(), self.blow(spot=1, pd=2), self.shot(spot=2), self.blow('concrete', pd=4, centimeters=95)]
        played, pieces = self.structure(), []
        for count in range(1, len(impacts) + 1):
            live, geometry = self.ask(played, impacts[:count], count - 1)
            pieces += live['fragments']
        restored, again = self.ask(self.structure(), impacts)
        self.assertEqual(again, geometry)
        self.assertEqual(restored, live | dict(fragments=pieces))

    def test_blows_never_take_the_debris_of_the_shots_to_come(self):
        spots = [(core, i) for core, items in self.spots.items() for i in range(len(items))]
        structure, impacts, boxes, refused = self.structure(), [], 0, 0
        for core, spot in spots * 2:
            event, payload = self.ask(structure, [*impacts, self.blow(core, spot, centimeters=150)], len(impacts))
            if payload:
                impacts.append(self.blow(core, spot, centimeters=150))
                boxes += sum(len(piece['boxes']) for piece in event['fragments'])
            else:
                refused += 1
        self.assertGreater(refused, 0)
        self.assertLessEqual(boxes, 1024 - 12 * 64)
        event, payload = self.ask(structure, [*impacts, self.shot()], len(impacts))
        self.assertNotIn('inert', event)
        self.assertTrue(payload)


class LaunchTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = root = Path(temp.name).resolve()
        (root / 'projeto.json').write_text(json.dumps(dict(nome='Prova', planta='plan.json', bairro='district.json')))
        self.enterContext(mock.patch.dict(os.environ, UMBRA_PROJECT=str(root)))
        project.SCENES.mkdir()
        self.scene = project.SCENES / 'district.json'
        self.scene.write_text(json.dumps(dict(format=district.FORMAT, buildings=[
            dict(id='lote', position=[0, 0, 0], size=[18, 10, 18], classification='scenery')])))
        library = root / 'luz'
        library.touch()
        self.enterContext(mock.patch.object(occurrence, 'LIBRARY', library))
        manifest = occurrence_editing.template(())
        manifest.update(id='prova', titulo='Prova', local=dict(bairro=self.scene.name, casa=None, revisao=''))
        manifest['contrato'].update(contratante='A', cliente='B', endereco='C', pedido='Vá ao bairro.')
        manifest['vestigios'] = [dict(id='marca', titulo='Marca', nota='Recente.', posicao=[0, 1, 2], alcance=1.6)]
        manifest['abertura']['frente'] = [0, 0, 2]  # A aprovação do pacote não normaliza a autoria.
        self.manifest = occurrence._manifest_path('prova')
        self.manifest.parent.mkdir()
        self.manifest.write_text(json.dumps(manifest))
        project.BUILD.mkdir()
        for name in incident.SHARED_PACKAGES:
            (project.BUILD / name).write_bytes(b'pacote compartilhado')
        self.bake = self.enterContext(mock.patch.object(neighborhood, 'build', side_effect=self.generate))
        self.exec = self.enterContext(mock.patch.object(incident.os, 'execvpe'))
        self.windows_exec = self.enterContext(mock.patch.object(incident.subprocess, 'call'))

    def run_case(self, *arguments):
        with mock.patch('sys.argv', ['incident.py', '--ocorrencia', 'prova', *map(str, arguments)]):
            return incident.main()

    @staticmethod
    def generate(doc, impacts, package, library, *, primary):
        _, layout = neighborhood.houses(doc, primary)
        package.write_bytes(bake.MAGIC.ljust(bake.HEADER.size, b'\0'))
        package.with_suffix('.edit.json').write_text(json.dumps(dict(layout=layout)))
        for suffix in ('.studio', '.estrutura', '.report.json', '.sectors'):
            package.with_suffix(suffix).write_bytes(suffix.encode())

    def change_scene(self):
        data = house.read_json(self.scene)
        data['buildings'][0]['position'][0] += 1
        self.scene.write_text(json.dumps(data))
        return self.scene

    def no_exec(self):
        self.exec.assert_not_called()
        self.windows_exec.assert_not_called()

    def test_ready_package_is_reused_and_launcher_keeps_its_arguments(self):
        self.run_case()
        self.bake.reset_mock()
        self.exec.reset_mock()
        self.windows_exec.reset_mock()
        resolved = occurrence.resolve('prova')
        rescue = self.root / 'resgate'
        fd, writer = os.pipe()
        try:
            self.run_case('--validation', '--weather', 'storm', '--dlss', 'quality', '--raios',
                          '--sim-fps', 60, '--resgate', rescue, '--headless', '--live-fd', fd)
        finally:
            os.close(fd)
            os.close(writer)
        self.bake.assert_not_called()
        command = [str(incident.BUILD / incident.ENGINE_EXE), '--packages', str(project.BUILD),
                   '--ocorrencia', str(self.manifest), '--package', str(resolved['package']),
                   '--weather', 'storm', '--dlss', 'quality', '--raios', '--validation', '--headless',
                   '--resgate', str(rescue), '--sim-fps', '60', '--live-fd', str(fd)]
        if incident.WINDOWS:
            command[-2:-2] = ['--dados', str(rescue / 'dados')]
            self.windows_exec.assert_called_once()
            self.assertEqual(self.windows_exec.call_args.args, (command,))
            env = self.windows_exec.call_args.kwargs['env']
        else:
            self.exec.assert_called_once()
            executable, args, env = self.exec.call_args.args
            self.assertEqual((executable, args), (command[0], command))
        self.assertEqual(env['XDG_DATA_HOME'], str(rescue / 'dados'))
        self.assertEqual(env['UMBRA_PROJECT'], str(self.root))

    def test_prepares_missing_structure_incomplete_index_and_new_scene_revision(self):
        original = house.read_json(self.manifest)
        self.run_case()
        resolved = occurrence.resolve('prova')
        for damage in (lambda: resolved['structure'].unlink(),
                       lambda: resolved['index'].write_text('{}'), self.change_scene):
            with self.subTest(damage=damage):
                self.bake.reset_mock()
                damage()
                self.run_case()
                self.bake.assert_called_once()
                self.assertTrue(resolved['structure'].is_file())
                self.assertTrue(resolved['package'].with_suffix('.sectors').is_file())
                latest = house.read_json(self.manifest)
                self.assertEqual(latest['local']['revisao'],
                                 studio.package_revision(editing.Document(self.scene, neighborhood=True)))
                original['local']['revisao'] = latest['local']['revisao']
                self.assertEqual(latest, original)

    def test_bake_failure_does_not_open_or_mark_ready(self):
        self.bake.side_effect = ValueError('Falhou a geração da estrutura.')
        with self.assertRaisesRegex(SystemExit, 'Falhou a geração da estrutura'):
            self.run_case()
        self.no_exec()
        self.assertEqual(house.read_json(self.manifest)['local']['revisao'], '')

    def test_edits_during_bake_are_not_overwritten_and_never_open(self):
        original = house.read_json(self.manifest)

        def edit_manifest():
            authored = house.read_json(self.manifest)
            authored['contrato']['pedido'] = 'Autoria concorrente'
            occurrence_editing.Desk(self.root).update('prova', authored,
                                                       occurrence_editing.token(occurrence.load('prova')))
            return self.manifest

        for edit, cause in ((edit_manifest, 'ocorrência mudou'), (self.change_scene, 'cena mudou')):
            with self.subTest(cause=cause):
                persisted = {}

                def build_then_edit(*args, **kwargs):
                    self.generate(*args, **kwargs)
                    path = edit()
                    persisted[path] = path.read_bytes()

                self.bake.side_effect = build_then_edit
                with self.assertRaisesRegex(SystemExit, cause):
                    self.run_case()
                self.no_exec()
                for path, data in persisted.items():
                    self.assertEqual(path.read_bytes(), data)
                self.assertEqual(house.read_json(self.manifest)['local']['revisao'], '')
                self.assertFalse(occurrence.resolve('prova')['package'].exists())
                self.manifest.write_text(json.dumps(original))

    def test_prepared_only_does_not_rebuild_if_authoring_or_package_changed(self):
        report = self.root / 'jogar.json'
        result = occurrence.resolve('prova')

        def change_title():
            data = house.read_json(self.manifest)
            data['titulo'] = 'Título salvo depois da verificação'
            self.manifest.write_text(json.dumps(data))

        for damage, cause in ((change_title, 'ocorrência ou a cena mudou'),
                              (lambda: result['structure'].write_bytes(b'outro pacote'), 'pacote mudou'),
                              (self.change_scene, 'cena mudou'),
                              (lambda: (project.BUILD / 'audio.pack').unlink(), 'audio.pack')):
            with self.subTest(cause=cause):
                authored = occurrence_editing.token(occurrence.load('prova'))
                self.run_case('--prepare-only', report, '--expected-token', authored)
                self.no_exec()
                self.assertEqual(house.read_json(report)['phase'], 'ready')
                self.bake.reset_mock()
                damage()
                with self.assertRaisesRegex(SystemExit, cause):
                    self.run_case('--prepared-only', report)
                self.no_exec()
                self.bake.assert_not_called()


if __name__ == '__main__':
    unittest.main()
