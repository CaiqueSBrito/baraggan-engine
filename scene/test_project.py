"""Testes da separação entre engine e pasta de projeto (`project.py` e `--project`)."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import project

SCENE = Path(__file__).resolve().parent
ENGINE = SCENE.parent
REPO = ENGINE.parent
RUN = ENGINE / 'run'

GAME_RE = re.compile(
    r"""(?:\bgame/|\bROOT\s*/\s*['"]game['"]|parents\[\d+\]\s*/\s*['"]game['"]|is_relative_to\(\s*['"]game['"]\s*\))"""
)
CONTENT_RE = re.compile(
    r"""with_name\(\s*['"](?:plan\.json|district\.json|interviews\.json|plantas|species|occurrences)['"]\s*\)"""
    r"""|/\s*['"](?:occurrences|species|plan\.json|district\.json|interviews\.json|plantas|voices)['"]"""
    r"""|engine/scene/(?:plan|district|interviews)\.json"""
    r"""|scene/species|\.\./species|\bASSET_DIR\b"""
)


def _run_cli(*args, env=None):
    return subprocess.run(
        [str(RUN), *args],
        cwd=REPO,
        env=os.environ | {'PYTHONDONTWRITEBYTECODE': '1'} | (env or {}),
        capture_output=True,
        text=True,
        check=False,
    )


class ProjectTests(unittest.TestCase):
    def test_optional_weather_manifest_stays_inside_project(self):
        with TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            (root / 'cenas').mkdir()
            (root / 'cenas' / 'casa.json').write_text('{}', encoding='utf-8')
            manifest = root / 'projeto.json'
            data = {'nome': 'Teste', 'planta': 'casa.json'}

            def save():
                manifest.write_text(json.dumps(data), encoding='utf-8')

            save()
            self.assertIsNone(project.read_manifest(root, require_files=True)['CLIMATE'])
            with mock.patch.dict(os.environ, {'UMBRA_PROJECT': str(root)}):
                self.assertIsNone(project.climate_path())
                self.assertIsNone(project.show()['arquivos']['clima'])

            climate = root / 'clima' / 'sub' / 'mapa.json'
            climate.parent.mkdir(parents=True)
            climate.write_text('{}', encoding='utf-8')
            data['clima'] = 'sub/mapa.json'
            save()
            self.assertEqual(project.read_manifest(root, require_files=True)['CLIMATE'], climate)
            with mock.patch.dict(os.environ, {'UMBRA_PROJECT': str(root)}), \
                    mock.patch.object(project, '_STATE', None):
                self.assertEqual(project.climate_path(), climate)
                self.assertEqual(project.show()['arquivos']['clima'], str(climate))

            (root / 'clima' / 'fora.json').symlink_to(root / 'cenas' / 'casa.json')
            (climate.parent / 'mapa.txt').write_text('{}', encoding='utf-8')
            for value in ('../cenas/casa.json', str(climate), 'sub/inexistente.json',
                          'sub/mapa.txt', 'fora.json'):
                with self.subTest(clima=value):
                    data['clima'] = value
                    save()
                    with self.assertRaisesRegex(project.Invalid, 'clima'):
                        project.read_manifest(root, require_files=True)

        official = project.read_manifest(REPO / 'projeto', require_files=True)['CLIMATE']
        self.assertIsNotNone(official)
        catalog = json.loads(official.read_text(encoding='utf-8'))
        self.assertEqual(len(catalog['panoramas']), 11)
        for rule in catalog['selecao']:
            self.assertIn(rule['para'], catalog['panoramas'])

    def test_default_root_paths_and_no_numpy(self):
        expected_root = (REPO / 'projeto').resolve()
        self.assertEqual(project.ROOT.resolve(), expected_root)
        for name in ('BUILD', 'SCENES', 'OCCURRENCES', 'CREATURES', 'MODELS', 'VOICES',
                     'INTERVIEWS', 'PLAN', 'DISTRICT', 'EMPTY_PLAN'):
            self.assertTrue(getattr(project, name).resolve().is_relative_to(expected_root), name)
        probe = subprocess.run(
            [sys.executable, '-c', "import sys; sys.modules['numpy'] = None; import project; print(project.ROOT)"],
            cwd=SCENE,
            env=os.environ | {'PYTHONDONTWRITEBYTECODE': '1'},
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(probe.returncode, 0, probe.stderr)
        self.assertEqual(Path(probe.stdout.strip()).resolve(), expected_root)

    def test_module_approval_is_local_and_bound_to_binary(self):
        import native_module
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'projeto.json').write_text(json.dumps(dict(nome='Teste', planta='casa.json', modulo='teste')))
            with mock.patch.dict(os.environ, UMBRA_PROJECT=tmp, XDG_CONFIG_HOME=str(root / 'config')), \
                    mock.patch.object(native_module, 'STAMP', root / 'sem-stamp.hpp'):
                module = project.native_module()
                module.parent.mkdir(parents=True)
                with self.assertRaisesRegex(ValueError, 'ausente'):
                    native_module.arguments()
                module.write_bytes(b'v1')
                with self.assertRaisesRegex(ValueError, 'não autorizado'):
                    native_module.arguments()
                native_module.approve(None)
                self.assertEqual(native_module.arguments(), ['--modulo', str(module)])
                module.write_bytes(b'v2')
                with self.assertRaisesRegex(ValueError, 'não autorizado'):
                    native_module.arguments()

    def test_module_rejects_module_from_other_engine_build(self):
        import native_module
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'projeto.json').write_text(json.dumps(dict(nome='Teste', planta='casa.json', modulo='teste')))
            motor = root / 'motor'
            motor.mkdir()
            stamp = motor / 'baraggan_build.hpp'
            exe = motor / 'vigilia-engine'
            stamp.write_text('#define BARAGGAN_BUILD "' + 'a' * 64 + '"\n')
            exe.write_bytes(b'exe')
            os.utime(stamp, ns=(1_000_000_000, 1_000_000_000))
            os.utime(exe, ns=(2_000_000_000, 2_000_000_000))
            with mock.patch.dict(os.environ, UMBRA_PROJECT=tmp, XDG_CONFIG_HOME=str(root / 'config')), \
                    mock.patch.object(native_module, 'STAMP', stamp), mock.patch.object(native_module, 'EXE', exe):
                module = project.native_module()
                module.parent.mkdir(parents=True)
                module.write_bytes(b'modulo sem o hash')
                native_module.approve(None)
                with self.assertRaisesRegex(ValueError, 'outra compilação'):
                    native_module.arguments()
                module.write_bytes(b'modulo ' + ('a' * 64).encode())
                native_module.approve(None)
                self.assertEqual(native_module.arguments(), ['--modulo', str(module)])

    def test_build_recompiles_module_only_after_trust(self):
        import argparse
        import dev
        import native_module
        commands = []

        class FakeProcess:
            def __init__(self, command, **kwargs):
                commands.append(command)
                self.stdout = []
                self.returncode = 0

            def __enter__(self):
                return self

            def __exit__(self, *exc):
                return False

        with TemporaryDirectory() as temp:
            root = Path(temp)
            (root / 'projeto.json').write_text(json.dumps(dict(nome='Teste', planta='casa.json', modulo='teste')))
            (root / 'nativo').mkdir()
            (root / 'nativo' / 'CMakeLists.txt').write_text('')
            build = root / 'build'
            dev_dir = build / 'dev'
            dev_dir.mkdir(parents=True)
            args = argparse.Namespace(command='build', engine_only=True, module=False, affected=False, json=True)
            with mock.patch.dict(os.environ, UMBRA_PROJECT=str(root), XDG_CONFIG_HOME=str(root / 'config')), \
                    mock.patch.object(dev, 'BUILD', build), mock.patch.object(dev, 'DEV', dev_dir), \
                    mock.patch.object(dev.subprocess, 'Popen', FakeProcess), \
                    mock.patch.object(dev.diagnostics, 'snapshot'):
                dev.compile_locked(args)
                self.assertNotIn('modulo', commands[-1])
                module = project.native_module()
                module.parent.mkdir(parents=True, exist_ok=True)
                module.write_bytes(b'modulo')
                native_module.approve(None)
                native_module.trust_source()
                commands.clear()
                dev.compile_locked(args)
                self.assertIn('modulo', commands[-1])
                self.assertIn(f'-DBARAGGAN_MODULO={project.ROOT / "nativo"}', commands[0])

    def test_custom_project_via_env_and_cli_flag(self):
        with TemporaryDirectory() as temp:
            custom = Path(temp).resolve() / 'meu-jogo'
            (custom / 'cenas' / 'sub').mkdir(parents=True)
            (custom / 'projeto.json').write_text(json.dumps({
                'nome': 'Outro Jogo',
                'planta': 'sub/casa.json',
                'bairro': 'mapa.json',
            }), encoding='utf-8')
            env_run = subprocess.run(
                [sys.executable, '-c', 'import json, project; print(json.dumps(project.show()))'],
                cwd=SCENE,
                env=os.environ | {'PYTHONDONTWRITEBYTECODE': '1', 'UMBRA_PROJECT': str(custom)},
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(env_run.returncode, 0, env_run.stderr)
            shown_env = json.loads(env_run.stdout)

            cli_run = _run_cli('--project', str(custom), 'project', 'show', '--json')
            self.assertEqual(cli_run.returncode, 0, cli_run.stderr)
            shown_cli = json.loads(cli_run.stdout)

            for data in (shown_env, shown_cli):
                self.assertEqual(data['nome'], 'Outro Jogo')
                self.assertEqual(data['raiz'], str(custom))
                self.assertEqual(data['arquivos']['planta'], str(custom / 'cenas' / 'sub' / 'casa.json'))
                self.assertEqual(data['arquivos']['bairro'], str(custom / 'cenas' / 'mapa.json'))
                self.assertEqual(data['pastas']['modelos'], str(custom / 'modelos'))

    def test_invalid_project_fails_without_traceback(self):
        with TemporaryDirectory() as temp:
            base = Path(temp).resolve()
            cases = {}
            cases['missing_dir'] = base / 'nao-existe'
            no_manifest = base / 'sem-manifesto'
            no_manifest.mkdir()
            cases['no_manifest'] = no_manifest
            bad_json = base / 'json-ruim'
            bad_json.mkdir()
            (bad_json / 'projeto.json').write_text('{quebrado', encoding='utf-8')
            cases['bad_json'] = bad_json
            missing_field = base / 'sem-campo'
            missing_field.mkdir()
            (missing_field / 'projeto.json').write_text(json.dumps({'nome': 'X'}), encoding='utf-8')
            cases['missing_field'] = missing_field
            escape = base / 'escape'
            (escape / 'cenas').mkdir(parents=True)
            (escape / 'projeto.json').write_text(json.dumps({
                'nome': 'X', 'planta': '../fora.json', 'bairro': 'b.json',
            }), encoding='utf-8')
            cases['escape'] = escape

            for label, folder in cases.items():
                with self.subTest(case=label):
                    res_json = _run_cli('--project', str(folder), 'project', 'show', '--json')
                    self.assertNotEqual(res_json.returncode, 0)
                    self.assertNotIn('Traceback', res_json.stdout + res_json.stderr)
                    payload = json.loads(res_json.stderr)
                    self.assertFalse(payload.get('ok', True))
                    detail = payload['detail']
                    for field in ('entity', 'field', 'cause', 'fix'):
                        self.assertTrue(detail.get(field), f'{label}: {field} vazio')

                    res_text = _run_cli('--project', str(folder), 'project', 'show')
                    self.assertNotEqual(res_text.returncode, 0)
                    self.assertNotIn('Traceback', res_text.stdout + res_text.stderr)

            bad = cases['escape']
            for extra in (('works', 'occurrence', 'list', '--json'), ('scene', 'validate', '--json')):
                with self.subTest(command=extra):
                    res = _run_cli('--project', str(bad), *extra)
                    self.assertNotEqual(res.returncode, 0)
                    self.assertNotIn('Traceback', res.stdout + res.stderr)
                    payload = json.loads(res.stderr)
                    detail = payload.get('detail') or payload.get('error')
                    self.assertIsInstance(detail, dict)
                    for field in ('entity', 'field', 'cause', 'fix'):
                        self.assertTrue(detail.get(field), f'{extra}: {field} vazio')

    def test_project_without_district(self):
        with TemporaryDirectory() as temp:
            base = Path(temp).resolve()
            xdg = base / 'config'
            env = {'XDG_CONFIG_HOME': str(xdg)}
            created = _run_cli('project', 'new', '--name', 'SemBairro', '--dir', str(base), '--template', 'casa', '--json', env=env)
            self.assertEqual(created.returncode, 0, created.stderr)
            proj = base / 'SemBairro'

            shown_res = _run_cli('--project', str(proj), 'project', 'show', '--json', env=env)
            self.assertEqual(shown_res.returncode, 0, shown_res.stderr)
            shown = json.loads(shown_res.stdout)
            self.assertIsNone(shown['arquivos']['bairro'])
            self.assertTrue(shown['pastas']['pacotes'].endswith('.umbra'))

            with mock.patch.dict(os.environ, {'UMBRA_PROJECT': str(proj)}):
                self.assertIsNone(project.district_path())
                with self.assertRaises(Exception) as caught:
                    _ = project.DISTRICT
                detail = caught.exception.detail
                self.assertEqual(detail['field'], 'bairro')
                self.assertIn('--plan', detail['fix'])

            for args in (
                ('--project', str(proj), 'doctor', '--json'),
                ('--project', str(proj), 'change', 'show', '--section', 'studio', '--plan', str(proj / 'cenas' / 'plan.json'), '--json'),
                ('--project', str(proj), 'scene', 'validate', '--json'),
                ('--project', str(proj), 'species', 'list', '--json'),
            ):
                with self.subTest(args=args):
                    res = _run_cli(*args, env=env)
                    self.assertEqual(res.returncode, 0, res.stderr or res.stdout)
                    data = json.loads(res.stdout)
                    if isinstance(data, dict) and 'ok' in data:
                        self.assertTrue(data['ok'], data)

    def test_engine_has_no_legacy_game_or_content_paths(self):
        game_hits, content_hits = [], []
        self_path = Path(__file__).resolve()
        project_path = (SCENE / 'project.py').resolve()
        files = []
        for path in ENGINE.rglob('*'):
            rel = path.relative_to(ENGINE)
            if 'build' in rel.parts or '__pycache__' in rel.parts or not path.is_file():
                continue
            if path.resolve() == self_path:
                continue
            if path.suffix in ('.py', '.cpp', '.hpp', '.cmake') or path.name in ('CMakeLists.txt', 'run'):
                files.append(path)

        for path in sorted(files):
            is_test = path.name.startswith('test_')
            for line_no, line in enumerate(path.read_text(encoding='utf-8', errors='replace').splitlines(), 1):
                if GAME_RE.search(line):
                    game_hits.append(f'{path.relative_to(REPO)}:{line_no}: {line.strip()}')
                if not is_test and path.resolve() != project_path and CONTENT_RE.search(line):
                    content_hits.append(f'{path.relative_to(REPO)}:{line_no}: {line.strip()}')

        self.assertEqual(game_hits, [], 'Referências antigas a game/:\n' + '\n'.join(game_hits))
        self.assertEqual(content_hits, [], 'Caminhos de conteúdo fixos em engine/:\n' + '\n'.join(content_hits))


if __name__ == '__main__':
    unittest.main()
