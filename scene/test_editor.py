"""Projeto com mundo único: o lugar em que o editor abre e a partida isolada da campanha de teste."""
import json
import os
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest import mock

import bake
import editor
import library

TRIANGLE = dict(
    asset=dict(version='2.0'), scene=0, scenes=[dict(nodes=[0])], nodes=[dict(mesh=0)],
    meshes=[dict(primitives=[dict(attributes=dict(POSITION=0))])],
    accessors=[dict(bufferView=0, componentType=5126, count=3, type='VEC3', min=[0, 0, 0], max=[1, 1, 0])],
    bufferViews=[dict(buffer=0, byteLength=36)], buffers=[dict(byteLength=36)])


class ThumbnailTests(unittest.TestCase):
    """O seletor de vegetação: nomes na abertura e uma miniatura por pedido."""

    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name).resolve()
        models = root / 'modelos' / 'mata'
        models.mkdir(parents=True)
        (root / 'projeto.json').write_text(json.dumps(dict(nome='Prova', planta='plan.json')), encoding='utf-8')
        for patch in (mock.patch.dict(os.environ, UMBRA_PROJECT=str(root)),
                      mock.patch.object(bake, 'BUILD_DIR', root / 'cache')):
            patch.start()
            self.addCleanup(patch.stop)
        (root / 'mata.bin').write_bytes(b''.join(struct.pack('<3f', *p) for p in ((0, 0, 0), (1, 0, 0), (0, 1, 0))))
        source = root / 'capim.gltf'
        source.write_text(json.dumps(dict(TRIANGLE, buffers=[dict(byteLength=36, uri='mata.bin')])), encoding='utf-8')
        (models / 'capim.glb').write_bytes(b''.join(library._pack(source)))
        (models / 'quebrado.glb').write_bytes(b'nada')

    def ask(self, resource):
        session = SimpleNamespace(view=None, terrain_work=None)
        raw = editor.Session.request(session, 'thumbnail', 0, [json.dumps(dict(resource=resource)).encode()])
        self.assertEqual(struct.unpack_from('<I', raw)[0], len(raw) - 4)
        return json.loads(raw[4:])

    def test_picture_comes_from_the_model_and_is_calculated_only_once(self):
        first = self.ask('mata/capim.glb')
        self.assertTrue(first)
        self.assertTrue(all(len(triangle) == 7 for triangle in first))
        library._preview.cache_clear()  # Outra abertura do editor: só o disco lembra.
        with mock.patch.object(library, '_thumbnail', side_effect=AssertionError('miniatura recalculada')):
            self.assertEqual(self.ask('mata/capim.glb'), first)

    def test_model_without_picture_answers_the_reason(self):
        for resource in ('mata/quebrado.glb', 'mata/ausente.glb', '../projeto.json'):
            with self.subTest(resource):
                reason = self.ask(resource)
                self.assertIsInstance(reason, str)
                self.assertTrue(reason.strip())

    def test_choices_show_names_and_keep_the_resource(self):
        imports = {'arvore-2': dict(file='imports/abc.glb', name='Árvore alta')}
        rows = library.choices(imports, ['mata/capim.glb', 'Rua/Banco.glb', 'velho/capim.glb'])
        self.assertEqual(rows, [('Rua/Banco.glb', 'Banco'), ('mata/capim.glb', 'capim'), ('velho/capim.glb', 'capim'),
                                ('arvore-2', 'Árvore alta')])


class WorldProjectTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()

    def project(self, **fields):
        (self.root / 'projeto.json').write_text(json.dumps(dict(nome='Prova', planta='plan.json', **fields)),
                                                encoding='utf-8')
        patch = mock.patch.dict(os.environ, UMBRA_PROJECT=str(self.root))
        patch.start()
        self.addCleanup(patch.stop)

    def test_world_project_opens_on_the_whole_world_and_keeps_explicit_choices(self):
        self.project(mundo='mundo.json')
        world, plan = str(self.root / 'cenas' / 'mundo.json'), str(self.root / 'cenas' / 'plan.json')
        self.assertEqual(editor.starting_place(), dict(source=world, casa=None))
        self.assertEqual(editor.starting_place(world), dict(source=world, casa=None))
        self.assertEqual(editor.starting_place(house_id='B'), dict(source=world, casa='B'))
        self.assertEqual(editor.starting_place(plan), dict(source=plan))

    def test_project_without_world_opens_its_plan_and_has_no_test_campaign(self):
        self.project()
        self.assertEqual(editor.starting_place(), dict(source=str(self.root / 'cenas' / 'plan.json')))
        with self.assertRaisesRegex(ValueError, 'mundo'):
            editor.campaign_command()

    def test_test_campaign_never_writes_outside_the_project_build(self):
        self.project(mundo='mundo.json')
        for options in (dict(), dict(resume=True), dict(start=(1.5, -2.0, 90.0))):
            with self.subTest(options):
                command = editor.campaign_command(**options)
                self.assertEqual(command[command.index('--dados') + 1], self.root / '.umbra' / 'campanha-teste')
                self.assertEqual('--continuar' in command, options.get('resume', False))
                self.assertIn('--sem-painel', command)
                self.assertNotIn('--no-hud', command)
        self.assertEqual(command[command.index('--inicio') + 1:], ['1.5', '-2.0', '90.0'])
        with self.assertRaises(ValueError):
            editor.campaign_command(resume=True, start=(0, 0, 0))


if __name__ == '__main__':
    unittest.main()
