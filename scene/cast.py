"""Catálogo do elenco (elenco.json): o do projeto somado ao livre, sem NumPy no import."""
import copy
from functools import lru_cache
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
from tempfile import TemporaryDirectory
import threading
import unicodedata

import guide
import oven
import project
from structure import Invalid

_LISTS = ('characters', 'extras', 'held')
_TABLES = ('motion', 'finishes', 'movements')
_ID_RE = re.compile(r'^[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$')
_SUPPORTED_FORMATS = ('.glb', '.gltf', '.fbx')
_INSPECT_CACHE = {}


def _load_json(path):
    try:
        data = json.loads(Path(path).read_text(encoding='utf-8'))
    except json.JSONDecodeError as error:
        raise ValueError(f'{path}: JSON inválido: {error}') from error
    if not isinstance(data, dict):
        raise ValueError(f'{path}: o catálogo deve ser um objeto JSON')
    for key in _LISTS:
        if key in data and not isinstance(data[key], list):
            raise ValueError(f'{path}: "{key}" deve ser uma lista')
    for key in _TABLES:
        if key in data and not isinstance(data[key], dict):
            raise ValueError(f'{path}: "{key}" deve ser um objeto')
    return data


def read(path=None):
    """Catálogo de `path` (padrão: o do projeto), com as cinco chaves sempre presentes.

    Sem `held`, herda o da engine; `motion` soma os perfis do livre com os do projeto.
    """
    path = Path(project.CAST if path is None else path).resolve()
    free = project.FREE_CAST.resolve()
    data = _load_json(path)
    base = data if path == free else _load_json(free)
    result = {key: data.get(key, []) for key in _LISTS}
    result['held'] = data.get('held', base.get('held', []))
    result['motion'] = {**base.get('motion', {}), **data.get('motion', {})}
    result['finishes'] = data.get('finishes', {})
    result['movements'] = {**base.get('movements', {}), **data.get('movements', {})}
    return result


def bundle_motion(table: dict, movements: dict | None = None) -> dict:
    """Embute em `table` as definições `@id` dos movimentos referenciados por `movement`."""
    if not isinstance(table, dict):
        return table
    used = {
        entry['movement']
        for entry in table.values()
        if isinstance(entry, dict) and isinstance(entry.get('movement'), str) and entry['movement']
    }
    if not used:
        return table
    defs = read()['movements'] if movements is None else movements
    return {**table, **{f'@{mid}': defs[mid] for mid in sorted(used) if mid in defs}}


@lru_cache(maxsize=None)
def _scene_movements(path, _stamp):
    """(movimento, dono) de cada escolha de uma cena; `_stamp` faz reler só o arquivo que mudou."""
    try:
        data = json.loads(path.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return ()
    studio_data = data.get('studio') if isinstance(data, dict) else None
    motion = studio_data.get('motion') if isinstance(studio_data, dict) else None
    if not isinstance(motion, dict):
        return ()
    return tuple((entry['movement'], owner) for owner, entry in sorted(motion.items())
                 if isinstance(entry, dict) and isinstance(entry.get('movement'), str))


def movements() -> dict:
    """Movimentos do projeto por ID, cada um com `uses`: quem o usa nas cenas gravadas."""
    table = {mid: {**spec, 'uses': []} for mid, spec in sorted(read()['movements'].items())}
    if not table or not project.SCENES.is_dir():
        return table
    for path in sorted(project.SCENES.rglob('*.json')):
        if '.vigilia-history' in path.parts:
            continue
        status = path.stat()
        for mid, owner in _scene_movements(path, (status.st_mtime_ns, status.st_size)):
            if mid in table:
                table[mid]['uses'].append({'tipo': 'npc' if '/npc/' in owner else 'modelo',
                                           'cena': path.relative_to(project.ROOT).as_posix(), 'peca': owner})
    return table


def locate(file, path=None):
    """Arquivo de um `file` do catálogo: na pasta do catálogo, ou na do livre quando não existe ali."""
    catalog = Path(project.CAST if path is None else path).resolve().parent
    local = catalog / file
    if local.exists():
        return local
    free = project.FREE_CAST.parent / file
    return free if free.exists() else local


def usual(data=None):
    """Personagem de sempre: o extra de `kind: player`, com arma; sem ele, o primeiro personagem, sem arma."""
    data = read() if data is None else data
    for extra in data['extras']:
        if extra.get('kind') == 'player':
            return dict(id=extra['id'], name=extra['name'], armed=True, view=bool(extra.get('view')))
    if not data['characters']:
        raise ValueError('o elenco precisa de pelo menos um personagem')
    first = data['characters'][0]
    return dict(id=first['id'], name=first['name'], armed=False, view=False)


def project_catalog_path() -> Path:
    return (project.ROOT / 'elenco' / 'elenco.json').resolve()


def _refresh_project_state():
    project._STATE = None


def _undo_dir() -> Path:
    return (project.BUILD / 'dev' / 'cast-undo').resolve()


def _has_undo() -> bool:
    index = _undo_dir() / 'index.json'
    if not index.is_file():
        return False
    try:
        items = json.loads(index.read_text(encoding='utf-8'))
        return isinstance(items, list) and len(items) > 0
    except (OSError, ValueError):
        return False


def _write_atomic(path: Path, raw: bytes):
    import bake

    path.parent.mkdir(parents=True, exist_ok=True)
    with bake.staged(path) as handle:
        handle.write(raw)
        if hasattr(os, 'fchmod') and path.exists():
            os.fchmod(handle.fileno(), path.stat().st_mode & 0o777)
        bake.replace(handle, path)


def _slug(text: str) -> str:
    ascii_text = unicodedata.normalize('NFKD', text).encode('ascii', 'ignore').decode('ascii').lower()
    cleaned = '-'.join(re.findall(r'[a-z0-9]+', ascii_text))[:48].rstrip('-')
    return cleaned or 'personagem'


def _clean_name(stem: str) -> str:
    name = re.sub(r'[_\-]+', ' ', stem).strip()
    return name[:1].upper() + name[1:] if name else 'Personagem'


def _unique_id(base: str, existing: set) -> str:
    if base not in existing:
        return base
    for n in range(2, 10000):
        candidate = f'{base[:58]}-{n}'
        if candidate not in existing:
            return candidate
    return f'{base[:50]}-novo'


def _existing_ids(data: dict) -> set:
    ids = set()
    for key in _LISTS:
        for item in data.get(key, ()):
            if isinstance(item, dict):
                if isinstance(item.get('id'), str):
                    ids.add(item['id'])
                elif isinstance(item.get('species'), str):
                    ids.add(item['species'])
    return ids


def find_blender() -> Path | None:
    """Procura o executável do Blender para converter arquivos FBX em GLB."""
    env = os.environ.get('BLENDER_EXECUTABLE', '').strip()
    if env:
        path = Path(env)
        if path.is_file() and os.access(path, os.X_OK):
            return path.resolve()
    cache = Path(__file__).resolve().parents[1] / 'build' / 'CMakeCache.txt'
    if cache.is_file():
        for line in cache.read_text(encoding='utf-8', errors='replace').splitlines():
            if line.startswith('BLENDER_EXECUTABLE:'):
                raw = line.split('=', 1)[-1].strip()
                if raw and Path(raw).is_file() and os.access(raw, os.X_OK):
                    return Path(raw).resolve()
    which = shutil.which('blender')
    if which:
        return Path(which).resolve()
    for fallback in ('/usr/bin/blender', '/snap/bin/blender'):
        path = Path(fallback)
        if path.is_file() and os.access(path, os.X_OK):
            return path.resolve()
    return None


def _glb_has_external_uri(path: Path) -> bool:
    with path.open('rb') as handle:
        head = handle.read(20)
        if len(head) < 20 or struct.unpack_from('<4sI', head, 0)[0] != b'glTF':
            return False
        size, kind = struct.unpack_from('<I4s', head, 12)
        if kind != b'JSON':
            return False
        doc = json.loads(handle.read(size).decode('utf-8'))
    for section in ('buffers', 'images'):
        for item in doc.get(section, ()):
            if isinstance(item, dict) and 'uri' in item:
                return True
    return False


def _prepare_glb(source: Path, tmp_dir: Path, entity='cast', field='file') -> tuple[Path, list[str]]:
    source = Path(source).expanduser()
    ext = source.suffix.lower()
    if ext not in _SUPPORTED_FORMATS:
        raise Invalid(entity, field, f'formato não suportado: {source.suffix or "(sem extensão)"}',
                      'Use um arquivo .glb, .gltf ou .fbx.')
    if not source.is_file():
        raise Invalid(entity, field, f'arquivo não encontrado: {source}',
                      'Informe o caminho de um arquivo existente.')
    resolved = source.resolve()
    if ext == '.glb':
        try:
            needs_pack = _glb_has_external_uri(resolved)
        except (OSError, ValueError, struct.error):
            return resolved, []
        if not needs_pack:
            return resolved, []
        import library

        out = tmp_dir / f'{resolved.stem}.glb'
        try:
            chunks = library._pack(resolved)
        except (OSError, ValueError, KeyError, IndexError, struct.error) as error:
            raise Invalid(entity, field, f'falha ao empacotar GLB: {error}',
                          'Verifique as dependências do arquivo glTF.') from error
        out.write_bytes(b''.join(chunks))
        return out, ['Dependências externas do GLB embutidas no arquivo importado.']
    if ext == '.gltf':
        import library

        out = tmp_dir / f'{resolved.stem}.glb'
        try:
            chunks = library._pack(resolved)
        except (OSError, ValueError, KeyError, IndexError, struct.error) as error:
            raise Invalid(entity, field, f'falha ao converter glTF para GLB: {error}',
                          'Verifique se o .gltf e seus arquivos auxiliares estão na mesma pasta.') from error
        out.write_bytes(b''.join(chunks))
        return out, ['Convertido de glTF para GLB autocontido.']

    # FBX exige Blender para conversão.
    blender = find_blender()
    if blender is None:
        raise Invalid(entity, field, 'arquivo FBX exige o Blender instalado para conversão',
                      'Instale o Blender ou exporte o personagem em GLB (.glb) no seu programa 3D.')
    out = tmp_dir / f'{resolved.stem}.glb'
    script = (
        'import json, os, sys, bpy\n'
        'src, dst = json.loads(os.environ["VIGILIA_FBX_PATHS"])\n'
        'try: import numpy\n'  # O Blender dos repositórios do Ubuntu vem sem ele.
        'except ImportError: sys.exit("SEM_NUMPY")\n'
        'bpy.ops.wm.read_factory_settings(use_empty=True)\n'
        'bpy.ops.import_scene.fbx(filepath=src)\n'
        'bpy.ops.export_scene.gltf(filepath=dst, export_format="GLB", export_animations=True, export_skins=True)\n'
    )
    env = dict(os.environ, VIGILIA_FBX_PATHS=json.dumps([str(resolved), str(out)]))
    env.pop('LD_LIBRARY_PATH', None)  # As bibliotecas da engine não servem ao Blender.
    try:
        proc = subprocess.run(
            [str(blender), '--background', '--factory-startup', '--python-exit-code', '1', '--python-expr', script],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace', timeout=180,
        )
    except (OSError, subprocess.SubprocessError) as error:
        raise Invalid(entity, field, f'falha ao executar o Blender: {error}',
                      'Exporte o personagem em GLB (.glb) no seu programa 3D.') from error
    if 'SEM_NUMPY' in (proc.stdout or ''):
        raise Invalid(entity, field, f'o Blender em {blender} está sem o NumPy, que a conversão de FBX usa',
                      'Instale o pacote python3-numpy do sistema, aponte BLENDER_EXECUTABLE para o Blender de '
                      'blender.org, que já o traz, ou exporte em GLB (.glb).')
    if proc.returncode != 0 or not out.is_file():
        tail = (proc.stdout or '').strip()[-600:]
        raise Invalid(entity, field, f'falha ao converter FBX com Blender: {tail or proc.returncode}',
                      'Verifique o arquivo FBX ou exporte em GLB (.glb).')
    return out, ['Convertido de FBX para GLB usando Blender.']


def _scan_occurrence_uses(value, rel, uses):
    if isinstance(value, dict):
        for key, item in value.items():
            if key in ('personagem', 'elenco') and isinstance(item, str):
                uses.setdefault(item, []).append({'tipo': 'ocorrencia', 'cena': rel, 'peca': key})
            else:
                _scan_occurrence_uses(item, rel, uses)
    elif isinstance(value, list):
        for item in value:
            _scan_occurrence_uses(item, rel, uses)


def _uses_by_id(characters):
    """Uma leitura de cada cena e ocorrência para o catálogo inteiro."""
    uses = {}
    scenes = project.SCENES
    if scenes.is_dir():
        for path in sorted(scenes.rglob('*.json')):
            if '.vigilia-history' in path.parts:
                continue
            try:
                data = json.loads(path.read_text(encoding='utf-8'))
            except (OSError, ValueError):
                continue
            if not isinstance(data, dict):
                continue
            rel = path.relative_to(project.ROOT).as_posix()
            studio_data = data.get('studio')
            if isinstance(studio_data, dict):
                for npc_id, npc in (studio_data.get('npcs') or {}).items():
                    if isinstance(npc, dict) and isinstance(npc.get('model'), str):
                        uses.setdefault(npc['model'], []).append({'tipo': 'npc', 'cena': rel, 'peca': npc_id})
                for pid, player in (studio_data.get('players') or {}).items():
                    if isinstance(player, dict) and isinstance(player.get('model'), str):
                        uses.setdefault(player['model'], []).append({'tipo': 'jogador', 'cena': rel, 'peca': pid})
    occurrences = project.OCCURRENCES
    if occurrences.is_dir():
        for path in sorted(occurrences.rglob('*.json')):
            try:
                data = json.loads(path.read_text(encoding='utf-8'))
            except (OSError, ValueError):
                continue
            rel = path.relative_to(project.ROOT).as_posix()
            _scan_occurrence_uses(data, rel, uses)
    for other in characters:
        donor = other.get('moves_like')
        if donor and other['id'] != donor:
            uses.setdefault(donor, []).append({'tipo': 'moves_like', 'cena': 'elenco/elenco.json', 'peca': other['id']})
    return uses


def find_uses(char_id: str) -> list[dict]:
    """Onde `char_id` está referenciado no projeto ativo."""
    return _uses_by_id(read()['characters']).get(char_id, [])


def _record_undo(created_files, replaced_files, catalog_existed, catalog_bytes, written, rebuild=True):
    undo_root = _undo_dir()
    undo_root.mkdir(parents=True, exist_ok=True)
    index_path = undo_root / 'index.json'
    stack = []
    if index_path.is_file():
        try:
            loaded = json.loads(index_path.read_text(encoding='utf-8'))
            if isinstance(loaded, list):
                stack = loaded
        except (OSError, ValueError):
            stack = []
    step_num = (stack[-1]['step'] + 1) if stack else 1
    step_dir = undo_root / f'step-{step_num:03d}'
    step_dir.mkdir(parents=True, exist_ok=True)
    catalog_backup = None
    if catalog_existed and catalog_bytes is not None:
        catalog_backup = 'elenco.json'
        (step_dir / catalog_backup).write_bytes(catalog_bytes)
    backed_up = []
    for idx, (rel, raw) in enumerate(replaced_files):
        backup_name = f'file-{idx:03d}'
        (step_dir / backup_name).write_bytes(raw)
        backed_up.append({'rel': rel, 'backup': backup_name})
    stack.append({
        'step': step_num,
        'catalog_existed': bool(catalog_existed),
        'catalog_backup': catalog_backup,
        'written': hashlib.sha256(written).hexdigest(),
        'created_files': list(created_files),
        'replaced_files': backed_up,
        'rebuild': bool(rebuild),
    })
    _write_atomic(index_path, (json.dumps(stack, ensure_ascii=False, indent=2) + '\n').encode('utf-8'))


def undo_cast() -> dict:
    """Desfaz a última mutação do elenco restaurando os bytes exatos dos arquivos."""
    undo_root = _undo_dir()
    index_path = undo_root / 'index.json'
    if not index_path.is_file():
        raise Invalid('cast', 'undo', 'não há alteração de elenco para desfazer',
                      'Faça uma alteração com add, set ou remove antes de desfazer.')
    try:
        stack = json.loads(index_path.read_text(encoding='utf-8'))
    except (OSError, ValueError) as error:
        raise Invalid('cast', 'undo', f'histórico de desfazer inválido: {error}',
                      'Remova .umbra/dev/cast-undo e tente novamente.') from error
    if not isinstance(stack, list) or not stack:
        raise Invalid('cast', 'undo', 'não há alteração de elenco para desfazer',
                      'Faça uma alteração com add, set ou remove antes de desfazer.')

    entry = stack.pop()
    catalog_path = project_catalog_path()
    if not catalog_path.is_file() or hashlib.sha256(catalog_path.read_bytes()).hexdigest() != entry['written']:
        raise Invalid('cast', 'undo', 'o elenco.json mudou fora do editor depois da última alteração',
                      'Desfaça à mão: voltar agora apagaria essa mudança.')
    step_dir = undo_root / f"step-{entry['step']:03d}"
    elenco_dir = project_catalog_path().parent
    old = _load_json(step_dir / entry['catalog_backup']) if entry.get('catalog_existed') else {}
    for mid, movement in movements().items():
        if movement['uses'] and mid not in old.get('movements', {}):
            raise Invalid('cast', 'undo', f'desfazer tiraria o movimento {movement["name"]}, usado em '
                          + '; '.join(f'{use["cena"]} ({use["peca"]})' for use in movement['uses']),
                          'Troque o movimento dessas cenas e peças para Básico e salve antes de desfazer.')

    # Remove arquivos criados na operação desfeita.
    for rel in entry.get('created_files', ()):
        target = elenco_dir / rel
        if target.is_file():
            target.unlink()
        parent = target.parent
        while parent != elenco_dir and parent.is_dir():
            try:
                parent.rmdir()
            except OSError:
                break
            parent = parent.parent

    # Restaura arquivos substituídos ou apagados.
    for item in entry.get('replaced_files', ()):
        backup = step_dir / item['backup']
        if backup.is_file():
            _write_atomic(elenco_dir / item['rel'], backup.read_bytes())

    # Restaura ou remove elenco.json.
    if entry.get('catalog_existed'):
        backup = step_dir / entry['catalog_backup']
        _write_atomic(catalog_path, backup.read_bytes())
    elif catalog_path.is_file():
        catalog_path.unlink()
        if elenco_dir.is_dir():
            try:
                elenco_dir.rmdir()
            except OSError:
                pass

    shutil.rmtree(step_dir, ignore_errors=True)
    _write_atomic(index_path, (json.dumps(stack, ensure_ascii=False, indent=2) + '\n').encode('utf-8'))
    _refresh_project_state()
    return {'ok': True, 'desfeito': True, 'pode_desfazer': bool(stack), 'reconstruir': bool(entry.get('rebuild', True))}


def check_character(file_path, *, clips_file=None) -> dict:
    """Confere um modelo de personagem (.glb/.gltf/.fbx) sem gravar nada no projeto."""
    import actors

    with TemporaryDirectory(prefix='vigilia-cast-check-') as tmp:
        tmp_dir = Path(tmp)
        model_glb, model_notes = _prepare_glb(Path(file_path), tmp_dir, entity='cast', field='file')
        clips_glb, clip_notes = (None, [])
        if clips_file:
            clips_glb, clip_notes = _prepare_glb(Path(clips_file), tmp_dir, entity='cast', field='clips_file')
        report = actors.inspect_glb_character(model_glb, clips_path=clips_glb)
    report['avisos'] = [*model_notes, *clip_notes, *report['avisos']]
    if not report['valido']:
        cause = '; '.join(report['problemas']) or 'modelo incompatível'
        return {
            **report,
            'ok': False,
            'error': cause,
            'detail': {
                'entity': 'cast',
                'field': 'esqueleto',
                'cause': cause,
                'fix': 'Complete os ossos faltantes com nomes de Unity, Mixamo, Blender ou Unreal e exporte em GLB.',
            },
        }
    stem = Path(file_path).stem
    existing = _existing_ids(read())
    return {
        **report,
        'ok': True,
        'id_sugerido': _unique_id(_slug(stem), existing),
        'nome_sugerido': _clean_name(stem),
    }


def _cached_inspect(glb_path: Path, prepared, preparing):
    import actors

    stat = glb_path.stat()
    key = (str(glb_path.resolve()), stat.st_mtime_ns, stat.st_size)
    if prepared and key == (prepared['path'], prepared['modified'], prepared['size']):
        return prepared['info']
    cached = _INSPECT_CACHE.get(key)
    if cached is not None:
        return cached
    if preparing:
        return {'avisos': ['Medidas e clipes em preparação.']}
    info = actors.inspect_glb_character(glb_path)
    _INSPECT_CACHE[key] = info
    return info


def list_characters(*, preparing=False) -> dict:
    """Lista os personagens do projeto com medidas, clipes, avisos e usos."""
    import actor_motion
    import actors

    catalog_path = project_catalog_path()
    projeto_proprio = catalog_path.is_file()
    data = read()
    characters = data['characters']
    by_id = {c['id']: c for c in characters}
    motion_dir = catalog_path.parent / 'movimento' if projeto_proprio else project.FREE_CAST.parent / 'movimento'

    uses_by_id = _uses_by_id(characters)
    try:
        library = json.loads((project.BUILD / 'dev' / 'elenco-library.json').read_bytes())
    except (FileNotFoundError, ValueError):
        library = {}

    @lru_cache(maxsize=None)
    def anim_roles_for(hint, stem):
        found = set()
        candidates = [hint, stem]
        prefix = actors.animation_prefix(motion_dir, candidates)
        if prefix:
            for role in actor_motion.RESIDENT_CLIPS:
                if (motion_dir / f'{prefix}_{role}{actor_motion.SUFFIX}').is_file():
                    found.add(role)
        return found

    items = []
    for entry in characters:
        cid = entry['id']
        raw_file = entry.get('file', '')
        glb_path = locate(raw_file)
        local_exists = projeto_proprio and (catalog_path.parent / raw_file).is_file()
        free_exists = (project.FREE_CAST.parent / raw_file).is_file()
        livre = (not local_exists) and free_exists
        height = entry.get('height')
        radius = entry.get('radius')
        warnings = []
        glb_clips = []
        if glb_path.is_file():
            try:
                info = _cached_inspect(glb_path, library.get(cid), preparing)
                if height is None:
                    height = info.get('altura', 0.0)
                if radius is None:
                    radius = info.get('raio', 0.0)
                warnings = list(info.get('avisos', ()))
                glb_clips = list(info.get('clipes', ()))
            except (OSError, ValueError) as error:
                warnings.append(str(error))
        else:
            warnings.append(f'Arquivo não encontrado: {raw_file}')

        explicit_raw = entry.get('clips') or {}
        clips_by_role = {}
        donor_id = entry.get('moves_like')
        if donor_id and donor_id in by_id:
            donor = by_id[donor_id]
            donor_path = locate(donor.get('file', ''))
            for role in anim_roles_for(donor.get('animations', ''), donor_path.stem):
                clips_by_role[role] = 'moves_like'
        else:
            for role in anim_roles_for(entry.get('animations', ''), glb_path.stem):
                clips_by_role[role] = 'anim'
            for clip_info in glb_clips:
                role = clip_info.get('papel_sugerido')
                if role and role not in clips_by_role:
                    clips_by_role[role] = 'glb'
        for raw_role in explicit_raw:
            role = actor_motion.resolve_role(raw_role)
            if role:
                clips_by_role[role] = 'explicito'

        clips_list = [
            {'papel': role, 'rotulo': actor_motion.role_label(role), 'origem': clips_by_role[role]}
            for role in actor_motion.RESIDENT_CLIPS
            if role in clips_by_role
        ]
        uses = uses_by_id.get(cid, [])
        items.append({
            'id': cid,
            'name': entry.get('name', cid),
            'file': raw_file,
            'livre': livre,
            'height': round(float(height or 0.0), 3),
            'radius': round(float(radius or 0.0), 3),
            'moves_like': donor_id,
            'clips': clips_list,
            'warnings': warnings,
            'uses': uses,
            'use_count': len(uses),
            'can_remove': len(uses) == 0 and len(characters) > 1,
        })

    roles_info = [{'id': k, 'rotulo': label, 'loop': loop} for k, label, loop, _ in actor_motion.CLIP_ROLES]
    return {
        'ok': True,
        'projeto_proprio': projeto_proprio,
        'pode_desfazer': _has_undo(),
        'personagens': items,
        'papeis': roles_info,
        'movements': movements(),
    }


def _parse_clips_arg(raw_clips, entity: str) -> dict:
    import actor_motion

    if raw_clips is None:
        return {}
    if isinstance(raw_clips, dict):
        pairs = list(raw_clips.items())
    elif isinstance(raw_clips, (list, tuple)):
        pairs = []
        for item in raw_clips:
            if not isinstance(item, str) or '=' not in item:
                raise Invalid(entity, 'clips', f'ligação de clipe inválida: {item!r}',
                              'Use o formato PAPEL=CLIPE ou PAPEL=ARQUIVO:CLIPE.')
            left, right = item.split('=', 1)
            pairs.append((left.strip(), right.strip()))
    else:
        raise Invalid(entity, 'clips', 'formato de clipes inválido',
                      'Informe um objeto {papel: clipe} ou lista de PAPEL=CLIPE.')
    valid_labels = ', '.join(actor_motion.role_label(k) for k, *_ in actor_motion.CLIP_ROLES)
    parsed = {}
    for raw_role, value in pairs:
        role = actor_motion.resolve_role(raw_role)
        if role is None:
            raise Invalid(entity, 'clips', f'papel de clipe desconhecido: {raw_role!r}',
                          f'Use um de: {valid_labels}.')
        parsed[role] = value
    return parsed


def _split_clip_spec(value: str, model_clip_names: list[str], entity: str):
    """Interpreta CLIPE, ARQ ou ARQ:CLIPE devolvendo (external_path | None, clip_name | None)."""
    as_path = Path(value).expanduser()
    if value in model_clip_names:
        return None, value
    if as_path.is_file():
        return as_path.resolve(), None
    if ':' in value:
        for left, _, right in (value.rpartition(':'), value.partition(':')):
            candidate = Path(left).expanduser()
            if left and right and candidate.is_file():
                return candidate.resolve(), right.strip()
    if model_clip_names:
        available = ', '.join(model_clip_names)
        raise Invalid(entity, 'clips', f'clipe não encontrado: {value!r}',
                      f'Use um clipe do modelo ({available}) ou ARQUIVO:CLIPE.')
    raise Invalid(entity, 'clips', f'clipe não encontrado: {value!r}',
                  'Informe o nome de um clipe do GLB ou o caminho de um arquivo .glb/.gltf/.fbx.')


def _has_brow_inner_up(glb) -> bool:
    for mesh_spec in glb.data.get('meshes', ()):
        names = (mesh_spec.get('extras') or {}).get('targetNames') or ()
        if 'browInnerUp' in names:
            return True
    return False


def _validate_id(char_id: str, entity: str):
    if not isinstance(char_id, str) or not _ID_RE.fullmatch(char_id) or '..' in char_id:
        raise Invalid(entity, 'id', f'identificador inválido: {char_id!r}',
                      'Use letras, números, ponto, hífen ou sublinhado (sem espaços, barras ou "..").')


def _validate_dimension(value, field: str, entity: str):
    if value is None:
        return None
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value) or value <= 0:
        raise Invalid(entity, field, f'{field} inválida: {value!r}', 'Informe um número maior que zero.')
    return float(value)


def _validate_moves_like(donor_id: str | None, char_id: str, characters: list, entity: str):
    if donor_id is None:
        return None
    if donor_id == char_id:
        raise Invalid(entity, 'moves_like', 'um personagem não pode copiar o movimento de si mesmo',
                      'Escolha outro personagem ou deixe sem moves_like.')
    by_id = {c.get('id'): c for c in characters}
    if donor_id not in by_id:
        raise Invalid(entity, 'moves_like', f"personagem de referência não encontrado: '{donor_id}'",
                      'Escolha um ID existente na lista de personagens.')
    if by_id[donor_id].get('moves_like'):
        raise Invalid(entity, 'moves_like', f"'{donor_id}' já usa moves_like e não pode servir de base",
                      'Escolha um personagem sem moves_like.')
    return donor_id


def _load_mutable_catalog():
    catalog_path = project_catalog_path()
    existed = catalog_path.is_file()
    old_bytes = catalog_path.read_bytes() if existed else None
    if existed:
        data = _load_json(catalog_path)
        data.setdefault('characters', [])
    else:
        free_data = _load_json(project.FREE_CAST)
        data = {'characters': copy.deepcopy(free_data.get('characters', []))}
    return catalog_path, existed, old_bytes, data


def _resolve_and_stage_clips(parsed_clips: dict, model_glb_path: Path, char_id: str, tmp_dir: Path, entity: str):
    """Valida e prepara clipes internos/externos devolvendo (entry_clips, staged_files)."""
    import actors

    model_glb = actors.SourceGlb(model_glb_path)
    skel = actors.read_skeleton(model_glb, char_id, model_glb_path)
    model_clip_names = [(a.get('name') or '').strip() for a in model_glb.data.get('animations', ()) if (a.get('name') or '').strip()]

    entry_clips = {}
    staged_files = []  # lista de (rel_path, bytes)
    for role, value in parsed_clips.items():
        if value == '':
            entry_clips[role] = ''
            continue
        if isinstance(value, dict):
            ext_path = Path(value['file']).expanduser()
            ext_clip = value.get('clip')
            if not ext_clip:
                raise Invalid(entity, 'clips', f"nome de clipe ausente para '{role}'",
                              'Informe file e clip.')
        else:
            ext_path, ext_clip = _split_clip_spec(str(value), model_clip_names, entity)
        if ext_path is None:
            try:
                actors.sample_glb_clip(model_glb, skel, model_glb, ext_clip, own=True, role=role)
            except (OSError, ValueError, KeyError, IndexError) as error:
                raise Invalid(entity, 'clips', str(error), 'Escolha outro clipe do modelo.') from error
            entry_clips[role] = ext_clip
        else:
            prepared_clip, _ = _prepare_glb(ext_path, tmp_dir, entity=entity, field='clips')
            clip_glb = actors.SourceGlb(prepared_clip)
            names = [(a.get('name') or '').strip() for a in clip_glb.data.get('animations', ()) if (a.get('name') or '').strip()]
            if ext_clip is None:
                if len(names) != 1:
                    raise Invalid(entity, 'clips',
                                  f'o arquivo {ext_path.name} tem {len(names)} clipes: {", ".join(names) or "nenhum"}',
                                  'Use ARQUIVO:CLIPE indicando exatamente qual clipe ligar.')
                ext_clip = names[0]
            try:
                actors.sample_glb_clip(model_glb, skel, clip_glb, ext_clip, own=False, role=role)
            except (OSError, ValueError, KeyError, IndexError) as error:
                raise Invalid(entity, 'clips', str(error),
                              'Use um arquivo GLB com o mesmo esqueleto do personagem.') from error
            rel = f'clipes/{char_id}-{_slug(role)}.glb'
            entry_clips[role] = {'file': rel, 'clip': ext_clip}
            staged_files.append((rel, prepared_clip.read_bytes()))
    return entry_clips, staged_files


def _validate_catalog_data(data: dict, catalog_path: Path, staged_files: list, tmp_dir: Path, entity: str):
    """Testa actors.load_catalog sobre uma cópia temporária antes de gravar no projeto."""
    import actors

    stage_dir = tmp_dir / 'validate'
    stage_dir.mkdir(parents=True, exist_ok=True)
    # Copia só o catálogo e os novos arquivos; referências existentes conservam a origem.
    val_data = copy.deepcopy(data)
    staged_paths = {rel for rel, _ in staged_files}
    for rel, raw in staged_files:
        dest = stage_dir / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(raw)

    def preserve_path(entry, field, *, trim=False, local_only=False):
        raw = entry.get(field)
        if not isinstance(raw, str) or not raw.strip():
            return  # Deixa a validação do catálogo diagnosticar campos inválidos.
        if trim:
            raw = raw.strip()
        if raw in staged_paths or Path(raw).is_absolute():
            return
        candidate = catalog_path.parent / raw if local_only else locate(raw, catalog_path)
        entry[field] = str(candidate.resolve())

    for item in val_data.get('characters', ()):
        preserve_path(item, 'file')
        clips = item.get('clips')
        if isinstance(clips, dict):
            for spec in clips.values():
                if isinstance(spec, dict):
                    preserve_path(spec, 'file', trim=True)
    for item in val_data.get('extras', ()):
        if not isinstance(item, dict) or item.get('kind') != 'player':
            continue  # Espécies são lidas à parte, pelo id.
        preserve_path(item, 'file')
        preserve_path(item, 'outfit', trim=True, local_only=True)
        preserve_path(item, 'view', trim=True)
    val_catalog = stage_dir / 'elenco.json'
    val_catalog.write_text(json.dumps(val_data, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    try:
        actors.load_catalog(val_catalog)
    except (OSError, ValueError, KeyError, IndexError) as error:
        raise Invalid(entity, 'catalogo', f'catálogo resultante inválido: {error}',
                      'Confira os arquivos e campos do personagem.') from error


def _commit_files(catalog_path: Path, existed: bool, old_bytes: bytes | None, data: dict,
                  staged_files: list, remove_rels: list = (), rebuild=True):
    elenco_dir = catalog_path.parent
    created_files = []
    replaced_files = []
    for rel, _ in staged_files:
        target = elenco_dir / rel
        if target.is_file():
            replaced_files.append((rel, target.read_bytes()))
        else:
            created_files.append(rel)
    for rel in remove_rels:
        target = elenco_dir / rel
        if target.is_file():
            replaced_files.append((rel, target.read_bytes()))
    new_bytes = (json.dumps(data, ensure_ascii=False, indent=2) + '\n').encode('utf-8')
    _record_undo(created_files, replaced_files, existed, old_bytes, new_bytes, rebuild=rebuild)
    for rel, raw in staged_files:
        _write_atomic(elenco_dir / rel, raw)
    for rel in remove_rels:
        target = elenco_dir / rel
        if target.is_file():
            target.unlink()
        parent = target.parent
        while parent != elenco_dir and parent.is_dir():
            try:
                parent.rmdir()
            except OSError:
                break
            parent = parent.parent
    _write_atomic(catalog_path, new_bytes)
    _refresh_project_state()


def _unreferenced_local_files(char_entry: dict, remaining_chars: list, elenco_dir: Path) -> list[str]:
    used = set()
    for other in remaining_chars:
        if isinstance(other.get('file'), str):
            used.add(other['file'])
        for spec in (other.get('clips') or {}).values():
            if isinstance(spec, dict) and isinstance(spec.get('file'), str):
                used.add(spec['file'])
    candidates = []
    if isinstance(char_entry.get('file'), str):
        candidates.append(char_entry['file'])
    for spec in (char_entry.get('clips') or {}).values():
        if isinstance(spec, dict) and isinstance(spec.get('file'), str):
            candidates.append(spec['file'])
    result = []
    for rel in dict.fromkeys(candidates):
        if rel in used or Path(rel).is_absolute():
            continue
        target = (elenco_dir / rel).resolve()
        if target.is_file() and target.is_relative_to(elenco_dir.resolve()):
            result.append(rel)
    return result


def add_character(file_path, *, char_id, name, moves_like=None, clips=None, height=None, radius=None) -> dict:
    """Importa um novo personagem para o projeto e grava elenco/elenco.json atomicamente."""
    import actors

    entity = f'cast/{char_id}' if isinstance(char_id, str) and char_id else 'cast'
    _validate_id(char_id, entity)
    if not isinstance(name, str) or not name.strip():
        raise Invalid(entity, 'name', 'nome vazio', 'Informe um nome para o personagem.')
    height = _validate_dimension(height, 'height', entity)
    radius = _validate_dimension(radius, 'radius', entity)

    catalog_path, existed, old_bytes, data = _load_mutable_catalog()
    existing = _existing_ids({**read(), 'characters': data['characters']})
    if char_id in existing:
        raise Invalid(entity, 'id', f"o id '{char_id}' já existe no elenco",
                      'Escolha outro identificador ou use set para editar o personagem existente.')
    if moves_like == '':
        moves_like = None
    moves_like = _validate_moves_like(moves_like, char_id, data['characters'], entity)
    parsed_clips = _parse_clips_arg(clips, entity)

    with TemporaryDirectory(prefix='vigilia-cast-add-') as tmp:
        tmp_dir = Path(tmp)
        model_glb, notes = _prepare_glb(Path(file_path), tmp_dir, entity=entity, field='file')
        report = actors.inspect_glb_character(model_glb)
        if not report['valido']:
            raise Invalid(entity, 'esqueleto', '; '.join(report['problemas']),
                          'Complete os ossos faltantes com nomes de Unity, Mixamo, Blender ou Unreal e exporte em GLB.')
        entry_clips, staged_clips = _resolve_and_stage_clips(parsed_clips, model_glb, char_id, tmp_dir, entity)
        entry_clips = {k: v for k, v in entry_clips.items() if v != ''}
        model_rel = f'{char_id}.glb'
        model_bytes = model_glb.read_bytes()
        glb_obj = actors.SourceGlb(model_glb)
        has_wrinkles = _has_brow_inner_up(glb_obj)

        new_entry = {'id': char_id, 'name': name.strip(), 'file': model_rel}
        if not has_wrinkles:
            new_entry['wrinkles'] = 0
        if height is not None:
            new_entry['height'] = height
        if radius is not None:
            new_entry['radius'] = radius
        if moves_like is not None:
            new_entry['moves_like'] = moves_like
        if entry_clips:
            new_entry['clips'] = entry_clips

        data['characters'].append(new_entry)
        staged_files = [(model_rel, model_bytes), *staged_clips]
        _validate_catalog_data(data, catalog_path, staged_files, tmp_dir, entity)
        _commit_files(catalog_path, existed, old_bytes, data, staged_files)

    return {'ok': True, 'id': char_id, 'name': name.strip(), 'file': model_rel,
            'avisos': [*notes, *report['avisos']], 'clips': entry_clips}


_UNSET = object()


def set_character(char_id, *, name=None, file_path=None, moves_like=_UNSET, clips=None,
                  height=_UNSET, radius=_UNSET) -> dict:
    """Altera nome, arquivo, referência de movimento, medidas ou clipes de um personagem."""
    import actors

    entity = f'cast/{char_id}'
    if (name is None and file_path is None and moves_like is _UNSET and
            clips is None and height is _UNSET and radius is _UNSET):
        raise Invalid(entity, 'set', 'nenhuma alteração informada',
                      'Informe ao menos um campo (--name, --file, --moves-like, --clip, --height ou --radius).')

    catalog_path, existed, old_bytes, data = _load_mutable_catalog()
    target = next((c for c in data['characters'] if c.get('id') == char_id), None)
    if target is None:
        raise Invalid(entity, 'id', f"personagem '{char_id}' não encontrado no elenco",
                      'Consulte os IDs existentes com ./engine/run cast list.')

    if name is not None:
        if not isinstance(name, str) or not name.strip():
            raise Invalid(entity, 'name', 'nome vazio', 'Informe um nome não vazio.')
        target['name'] = name.strip()
    if height is not _UNSET:
        if height is None:
            target.pop('height', None)
        else:
            target['height'] = _validate_dimension(height, 'height', entity)
    if radius is not _UNSET:
        if radius is None:
            target.pop('radius', None)
        else:
            target['radius'] = _validate_dimension(radius, 'radius', entity)
    if moves_like is not _UNSET:
        if not moves_like:
            target.pop('moves_like', None)
        else:
            target['moves_like'] = _validate_moves_like(moves_like, char_id, data['characters'], entity)

    notes = []
    staged_files = []
    with TemporaryDirectory(prefix='vigilia-cast-set-') as tmp:
        tmp_dir = Path(tmp)
        if file_path is not None:
            model_glb, model_notes = _prepare_glb(Path(file_path), tmp_dir, entity=entity, field='file')
            notes.extend(model_notes)
            report = actors.inspect_glb_character(model_glb)
            if not report['valido']:
                raise Invalid(entity, 'esqueleto', '; '.join(report['problemas']),
                              'Complete os ossos faltantes com nomes de Unity, Mixamo, Blender ou Unreal e exporte em GLB.')
            notes.extend(report['avisos'])
            model_rel = f'{char_id}.glb'
            target['file'] = model_rel
            staged_files.append((model_rel, model_glb.read_bytes()))
            if not _has_brow_inner_up(actors.SourceGlb(model_glb)):
                target['wrinkles'] = 0
            else:
                target.pop('wrinkles', None)
            active_glb = model_glb
        else:
            active_glb = locate(target['file'], catalog_path).resolve()

        if clips is not None:
            parsed_clips = _parse_clips_arg(clips, entity)
            resolved_clips, staged_clips = _resolve_and_stage_clips(parsed_clips, active_glb, char_id, tmp_dir, entity)
            current_clips = dict(target.get('clips') or {})
            for role, spec in resolved_clips.items():
                if spec == '':
                    current_clips.pop(role, None)
                else:
                    current_clips[role] = spec
            if current_clips:
                target['clips'] = current_clips
            else:
                target.pop('clips', None)
            staged_files.extend(staged_clips)

        _validate_catalog_data(data, catalog_path, staged_files, tmp_dir, entity)
        _commit_files(catalog_path, existed, old_bytes, data, staged_files)

    return {'ok': True, 'id': char_id, 'name': target['name'], 'file': target['file'], 'avisos': notes}


def remove_character(char_id) -> dict:
    """Remove um personagem que não esteja em uso nem seja o último do elenco."""
    entity = f'cast/{char_id}'
    catalog_path, existed, old_bytes, data = _load_mutable_catalog()
    characters = data['characters']
    target = next((c for c in characters if c.get('id') == char_id), None)
    if target is None:
        raise Invalid(entity, 'id', f"personagem '{char_id}' não encontrado no elenco",
                      'Consulte os IDs existentes com ./engine/run cast list.')
    uses = find_uses(char_id)
    if uses:
        where = '; '.join(f'{u["cena"]} ({u["peca"]})' for u in uses)
        raise Invalid(entity, 'id', f'personagem em uso: {where}',
                      'Troque ou remova o personagem dessas cenas e peças antes de apagar.')
    if len(characters) <= 1:
        raise Invalid(entity, 'id', 'o elenco precisa de pelo menos um personagem',
                      'Adicione outro personagem antes de remover o último.')
    remaining = [c for c in characters if c.get('id') != char_id]
    data['characters'] = remaining
    remove_rels = _unreferenced_local_files(target, remaining, catalog_path.parent)
    _commit_files(catalog_path, existed, old_bytes, data, [], remove_rels=remove_rels)
    return {'ok': True, 'id': char_id, 'removido': True}


def set_movement(mov_id, *, name=None, states=None, add_states=None, remove_states=None,
                 run_from=_UNSET, speeds=_UNSET, rate=_UNSET, depth=_UNSET, weights=None, reset=None) -> dict:
    """Cria ou altera um movimento nomeado em elenco/elenco.json sem refazer elenco.vig nem movimento.vig."""
    entity = f'movement/{mov_id}'
    _validate_id(mov_id, entity)
    catalog_path, existed, old_bytes, data = _load_mutable_catalog()
    existing = (data.get('movements') or {}).get(mov_id)
    if existing is None:
        if name is None or not isinstance(name, str) or not name.strip():
            raise Invalid(entity, 'name', 'nome obrigatório ao criar um movimento', 'Informe --name NOME.')
        entry = {'name': name.strip(), 'states': []}
    else:
        entry = copy.deepcopy(existing)
        if name is not None:
            if not isinstance(name, str) or not name.strip():
                raise Invalid(entity, 'name', 'nome vazio', 'Informe um nome não vazio.')
            entry['name'] = name.strip()

    if reset:
        for field in reset:
            if field not in ('speeds', 'rate', 'depth', 'weights'):
                raise Invalid(entity, 'reset', f'campo desconhecido para reset: "{field}"',
                              'Use speeds, rate, depth ou weights.')
            entry.pop(field, None)

    if states is not None:
        entry['states'] = copy.deepcopy(states)

    if remove_states:
        for sname in remove_states:
            idx = next((i for i, s in enumerate(entry['states']) if isinstance(s, dict) and s.get('name') == sname), None)
            if idx is None:
                raise Invalid(entity, 'remove_state', f'estado "{sname}" não encontrado no movimento "{mov_id}"',
                              'Consulte os estados existentes com ./engine/run cast list.')
            entry['states'].pop(idx)

    if add_states:
        seen_in_call = set()
        for item in add_states:
            if isinstance(item, str):
                if '=' not in item:
                    raise Invalid(entity, 'state', f'estado malformado: {item!r}',
                                  'Use NOME=ESTILO[,ESTILO][@QUANDO].')
                sname, rest = item.split('=', 1)
                if '@' in rest:
                    styles_part, when = rest.rsplit('@', 1)
                else:
                    styles_part, when = rest, None
                sstyles = [s.strip() for s in styles_part.split(',') if s.strip()]
                st = {'name': sname, 'styles': sstyles}
                if when is not None:
                    st['when'] = when
            elif isinstance(item, dict):
                st = copy.deepcopy(item)
                sname = st.get('name')
            else:
                raise Invalid(entity, 'state', f'estado inválido: {item!r}',
                              'Use NOME=ESTILO[,ESTILO][@QUANDO] ou objeto de estado.')
            if sname in seen_in_call:
                raise Invalid(entity, 'state', f'nome de estado repetido: "{sname}"',
                              'Informe cada estado uma única vez.')
            seen_in_call.add(sname)
            idx = next((i for i, s in enumerate(entry['states']) if isinstance(s, dict) and s.get('name') == sname), None)
            if idx is not None:
                entry['states'][idx] = st
            else:
                entry['states'].append(st)

    if speeds is not _UNSET:
        if speeds is None:
            entry.pop('speeds', None)
        else:
            if not isinstance(speeds, dict):
                raise Invalid(entity, 'speeds', 'velocidades inválidas', 'Informe um objeto com walk e/ou run.')
            target_speeds = entry.setdefault('speeds', {})
            for k, v in speeds.items():
                if v is None:
                    target_speeds.pop(k, None)
                else:
                    target_speeds[k] = v
    if run_from is not _UNSET:
        entry.setdefault('speeds', {})['run'] = run_from
    if rate is not _UNSET:
        if rate is None:
            entry.pop('rate', None)
        else:
            entry['rate'] = list(rate)
    if depth is not _UNSET:
        if depth is None:
            entry.pop('depth', None)
        else:
            entry['depth'] = depth
    if weights is not None:
        if isinstance(weights, dict):
            target_weights = entry.setdefault('weights', {})
            for group_name, val in weights.items():
                if val is None:
                    target_weights.pop(group_name, None)
                    continue
                if isinstance(val, bool) or not isinstance(val, (int, float)) or not math.isfinite(val):
                    raise Invalid(entity, 'weights', f'peso inválido: {group_name}={val!r}',
                                  'Use GRUPO=VALOR com número finito.')
                target_weights[group_name] = float(val)
        elif isinstance(weights, (list, tuple)):
            target_weights = entry.setdefault('weights', {})
            for item in weights:
                if not isinstance(item, str) or '=' not in item:
                    raise Invalid(entity, 'weights', f'peso inválido: {item!r}',
                                  'Use GRUPO=VALOR com número finito.')
                group_name, raw_val = item.split('=', 1)
                try:
                    val = float(raw_val.strip())
                except ValueError as error:
                    raise Invalid(entity, 'weights', f'peso inválido: {item!r}',
                                  'Use GRUPO=VALOR com número finito.') from error
                if not math.isfinite(val):
                    raise Invalid(entity, 'weights', f'peso inválido: {item!r}',
                                  'Use GRUPO=VALOR com número finito.')
                target_weights[group_name.strip()] = val
        else:
            raise Invalid(entity, 'weights', f'pesos inválidos: {weights!r}',
                          'Use um objeto ou lista de GRUPO=VALOR.')

    if entry.get('speeds') == {}:
        entry.pop('speeds', None)
    if entry.get('weights') == {}:
        entry.pop('weights', None)

    import motion_base

    motion_base.validate_movement(mov_id, entry)
    data.setdefault('movements', {})[mov_id] = entry
    _commit_files(catalog_path, existed, old_bytes, data, [], rebuild=False)
    return {'ok': True, 'id': mov_id, 'movement': entry}


def remove_movement(mov_id) -> dict:
    """Remove um movimento nomeado sem uso de elenco/elenco.json."""
    entity = f'movement/{mov_id}'
    catalog_path, existed, old_bytes, data = _load_mutable_catalog()
    table = data.get('movements') or {}
    if mov_id not in table:
        raise Invalid(entity, 'id', f'movimento "{mov_id}" não encontrado no projeto',
                      'Consulte os IDs existentes com ./engine/run cast list.')
    uses = movements()[mov_id]['uses']
    if uses:
        where = '; '.join(f'{u["cena"]} ({u["peca"]})' for u in uses)
        raise Invalid(entity, 'id', f'movimento em uso: {where}',
                      'Troque o movimento dessas cenas e peças para Básico antes de apagar.')
    table.pop(mov_id)
    if not table:
        data.pop('movements', None)
    _commit_files(catalog_path, existed, old_bytes, data, [], rebuild=False)
    return {'ok': True, 'id': mov_id, 'removido': True}


def preparation() -> dict:
    """Tempo, memória e motivo da última preparação do elenco, do personagem mais demorado ao mais rápido."""
    path = project.BUILD / 'dev' / 'elenco-report.json'
    try:
        data = json.loads(path.read_text(encoding='utf-8'))
    except FileNotFoundError:
        return {'ok': True, 'disponivel': False}
    except ValueError as error:
        raise Invalid('cast', 'report', f'relatório da preparação inválido: {error}',
                      'Apague .umbra/dev/elenco-report.json e prepare o elenco de novo.') from error
    models = sorted(data['models'], key=lambda model: -model['duration_s'])
    return {'ok': True, 'disponivel': True, **data, 'models': models}


def _rebuild_packages(project_root, progress):
    """Recompila pacotes em processo isolado para o forno (oven.Oven)."""
    os.environ['UMBRA_PROJECT'] = str(project_root)
    project._STATE = None
    import pack

    pack.build(progress=progress, quiet=True)


class Shelf:
    """Canal de pedidos do elenco para o editor e o terminal."""

    def __init__(self, oven_rebuild=True):
        self._lock = threading.Lock()
        self._job = None
        self._counter = 0
        self.revision = 0
        self._oven = oven.Oven(self._make_package) if oven_rebuild else None

    def _make_package(self, job):
        oven.apart(job, _rebuild_packages, job.arguments)
        return True

    def _trigger_rebuild(self):
        if self._oven is None:
            return
        with self._lock:
            self._counter += 1
            key = ('cast', self._counter)
            if self._job is not None and not self._job.done():
                self._oven.release(self._job, 'cast')
            self._job = self._oven.order(key, (project.ROOT.resolve(),), 'cast', urgent=True)

    def status(self) -> dict:
        with self._lock:
            job = self._job
            if job is None:
                return {
                    'ok': True,
                    'running': False,
                    'stage': '',
                    'share': 0.0,
                    'done': False,
                    'error': '',
                    'package': str(project.BUILD / 'elenco.vig'),
                    'revision': self.revision,
                }
            if job.done():
                error_text, fix = guide.explain(job.error) if job.error else ('', '')
                if not error_text and getattr(job, '_counted', False) is False:
                    self.revision += 1
                    job._counted = True
                return {
                    'ok': True,
                    'running': False,
                    'stage': job.stage,
                    'share': 1.0 if not error_text else float(job.share),
                    'done': not error_text,
                    'error': error_text, 'fix': fix,
                    'package': str(project.BUILD / 'elenco.vig'),
                    'revision': self.revision,
                }
            return {
                'ok': True,
                'running': True,
                'stage': job.stage,
                'share': float(job.share),
                'done': False,
                'error': '',
                'package': str(project.BUILD / 'elenco.vig'),
                'revision': self.revision,
            }

    def prioritize(self, char_id) -> dict:
        """Pede que o preparo em andamento faça `char_id` antes dos que ainda faltam."""
        _validate_id(char_id, 'cast')
        with self._lock:
            active = self._job is not None and not self._job.done()
            if active:
                _write_atomic(project.BUILD / 'dev' / 'elenco-priority', char_id.encode('utf-8'))
        return {'ok': True, 'aplicado': active}

    def close(self):
        if self._oven is not None:
            self._oven.close()

    def request(self, action: dict) -> dict:
        op = action['op']
        if op == 'list':
            return list_characters(preparing=self.status()['running'])
        if op == 'check':
            clips_file = action.get('clips_file') or None
            return check_character(action['file'], clips_file=clips_file)
        if op == 'add':
            result = add_character(
                action['file'],
                char_id=action['id'],
                name=action['name'],
                moves_like=action.get('moves_like') or None,
                clips=action.get('clips'),
                height=action.get('height'),
                radius=action.get('radius'),
            )
            self._trigger_rebuild()
            return result
        if op == 'set':
            moves_like = _UNSET
            if 'moves_like' in action:
                moves_like = action['moves_like']
            height = _UNSET if 'height' not in action else action['height']
            radius = _UNSET if 'radius' not in action else action['radius']
            result = set_character(
                action['id'],
                name=action.get('name'),
                file_path=action.get('file'),
                moves_like=moves_like,
                clips=action.get('clips'),
                height=height,
                radius=radius,
            )
            self._trigger_rebuild()
            return result
        if op == 'remove':
            result = remove_character(action['id'])
            self._trigger_rebuild()
            return result
        if op == 'movement_set':
            kwargs = {
                k: action[k]
                for k in ('name', 'states', 'add_states', 'remove_states', 'run_from',
                          'speeds', 'rate', 'depth', 'weights', 'reset')
                if k in action
            }
            return set_movement(action['id'], **kwargs)
        if op == 'movement_remove':
            return remove_movement(action['id'])
        if op == 'undo':
            result = undo_cast()
            if result.get('reconstruir', True):
                self._trigger_rebuild()
            return result
        if op == 'report':
            return preparation()
        if op == 'priority':
            return self.prioritize(action['id'])
        if op == 'status':
            return self.status()
        raise ValueError(f'Operação de elenco desconhecida: {op}')

