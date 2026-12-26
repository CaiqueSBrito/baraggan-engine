"""Geração incremental e atômica dos pacotes de execução de um projeto em .umbra/."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import signal
import sys
import tempfile
import time

import project
from structure import Invalid

SCENE = Path(__file__).resolve().parent
ENGINE = SCENE.parent
ENGINE_BUILD = ENGINE / 'build'
STATE_FILE = 'pacotes.json'
FORMAT = 1
PACKAGES = ('casa', 'studio', 'audio')

_SMALL_FILE_LIMIT = 65536
_CASA_MODULES = (
    'bake.py', 'engraving.py', 'scene.json', 'architecture.py', 'drapery.py',
    'valley.py', 'grain.py', 'upholstery.py', 'evidence.py', 'house.py',
    'partitions.py', 'damage.py', 'unity_finishes.py', 'structure.py',
    'grounds.py', 'case_pickup.py', 'joinery.py', 'scans.py', 'acoustics.py',
    'sectors.py', 'project.py',
)
_CASA_TEXTURE_PREFIXES = (
    'paredes', 'reboco', 'plaster', 'verniz', 'wood', 'ladrilho',
    'granilite', 'esmalte', 'linho', 'calcamento', 'terra',
)
_STUDIO_MODULES = (
    'stage.py', 'studio.py', 'models.py', 'editing.py', 'library.py',
    'blueprint.py', 'acoustics.py', 'mirrors.py', 'seats.py', 'house.py', 'structure.py',
    'project.py', 'scene.json', 'sounds.json', 'characters.json',
)
_AUDIO_MODULES = ('voices.py', 'speech.py', 'project.py', 'sounds.json')
_PACKAGE_OUTPUTS = {
    'casa': ('casa.vig', 'casa.edit.json', 'casa.estrutura'),
    'studio': ('casa.studio',),
    'audio': ('audio.pack', 'audio_credits.txt'),
}


def _sha256_file(path):
    digest = hashlib.sha256()
    with path.open('rb') as handle:
        for chunk in iter(lambda: handle.read(65536), b''):
            digest.update(chunk)
    return digest.hexdigest()


def _entry_token(path):
    try:
        st = path.stat()
    except OSError:
        return None
    if not path.is_file():
        return None
    if st.st_size <= _SMALL_FILE_LIMIT:
        return ['sha256', st.st_size, _sha256_file(path)]
    return ['stat', st.st_size, st.st_mtime_ns]


def _update_entry(hasher, label, token):
    payload = json.dumps([label, token], separators=(',', ':'), ensure_ascii=False).encode('utf-8')
    hasher.update(len(payload).to_bytes(8, 'little'))
    hasher.update(payload)


def _walk_files(root):
    if not root.is_dir():
        return
    for current, dirs, files in os.walk(root):
        dirs.sort()
        base = Path(current)
        for name in sorted(files):
            yield base / name


def _collect_tree(hasher, prefix, root):
    if not root.is_dir():
        return
    base = root.resolve()
    items = []
    for path in _walk_files(root):
        try:
            rel = path.resolve().relative_to(base).as_posix()
        except ValueError:
            rel = path.relative_to(root).as_posix()
        items.append((f'{prefix}/{rel}', path))
    for label, path in sorted(items, key=lambda pair: pair[0]):
        _update_entry(hasher, label, _entry_token(path))


def _collect_file_sha256(hasher, label, path):
    if path.is_file():
        _update_entry(hasher, label, ['sha256', path.stat().st_size, _sha256_file(path)])
    else:
        _update_entry(hasher, label, None)


def _collect_file_fast(hasher, label, path):
    _update_entry(hasher, label, _entry_token(path))


def _digest_casa():
    hasher = hashlib.sha256()
    _collect_file_sha256(hasher, 'project/plan', project.PLAN)
    _collect_tree(hasher, 'project/models', project.MODELS)
    for name in sorted(_CASA_MODULES):
        _collect_file_fast(hasher, f'engine/scene/{name}', SCENE / name)
    _collect_file_fast(hasher, 'engine/build/libdaylight.so', ENGINE_BUILD / 'libdaylight.so')

    source_dir = ENGINE / 'assets' / 'Source'
    texture_files = []
    if source_dir.is_dir():
        for prefix in _CASA_TEXTURE_PREFIXES:
            for path in source_dir.glob(f'{prefix}_*.png'):
                if path.is_file():
                    texture_files.append((f'engine/assets/Source/{path.name}', path))
        for path in _walk_files(source_dir / 'Superficies'):
            rel = path.relative_to(source_dir).as_posix()
            texture_files.append((f'engine/assets/Source/{rel}', path))
    for label, path in sorted(set(texture_files), key=lambda pair: pair[0]):
        _update_entry(hasher, label, _entry_token(path))
    return hasher.hexdigest()


def _read_plan_data():
    try:
        data = json.loads(project.PLAN.read_text(encoding='utf-8'))
        return data if isinstance(data, dict) else {}
    except (OSError, UnicodeDecodeError, ValueError):
        return {}


def _digest_studio(edit_index_path=None):
    hasher = hashlib.sha256()
    index_path = Path(edit_index_path) if edit_index_path is not None else (project.BUILD / 'casa.edit.json')
    _collect_file_fast(hasher, 'package/casa.edit.json', index_path)
    _collect_file_sha256(hasher, 'project/plan', project.PLAN)
    _collect_tree(hasher, 'project/models', project.MODELS)

    plan_data = _read_plan_data()
    imports_dir = project.SCENES / 'imports'
    imports = plan_data.get('studio', {}).get('imports', {})
    if isinstance(imports, dict):
        names = set()
        for value in imports.values():
            if isinstance(value, str) and value:
                names.add(Path(value).name)
            elif isinstance(value, dict):
                for key in ('resource', 'file', 'path'):
                    item = value.get(key)
                    if isinstance(item, str) and item:
                        names.add(Path(item).name)
        for name in sorted(names):
            _collect_file_fast(hasher, f'project/imports/{name}', imports_dir / name)

    creatures = []
    if project.CREATURES.is_dir():
        for path in sorted(project.CREATURES.glob('*.json')):
            if path.is_file():
                creatures.append(path.name)
    _update_entry(hasher, 'project/creatures', creatures)

    for name in sorted(_STUDIO_MODULES):
        _collect_file_fast(hasher, f'engine/scene/{name}', SCENE / name)
    _collect_file_fast(hasher, 'engine/venn/blueprint.inc', ENGINE / 'venn' / 'blueprint.inc')
    return hasher.hexdigest()


def _digest_audio():
    hasher = hashlib.sha256()
    _collect_file_sha256(hasher, 'project/plan', project.PLAN)

    voices = []
    if project.VOICES.is_dir():
        for pattern in ('fala_*.mp3', 'fala_*.ogg'):
            for path in project.VOICES.glob(pattern):
                if path.is_file():
                    voices.append((f'project/voices/{path.name}', path))
    for label, path in sorted(set(voices), key=lambda pair: pair[0]):
        _update_entry(hasher, label, _entry_token(path))

    for name in sorted(_AUDIO_MODULES):
        _collect_file_fast(hasher, f'engine/scene/{name}', SCENE / name)

    sounds_dir = ENGINE / 'assets' / 'Sounds'
    sound_files = []
    if sounds_dir.is_dir():
        for pattern in ('*.mp3', '*.wav', 'P04/*.wav'):
            for path in sounds_dir.glob(pattern):
                if path.is_file():
                    rel = path.relative_to(sounds_dir).as_posix()
                    sound_files.append((f'engine/assets/Sounds/{rel}', path))
    for label, path in sorted(set(sound_files), key=lambda pair: pair[0]):
        _update_entry(hasher, label, _entry_token(path))
    return hasher.hexdigest()


def _compute_digest(pkg, *, edit_index_path=None):
    if pkg == 'casa':
        return _digest_casa()
    if pkg == 'studio':
        return _digest_studio(edit_index_path)
    if pkg == 'audio':
        return _digest_audio()
    raise ValueError(f'pacote desconhecido: {pkg}')


def _read_state():
    path = project.BUILD / STATE_FILE
    if not path.is_file():
        return None
    try:
        data = json.loads(path.read_text(encoding='utf-8'))
    except (OSError, UnicodeDecodeError, ValueError):
        return None
    if (not isinstance(data, dict) or data.get('formato') != FORMAT
            or not isinstance(data.get('pacotes'), dict)):
        return None
    return data


def _write_state_atomic(data):
    target = project.BUILD / STATE_FILE
    payload = json.dumps(data, ensure_ascii=False, indent=2) + '\n'
    tmp_path = None
    try:
        with tempfile.NamedTemporaryFile(
            mode='w',
            encoding='utf-8',
            dir=project.BUILD,
            prefix='.pacotes-',
            suffix='.tmp',
            delete=False,
        ) as handle:
            tmp_path = Path(handle.name)
            handle.write(payload)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp_path, target)
        tmp_path = None
    finally:
        if tmp_path is not None:
            tmp_path.unlink(missing_ok=True)


def _package_current(state, pkg, digest):
    entry = state['pacotes'].get(pkg)
    if not isinstance(entry, dict) or entry.get('digest') != digest:
        return False
    outputs = entry.get('saidas')
    if not isinstance(outputs, dict):
        return False
    required = list(_PACKAGE_OUTPUTS[pkg])
    if pkg == 'casa' and 'casa.sectors' in outputs:
        required.append('casa.sectors')
    for name in required:
        expected_size = outputs.get(name)
        file_path = project.BUILD / name
        if type(expected_size) is not int or not file_path.is_file():
            return False
        if file_path.stat().st_size != expected_size:
            return False
    return True


def stale():
    """Retorna os pacotes ausentes ou desatualizados do projeto ativo."""
    state = _read_state()
    if state is None:
        return list(PACKAGES)
    needed = []
    for pkg in PACKAGES:
        digest = _compute_digest(pkg)
        if not _package_current(state, pkg, digest):
            needed.append(pkg)
    return needed


def _record_outputs(pkg, staging):
    outputs = {}
    names = list(_PACKAGE_OUTPUTS[pkg])
    if pkg == 'casa' and (staging / 'casa.sectors').is_file():
        names.append('casa.sectors')
    for name in names:
        outputs[name] = (staging / name).stat().st_size
    return outputs


def _emit(progress, quiet, stage, share):
    clamped = None if share is None else max(0.0, min(1.0, float(share)))
    if progress is not None:
        progress(stage, clamped)
    if not quiet:
        if clamped is None:
            print(f'{stage}...', file=sys.stderr, flush=True)
        else:
            print(f'{stage}: {round(clamped * 100)}%', file=sys.stderr, flush=True)


def _copy_or_link(src, dst):
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def build(*, force=False, progress=None, quiet=False):
    """Gera de forma incremental e atômica os pacotes do projeto em project.BUILD."""
    started = time.monotonic()
    project.BUILD.mkdir(parents=True, exist_ok=True)
    (project.BUILD / 'dev').mkdir(parents=True, exist_ok=True)

    lock_path = project.BUILD / '.build.lock'
    with lock_path.open('a', encoding='utf-8') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        try:
            state = None if force else _read_state()
            casa_digest = _compute_digest('casa')
            audio_digest = _compute_digest('audio')
            casa_needed = force or state is None or not _package_current(state, 'casa', casa_digest)
            audio_needed = force or state is None or not _package_current(state, 'audio', audio_digest)
            studio_digest = None
            studio_needed = False
            if not casa_needed:
                studio_digest = _compute_digest('studio')
                studio_needed = force or state is None or not _package_current(state, 'studio', studio_digest)

            if not (casa_needed or studio_needed or audio_needed):
                return {
                    'ok': True,
                    'projeto': str(project.ROOT),
                    'pacotes': str(project.BUILD),
                    'reconstruidos': [],
                    'reaproveitados': list(PACKAGES),
                    'duracao_s': round(time.monotonic() - started, 3),
                }

            if casa_needed and not (ENGINE_BUILD / 'libdaylight.so').is_file():
                raise Invalid(
                    'project.build',
                    'libdaylight.so',
                    'biblioteca da engine ausente',
                    'Compile a engine com ./engine/run build.',
                )

            rebuilt = []
            reused = []
            new_state = {
                'formato': FORMAT,
                'pacotes': dict(state['pacotes']) if state is not None else {},
            }
            staged_files = {}
            remove_sectors = False

            staging = Path(tempfile.mkdtemp(prefix='.build-', dir=project.BUILD))
            try:
                if casa_needed:
                    import bake
                    import house

                    _emit(progress, quiet, 'Preparando cena', 0.05)
                    scene = house.read_json(SCENE / 'scene.json')
                    data = house.read_json(project.PLAN)
                    plan = house.load(project.PLAN, scene=scene, data=data)
                    bake.bake(
                        scene,
                        plan,
                        ENGINE_BUILD / 'libdaylight.so',
                        staging / 'casa.vig',
                        removed=data.get('studio', {}).get('removed', {}),
                        report_path=project.BUILD / 'dev' / 'bake-report.json',
                        progress=lambda stage, share: _emit(progress, quiet, stage, share),
                    )
                    rebuilt.append('casa')
                    casa_outputs = _record_outputs('casa', staging)
                    new_state['pacotes']['casa'] = {'digest': casa_digest, 'saidas': casa_outputs}
                    for name in casa_outputs:
                        staged_files[name] = staging / name
                    remove_sectors = 'casa.sectors' not in casa_outputs

                    studio_digest = _compute_digest('studio', edit_index_path=staging / 'casa.edit.json')
                    studio_needed = force or state is None or not _package_current(state, 'studio', studio_digest)
                else:
                    reused.append('casa')

                if studio_needed:
                    import stage

                    _emit(progress, quiet, 'Empacotando studio', 0.85)
                    if not casa_needed:
                        _copy_or_link(project.BUILD / 'casa.edit.json', staging / 'casa.edit.json')
                    stage.build(project.PLAN, staging / 'casa.studio')
                    rebuilt.append('studio')
                    new_state['pacotes']['studio'] = {
                        'digest': studio_digest,
                        'saidas': _record_outputs('studio', staging),
                    }
                    staged_files['casa.studio'] = staging / 'casa.studio'
                else:
                    reused.append('studio')

                if audio_needed:
                    import voices

                    _emit(progress, quiet, 'Empacotando áudio', 0.93)
                    voices.build_pack(project.PLAN, staging / 'audio.pack')
                    rebuilt.append('audio')
                    new_state['pacotes']['audio'] = {
                        'digest': audio_digest,
                        'saidas': _record_outputs('audio', staging),
                    }
                    for name in _PACKAGE_OUTPUTS['audio']:
                        staged_files[name] = staging / name
                else:
                    reused.append('audio')

                for name, src in staged_files.items():
                    os.replace(src, project.BUILD / name)
                if remove_sectors:
                    (project.BUILD / 'casa.sectors').unlink(missing_ok=True)
                _write_state_atomic(new_state)
            finally:
                shutil.rmtree(staging, ignore_errors=True)

            _emit(progress, quiet, 'Pacotes prontos', 1.0)
            return {
                'ok': True,
                'projeto': str(project.ROOT),
                'pacotes': str(project.BUILD),
                'reconstruidos': rebuilt,
                'reaproveitados': reused,
                'duracao_s': round(time.monotonic() - started, 3),
            }
        finally:
            fcntl.flock(lock, fcntl.LOCK_UN)


def ensure(*, progress=None, announce=True, quiet=False):
    """Garante que todos os pacotes do projeto existam e estejam atualizados."""
    needed = stale()
    if not needed:
        return {
            'ok': True,
            'projeto': str(project.ROOT),
            'pacotes': str(project.BUILD),
            'reconstruidos': [],
            'reaproveitados': list(PACKAGES),
            'duracao_s': 0.0,
        }
    if announce:
        print(
            f'Pacotes do projeto "{project.name()}" ausentes ou desatualizados ({", ".join(needed)}); preparando...',
            file=sys.stderr,
            flush=True,
        )
    return build(force=False, progress=progress, quiet=quiet)


def _error_payload(error):
    if isinstance(error, Invalid):
        detail = error.detail
        return {'campo': detail['field'], 'causa': detail['cause'], 'correcao': detail['fix']}
    return {
        'campo': 'pacotes',
        'causa': str(error),
        'correcao': 'Verifique os arquivos do projeto e execute ./engine/run project build.',
    }


def _on_sigterm(_signum, _frame):
    raise SystemExit(1)


def main(argv=None):
    signal.signal(signal.SIGTERM, _on_sigterm)
    parser = argparse.ArgumentParser(prog='pack.py', description='Gera e verifica os pacotes de um projeto em .umbra/.')
    sub = parser.add_subparsers(dest='command', required=True)
    sub.add_parser('ensure', allow_abbrev=False, help='Preparar apenas pacotes ausentes ou desatualizados')
    build_cmd = sub.add_parser('build', allow_abbrev=False, help='Gerar os pacotes do projeto')
    build_cmd.add_argument('--force', action='store_true', help='Gerar todos os pacotes novamente')
    build_cmd.add_argument('--progress-json', action='store_true', help='Emitir progresso em JSON por linha no stdout')
    args = parser.parse_args(argv)

    progress_json = bool(getattr(args, 'progress_json', False))
    try:
        if args.command == 'ensure':
            ensure()
            print(str(project.BUILD), flush=True)
            return 0

        def on_progress(stage, share):
            print(json.dumps({'etapa': stage, 'progresso': share}, ensure_ascii=False), flush=True)

        result = build(
            force=args.force,
            progress=on_progress if progress_json else None,
            quiet=progress_json,
        )
        print(json.dumps(result, ensure_ascii=False), flush=True)
        return 0
    except BaseException as error:
        if isinstance(error, KeyboardInterrupt):
            return 130
        if isinstance(error, SystemExit):
            raise
        if progress_json:
            print(json.dumps({'ok': False, 'erro': _error_payload(error)}, ensure_ascii=False), flush=True)
        else:
            print(f'Pacotes: {error}', file=sys.stderr, flush=True)
        return 1


if __name__ == '__main__':
    sys.exit(main())
