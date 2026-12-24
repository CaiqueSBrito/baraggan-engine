"""Estica ou encolhe cômodos por uma parede.

Os cômodos encostados na mesma linha cedem ou acompanham, e o que está junto à parede vai com ela.
"""
from copy import deepcopy
from typing import NamedTuple

from structure import Invalid, number

EPS = 1e-6
_SIDES = dict(west=0, north=1, east=2, south=3)  # Lugar de cada lado no retângulo do cômodo.
_REACH = .25  # Distância do eixo da parede até onde um móvel está encostado nela.
_CLEAR = .08  # Folga entre o eixo da parede e o móvel que ela empurra.
_GAP = .03  # Caixas mais perto que isto formam o mesmo armário.


class _Thing(NamedTuple):
    key: tuple
    low: tuple
    high: tuple
    flat: bool = False  # Tapete: não encosta em parede.


def _overlap(a, b, axis):
    """Quanto os lados de dois retângulos coincidem ao longo do eixo."""
    return min(a[axis+2], b[axis+2]) - max(a[axis], b[axis])


def _edges(rooms, name, side):
    """O lado pedido e os que dividem a mesma linha com ele: mover só um abriria um vão ou uma sobreposição."""
    found, pending = set(), [(name, side)]
    while pending:
        edge = pending.pop()
        if edge in found:
            continue
        found.add(edge)
        name, side = edge
        room, other = rooms[name], (side+2) % 4
        for near, item in rooms.items():
            if (item.get('floor', 0) == room.get('floor', 0) and abs(item['rect'][other]-room['rect'][side]) <= EPS
                    and _overlap(item['rect'], room['rect'], 1-side % 2) > EPS):
                pending.append((near, other))
    return found


def apply(layout, building, action):
    """Leva a parede `id` até `line` em `layout`, com os cômodos e os armários fixos dela."""
    owner = action.get('id')
    entity = building.entities.get(owner) if isinstance(owner, str) else None
    path = owner[len(building.id)+1:] if entity else ''
    if not entity or entity.kind not in ('wall', 'passage') or not path.startswith('wall/') or path.startswith('wall/free/'):
        raise Invalid(str(owner or building.id), 'id', 'a peça não é parede de um cômodo',
                      'Indique o ID completo de uma parede de cômodo; paredes soltas usam move')
    line = round(number(action.get('line'), owner, 'line'), 6)
    _, local, side = path.split('/')[:3]
    rooms, side = layout['rooms'], _SIDES[side]
    before = deepcopy(rooms)
    for name, index in _edges(rooms, next(n for n, room in rooms.items() if room['id'] == local), side):
        rooms[name]['rect'] = [line if i == index else v for i, v in enumerate(rooms[name]['rect'])]
    # Uma parede que estava solta volta à borda do cômodo; o vão que só tinha acompanhado volta junto.
    patch = layout.get('walls', {}).get(path)
    if patch and patch.keys() & {'a', 'b'}:
        dropped = {'a', 'b'} if 'opening' in patch else {'a', 'b', 'center'}
        layout['walls'][path] = {k: v for k, v in patch.items() if k not in dropped}
        if not layout['walls'][path]:
            del layout['walls'][path]
    for (kind, *where), (dx, dz) in _shifts(building, before, rooms, {}).items():
        if kind == 'box':
            name, index = where
            box = rooms[name]['boxes'][index]
            x, y, z = box['center']
            box['center'] = [round(x+dx, 6), y, round(z+dz, 6)]


def furnish(building, before, after, d):
    """Leva os móveis entre duas plantas: muda os do estúdio em `d` e devolve as posições dos da planta, por ID."""
    result = {}
    for (kind, *where), (dx, dz) in _shifts(building, before['rooms'], after['rooms'], d).items():
        if kind == 'asset':
            x, y, z = building.entities[where[0]].components['position']
            result[where[0]] = [round(x+dx, 6), y, round(z+dz, 6)]
        elif kind != 'box':
            item = d['finishes'][building.id]['decals'][where[0]] if kind == 'decals' else d[kind][where[0]]
            x, y, z = item['position']
            item['position'] = [round(x+dx, 6), y, round(z+dz, 6)]
    return result


def _things(building, name, room, d):
    import editing
    owner, base = f"{building.id}/room/{room['id']}", 3*room.get('floor', 0)
    for i, box in enumerate(room.get('boxes', ())):
        if 'mount' not in box:  # As demais acompanham o próprio móvel.
            x, y, z = box['center']
            w, h, depth = (v/2 for v in box['size'])
            yield _Thing(('box', name, i), (x-w, base+y-h, z-depth), (x+w, base+y+h, z+depth))
    for entity in building.entities.values():
        if entity.kind == 'asset' and entity.rooms[0] == owner and entity.id not in d.get('removed', ()):
            x, z, u, v, a, b, low, high = editing.footprint(entity)
            w, depth = abs(a)*u + abs(b)*v, abs(b)*u + abs(a)*v
            yield _Thing(('asset', entity.id), (x-w, low, z-depth), (x+w, high, z+depth),
                         entity.components['role'] == 'rug')
    points = [((kind, key), item, .45 if kind == 'instances' else 0) for kind in
              ('instances', 'objects', 'lights', 'sounds', 'npcs') for key, item in (d.get(kind) or {}).items()
              if key.startswith(building.id+'/')]
    decals = (d.get('finishes') or {}).get(building.id, {}).get('decals', ())
    points += [(('decals', i), item, 0) for i, item in enumerate(decals)]
    x0, z0, x1, z1 = room['rect']
    for key, item, half in points:
        x, y, z = item['position']
        if x0-.1 <= x <= x1+.1 and z0-.1 <= z <= z1+.1 and base-.1 <= y < base+2.9:
            yield _Thing(key, (x-half, y, z-half), (x+half, y+2*half, z+half))


def _groups(things):
    """Peças que andam juntas: caixas do mesmo armário e o que está pousado sobre outra peça."""
    parent = list(range(len(things)))

    def root(i):
        while parent[i] != i:
            i = parent[i]
        return i

    def together(a, b):
        if a.key[0] == b.key[0] == 'box':
            return all(a.low[k] <= b.high[k]+_GAP and b.low[k] <= a.high[k]+_GAP for k in range(3))
        return any(all(under.low[k] <= (top.low[k]+top.high[k])/2 <= under.high[k] for k in (0, 2))
                   and under.low[1]+.05 <= top.low[1] <= under.high[1]+.1 for top, under in ((a, b), (b, a)))

    for i, a in enumerate(things):
        for j in range(i):
            if together(a, things[j]):
                parent[root(i)] = root(j)
    result = {}
    for i, item in enumerate(things):
        result.setdefault(root(i), []).append(item)
    return result.values()


def _shifts(building, before, after, d):
    """Deslocamento (X, Z) de cada peça dos cômodos cujo retângulo mudou."""
    result = {}
    for name, room in before.items():
        if name not in after or after[name]['rect'] == room['rect']:
            continue
        for group in _groups(list(_things(building, name, room, d))):
            shift = [0., 0.]
            for side, (old, new) in enumerate(zip(room['rect'], after[name]['rect'])):
                if old == new:
                    continue
                axis, inward = side % 2, 1 if side < 2 else -1
                standing = [item for item in group if not item.flat]

                def nearest(items, line):
                    return min((item.low[2*axis]-line if side < 2 else line-item.high[2*axis]) for item in items)

                if standing and nearest(standing, old) <= _REACH:
                    shift[axis] += new-old
                elif (room_left := nearest(group, new)) < _CLEAR:
                    shift[axis] += inward*(_CLEAR-room_left)
            if any(shift):
                for item in group:
                    result.setdefault(item.key, tuple(map(float, shift)))
    return result
