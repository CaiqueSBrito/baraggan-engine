"""Transformações por ID. O pacote de desenho nunca é uma fonte de autoria."""
from copy import copy, deepcopy
from contextlib import contextmanager
from host import directory_lock_fd, lock_file
from functools import cached_property, lru_cache
import hashlib
from itertools import takewhile
import json
from json.encoder import encode_basestring as _quote
import math
import os
from pathlib import Path
from tempfile import NamedTemporaryFile
from typing import Callable

import district
import house
from structure import Invalid, number, vector

MIN_SCALE, MAX_SCALE = .01, 100
MAX_YAW = 36000


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, allow_nan=False).encode()).hexdigest()


def revision(building, asset):
    # Não incluir móveis vizinhos. Incluir o pavimento, vãos e a cadeia portante,
    # mesmo se um apoio remoto tiver mudado sem mover a peça selecionada.
    items = building.entities
    pending = [e.id for e in items.values() if e.kind not in ('asset', 'light') and asset.rooms[0] in e.rooms]
    pending.extend(e.id for e in items.values() if e.components.get('mount') == asset.id)
    pending.extend(asset.rooms)
    dependencies = {building.id: items[building.id].components, asset.id: asset.components}
    while pending:
        key = pending.pop()
        if key not in dependencies:
            e = items[key]
            dependencies[key] = (e.components, [b.get('local', b) for b in e.boxes])
            pending.extend(e.components.get('supports', ()))
    return digest(dependencies)


def pose(entity):
    return {k: entity.components[k] for k in house.TRANSFORM}


@lru_cache(maxsize=128)
def _shape(resource, modified):
    # Mesmo leitor, nós glTF e convenção de eixos do bake, sem decodificar texturas.
    import bake
    import numpy as np
    glb = bake.Glb(resource)
    low, high = np.full(3, np.inf), np.full(3, -np.inf)
    for primitive, world in glb.primitives(np.eye(4)):
        points = glb.accessor(primitive['attributes']['POSITION']) @ world[:3, :3].T + world[:3, 3]
        low = np.minimum(low, points.min(axis=0))
        high = np.maximum(high, points.max(axis=0))
    if not np.all(np.isfinite([low, high])):
        raise ValueError('modelo sem geometria finita')
    return (low+high)*.5, (high-low)*.5


def footprint(entity):
    """Volume orientado de um modelo: centro X e Z, metades, eixo e alturas."""
    fields = entity.components
    try:
        import project
        resource = fields['resource']
        center, half = _shape(resource, (project.MODELS / resource).stat().st_mtime_ns)
    except (ImportError, OSError, ValueError, KeyError) as error:
        raise Invalid(entity.id, 'resource', str(error), 'Confira o GLB e o ambiente Python do bake') from error
    x, y, z = fields['position']
    angle = math.radians(fields['yaw'])
    a, b = math.cos(angle), -math.sin(angle)
    cx, cy, cz = center * fields['scale']
    u, h, v = half * fields['scale']
    return x+a*cx-b*cz, z+b*cx+a*cz, u, v, a, b, y+cy-h, y+cy+h


def _validate_model(building, entity):
    shape, fields = footprint(entity), entity.components
    if fields['collider'] == 'footprint' and fields['role'] != 'rug':
        building.check_footprint(entity.id, shape)


def _replace(path, content):
    options = dict(mode='wb') if isinstance(content, bytes) else dict(mode='w', encoding='utf-8', newline='\n')
    with NamedTemporaryFile(dir=path.parent, delete=False, **options) as file:
        try:
            file.write(content)
            file.flush()
            if hasattr(os, 'fchmod') and path.exists():
                os.fchmod(file.fileno(), path.stat().st_mode & 0o777)
            os.fsync(file.fileno())
            file.close()
            os.replace(file.name, path)
        finally:
            file.close()
            Path(file.name).unlink(missing_ok=True)


@contextmanager
def authoring_lock(folder):
    fd = directory_lock_fd(folder)
    try:
        lock_file(fd)
        yield
    finally:
        os.close(fd)


def _lot_lines(lines, rows):
    """Acrescenta ou retira linhas de lotes; as que ficam conservam o texto original."""
    at = [i for i, line in enumerate(lines) if line.lstrip().startswith('{"id":') and '"classification":' in line]
    if len(at) == len(rows) or not at or at[-1]-at[0]+1 != len(at):
        return lines
    first = lines[at[0]]
    indent, ending = first[:first.index('{')], first[len(first.rstrip('\r\n')):]
    known = {}
    for i in at:
        row = lines[i].strip().removesuffix(',')
        try:
            known[json.loads(row)['id']] = row
        except ValueError:
            return lines
    block = [known.get(row['id']) or json.dumps(row, ensure_ascii=False, allow_nan=False) for row in rows]
    if not block:
        return [*lines[:at[0]], *lines[at[-1]+1:]]
    return [*lines[:at[0]], *(indent+row+','+ending for row in block[:-1]), indent+block[-1]+ending, *lines[at[-1]+1:]]


def _settled(old, new):
    """Chaves de `new` na ordem de `old` (o disco); as novas vêm depois, em ordem alfabética."""
    if isinstance(new, dict):
        base = old if isinstance(old, dict) else {}
        keys = [k for k in base if k in new] + sorted(k for k in new if k not in base)
        return {k: _settled(base.get(k), new[k]) for k in keys}
    if isinstance(new, list):
        same = isinstance(old, list) and len(old) == len(new)
        return [_settled(old[i] if same else {}, item) for i, item in enumerate(new)]
    return new


def _encode(original, data):
    # As plantas e bairros do projeto usam uma linha por modelo ou construção.
    # Conservar os demais bytes, inclusive a precisão das medidas do projeto.
    lines = original.splitlines(keepends=True)
    if 'buildings' in data:
        lines = _lot_lines(lines, data['buildings'])
        rows = iter(data['buildings'])
        field = 'classification'
    else:
        rows = iter(house.assets(data).values())
        field = 'file'
    for i, line in enumerate(lines):
        if line.lstrip().startswith('{"id":') and f'"{field}":' in line:
            old = line[line.index('{'):line.rindex('}')+1]
            row = next(rows, None)
            if row is None:
                break
            try:
                if json.loads(old) != row:
                    lines[i] = line.replace(old, json.dumps(row, ensure_ascii=False, allow_nan=False))
            except ValueError:
                break
    else:
        text = ''.join(lines)
        if json.loads(text) == data:
            return text
    return json.dumps(data, ensure_ascii=False, allow_nan=False, indent=2) + '\n'


_CACHED_PART = 64  # Itens a partir dos quais o texto de um ramo vale ser guardado.


def _dumps(value, known, used, pad=''):
    """O mesmo texto de `json.dumps(value, ensure_ascii=False, allow_nan=False, indent=2)`.

    `known` traz o texto dos ramos grandes da escrita anterior, por identidade do objeto; `used` recebe os desta.
    Os dados do documento nunca são alterados no lugar, então o mesmo objeto produz o mesmo texto."""
    if not isinstance(value, (dict, list, tuple)):
        return json.dumps(value, ensure_ascii=False, allow_nan=False)
    if not value:
        return '{}' if isinstance(value, dict) else '[]'
    large = len(value) >= _CACHED_PART
    if large:
        hit = known.get((id(value), pad))
        if hit is not None and hit[0] is value:
            used[id(value), pad] = hit
            return hit[1]
    inner = pad + '  '
    if isinstance(value, dict):
        # Camadas de relevo são mapas longos de números: sem recursão por amostra.
        if all(type(v) is float for v in value.values()):
            if not all(map(math.isfinite, value.values())):
                raise ValueError('Out of range float values are not JSON compliant')
            rows = [f'{_quote(k)}: {v!r}' for k, v in value.items()]
        else:
            rows = [f'{_quote(k)}: {_dumps(v, known, used, inner)}' for k, v in value.items()]
        opening, closing = '{', '}'
    else:
        rows = [_dumps(v, known, used, inner) for v in value]
        opening, closing = '[', ']'
    separator = ',\n' + inner
    text = f'{opening}\n{inner}{separator.join(rows)}\n{pad}{closing}'
    if large:
        used[id(value), pad] = value, text
    return text


_WORLD_RESTORE_KEYS = ({'restore'}, {'fields'}, {'layer', 'values'}, {'layer', 'enabled'},
                       {'layer', 'channel', 'values', 'present'}, {'surface'}, {'infrastructure'}, {'pcg'},
                       {'pcg_delta'}, {'finish'})
# Inversas que só mexem em amostras ou em objetos do PCG: conferidas como o gesto que desfazem.
_LOCAL_RESTORE_KEYS = (set(), {'layer', 'values'}, {'layer', 'channel', 'values', 'present'})
_PCG_KEYS = {'pcg', 'pcg_delta'}


def _world_envelope(world_change, restore):
    """Envelope público traz só a operação; a pilha traz a inversa gerada por `_inverse_world`."""
    if world_change is None:
        return None
    if not isinstance(world_change, dict):
        raise Invalid('world', 'world_change', 'envelope inválido', 'Use {"operation": {...}}')
    if not restore:
        if set(world_change) != {'operation'} or not isinstance(world_change['operation'], dict):
            raise Invalid('world', 'world_change', 'envelope público inválido',
                          'Use {"operation": {...}} sem campos de restauração')
    elif set(world_change) not in _WORLD_RESTORE_KEYS and set(world_change)-_PCG_KEYS not in _WORLD_RESTORE_KEYS:
        raise Invalid('world', 'world_change', 'envelope de restauração inválido',
                      'Desfaça ou refaça pelo histórico desta cena')
    return world_change


def _empty_finish(layer):
    """Camada finish sem efeitos: nenhuma amostra, pintura nem máscara."""
    return layer.get('stage') == 'finish' and not layer.get('delta') and 'paint' not in layer and 'mask' not in layer


def _inverse_world(old, new):
    """Envelope que, aplicado a `new`, devolve `old`; None quando o mundo não muda."""
    if old == new:
        return None
    if old is None or new is None:
        return {'restore': deepcopy(old)}
    # Recorte muda grade e amostras das camadas de uma vez: só o mundo inteiro volta.
    if old['grid'] != new['grid'] and old['layers'] != new['layers']:
        return {'restore': deepcopy(old)}
    # O ajuste do PCG que acompanha outra mudança volta junto com ela.
    if 'pcg' in old and 'pcg' in new and old['pcg'] != new['pcg']:
        rest = _inverse_world(old, {**new, 'pcg': old['pcg']})
        if rest is not None:
            return {**rest, **_pcg_inverse(old['pcg'], new['pcg'])}
    names = (old.keys() | new.keys()) - {'layers'}
    fields = {k for k in names if old.get(k) != new.get(k)}
    if fields == {'pcg'} and 'pcg' in old and 'pcg' in new and old['layers'] == new['layers']:
        return _pcg_inverse(old['pcg'], new['pcg'])
    if fields in ({'surface'}, {'infrastructure'}, {'pcg'}) and old['layers'] == new['layers']:
        name, = fields
        return {name: deepcopy(old.get(name))}
    if fields:
        if fields - set(old) or old['layers'] != new['layers']:
            raise Invalid('world', 'world', 'mudança de mundo não reversível', 'Use uma operação por vez')
        return {'fields': {k: deepcopy(old[k]) for k in fields}}
    return _layers_inverse(old['layers'], new['layers'])


def _pcg_inverse(old, new):
    """Só os objetos, grafos e listas do PCG que diferem, com os valores de `old`."""
    delta = {}
    for name in ('results', 'manual'):
        before, after = old[name], new[name]
        changed = {key: deepcopy(before.get(key)) for key in sorted(before.keys() | after.keys())
                   if before.get(key) != after.get(key)}
        if changed:
            delta[name] = changed
    for name in ('graphs', 'protected', 'excluded'):
        if old[name] != new[name]:
            delta[name] = deepcopy(old[name])
    return {'pcg_delta': delta}


def _pcg_after(pcg, delta):
    result = dict(pcg)
    for name, value in delta.items():
        if name not in ('results', 'manual'):
            result[name] = deepcopy(value)
            continue
        items = dict(result[name])
        added = False
        for key, item in value.items():
            if item is None:
                items.pop(key, None)
            else:
                added = added or key not in items
                items[key] = deepcopy(item)
        result[name] = dict(sorted(items.items())) if added else items
    return result


def _layers_inverse(old, new):
    if len(new) == len(old) + 1 and new[:-1] == old and _empty_finish(new[-1]):
        return {'finish': None}
    if len(new) == len(old) - 1 and old[:-1] == new:
        return {'finish': deepcopy(old[-1])}
    changed = [(a, b) for a, b in zip(old, new) if a != b] if len(old) == len(new) else []
    if len(changed) != 1:
        raise Invalid('world', 'world', 'mudança de mundo não reversível', 'Use uma operação por vez')
    (before, after), = changed
    return _layer_inverse(before, after)


def _layer_inverse(before, after):
    if before['id'] != after['id'] or before.get('stage') != after.get('stage'):
        raise Invalid('world', 'layers', 'mudança de camada não reversível', 'Use um gesto por vez')
    diff = {k for k in before.keys() | after.keys() if k != 'id' and before.get(k) != after.get(k)}
    if diff == {'enabled'}:
        return {'layer': before['id'], 'enabled': before['enabled']}
    if diff == {'delta'}:
        # Ordenar só o que mudou: a camada tem centenas de milhares de amostras.
        first, second = before['delta'], after['delta']
        names = [name for name, value in second.items() if first.get(name) != value]
        names.extend(name for name in first if name not in second)
        values = {name: first.get(name) for name in sorted(names)}
        return {'layer': before['id'], 'values': values}
    if len(diff) == 1 and diff <= {'paint', 'mask'}:
        channel, = diff
        old_cells, new_cells = before.get(channel, {}), after.get(channel, {})
        names = sorted(old_cells.keys() | new_cells.keys())
        values = {name: deepcopy(old_cells.get(name)) for name in names
                  if old_cells.get(name) != new_cells.get(name)}
        return {'layer': before['id'], 'channel': channel, 'values': values, 'present': channel in before}
    raise Invalid('world', 'layer', 'mudança de camada não reversível', 'Use um gesto de relevo ou pintura por vez')


def _world_after(world, envelope):
    """Mundo anterior obtido pela inversa guardada na pilha; None remove a fonte do mundo."""
    if 'restore' in envelope:
        return deepcopy(envelope['restore'])
    if world is None:
        raise Invalid('world', 'world_change', 'mundo inexistente', 'Restaure o histórico na mesma cena')
    if _PCG_KEYS & envelope.keys() and len(envelope) > 1:
        rest = {name: value for name, value in envelope.items() if name not in _PCG_KEYS}
        world = _world_after(world, rest)
        envelope = {name: value for name, value in envelope.items() if name in _PCG_KEYS}
    if 'pcg_delta' in envelope:
        if 'pcg' not in world:
            raise Invalid('world', 'pcg', 'pcg da restauração não existe', 'Restaure o histórico na mesma cena')
        return {**world, 'pcg': _pcg_after(world['pcg'], envelope['pcg_delta'])}
    for name in ('surface', 'infrastructure', 'pcg'):
        if name in envelope:
            if envelope[name] is None:
                return {k: v for k, v in world.items() if k != name}
            return {**world, name: deepcopy(envelope[name])}
    if 'fields' in envelope:
        return {**world, **deepcopy(envelope['fields'])}
    if 'finish' in envelope:
        return _finish_after(world, envelope['finish'])
    index, layer = _restore_layer(world, envelope['layer'])
    layers = list(world['layers'])
    if 'enabled' in envelope:
        if type(envelope['enabled']) is not bool:
            raise Invalid('world', 'enabled', 'valor não é booleano', 'Use true ou false')
        layers[index] = {**layer, 'enabled': envelope['enabled']}
    elif 'channel' in envelope:
        layers[index] = _channel_after(layer, envelope)
    else:
        delta = dict(layer['delta'])
        for name, value in envelope['values'].items():
            if value is None:
                delta.pop(name, None)
            else:
                delta[name] = value
        layers[index] = {**layer, 'delta': dict(sorted(delta.items()))}
    return {**world, 'layers': layers}


def _restore_layer(world, layer_id):
    for index, layer in enumerate(world['layers']):
        if layer['id'] == layer_id:
            return index, layer
    raise Invalid('world', 'layer', 'camada da restauração não existe', 'Restaure o histórico na mesma cena')


def _channel_after(layer, envelope):
    """Aplica os valores antigos de paint ou mask; `present` falso remove o campo, que deve ficar vazio."""
    channel = envelope['channel']
    if channel not in ('paint', 'mask') or type(envelope['present']) is not bool:
        raise Invalid('world', 'layer', 'canal da restauração inválido', 'Restaure o histórico na mesma cena')
    cells = dict(layer.get(channel, {}))
    for name, value in envelope['values'].items():
        if value is None:
            cells.pop(name, None)
        else:
            cells[name] = deepcopy(value)
    if envelope['present']:
        return {**layer, channel: dict(sorted(cells.items()))}
    if cells:
        raise Invalid('world', channel, 'canal restaurado não está vazio', 'Restaure o histórico na mesma cena')
    return {k: v for k, v in layer.items() if k != channel}


def _finish_after(world, finish):
    """Remove a última camada finish vazia (None) ou acrescenta a camada guardada no fim."""
    layers = list(world['layers'])
    if finish is None:
        if not layers or not _empty_finish(layers[-1]):
            raise Invalid('world', 'layers', 'camada finish final não está vazia', 'Restaure o histórico na mesma cena')
        layers.pop()
    else:
        if not isinstance(finish, dict) or finish.get('stage') != 'finish' \
                or any(layer['id'] == finish.get('id') for layer in layers):
            raise Invalid('world', 'layers', 'camada finish da restauração inválida', 'Restaure o histórico na mesma cena')
        layers.append(deepcopy(finish))
    return {**world, 'layers': layers}


def _stamps(path, data):
    """Identidade em disco da fonte e das plantas que ela referencia."""
    paths = [path]
    rows = data.get('buildings') if isinstance(data, dict) else None
    if rows:
        paths.extend(sorted({path.parent / row['plan'] for row in rows
                             if isinstance(row, dict) and isinstance(row.get('plan'), str)}))
    result = []
    for item in paths:
        stat = item.stat()
        result.append((stat.st_ino, stat.st_size, stat.st_mtime_ns))
    return result


def _rewind(stacks, step):
    """Pilhas de antes da publicação descrita por `step`."""
    command, undo, redo = step['command'], stacks['undo'], stacks['redo']
    if command == 'apply':
        return {'undo': undo[:-1], 'redo': step['redo']}
    if command == 'undo':
        return {'undo': [*undo, step['popped']], 'redo': redo[:-1]}
    return {'undo': undo[:-1], 'redo': [*redo, step['popped']]}


def read_stacks(path, before: Callable[[], str]):
    if not path.exists():
        return {'undo': [], 'redo': []}
    journal = house.read_json(path)
    # Uma publicação interrompida antes da fonte conserva o cursor anterior.
    pending = before() == journal['before']
    if 'old' in journal:
        return journal['old'] if pending else journal['new']
    stacks = {name: journal[name] for name in ('undo', 'redo')}
    return _rewind(stacks, journal['step']) if pending else stacks


def publish_history(history, target, content, *, before, stacks, command, popped, previous_redo):
    step = dict(command=command, popped=popped, redo=previous_redo if command == 'apply' else [])
    journal = dict(before=before, undo=stacks['undo'], redo=stacks['redo'], step=step)
    history.parent.mkdir(parents=True, exist_ok=True)
    _replace(history, json.dumps(journal, ensure_ascii=False, allow_nan=False))
    _replace(target, content)


def _lots_delta(old, new):
    """Delta por ID que, aplicado às linhas `new`, devolve `old`; guarda só os lotes que mudaram."""
    before, after = ({row['id']: row for row in rows} for rows in (old, new))
    delta = {'set': {ident: deepcopy(row) for ident, row in before.items()
                     if ident not in after or _patch(row, after[ident]) is not None}}
    if drop := [ident for ident in after if ident not in before]:
        delta['drop'] = drop
    # Cada lote que volta diz depois de qual entra, na ordem antiga: o anterior já está no lugar.
    place, previous = {}, None
    for ident in before:
        if ident not in after:
            place[ident] = previous
        previous = ident
    if place:
        delta['after'] = place
    if [ident for ident in before if ident in after] != [ident for ident in after if ident in before]:
        delta['order'] = list(before)
    return delta


def _lots_apply(rows, delta):
    """Linhas com o delta de `_lots_delta`; as intocadas são os mesmos objetos."""
    changed, drop = delta['set'], set(delta.get('drop', ()))
    result = [deepcopy(changed[row['id']]) if row['id'] in changed else row for row in rows if row['id'] not in drop]
    for ident, previous in delta.get('after', {}).items():
        at = 0 if previous is None else next(i for i, row in enumerate(result) if row['id'] == previous)+1
        result.insert(at, deepcopy(changed[ident]))
    if 'order' in delta:
        known = {row['id']: row for row in result}
        result = [known[ident] for ident in delta['order']]
    return result


def entry_lots(entry):
    """Delta de lotes de uma entrada do histórico, de um gesto ou de um lote do terminal; vazio sem ele."""
    return entry.get('lots') or (entry.get('patch') or {}).get('d', {}).get('buildings', {}).get('i') or {}


def removes_home(entry, root):
    """Desfazer ou refazer a entrada do histórico tira do bairro a casa jogável `root`?"""
    if not isinstance(entry, dict):
        return False
    if 'buildings' in entry:  # Formato anterior: a lista inteira de lotes.
        row = next((row for row in entry['buildings'] if row['id'] == root), None)
        return row is None or row['classification'] != 'playable'
    delta = entry_lots(entry)
    row = delta.get('set', {}).get(root)
    return root in delta.get('drop', ()) or row is not None and row['classification'] != 'playable'


def follow_lots(before, after, claimed=None):
    """Mundo de `after` com as fundações no lugar dos lotes que ele moveu ou removeu desde `before`; None sem mudança.

    Mantém modo e margem. O terreno sujo abrange a origem e o destino. `claimed` é a fundação que a própria
    transação grava por operação de mundo: essa não é ajustada."""
    world = after.world
    infra = (world or {}).get('infrastructure') or {}
    held = [ident for ident, spec in infra.items() if spec['kind'] == 'foundation' and ident != claimed]
    if not held or before.data.get('buildings') is after.data.get('buildings'):
        return None
    old, new = before.outdoors, after.outdoors
    updated = dict(infra)
    for ident in held:
        if ident not in old.lots:
            continue
        if ident not in new.lots:
            del updated[ident]
            continue
        height = new.fields[ident]['position'][1]
        if (old.lots[ident], old.fields[ident]['position'][1]) != (new.lots[ident], height):
            updated[ident] = {**updated[ident], 'rect': list(new.lots[ident]), 'height': height}
    if updated == infra:
        return None
    if updated:
        return {**world, 'infrastructure': updated}
    return {name: value for name, value in world.items() if name != 'infrastructure'}


def _patch(old, new):
    """Delta que, aplicado a `new`, devolve `old`, com a mesma ordem de chaves; None quando são iguais."""
    if old is new:
        return None
    if type(old) is dict and type(new) is dict:
        changes = {}
        for name, value in old.items():
            if name not in new:
                changes[name] = {'v': deepcopy(value)}
            elif name == 'buildings' and type(value) is list and type(new[name]) is list and value \
                    and all(isinstance(row, dict) and 'id' in row for row in (*value, *new[name])):
                # Lotes por ID: criar ou remover um não guarda o bairro inteiro.
                if (delta := _lots_delta(value, new[name])) != {'set': {}}:
                    changes[name] = {'i': delta}
            elif (part := _patch(value, new[name])) is not None:
                changes[name] = part
        gone = [name for name in new if name not in old]
        keys = list(old)
        order = None
        if [name for name in new if name in old] + [name for name in keys if name not in new] != keys:
            order = True if keys == sorted(keys) else keys
        if not (changes or gone or order):
            return None
        return {'d': changes, **({'x': gone} if gone else {}), **({'o': order} if order else {})}
    if type(old) is list and type(new) is list and len(old) == len(new):
        changes = {str(index): part for index, (a, b) in enumerate(zip(old, new))
                   if (part := _patch(a, b)) is not None}
        return {'l': changes} if changes else None
    return None if type(old) is type(new) and old == new else {'v': deepcopy(old)}


def _patched(value, patch):
    """`value` com o delta de `_patch`; os ramos intocados são os mesmos objetos."""
    if patch is None:
        return value
    if 'v' in patch:
        return deepcopy(patch['v'])
    if 'i' in patch:
        return _lots_apply(value, patch['i'])
    if 'l' in patch:
        result = list(value)
        for index, part in patch['l'].items():
            result[int(index)] = _patched(result[int(index)], part)
        return result
    result = dict(value)
    for name in patch.get('x', ()):
        del result[name]
    for name, part in patch['d'].items():
        result[name] = _patched(result.get(name), part)
    order = patch.get('o')
    if order:
        result = {name: result[name] for name in (sorted(result) if order is True else order)}
    return result


def _sample_window(old, new):
    """Retângulos alterados quando `new` difere de `old` só em amostras de camadas e objetos do PCG; senão None."""
    if old.keys() != new.keys() or any(old[name] is not new[name] and old[name] != new[name]
                                       for name in old if name != 'world'):
        return None
    before, after = old.get('world'), new.get('world')
    if not before or not after or before.keys() != after.keys() \
            or any(before[name] != after[name] for name in before if name not in ('layers', 'pcg')):
        return None
    first, second = ([(layer['id'], layer['stage'], layer['enabled']) for layer in world['layers']]
                     for world in (before, after))
    import regional_changes
    return regional_changes.world_rects(before, after) if first == second else None


def _state_affected(old, new, neighborhood):
    """IDs atingidos pela troca de um estado inteiro por outro."""
    import studio as library
    targets = set(library.affected(library.contents(old), library.contents(new)))
    if old.get('world') != new.get('world'):
        targets.add('world')
    if any(old.get(key) != new.get(key) for key in (old.keys() | new.keys()) - {'studio', 'world'}):
        if neighborhood:
            before, after = ({row['id']: row for row in data['buildings']} for data in (old, new))
            targets.update(key for key in before.keys() | after.keys() if before.get(key) != after.get(key))
            targets.add('district')
        else:
            targets.add('A')
    return sorted(targets)


class Document:
    def __init__(self, path, neighborhood=False):
        self.path = Path(path).resolve()
        self.neighborhood = neighborhood
        self.history = self.path.parent / '.vigilia-history' / self.path.name
        # A identidade é lida antes do conteúdo: uma troca no meio só força reler.
        before = self.path.stat()
        self.data = house.read_json(self.path)
        self.buildings = self._build(self.data)
        stamps = _stamps(self.path, self.data)
        stamps[0] = before.st_ino, before.st_size, before.st_mtime_ns
        self._loaded = self.data, stamps
        # Partilhado com os candidatos; cada entrada confere a identidade do que a gerou.
        self._cache = {}

    def __copy__(self):
        other = object.__new__(type(self))
        other.__dict__.update(self.__dict__)
        return other

    def __getstate__(self):
        # Outro processo recebe o documento, não os caches nem a identidade em disco desta sessão.
        return {name: value for name, value in self.__dict__.items()
                if name not in ('_cache', '_loaded', '_text', '_revision', '_hash')}

    def __setstate__(self, state):
        self.__dict__.update(state, _cache={})

    def _fresh(self):
        """Este documento ainda é o conteúdo do disco, sem rascunho por cima?"""
        data, stamps = self.__dict__.get('_loaded', (None, None))
        try:
            return data is self.data and _stamps(self.path, data) == stamps
        except OSError:
            return False

    @property
    def world(self):
        return self.data.get('world')

    @property
    def outdoors(self):
        """`neighborhood.Outdoors` deste documento; refeito só quando as construções ou a grade mudam."""
        import neighborhood
        world = self.data.get('world')
        key = self.buildings, world and world['grid'], world and world['enabled']
        cached = self._cache.get('outdoors')
        if cached is None or cached[0][0] is not key[0] or cached[0][1:] != key[1:]:
            cached = key, neighborhood.Outdoors(self)
        outdoors = cached[1]
        active = world if world is not None and world['enabled'] else None
        if outdoors.world is not active:
            outdoors = copy(outdoors)
            outdoors.world = active
            cached = key, outdoors
        self._cache['outdoors'] = cached
        return outdoors

    def _build(self, data):
        if self.neighborhood:
            return district.load(self.path, data=data)
        return {'A': house.load(self.path, data=data).building}

    def asset(self, target):
        root = target.partition('/')[0] if isinstance(target, str) else None
        building = self.buildings.get(root)
        entity = building and building.entities.get(target)
        if not entity or entity.kind != 'asset':
            raise Invalid(target, 'id', 'modelo editável não encontrado', 'Consulte query --kind asset')
        return building, entity

    def _fields(self, data, target, values=None):
        root, _, local = target.partition('/')
        if self.neighborhood:
            spec = next(b for b in data['buildings'] if b['id'] == root)
            overrides = spec.get('overrides', {})
            if values is not None:
                if values:
                    spec.setdefault('overrides', {})[local] = values
                else:
                    overrides.pop(local, None)
                    if not overrides:
                        spec.pop('overrides', None)
            return overrides.get(local, {}).copy()
        item = house.assets(data)[local]
        if values is not None:
            for field in house.TRANSFORM:
                item.pop(field, None)
            item.update(values)
        return {k: item[k] for k in house.TRANSFORM if k in item}

    def _stage(self, edits, *, base=None, restore=False, require_revision=False):
        """Transformações conferidas neste documento e aplicadas sobre `base`, que pode ter outros lotes."""
        data = deepcopy((base or self).data)
        changes, inverse = [], []
        seen = set()
        for edit in edits:
            if not isinstance(edit, dict):
                raise Invalid('scene', 'changes', 'operação inválida', 'Use a saída da prévia')
            target = edit.get('id')
            building, entity = self.asset(target)
            if target in seen:
                raise Invalid(target, 'id', 'alvo repetido', 'Agrupe os campos do modelo em uma operação')
            seen.add(target)
            token = revision(building, entity)
            if (require_revision or 'revision' in edit) and token != edit.get('revision'):
                raise Invalid(target, 'revision', 'conflito: alvo ou apoio mudou', 'Consulte novamente e refaça a prévia')
            fields = edit.get('after')
            if not isinstance(fields, dict) or fields.keys() - set(house.TRANSFORM):
                raise Invalid(target, 'after', 'transformação inválida', 'Use position, yaw e scale')
            original = self._fields(self.data, target)
            if restore:
                updated = fields
            else:
                updated = original.copy()
                for field, value in fields.items():
                    if field == 'position':
                        x, y, z = vector(value, target, field)
                        value = [x, y-3*building.entities[entity.rooms[0]].components['floor'], z]
                    else:
                        number(value, target, field)
                        if field == 'scale' and not MIN_SCALE <= value <= MAX_SCALE:
                            raise Invalid(target, field, 'escala fora da faixa', 'Use um fator de 0,01 a 100')
                        if field == 'yaw' and abs(value) > MAX_YAW:
                            raise Invalid(target, field, 'rotação fora da faixa', 'Use até 100 voltas em graus')
                    if fields[field] != entity.components[field]:
                        updated[field] = value
            if updated == original:
                continue
            self._fields(data, target, updated)
            changes.append(dict(id=target, revision=token, before=pose(entity)))
            inverse.append(dict(id=target, after=original))
        if not changes:
            raise Invalid('scene', 'changes', 'nenhuma alteração', 'Escolha um modelo e ajuste sua transformação')
        buildings = self._build(data)
        for change, undo in zip(changes, inverse):
            target = change['id']
            building = buildings[target.split('/')[0]]
            entity = building.entities[target]
            _validate_model(building, entity)
            change['after'] = pose(entity)
            undo['revision'] = revision(building, entity)
        report = dict(changes=changes, regenerate=['geometry', 'colliders', 'lighting'],
                      source=str(self.path), neighborhood=self.neighborhood)
        return report, data, inverse

    def _transaction(self, edits, studio, token, *, layout=None, buildings=None, restore=False, require_revision=False,
                     world_change=None, lots=None):
        world_change = _world_envelope(world_change, restore)
        if restore and world_change is not None and studio is None and token is not None:
            # A entrada de um gesto de mundo não repete a autoria: ela é a atual, presa pela revisão.
            import studio as library
            studio = library.contents(self.data)
        if world_change is not None and (studio is None or not self.neighborhood):
            raise Invalid('world', 'world_change', 'mudança de mundo exige bairro com autoria',
                          'Abra o bairro e gere a prévia com studio')
        if studio is None:
            if layout is not None or buildings is not None or lots is not None:
                raise ValueError('Planta sem revisão de autoria')
            return self._stage(edits, restore=restore, require_revision=require_revision)
        import construction
        import studio as library
        import terrain_ops
        if token != library.revision(self):
            raise Invalid('studio', 'revision', 'revisão mudou', 'Reabra a cena e gere outra prévia',
                          code='stale_revision')
        if lots is not None:  # Entrada do histórico: os lotes que mudaram, sobre os atuais.
            buildings = _lots_apply(self.data['buildings'], lots)
        before = library.contents(self.data)
        # Lotes, poses e planta nesta ordem: cada etapa parte do que a anterior deixou.
        base = self
        if buildings is not None:
            if not self.neighborhood:
                raise ValueError('Uma residência isolada não tem lotes')
            base = self._candidate(dict(self.data, buildings=buildings))
        if edits:
            report, data, inverse = self._stage(edits, base=base, restore=restore, require_revision=require_revision)
        else:
            if studio == before and layout is None and buildings in (None, self.data.get('buildings')) \
                    and world_change is None:
                raise ValueError('Nenhuma alteração de autoria')
            report = dict(changes=[], source=str(self.path), neighborhood=self.neighborhood, regenerate=['studio'])
            data, inverse = deepcopy(base.data) if layout is not None else base.data.copy(), []
        previous = None
        if layout is not None:
            root = layout['house']
            previous = dict(house=root, design=construction.recorded(self, root))
            construction.stage(self, data, root, layout['design'])
            report.update(construction=layout, regenerate=['geometry', 'colliders', 'lighting', 'studio'])
        if buildings is not None:
            report.update(buildings=buildings, regenerate=['geometry', 'colliders', 'lighting', 'studio'])
        # Gesto que só mexe no mundo: a autoria e as construções já foram aceitas e não se conferem de novo.
        local = world_change is not None and not edits and layout is None and buildings is None and studio == before
        if local and not restore:
            operation = world_change['operation'].get('op')
            local = operation in (*terrain_ops.BRUSHES, *terrain_ops.pcg_ops.SPECS)
        elif local:
            local = set(world_change) - _PCG_KEYS in _LOCAL_RESTORE_KEYS
        followed = None
        if buildings is not None and not restore:
            operation = world_change['operation'] if world_change is not None else {}
            claimed = operation.get('id') if operation.get('op') in ('foundation-set', 'foundation-remove') else None
            followed = follow_lots(self, base, claimed)
            if followed is not None:
                data['world'] = followed
        if studio == library.contents({}):
            data.pop('studio', None)
        elif not local or data.get('studio') != studio:
            data['studio'] = studio
        inverse_world = None
        if world_change is not None:
            if restore:
                world, summary = _world_after(data.get('world'), world_change), None
            else:
                world, summary = terrain_ops.propose(self._candidate(data), world_change['operation'])
            inverse_world = _inverse_world(self.data.get('world'), world)
            if world is None:
                data.pop('world', None)
            else:
                data['world'] = world
            report.update(world_change=world_change, world_summary=summary,
                          regenerate=['geometry', 'colliders', 'lighting', 'studio'])
        elif followed is not None:
            inverse_world = _inverse_world(self.data.get('world'), followed)
        candidate = self._candidate(data, trusted=local)
        items = None if local else library.validate(candidate, studio)
        adjusted = near = None
        if local:
            import regional_changes
            near = regional_changes.world_rects(self.data.get('world'), data.get('world'))
            if restore:
                terrain_ops.check(candidate, near=near)
        if candidate.neighborhood and not restore:
            import pcg_ops
            adjusted = pcg_ops.reconcile(self, candidate, near)
        if adjusted is not None:
            data['world'], impact = adjusted
            inverse_world = _inverse_world(self.data.get('world'), data['world'])
            summary = report.get('world_summary') or {}
            report.update(world_summary={**summary, 'warnings': [*summary.get('warnings', []), *impact['warnings']],
                                         'pcg_impact': impact},
                          regenerate=['geometry', 'colliders', 'lighting', 'studio'])
        if candidate.neighborhood and not local:
            import neighborhood
            neighborhood.terrain_budget(candidate, studio, candidate.world)
        if not local and (world_change is not None or buildings is not None or layout is not None):
            terrain_ops.check(candidate)
        if not restore and studio != before:
            import blueprint
            known = blueprint.lost_states(before)
            for place, reason in blueprint.lost_states(studio).items():
                if place not in known:
                    raise ValueError(reason)
        if buildings is not None:
            import neighborhood
            neighborhood.check(candidate, items)
        affected = library.affected(before, studio)
        if inverse_world is not None and (adjusted is not None or followed is not None):
            affected = sorted({*affected, 'world'})
        report.update(data=studio, revision=token, affected=affected)
        # Sem revisão no gesto local: quem grava a calcula sobre o documento que escreveu.
        undo = dict(changes=inverse) if local else dict(changes=inverse, data=before,
                                                        revision=library.revision(candidate))
        if inverse_world is not None:
            undo['world_change'] = inverse_world
        if buildings is not None:
            # As linhas anteriores já trazem as poses e a planta de cada casa.
            undo.update(changes=[], lots=_lots_delta(self.data['buildings'], data['buildings']))
        elif previous is not None:
            undo['construction'] = previous
            for change in inverse:
                change['revision'] = revision(*candidate.asset(change['id']))
        return report, data, undo

    def _candidate(self, data, *, trusted=False):
        """Este documento sobre `data`. Construções intocadas são as mesmas; `trusted` diz que o mundo já foi
        conferido por quem o produziu."""
        candidate = copy(self)
        candidate.data = data
        if self.neighborhood and data.get('buildings') is self.data.get('buildings') \
                and data.get('format') == self.data.get('format'):
            world = data.get('world')
            if not trusted and world is not None and world is not self.data.get('world'):
                import terrain
                terrain.validate(world)
        else:
            candidate.buildings = self._build(data)
        return candidate

    def world_preview(self, operation):
        """(relatório, documento candidato) de uma operação de mundo sobre a fonte, sem gravar.

        Descartar o candidato cancela; o relatório é a proposta que `commit` grava."""
        import studio as library
        report, data, _ = self._transaction([], library.contents(self.data), library.revision(self),
                                            world_change={'operation': operation})
        return report, self._candidate(data, trusted=True)

    def preview(self, edits, *, studio=None, token=None, layout=None, buildings=None, world_change=None):
        return self._transaction(edits, studio, token, layout=layout, buildings=buildings,
                                 world_change=world_change)[0]

    def _check(self, data):
        """Valida um estado inteiro com as regras de uma transação e devolve o candidato."""
        import neighborhood
        import studio as library
        import terrain_ops
        candidate = self._candidate(data)
        studio_data = library.contents(data)
        items = library.validate(candidate, studio_data)
        if candidate.neighborhood:
            neighborhood.terrain_budget(candidate, studio_data, candidate.world)
            neighborhood.check(candidate, items)
        terrain_ops.check(candidate)
        return candidate

    def _swap(self, data, changes):
        """Valida `data` e devolve o relatório e a inversa da troca, guardada como delta."""
        import studio as library
        import terrain_ops
        # Só amostras e objetos: confere-se o que foi alcançado, como no gesto da janela.
        near = _sample_window(self.data, data)
        if near is None:
            candidate = self._check(data)
        else:
            candidate = self._candidate(data, trusted=True)
            terrain_ops.check(candidate, near=near)
        report = dict(changes=changes, source=str(self.path), neighborhood=self.neighborhood,
                      regenerate=['geometry', 'colliders', 'lighting', 'studio'],
                      affected=_state_affected(self.data, data, self.neighborhood))
        return report, dict(patch=_patch(self.data, data), expect=library.revision(candidate))

    @cached_property
    def stacks(self):
        return read_stacks(self.history, self._digest)

    def _digest(self):
        cached = self.__dict__.get('_hash')
        if cached is None or cached[0] is not self.data:
            cached = self._hash = self.data, digest(self.data)
        return cached[1]

    def own(self, author):
        """Quantos passos seguidos do topo de cada pilha foram gravados por `author`."""
        return {command: sum(1 for _ in takewhile(lambda entry: isinstance(entry, dict) and entry.get('author') == author,
                                                  reversed(entries)))
                for command, entries in self.stacks.items()}

    def publish(self, command, proposal=None, author=None, *, batch=None):
        return self._publish(command, proposal, author, batch)[0]

    def commit(self, command, proposal=None, author=None):
        """`publish` que devolve também o documento gravado; um gesto local não relê nem reconstrói a cena."""
        report, successor = self._publish(command, proposal, author, None)
        return report, successor or Document(self.path, self.neighborhood)

    def _publish(self, command, proposal, author, batch):
        # Travar o diretório, não o inode substituído pelo rename. Reconsultar os alvos
        # sob a trava preserva alterações independentes de outras janelas e do terminal.
        with authoring_lock(self.path.parent):
            import studio as library
            current = self if self._fresh() else Document(self.path, self.neighborhood)
            old = current.stacks
            new = {k: list(v) for k, v in old.items()}
            popped, successor = None, None
            if batch is not None:
                # Lote de bar_tx: cada etapa já foi validada; aqui conferimos a base sob a trava.
                if command != 'apply' or proposal is not None:
                    raise ValueError('Lote validado não recebe proposta externa')
                if batch['base'] != library.revision(current):
                    raise Invalid('scene', 'revision', 'estado mudou', 'Gere a prévia de novo', code='stale_revision')
                data = batch['state']
                report, inverse = current._swap(data, batch['changes'])
                entry = {}
                new['redo'].clear()
            else:
                if command == 'apply':
                    if (not isinstance(proposal, dict) or proposal.get('source') != str(self.path) or
                            proposal.get('neighborhood') != self.neighborhood or not isinstance(proposal.get('changes'), list)
                            or proposal.keys() & {'state', 'patch'}):
                        raise Invalid('scene', 'proposal', 'proposta de outra fonte ou inválida', 'Gere preview --json para esta cena')
                    entry = proposal
                    new['redo'].clear()
                else:
                    if not new[command]:
                        raise Invalid('scene', command, 'histórico vazio', 'Consulte a cena atual')
                    entry = popped = new[command].pop()
                    if self.stacks[command] != old[command]:
                        raise Invalid('scene', 'revision', 'histórico mudou', 'Reabra a cena antes de alterar o histórico')
                if isinstance(entry, dict) and entry.keys() & {'state', 'patch'}:
                    # Entrada de lote: volta ao estado anterior, só se a revisão ainda for a esperada.
                    if library.revision(current) != entry['expect']:
                        raise Invalid('scene', 'revision', 'histórico mudou', 'Reabra a cena antes de alterar o histórico',
                                      code='stale_revision')
                    # `state` é o formato anterior, com o estado inteiro.
                    data = entry['state'] if 'state' in entry else _patched(current.data, entry['patch'])
                    report, inverse = current._swap(data, [])
                else:
                    # As entradas anteriores à biblioteca são listas de transformações.
                    if isinstance(entry, list):
                        entry = dict(changes=entry)
                    if command != 'apply' and 'studio_patch' in entry:
                        entry = dict(entry, data=_patched(library.contents(current.data), entry['studio_patch']))
                    if 'world_change' in entry and not isinstance(entry['world_change'], dict):
                        raise Invalid('world', 'world_change', 'envelope inválido', 'Gere a prévia de novo')
                    report, data, inverse = current._transaction(entry['changes'], entry.get('data'), entry.get('revision'),
                                                                layout=entry.get('construction'),
                                                                buildings=entry.get('buildings'),
                                                                restore=command != 'apply', require_revision=True,
                                                                world_change=entry.get('world_change'),
                                                                lots=None if command == 'apply' else entry.get('lots'))
                    operation = (entry.get('world_change') or {}).get('operation') or {}
                    if command == 'apply' and operation.get('op') == 'regenerate' and data == current.data:
                        raise Invalid('pcg', 'regenerate', 'sem mudanças para aplicar', 'Compare a prévia ou altere a regra')
                    if command == 'apply' and 'studio' in data and data['studio'] is not current.data.get('studio'):
                        # A janela manda chaves em ordem alfabética; o arquivo mantém a ordem do disco.
                        data['studio'] = _settled(current.data.get('studio', {}), data['studio'])
                    # Gesto local (inversa sem revisão): o sucessor nasce do que já está na memória.
                    if isinstance(inverse, dict) and 'revision' not in inverse:
                        successor = current._candidate(data, trusted=True)
                        inverse['revision'] = library.revision(successor)
                    elif isinstance(inverse, dict) and 'data' in inverse:
                        inverse['studio_patch'] = _patch(inverse.pop('data'), library.contents(data))
            if author:
                inverse = dict(inverse if isinstance(inverse, dict) else dict(changes=inverse), author=author)
            new['redo' if command == 'undo' else 'undo'].append(inverse)
            written = current.__dict__.get('_text')
            known, original = (written[1], written[0]) if written and current._fresh() else ({}, None)
            if original is None:
                original = self.path.read_text(encoding='utf-8')
            used = {}
            # Só o mundo mudou: nenhuma linha única sobrevive, e o texto canônico sai direto.
            world_only = data.keys() == current.data.keys() and data.get('world') is not current.data.get('world') \
                and all(data[key] is current.data[key] for key in data if key != 'world')
            text = entry.get('text') if command != 'apply' else None
            if text is None or json.loads(text) != data:
                text = _dumps(data, known, used) + '\n' if world_only else _encode(original, data)
            if isinstance(inverse, dict):
                restored = _dumps(current.data, known, {}) + '\n' if world_only else _encode(text, current.data)
                if restored != original:
                    # O arquivo mudou de forma ao receber o conteúdo: só o texto guardado volta aos mesmos bytes.
                    inverse['text'] = original
            publish_history(self.history, self.path, text, before=current._digest(), stacks=new,
                            command=command, popped=popped, previous_redo=old['redo'])
            if successor is not None:
                successor._loaded = successor.data, _stamps(successor.path, successor.data)
                successor._text = text, used
                successor.__dict__['stacks'] = new
            return report, successor
