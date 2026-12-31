"""Bancada de prova isolada: compilação à parte, instalação reversível, editor virtual, pranchas e quadros."""
import argparse
from contextlib import contextmanager
import csv, errno, fcntl, hashlib, io, json, math, os
from pathlib import Path
import shutil, signal, socket, stat, struct, subprocess, sys, sysconfig, tarfile, tempfile, time
from uuid import uuid4

import bench_driver
import project
from structure import Invalid

ENGINE, ROOT = Path(__file__).resolve().parents[1], Path(__file__).resolve().parents[2]
BUILD = ENGINE / 'build'
FONT = ENGINE / 'assets' / 'Fonts' / 'NotoSans-Regular.ttf'
WAYLAND_DISPLAY, MAX_JOBS = 'vigilia-bench', 3
LOCK_NAMES = ('compila', 'gpu', 'tela')
FETCHCONTENT_DEPS = ('IMGUI', 'JSON', 'JOLT', 'MESHOPTIMIZER')
ENGINE_FILES = ('vigilia-engine', 'umbra-menu', 'libdaylight.so')
PROJECT_PACKAGE_FILES = ('casa.vig', 'casa.edit.json', 'casa.estrutura', 'casa.studio', 'casa.sectors', 'casa.texhi', 'audio.pack', 'audio_credits.txt',
                         'elenco.vig', 'movimento.vig', 'elenco_creditos.txt', 'pacotes.json')
EDITOR_ENGINE_LINKS = ('dlss', 'libdaylight.so', 'CMakeCache.txt')
DLSS_GLOB, PNG_MAGIC = 'libnvidia-ngx-dlss.so.*', b'\x89PNG\r\n\x1a\n'

_sdk_dir = lambda: Path(os.environ['VIGILIA_SDK']) if os.environ.get('VIGILIA_SDK') else Path.home() / '.local/share/vigilia-sdk'
_cache_dir = lambda: (Path(os.environ['XDG_CACHE_HOME']) if os.environ.get('XDG_CACHE_HOME') else Path.home() / '.cache') / 'vigilia'
_bench_dir = lambda: _cache_dir() / 'bench'
_locks_dir = _cache_dir
_editor_session_file = lambda: _bench_dir() / 'editor' / 'session.json'
_tail_text = lambda text, lines=40: '\n'.join(text.splitlines()[-lines:])
_log_tail = lambda path, lines=40: _tail_text(path.read_text(encoding='utf-8', errors='replace'), lines) if path.is_file() else ''
_backup_dir_for = lambda dest: _bench_dir() / 'backup' / hashlib.sha256(str(dest).encode('utf-8')).hexdigest()[:16]
_boot_id = lambda: Path('/proc/sys/kernel/random/boot_id').read_text(encoding='ascii').strip()
_escape_drawtext = lambda text: text.replace('\\', '\\\\').replace(':', '\\:').replace("'", "\\'").replace('%', '\\%').replace(',', '\\,')


def _prepend_env(env: dict[str, str], key: str, entries: list[Path]):
    if prefix := [str(e) for e in entries if e.is_dir()]:
        env[key] = ':'.join(prefix + [item for item in env.get(key, '').split(':') if item])


def _sdk_env(base=None) -> dict[str, str]:
    env, sdk = dict(base if base is not None else os.environ), _sdk_dir()
    multiarch = sysconfig.get_config_var('MULTIARCH') or 'x86_64-linux-gnu'
    if (sdk / 'usr').is_dir():
        _prepend_env(env, 'PATH', [sdk / 'bake/bin', sdk / 'tool/cmake/data/bin', sdk / 'usr/bin'])
        _prepend_env(env, 'CMAKE_PREFIX_PATH', [sdk / 'usr'])
        _prepend_env(env, 'LD_LIBRARY_PATH', [sdk / 'usr/lib' / multiarch])
        _prepend_env(env, 'VK_ADD_LAYER_PATH', [sdk / 'usr/share/vulkan/explicit_layer.d'])
    if (sdk / 'slang/bin').is_dir():
        _prepend_env(env, 'PATH', [sdk / 'slang/bin'])
    env['PYTHONDONTWRITEBYTECODE'] = '1'
    return env


def _close_fds(fds: list[int]):
    for fd in reversed(fds):
        try: os.close(fd)
        except OSError: pass


def _open_lock_fds(*names) -> list[int]:
    order, locks_dir, fds = {n: i for i, n in enumerate(LOCK_NAMES)}, _locks_dir(), []
    locks_dir.mkdir(parents=True, exist_ok=True)
    try:
        for name in sorted(set(names), key=lambda item: (order.get(item, len(order)), item)):
            fd = os.open(locks_dir / f'{name}.lock', os.O_CREAT | os.O_APPEND | os.O_WRONLY, 0o644)
            os.set_inheritable(fd, True); fcntl.flock(fd, fcntl.LOCK_EX); fds.append(fd)
        return fds
    except BaseException:
        _close_fds(fds); raise


@contextmanager
def _lock(*names):
    fds = _open_lock_fds(*names)
    try: yield
    finally: _close_fds(fds)


def _guard(function):
    def handler(args):
        try: return function(args)
        except Invalid as error: return dict(ok=False, error=str(error), detail=error.detail)
    return handler


def _require_tool(binary: str, package: str, entity: str, field: str, env=None) -> str:
    if not (found := shutil.which(binary, path=(env if env is not None else os.environ).get('PATH'))):
        raise Invalid(entity, field, f'{binary} não encontrado', f'Instale com: sudo apt install {package}')
    return found


def _find_gi_python(entity: str, field: str) -> str:
    probe = 'import gi; gi.require_version("Gio","2.0"); from gi.repository import Gio, GLib'
    for py in dict.fromkeys(item for item in ('/usr/bin/python3', shutil.which('python3'), sys.executable) if item):
        try:
            if subprocess.run([py, '-c', probe], capture_output=True, text=True, timeout=10).returncode == 0:
                return py
        except (OSError, subprocess.SubprocessError):
            continue
    raise Invalid(entity, field, 'python3 com PyGObject (gi) não encontrado', 'Instale com: sudo apt install python3-gi gir1.2-glib-2.0')


def _sdk_python() -> str:
    c = _sdk_dir() / 'bake/bin/python3'
    return str(c) if c.is_file() and os.access(c, os.X_OK) else sys.executable


def _unsafe_write_reason(path: Path) -> str | None:
    try: st = os.lstat(path)
    except FileNotFoundError: return None
    if stat.S_ISLNK(st.st_mode): return 'é um atalho simbólico'
    return 'é um hardlink compartilhado' if stat.S_ISREG(st.st_mode) and st.st_nlink > 1 else None


def _assert_writable(path: Path, entity: str, field: str):
    if (reason := _unsafe_write_reason(path)) is not None:
        raise Invalid(entity, field, f'{path} {reason}', 'Não grave diretamente em atalhos ou hardlinks.')


def _stage_copy(src: Path, dst_dir: Path, prefix: str = '.bench-tmp-', *,
                mode: int | None = None, mtime_ns: int | None = None, preserve_mtime: bool = True) -> Path:
    dst_dir.mkdir(parents=True, exist_ok=True)
    tmp_path = None
    try:
        src_stat = os.stat(src)
        with open(src, 'rb') as source, tempfile.NamedTemporaryFile(dir=dst_dir, prefix=prefix, delete=False) as temp:
            tmp_path = Path(temp.name); shutil.copyfileobj(source, temp)
        os.chmod(tmp_path, mode) if mode is not None else shutil.copymode(src, tmp_path)
        if mtime_ns is not None: os.utime(tmp_path, ns=(mtime_ns, mtime_ns))
        elif preserve_mtime: os.utime(tmp_path, ns=(src_stat.st_atime_ns, src_stat.st_mtime_ns))
        return tmp_path
    except BaseException:
        if tmp_path is not None: tmp_path.unlink(missing_ok=True)
        raise


def _replace_atomic(tmp_path: Path, dst: Path):
    try: os.replace(tmp_path, dst)
    except BaseException:
        tmp_path.unlink(missing_ok=True); raise


def _safe_copy_file(src: Path, dst: Path, *, mode: int | None = None, mtime_ns: int | None = None, preserve_mtime: bool = True):
    _replace_atomic(_stage_copy(src, dst.parent, mode=mode, mtime_ns=mtime_ns, preserve_mtime=preserve_mtime), dst)


def _safe_write_bytes(path: Path, data: bytes):
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix='.bench-tmp-', delete=False) as temp:
            tmp_path = Path(temp.name); temp.write(data)
        _replace_atomic(tmp_path, path)
    except BaseException:
        if tmp_path is not None: tmp_path.unlink(missing_ok=True)
        raise


def _safe_write_text(path: Path, text: str):
    _safe_write_bytes(path, text.encode('utf-8'))


def _safe_symlink(link_path: Path, target: Path | str):
    link_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_link = link_path.parent / f'.bench-link-{os.getpid()}-{uuid4().hex[:8]}'
    try:
        os.symlink(str(target), tmp_link); _replace_atomic(tmp_link, link_path)
    except BaseException:
        tmp_link.unlink(missing_ok=True); raise


def _hardlink_or_copy(src: Path, dst: Path):
    dst.parent.mkdir(parents=True, exist_ok=True)
    try: os.link(src, dst)
    except OSError as error:
        if error.errno == errno.EXDEV: _safe_copy_file(src, dst)
        else: raise


def _hardlink_tree_readonly(src_dir: Path, dst_dir: Path):
    source_root = src_dir.resolve()
    dst_dir.mkdir(parents=True, exist_ok=True)
    for current, _dirs, files in os.walk(source_root):
        target_dir = dst_dir / Path(current).relative_to(source_root)
        target_dir.mkdir(parents=True, exist_ok=True)
        for name in files:
            if not os.path.lexists(dst_file := target_dir / name):
                _hardlink_or_copy(Path(current) / name, dst_file)


def _resolve_build_dir(path: Path, entity: str, field: str) -> Path:
    for c in (path, path / 'engine' / 'build'):
        if c.is_dir() and ((c / 'vigilia-engine').exists() or any(c.glob('*.spv'))): return c
    raise Invalid(entity, field, f'pasta de montagem inválida: {path}', 'Informe uma pasta com vigilia-engine ou *.spv.')


def _find_source_packages(src_root: Path, src_build: Path) -> Path | None:
    candidates = [src_root / 'projeto' / '.umbra']
    if len(src_build.parents) >= 2:
        candidates.append(src_build.parents[1] / 'projeto' / '.umbra')
    for candidate in candidates:
        if candidate.is_dir():
            return candidate
    return None


def _parse_cmake_cache(path: Path) -> dict[str, str]:
    values = {}
    if path.is_file():
        for raw in path.read_text(encoding='utf-8', errors='replace').splitlines():
            line = raw.strip()
            if line and not line.startswith(('#', '//')) and '=' in line:
                left, value = line.split('=', 1); values[left.split(':', 1)[0]] = value
    return values


def _files_equal(src: Path, dst: Path) -> bool:
    try: s, d = os.stat(src), os.lstat(dst)
    except OSError: return False
    if not stat.S_ISREG(d.st_mode) or s.st_size != d.st_size: return False
    with open(src, 'rb') as first, open(dst, 'rb') as second:
        while chunk := first.read(65536):
            if chunk != second.read(65536): return False
    return True


def _sync_tree(src_dir: Path, dst_dir: Path, *, exclude_top: set[str] | None = None):
    excluded, expected_dirs, expected_files = exclude_top or set(), {Path('.')}, set()
    dst_dir.mkdir(parents=True, exist_ok=True)
    for current, dirs, files in os.walk(src_dir):
        rel = Path(current).relative_to(src_dir)
        dirs[:] = [n for n in dirs if n != '__pycache__' and not (rel == Path('.') and n in excluded)]
        for name in dirs:
            expected_dirs.add(rel / name); (dst_dir / rel / name).mkdir(parents=True, exist_ok=True)
        for name in files:
            if name.endswith('.pyc'): continue
            expected_files.add(rel_file := rel / name)
            src_file, dst_file = Path(current) / name, dst_dir / rel_file
            if not (os.path.lexists(dst_file) and _unsafe_write_reason(dst_file) is None and _files_equal(src_file, dst_file)):
                _safe_copy_file(src_file, dst_file)
    for current, dirs, files in os.walk(dst_dir, topdown=False):
        rel = Path(current).relative_to(dst_dir)
        if rel != Path('.') and rel.parts[0] in excluded: continue
        for name in files:
            if not name.endswith('.pyc') and not (rel == Path('.') and name in excluded) and (rel / name) not in expected_files:
                (dst_dir / rel / name).unlink(missing_ok=True)
        for name in dirs:
            if name != '__pycache__' and not (rel == Path('.') and name in excluded) and (rel / name) not in expected_dirs:
                shutil.rmtree(dst_dir / rel / name, ignore_errors=True)


def _normalize_head_path(arg: str) -> str:
    clean = arg.replace('\\', '/').lstrip('./')
    if clean.startswith('engine/'):
        return clean
    if '/' not in clean and clean != 'CMakeLists.txt':
        matches = [p for p in (ENGINE / 'src').rglob('*') if p.name == clean and p.is_file()]
        if len(matches) > 1:
            raise Invalid('bench.build', 'head', f'nome ambíguo: {arg}', 'Informe o caminho a partir de engine/.')
        if matches:
            return 'engine/' + matches[0].relative_to(ENGINE).as_posix()
    return f'engine/{clean}'


def _apply_head_files(head_args: list[str], src_engine: Path):
    if not head_args: return
    _require_tool('git', 'git', 'bench.build', 'git')
    for arq in head_args:
        git_path = _normalize_head_path(arq)
        result = subprocess.run(['git', '-C', str(ROOT), 'show', f'HEAD:{git_path}'], capture_output=True)
        if result.returncode != 0:
            raise Invalid('bench.build', 'head', f'arquivo ausente em HEAD: {arq}', 'Informe um arquivo presente no último commit.')
        rel = Path(git_path)
        if rel.parts[0] != 'engine' or len(rel.parts) < 2:
            raise Invalid('bench.build', 'head', f'arquivo fora de engine/: {arq}', 'Informe um arquivo dentro de engine/.')
        dst = src_engine / Path(*rel.parts[1:])
        if not (dst.is_file() and _unsafe_write_reason(dst) is None and dst.read_bytes() == result.stdout):
            _safe_write_bytes(dst, result.stdout)


def _find_reuse_deps(cmake_cache: dict[str, str]) -> dict[str, Path]:
    found = {}
    for name in FETCHCONTENT_DEPS:
        local, cached = (BUILD / '_deps' / f'{name.lower()}-src').resolve(), cmake_cache.get(f'FETCHCONTENT_SOURCE_DIR_{name}')
        if local.is_dir(): found[name] = local
        elif cached and Path(cached).is_dir(): found[name] = Path(cached)
    return found


def _extract_tar_safely(raw_tar: bytes, dest: Path):
    dest_resolved = dest.resolve()
    with tarfile.open(fileobj=io.BytesIO(raw_tar), mode='r:') as archive:
        for member in archive.getmembers():
            if member.issym() or member.islnk() or member.isdev():
                raise Invalid('bench.build', 'commit', f'entrada não suportada no arquivo git: {member.name}', 'Links ou dispositivos não permitidos.')
            target = (dest_resolved / member.name).resolve()
            if target != dest_resolved and not target.is_relative_to(dest_resolved):
                raise Invalid('bench.build', 'commit', f'caminho inválido no arquivo git: {member.name}', 'Extração cancelada por segurança.')
        archive.extractall(dest_resolved, filter='data')


def _cmd_build(args) -> dict:
    commit_sha = None
    if args.commit is not None:
        _require_tool('git', 'git', 'bench.build', 'git')
        rev = subprocess.run(['git', '-C', str(ROOT), 'rev-parse', '--verify', f'{args.commit}^{{commit}}'], capture_output=True, text=True)
        if rev.returncode != 0:
            raise Invalid('bench.build', 'commit', f'revisão git inválida: {args.commit}', 'Informe um commit, tag ou branch existente.')
        commit_sha, work = rev.stdout.strip(), (args.out.resolve() if args.out else (_bench_dir() / 'commit'))
    else:
        work = args.out.resolve() if args.out else (_bench_dir() / 'side')
    if work == BUILD.resolve() or work.is_relative_to(BUILD.resolve()):
        raise Invalid('bench.build', 'out', 'a pasta de trabalho não pode estar em engine/build', 'Informe outra pasta em --out.')
    work.mkdir(parents=True, exist_ok=True)
    src_engine, build_dir = work / 'engine', work / 'engine' / 'build'

    if commit_sha is not None:
        staging = work / f'.export-{os.getpid()}'
        shutil.rmtree(staging, ignore_errors=True); staging.mkdir(parents=True, exist_ok=True)
        try:
            arch = subprocess.run(['git', '-C', str(ROOT), 'archive', commit_sha, 'engine'], capture_output=True)
            if arch.returncode != 0:
                raise Invalid('bench.build', 'commit', f'falha ao exportar {commit_sha}: {arch.stderr.decode(errors="replace").strip()}', 'Confira se engine existe na revisão.')
            _extract_tar_safely(arch.stdout, staging)
            if not (staging / 'engine').is_dir():
                raise Invalid('bench.build', 'commit', 'diretório engine ausente na revisão exportada', 'Escolha um commit com engine/.')
            if not src_engine.exists(): os.replace(staging / 'engine', src_engine)
            else: _sync_tree(staging / 'engine', src_engine, exclude_top={'build'})
        finally:
            shutil.rmtree(staging, ignore_errors=True)
    else:
        _sync_tree(ENGINE, src_engine, exclude_top={'build', '__pycache__'})

    _apply_head_files(args.head or [], src_engine)
    (build_dir / 'dev').mkdir(parents=True, exist_ok=True)
    if (BUILD / 'dev' / 'bake-cache').is_dir() and not (build_dir / 'dev' / 'bake-cache').exists():
        _hardlink_tree_readonly(BUILD / 'dev' / 'bake-cache', build_dir / 'dev' / 'bake-cache')
    if (BUILD / 'dlss').is_dir() and not (build_dir / 'dlss').exists():
        shutil.copytree((BUILD / 'dlss').resolve(), build_dir / 'dlss')

    env = _sdk_env()
    _require_tool('cmake', 'cmake', 'bench.build', 'cmake', env=env)
    _require_tool('ninja', 'ninja-build', 'bench.build', 'ninja', env=env)
    cache = _parse_cmake_cache(BUILD / 'CMakeCache.txt')
    cmake_args = ['cmake', '-S', str(src_engine), '-B', str(build_dir), '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
                  '-DVIGILIA_DEVELOPMENT=ON']
    if (build_dir / 'dlss').is_dir(): cmake_args.append('-DVIGILIA_DLSS=ON')
    cmake_args.extend(f'-DFETCHCONTENT_SOURCE_DIR_{k}={v}' for k, v in _find_reuse_deps(cache).items())
    if (blender := cache.get('BLENDER_EXECUTABLE')) and Path(blender).is_file(): cmake_args.append(f'-DBLENDER_EXECUTABLE={blender}')

    work_project = work / 'projeto'
    packages_dir = work_project / '.umbra'
    work_project.mkdir(parents=True, exist_ok=True)
    for entry in project.ROOT.iterdir():
        if entry.name == '.umbra':
            continue
        link_path = work_project / entry.name
        if not link_path.exists() and not link_path.is_symlink():
            _safe_symlink(link_path, entry.resolve())
    packages_dir.mkdir(parents=True, exist_ok=True)

    cmake_log = work / 'cmake.log'
    with _lock('compila', 'gpu'):
        _assert_writable(cmake_log, 'bench.build', 'cmake')
        with cmake_log.open('w', encoding='utf-8') as log:
            conf = subprocess.run(cmake_args, env=env, stdout=log, stderr=subprocess.STDOUT, text=True)
        if conf.returncode != 0:
            raise Invalid('bench.build', 'cmake', f'falha ao configurar CMake:\n{_log_tail(cmake_log)}', f'Confira {cmake_log}.')
        build = subprocess.run(['cmake', '--build', str(build_dir), '--parallel', str(MAX_JOBS),
                                '--target', 'vigilia-engine', 'umbra-menu', 'daylight'],
                               env=env, capture_output=True, text=True, errors='replace')
        if build.returncode != 0:
            raise Invalid('bench.build', 'cmake', f'falha ao compilar:\n{_tail_text(build.stdout + build.stderr)}', 'Corrija os erros reportados.')
        pack_env = {**env, 'UMBRA_PROJECT': str(work_project)}
        pack_run = subprocess.run([_sdk_python(), str(src_engine / 'scene' / 'pack.py'), 'build', '--force'],
                                  env=pack_env, capture_output=True, text=True, errors='replace')
        if pack_run.returncode != 0:
            raise Invalid('bench.build', 'packages', f'falha ao gerar pacotes do projeto:\n{_tail_text(pack_run.stdout + pack_run.stderr)}',
                          'Corrija os erros reportados na preparação dos pacotes.')

    packages = [name for name in PROJECT_PACKAGE_FILES if (packages_dir / name).is_file()]
    packages_built = 'casa.vig' in packages
    if not packages_built:
        raise Invalid('bench.build', 'packages', 'casa.vig não foi gerado na montagem', 'Confira o log de preparação dos pacotes.')
    return dict(ok=True, mode='commit' if commit_sha else 'side', commit=commit_sha, work_dir=str(work),
                build_dir=str(build_dir), packages_dir=str(packages_dir), binary=str(build_dir / 'vigilia-engine'),
                shaders=len(list(build_dir.glob('*.spv'))), packages_built=packages_built, packages=packages, jobs=MAX_JOBS)


def _match_path(candidate: str, cwd: str | None, targets: set[Path], *, follow: bool = True) -> bool:
    full = Path(candidate) if os.path.isabs(candidate) else (Path(cwd) / candidate if cwd else None)
    if full is None: return False
    try: return (full.resolve() if follow else Path(os.path.abspath(full))) in targets
    except OSError: return False


def _find_open_processes(dest: Path) -> list[int]:
    my_pid, hits = os.getpid(), []
    editor_targets = {(ENGINE / 'scene' / 'editor.py').resolve(), (dest.parent / 'scene' / 'editor.py').resolve()}
    rel_editors = {'scene/editor.py', 'engine/scene/editor.py', './scene/editor.py', './engine/scene/editor.py'}
    project_dirs, dest_bin = {ENGINE.resolve(), ROOT.resolve()}, dest / 'vigilia-engine'
    bin_follow = not dest_bin.is_symlink()
    bin_targets = {dest_bin.resolve()} if bin_follow and dest_bin.exists() else ({Path(os.path.abspath(dest_bin))} if not bin_follow else set())
    for entry in os.listdir('/proc'):
        if not entry.isdigit() or int(entry) == my_pid: continue
        proc_dir = Path('/proc') / entry
        try: parts = [p.decode('utf-8', errors='replace') for p in (proc_dir / 'cmdline').read_bytes().split(b'\0') if p]
        except OSError: continue
        if not parts: continue
        try: cwd = os.readlink(proc_dir / 'cwd')
        except OSError: cwd = None
        try: exe = os.readlink(proc_dir / 'exe').removesuffix(' (deleted)')
        except OSError: exe = None
        tokens = list(dict.fromkeys(parts + parts[0].split()))
        matched = any(t.endswith('scene/editor.py') and (_match_path(t, cwd, editor_targets) or (
            bool(cwd) and dest.resolve() == BUILD.resolve() and t in rel_editors and Path(cwd).resolve() in project_dirs)) for t in tokens)
        if not matched and bin_targets:
            matched = any(c.endswith('vigilia-engine') and _match_path(c, cwd, bin_targets, follow=bin_follow) for c in tokens + ([exe] if exe else []))
        if matched: hits.append(int(entry))
    return sorted(hits)


def _same_file_target(src: Path, dst: Path) -> bool:
    try: return (dst.exists() or dst.is_symlink()) and src.resolve() == dst.resolve()
    except OSError: return False


def _collect_engine_installables(src_build: Path, dest: Path) -> list[str]:
    names = [*ENGINE_FILES, *sorted(p.name for p in src_build.glob(DLSS_GLOB)), *sorted(p.name for p in src_build.glob('*.spv'))]
    return [n for n in dict.fromkeys(names) if ((s := src_build / n).is_file() or s.is_symlink())
            and not (s.is_symlink() and _same_file_target(s, dest / n))]


def _package_files(folder):
    import cast_store
    index = folder / 'elenco.vig'
    if index.is_file():
        yield from map(str, cast_store.files(index))
    yield from PROJECT_PACKAGE_FILES


def _collect_package_installables(src_packages: Path, pkg_dest: Path) -> list[str]:
    return [n for n in _package_files(src_packages) if ((s := src_packages / n).is_file() or s.is_symlink())
            and not (s.is_symlink() and _same_file_target(s, pkg_dest / n))]


def _older_than_engine_mtime_ns() -> int:
    oldest: int | None = None
    for current, dirs, files in os.walk(ENGINE):
        cur = Path(current)
        if cur == ENGINE and 'build' in dirs: dirs.remove('build')
        dirs[:] = [name for name in dirs if name != '__pycache__']
        for name in files:
            try: st = os.lstat(cur / name)
            except OSError: continue
            if stat.S_ISREG(st.st_mode) and (oldest is None or st.st_mtime_ns < oldest): oldest = st.st_mtime_ns
    return max(0, oldest - 60_000_000_000) if oldest is not None else 0


def _restore_entry(dest: Path, backup_dir: Path, entry: dict):
    target = dest / entry['name']
    if not entry['existed']: target.unlink(missing_ok=True)
    elif entry.get('was_symlink'): _safe_symlink(target, entry['symlink_target'])
    else: _safe_copy_file(backup_dir / entry['backup'], target, mode=entry['mode'], mtime_ns=entry['mtime_ns'])


def _backup_entries(target_dir: Path, names: list[str], backup_subdir: Path, field_prefix: str) -> list[dict]:
    entries = []
    backup_subdir.mkdir(parents=True, exist_ok=True)
    for name in names:
        target = target_dir / name
        try:
            st = os.lstat(target)
        except FileNotFoundError:
            entries.append(dict(name=name, existed=False))
            continue
        if stat.S_ISLNK(st.st_mode):
            entries.append(dict(name=name, existed=True, was_symlink=True, symlink_target=os.readlink(target)))
        elif stat.S_ISREG(st.st_mode):
            _safe_copy_file(target, backup_subdir / name)
            entries.append(dict(name=name, existed=True, was_symlink=False, backup=name,
                                mode=stat.S_IMODE(st.st_mode), mtime_ns=st.st_mtime_ns))
        else:
            raise Invalid('bench.install', f'{field_prefix}{name}', f'destino inválido: {target}',
                          'Remova o item antes de instalar.')
    return entries


def _cmd_install(args) -> dict:
    dest = args.into.resolve() if args.into else BUILD
    if not dest.is_dir(): raise Invalid('bench.install', 'into', f'pasta inexistente: {dest}', 'Informe uma pasta existente.')
    if pids := _find_open_processes(dest):
        raise Invalid('bench.install', 'editor', f'editor ou executável aberto (PID {", ".join(map(str, pids))})', 'Feche antes de instalar.')
    backup_dir = _backup_dir_for(dest)
    if args.undo:
        if not (manifest_path := backup_dir / 'manifest.json').is_file():
            raise Invalid('bench.install', 'undo', f'nenhum backup para {dest}', 'Execute bench install antes.')
        manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
        files = manifest.get('files', [])
        package_files = manifest.get('package_files', [])
        engine_backup = backup_dir / 'engine' if (backup_dir / 'engine').is_dir() else backup_dir
        for entry in files: _restore_entry(dest, engine_backup, entry)
        pkg_dest_raw = manifest.get('pkg_dest')
        restored_packages = []
        if pkg_dest_raw and package_files:
            pkg_dest = Path(pkg_dest_raw)
            pkg_backup = backup_dir / 'packages'
            for entry in package_files:
                _restore_entry(pkg_dest, pkg_backup, entry)
                restored_packages.append(entry['name'])
        shutil.rmtree(backup_dir, ignore_errors=True)
        return dict(ok=True, action='undo', dest=str(dest), restored=[entry['name'] for entry in files],
                    packages_dest=pkg_dest_raw, restored_packages=restored_packages)

    if args.source is None: raise Invalid('bench.install', 'dir', 'pasta de origem ausente', 'Informe ./engine/run bench install DIR.')
    src_root = args.source.resolve()
    src_build = _resolve_build_dir(src_root, 'bench.install', 'dir')
    if src_build.resolve() == dest.resolve(): raise Invalid('bench.install', 'dir', 'origem igual ao destino', 'Informe outra pasta.')
    if not (engine_names := _collect_engine_installables(src_build, dest)):
        raise Invalid('bench.install', 'dir', f'nenhum artefato da engine em {src_build}', 'Compile com ./engine/run bench build.')

    src_packages = _find_source_packages(src_root, src_build)
    if src_packages is None or not (src_packages / 'casa.vig').is_file():
        raise Invalid('bench.install', 'packages',
                      'a montagem informada não contém pacotes de projeto compatíveis em projeto/.umbra',
                      'Monte com ./engine/run bench build para gerar engine e pacotes juntos.')
    pkg_dest = project.BUILD.resolve()
    if src_packages.resolve() == pkg_dest:
        raise Invalid('bench.install', 'packages', 'origem de pacotes igual ao destino', 'Informe outra montagem.')
    pkg_dest.mkdir(parents=True, exist_ok=True)
    package_names = _collect_package_installables(src_packages, pkg_dest)

    backup_dir.parent.mkdir(parents=True, exist_ok=True)
    staging = backup_dir.parent / f'.{backup_dir.name}.new'
    shutil.rmtree(staging, ignore_errors=True); staging.mkdir(parents=True, exist_ok=True)
    try:
        entries = _backup_entries(dest, engine_names, staging / 'engine', '')
        pkg_entries = _backup_entries(pkg_dest, package_names, staging / 'packages', 'packages/')
        _safe_write_text(staging / 'manifest.json', json.dumps(
            dict(dest=str(dest), pkg_dest=str(pkg_dest), files=entries, package_files=pkg_entries), indent=2))
        if backup_dir.exists(): shutil.rmtree(backup_dir)
        os.replace(staging, backup_dir)
    except BaseException:
        shutil.rmtree(staging, ignore_errors=True); raise

    install_mtime_ns = _older_than_engine_mtime_ns()
    staged_engine, staged_packages = [], []
    try:
        for name in engine_names:
            staged_engine.append((name, _stage_copy(src_build / name, dest, prefix=f'.bench-inst-{name}-', mtime_ns=install_mtime_ns)))
        for name in package_names:
            target = pkg_dest / name
            staged_packages.append((name, _stage_copy(src_packages / name, target.parent, prefix=f'.bench-inst-{target.name}-')))
    except BaseException:
        for _, tmp_path in (*staged_engine, *staged_packages): tmp_path.unlink(missing_ok=True)
        raise

    swapped_engine, swapped_packages = [], []
    engine_by_name = {entry['name']: entry for entry in entries}
    pkg_by_name = {entry['name']: entry for entry in pkg_entries}
    try:
        for name, tmp_path in staged_engine:
            os.replace(tmp_path, dest / name); swapped_engine.append(name)
        for name, tmp_path in staged_packages:
            os.replace(tmp_path, pkg_dest / name); swapped_packages.append(name)
    except BaseException:
        for _, tmp_path in (*staged_engine, *staged_packages): tmp_path.unlink(missing_ok=True)
        for name in reversed(swapped_packages): _restore_entry(pkg_dest, backup_dir / 'packages', pkg_by_name[name])
        for name in reversed(swapped_engine): _restore_entry(dest, backup_dir / 'engine', engine_by_name[name])
        raise
    return dict(ok=True, action='install', source=str(src_build), dest=str(dest), installed=engine_names,
                packages_dest=str(pkg_dest), installed_packages=package_names, backup=str(backup_dir))


def _pid_stat(pid: int) -> tuple[str, int, int, int] | None:
    """Estado, pai, grupo e instante de início do processo."""
    try: raw = (Path('/proc') / str(pid) / 'stat').read_text(encoding='utf-8', errors='replace')
    except OSError: return None
    fields = raw[r + 2:].split() if (r := raw.rfind(')')) != -1 else []
    return (fields[0], int(fields[1]), int(fields[2]), int(fields[19])) if len(fields) >= 20 else None


def _pid_alive(pid: int) -> bool:
    return (info := _pid_stat(pid)) is not None and info[0] != 'Z'


def _process_record(name: str, pid: int) -> dict:
    # O sistema reaproveita números de processo: o instante de início diz se ainda é o mesmo.
    return dict(name=name, pid=pid, pgid=os.getpgid(pid), start=_pid_stat(pid)[3])


def _record_alive(record: dict) -> bool:
    return (info := _pid_stat(record['pid'])) is not None and info[0] != 'Z' and info[3] == record['start']


def _pgid_pids(pgid: int) -> list[int]:
    return [int(e) for e in os.listdir('/proc') if e.isdigit() and (i := _pid_stat(int(e))) and i[0] != 'Z' and i[2] == pgid]


def _find_child_binary(parent_pid: int, binary_name: str) -> int | None:
    for entry in os.listdir('/proc'):
        if entry.isdigit() and (info := _pid_stat(int(entry))) and info[0] != 'Z' and info[1] == parent_pid:
            try:
                if binary_name in (Path('/proc') / entry / 'cmdline').read_bytes().decode('utf-8', errors='replace'):
                    return int(entry)
            except OSError: continue
    return None


def _terminate_records(records: list[dict]) -> list[dict]:
    my_pgid, stopped = os.getpgrp(), []
    for record in reversed(records):
        pid, pgid = record['pid'], record['pgid']
        if (info := _pid_stat(pid)) is not None and info[3] != record['start']: continue
        use_pg = pgid > 0 and pgid != my_pgid
        for sig, wait_s in ((signal.SIGTERM, 5.0), (signal.SIGKILL, 2.0)):
            for fn, target_id in ([(os.killpg, pgid)] if use_pg else []) + [(os.kill, pid)]:
                try: fn(target_id, sig)
                except OSError: pass
            deadline = time.monotonic() + wait_s
            while time.monotonic() < deadline and (_pid_alive(pid) or (use_pg and bool(_pgid_pids(pgid)))):
                time.sleep(0.05)
            if not _pid_alive(pid) and not (use_pg and bool(_pgid_pids(pgid))): break
        stopped.append(dict(name=record['name'], pid=pid, pgid=pgid))
    return stopped


def _read_session() -> dict | None:
    try: session = json.loads(_editor_session_file().read_text(encoding='utf-8'))
    except (OSError, ValueError): return None
    return session if session['boot'] == _boot_id() else None  # Nada dela sobrevive ao desligamento.


def _resolve_scene_arg(raw: Path, field: str) -> Path:
    for c in (raw, ENGINE / raw, ENGINE / 'scene' / raw):
        if c.is_file(): return c.resolve()
    raise Invalid('bench.editor', field, f'arquivo não encontrado: {raw}', 'Informe um arquivo JSON existente de bairro ou planta.')


def _send_driver(socket_path: str, commands: list[str], timeout: float = 60.0) -> list[str]:
    responses = []
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
        client.settimeout(timeout); client.connect(socket_path)
        with client.makefile('rw', encoding='utf-8') as stream:
            for command in commands:
                stream.write(command + '\n'); stream.flush()
                if not (response := stream.readline()):
                    raise Invalid('bench.editor', 'driver', 'conexão encerrada pelo driver', 'Verifique ~/.cache/vigilia/bench/editor/logs/drv.log.')
                responses.append(response.rstrip('\n'))
    return responses


def _wait_for_path(path: Path, proc: subprocess.Popen, timeout: float, log_path: Path, name: str):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if path.exists(): return
        if proc.poll() is not None:
            raise Invalid('bench.editor', name, f'{name} encerrou (código {proc.returncode}):\n{_log_tail(log_path)}', f'Confira {log_path}.')
        time.sleep(0.1)
    raise Invalid('bench.editor', name, f'tempo esgotado aguardando {path}:\n{_log_tail(log_path)}', f'Confira {log_path}.')


def _prepare_editor_sandbox(session_root: Path, scene_src: Path, scene_flag: str, override_build: Path | None) -> tuple[Path, Path, Path]:
    repo = session_root / 'repo'
    repo_engine, repo_scene, repo_build = repo / 'engine', repo / 'engine' / 'scene', repo / 'engine' / 'build'
    repo_project = repo / 'projeto'
    repo_packages = repo_project / '.umbra'
    repo_cenas = repo_project / 'cenas'
    for folder in (repo_build / 'dev', repo_packages / 'dev', repo_scene, repo_cenas,
                   session_root / 'cfg', session_root / 'data', session_root / 'cache', session_root / 'logs'):
        folder.mkdir(parents=True, exist_ok=True)
    shutil.copytree(ENGINE / 'scene', repo_scene, ignore=shutil.ignore_patterns('__pycache__'), dirs_exist_ok=True)

    # Cópia gravável do projeto para isolar edições da sessão.
    if (project.ROOT / 'projeto.json').is_file():
        # O módulo nativo só roda autorizado, e a autorização é do criador: a sessão abre sem ele.
        manifest = json.loads((project.ROOT / 'projeto.json').read_text(encoding='utf-8'))
        manifest.pop('modulo', None)
        _safe_write_text(repo_project / 'projeto.json', json.dumps(manifest, ensure_ascii=False, indent=2) + '\n')
    for source in (project.INTERVIEWS, project.CASTS):
        if source.is_file():
            _safe_copy_file(source, repo_project / source.name)
    for folder_name, target in (('ocorrencias', project.OCCURRENCES), ('criaturas', project.CREATURES),
                                ('inteligencia', project.ROOT / 'inteligencia')):
        if target.is_dir():
            shutil.copytree(target, repo_project / folder_name, dirs_exist_ok=True)
    if project.SCENES.is_dir():
        shutil.copytree(project.SCENES, repo_cenas, ignore=shutil.ignore_patterns('imports', '.vigilia-history'), dirs_exist_ok=True)
    (repo_cenas / 'imports').mkdir(parents=True, exist_ok=True)
    if (project.SCENES / 'imports').is_dir():
        for entry in (project.SCENES / 'imports').iterdir():
            if entry.is_file(): _hardlink_or_copy(entry.resolve(), repo_cenas / 'imports' / entry.name)
    # O elenco muda na sessão (personagens e movimentos), sempre por troca do arquivo: o vínculo não alcança o original.
    if project.CAST.is_file():
        for entry in project.CAST.parent.rglob('*'):
            if entry.is_file(): _hardlink_or_copy(entry.resolve(), repo_project / 'elenco' / entry.relative_to(project.CAST.parent))
    # A Biblioteca publica fichas e novos GLBs por troca atômica. As pastas da sessão devem ser próprias.
    if project.MODELS.is_dir():
        _hardlink_tree_readonly(project.MODELS, repo_project / 'modelos')
    for link_name, target in (('vozes', project.VOICES), ('sons', project.SOUNDS.parent)):
        if target.exists():
            _safe_symlink(repo_project / link_name, target.resolve())
    # O resto do projeto: a sessão grava por troca atômica, então o vínculo não alcança o original.
    for entry in project.ROOT.iterdir():
        if entry.name.startswith('.') or os.path.lexists(target := repo_project / entry.name):
            continue
        if entry.is_dir():
            _hardlink_tree_readonly(entry, target)
        elif entry.is_file():
            _hardlink_or_copy(entry.resolve(), target)

    scenes_root = project.SCENES.resolve()
    if scene_src.is_relative_to(scenes_root):
        scene_copy = repo_cenas / scene_src.relative_to(scenes_root)
    else:
        scene_copy = repo_cenas / f'_bench_{scene_src.name}'
        _safe_copy_file(scene_src, scene_copy)
        if scene_flag == '--district':
            try: data = json.loads(scene_src.read_text(encoding='utf-8'))
            except (OSError, ValueError): data = {}
            b = data.get('buildings')
            for building in (b.values() if isinstance(b, dict) else b if isinstance(b, list) else ()):
                if isinstance(building, dict) and isinstance(building.get('plan'), str):
                    plan_rel = Path(building['plan'])
                    if not plan_rel.is_absolute() and '..' not in plan_rel.parts and (scene_src.parent / plan_rel).is_file():
                        _safe_copy_file(scene_src.parent / plan_rel, repo_cenas / plan_rel)

    if override_build is not None:
        src_packages = _find_source_packages(override_build, override_build)
        if src_packages is None or not (src_packages / 'casa.vig').is_file():
            raise Invalid('bench.editor', 'build',
                          'a montagem informada não contém pacotes de projeto compatíveis em projeto/.umbra',
                          'Monte com ./engine/run bench build para gerar engine e pacotes juntos.')
    else:
        src_packages = project.BUILD
        if not (src_packages / 'casa.vig').is_file():
            raise Invalid('bench.editor', 'packages',
                          f'pacote ausente em {src_packages}',
                          'Gere os pacotes do projeto com ./engine/run project build.')

    for name in ('src', 'shaders', 'blueprints', 'assets', 'templates', 'LICENSE', 'TERCEIROS.md', 'CMakeLists.txt'):
        if (ENGINE / name).exists(): _safe_symlink(repo_engine / name, (ENGINE / name).resolve())
    _safe_copy_file((override_build or BUILD) / 'vigilia-engine', repo_build / 'vigilia-engine')
    menu_src = (override_build / 'umbra-menu') if (override_build and (override_build / 'umbra-menu').is_file()) else (BUILD / 'umbra-menu')
    if menu_src.is_file():
        _safe_copy_file(menu_src, repo_build / 'umbra-menu')
    for spv in (override_build if (override_build and any(override_build.glob('*.spv'))) else BUILD).glob('*.spv'):
        _safe_copy_file(spv, repo_build / spv.name)
    for name in EDITOR_ENGINE_LINKS:
        src = (override_build / name) if (override_build and (override_build / name).exists()) else (BUILD / name)
        if src.exists(): _safe_symlink(repo_build / name, src.resolve())
    # O pacote livre é ligado pelo pack.py da sessão, que procura engine/build/livre.
    livre = (override_build or BUILD) / 'livre'
    if livre.is_dir(): _hardlink_tree_readonly(livre, repo_build / 'livre')
    for dlss in ((sorted(override_build.glob(DLSS_GLOB)) if override_build else []) or sorted(BUILD.glob(DLSS_GLOB))):
        _safe_symlink(repo_build / dlss.name, dlss.resolve())
    if (BUILD / 'dev' / 'bake-cache').is_dir(): _hardlink_tree_readonly(BUILD / 'dev' / 'bake-cache', repo_build / 'dev' / 'bake-cache')

    for name in _package_files(src_packages):
        src = src_packages / name
        if not src.is_file():
            continue
        if name == 'pacotes.json':
            _safe_copy_file(src, repo_packages / name)
        else:
            _hardlink_or_copy(src.resolve(), repo_packages / name)
    for folder_name in ('ocorrencias', 'especies', 'clima'):
        src = src_packages / folder_name
        if src.is_dir():
            # Pastas próprias: preparar ou publicar na sessão troca o arquivo daqui, não o do jogo.
            _hardlink_tree_readonly(src, repo_packages / folder_name)
    return repo_engine, repo_build, scene_copy


def _cmd_editor_start(args) -> dict:
    for binary, package in (('dbus-daemon', 'dbus-daemon'), ('gnome-shell', 'gnome-shell'), ('gsettings', 'libglib2.0-bin')):
        _require_tool(binary, package, 'bench.editor', binary)
    gi_python = _find_gi_python('bench.editor', 'gi')
    if (existing := _read_session()):
        if any(_record_alive(item) for item in existing['procs']):
            raise Invalid('bench.editor', 'session', 'já existe uma sessão do editor aberta', 'Encerre com ./engine/run bench editor stop.')
        _editor_session_file().unlink(missing_ok=True)

    scene_flag = '--district' if args.district is not None else '--plan'
    scene_src = _resolve_scene_arg(args.district if args.district is not None else (args.plan or project.PLAN), scene_flag[2:])
    override_build = _resolve_build_dir(args.build.resolve(), 'bench.editor', 'build') if args.build else None
    if not (bin_source := (override_build or BUILD) / 'vigilia-engine').is_file():
        raise Invalid('bench.editor', 'build', f'executável ausente: {bin_source}', 'Compile com ./engine/run bench build.')

    session_root = _bench_dir() / 'editor'
    shutil.rmtree(session_root, ignore_errors=True); session_root.mkdir(parents=True, exist_ok=True)
    run_dir = session_root / 'run'
    run_dir_external = len(str(run_dir / 'sysbus').encode('utf-8')) >= 100
    run_dir = Path(tempfile.mkdtemp(prefix='vbench-')) if run_dir_external else (run_dir.mkdir(parents=True, exist_ok=True) or run_dir)
    os.chmod(run_dir, 0o700)

    repo_engine, repo_build, scene_copy = _prepare_editor_sandbox(session_root, scene_src, scene_flag, override_build)
    bus_conf, sysbus_conf = session_root / 'bus.conf', session_root / 'sysbus.conf'
    for cfg, sock in ((bus_conf, run_dir / 'bus'), (sysbus_conf, run_dir / 'sysbus')):
        _safe_write_text(cfg, '<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN" '
                         '"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">\n'
                         f'<busconfig><type>session</type><listen>unix:path={sock}</listen><auth>EXTERNAL</auth>'
                         '<policy context="default"><allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/><allow own="*"/></policy></busconfig>\n')

    session_env = dict(os.environ)
    for key in ('DISPLAY', 'WAYLAND_DISPLAY', 'XAUTHORITY', 'SESSION_MANAGER', 'DBUS_STARTER_ADDRESS',
                'XDG_SESSION_ID', 'GNOME_SETUP_DISPLAY', 'DESKTOP_STARTUP_ID', 'XDG_ACTIVATION_TOKEN'):
        session_env.pop(key, None)
    session_env.update(
        XDG_RUNTIME_DIR=str(run_dir), XDG_CONFIG_HOME=str(session_root / 'cfg'), XDG_DATA_HOME=str(session_root / 'data'),
        XDG_CACHE_HOME=str(session_root / 'cache'), XDG_STATE_HOME=str(session_root / 'data'),
        DBUS_SESSION_BUS_ADDRESS=f'unix:path={run_dir / "bus"}', DBUS_SYSTEM_BUS_ADDRESS=f'unix:path={run_dir / "sysbus"}',
        GSETTINGS_BACKEND='keyfile', GIO_USE_VFS='local', NO_AT_BRIDGE='1', SDL_AUDIO_DRIVER='dummy', PULSE_SERVER='none',
    )
    for cmd in (
        ['gsettings', 'set', 'org.gnome.mutter', 'overlay-key', "''"],
        ['gsettings', 'set', 'org.gnome.desktop.wm.keybindings', 'toggle-fullscreen', "['F11']"],
        ['gsettings', 'set', 'org.gnome.desktop.interface', 'enable-animations', 'false'],
        ['gsettings', 'set', 'org.gnome.shell', 'welcome-dialog-last-shown-version', '99'],
        ['gsettings', 'set', 'org.gnome.desktop.session', 'idle-delay', '0'],
    ):
        subprocess.run(cmd, env=session_env, check=False, capture_output=True)

    lock_fds, procs, log_files, parent_holds_locks = _open_lock_fds('tela'), [], [], True
    try:
        def spawn(name: str, cmd: list[str], *, env=None, cwd=None, pass_fds=()):
            log_path = session_root / 'logs' / f'{name}.log'
            handle = log_path.open('w', encoding='utf-8'); log_files.append(handle)
            process = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=handle, stderr=subprocess.STDOUT,
                                       cwd=cwd, env=env, start_new_session=True, pass_fds=pass_fds)
            procs.append(_process_record(name, process.pid))
            return process, log_path

        bus_proc, bus_log = spawn('bus', ['dbus-daemon', f'--config-file={bus_conf}', '--nofork'], env=session_env)
        _wait_for_path(run_dir / 'bus', bus_proc, 5.0, bus_log, 'bus')
        sysbus_proc, sysbus_log = spawn('sysbus', ['dbus-daemon', f'--config-file={sysbus_conf}', '--nofork'], env=session_env)
        _wait_for_path(run_dir / 'sysbus', sysbus_proc, 5.0, sysbus_log, 'sysbus')
        shell_proc, shell_log = spawn('gnome-shell', ['gnome-shell', '--headless', '--no-x11', '--virtual-monitor', '1920x1080',
                                                      '--wayland-display', WAYLAND_DISPLAY, '--mode=user'], env=session_env)
        _wait_for_path(run_dir / WAYLAND_DISPLAY, shell_proc, 25.0, shell_log, 'gnome-shell')

        drv_socket = run_dir / 'drv'
        drv_proc, drv_log = spawn('drv', [gi_python, str(Path(__file__).with_name('bench_driver.py')), str(drv_socket), str(run_dir / 'bus')],
                                  env=session_env, pass_fds=tuple(lock_fds))
        deadline, ready = time.monotonic() + 30.0, False
        while time.monotonic() < deadline and not ready:
            if drv_proc.poll() is not None:
                raise Invalid('bench.editor', 'drv', f'driver encerrou (código {drv_proc.returncode}):\n{_log_tail(drv_log)}', f'Confira {drv_log}.')
            if drv_socket.exists():
                try: ready = _send_driver(str(drv_socket), ['ping'], timeout=5.0)[0].endswith('-> ok')
                except (OSError, Invalid): pass
            if not ready: time.sleep(0.2)
        if not ready: raise Invalid('bench.editor', 'drv', f'driver não respondeu a ping:\n{_log_tail(drv_log)}', f'Confira {drv_log}.')

        _close_fds(lock_fds); parent_holds_locks = False
        editor_env = {**_sdk_env(session_env), 'WAYLAND_DISPLAY': WAYLAND_DISPLAY, 'SDL_VIDEO_DRIVER': 'wayland',
                      'UMBRA_PROJECT': str(repo_engine.parent / 'projeto')}
        editor_proc, editor_log = spawn('editor', [_sdk_python(), str(repo_engine / 'scene' / 'editor.py'), scene_flag, str(scene_copy)],
                                        env=editor_env, cwd=str(repo_engine))
        engine_pid, deadline = None, time.monotonic() + 180.0
        while time.monotonic() < deadline and engine_pid is None:
            if editor_proc.poll() is not None:
                raise Invalid('bench.editor', 'editor', f'editor encerrou (código {editor_proc.returncode}):\n{_log_tail(editor_log)}', f'Confira {editor_log}.')
            if (engine_pid := _find_child_binary(editor_proc.pid, 'vigilia-engine')) is None: time.sleep(0.5)
        if engine_pid is None:
            raise Invalid('bench.editor', 'editor', f'tempo esgotado aguardando vigilia-engine:\n{_log_tail(editor_log)}', f'Confira {editor_log}.')

        deadline, vulkan_ready = time.monotonic() + 30.0, False
        while time.monotonic() < deadline:
            if editor_proc.poll() is not None or not _pid_alive(engine_pid):
                raise Invalid('bench.editor', 'editor', f'editor ou motor encerrou logo após abrir:\n{_log_tail(editor_log)}', f'Confira {editor_log}.')
            if editor_log.is_file() and 'início Vulkan' in editor_log.read_text(encoding='utf-8', errors='replace'):
                vulkan_ready = True; break
            time.sleep(0.25)
        time.sleep(0.5 if vulkan_ready else 0.0)

        _send_driver(str(drv_socket), ['fullscreen', 'sleep 0.8'], timeout=15.0)
        session_data = dict(boot=_boot_id(), socket=str(drv_socket), run_dir=str(run_dir), run_dir_external=run_dir_external,
                            wayland_display=WAYLAND_DISPLAY, scene=str(scene_copy), build_dir=str(repo_build),
                            procs=procs, logs=str(session_root / 'logs'))
        _safe_write_text(_editor_session_file(), json.dumps(session_data, indent=2))
        module = {} if project.native_module() is None else {'modulo': 'fora da sessão'}
        return dict(ok=True, session=str(_editor_session_file()), socket=str(drv_socket), scene=str(scene_copy), procs=procs, **module)
    except BaseException:
        _terminate_records(procs)
        if parent_holds_locks: _close_fds(lock_fds)
        _editor_session_file().unlink(missing_ok=True)
        if run_dir_external: shutil.rmtree(run_dir, ignore_errors=True)
        raise
    finally:
        for handle in log_files: handle.close()


def _require_session() -> dict:
    if not (session := _read_session()) or not session.get('socket') or not Path(session['socket']).exists():
        raise Invalid('bench.editor', 'session', 'nenhuma sessão do editor aberta', 'Inicie com ./engine/run bench editor start.')
    return session


def _cmd_editor_do(args) -> dict:
    results = _send_driver(_require_session()['socket'], list(args.actions), timeout=60.0)
    for line in results:
        if '-> ERRO ' in line: raise Invalid('bench.editor', 'action', line, 'Confira a sintaxe e os argumentos da ação.')
    return dict(ok=True, results=results)


def _cmd_editor_shot(args) -> dict:
    output = args.output.resolve()
    if output.suffix.lower() != '.png': raise Invalid('bench.editor', 'output', 'extensão inválida', 'Informe um caminho .png.')
    session = _require_session(); output.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = output.parent / f'.bench-shot-{os.getpid()}-{uuid4().hex[:8]}.png'
    try:
        responses = _send_driver(session['socket'], [f'shot {tmp_path}'], timeout=60.0)
        if not responses or 'ERRO' in responses[0]:
            raise Invalid('bench.editor', 'shot', responses[0] if responses else 'sem resposta do driver', 'Confira se a sessão está ativa.')
        if not tmp_path.is_file() or tmp_path.stat().st_size == 0:
            raise Invalid('bench.editor', 'shot', 'a captura não gerou PNG válido', 'Verifique o log do gnome-shell.')
        os.replace(tmp_path, output)
    finally:
        tmp_path.unlink(missing_ok=True)
    return dict(ok=True, output=str(output), bytes=output.stat().st_size)


def _stop_editor_session() -> tuple[list[dict], bool]:
    if not (session := _read_session()): return [], False
    stopped = _terminate_records(session['procs'])
    if session.get('socket'): Path(session['socket']).unlink(missing_ok=True)
    _editor_session_file().unlink(missing_ok=True)
    if session.get('run_dir_external') and session.get('run_dir'): shutil.rmtree(session['run_dir'], ignore_errors=True)
    return stopped, True


def _cmd_editor_stop(_args) -> dict:
    stopped, had_session = _stop_editor_session()
    return dict(ok=True, stopped=stopped) if had_session else dict(ok=True, stopped=[], message='nenhuma sessão ativa')


def _read_png_size(path: Path) -> tuple[int, int] | None:
    try:
        with path.open('rb') as handle: header = handle.read(24)
    except OSError: return None
    return struct.unpack('>II', header[16:24]) if len(header) >= 24 and header[:8] == PNG_MAGIC else None


def _sheet_labels(images: list[Path]) -> list[str]:
    for key in (lambda p: p.stem, lambda p: p.name):
        if len(set(labels := [key(img) for img in images])) == len(images): return labels
    return [f'{idx + 1}-{img.name}' for idx, img in enumerate(images)]


def _cmd_sheet(args) -> dict:
    ffmpeg, output = _require_tool('ffmpeg', 'ffmpeg', 'bench.sheet', 'ffmpeg'), args.output.resolve()
    if output.suffix.lower() != '.png': raise Invalid('bench.sheet', 'output', 'extensão inválida', 'Informe um caminho .png.')
    images = [path.resolve() for path in args.images]
    for path in images:
        if not path.is_file(): raise Invalid('bench.sheet', 'images', f'imagem não encontrada: {path}', 'Informe imagens existentes.')
    if output in images: raise Invalid('bench.sheet', 'output', 'a saída não pode sobrescrever uma entrada', 'Informe outro caminho.')
    columns = args.columns if args.columns is not None else min(len(images), 2)
    if columns < 1: raise Invalid('bench.sheet', 'columns', 'número de colunas inválido', 'Use inteiro >= 1 em --columns.')
    rows, labels, sizes = (len(images) + columns - 1) // columns, _sheet_labels(images), [_read_png_size(p) for p in images]
    max_w, max_h = (max(s[0] for s in sizes if s), max(s[1] for s in sizes if s)) if all(s and s[0] > 0 and s[1] > 0 for s in sizes) else (780, 438)
    cell_w, cell_h = max(64, min(max_w, 780) & ~1), max(48, round(max_h * (max(64, min(max_w, 780) & ~1) / max_w)) & ~1)
    bar_h = max(20, min(36, cell_h // 4)) & ~1
    font_opt = f"fontfile='{_escape_drawtext(str(FONT))}':" if FONT.is_file() else ''
    parts = [
        f'[{i}:v]scale={cell_w}:{cell_h}:force_original_aspect_ratio=decrease,pad={cell_w}:{cell_h}:(ow-iw)/2:(oh-ih)/2:color=0x181818,'
        f'pad=iw:ih+{bar_h}:0:{bar_h}:color=0x181818,drawtext={font_opt}text=\'{_escape_drawtext(label)}\':'
        f'fontcolor=white:fontsize={max(12, min(22, bar_h - 8))}:x=8:y=({bar_h}-text_h)/2[s{i}]'
        for i, label in enumerate(labels)
    ]
    parts.append(f'[s0]tile={columns}x{rows}[out]' if len(images) == 1 else
                 f'{"".join(f"[s{i}]" for i in range(len(images)))}concat=n={len(images)}:v=1,tile={columns}x{rows}[out]')
    output.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = output.parent / f'.bench-sheet-{os.getpid()}-{uuid4().hex[:8]}.png'
    cmd = [ffmpeg, '-v', 'error', '-y', *[a for p in images for a in ('-i', str(p))], '-filter_complex', ';'.join(parts), '-map', '[out]', '-frames:v', '1', str(tmp_path)]
    try:
        if (proc := subprocess.run(cmd, capture_output=True, text=True)).returncode != 0:
            raise Invalid('bench.sheet', 'ffmpeg', f'falha ao gerar prancha:\n{_tail_text(proc.stderr)}', 'Confira as imagens e o ffmpeg.')
        os.replace(tmp_path, output)
    finally:
        tmp_path.unlink(missing_ok=True)
    return dict(ok=True, output=str(output), count=len(images), columns=columns, rows=rows, labels=labels)


def _cmd_frames(args) -> dict:
    results = []
    for csv_path in args.files:
        if not csv_path.is_file(): raise Invalid('bench.frames', 'csv', f'arquivo não encontrado: {csv_path}', 'Informe um CSV existente.')
        with csv_path.open('r', encoding='utf-8', newline='') as handle:
            reader = csv.DictReader(handle)
            fieldnames = list(reader.fieldnames or ())
            if not (ms_cols := [col for col in fieldnames if col.endswith('_ms')]):
                raise Invalid('bench.frames', 'csv', f'nenhuma coluna *_ms em {csv_path}', 'Informe um CSV com colunas *_ms.')
            has_medido = 'medido' in fieldnames
            rows = [row for row in reader if not has_medido or row.get('medido') not in ('0', '', None)]
        if not rows: raise Invalid('bench.frames', 'csv', f'nenhum quadro medido em {csv_path}', 'Verifique linhas com medido=1.')
        stages = {}
        for col in ms_cols:
            values = []
            for row in rows:
                if (cell := row.get(col)) in (None, ''): continue
                try: number = float(cell)
                except ValueError as error: raise Invalid('bench.frames', col, f'valor inválido em {csv_path}: {cell}', 'Use números finitos.') from error
                if not math.isfinite(number): raise Invalid('bench.frames', col, f'valor inválido em {csv_path}: {cell}', 'Use números finitos.')
                values.append(number)
            if values:
                ordered = sorted(values)
                stages[col[:-3]] = dict(p50=ordered[len(ordered) // 2], p99=ordered[int(len(ordered) * 0.99)], count=len(ordered))
        results.append(dict(file=str(csv_path), frames=len(rows), stages=stages))
    return dict(ok=True, files=results)


def _cmd_clean(_args) -> dict:
    _, stopped = _stop_editor_session()
    bench_dir = _bench_dir()
    existed = bench_dir.exists()
    if existed: shutil.rmtree(bench_dir)
    return dict(ok=True, removed=str(bench_dir), existed=existed, stopped_editor=stopped)


def register(commands):
    bench = commands.add_parser('bench', help='Bancada de prova isolada (build, install, editor, sheet, frames, clean)', allow_abbrev=False)
    sub = bench.add_subparsers(dest='bench_command', required=True)
    build = sub.add_parser('build', help='Compilar a árvore atual ou uma revisão git em pasta isolada', allow_abbrev=False)
    build.add_argument('--commit', help='Revisão git (ex.: HEAD) para exportação limpa')
    build.add_argument('--head', nargs='+', help='Arquivos a substituir pela versão de HEAD')
    build.add_argument('--out', type=Path, help='Pasta de saída opcional')
    build.set_defaults(handler=_guard(_cmd_build))
    install = sub.add_parser('install', help='Instalar uma montagem ou reverter com --undo', allow_abbrev=False)
    install.add_argument('source', metavar='DIR', nargs='?', type=Path, help='Pasta da montagem de origem')
    install.add_argument('--into', type=Path, help='Pasta de destino (padrão: engine/build)')
    install.add_argument('--undo', action='store_true', help='Repor a versão anterior guardada para o destino')
    install.set_defaults(handler=_guard(_cmd_install))
    editor = sub.add_parser('editor', help='Controlar o editor isolado em sessão virtual', allow_abbrev=False)
    editor_sub = editor.add_subparsers(dest='editor_command', required=True)
    ed_start = editor_sub.add_parser('start', help='Iniciar sessão isolada do editor',
                                     description='Inicia o editor em uma cópia isolada do projeto; '
                                                 'o módulo nativo do projeto fica fora da sessão.', allow_abbrev=False)
    scene_group = ed_start.add_mutually_exclusive_group()
    scene_group.add_argument('--district', type=Path, help='Arquivo de bairro JSON')
    scene_group.add_argument('--plan', type=Path, help='Arquivo de planta JSON')
    ed_start.add_argument('--build', type=Path, help='Pasta de montagem opcional (padrão: engine/build)')
    ed_start.set_defaults(handler=_guard(_cmd_editor_start))
    ed_do = editor_sub.add_parser('do', help='Enviar ações em pixels reais 1920x1080',
                                  description='Envia ações ao editor virtual em coordenadas da captura (1920x1080).',
                                  epilog=bench_driver.ACTIONS_HELP, formatter_class=argparse.RawDescriptionHelpFormatter, allow_abbrev=False)
    ed_do.add_argument('actions', nargs='+', metavar='AÇÃO', help='Ações no formato texto (ex.: "click 960 540")')
    ed_do.set_defaults(handler=_guard(_cmd_editor_do))
    ed_shot = editor_sub.add_parser('shot', help='Capturar tela atual da sessão em PNG', allow_abbrev=False)
    ed_shot.add_argument('output', type=Path, metavar='ARQ', help='Caminho PNG de destino')
    ed_shot.set_defaults(handler=_guard(_cmd_editor_shot))
    editor_sub.add_parser('stop', help='Encerrar sessão isolada do editor', allow_abbrev=False).set_defaults(handler=_guard(_cmd_editor_stop))
    sheet = sub.add_parser('sheet', help='Montar prancha comparativa com rótulos', allow_abbrev=False)
    sheet.add_argument('output', type=Path, metavar='SAIDA', help='PNG de saída')
    sheet.add_argument('images', nargs='+', type=Path, metavar='IMG', help='Imagens de entrada')
    sheet.add_argument('--columns', type=int, default=None, help='Número de colunas da prancha')
    sheet.set_defaults(handler=_guard(_cmd_sheet))
    frames = sub.add_parser('frames', help='Calcular p50/p99 de CSVs de quadros', allow_abbrev=False)
    frames.add_argument('files', nargs='+', type=Path, metavar='CSV', help='Arquivos CSV de quadros')
    frames.set_defaults(handler=_guard(_cmd_frames))
    sub.add_parser('clean', help='Encerrar editor isolado e remover dados temporários da bancada', allow_abbrev=False).set_defaults(handler=_guard(_cmd_clean))
