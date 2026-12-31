"""Recibos de ocorrência acompanham a autoria e o banco de animação."""
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import animation_controller
import animation_library
import cast
import incident
import project
from structure import Invalid


class AnimationOccurrenceTests(unittest.TestCase):
    def test_occurrence_refreshes_animations_without_world_work_and_rejects_changed_receipt(self):
        if not animation_controller._VALIDATOR.is_file():
            self.skipTest('validador de animação não compilado')
        with TemporaryDirectory() as directory, mock.patch.dict(os.environ, UMBRA_PROJECT=directory):
            root = Path(directory)
            (root / 'projeto.json').write_text(json.dumps(dict(nome='Prova', planta='plan.json')),
                                               encoding='utf-8')
            project.BUILD.mkdir(parents=True, exist_ok=True)
            for name in incident.SHARED_PACKAGES:
                (project.BUILD / name).write_bytes(b'pacote')
            scene = root / 'cena.json'
            scene.write_text('{}', encoding='utf-8')
            package_dir = project.BUILD / 'ocorrencia'
            package_dir.mkdir()
            manifest = dict(local=dict(revisao='revisao'), abertura=dict(frente=[0, 0, -1]), elenco='')
            resolved = dict(id='prova', manifest=manifest, manifest_path=scene, is_legacy=False,
                            world=False, casa=None, package_dir=package_dir,
                            package=package_dir / 'mundo.pack', index=package_dir / 'indice.json',
                            studio=package_dir / 'studio.json', structure=package_dir / 'estrutura.json')
            for key in ('package', 'index', 'studio', 'structure'):
                resolved[key].write_bytes(b'artefato')
            world_before = {key: resolved[key].read_bytes() for key in ('package', 'index', 'studio', 'structure')}
            doc = object()
            with (mock.patch.object(incident, '_context', return_value=(doc, 'revisao')),
                  mock.patch.object(incident, '_current', return_value=(resolved, manifest)),
                  mock.patch.object(incident, '_layout', return_value=object()),
                  mock.patch.object(incident, '_package_problem', return_value=None),
                  mock.patch.object(incident.pack, 'ensure', side_effect=AssertionError('preparo de mundo inesperado'))):
                original = incident.prepare_play(resolved)
                self.assertIs(incident.validate_play(resolved, original), doc)
                model = cast.read()['characters'][0]['id']
                definition = dict(entry='parado', states={'parado': dict(type='auto')})
                data = dict(format=1, sources={}, clips={}, controllers={'grafo': definition},
                            bindings=dict(models={model: dict(controller='grafo')}, instances={}))
                catalog = animation_library.catalog_path()
                catalog.parent.mkdir(parents=True, exist_ok=True)

                def save():
                    catalog.write_bytes(animation_library._encode(data))

                save()
                with self.assertRaises((ValueError, Invalid)):
                    incident.validate_play(resolved, original)
                ready = incident.prepare_play(resolved)
                self.assertIs(incident.validate_play(resolved, ready), doc)
                bank = project.BUILD / 'animacao.json'
                before = bank.read_bytes()
                binary = project.BUILD / json.loads(before)['binary']
                self.assertTrue(binary.is_file())
                self.assertIn(str(catalog), ready['artifacts'])
                self.assertIn(str(bank), ready['artifacts'])
                self.assertIn(str(binary), ready['artifacts'])

                data['controllers']['grafo'] = dict(entry='outro', states={'outro': dict(type='auto')})
                save()
                with self.assertRaises((ValueError, Invalid)):
                    incident.validate_play(resolved, ready)
                self.assertEqual(bank.read_bytes(), before)
                ready = incident.prepare_play(resolved)
                updated = bank.read_bytes()
                self.assertNotEqual(updated, before)
                self.assertEqual(json.loads(updated)['controllers']['grafo']['entry'], 'outro')
                self.assertIs(incident.validate_play(resolved, ready), doc)

                bank.write_bytes(b'{')
                with self.assertRaises((ValueError, Invalid)):
                    incident.validate_play(resolved, ready)
                self.assertEqual(bank.read_bytes(), b'{')
                ready = incident.prepare_play(resolved)
                binary = project.BUILD / json.loads(bank.read_bytes())['binary']
                binary.unlink()
                with self.assertRaises((ValueError, Invalid)):
                    incident.validate_play(resolved, ready)
                self.assertFalse(binary.exists())
                ready = incident.prepare_play(resolved)
                self.assertTrue(binary.is_file())
                self.assertIs(incident.validate_play(resolved, ready), doc)

                data['bindings']['models'].clear()
                save()
                with self.assertRaises((ValueError, Invalid)):
                    incident.validate_play(resolved, ready)
                unbound = incident.prepare_play(resolved)
                self.assertEqual(unbound, original)
                self.assertFalse(bank.exists())
                self.assertIs(incident.validate_play(resolved, unbound), doc)

                data['bindings']['models'][model] = dict(controller='grafo')
                save()
                incident.prepare_play(resolved)
                preserved = bank.read_bytes()
                catalog.write_bytes(b'{')
                with self.assertRaisesRegex(ValueError, 'fora do editor'):
                    incident.prepare_play(resolved, expected='token-incorreto')
                self.assertEqual(bank.read_bytes(), preserved)
                self.assertEqual(world_before, {key: resolved[key].read_bytes() for key in world_before})


if __name__ == '__main__':
    unittest.main()
