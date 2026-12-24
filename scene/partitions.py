"""Autoria de paredes canônicas, paredes livres e membros portantes."""
from dataclasses import dataclass, field, replace

from architecture import _HEIGHT, _WALL_DEPTH
from structure import Invalid, RESISTANCE, bounds, intersects, number, vector


EPS = 1e-6
_GAPS = ('none', 'door', 'window', 'arch', 'open')
_PARTIAL = frozenset(_GAPS[1:4])
_AXES = {'north': (0, 1), 'east': (1, 1), 'south': (0, -1), 'west': (1, -1)}
_SIDES = {axes: side for side, axes in _AXES.items()}
_WALL_FIELDS = ('core', 'bearing', 'thickness', 'height')
_SECTION = .20
_MEMBER_FINISH = dict(wood='frame_walnut', concrete='limewash', metal='frame_recess')


@dataclass(frozen=True)
class Segment:
    path: str
    floor: int
    a: tuple
    b: tuple
    side: str
    rooms: tuple = ()
    settings: dict = field(default_factory=dict)
    aliases: tuple = ()
    stair: bool = False
    edited: bool = False
    detached: bool = False


def _mapping(data, field, owner):
    value = data.get(field, {})
    if not isinstance(value, dict):
        raise Invalid(owner, field, 'mapa de autoria inválido', 'Use um objeto indexado pelo caminho local')
    return value


def _floor(value, owner):
    if type(value) is not int or value < 0:
        raise Invalid(owner, 'floor', 'pavimento inválido', 'Use um inteiro a partir de zero')
    return value


def _core(value, owner):
    if not isinstance(value, str) or value not in RESISTANCE:
        raise Invalid(owner, 'core', 'núcleo inválido', 'Use wood, concrete ou metal')
    return value


def _flag(value, owner, field):
    if type(value) is not bool:
        raise Invalid(owner, field, 'opção inválida', 'Use true ou false')
    return value


def wall_core(settings, owner, bearing):
    return _core(settings.get('core', 'concrete' if bearing else 'wood'), owner)


def dimensions(settings, owner):
    thickness = number(settings.get('thickness', _WALL_DEPTH), owner, 'thickness')
    height = number(settings.get('height', _HEIGHT), owner, 'height')
    if thickness <= EPS:
        raise Invalid(owner, 'thickness', 'espessura nula', 'Use uma medida positiva em metros')
    if not EPS < height <= 3:
        raise Invalid(owner, 'height', 'altura fora do pavimento', 'Use altura positiva de até 3 m')
    return thickness, height


def _segment(a, b, owner, *, pillar=False):
    a, b = tuple(vector(a, owner, 'a', 2)), tuple(vector(b, owner, 'b', 2))
    axis = 0 if abs(a[0] - b[0]) > EPS else 1
    length = abs(a[axis] - b[axis])
    if pillar:
        if max(abs(a[i] - b[i]) for i in range(2)) <= EPS:
            return a, a
        raise Invalid(owner, 'b', 'pilar com duas posições', 'Use o mesmo ponto nas duas extremidades')
    if abs(a[1-axis] - b[1-axis]) > EPS or length <= EPS:
        raise Invalid(owner, 'b', 'segmento nulo ou não ortogonal', 'Use um trecho no eixo X ou Z')
    a, b = sorted((a, b), key=lambda p: p[axis])
    # O primeiro ponto fixa a linha exata.
    return (a, (b[0], a[1])) if axis == 0 else (a, (a[0], b[1]))


def _gap(value, owner):
    if value not in _GAPS:
        raise Invalid(owner, 'opening', 'vão inválido', 'Use none, door, window, arch ou open')
    return value


def minimum_gap_width(kind):
    # Folga para ombreiras e montante da janela; portas e arcos servem de passagem.
    return .15 if kind == 'window' else .65


def _properties(settings, owner):
    thickness, height = dimensions({f: settings.get(f) for f in ('thickness', 'height')}, owner)
    return dict(core=_core(settings.get('core'), owner), bearing=_flag(settings.get('bearing'), owner, 'bearing'),
                thickness=thickness, height=height)


def _next_path(building, entries, prefix):
    index = 1
    while f'{prefix}/{index}' in entries or f'{building.id}/{prefix}/{index}' in building.entities:
        index += 1
    return f'{prefix}/{index}'


def edit(data, building, action):
    """Edita a autoria local; o candidato da sessão recompila e valida o grafo."""
    op = action.get('op')
    owner = building.id
    if op in ('wall', 'pillar', 'beam'):
        floor = _floor(action.get('floor'), owner)
        a, b = _segment(action.get('a'), action.get('b'), owner, pillar=op == 'pillar')
        if op == 'wall':
            fields = 'walls'
            item = dict(floor=floor, a=list(a), b=list(b), **_properties(action, owner))
            prefix = 'wall/free'
        else:
            fields = 'members'
            item = dict(kind=op, floor=floor, a=list(a), b=list(b), core=_core(action.get('core'), owner))
            prefix = 'member'
        path = _next_path(building, _mapping(data, fields, owner), prefix)
        data.setdefault(fields, {})[path] = item
        return

    owner = action.get('id')
    entity = building.entities.get(owner) if isinstance(owner, str) else None
    if entity is None or entity.kind not in ('wall', 'passage', 'pillar', 'beam'):
        raise Invalid(building.id, 'id', 'parede ou membro ausente', 'Indique o ID completo de uma peça desta casa')
    path = owner[len(building.id)+1:]
    if entity.kind in ('pillar', 'beam'):
        if op == 'move':
            a, b = _segment(action.get('a'), action.get('b'), owner, pillar=entity.kind == 'pillar')
            data['members'][path] = dict(data['members'][path], a=list(a), b=list(b))
            return
        if op != 'remove':
            raise Invalid(owner, 'op', 'operação incompatível com o membro', 'Use move ou remove')
        del data['members'][path]
        if not data['members']:
            del data['members']
        return

    walls = _mapping(data, 'walls', owner)
    patch = walls.get(path, {}).copy()
    if op == 'remove':
        if path.startswith('wall/free/'):
            del walls[path]
            if not walls:
                del data['walls']
        else:
            data.setdefault('walls', {})[path] = {'removed': True}
        return
    if op == 'properties':
        patch.update(_properties(action, owner))
    elif op == 'opening':
        opening = _gap(action.get('opening'), owner)
        center = number(action.get('center'), owner, 'center')
        width = number(action.get('width'), owner, 'width')
        reverse = _flag(action.get('reverse'), owner, 'reverse')
        if opening in _PARTIAL and width < minimum_gap_width(opening):
            raise Invalid(owner, 'width', 'vão estreito', f'Use largura de pelo menos {minimum_gap_width(opening)} m')
        patch.update(opening=opening, center=center, width=width, reverse=reverse)
    elif op == 'move':
        a, b = _segment(action.get('a'), action.get('b'), owner)
        c = entity.components
        patch.update(a=list(a), b=list(b))
        if c['gapKind'] in _PARTIAL:
            patch['center'] = _transfer(c['gapCenter'], c['a'], c['b'], a, b)
    elif op == 'switch':
        patch['entrySwitchClearance'] = number(action.get('clearance'), owner, 'clearance')
    else:
        raise Invalid(owner, 'op', 'edição de parede desconhecida', 'Use move, properties, opening, switch ou remove')
    data.setdefault('walls', {})[path] = patch


def _transfer(value, old_a, old_b, a, b):
    old_axis = 0 if old_a[0] != old_b[0] else 1
    axis = 0 if a[0] != b[0] else 1
    t = (value - old_a[old_axis]) / (old_b[old_axis] - old_a[old_axis])
    return a[axis] + t * (b[axis] - a[axis])


def _turn(edges, key, room, point, step):
    """O que o acabamento do cômodo encontra na ponta de um trecho: canto (0), parede reta (1) ou quina (2)."""
    level, horizontal, line = key
    x0, z0, x1, z1 = room['rect']
    inward = .01 if (z0+z1 if horizontal else x0+x1) > 2*line else -.01

    def spans(horizontal, line, at):
        return [s for s in edges.get((level, horizontal, line), ()) if s[0] < at < s[1]]

    def is_open(found):
        return any(s[4].get(s[3], {}).get('open') for s in found)

    lo, hi = (x0, x1) if horizontal else (z0, z1)
    if not lo < point+step < hi and not is_open(spans(not horizontal, point, line+inward)):
        return 0
    ahead = spans(horizontal, line, point+step)
    return 1 if ahead and not is_open(ahead) else 2


def generated(edges, owner):
    # Só a face canônica dá identidade ao trecho: a autoria do vão pode vir da oposta.
    for (level, horizontal, line), spans in edges.items():
        cuts = sorted({x for lo, hi, *_ in spans for x in (lo, hi)})
        for lo, hi in zip(cuts, cuts[1:]):
            adjacent = [s for s in spans if s[0] <= lo and hi <= s[1]]
            if not adjacent:
                continue
            authors = []
            for _, _, name, side, room in adjacent:
                cfg = room.get(side, {})
                if room.get('panels'):
                    cfg = {'panels': True, **cfg}
                holes = cfg.keys() & _PARTIAL
                if holes and not any(lo <= cfg[k] < hi for k in holes):
                    continue
                if cfg:
                    authors.append((name, side, cfg))
            if len(authors) > 1:
                raise Invalid(owner, 'rooms', f'parede compartilhada declarada duas vezes: {authors}',
                              'Declare o trecho em apenas um dos cômodos')
            side, cfg = authors[0][1:] if authors else (adjacent[0][3], {})
            if any('trim' in s[4] for s in adjacent):
                # Lado interno e lado oposto; cada cômodo leva o próprio acabamento.
                key = level, horizontal, line
                faced = {s[3] == side: (s[4]['trim'], (_turn(edges, key, s[4], lo, -.01), _turn(edges, key, s[4], hi, .01)))
                         for s in adjacent if 'trim' in s[4]}
                cfg = {**cfg, 'trims': (faced.get(True), faced.get(False))}
            faces = sorted((s[3], s[4]['id']) for s in adjacent)
            canonical, room = faces[0]
            path = f'wall/{room}/{canonical}'
            aliases = ()
            if len(faces) == 2:
                path += '/' + faces[1][1]
                aliases = tuple(f"wall/{r['id']}/{direction}" for start, end, _, direction, r in adjacent
                                if (start, end) == (lo, hi))
            elif lo != adjacent[0][0]:
                neighbor = next(s[4]['id'] for s in spans if s[1] == lo)
                path += f'/after-{neighbor}'
            a, b = ((lo, line), (hi, line)) if horizontal else ((line, lo), (line, hi))
            yield Segment(path, round(level / 3), a, b, side,
                          tuple(f'{owner}/room/{r}' for _, r in faces), cfg, aliases)


def stair_walls(stairs):
    if stairs is None:
        return
    left, right, first, last = stairs
    settings = dict(material='sage', core='wood', bearing=False)
    yield Segment('stairs/top', 1, (left, first-.05), (right, first-.05), 'north', settings=settings, stair=True)
    yield Segment('stairs/back', 0, (left, last-.05), (right, last-.05), 'north', settings=settings, stair=True)
    yield Segment('stairs/side', 0, (left-.05, first), (left-.05, last), 'west', settings=settings, stair=True)


def _patch_wall(segment, patch, owner):
    cfg = segment.settings.copy()
    a, b = segment.a, segment.b
    detached = segment.detached
    if patch.keys() & {'a', 'b'}:
        a, b = _segment(patch.get('a'), patch.get('b'), owner)
        detached |= (a, b) != (segment.a, segment.b)
        if detached and (a, b) != (segment.a, segment.b):
            cfg.setdefault('bearing', len(segment.rooms) == 1)
            cfg.setdefault('material', 'limewash' if _AXES[segment.side][0] == 0 else 'sage')
            for field in cfg.keys() & (_PARTIAL | {'switch', 'outlet'}):
                cfg[field] = _transfer(cfg[field], segment.a, segment.b, a, b)
    for field in _WALL_FIELDS:
        if field in patch:
            cfg[field] = patch[field]
    if 'opening' in patch:
        opening = _gap(patch['opening'], owner)
        for field in (*_PARTIAL, 'open'):
            cfg.pop(field, None)
        if opening == 'open':
            cfg['open'] = True
        elif opening in _PARTIAL:
            cfg[opening] = number(patch.get('center'), owner, 'center')
    for field in ('width', 'reverse', 'entrySwitchClearance'):
        if field in patch:
            cfg[field] = patch[field]
    if 'opening' not in patch and 'center' in patch:
        for field in cfg.keys() & _PARTIAL:
            cfg[field] = number(patch['center'], owner, 'center')
    side = _SIDES[(0 if a[0] != b[0] else 1, _AXES[segment.side][1])]
    return replace(segment, a=a, b=b, side=side, settings=cfg, edited=bool(patch), detached=detached)


def walls(data, building, edges, stairs):
    entries = _mapping(data, 'walls', building.id)
    for path, patch in entries.items():
        if not isinstance(path, str) or not isinstance(patch, dict):
            raise Invalid(building.id, 'walls', 'sobrescrita inválida', 'Use um caminho local e um objeto')
    segments = [*generated(edges, building.id), *stair_walls(stairs)]
    canonical = {s.path for s in segments}
    used = set()
    lines = {}

    def unique(segment):
        a, b = segment.a, segment.b
        axis = 0 if a[0] != b[0] else 1
        key = (segment.floor, axis)
        for other in lines.setdefault(key, []):
            if (abs(a[1-axis] - other.a[1-axis]) <= EPS and
                    min(b[axis], other.b[axis]) - max(a[axis], other.a[axis]) > EPS):
                raise Invalid(f'{building.id}/{segment.path}', 'a,b', f'trecho duplicado com {other.path}',
                              'Reutilize a parede existente ou termine no encontro dos eixos')
        lines[key].append(segment)
        return segment

    for s in segments:
        owner = f'{building.id}/{s.path}'
        patch = {}
        own = entries.get(s.path, {})
        for alias in s.aliases:
            if alias not in canonical and alias in entries:
                conflict = [f for f in patch.keys() & entries[alias].keys() - own.keys()
                            if patch[f] != entries[alias][f]]
                if conflict or (patch and bool(patch.get('removed')) != bool(entries[alias].get('removed'))):
                    raise Invalid(owner, 'walls', 'edições incompatíveis nas duas faces',
                                  'Resolva as propriedades das paredes antes de unir os cômodos')
                patch.update(entries[alias])
                used.add(alias)
        patch.update(own)
        used.add(s.path)
        if _flag(patch.get('removed', False), owner, 'removed'):
            continue
        yield unique(_patch_wall(s, patch, owner) if patch else s)

    for path, spec in entries.items():
        if path in used:
            continue
        owner = f'{building.id}/{path}'
        if not path.startswith('wall/free/') or '/' in path[len('wall/free/'):]:
            raise Invalid(owner, 'walls', 'trecho original não encontrado',
                          'Resolva a edição da parede antes de subdividir ou retirar a borda')
        floor = _floor(spec.get('floor'), owner)
        a, b = _segment(spec.get('a'), spec.get('b'), owner)
        axis = 0 if a[0] != b[0] else 1
        part = Segment(path, floor, a, b, _SIDES[axis, 1], settings=_properties(spec, owner), detached=True)
        yield unique(_patch_wall(part, spec, owner))


def wall_components(segment, *, bearing, thickness, height, gap_kind='none',
                    center=0., width=0., reverse=False, exterior=False):
    return dict(floor=segment.floor, a=list(segment.a), b=list(segment.b), bearing=bearing,
                thickness=thickness, height=height, gapKind=gap_kind, gapCenter=center,
                gapWidth=width, reverse=reverse, exterior=exterior)


def contacts(parts, boxes, y, axis_end):
    """Apoios com área de contato e altura compatíveis com a face do núcleo."""
    areas = [a for a in map(bounds, boxes) if abs(a[1][axis_end] - y) <= EPS]
    return [part for part in parts if any(
        abs(solid[1][1-axis_end] - y) <= EPS and any(intersects(solid, a, (0, 2)) for a in areas)
        for solid in map(bounds, part.boxes))]


def ceiling_support(part, ceilings, y):
    # Uma parede mais alta pode estar embutida no teto; ela ainda o sustenta.
    surface = y + _HEIGHT
    cores = [a for a in (bounds(b) for b in part.boxes if part.kind != 'wall' or b.get('wallCore'))
             if a[1][0] < surface-EPS and a[1][1] >= surface-EPS]
    for ceiling in ceilings:
        if any(abs(a[1][0]-surface) <= EPS and any(intersects(a, b, (0, 2)) for b in cores)
               for a in map(bounds, ceiling.boxes)):
            ceiling.components['supports'].append(part.id)


def members(data, plan, floors, ceilings):
    building = plan.building
    entries = _mapping(data, 'members', building.id)
    bearing = [p for p in building.entities.values() if p.kind == 'wall' and p.components['bearing']]
    beams = {}
    pillars = set()
    for path, spec in entries.items():
        owner = f'{building.id}/{path}'
        if not isinstance(path, str) or len(path.split('/')) != 2 or not path.startswith('member/') or not isinstance(spec, dict):
            raise Invalid(owner, 'members', 'membro inválido', 'Use um objeto por caminho member/<id>')
        kind = spec.get('kind')
        if kind not in ('pillar', 'beam'):
            raise Invalid(owner, 'kind', 'membro desconhecido', 'Use pillar ou beam')
        floor = _floor(spec.get('floor'), owner)
        a, b = _segment(spec.get('a'), spec.get('b'), owner, pillar=kind == 'pillar')
        core = _core(spec.get('core'), owner)
        if kind == 'beam':
            if (floor, a, b) in beams:
                raise Invalid(owner, 'a,b', 'viga duplicada', 'Use a peça existente ou outras extremidades')
            beams[floor, a, b] = (path, core)
            continue
        if (floor, a) in pillars:
            raise Invalid(owner, 'a', 'pilar duplicado', 'Use a peça existente ou outro ponto')
        pillars.add((floor, a))
        y = floor * 3
        box = dict(center=[a[0], y + _HEIGHT/2, a[1]], size=[_SECTION, _HEIGHT, _SECTION],
                   material=_MEMBER_FINISH[core], solid=True)
        slabs = contacts(floors, [box], y, 0)
        supports = [p.id for p in slabs] or ([f'{building.id}/foundation'] if floor == 0 else [])
        plan.boxes.append(box)
        pid = building.part(path, kind, [p.rooms[0] for p in slabs], [box], supports, core,
                            floor=floor, a=list(a), b=list(b))
        pillar = building.entities[pid]
        bearing.append(pillar)
        ceiling_support(pillar, ceilings, y)

    for (floor, a, b), (path, core) in beams.items():
        axis = 0 if a[0] != b[0] else 1
        y = floor * 3
        bottom = y + _HEIGHT - _SECTION
        supports = {}
        for end in (a, b):
            seat = [(end[0] - _SECTION/2, end[0] + _SECTION/2), (bottom, bottom),
                    (end[1] - _SECTION/2, end[1] + _SECTION/2)]
            low, high = seat[2*axis]
            seat[2*axis] = (max(low, a[axis]), min(high, b[axis]))
            candidates = [part for part in bearing if part.components.get('floor') == floor and any(
                solid[1][0] < bottom-EPS and solid[1][1] >= bottom-EPS and intersects(solid, seat, (0, 2))
                for solid in (bounds(box) for box in part.boxes if part.kind == 'pillar' or box.get('wallCore')))]
            if not candidates:
                raise Invalid(f'{building.id}/{path}', 'supports', f'extremidade sem apoio em {end}',
                              'Encoste ambas as extremidades em um pilar ou parede portante')
            supports.update((part.id, part) for part in candidates)
        size = [_SECTION, _SECTION, _SECTION]
        size[2*axis] = b[axis] - a[axis]
        box = dict(center=[(a[0]+b[0])/2, bottom+_SECTION/2, (a[1]+b[1])/2], size=size,
                   material=_MEMBER_FINISH[core], solid=True)
        plan.boxes.append(box)
        rooms = tuple(dict.fromkeys(room for part in supports.values() for room in part.rooms))
        bid = building.part(path, 'beam', rooms, [box], supports, core,
                            floor=floor, a=list(a), b=list(b))
        ceiling_support(building.entities[bid], ceilings, y)
