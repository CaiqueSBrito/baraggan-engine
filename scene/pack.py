"""Geração incremental e atômica dos pacotes de execução de um projeto em .umbra/."""
import argparse
import contextlib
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

import acoustics
import cast
import project
from structure import Invalid

SCENE = Path(__file__).resolve().parent
ENGINE = SCENE.parent
ENGINE_BUILD = ENGINE / 'build'
LIVRE = ENGINE_BUILD / 'livre'
MOTION_DIR = ENGINE / 'assets' / 'Motion'
STATE_FILE = 'pacotes.json'
FORMAT = 1
PACKAGES = ('casa', 'studio', 'audio', 'elenco', 'movimento')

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
    'project.py', 'scene.json', 'cast.py', 'motion_base.py',
)
_AUDIO_MODULES = ('voices.py', 'speech.py', 'acoustics.py', 'project.py')
_ELENCO_MODULES = (
    'actors.py', 'actor_motion.py', 'bake.py', 'face_relief.py', 'mouth_inside.py',
    'species_mesh.py', 'species_schema.py', 'cast.py', 'project.py',
)
_MOVIMENTO_MODULES = ('motion_base.py', 'actor_motion.py', 'cast.py')
_PACKAGE_OUTPUTS = {
    'casa': ('casa.vig', 'casa.edit.json', 'casa.estrutura'),
    'studio': ('casa.studio',),
    'audio': ('audio.pack', 'audio_credits.txt'),
    'elenco': ('elenco.vig', 'elenco_creditos.txt'),
    'movimento': ('movimento.vig',),
}
# Etapa e progresso (0 a 1) de cada pacote gerado; os livres são ligados sem etapa.
_STAGES = {
    'casa': ('Preparando cena', 0.05),
    'studio': ('Empacotando studio', 0.85),
    'audio': ('Empacotando áudio', 0.90),
    'elenco': ('Preparando personagens', 0.93),
    'movimento': ('Preparando movimentos', 0.96),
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


def _collect_tree(hasher, prefix, root, *, skip=()):
    if not root.is_dir():
        return
    base = root.resolve()
    items = []
    for path in _walk_files(root):
        resolved = path.resolve()
        if resolved in skip:
            continue
        try:
            rel = resolved.relative_to(base).as_posix()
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


def _same(a, b):
    return Path(a).resolve() == Path(b).resolve()


def _voice_files():
    files = set()
    if project.VOICES.is_dir():
        for pattern in ('fala_*.mp3', 'fala_*.ogg'):
            for path in project.VOICES.glob(pattern):
                if path.is_file():
                    files.add((f'project/voices/{path.name}', path))
    return sorted(files, key=lambda pair: pair[0])


def _cast_elenco_payload(path):
    data = cast._load_json(path)
    payload = {k: v for k, v in data.items() if k not in ('motion', 'movements')}
    if 'held' not in payload:
        payload['held'] = cast._load_json(project.FREE_CAST).get('held', [])
    return payload


def _is_free(pkg):
    """Pacote que o projeto herda do livre: ligado de engine/build/livre, sem gerar nada."""
    if pkg == 'movimento':
        return _same(project.CAST, project.FREE_CAST) or (
            cast.read()['motion'] == cast._load_json(project.FREE_CAST).get('motion', {})
        )
    if pkg == 'elenco':
        if _same(project.CAST, project.FREE_CAST):
            return True
        cast_resolved = project.CAST.resolve()
        only_catalog = all(p.resolve() == cast_resolved for p in _walk_files(project.CAST.parent))
        return only_catalog and _cast_elenco_payload(project.CAST) == _cast_elenco_payload(project.FREE_CAST)
    if pkg == 'audio':
        return _same(project.SOUNDS, project.FREE_SOUNDS) and not _voice_files()
    return False


def _digest_free(pkg):
    hasher = hashlib.sha256()
    for name in _PACKAGE_OUTPUTS[pkg]:
        _collect_file_fast(hasher, f'livre/{name}', LIVRE / name)
    return hasher.hexdigest()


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
    _collect_file_sha256(hasher, 'project/elenco.json', project.CAST)
    _collect_file_sha256(hasher, 'project/sons.json', project.SOUNDS)
    _collect_file_sha256(hasher, 'livre/elenco.json', project.FREE_CAST)
    _collect_file_sha256(hasher, 'livre/sons.json', project.FREE_SOUNDS)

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
    _collect_file_sha256(hasher, 'project/sons.json', project.SOUNDS)
    _collect_file_sha256(hasher, 'livre/sons.json', project.FREE_SOUNDS)
    for label, path in _voice_files():
        _update_entry(hasher, label, _entry_token(path))
    for name in sorted(_AUDIO_MODULES):
        _collect_file_fast(hasher, f'engine/scene/{name}', SCENE / name)
    for effect in acoustics.effects():
        _collect_file_fast(hasher, f'efeito/{effect["name"]}', effect['file'])
    return hasher.hexdigest()


def _digest_elenco():
    hasher = hashlib.sha256()
    _update_entry(hasher, 'project/elenco.json',
                  json.dumps(_cast_elenco_payload(project.CAST), ensure_ascii=False, sort_keys=True))
    _update_entry(hasher, 'livre/elenco.json',
                  json.dumps(_cast_elenco_payload(project.FREE_CAST), ensure_ascii=False, sort_keys=True))
    if not _same(project.CAST, project.FREE_CAST):
        _collect_tree(hasher, 'project/elenco', project.CAST.parent, skip={project.CAST.resolve()})
    catalog = cast.read()
    for item in (*catalog['characters'], *catalog['extras'], *catalog['held']):
        if isinstance(item.get('file'), str):
            _collect_file_fast(hasher, f'elenco/{item["file"]}', cast.locate(item['file']))
        for spec in (item.get('clips') or {}).values():
            if isinstance(spec, dict) and isinstance(spec.get('file'), str):
                _collect_file_fast(hasher, f'elenco/{spec["file"]}', cast.locate(spec['file']))
    for extra in catalog['extras']:
        species = extra.get('species')
        if extra.get('kind') == 'creature' and isinstance(species, str):
            _collect_file_fast(hasher, f'criaturas/{species}.json', project.CREATURES / f'{species}.json')
    for name in sorted(_ELENCO_MODULES):
        _collect_file_fast(hasher, f'engine/scene/{name}', SCENE / name)
    return hasher.hexdigest()


def _digest_movimento():
    hasher = hashlib.sha256()
    table = cast.read()['motion']
    _update_entry(hasher, 'cast/motion', json.dumps(table, ensure_ascii=False, sort_keys=True))
    for path in sorted(MOTION_DIR.glob('locomocao.*')):
        _collect_file_fast(hasher, f'engine/assets/Motion/{path.name}', path)
    for name in sorted(_MOVIMENTO_MODULES):
        _collect_file_fast(hasher, f'engine/scene/{name}', SCENE / name)
    return hasher.hexdigest()


def _compute_digest(pkg, *, edit_index_path=None):
    if _is_free(pkg):
        return _digest_free(pkg)
    if pkg == 'casa':
        return _digest_casa()
    if pkg == 'studio':
        return _digest_studio(edit_index_path)
    if pkg == 'audio':
        return _digest_audio()
    if pkg == 'elenco':
        return _digest_elenco()
    if pkg == 'movimento':
        return _digest_movimento()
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


def _check_free(pkg):
    for name in _PACKAGE_OUTPUTS[pkg]:
        if not (LIVRE / name).is_file():
            raise Invalid(
                'project.build',
                f'livre/{name}',
                'pacote livre ausente',
                'Compile a engine com ./engine/run build.',
            )


def _link_free(pkg, staging):
    for name in _PACKAGE_OUTPUTS[pkg]:
        _copy_or_link(LIVRE / name, staging / name)


def _make_casa(staging, progress, quiet):
    import bake
    import house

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


def _make_studio(staging, progress, quiet):
    import stage

    # Sem casa nova, o estúdio usa o índice de edição do pacote atual.
    if not (staging / 'casa.edit.json').is_file():
        _copy_or_link(project.BUILD / 'casa.edit.json', staging / 'casa.edit.json')
    stage.build(project.PLAN, staging / 'casa.studio')


def _make_audio(staging, progress, quiet):
    import voices

    voices.build_pack(project.PLAN, staging / 'audio.pack')


def _make_elenco(staging, progress, quiet):
    import actors

    actors.build(staging / 'elenco.vig')


def _make_movimento(staging, progress, quiet):
    import motion_base

    motion_base.pack(staging / 'movimento.vig')


_GENERATORS = {
    'casa': _make_casa,
    'studio': _make_studio,
    'audio': _make_audio,
    'elenco': _make_elenco,
    'movimento': _make_movimento,
}


def _needs(state, pkg, digest, force):
    return force or state is None or not _package_current(state, pkg, digest)


def _result(started, rebuilt, reused):
    return {
        'ok': True,
        'projeto': str(project.ROOT),
        'pacotes': str(project.BUILD),
        'reconstruidos': rebuilt,
        'reaproveitados': reused,
        'duracao_s': round(time.monotonic() - started, 3),
    }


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
            digests = {pkg: _compute_digest(pkg) for pkg in PACKAGES}
            needed = {pkg: _needs(state, pkg, digests[pkg], force) for pkg in PACKAGES}
            if not any(needed.values()):
                return _result(started, [], list(PACKAGES))

            free = {pkg: _is_free(pkg) for pkg in PACKAGES}
            for pkg in PACKAGES:
                if needed[pkg] and free[pkg]:
                    _check_free(pkg)
            uses_library = needed['casa'] or (needed['elenco'] and not free['elenco'])
            if uses_library and not (ENGINE_BUILD / 'libdaylight.so').is_file():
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
            staging = Path(tempfile.mkdtemp(prefix='.build-', dir=project.BUILD))
            try:
                for pkg in PACKAGES:
                    if pkg == 'studio' and 'casa' in rebuilt:
                        digests[pkg] = _compute_digest(pkg, edit_index_path=staging / 'casa.edit.json')
                        needed[pkg] = _needs(state, pkg, digests[pkg], force)
                    if not needed[pkg]:
                        reused.append(pkg)
                        continue
                    if free[pkg]:
                        _link_free(pkg, staging)
                    else:
                        label, share = _STAGES[pkg]
                        _emit(progress, quiet, label, share)
                        # Os geradores imprimem avisos; o stdout pode ser o canal JSON de --progress-json.
                        with contextlib.redirect_stdout(sys.stderr):
                            _GENERATORS[pkg](staging, progress, quiet)
                    rebuilt.append(pkg)
                    new_state['pacotes'][pkg] = {
                        'digest': digests[pkg],
                        'saidas': _record_outputs(pkg, staging),
                    }

                for pkg in rebuilt:
                    for name in new_state['pacotes'][pkg]['saidas']:
                        os.replace(staging / name, project.BUILD / name)
                if 'casa' in rebuilt and 'casa.sectors' not in new_state['pacotes']['casa']['saidas']:
                    (project.BUILD / 'casa.sectors').unlink(missing_ok=True)
                _write_state_atomic(new_state)
            finally:
                shutil.rmtree(staging, ignore_errors=True)

            _emit(progress, quiet, 'Pacotes prontos', 1.0)
            return _result(started, rebuilt, reused)
        finally:
            fcntl.flock(lock, fcntl.LOCK_UN)


def ensure(*, progress=None, announce=True, quiet=False):
    """Garante que todos os pacotes do projeto existam e estejam atualizados."""
    needed = stale()
    if not needed:
        return _result(time.monotonic(), [], list(PACKAGES))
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
