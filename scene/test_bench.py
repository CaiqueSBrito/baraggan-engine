"""Testes unitários rápidos e isolados para engine/scene/bench.py e bench_driver.py."""
import io
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch
import zlib

SCENE_DIR = Path(__file__).resolve().parent
if str(SCENE_DIR) not in sys.path:
    sys.path.insert(0, str(SCENE_DIR))

import bench
import bench_driver
from structure import Invalid


def _make_png(width: int, height: int, rgb: tuple[int, int, int]) -> bytes:
    def chunk(kind: bytes, payload: bytes) -> bytes:
        body = kind + payload
        return struct.pack('>I', len(payload)) + body + struct.pack('>I', zlib.crc32(body) & 0xffffffff)

    raw = b''.join(b'\x00' + bytes(rgb) * width for _ in range(height))
    ihdr = struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)
    return bench.PNG_MAGIC + chunk(b'IHDR', ihdr) + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b'')


def _run_dev(*args: str, env=None) -> subprocess.CompletedProcess:
    return subprocess.run(
        [sys.executable, str(SCENE_DIR / 'dev.py'), *args],
        cwd=SCENE_DIR,
        env=env,
        capture_output=True,
        text=True,
        timeout=30,
    )


def _make_tar_engine(files: dict[str, bytes]) -> bytes:
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode='w') as archive:
        for rel, data in files.items():
            info = tarfile.TarInfo(name=rel)
            info.size = len(data)
            archive.addfile(info, io.BytesIO(data))
    return buf.getvalue()


class TestBench(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='test-bench-')
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.cache = self.root / 'cache'
        self.env_patch = patch.dict(os.environ, {'XDG_CACHE_HOME': str(self.cache)})
        self.env_patch.start()
        self.addCleanup(self.env_patch.stop)
        # O editor do criador pode estar aberto durante a suíte.
        self.open_patch = patch.object(bench, '_find_open_processes', return_value=[])
        self.open_patch.start()
        self.addCleanup(self.open_patch.stop)

    def _base_env(self) -> dict[str, str]:
        env = dict(os.environ)
        env['XDG_CACHE_HOME'] = str(self.cache)
        env['PYTHONDONTWRITEBYTECODE'] = '1'
        return env

    def test_import_without_numpy_and_cli_invalid_json_and_help(self):
        proc = subprocess.run(
            [sys.executable, '-c', "import sys; sys.modules['numpy'] = None; sys.modules['gi'] = None; import dev, bench, bench_driver"],
            cwd=SCENE_DIR,
            env=self._base_env(),
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)

        err_proc = _run_dev('bench', 'editor', 'shot', str(self.root / 'saida.jpg'), '--json', env=self._base_env())
        self.assertEqual(err_proc.returncode, 1)
        self.assertEqual(err_proc.stdout.strip(), '')
        payload = json.loads(err_proc.stderr)
        self.assertFalse(payload['ok'])
        self.assertTrue({'entity', 'field', 'cause', 'fix'} <= payload['detail'].keys())

        help_proc = _run_dev('bench', 'editor', 'do', '--help', env=self._base_env())
        self.assertEqual(help_proc.returncode, 0, help_proc.stderr)
        for token in ('click X Y', 'drag X Y DX DY', 'key COMBO', 'sleep SEG', '1920x1080'):
            self.assertIn(token, help_proc.stdout)

    def test_no_foreign_names_or_pinned_dlss_version(self):
        for path in (SCENE_DIR / 'bench.py', SCENE_DIR / 'bench_driver.py'):
            text = path.read_text(encoding='utf-8')
            self.assertNotIn('umbra-ux', text)
            self.assertNotIn('310.9.16', text)

    def test_frames_with_and_without_medido_and_errors(self):
        csv_medido = self.root / 'medido.csv'
        csv_medido.write_text(
            'frame,medido,total_ms,gpu_ms\n'
            '0,0,99.0,88.0\n'
            '1,,77.0,66.0\n'
            '2,1,10.0,4.0\n'
            '3,1,30.0,6.0\n'
            '4,1,20.0,5.0\n',
            encoding='utf-8',
        )
        res = bench._cmd_frames(type('A', (), {'files': [csv_medido]})())
        self.assertTrue(res['ok'])
        info = res['files'][0]
        self.assertEqual(info['frames'], 3)
        self.assertEqual(info['stages']['total'], dict(p50=20.0, p99=30.0, count=3))
        self.assertEqual(info['stages']['gpu'], dict(p50=5.0, p99=6.0, count=3))

        csv_all = self.root / 'todos.csv'
        csv_all.write_text('cpu_ms\n1.5\n2.5\n3.5\n4.5\n', encoding='utf-8')
        res_all = bench._cmd_frames(type('A', (), {'files': [csv_all]})())
        self.assertEqual(res_all['files'][0]['frames'], 4)
        self.assertEqual(res_all['files'][0]['stages']['cpu']['p50'], 3.5)
        self.assertEqual(res_all['files'][0]['stages']['cpu']['p99'], 4.5)

        for bad in (self.root / 'nao-existe.csv',):
            with self.assertRaises(Invalid):
                bench._cmd_frames(type('A', (), {'files': [bad]})())
        for name, content in (
            ('sem_ms.csv', 'frame,medido\n1,1\n'),
            ('zero.csv', 'medido,total_ms\n0,10.0\n,12.0\n'),
            ('nan.csv', 'total_ms\n10.0\nabc\n'),
            ('inf.csv', 'total_ms\ninf\n'),
        ):
            path = self.root / name
            path.write_text(content, encoding='utf-8')
            with self.assertRaises(Invalid):
                bench._cmd_frames(type('A', (), {'files': [path]})())

    def test_sheet_creates_png_and_validates_inputs(self):
        img_a = self.root / 'antes.png'
        img_b = self.root / 'depois.png'
        img_c = self.root / 'detalhe.png'
        bytes_a = _make_png(120, 80, (200, 40, 40))
        img_a.write_bytes(bytes_a)
        img_b.write_bytes(_make_png(120, 80, (40, 180, 60)))
        img_c.write_bytes(_make_png(120, 80, (50, 90, 220)))
        out = self.root / 'prancha.png'

        res = bench._cmd_sheet(type('A', (), {'output': out, 'images': [img_a, img_b, img_c], 'columns': 2})())
        self.assertTrue(res['ok'])
        self.assertEqual((res['columns'], res['rows']), (2, 2))
        size = bench._read_png_size(out)
        self.assertIsNotNone(size)
        self.assertGreater(size[0], 120)
        self.assertGreater(size[1], 160)
        self.assertEqual(img_a.read_bytes(), bytes_a)

        with self.assertRaises(Invalid):
            bench._cmd_sheet(type('A', (), {'output': img_a, 'images': [img_a, img_b], 'columns': 2})())
        with self.assertRaises(Invalid):
            bench._cmd_sheet(type('A', (), {'output': out, 'images': [img_a], 'columns': 0})())

        real_which = shutil.which
        with patch('bench.shutil.which', side_effect=lambda name, **kw: None if name == 'ffmpeg' else real_which(name, **kw)):
            with self.assertRaises(Invalid) as ctx:
                bench._cmd_sheet(type('A', (), {'output': out, 'images': [img_a], 'columns': 1})())
        self.assertIn('ffmpeg', str(ctx.exception))
        self.assertIn('apt install ffmpeg', str(ctx.exception))

    def test_install_sets_mtime_older_than_engine_sources_and_dlss_glob(self):
        import project

        src_root = self.root / 'src_root'
        src = src_root / 'engine' / 'build'
        src_pkg = src_root / 'projeto' / '.umbra'
        dst, dst_pkg, ext = self.root / 'dst', self.root / 'dst_pkg', self.root / 'ext'
        for folder in (src, src_pkg, dst, dst_pkg, ext):
            folder.mkdir(parents=True)
        (src / 'vigilia-engine').write_bytes(b'NEW-BIN')
        (src / 'room.vert.spv').write_bytes(b'NEW-SPV')
        (src / 'libnvidia-ngx-dlss.so.999.1.2').write_bytes(b'NEW-DLSS')
        (src_pkg / 'casa.vig').write_bytes(b'NEW-CASA')
        (src_pkg / 'pacotes.json').write_text('{"formato":1,"pacotes":{}}', encoding='utf-8')

        external_file = ext / 'vigilia-engine'
        external_file.write_bytes(b'EXTERNAL-BIN')
        ext_stat_before = os.stat(external_file)

        (dst / 'vigilia-engine').symlink_to(external_file)
        (dst / 'room.vert.spv').write_bytes(b'OLD-SPV')
        old_mtime_ns = 1_700_000_000_000_000_000
        os.utime(dst / 'room.vert.spv', ns=(old_mtime_ns, old_mtime_ns))
        (dst_pkg / 'casa.vig').write_bytes(b'OLD-CASA')

        # Recusa montagem sem pacotes compatíveis.
        no_pkg = self.root / 'no_pkg'
        no_pkg.mkdir()
        (no_pkg / 'vigilia-engine').write_bytes(b'BIN')
        with patch.object(project, 'BUILD', dst_pkg):
            with self.assertRaises(Invalid):
                bench._cmd_install(type('A', (), {'source': no_pkg, 'into': dst, 'undo': False})())

            install_res = bench._cmd_install(type('A', (), {'source': src_root, 'into': dst, 'undo': False})())
        self.assertTrue(install_res['ok'])
        self.assertIn('libnvidia-ngx-dlss.so.999.1.2', install_res['installed'])
        self.assertEqual(install_res['packages_dest'], str(dst_pkg.resolve()))
        self.assertIn('casa.vig', install_res['installed_packages'])
        self.assertEqual((dst / 'vigilia-engine').read_bytes(), b'NEW-BIN')
        self.assertEqual((dst / 'libnvidia-ngx-dlss.so.999.1.2').read_bytes(), b'NEW-DLSS')
        self.assertEqual((dst_pkg / 'casa.vig').read_bytes(), b'NEW-CASA')
        self.assertFalse((dst / 'casa.vig').exists())

        # Alvo externo do symlink permanece intacto.
        ext_stat_after = os.stat(external_file)
        self.assertEqual(external_file.read_bytes(), b'EXTERNAL-BIN')
        self.assertEqual((ext_stat_after.st_ino, ext_stat_after.st_mtime_ns), (ext_stat_before.st_ino, ext_stat_before.st_mtime_ns))

        # Todos os arquivos instalados da engine ficam com data anterior à fonte mais antiga de engine/.
        min_engine_mtime = bench._older_than_engine_mtime_ns() + 60_000_000_000
        for name in install_res['installed']:
            self.assertLess(os.lstat(dst / name).st_mtime_ns, min_engine_mtime)

        undo_res = bench._cmd_install(type('A', (), {'source': None, 'into': dst, 'undo': True})())
        self.assertTrue(undo_res['ok'])
        self.assertTrue((dst / 'vigilia-engine').is_symlink())
        self.assertEqual(os.readlink(dst / 'vigilia-engine'), str(external_file))
        self.assertEqual((dst / 'room.vert.spv').read_bytes(), b'OLD-SPV')
        self.assertEqual(os.lstat(dst / 'room.vert.spv').st_mtime_ns, old_mtime_ns)
        self.assertEqual((dst_pkg / 'casa.vig').read_bytes(), b'OLD-CASA')
        self.assertFalse((dst_pkg / 'pacotes.json').exists())
        self.assertFalse((dst / 'libnvidia-ngx-dlss.so.999.1.2').exists())

    def test_install_rolls_back_on_partial_swap_failure(self):
        import project

        src_root = self.root / 'src_rb_root'
        src = src_root / 'engine' / 'build'
        src_pkg = src_root / 'projeto' / '.umbra'
        dst, dst_pkg, ext = self.root / 'dst_rb', self.root / 'dst_rb_pkg', self.root / 'ext_rb'
        for folder in (src, src_pkg, dst, dst_pkg, ext):
            folder.mkdir(parents=True)
        (src / 'vigilia-engine').write_bytes(b'NEW-BIN')
        (src / 'room.vert.spv').write_bytes(b'NEW-SPV')
        (src_pkg / 'casa.vig').write_bytes(b'NEW-CASA')

        ext_spv = ext / 'room.vert.spv'
        ext_spv.write_bytes(b'EXT-SPV')
        (dst / 'vigilia-engine').write_bytes(b'OLD-BIN')
        (dst / 'room.vert.spv').symlink_to(ext_spv)
        (dst_pkg / 'casa.vig').write_bytes(b'OLD-CASA')

        real_replace = os.replace
        calls = {'swaps': 0}

        def flaky_replace(a, b):
            if Path(b).parent in (dst, dst_pkg):
                calls['swaps'] += 1
                if calls['swaps'] == 3:
                    raise OSError('falha provocada')
            return real_replace(a, b)

        with patch.object(project, 'BUILD', dst_pkg), patch('bench.os.replace', side_effect=flaky_replace):
            with self.assertRaises(OSError):
                bench._cmd_install(type('A', (), {'source': src_root, 'into': dst, 'undo': False})())

        self.assertEqual(list(dst.glob('.bench-inst-*')), [])
        self.assertEqual(list(dst_pkg.glob('.bench-inst-*')), [])
        self.assertEqual((dst / 'vigilia-engine').read_bytes(), b'OLD-BIN')
        self.assertTrue((dst / 'room.vert.spv').is_symlink())
        self.assertEqual(os.readlink(dst / 'room.vert.spv'), str(ext_spv))
        self.assertEqual(ext_spv.read_bytes(), b'EXT-SPV')
        self.assertEqual((dst_pkg / 'casa.vig').read_bytes(), b'OLD-CASA')

    def test_install_refuses_when_editor_process_is_open(self):
        fake_editor = subprocess.Popen(
            [sys.executable, '-c', 'import time; time.sleep(30)', str(bench.ENGINE / 'scene' / 'editor.py')],
            start_new_session=True,
        )
        self.addCleanup(lambda: (fake_editor.terminate(), fake_editor.wait(timeout=5)) if fake_editor.poll() is None else None)
        # Este teste precisa do detector real de processos, então desfaz o patch do setUp.
        self.open_patch.stop()

        src = self.root / 'src_blocked'
        src.mkdir()
        (src / 'vigilia-engine').write_bytes(b'DUMMY')

        build_before = {p.name: os.lstat(p).st_mtime_ns for p in bench.BUILD.iterdir()}
        with self.assertRaises(Invalid) as ctx:
            bench._cmd_install(type('A', (), {'source': src, 'into': None, 'undo': False})())
        self.assertIn(str(fake_editor.pid), str(ctx.exception))
        build_after = {p.name: os.lstat(p).st_mtime_ns for p in bench.BUILD.iterdir()}
        self.assertEqual(build_before, build_after)

    def test_unified_cmd_build_side_and_commit(self):
        fake_engine = self.root / 'fake_engine'
        (fake_engine / 'src/actors').mkdir(parents=True)
        (fake_engine / 'src/actors/actors.cpp').write_bytes(b'WORKTREE')
        (fake_engine / 'CMakeLists.txt').write_bytes(b'# cmake\n')

        recorded = []

        def fake_run(cmd, **_kwargs):
            recorded.append(cmd)
            if cmd[:3] == ['git', '-C', str(bench.ROOT)] and 'rev-parse' in cmd:
                if 'revisao-inexistente-xyz^{commit}' in cmd:
                    return subprocess.CompletedProcess(cmd, 128, stdout='', stderr='bad rev')
                return subprocess.CompletedProcess(cmd, 0, stdout='a' * 40 + '\n', stderr='')
            if cmd[:3] == ['git', '-C', str(bench.ROOT)] and 'show' in cmd:
                if 'arquivo-inexistente.cpp' in cmd[-1]:
                    return subprocess.CompletedProcess(cmd, 128, stdout=b'', stderr=b'missing')
                return subprocess.CompletedProcess(cmd, 0, stdout=b'HEAD-CONTENT', stderr=b'')
            if cmd[:3] == ['git', '-C', str(bench.ROOT)] and 'archive' in cmd:
                tar_bytes = _make_tar_engine({
                    'engine/CMakeLists.txt': b'# cmake\n',
                    'engine/src/actors/actors.cpp': b'COMMIT-SRC',
                })
                return subprocess.CompletedProcess(cmd, 0, stdout=tar_bytes, stderr=b'')
            if cmd[0] == 'cmake' and '-S' in cmd:
                return subprocess.CompletedProcess(cmd, 0, stdout='', stderr='')
            if cmd[:2] == ['cmake', '--build']:
                bdir = Path(cmd[2])
                bdir.mkdir(parents=True, exist_ok=True)
                (bdir / 'vigilia-engine').write_bytes(b'BIN')
                (bdir / 'room.vert.spv').write_bytes(b'SPV')
                return subprocess.CompletedProcess(cmd, 0, stdout='', stderr='')
            if len(cmd) >= 3 and str(cmd[1]).endswith('pack.py'):
                if 'make_casa' in _kwargs.get('env', {}).get('FAKE_MODE', ''):
                    umbra = Path(_kwargs['env']['UMBRA_PROJECT']) / '.umbra'
                    umbra.mkdir(parents=True, exist_ok=True)
                    (umbra / 'casa.vig').write_bytes(b'CASA')
                return subprocess.CompletedProcess(cmd, 0, stdout='', stderr='')
            raise AssertionError(f'comando inesperado: {cmd}')

        real_which = shutil.which
        empty_build = self.root / 'empty_build'
        empty_build.mkdir()
        with patch.object(bench, 'ENGINE', fake_engine), \
                patch.object(bench, 'BUILD', empty_build), \
                patch('bench.shutil.which', side_effect=lambda name, **kw: f'/usr/bin/{name}' if name in ('cmake', 'ninja', 'git') else real_which(name, **kw)), \
                patch('bench.subprocess.run', side_effect=fake_run):
            # Modo sem --commit sincroniza ENGINE, aplica --head e gera pacotes em work/projeto/.umbra.
            out_side = self.root / 'side_out'
            with patch('bench._sdk_env', return_value={'FAKE_MODE': 'make_casa', 'PATH': os.environ.get('PATH', '')}):
                res_side = bench._cmd_build(type('A', (), {'commit': None, 'head': ['actors.cpp'], 'out': out_side})())
            self.assertTrue(res_side['ok'])
            self.assertEqual(res_side['mode'], 'side')
            self.assertTrue(res_side['packages_built'])
            self.assertEqual(res_side['packages'], ['casa.vig'])
            self.assertEqual(res_side['packages_dir'], str(out_side / 'projeto' / '.umbra'))
            self.assertEqual((out_side / 'engine' / 'src/actors/actors.cpp').read_bytes(), b'HEAD-CONTENT')

            # Modo --commit sem casa.vig falha.
            out_commit_fail = self.root / 'commit_fail'
            with self.assertRaises(Invalid) as ctx_fail:
                bench._cmd_build(type('A', (), {'commit': 'HEAD', 'head': None, 'out': out_commit_fail})())
            self.assertIn('casa.vig', str(ctx_fail.exception))

            # Modo --commit com casa.vig retorna packages_built=True.
            out_commit_ok = self.root / 'commit_ok'
            with patch('bench._sdk_env', return_value={'FAKE_MODE': 'make_casa', 'PATH': os.environ.get('PATH', '')}):
                res_commit = bench._cmd_build(type('A', (), {'commit': 'HEAD', 'head': None, 'out': out_commit_ok})())
            self.assertTrue(res_commit['ok'])
            self.assertEqual(res_commit['mode'], 'commit')
            self.assertTrue(res_commit['packages_built'])
            self.assertEqual(res_commit['packages'], ['casa.vig'])

            # Erros básicos de argumentos.
            with self.assertRaises(Invalid):
                bench._cmd_build(type('A', (), {'commit': 'revisao-inexistente-xyz', 'head': None, 'out': None})())
            with self.assertRaises(Invalid):
                bench._cmd_build(type('A', (), {'commit': None, 'head': ['arquivo-inexistente.cpp'], 'out': self.root / 'bad_head'})())
            with self.assertRaises(Invalid):
                bench._cmd_build(type('A', (), {'commit': None, 'head': None, 'out': bench.BUILD})())

    def test_prepare_editor_sandbox_and_tela_only_lock(self):
        ext_scene = self.root / 'ext_scene'
        (ext_scene / 'plantas').mkdir(parents=True)
        plan_bytes = b'{"rooms":[]}'
        (ext_scene / 'plantas' / 'teste.json').write_bytes(plan_bytes)
        district_file = ext_scene / 'bairro.json'
        district_file.write_text(
            json.dumps(dict(buildings=[dict(id='X', classification='playable', plan='plantas/teste.json')])),
            encoding='utf-8',
        )

        fake_root = self.root / 'fake_root'
        fake_build = fake_root / 'engine' / 'build'
        fake_packages = fake_root / 'projeto' / '.umbra'
        fake_build.mkdir(parents=True)
        fake_packages.mkdir(parents=True)
        (fake_build / 'vigilia-engine').write_bytes(b'BIN')
        (fake_build / 'room.vert.spv').write_bytes(b'SPV')
        (fake_packages / 'casa.vig').write_bytes(b'CASA')
        package = Path('ocorrencias/vig-900/casa.vig')
        (fake_packages / package).parent.mkdir(parents=True)
        (fake_packages / package).write_bytes(b'DO JOGO')

        # Montagem sem projeto/.umbra compatível é recusada.
        incomplete_build = self.root / 'incomplete_build'
        incomplete_build.mkdir()
        (incomplete_build / 'vigilia-engine').write_bytes(b'BIN')
        with self.assertRaises(Invalid):
            bench._prepare_editor_sandbox(
                self.root / 'sandbox_fail', district_file, '--district', incomplete_build
            )

        # O cache real pesa gigabytes; a montagem falsa também faz o papel de engine/build.
        with patch('bench.BUILD', fake_build):
            repo_engine, repo_build, scene_copy = bench._prepare_editor_sandbox(
                self.root / 'sandbox', district_file, '--district', fake_build
            )
        self.assertTrue(scene_copy.is_file() and not scene_copy.is_symlink())
        repo_project = repo_engine.parent / 'projeto'
        repo_packages = repo_project / '.umbra'
        copied_plan = repo_project / 'cenas' / 'plantas' / 'teste.json'
        self.assertTrue(copied_plan.is_file() and not copied_plan.is_symlink())
        self.assertEqual(copied_plan.read_bytes(), plan_bytes)
        manifest_copy = repo_project / 'projeto.json'
        self.assertTrue(manifest_copy.is_file() and not manifest_copy.is_symlink())
        self.assertTrue((repo_project / 'cenas' / 'imports').is_dir() and not (repo_project / 'cenas' / 'imports').is_symlink())
        import project
        if project.VEHICLE:
            vehicle = repo_project / 'modelos' / project.VEHICLE.relative_to(project.MODELS.resolve())
            original = project.VEHICLE.read_bytes()
            self.assertEqual(vehicle.read_bytes(), original)
            self.assertTrue(vehicle.resolve().is_relative_to(repo_project))
            bench._safe_write_bytes(vehicle, b'{}')
            self.assertEqual(project.VEHICLE.read_bytes(), original)
        original_manifest = (project.ROOT / 'projeto.json').read_bytes()
        manifest_copy.write_text('{"nome": "copia"}', encoding='utf-8')
        self.assertEqual((project.ROOT / 'projeto.json').read_bytes(), original_manifest)
        self.assertTrue((repo_build / 'vigilia-engine').is_file() and not (repo_build / 'vigilia-engine').is_symlink())
        # casa.vig fica em projeto/.umbra (hardlink quando no mesmo FS) e editor.py permanece sem remendo.
        casa_copy = repo_packages / 'casa.vig'
        self.assertFalse((repo_build / 'casa.vig').exists())
        self.assertTrue(casa_copy.is_file() and not casa_copy.is_symlink())
        if os.stat(fake_packages / 'casa.vig').st_dev == os.stat(casa_copy).st_dev:
            self.assertEqual(os.stat(fake_packages / 'casa.vig').st_ino, os.stat(casa_copy).st_ino)
        self.assertEqual(
            (repo_engine / 'scene' / 'editor.py').read_bytes(),
            (bench.ENGINE / 'scene' / 'editor.py').read_bytes(),
        )

        # Preparar uma ocorrência na sessão troca o pacote dela; o do jogo fica.
        bench._safe_write_bytes(repo_packages / package, b'DA SESSAO')
        self.assertEqual((fake_packages / package).read_bytes(), b'DO JOGO')

        # O projeto inteiro vai para a sessão, menos o módulo nativo e o que é oculto.
        source = self.root / 'projeto_modulo'
        files = {'projeto.json': json.dumps({'nome': 'Prova', 'planta': 'plan.json', 'modulo': 'prova'}).encode(),
                 'cenas/plan.json': plan_bytes, 'inteligencia/perfis.json': b'{}',
                 'superficies/solo/bioma.json': b'{"a": 1}', 'conjuntos.json': b'{"b": 1}', '.oculto/x': b'x'}
        for name, data in files.items():
            (source / name).parent.mkdir(parents=True, exist_ok=True)
            (source / name).write_bytes(data)
        (fake_packages / 'clima').mkdir()
        (fake_packages / 'clima' / 'panoramas.json').write_bytes(b'{"c": 1}')
        with patch('bench.BUILD', fake_build), patch.dict(os.environ, UMBRA_PROJECT=str(source)):
            engine_copy, _, _ = bench._prepare_editor_sandbox(
                self.root / 'sandbox_modulo', district_file, '--district', fake_build
            )
        copied = engine_copy.parent / 'projeto'
        self.assertEqual(json.loads((copied / 'projeto.json').read_bytes()), {'nome': 'Prova', 'planta': 'plan.json'})
        for name in ('inteligencia/perfis.json', 'superficies/solo/bioma.json', 'conjuntos.json'):
            self.assertEqual((copied / name).read_bytes(), files[name], name)
            bench._safe_write_bytes(copied / name, b'DA SESSAO')
        self.assertEqual((copied / '.umbra' / 'clima' / 'panoramas.json').read_bytes(), b'{"c": 1}')
        self.assertFalse((copied / '.oculto').exists())
        self.assertEqual({name: (source / name).read_bytes() for name in files}, files)

        # _cmd_editor_start deve travar apenas ('tela',).
        captured_locks = []

        def stop_at_lock(*names):
            captured_locks.append(names)
            raise RuntimeError('parada-intencional-teste')

        with patch('bench._find_gi_python', return_value=sys.executable), \
                patch('bench._require_tool', return_value='/bin/true'), \
                patch('bench._prepare_editor_sandbox', return_value=(repo_engine, repo_build, scene_copy)), \
                patch('bench.subprocess.run', return_value=subprocess.CompletedProcess([], 0)), \
                patch('bench._open_lock_fds', side_effect=stop_at_lock):
            with self.assertRaisesRegex(RuntimeError, 'parada-intencional-teste'):
                bench._cmd_editor_start(type('A', (), {'district': district_file, 'plan': None, 'build': fake_build})())
        self.assertEqual(captured_locks, [('tela',)])

    def test_safe_write_guards_and_editor_stop_and_clean(self):
        target = self.root / 'orig.bin'
        target.write_bytes(b'ORIGINAL')
        link = self.root / 'link.bin'
        link.symlink_to(target)
        hard = self.root / 'hard.bin'
        os.link(target, hard)

        self.assertIsNotNone(bench._unsafe_write_reason(link))
        self.assertIsNotNone(bench._unsafe_write_reason(hard))
        with self.assertRaises(Invalid):
            bench._assert_writable(link, 'teste', 'campo')
        with self.assertRaises(Invalid):
            bench._assert_writable(hard, 'teste', 'campo')

        replacement = self.root / 'new.bin'
        replacement.write_bytes(b'SUBSTITUTO')
        bench._safe_copy_file(replacement, link)
        bench._safe_copy_file(replacement, hard)
        self.assertEqual(target.read_bytes(), b'ORIGINAL')
        self.assertEqual(link.read_bytes(), b'SUBSTITUTO')
        self.assertEqual(hard.read_bytes(), b'SUBSTITUTO')

        real_which = shutil.which
        for binary, package in (('gnome-shell', 'gnome-shell'), ('dbus-daemon', 'dbus-daemon')):
            with patch('bench.shutil.which', side_effect=lambda name, **kw: None if name == binary else real_which(name, **kw)):
                with self.assertRaises(Invalid) as ctx:
                    bench._cmd_editor_start(type('A', (), {'district': None, 'plan': None, 'build': None})())
            self.assertIn(binary, str(ctx.exception))
            self.assertIn(f'sudo apt install {package}', str(ctx.exception))

        with self.assertRaises(Invalid):
            bench._cmd_editor_do(type('A', (), {'actions': ['ping']})())
        with self.assertRaises(Invalid):
            bench._cmd_editor_shot(type('A', (), {'output': self.root / 'x.png'})())
        self.assertTrue(bench._cmd_editor_stop(None)['ok'])

        target_proc = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)'], start_new_session=True)
        bystander = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)'], start_new_session=True)
        self.addCleanup(lambda: (target_proc.kill(), target_proc.wait(timeout=5)) if target_proc.poll() is None else None)
        self.addCleanup(lambda: (bystander.terminate(), bystander.wait(timeout=5)) if bystander.poll() is None else None)

        session_file = bench._editor_session_file()
        session_file.parent.mkdir(parents=True, exist_ok=True)
        record = bench._process_record('sleep', target_proc.pid)
        reused = bench._process_record('sleep', bystander.pid)
        reused['start'] -= 1
        # Depois de desligar o computador, os números guardados são de outros programas.
        session_file.write_text(json.dumps(dict(boot='outro', procs=[record])), encoding='utf-8')
        self.assertEqual(bench._cmd_editor_stop(None)['stopped'], [])
        self.assertIsNone(target_proc.poll())

        session_file.write_text(json.dumps(dict(boot=bench._boot_id(), socket=str(self.root / 'drv.sock'),
                                                procs=[record, reused])), encoding='utf-8')
        self.assertEqual([item['pid'] for item in bench._cmd_editor_stop(None)['stopped']], [target_proc.pid])
        self.assertIsNotNone(target_proc.wait(timeout=5))
        self.assertIsNone(bystander.poll())

        locks_dir = bench._locks_dir()
        locks_dir.mkdir(parents=True, exist_ok=True)
        for lock_name in ('compila.lock', 'gpu.lock', 'tela.lock'):
            (locks_dir / lock_name).write_text('', encoding='utf-8')
        neighbor = locks_dir / 'vizinho.txt'
        neighbor.write_text('fica', encoding='utf-8')
        (bench._bench_dir() / 'lixo').mkdir(parents=True, exist_ok=True)
        (bench._bench_dir() / 'lixo' / 'a.txt').write_text('vai', encoding='utf-8')

        self.assertTrue(bench._cmd_clean(None)['ok'])
        self.assertFalse(bench._bench_dir().exists())
        for lock_name in ('compila.lock', 'gpu.lock', 'tela.lock'):
            self.assertTrue((locks_dir / lock_name).exists())
        self.assertEqual(neighbor.read_text(encoding='utf-8'), 'fica')

        # Validação de teclas do driver extraído.
        self.assertEqual(bench_driver.ks('f12'), 0xffc9)
        with self.assertRaises(ValueError):
            bench_driver.ks('tecla_inexistente')


if __name__ == '__main__':
    unittest.main()
