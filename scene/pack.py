"""Geração incremental e atômica dos pacotes de execução de um projeto em .umbra/."""
import argparse
import contextlib
from host import DAYLIGHT, directory_lock_fd, lock_file, unlock_file
import hashlib
import stat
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
    'sectors.py', 'project.py', 'vehicle.py', 'vehicle_visual.py', 'material_bank.py',
)
_CASA_TEXTURE_PREFIXES = (
    'paredes', 'reboco', 'plaster', 'verniz', 'wood', 'ladrilho',
    'granilite', 'esmalte', 'linho', 'calcamento', 'terra',
)
_STUDIO_MODULES = (
    'stage.py', 'studio.py', 'models.py', 'editing.py', 'library.py',
    'blueprint.py', 'acoustics.py', 'mirrors.py', 'seats.py', 'house.py', 'structure.py',
    'project.py', 'scene.json', 'cast.py', 'motion_base.py', 'vehicle.py', 'vehicle_visual.py',
)
_AUDIO_MODULES = ('voices.py', 'speech.py', 'acoustics.py', 'project.py')
_ELENCO_MODULES = (
    'actors.py', 'actor_motion.py', 'bake.py', 'face_relief.py', 'mouth_inside.py',
    'species_mesh.py', 'species_schema.py', 'cast.py', 'project.py', 'cast_store.py',
    'stage_store.py', 'blocks.cpp',
)
_MOVIMENTO_MODULES = ('motion_base.py', 'actor_motion.py', 'cast.py')
# Além dos da casa, o que dá geometria e luz ao mundo inteiro. Com eles formam a base: só essa lista a invalida.
# Os demais do estúdio só escrevem tabelas, publicadas sobre a base a cada mudança.
_WORLD_MODULES = (
    'neighborhood.py', 'district.py', 'construction.py', 'streets.py', 'paving.py', 'polygons.py',
    'scenery.py', 'furniture.py', 'fracture.py', 'bar_cmd_space.py',
    'editing.py', 'studio.py', 'stage.py', 'stretch.py', 'terrain_access.py', 'terrain_brush.py',
    'terrain.py', 'terrain_block.py', 'terrain_cover.py', 'terrain_grid.py', 'terrain_heightmap.py',
    'terrain_infra.py', 'terrain_mesh.py', 'terrain_ops.py', 'terrain_profile.py', 'terrain_surface.py',
    'terrain_tiles.py', 'terrain_weights.py', 'pcg_eval.py', 'pcg_ops.py', 'pcg_points.py', 'pcg_schema.py',
    'pcg_space.py', 'regional_changes.py', 'regional_city.py', 'regional.py', 'world_delta.py', 'sectors.py',
    'house_mesh.py', 'house_index.py', 'atlas.py', 'world_sources.py', 'terrain_resize.py', 'vehicle_swap.py',
)
_BASE_MODULES = tuple(sorted({*_CASA_MODULES, *_WORLD_MODULES}))
_JOURNAL_FILE = 'publicacao.json'
_PACKAGE_OUTPUTS = {
    'casa': ('casa.vig', 'casa.edit.json', 'casa.estrutura'),
    'studio': ('casa.studio',),
    'audio': ('audio.pack', 'audio_credits.txt'),
    'elenco': ('elenco.vig', 'elenco_creditos.txt'),
    'movimento': ('movimento.vig',),
}
# Peso relativo entre os pacotes que precisam ser gerados nesta abertura.
_STAGES = {
    'casa': ('Preparando cena', 85),
    'studio': ('Empacotando studio', 5),
    'audio': ('Empacotando áudio', 3),
    'elenco': ('Preparando personagens', 60),
    'movimento': ('Preparando movimentos', 4),
}


def _packages():
    """Pacotes do projeto. No mundo único, o da cena já traz o estúdio do bairro."""
    return PACKAGES if project.world_path() is None else tuple(pkg for pkg in PACKAGES if pkg != 'studio')


def _outputs(pkg):
    outputs = _PACKAGE_OUTPUTS[pkg]
    return outputs + _PACKAGE_OUTPUTS['studio'] if pkg == 'casa' and project.world_path() is not None else outputs


def _scene_source():
    """Cena que o jogo abre: o mundo do projeto ou a planta principal."""
    return project.world_path() or project.PLAN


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
    if not stat.S_ISREG(st.st_mode):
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


def base_signature(library):
    """Código e biblioteca que fazem a geometria e a luz da base, por conteúdo: tocar um arquivo não a refaz."""
    hasher = hashlib.sha256()
    for name in _BASE_MODULES:
        _collect_file_sha256(hasher, f'engine/scene/{name}', SCENE / name)
    _collect_file_sha256(hasher, f'engine/build/{DAYLIGHT}', library)
    return hasher.hexdigest()


def _collect_creatures(hasher):
    for path in sorted(project.CREATURES.glob('*.json')):
        _collect_file_sha256(hasher, f'project/creatures/{path.name}', path)


def _shell(path):
    """A planta como a cena a vê: do bloco de jogo, só o que tira peças ou oculta camadas."""
    try:
        data = json.loads(path.read_text(encoding='utf-8'))
        studio = data.pop('studio', {})
        return [data, studio.get('removed'), studio.get('spatial', {}).get('hidden')]
    except (OSError, UnicodeDecodeError, ValueError, AttributeError):
        return ['arquivo', _entry_token(path)]


def _spoken(path):
    """Da cena, o áudio só grava as falas: pintar o terreno ou mudar uma regra não o refaz."""
    try:
        return json.loads(path.read_text(encoding='utf-8')).get('studio', {}).get('npcs')
    except (OSError, UnicodeDecodeError, ValueError, AttributeError):
        return ['arquivo', _entry_token(path)]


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
    _update_entry(hasher, 'project/plan', _shell(project.PLAN))
    _update_entry(hasher, 'project/vehicle', str(project.VEHICLE))
    _collect_tree(hasher, 'project/models', project.MODELS)
    for name in sorted(_CASA_MODULES):
        _collect_file_fast(hasher, f'engine/scene/{name}', SCENE / name)
    _collect_file_fast(hasher, f'engine/build/{DAYLIGHT}', ENGINE_BUILD / DAYLIGHT)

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


def _digest_world(*, dependencies=False):
    """Entradas do pacote do mundo, lidas por arquivo para não montar o mundo só para conferir.

    Com `dependencies`, só o que troca a base: o conteúdo do projeto é publicado sobre ela, e o índice de
    cada pacote confere texturas, modelos e veículo."""
    hasher = hashlib.sha256()
    world = project.WORLD
    _update_entry(hasher, 'engine/base', base_signature(ENGINE_BUILD / DAYLIGHT))
    if dependencies:
        _update_entry(hasher, 'project/path', [str(world), str(project.PLAN)])
        return hasher.hexdigest()
    _collect_file_sha256(hasher, 'project/world', world)
    try:
        data = json.loads(world.read_text(encoding='utf-8'))
    except (OSError, UnicodeDecodeError, ValueError):
        data = None
    if isinstance(data, dict):
        rows = data.get('buildings')
        plans = {row['plan'] for row in rows if isinstance(row, dict) and isinstance(row.get('plan'), str)} \
            if isinstance(rows, list) else set()
        for plan in sorted(plans):
            _collect_file_sha256(hasher, f'project/plans/{plan}', world.parent / plan)
        imports = data.get('studio', {}).get('imports', {})
        for name in sorted({Path(item['file']).as_posix() for item in imports.values()
                            if isinstance(item, dict) and isinstance(item.get('file'), str)}):
            _collect_file_fast(hasher, f'project/imports/{name}', world.parent / name)
        terrain = data.get('world')
        if isinstance(terrain, dict) and terrain.get('enabled') and 'surface' in terrain:
            import terrain_tiles
            _update_entry(hasher, 'project/terrain', terrain_tiles.signature(terrain))
    _update_entry(hasher, 'project/vehicle', str(project.VEHICLE))
    _collect_tree(hasher, 'project/models', project.MODELS)
    _collect_file_sha256(hasher, 'project/elenco.json', project.CAST)
    _collect_file_sha256(hasher, 'project/sons.json', project.SOUNDS)
    _collect_file_sha256(hasher, 'livre/elenco.json', project.FREE_CAST)
    _collect_file_sha256(hasher, 'livre/sons.json', project.FREE_SOUNDS)
    _collect_creatures(hasher)
    for name in sorted({*_STUDIO_MODULES, 'life.py', 'seats.py'} - set(_BASE_MODULES)):
        _collect_file_sha256(hasher, f'engine/scene/{name}', SCENE / name)
    _collect_file_sha256(hasher, 'engine/src/blueprint/blueprint.inc', ENGINE / 'src/blueprint/blueprint.inc')
    _collect_tree(hasher, 'engine/assets/Source', ENGINE / 'assets' / 'Source')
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
    _update_entry(hasher, 'project/vehicle', str(project.VEHICLE))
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

    _collect_creatures(hasher)

    for name in sorted(_STUDIO_MODULES):
        _collect_file_fast(hasher, f'engine/scene/{name}', SCENE / name)
    _collect_file_fast(hasher, 'engine/src/blueprint/blueprint.inc', ENGINE / 'src/blueprint/blueprint.inc')
    return hasher.hexdigest()


def _digest_audio():
    hasher = hashlib.sha256()
    _update_entry(hasher, 'project/falas', _spoken(_scene_source()))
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
    folder = project.CAST.parent
    if not _same(project.CAST, project.FREE_CAST):
        _collect_tree(hasher, 'project/elenco', folder, skip={project.CAST.resolve()})
    catalog = cast.read()
    files = {}
    for item in (*catalog['characters'], *catalog['extras'], *catalog['held']):
        if isinstance(item.get('file'), str):
            files[item['file']] = None
        for spec in (item.get('clips') or {}).values():
            if isinstance(spec, dict) and isinstance(spec.get('file'), str):
                files[spec['file']] = None
    for name in files:
        path = cast.locate(name)
        if not path.is_relative_to(folder) or '..' in path.parts:
            _collect_file_fast(hasher, f'elenco/{name}', path)
    for extra in catalog['extras']:
        species = extra.get('species')
        if extra.get('kind') == 'creature' and isinstance(species, str):
            _collect_file_fast(hasher, f'criaturas/{species}.json', project.CREATURES / f'{species}.json')
    _update_entry(hasher, 'processador', _cast_version())
    return hasher.hexdigest()


def _cast_version():
    hasher = hashlib.sha256()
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
        return _digest_casa() if project.world_path() is None else _digest_world()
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
    # Com uma publicação pela metade, os arquivos não correspondem a estado nenhum até `build` completá-la.
    if not path.is_file() or (project.BUILD / _JOURNAL_FILE).is_file():
        return None
    try:
        data = json.loads(path.read_text(encoding='utf-8'))
    except (OSError, UnicodeDecodeError, ValueError):
        return None
    if (not isinstance(data, dict) or data.get('formato') != FORMAT
            or not isinstance(data.get('pacotes'), dict)):
        return None
    return data


def _write_json_atomic(target, data):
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


def _finish_publication(journal):
    staging = project.BUILD / journal['staging']
    for source, target in journal['moves']:
        if (staging / source).is_file():  # Ausente: já tinha sido movido antes da interrupção.
            os.replace(staging / source, project.BUILD / target)
    for name in journal['removals']:
        (project.BUILD / name).unlink(missing_ok=True)
    _write_json_atomic(project.BUILD / STATE_FILE, journal['state'])
    (project.BUILD / _JOURNAL_FILE).unlink()


def _recover():
    """Completa uma publicação interrompida e descarta preparos abandonados. Só sob a trava."""
    path = project.BUILD / _JOURNAL_FILE
    if path.is_file():
        _finish_publication(json.loads(path.read_bytes()))
    for pattern in ('.build-*', '.publish-*'):
        for staging in project.BUILD.glob(pattern):
            shutil.rmtree(staging, ignore_errors=True)


def _package_current(state, pkg, digest, *, check_inputs=True):
    entry = state['pacotes'].get(pkg)
    if not isinstance(entry, dict) or entry.get('digest') != digest:
        return False
    outputs = entry.get('saidas')
    if not isinstance(outputs, dict):
        return False
    if pkg == 'elenco':
        if not _blocks_current(entry):
            return False
        if check_inputs and any(_entry_token(Path(p)) != s for p, s in entry.get('inputs', {}).items()):
            return False
    required = list(_outputs(pkg))
    if pkg == 'casa':
        required.extend(name for name in ('casa.sectors','casa.texhi') if name in outputs)
    for name in required:
        expected_size = outputs.get(name)
        file_path = project.BUILD / name
        if type(expected_size) is not int or not file_path.is_file():
            return False
        if file_path.stat().st_size != expected_size:
            return False
    return True


def _blocks_current(entry):
    import cast_store
    for key, size in entry.get('blocks', {}).items():
        path = project.BUILD / cast_store._path(key)
        try:
            info = path.stat()
        except FileNotFoundError:
            return False
        if not stat.S_ISREG(info.st_mode) or info.st_size != size:
            return False
    return True


def cast_pending():
    state = _read_state()
    return not state or not _package_current(state, 'elenco', _compute_digest('elenco'))


def prepared_studio(doc):
    """Geometria já calculada para a planta inicial, nunca para rascunhos ou outra cena."""
    if doc.neighborhood or project.world_path() is not None or doc.path != project.PLAN.resolve():
        return None
    state = _read_state()
    if not state or not _package_current(state, 'studio', _digest_studio()) or doc.data != _read_plan_data():
        return None
    size = state['pacotes']['studio']['saidas']['casa.studio']
    with (project.BUILD / 'casa.studio').open('rb') as file:
        length = int.from_bytes(file.read(4), 'little')
        if not 0 < length <= size - 8:
            return None
        try:
            table = json.loads(file.read(length))
        except (UnicodeDecodeError, ValueError):
            return None
        if not isinstance(table, dict) or table.get('root') != 'A' or not isinstance(table.get('names'), dict):
            return None
        payload_size = int.from_bytes(file.read(4), 'little')
        if length + 8 + payload_size != size:
            return None
        payload = file.read(payload_size)
        if len(payload) != payload_size:
            return None
    return table, payload


def stale():
    """Retorna os pacotes ausentes ou desatualizados do projeto ativo."""
    state = _read_state()
    if state is None:
        return list(_packages())
    needed = []
    for pkg in _packages():
        digest = _compute_digest(pkg)
        if not _package_current(state, pkg, digest):
            needed.append(pkg)
    return needed


def world_current():
    """O pacote do mundo único corresponde ao que está no disco."""
    state = _read_state()
    return bool(state) and _package_current(state, 'casa', _compute_digest('casa'))


def _record_outputs(pkg, staging):
    outputs = {}
    names = list(_outputs(pkg))
    if pkg == 'casa':
        names.extend(name for name in ('casa.sectors','casa.texhi') if (staging / name).is_file())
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


def _previous_base(doc, state, dependencies, signatures):
    """Publicação anterior de onde recompor só as regiões que mudaram: (documento dela, plantas mudadas) ou None."""
    import bake
    import world_delta

    previous = state['pacotes'].get('casa', {}) if state else {}
    source = project.BUILD / 'dev' / 'mundo-base.json'
    if not (doc.world and doc.world['enabled'] and previous.get('dependencies') == dependencies
            and _package_current(state, 'casa', previous['digest']) and source.is_file()
            and _sha256_file(source) == previous.get('source')):
        return None
    # Uma planta removida do projeto não pode mais ser lida para recompor o estado anterior.
    if not all((doc.path.parent / name).is_file() for name in previous.get('plans', {})):
        return None
    before = doc._candidate(json.loads(source.read_bytes()))
    if not world_delta.compatible(before, doc):
        return None
    return before, {name for name, token in signatures.items() if previous.get('plans', {}).get(name) != token}


def lacks_base(needed):
    """Entre os pacotes `needed`, a cena do mundo pede o mapa inteiro: não há publicação de onde recompor."""
    if 'casa' not in needed or project.world_path() is None:
        return False
    import editing
    import pantry

    doc = editing.Document(project.WORLD, neighborhood=True)
    if not (doc.world and doc.world['enabled']):
        return False
    state = _read_state()
    return _previous_base(doc, state, _digest_world(dependencies=True), pantry.plan_signatures(doc)) is None


def _make_world(staging, progress, state):
    import bake
    import editing
    import neighborhood
    import occurrence
    import pantry
    import studio
    import world_delta

    doc = editing.Document(project.WORLD, neighborhood=True)
    output = staging / 'casa.vig'
    primary = occurrence.primary(doc)
    dependencies = _digest_world(dependencies=True)
    # Uma planta compartilhada invalida as suas instâncias, não o relevo nem o atlas do mundo.
    signatures = pantry.plan_signatures(doc)
    details = dict(dependencies=dependencies, plans=signatures)
    if reusable := _previous_base(doc, state, dependencies, signatures):
        before, changed = reusable
        path = project.BUILD / 'casa.vig'
        base = world_delta.Base(path, bake.require_base(path, path.with_suffix('.edit.json')))
        delta = world_delta.publish(before, doc, base, output.with_suffix('.studio'), primary, progress, changed)
        if delta is not None:
            details['regional'] = delta
    shelf = name = None
    if 'regional' not in details:
        if doc.world and doc.world['enabled']:
            # A área do editor parte desta mesma base; o nome é pedido antes, como um arquivo pode mudar no preparo.
            shelf = pantry.Pantry(project.BUILD / 'dev' / 'pacotes', ENGINE_BUILD / DAYLIGHT)
            name = shelf.name(pantry.content(doc, None, studio.contents(doc.data), plans=signatures), regional=True)
        neighborhood.build(doc, [], output, ENGINE_BUILD / DAYLIGHT, primary=primary, progress=progress)
        report = output.with_suffix('.report.json')
        if report.is_file():
            os.replace(report, project.BUILD / 'dev' / 'bake-report.json')
    def store_base():
        base = dict(path=str(doc.path), data=doc.data, plans=signatures)
        output.with_suffix('.source.json').write_bytes(json.dumps(base, ensure_ascii=False, separators=(',', ':')).encode())
        shelf.store(name, output)

    if not doc._fresh():
        # Só o documento mudou: a base continua inteira para o conteúdo que a gerou e serve à vista já aberta.
        if shelf and _digest_world(dependencies=True) == dependencies and pantry.plan_signatures(doc) == signatures:
            store_base()
        raise ValueError('O mundo mudou durante o preparo. Prepare a cena novamente.')
    snapshot = staging / 'mundo-base.json'
    snapshot.write_bytes(json.dumps(doc.data, ensure_ascii=False, separators=(',', ':')).encode())
    details['source'] = _sha256_file(snapshot)
    if shelf:
        store_base()
    return details


def _make_casa(staging, progress):
    import bake
    import bar_cmd_space
    import house

    scene = house.read_json(SCENE / 'scene.json')
    data = house.read_json(project.PLAN)
    plan = house.load(project.PLAN, scene=scene, data=data)
    bake.bake(
        scene,
        plan,
        ENGINE_BUILD / DAYLIGHT,
        staging / 'casa.vig',
        removed=data.get('studio', {}).get('removed', {}),
        concealed=bar_cmd_space.concealed(data.get('studio', {})),
        report_path=project.BUILD / 'dev' / 'bake-report.json',
        progress=progress,
    )


def _make_studio(staging, progress):
    import stage

    # Sem casa nova, o estúdio usa o índice de edição do pacote atual.
    if not (staging / 'casa.edit.json').is_file():
        _copy_or_link(project.BUILD / 'casa.edit.json', staging / 'casa.edit.json')
    stage.build(project.PLAN, staging / 'casa.studio')


def _make_audio(staging, progress):
    import voices

    voices.build_pack(_scene_source(), staging / 'audio.pack')


def _make_elenco(staging, progress):
    import cast_store

    try:
        return cast_store.build(staging, progress, _cast_version(), _entry_token)
    finally:
        (project.BUILD / 'dev' / 'elenco-priority').unlink(missing_ok=True)


def _make_movimento(staging, progress):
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


def _with_campaign(result):
    """No mundo único, a campanha acompanha o pacote: muda com os manifestos, sem gerar cena."""
    if project.world_path() is None:
        # O motor entra em campanha pela presença do arquivo: o projeto que deixou o mundo não pode mantê-lo.
        (project.BUILD / 'campanha.json').unlink(missing_ok=True)
        return result
    import campaign

    result['campanha'] = str(campaign.path())
    result['avisos'] = campaign.write()
    for warning in result['avisos']:
        print(warning, file=sys.stderr, flush=True)
    return result


def _result(started, rebuilt, reused):
    return {
        'ok': True,
        'projeto': str(project.ROOT),
        'pacotes': str(project.BUILD),
        'reconstruidos': rebuilt,
        'reaproveitados': reused,
        'duracao_s': round(time.monotonic() - started, 3),
    }


@contextlib.contextmanager
def _publication_guard(rebuilt, digests):
    """Não publique uma geração ultrapassada por uma gravação do editor ou do terminal."""
    if 'casa' not in rebuilt or project.world_path() is None:
        yield
        return
    fd = directory_lock_fd(project.WORLD.parent)
    try:
        lock_file(fd)
        if _digest_world() != digests['casa']:
            raise ValueError('O mundo mudou durante o preparo. Prepare a cena novamente.')
        yield
    finally:
        os.close(fd)


def build(*, force=False, progress=None, quiet=False, editor=False, scene=True):
    """Gera de forma incremental e atômica os pacotes do projeto em project.BUILD.

    Sem `scene`, prepara o que o editor precisa para abrir enquanto a cena do mundo ainda não saiu."""
    started = time.monotonic()
    project.BUILD.mkdir(parents=True, exist_ok=True)
    (project.BUILD / 'dev').mkdir(parents=True, exist_ok=True)

    lock_path = project.BUILD / '.build.lock'
    with lock_path.open('a', encoding='utf-8') as lock:
        lock_file(lock)
        try:
            _recover()
            packages = tuple(pkg for pkg in _packages() if scene or pkg not in ('casa', 'studio'))
            # A campanha acompanha a cena: sem ela publicada, fica como está.
            finish = _with_campaign if scene else (lambda result: result)
            state = None if force else _read_state()
            digests = {pkg: _compute_digest(pkg) for pkg in packages}
            needed = {pkg: _needs(state, pkg, digests[pkg], force) for pkg in packages}
            if not any(needed.values()):
                return finish(_result(started, [], list(packages)))

            free = {pkg: _is_free(pkg) for pkg in packages}
            # A abertura usa a última publicação íntegra; a Shelf prepara a nova fora da janela.
            if editor and needed['elenco'] and not free['elenco']:
                previous = state['pacotes'].get('elenco') if state else None
                if previous and _package_current(state, 'elenco', previous['digest'], check_inputs=False):
                    needed['elenco'] = False
                else:
                    free['elenco'] = True
                    digests['elenco'] = _digest_free('elenco')
            for pkg in packages:
                if needed[pkg] and free[pkg]:
                    _check_free(pkg)
            uses_library = needed.get('casa') or (needed['elenco'] and not free['elenco'])
            if uses_library and not (ENGINE_BUILD / DAYLIGHT).is_file():
                raise Invalid(
                    'project.build',
                    DAYLIGHT,
                    'biblioteca da engine ausente',
                    'Compile a engine com ./engine/run build.',
                )

            # O índice novo da casa pode invalidar o estúdio. Reserve a etapa até conferir.
            pending = {pkg for pkg in packages if needed[pkg] and not free[pkg]}
            if 'casa' in pending and 'studio' in packages:
                pending.add('studio')
            total = sum(_STAGES[pkg][1] for pkg in pending)
            completed = 0
            rebuilt = []
            reused = []
            new_state = {
                'formato': FORMAT,
                'pacotes': dict(state['pacotes']) if state is not None else {},
            }
            staging = Path(tempfile.mkdtemp(prefix='.build-', dir=project.BUILD))
            try:
                for pkg in packages:
                    if pkg == 'studio' and 'casa' in rebuilt:
                        digests[pkg] = _compute_digest(pkg, edit_index_path=staging / 'casa.edit.json')
                        needed[pkg] = _needs(state, pkg, digests[pkg], force)
                        if not needed[pkg]:
                            total -= _STAGES[pkg][1]
                    if not needed[pkg]:
                        reused.append(pkg)
                        continue
                    details = {}
                    if free[pkg]:
                        _link_free(pkg, staging)
                    else:
                        label, weight = _STAGES[pkg]
                        def report(stage, fraction):
                            _emit(progress, quiet, stage, (completed + weight * fraction) / total)
                        report(label, 0)
                        # Os geradores imprimem avisos; o stdout pode ser o canal JSON de --progress-json.
                        with contextlib.redirect_stdout(sys.stderr):
                            if pkg == 'casa' and project.world_path() is not None:
                                details = _make_world(staging, report, state)
                            else:
                                details = _GENERATORS[pkg](staging, report) or {}
                        if pkg == 'elenco' and digests[pkg] != _compute_digest(pkg):
                            raise ValueError('O elenco mudou durante o preparo. Atualize os personagens novamente.')
                        completed += weight
                    rebuilt.append(pkg)
                    if 'regional' in details:
                        outputs = dict(state['pacotes'][pkg]['saidas'])
                        for name in {*outputs, 'casa.texhi'}:  # A troca do veículo pode criá-lo.
                            if (staging / name).is_file():
                                outputs[name] = (staging / name).stat().st_size
                        for name in details['regional'].get('dropped', ()):
                            outputs.pop(name, None)
                    else:
                        outputs = _record_outputs(pkg, staging)
                    new_state['pacotes'][pkg] = {'digest': digests[pkg], 'saidas': outputs, **details}

                moves, removals = [], []
                for pkg in rebuilt:
                    entry = new_state['pacotes'][pkg]
                    moves.extend((name, name) for name in entry['saidas']
                                 if 'regional' not in entry or (staging / name).is_file())
                if (staging / 'mundo-base.json').is_file():
                    moves.append(('mundo-base.json', 'dev/mundo-base.json'))
                if 'casa' in rebuilt:
                    removals.extend(name for name in ('casa.sectors', 'casa.texhi')
                                    if name not in new_state['pacotes']['casa']['saidas'])
                if 'elenco' in rebuilt:
                    for name in ('elenco-report.json', 'elenco-library.json'):
                        if free['elenco']:
                            removals.append(f'dev/{name}')
                        else:
                            moves.append((name, f'dev/{name}'))
                # A geração inteira está pronta: daqui em diante uma interrupção se completa na próxima vez. O nome
                # novo a tira da faxina de preparos abandonados, que o menu faz ao cancelar.
                with _publication_guard(rebuilt, digests):
                    staging = staging.rename(staging.with_name(staging.name.replace('.build-', '.publish-', 1)))
                    journal = dict(staging=staging.name, moves=moves, removals=removals, state=new_state)
                    _write_json_atomic(project.BUILD / _JOURNAL_FILE, journal)
                    _finish_publication(journal)
            finally:
                if not (project.BUILD / _JOURNAL_FILE).is_file():
                    shutil.rmtree(staging, ignore_errors=True)

            _emit(progress, quiet, 'Pacotes prontos', 1.0)
            return finish(_result(started, rebuilt, reused))
        finally:
            unlock_file(lock)


def ensure(*, progress=None, announce=True, quiet=False):
    """Garante que todos os pacotes do projeto existam e estejam atualizados."""
    needed = stale()
    if not needed:
        return _with_campaign(_result(time.monotonic(), [], list(_packages())))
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
    build_cmd.add_argument('--editor', action='store_true', help='Verificar o módulo antes de preparar o editor')
    build_cmd.add_argument('--progress-json', action='store_true', help='Emitir progresso em JSON por linha no stdout')
    build_cmd.add_argument('--no-scene', action='store_true',
                           help='Preparar tudo menos a cena; o editor a conclui com a janela aberta')
    args = parser.parse_args(argv)

    progress_json = bool(getattr(args, 'progress_json', False))
    try:
        import oven

        oven.limit_workers()
        if args.command == 'ensure':
            ensure()
            print(str(project.BUILD), flush=True)
            return 0

        if args.editor:
            import native_module

            # O menu ainda pode exibir a falha. A abertura verifica o binário de novo antes de executá-lo.
            try:
                native_module.arguments()
            except (OSError, ValueError) as error:
                raise Invalid('project', 'modulo', str(error),
                              'Se confiar no código do projeto, recompile com build --module.') from error

        # Os geradores redirecionam stdout para stderr; preserve o canal do menu.
        channel = sys.stdout

        def on_progress(stage, share):
            print(json.dumps({'etapa': stage, 'progresso': share}, ensure_ascii=False), file=channel, flush=True)

        result = build(
            force=args.force,
            editor=args.editor,
            scene=not args.no_scene,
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
