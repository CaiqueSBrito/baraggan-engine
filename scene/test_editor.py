"""Projeto com mundo único: o lugar em que o editor abre e a partida isolada da campanha de teste."""
import json
import os
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest import mock

import animation_controller
import animation_library
import bake
import cast
import editor
import launch
import library
import live
import projects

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

    def animation_catalog(self):
        if not animation_controller._VALIDATOR.is_file():
            self.skipTest('validador de animação não compilado')
        self.project(mundo='mundo.json')
        model = cast.read()['characters'][0]['id']
        data = dict(format=1, sources={}, clips={},
                    controllers={'gesto': dict(entry='parado', states={'parado': dict(type='auto')})},
                    bindings=dict(models={model: dict(controller='gesto')}, instances={}))
        path = animation_library.catalog_path()
        path.parent.mkdir(parents=True, exist_ok=True)

        def save(entry):
            data['controllers']['gesto'] = dict(entry=entry, states={entry: dict(type='auto')})
            path.write_bytes(animation_library._encode(data))

        save('parado')
        return data, path, save, editor.project.BUILD / 'animacao.json'

    def test_project_and_development_entries_preserve_explicit_packages(self):
        data, path, save, manifest = self.animation_catalog()
        world_result = dict(ok=True)
        observed = []

        class ExecObserved(Exception):
            pass

        def observe_exec(executable, args):
            observed.append((args, json.loads(manifest.read_bytes())))
            raise ExecObserved

        with (mock.patch.object(editor.pack, 'ensure') as world,
              mock.patch.object(editor.pack, 'build', return_value=world_result) as build,
              mock.patch.object(launch, 'WINDOWS', False),
              mock.patch.object(launch, 'os', SimpleNamespace(environ=os.environ, execv=observe_exec))):
            result = projects._build_command(SimpleNamespace(force=False, json=True))
            self.assertIs(result, world_result)
            build.assert_called_once_with(force=False, quiet=True)
            self.assertEqual(json.loads(manifest.read_bytes())['controllers']['gesto']['entry'], 'parado')

            save('outro')
            with self.assertRaises(ExecObserved):
                launch.main(['--no-hud'])
            self.assertEqual(observed[-1][1]['controllers']['gesto']['entry'], 'outro')
            before = manifest.read_bytes()
            inode = manifest.stat().st_ino
            custom = self.root / 'custom'
            custom.mkdir()
            save('terceiro')
            with self.assertRaises(ExecObserved):
                launch.main(['--packages', str(custom)])
            with self.assertRaises(ExecObserved):
                launch.main(['--jogo', str(custom / 'jogo.json')])
            self.assertEqual(manifest.read_bytes(), before)
            self.assertEqual(manifest.stat().st_ino, inode)
            self.assertIn(str(custom), observed[-2][0])
            self.assertIn(str(custom / 'jogo.json'), observed[-1][0])
            self.assertEqual(world.call_count, 1)

            def send(process, address, command):
                self.assertEqual(json.loads(manifest.read_bytes())['controllers']['gesto']['entry'], 'terceiro')
                return dict(ok=True)

            process = object()
            with (TemporaryDirectory(prefix='vig-') as socket_dir,
                  mock.patch.object(live.ipc, 'launch_tree', return_value=process) as spawn,
                  mock.patch.object(live, '_initial_request', side_effect=send) as request):
                address = Path(socket_dir) / 'control'
                log = self.root / 'live.log'
                self.assertEqual(live.launch(address, log), (process, dict(ok=True)))
                current = manifest.read_bytes()
                inode = manifest.stat().st_ino
                self.assertEqual(live.launch(address, log), (process, dict(ok=True)))
                self.assertEqual(manifest.read_bytes(), current)
                self.assertEqual(manifest.stat().st_ino, inode)
                self.assertEqual(spawn.call_count, 2)
                self.assertEqual(request.call_count, 2)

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

    def test_campaign_uses_current_animation_bank_before_start_or_resume(self):
        data, path, save, manifest = self.animation_catalog()
        opened = []

        def run(command, *, env):
            self.assertNotIn('BARAGGAN_CLIMATE_MANIFEST', env)
            opened.append((command, json.loads(manifest.read_bytes()) if manifest.exists() else None))
            return SimpleNamespace(returncode=0)

        with (mock.patch.dict(os.environ, {'BARAGGAN_CLIMATE_MANIFEST': '/outro-projeto/panoramas.json'}),
              mock.patch.object(editor.pack, 'ensure') as world,
              mock.patch.object(editor, 'subprocess', SimpleNamespace(run=run))):
            with self.assertRaises(ValueError):
                editor.play_campaign(resume=True, start=(0, 0, 0))
            world.assert_not_called()
            self.assertFalse(manifest.exists())
            self.assertFalse(opened)

            self.assertEqual(editor.play_campaign(start=(0, 0, 0)), 0)
            first = opened[-1][1]
            self.assertEqual(first['controllers']['gesto']['entry'], 'parado')
            binary = first['binary']
            self.assertTrue((manifest.parent / binary).is_file())

            save('outro')
            self.assertEqual(editor.play_campaign(resume=True), 0)
            second = opened[-1][1]
            self.assertIn('--continuar', opened[-1][0])
            self.assertEqual(second['controllers']['gesto']['entry'], 'outro')
            self.assertEqual(second['binary'], binary)
            inode = manifest.stat().st_ino
            self.assertEqual(editor.play_campaign(resume=True), 0)
            self.assertEqual(manifest.stat().st_ino, inode)

            previous = manifest.read_bytes()
            data['controllers']['gesto']['entry'] = 'inexistente'
            path.write_bytes(animation_library._encode(data))
            with self.assertRaises(animation_controller.Invalid):
                editor.play_campaign(resume=True)
            self.assertEqual(manifest.read_bytes(), previous)
            self.assertEqual(len(opened), 3)

            save('outro')
            data['bindings']['models'] = {}
            path.write_bytes(animation_library._encode(data))
            self.assertEqual(editor.play_campaign(resume=True), 0)
            self.assertIsNone(opened[-1][1])
            self.assertFalse(manifest.exists())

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
