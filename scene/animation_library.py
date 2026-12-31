"""Biblioteca de animações do projeto: fontes preservadas, clipes com IDs estáveis e ajustes não destrutivos.

`request(action)` é o caminho único do terminal e do editor.
"""
import json
import math
from pathlib import Path
import re
import shutil
from tempfile import TemporaryDirectory
import unicodedata

import animation_source
import cast
import project
from structure import Invalid, number

FORMAT = 1
_CREDITS = ('autor', 'licenca', 'url', 'notas')
_ADJUSTMENTS = ('name', 'category', 'trim', 'speed', 'reverse', 'loop', 'root_motion', 'markers')
_TOLERANCE = 1e-3  # Reexportar um clipe pode mexer na última casa dos tempos.


def folder():
    return project.ROOT / 'animacoes'


def catalog_path():
    return folder() / 'animacoes.json'


def _undo_dir():
    return project.BUILD / 'dev' / 'animation-undo'


def load():
    """(catálogo, bytes gravados ou None)."""
    path = catalog_path()
    try:
        raw = path.read_bytes()
    except FileNotFoundError:
        return dict(format=FORMAT, sources={}, clips={}), None
    try:
        data = json.loads(raw)
    except ValueError:
        data = None
    if (not isinstance(data, dict) or data.get('format') != FORMAT
            or not isinstance(data.get('sources'), dict) or not isinstance(data.get('clips'), dict)
            or not isinstance(data.get('profiles', {}), dict)):
        raise Invalid('animation', 'catalog', f'{path} não é um catálogo de animações válido',
                      'Restaure o arquivo pelo controle de versão.')
    return data, raw


def _encode(data):
    return (json.dumps(data, ensure_ascii=False, indent=2, allow_nan=False) + '\n').encode('utf-8')


def _get(table, key, field):
    if key not in table:
        raise Invalid('animation', field, f'"{key}" não existe na biblioteca',
                      'Consulte os IDs com ./engine/run animation list.')
    return table[key]


def _plain(text):
    decomposed = unicodedata.normalize('NFKD', text)
    return ''.join(char for char in decomposed if not unicodedata.combining(char)).casefold()


def _slug(text, fallback):
    return '-'.join(re.findall(r'[a-z0-9]+', _plain(text)))[:48].rstrip('-') or fallback


def _text(value, entity, field):
    if not isinstance(value, str):
        raise Invalid(entity, field, 'texto inválido', 'Informe um texto.')
    return value.strip()


def _credits(current, changes):
    if changes is not None and (not isinstance(changes, dict) or set(changes) - set(_CREDITS)):
        raise Invalid('animation', 'credits', 'crédito desconhecido', f'Use {", ".join(_CREDITS)}.')
    result = dict(current)
    for key, value in (changes or {}).items():
        value = _text(value, 'animation', key)
        if value:
            result[key] = value
        else:
            result.pop(key, None)
    return result


def window(clip):
    """Trecho usado, em segundos a partir da primeira chave da fonte."""
    return tuple(clip['trim']) if clip['trim'] else (0.0, clip['length'])


def duration(clip):
    start, stop = window(clip)
    return (stop - start) / clip['speed']


def source_time(clip, seconds):
    """Instante absoluto na fonte para `seconds` de reprodução, já com recorte, velocidade, inversão e loop."""
    start, stop = window(clip)
    span = stop - start
    elapsed = seconds * clip['speed']
    elapsed = elapsed % span if clip['loop'] else min(max(elapsed, 0.0), span)
    return clip['start'] + (stop - elapsed if clip['reverse'] else start + elapsed)


def playback_markers(clip):
    """Marcadores dentro do recorte, no tempo de reprodução; a tolerância da borda não sai da duração."""
    start, stop = window(clip)
    length = duration(clip)
    result = []
    for marker in clip['markers']:
        if not start - _TOLERANCE <= marker['time'] <= stop + _TOLERANCE:
            continue
        time = ((stop - marker['time']) if clip['reverse'] else (marker['time'] - start)) / clip['speed']
        result.append(dict(marker, time=min(max(round(time, 6), 0.0), length)))
    return sorted(result, key=lambda marker: (marker['time'], marker['id']))


def _validate(clip_id, clip):
    entity = f'animation/{clip_id}'
    limit = clip['length'] + _TOLERANCE
    if not _text(clip['name'], entity, 'name'):
        raise Invalid(entity, 'name', 'nome vazio', 'Informe um nome.')
    _text(clip['category'], entity, 'category')
    trim = clip['trim']
    if trim is not None:
        if not isinstance(trim, (list, tuple)) or len(trim) != 2:
            raise Invalid(entity, 'trim', 'recorte inválido', 'Informe início e fim em segundos.')
        start, stop = (number(value, entity, 'trim') for value in trim)
        if not 0 <= start < stop <= limit:
            raise Invalid(entity, 'trim', f'recorte {start}–{stop} s fora do clipe de {clip["length"]} s',
                          'Use 0 ≤ início < fim ≤ duração.')
    if number(clip['speed'], entity, 'speed') <= 0:
        raise Invalid(entity, 'speed', 'velocidade deve ser positiva', 'Para tocar ao contrário, use a inversão.')
    for field in ('reverse', 'loop', 'root_motion'):
        if type(clip[field]) is not bool:
            raise Invalid(entity, field, 'valor inválido', 'Use verdadeiro ou falso.')
    for marker in clip['markers']:
        if not 0 <= number(marker['time'], entity, 'markers') <= limit:
            raise Invalid(entity, 'markers', f'marcador {marker["name"]} em {marker["time"]} s fora do clipe de '
                          f'{clip["length"]} s', 'Mova ou remova o marcador.')


def _markers(clip_id, value):
    entity = f'animation/{clip_id}'
    if not isinstance(value, list) or not all(
            isinstance(item, dict) and isinstance(item.get('name'), str) and item['name'].strip()
            and 'time' in item for item in value):
        raise Invalid(entity, 'markers', 'marcador inválido', 'Cada marcador precisa de nome e tempo em segundos.')
    for item in value:
        number(item['time'], entity, 'markers')
    given = [item['id'] for item in value if item.get('id')]
    if len(given) != len(set(given)) or not all(isinstance(item, str) for item in given):
        raise Invalid(entity, 'markers', 'ID de marcador repetido ou inválido', 'Deixe o ID vazio para criar outro.')
    taken, result = set(given), []
    for item in sorted(value, key=lambda item: item['time']):
        marker_id = item.get('id')
        if not marker_id:
            marker_id = cast._unique_id(_slug(item['name'], 'marcador'), taken)
            taken.add(marker_id)
        result.append(dict(id=marker_id, name=item['name'].strip(), time=item['time']))
    return result


def _state(source):
    """'ok', 'missing' ou 'altered': a cópia preservada no projeto."""
    try:
        raw = (folder() / source['file']).read_bytes()
    except FileNotFoundError:
        return 'missing'
    return 'ok' if animation_source.digest(raw) == source['sha256'] else 'altered'


def _require_intact(source_id, source):
    state = _state(source)
    if state != 'ok':
        cause = 'a fonte preservada sumiu' if state == 'missing' else 'a fonte preservada foi alterada'
        raise Invalid(f'animation/{source_id}', 'file', f'{cause}: {folder() / source["file"]}',
                      f'Restaure o arquivo ou rode ./engine/run animation reimport {source_id}.')


def source_glb(source_id):
    """GLB autocontido de uma fonte íntegra, para prévia e retargeting."""
    source = _get(load()[0]['sources'], source_id, 'source')
    _require_intact(source_id, source)
    path = folder() / source['file']
    if path.suffix == '.glb':
        return path
    with TemporaryDirectory(prefix='vigilia-anim-') as tmp:
        return animation_source.prepare(path, tmp)[0]


def _commit(old_raw, data, written=None, removed=()):
    """Publica arquivos e, por último, o catálogo, guardando o passo para desfazer."""
    new_raw = _encode(data)
    written = {rel: raw for rel, raw in (written or {}).items()
               if not (folder() / rel).is_file() or (folder() / rel).read_bytes() != raw}
    removed = [rel for rel in removed if (folder() / rel).is_file()]
    if new_raw == old_raw and not written and not removed:
        return
    stack = _stack()
    step = stack[-1]['step'] + 1 if stack else 1
    step_dir = _undo_dir() / f'step-{step:03d}'
    step_dir.mkdir(parents=True, exist_ok=True)
    if old_raw is not None:
        (step_dir / 'animacoes.json').write_bytes(old_raw)
    for index, rel in enumerate(removed):
        shutil.copyfile(folder() / rel, step_dir / f'file-{index:03d}')
    stack.append(dict(step=step, written=animation_source.digest(new_raw), had_catalog=old_raw is not None,
                      created=[rel for rel in written if not (folder() / rel).is_file()], removed=removed))
    cast._write_atomic(_undo_dir() / 'index.json', _encode(stack))
    for rel, raw in written.items():
        cast._write_atomic(folder() / rel, raw)
    cast._write_atomic(catalog_path(), new_raw)
    for rel in removed:
        (folder() / rel).unlink()


def _stack():
    try:
        return json.loads((_undo_dir() / 'index.json').read_bytes())
    except FileNotFoundError:
        return []


def _undo(_action):
    stack = _stack()
    if not stack:
        raise Invalid('animation', 'undo', 'não há alteração de animações para desfazer',
                      'Faça uma alteração antes de desfazer.')
    entry = stack.pop()
    path = catalog_path()
    if not path.is_file() or animation_source.digest(path.read_bytes()) != entry['written']:
        raise Invalid('animation', 'undo', 'o animacoes.json mudou fora do editor depois da última alteração',
                      'Desfaça à mão: voltar agora apagaria essa mudança.')
    step_dir = _undo_dir() / f'step-{entry["step"]:03d}'
    for index, rel in enumerate(entry['removed']):
        cast._write_atomic(folder() / rel, (step_dir / f'file-{index:03d}').read_bytes())
    if entry['had_catalog']:
        cast._write_atomic(path, (step_dir / 'animacoes.json').read_bytes())
    else:
        path.unlink()
    for rel in entry['created']:
        (folder() / rel).unlink(missing_ok=True)
    shutil.rmtree(step_dir, ignore_errors=True)
    cast._write_atomic(_undo_dir() / 'index.json', _encode(stack))
    return _library(load()[0])


def _choose(report, names):
    """Clipes pedidos (todos sem `names`), recusando ausentes, ambíguos e inválidos de uma vez."""
    clips = report['clips']
    if names is None:
        chosen, errors = clips, []
    else:
        chosen, errors = [], []
        for name in dict.fromkeys(names):
            matches = [clip for clip in clips if clip['name'] == name]
            if matches:
                chosen.append(matches[0])
            else:
                errors.append(f'clipe "{name}" não existe no arquivo')
    errors += dict.fromkeys(f'clipe "{clip["name"] or "(sem nome)"}": {clip["problem"]}'
                            for clip in chosen if clip['problem'])
    if not chosen and not errors:
        errors = ['o arquivo não tem animações para importar']
    if errors:
        available = ', '.join(clip['name'] for clip in clips if not clip['problem']) or 'nenhum'
        raise Invalid('animation', 'clips', '; '.join(errors), f'Clipes aproveitáveis: {available}.')
    return chosen


def _record(source_id, found, category):
    return dict(source=source_id, source_name=found['name'], name=found['name'], category=category,
                start=found['start'], length=found['length'], bones=found['bones'], trim=None, speed=1.0,
                reverse=False, loop=False, root_motion=False, markers=[])


def _add_clips(data, source_id, chosen, category):
    added = []
    for found in chosen:
        clip_id = cast._unique_id(f'{source_id}.{_slug(found["name"], "clipe")}', set(data['clips']))
        data['clips'][clip_id] = _record(source_id, found, category)
        added.append(clip_id)
    return added


def _source_record(path, report, raw, extension, credits):
    sha = animation_source.digest(raw)
    return dict(file=f'fontes/{sha}.{extension}', sha256=sha, filename=path.name, origin=str(path), credits=credits,
                skeletons=report['skeletons'], skeleton_sha=report['skeleton_sha'])


def _refuse_duplicate(data, sha, source_id=None):
    for other, source in data['sources'].items():
        if other != source_id and source['sha256'] == sha:
            raise Invalid('animation', 'file', f'este arquivo já está na biblioteca como "{other}"',
                          f'Use ./engine/run animation reimport {other} --add CLIPE para trazer outros clipes.')


def _inspect(action):
    path = Path(action['file']).expanduser().resolve()
    report, raw, _ = animation_source.read(path)
    sha = animation_source.digest(raw)
    data, _ = load()
    imported = next((key for key, source in data['sources'].items() if source['sha256'] == sha), None)
    linked = sorted(clip['source_name'] for clip in data['clips'].values() if clip['source'] == imported)
    return dict(ok=True, file=str(path), imported_as=imported, linked=linked, **report)


def _import(action):
    path = Path(action['file']).expanduser().resolve()
    report, raw, extension = animation_source.read(path)
    data, old_raw = load()
    _refuse_duplicate(data, animation_source.digest(raw))
    chosen = _choose(report, action.get('clips'))
    category = _text(action.get('category', ''), 'animation', 'category')
    note = {'notas': report['copyright']} if report['copyright'] else {}
    source_id = cast._unique_id(_slug(path.stem, 'fonte'), set(data['sources']))
    source = _source_record(path, report, raw, extension, _credits(note, action.get('credits')))
    data['sources'][source_id] = source
    added = _add_clips(data, source_id, chosen, category)
    _commit(old_raw, data, {source['file']: raw})
    return _library(data, id=source_id, added=added, warnings=report['warnings'])


def _reimport(action):
    source_id = action['source']
    data, old_raw = load()
    current = _get(data['sources'], source_id, 'source')
    path = Path(action.get('file') or current['origin']).expanduser().resolve()
    if not path.is_file():
        raise Invalid(f'animation/{source_id}', 'file', f'arquivo de origem não encontrado: {path}',
                      'Indique o arquivo novo com --file.')
    report, raw, extension = animation_source.read(path)
    _refuse_duplicate(data, animation_source.digest(raw), source_id)
    linked = {key: clip for key, clip in data['clips'].items() if clip['source'] == source_id}
    updated, errors = {}, []
    for clip_id, clip in linked.items():
        matches = [found for found in report['clips'] if found['name'] == clip['source_name']]
        if not matches:
            errors.append(f'clipe "{clip["source_name"]}" ({clip_id}) não existe no arquivo novo')
        elif matches[0]['problem']:
            errors.append(f'clipe "{clip["source_name"]}" ({clip_id}): {matches[0]["problem"]}')
        else:
            found = matches[0]
            fresh = dict(clip, start=found['start'], length=found['length'], bones=found['bones'])
            try:
                _validate(clip_id, fresh)
            except Invalid as error:
                errors.append(str(error))
            updated[clip_id] = fresh
    if errors:
        raise Invalid(f'animation/{source_id}', 'file', '; '.join(errors),
                      'Corrija o arquivo de origem ou os ajustes. Nada foi gravado.')
    chosen = []
    if action.get('add'):
        present = {clip['source_name'] for clip in linked.values()}
        repeated = sorted(present.intersection(action['add']))
        if repeated:
            raise Invalid(f'animation/{source_id}', 'add', f'já está na biblioteca: {", ".join(repeated)}',
                          'Peça só clipes novos.')
        chosen = _choose(report, action['add'])
    source = _source_record(path, report, raw, extension, current['credits'])
    data['sources'][source_id] = source
    data['clips'].update(updated)
    added = _add_clips(data, source_id, chosen, '')
    old_file = [current['file']] if current['file'] != source['file'] else []
    _commit(old_raw, data, {source['file']: raw}, old_file)
    return _library(data, id=source_id, updated=list(updated), added=added,
                    changed=current['sha256'] != source['sha256'],
                    skeleton_changed=current['skeleton_sha'] != source['skeleton_sha'], warnings=report['warnings'])


def _adjusted(data, clip_id, changes):
    """Clipe com os ajustes pedidos, já validado e ainda sem gravar."""
    clip = _get(data['clips'], clip_id, 'id')
    if set(changes) - set(_ADJUSTMENTS):
        raise Invalid(f'animation/{clip_id}', 'set', 'ajuste desconhecido', f'Use {", ".join(_ADJUSTMENTS)}.')
    changes = dict(changes)
    if 'markers' in changes:
        changes['markers'] = _markers(clip_id, changes['markers'])
    for key in ('name', 'category'):
        if key in changes:
            changes[key] = _text(changes[key], f'animation/{clip_id}', key)
    fresh = dict(clip, **changes)
    _validate(clip_id, fresh)
    return fresh


def _changes(action):
    return {key: value for key, value in action.items() if key not in ('op', 'id')}


def _set(action):
    clip_id = action['id']
    data, old_raw = load()
    changes = _changes(action)
    if not changes:
        raise Invalid(f'animation/{clip_id}', 'set', 'nenhum ajuste informado', f'Use {", ".join(_ADJUSTMENTS)}.')
    fresh = _adjusted(data, clip_id, changes)
    _require_intact(fresh['source'], _get(data['sources'], fresh['source'], 'source'))
    previous = data['clips'][clip_id]
    data['clips'][clip_id] = fresh
    lost = previous['loop'] and not fresh['loop'] or duration(fresh) < duration(previous)
    if lost and data.get('controllers'):
        # Árvores e transições sincronizadas exigem o laço, e a referência de uma camada aditiva tem de caber no
        # clipe; quem decide é o compilador da engine.
        import animation_controller

        animation_controller._native(animation_controller.runtime_definition(data))
    _commit(old_raw, data)
    return _library(data, id=clip_id)


def _set_credits(action):
    source_id = action['source']
    data, old_raw = load()
    source = _get(data['sources'], source_id, 'source')
    source['credits'] = _credits(source['credits'], action.get('credits'))
    _commit(old_raw, data)
    return _library(data, id=source_id)


def _row(data, clip_id, clip):
    return dict(clip, id=clip_id, bones=len(clip['bones']), duration=round(duration(clip), 6),
                credits=data['sources'][clip['source']]['credits'])


def _library(data, **extra):
    """Estado completo da biblioteca, devolvido pela listagem e por toda alteração."""
    return dict(ok=True, clips=[_row(data, key, clip) for key, clip in sorted(data['clips'].items())],
                sources=data['sources'], profiles=data.get('profiles', {}),
                categories=sorted({clip['category'] for clip in data['clips'].values() if clip['category']}),
                can_undo=bool(_stack()), **extra)


def _list(action):
    result = _library(load()[0])
    terms = _plain(action.get('search') or '').split()
    category = _plain(action.get('category') or '')

    def matches(row):
        source = result['sources'][row['source']]
        text = _plain(' '.join((row['id'], row['name'], row['source_name'], row['category'], source['filename'],
                                *row['credits'].values())))
        return (not category or _plain(row['category']) == category) and all(term in text for term in terms)

    result['clips'] = [row for row in result['clips'] if matches(row)]
    return result


def _show(action):
    data, _ = load()
    clip = _get(data['clips'], action['id'], 'id')
    source = data['sources'][clip['source']]
    return dict(ok=True, clip=dict(clip, id=action['id'], duration=round(duration(clip), 6),
                                   playback_markers=playback_markers(clip)),
                source=dict(source, id=clip['source'], state=_state(source)))


def _remove(action):
    data, old_raw = load()
    ident = action['id']
    source_id = _get(data['clips'], ident, 'id')['source']
    uses = [f'{controller}/{state}' for controller, graph in data.get('controllers', {}).items()
            for state, definition in graph['states'].items()
            if (definition.get('type') == 'clip' and definition['clip'] == ident)
            or any(sample['clip'] == ident for sample in definition.get('samples', ()))]
    uses += [f'{controller}/camada {layer["id"]}' for controller, graph in data.get('controllers', {}).items()
             for layer in graph.get('layers', ())
             if ident in (layer['clip'], layer.get('reference', {}).get('clip'))]
    if uses:
        raise Invalid(f'animation/{ident}', 'clip', f'clipe em uso: {", ".join(sorted(uses))}',
                      'Troque o clipe nesses estados e camadas antes de removê-lo da biblioteca.')
    del data['clips'][ident]
    removed = []
    if not any(clip['source'] == source_id for clip in data['clips'].values()):
        removed.append(data['sources'].pop(source_id)['file'])
    _commit(old_raw, data, removed=removed)
    return _library(data, id=action['id'])


def _verify(_action):
    """Confere as cópias preservadas; a origem externa só é informada, pois pode não existir nesta máquina."""
    data, _ = load()
    problems, sources = [], []
    for source_id, source in sorted(data['sources'].items()):
        try:
            _require_intact(source_id, source)
        except Invalid as error:
            problems.append(error.detail)
        origin = Path(source['origin'])
        if not origin.is_file():
            origin_state = 'missing'
        else:
            try:
                same = animation_source.digest(animation_source.preserved(origin)) == source['sha256']
                origin_state = 'same' if same else 'changed'
            except Invalid:
                origin_state = 'invalid'
        sources.append(dict(id=source_id, stored=_state(source), origin=origin_state))
    for clip_id, clip in sorted(data['clips'].items()):
        try:
            _get(data['sources'], clip['source'], 'source')
            _validate(clip_id, clip)
        except Invalid as error:
            problems.append(error.detail)
    result = dict(ok=not problems, problems=problems, sources=sources)
    if problems:
        result['error'] = '; '.join(f'{item["entity"]}: {item["cause"]}' for item in problems)
    return result


def _preview(action):
    """Amostra o clipe com os ajustes de `set` informados, sem gravar."""
    import actors
    import animation_thumbnail

    data, _ = load()
    clip = _adjusted(data, action['id'], _changes(action))
    glb = actors.SourceGlb(source_glb(clip['source']))
    start, stop = window(clip)
    preview = animation_thumbnail.build(glb, clip['source_name'], start=clip['start'] + start,
                                        stop=clip['start'] + stop, speed=clip['speed'],
                                        reverse=clip['reverse'], loop=clip['loop'])
    return dict(ok=True, id=action['id'], preview=preview,
                clip=dict(_row(data, action['id'], clip), playback_markers=playback_markers(clip)))


def _retarget(action):
    """Perfis e ensaio em outros corpos (`animation_retarget`), no mesmo canal."""
    import animation_retarget

    return animation_retarget.OPERATIONS[action['op']](action)


def _controller(action):
    import animation_controller

    return animation_controller.OPERATIONS[action['op']](action)


_OPERATIONS = {
    'controller-list': _controller, 'controller-show': _controller, 'controller-check': _controller,
    'controller-apply': _controller, 'controller-preview': _controller, 'controller-bind': _controller,
    'controller-prepare': _controller, 'controller-verify': _controller,
    'bodies': _retarget, 'suggest': _retarget, 'check': _retarget, 'profile-save': _retarget,
    'profile-list': _retarget, 'profile-show': _retarget, 'profile-remove': _retarget, 'retarget': _retarget,
    'inspect': _inspect, 'import': _import, 'reimport': _reimport, 'list': _list, 'show': _show, 'set': _set,
    'credits': _set_credits, 'remove': _remove, 'verify': _verify, 'undo': _undo, 'preview': _preview,
}


def request(action):
    """Canal de pedidos da biblioteca para o editor e o terminal."""
    operation = _OPERATIONS.get(action.get('op'))
    if operation is None:
        raise ValueError(f'Operação de animação desconhecida: {action.get("op")}')
    return operation(action)
