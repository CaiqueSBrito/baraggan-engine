"""Ruptura em um pacote com mais de uma casa jogável."""
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import architecture
import bake
import editing
import house
import incident
import neighborhood
import occurrence
import project
import scans
import test_creature
import test_demolition

ROOT = Path(__file__).resolve().parent
ENGINE = ROOT.parent


def _probe_binary(root):
    return test_creature.compile_probe(root / 'probe-build', test_demolition.PROBE_SOURCES, ('-iquote', ENGINE / 'venn'))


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
        self.assertEqual(list(self.plans), ['B', 'A'])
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

    def test_launcher_uses_direct_engine_without_case_fd(self):
        from unittest import mock
        src = (ROOT / 'incident.py').read_text(encoding='utf-8')
        self.assertNotIn('--case-fd', src)
        self.assertNotIn('socketpair', src)
        resolved = {
            'id': 'vig-001',
            'manifest': {'elenco': 'venn', 'criaturas': []},
            'manifest_path': ROOT / 'occurrences' / 'vig-001.json',
            'is_legacy': True,
            'package': ROOT / 'nao-existe.vig',
            'index': ROOT / 'nao-existe.edit.json',
            'structure': self.root / 'ausente.estrutura',
            'plan_path': project.PLAN,
        }
        with mock.patch.object(incident.occurrence, 'resolve', return_value=resolved), \
                mock.patch.object(incident, 'require_species'), \
                mock.patch.object(incident.bake, 'require_base'), \
                mock.patch('sys.argv', ['incident.py']):
            with self.assertRaises(SystemExit) as cm:
                incident.main()
        self.assertIn('ausente.estrutura', str(cm.exception))


if __name__ == '__main__':
    unittest.main()
