"""Abertura fria e quente isoladas, usando o protocolo real da sessão."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

import bar_cmd_bench
import startup_bench


def snapshot(folder):
    return {path.relative_to(folder).as_posix(): path.read_bytes()
            for path in folder.rglob('*') if path.is_file()}


class StartupBenchTests(unittest.TestCase):
    def test_command_rejects_options(self):
        with self.assertRaises(ValueError):
            bar_cmd_bench.execute(None, 'bench startup', {'preview': True})
        self.assertIn('bench startup', bar_cmd_bench.PROJECT_COMMANDS)

    def test_copies_project_climate_and_surface_maps(self):
        import project

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source, copy = root / 'source', root / 'copy'
            startup_bench.world_project(source)
            manifest = source / 'projeto.json'
            descriptor = json.loads(manifest.read_text(encoding='utf-8'))
            descriptor['clima'] = 'sub/tempo.json'
            manifest.write_text(json.dumps(descriptor), encoding='utf-8')
            catalog = source / 'clima' / 'sub' / 'tempo.json'
            catalog.parent.mkdir(parents=True, exist_ok=True)
            catalog.write_text('{}', encoding='utf-8')
            surface = Path('superficies/solo/argila_color.png')
            (source / surface).parent.mkdir(parents=True, exist_ok=True)
            (source / surface).write_bytes(b'argila')

            startup_bench._copy_source(source, copy)
            scenario = startup_bench._scenario(copy, 'project-copy-v1')
            self.assertEqual((copy / surface).read_bytes(), b'argila')
            (copy / surface).write_bytes(b'areia')
            self.assertEqual((source / surface).read_bytes(), b'argila')
            self.assertNotEqual(startup_bench._scenario(copy, 'project-copy-v1')['source_digest'],
                                scenario['source_digest'])
            self.assertGreaterEqual(scenario['regions'], 2)
            self.assertEqual(project.read_manifest(copy, require_files=True)['CLIMATE'],
                             copy / 'clima' / 'sub' / 'tempo.json')

    def test_refuses_symlink_source(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            startup_bench.world_project(root / 'source')
            (root / 'source' / 'modelos').mkdir(exist_ok=True)
            (root / 'source' / 'modelos' / 'link').symlink_to(root / 'source' / 'projeto.json')
            with mock.patch.dict(os.environ, {'UMBRA_PROJECT': str(root / 'source')}):
                with self.assertRaisesRegex(ValueError, 'link simbólico'):
                    startup_bench.execute_project()

    def test_refuses_non_regular_source(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            startup_bench.world_project(root / 'source')
            (root / 'source' / 'modelos').mkdir(exist_ok=True)
            os.mkfifo(root / 'source' / 'modelos' / 'pipe')
            with self.assertRaisesRegex(ValueError, 'não regular'):
                startup_bench._copy_source(root / 'source', root / 'copy')

    def test_refuses_invalid_manifest(self):
        from structure import Invalid

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / 'projeto.json').write_text('{', encoding='utf-8')
            with self.assertRaises(Invalid):
                startup_bench._scenario(root, 'project-copy-v1')

    def test_refuses_missing_world_or_single_region(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            startup_bench.world_project(root / 'source')
            world_path = root / 'source' / 'cenas' / 'mundo.json'
            data = json.loads(world_path.read_text(encoding='utf-8'))
            data['world']['enabled'] = False
            world_path.write_text(json.dumps(data), encoding='utf-8')
            with self.assertRaisesRegex(ValueError, 'mundo ou grade inválida'):
                startup_bench._scenario(root / 'source', 'project-copy-v1')
            data['world']['enabled'] = True
            data['world']['grid']['size'] = [32, 32]
            world_path.write_text(json.dumps(data), encoding='utf-8')
            with self.assertRaisesRegex(ValueError, 'duas regiões'):
                startup_bench._scenario(root / 'source', 'project-copy-v1')

    def test_real_cold_and_warm_opening_in_project_copy(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / 'source'
            startup_bench.world_project(source)
            (source / '.umbra').mkdir()
            (source / '.umbra' / 'sentinel').write_text('cache original', encoding='utf-8')
            (source / 'saves').mkdir()
            (source / 'saves' / 'sentinel').write_text('save original', encoding='utf-8')
            before = snapshot(source)
            copy = root / 'other-location'
            startup_bench._copy_source(source, copy)
            identity = startup_bench._scenario(copy, 'project-copy-v1')
            repository = Path(__file__).resolve().parents[2]
            done = subprocess.run(['./engine/run', 'bar', 'bench', 'startup', '--project', str(source), '--json'],
                                  cwd=repository, capture_output=True, text=True, timeout=3700, check=False)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            result = json.loads(done.stdout)
            self.assertEqual(snapshot(source), before)
            self.assertEqual(result['scenario'], identity)
            self.assertGreaterEqual(identity['regions'], 2)
            self.assertEqual((result['schema_version'], result['type'], result['mode']),
                             (1, 'startup', 'cpu_headless'))
            self.assertEqual(result['units'], {'duration': 'ms', 'size': 'bytes'})
            cold = result['samples']['cold']['metrics']
            warm = result['samples']['warm']['metrics']
            self.assertFalse(cold['first_partial'])
            self.assertEqual(cold['first_grid'], warm['full_grid'])
            self.assertTrue(cold['package_is_publication'])
            self.assertEqual(cold['full_scene_ms'], cold['first_usable_ms'])
            self.assertEqual(cold['after_first_ms'], 0)
            self.assertFalse(cold['world_current_before'])
            self.assertFalse(cold['publication_before'])
            self.assertTrue(cold['world_current_after'])
            self.assertTrue(cold['publication_after'])
            self.assertFalse(warm['first_partial'])
            self.assertEqual(warm['first_usable_ms'], warm['full_scene_ms'])
            self.assertEqual(warm['after_first_ms'], 0)
            self.assertEqual(warm['first_grid'], warm['full_grid'])
            self.assertTrue(warm['world_current_before'])
            self.assertTrue(warm['publication_before'])
            self.assertTrue(warm['world_current_after'])
            self.assertTrue(warm['publication_after'])
            self.assertTrue(warm['package_is_publication'])
            for metrics in (cold, warm):
                self.assertGreater(metrics['verify_ms'], 0)
                self.assertGreater(metrics['support_ms'], 0)
                self.assertGreater(metrics['first_usable_ms'], 0)
                self.assertGreater(metrics['first_package_bytes'], 0)
                self.assertGreater(metrics['full_package_bytes'], 0)
                self.assertLessEqual(metrics['support_ms'] + metrics['verify_ms'],
                                     metrics['first_usable_ms'] + 1e-9)
                self.assertLessEqual(metrics['first_usable_ms'], metrics['full_scene_ms'])
            self.assertEqual(warm['first_package_bytes'], cold['full_package_bytes'])


if __name__ == '__main__':
    unittest.main()
