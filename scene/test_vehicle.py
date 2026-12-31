"""Definição do veículo do projeto: validação, volume e peças nas coordenadas do pacote."""
import json
import os
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

import case_pickup
import vehicle
import vehicle_authoring
from structure import Invalid


class VehicleTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        (self.root / 'modelos').mkdir()
        (self.root / 'cenas').mkdir()
        previous = os.environ.get('UMBRA_PROJECT')
        os.environ['UMBRA_PROJECT'] = str(self.root)
        self.addCleanup(lambda: os.environ.pop('UMBRA_PROJECT') if previous is None
                        else os.environ.__setitem__('UMBRA_PROJECT', previous))
        data = dict(scenes=[dict(nodes=[0])], nodes=[dict(name='tampa', translation=[-2, 1, 0])])
        chunk = json.dumps(data).encode()
        chunk += b' ' * (-len(chunk) % 4)
        (self.root / 'modelos/v.glb').write_bytes(
            struct.pack('<4s2I', b'glTF', 2, 20 + len(chunk)) + struct.pack('<I4s', len(chunk), b'JSON') + chunk)
        self.definition = dict(formato=1, nome='v', modelo='v.glb', posicao=[1, 0, -5],
                               volume=dict(centro=[.5, 0], meias=[2, .8], base=0, topo=1.7), vidro=['vidro'],
                               partes=[dict(no='tampa', tipo='tampa', eixo=[0, 0, 2], graus=90)])

    def write(self, declared=True):
        manifest = dict(nome='p', planta='plan.json')
        if declared:
            manifest['veiculo'] = 'modelos/v.json'
        (self.root / 'projeto.json').write_text(json.dumps(manifest))
        (self.root / 'modelos/v.json').write_text(json.dumps(self.definition))
        import project
        project._STATE = None

    def test_volume_and_pivots_follow_the_placement(self):
        self.write()
        truck = vehicle.load()
        self.assertEqual(vehicle.body(truck), (1.5, -5, 2, .8, 0, 1.7))
        part, = vehicle.table(truck, (10, 0, 0))
        self.assertEqual(part['pivo'], [9, 1, -5])
        self.assertEqual(part['eixo'], [0, 0, 1])
        self.assertEqual(truck.codes(), {'tampa': vehicle.RIG})

    def test_project_without_vehicle_keeps_the_procedural_pickup(self):
        self.write(declared=False)
        self.assertIsNone(vehicle.load())
        self.assertEqual(vehicle.body(None), case_pickup.BODY)

    def test_bar_authoring_lifecycle(self):
        from test_actors import person

        repo = Path(__file__).resolve().parents[2]
        private = self.root / 'private'
        private.mkdir()
        env = os.environ.copy()
        env.update(UMBRA_PROJECT=str(self.root / 'inexistente'),
                   HOME=str(private), XDG_CACHE_HOME=str(private / 'cache'),
                   XDG_CONFIG_HOME=str(private / 'config'),
                   XDG_DATA_HOME=str(private / 'data'), TMPDIR=str(private))
        calls = 0

        def run(op, *args, status=0):
            nonlocal calls
            if calls % 2:
                command = ['./engine/run', '--project', str(self.root), 'bar', 'vehicle', op, *args, '--json']
            else:
                command = ['./bar', 'vehicle', op, *args, '--project', str(self.root), '--json']
            calls += 1
            result = subprocess.run(command, cwd=repo, env=env, text=True, capture_output=True)
            self.assertEqual(result.returncode, status, result.stdout + result.stderr)
            self.assertEqual(result.stderr, '')
            payload = json.loads(result.stdout)
            self.assertIs(payload['ok'], status == 0)
            return payload

        def history():
            directory = self.root / '.umbra' / 'veiculos'
            return {p.relative_to(directory): p.read_bytes() for p in directory.rglob('*') if p.is_file()}

        self.write(declared=False)
        self.assertEqual(run('show'), {'ok': True, 'definition': None})
        self.write()
        first = run('show')
        self.assertEqual(first['definition'], self.definition)
        legacy = subprocess.run(
            ['./engine/run', '--project', str(self.root), 'vehicle', 'show', '--json'],
            cwd=repo, env=env, text=True, capture_output=True)
        self.assertEqual(legacy.returncode, 0, legacy.stdout + legacy.stderr)
        self.assertEqual(legacy.stderr, '')
        self.assertEqual(json.loads(legacy.stdout), {k: v for k, v in first.items() if k != 'ok'})

        model = self.root / 'modelos/v.glb'
        definition = self.root / 'modelos/v.json'
        source = self.root / 'inspect.glb'
        person(source)
        before = (definition.read_bytes(), model.read_bytes(), source.read_bytes())
        inspected = run('inspect', '--revision', first['revision'], '--file', str(source))
        self.assertGreater(inspected['triangles'], 0)
        low, high = inspected['bounds']
        self.assertEqual(len(low), 3)
        self.assertEqual(len(high), 3)
        self.assertTrue(all(a < b for a, b in zip(low, high)))
        self.assertEqual((definition.read_bytes(), model.read_bytes(), source.read_bytes()), before)

        changed = dict(first['definition'], posicao=[9, 0, 5])
        proposal = self.root / 'proposal.json'
        proposal.write_text(json.dumps(changed), encoding='utf-8')
        before_preview = (definition.read_bytes(), model.read_bytes(), history())
        preview = run('preview', '--revision', first['revision'], '--definition', str(proposal))
        self.assertEqual(preview['definition'], changed)
        self.assertEqual(preview['revision'], first['revision'])
        self.assertEqual((definition.read_bytes(), model.read_bytes(), history()), before_preview)

        updated = run('apply', '--revision', first['revision'], '--definition', str(proposal))
        self.assertEqual(updated['definition'], changed)
        self.assertNotEqual(updated['revision'], first['revision'])
        reopened = run('show')
        self.assertEqual(reopened['definition'], changed)
        self.assertEqual(reopened['revision'], updated['revision'])
        before_refusal = (definition.read_bytes(), model.read_bytes(), history())
        refused = run('apply', '--revision', first['revision'], '--definition', str(proposal), status=1)
        self.assertIn('mudou', refused['error'])
        self.assertEqual((definition.read_bytes(), model.read_bytes(), history()), before_refusal)
        undone = run('undo', '--revision', updated['revision'])
        self.assertEqual(undone['definition'], self.definition)
        restored = run('show')
        self.assertEqual(restored['definition'], self.definition)
        self.assertEqual(restored['revision'], first['revision'])
        self.assertEqual(model.read_bytes(), before[1])
        print(f"vehicle: posição={restored['definition']['posicao']}, "
              f"triângulos={inspected['triangles']}, stale=1, undo=ok")

    def test_preview_edit_conflict_and_undo(self):
        self.write()
        request = vehicle_authoring.request
        first = request(dict(op='show'))
        changed = dict(first['definition'], posicao=[9, 0, 5])
        edit = dict(revision=first['revision'], definition=changed)
        request(dict(op='preview', **edit))
        self.assertEqual(vehicle.load().position, (1, 0, -5))
        updated = request(dict(op='apply', **edit))
        self.assertEqual(vehicle.load().position, (9, 0, 5))
        with self.assertRaisesRegex(ValueError, 'mudou'):
            request(dict(op='apply', revision=first['revision'], definition=self.definition))
        self.assertEqual(vehicle.load().position, (9, 0, 5))
        request(dict(op='undo', revision=updated['revision']))
        self.assertEqual(vehicle.load().position, (1, 0, -5))

    def test_refused_import_does_not_replace_the_active_model(self):
        self.write()
        request = vehicle_authoring.request
        first = request(dict(op='show'))
        model = self.root / 'modelos/v.glb'
        before = model.read_bytes()
        bad = self.root / 'incompleto.glb'
        bad.write_bytes(before[:-1])
        with self.assertRaises(ValueError):
            request(dict(op='apply', revision=first['revision'], file=str(bad)))
        self.assertEqual(request(dict(op='show')), first)
        self.assertEqual(model.read_bytes(), before)

    def test_model_swap_checks_scale_and_bindings_before_publishing(self):
        import test_legacy_fixture
        original = test_legacy_fixture.SOURCE
        path = json.loads((original / 'projeto.json').read_bytes())['veiculo']
        self.definition = json.loads((original / path).read_bytes())
        model = original / Path(path).parent / self.definition['modelo']
        self.definition['modelo'] = 'original.glb'
        shutil.copyfile(model, self.root / 'modelos/original.glb')
        self.write()
        request = vehicle_authoring.request
        first = request(dict(op='show'))
        action = dict(file=str(model), revision=first['revision'])
        inspected = request(dict(op='inspect', **action))
        self.assertIn(self.definition['partes'][0]['no'], inspected['pivots'])
        self.assertIn(self.definition['vidro'][0], inspected['materials'])
        self.assertEqual(inspected['units'], 'm')
        self.assertEqual(inspected['up'], 'Y')
        active = self.root / 'modelos/original.glb'
        ficha = self.root / 'modelos/v.json'
        original_mesh, original_ficha = active.read_bytes(), ficha.read_bytes()
        self.assertFalse((self.root / '.umbra/veiculos').exists())
        wrong = dict(self.definition, volume=dict(self.definition['volume'], meias=[6, .9]))
        with self.assertRaisesRegex(ValueError, 'escala'):
            request(dict(op='apply', definition=wrong, **action))
        parts = list(self.definition['partes'])
        parts[0] = dict(parts[0], no='peca_ausente_A')
        parts[1] = dict(parts[1], no='peca_ausente_B')
        with self.assertRaises(ValueError) as caught:
            request(dict(op='apply', definition=dict(self.definition, partes=parts, vidro=['vidro_ausente']),
                         **action))
        for name in ('peca_ausente_A', 'peca_ausente_B', 'vidro_ausente'):
            self.assertIn(name, str(caught.exception))
        other_id = dict(self.definition, conducao=dict(self.definition['conducao'], id='outra_identidade'))
        with self.assertRaisesRegex(ValueError, 'identidade'):
            request(dict(op='apply', definition=other_id, **action))
        self.assertEqual(request(dict(op='show')), first)
        self.assertEqual(active.read_bytes(), original_mesh)
        self.assertEqual(ficha.read_bytes(), original_ficha)
        self.assertFalse((self.root / 'modelos/imports').exists())
        self.assertFalse((self.root / '.umbra/veiculos').exists())
        trial = request(dict(op='preview', **action))
        self.assertEqual(trial['trial'], first['trial'])
        self.assertEqual(request(dict(op='show')), first)
        self.assertEqual(active.read_bytes(), original_mesh)
        self.assertEqual(ficha.read_bytes(), original_ficha)
        self.assertFalse((self.root / 'modelos/imports').exists())
        self.assertFalse((self.root / '.umbra/veiculos').exists())
        self.assertEqual(vehicle.load().resource, 'original.glb')
        changed = request(dict(op='apply', **action))
        self.assertEqual(vehicle.load().resource, trial['definition']['modelo'])
        self.assertEqual(vehicle.load().driving['id'], self.definition['conducao']['id'])
        restored = request(dict(op='undo', revision=changed['revision']))
        self.assertEqual(restored['revision'], first['revision'])
        self.assertEqual(vehicle.load().driving['id'], self.definition['conducao']['id'])
        self.assertEqual(vehicle.load().resource, 'original.glb')
        self.assertEqual(active.read_bytes(), original_mesh)

    def test_missing_node_is_reported(self):
        self.definition['partes'][0]['no'] = 'porta'
        self.write()
        with self.assertRaises(Invalid) as caught:
            vehicle.load()
        self.assertIn('porta', str(caught.exception))


if __name__ == '__main__':
    unittest.main()
