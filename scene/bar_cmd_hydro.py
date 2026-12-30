"""Comandos `water` do BAR CLI e a curva por pontos de controle usada nos traçados de autoria.

Metros em XZ globais e cotas em Y. As mudanças devolvem {steps: [propostas de change]} com as operações
water-set e water-remove e nunca gravam; quem valida o contorno, o curso e os acessos é o próprio terreno.
"""
from itertools import pairwise
from math import ceil, cos, hypot, inf, isfinite, pi, sin, sqrt

import bar_cmd_query as query
import bar_cmd_space as space
import neighborhood
import pcg_space
import polygons
import terrain_infra
import terrain_ops
from structure import Invalid, key

OWNER = 'water'
WATER = ('river', 'lake')
SEGMENTS, SEGMENTS_MAX = 4, 64
SHORE_MIN, SHORE_MAX = 16, 64  # Vértices do contorno circular.
RIVER = dict(width=4, depth=1, blend=2)
LAKE = dict(width=1, depth=1.5, blend=2)
DROP, DROP_MAX = .001, 1
TOLERANCE = .01  # Desnível, em metros, que não vira alerta.
_PATH = '--relative REGIÃO|ID|X,Z desloca o traçado'
_REDRAW = 'Repetir o ID de uma água redesenha-a por inteiro'
COMMANDS = {
    'water lake': 'Delimitar um lago de nível constante, com as restrições e avisos de water river: --id NOME; --at X,Z com --radius m, ou --path [[X,Z],...] (m, '
                  f'ao menos 3 vértices, sem cruzamento; fecha sozinho); {_PATH}; --level m (padrão: o ponto mais baixo '
                  f'do relevo em volta); --depth m (> 0, padrão {LAKE["depth"]}); --blend m de margem '
                  f'(>= 0, padrão {LAKE["blend"]}); --width m de faixa reservada na borda, sem efeito no relevo '
                  f'(> 0, padrão {LAKE["width"]}). {_REDRAW}',
    'water river': 'Traçar um rio da nascente à foz, respeitando áreas proibidas e de declive e avisando das vias cruzadas: --id NOME; --path [[X,Z],...] (m, ao menos 2 pontos); '
                   f'{_PATH}; --spline true, ou 2 a {SEGMENTS_MAX} trechos por vão (true = {SEGMENTS}), curva o traçado; '
                   '--levels Y,Y,... (m, uma cota decrescente por ponto de --path) ou, sem elas, cotas tiradas do '
                   f'relevo com --drop m por metro de percurso (> 0 a {DROP_MAX}, padrão {DROP}) de queda mínima; '
                   f'--width m (> 0, padrão {RIVER["width"]}); --depth m (> 0, padrão {RIVER["depth"]}); '
                   f'--blend m de margem de cada lado (>= 0, padrão {RIVER["blend"]}). {_REDRAW}',
    'water remove': 'Remover um rio ou lago e devolver o relevo anterior: --id NOME',
    'water info': 'Medir nível da água, leito e margens (m) em cada ponto de rios e lagos, com alertas: --id NOME; '
                  'sem --id, todos',
}
_SHAPE = {'id', 'path', 'relative', 'width', 'depth', 'blend'}
_OPTIONS = {
    'water lake': _SHAPE | {'at', 'radius', 'level'},
    'water river': _SHAPE | {'spline', 'levels', 'drop'},
    'water remove': {'id'},
    'water info': {'id'},
}


def execute(doc, name, p):
    if name not in COMMANDS:
        raise ValueError(f'comando desconhecido: {name}')
    extra = sorted(p.keys() - _OPTIONS[name] - space._SHARED)
    if extra:
        raise ValueError(f'{name}: opções desconhecidas: {", ".join("--" + item.replace("_", "-") for item in extra)}')
    return _HANDLERS[name](doc, p)


def spline(path, segments=SEGMENTS):
    """Curva Catmull-Rom centrípeta por todos os pontos de `path`, com `segments` trechos em cada vão.

    Devolve [[x, z], ...] com segments*(len(path)-1)+1 pontos; o ponto de controle k fica no índice k*segments."""
    if type(segments) is not int or not 1 <= segments <= SEGMENTS_MAX:
        raise ValueError(f'a curva aceita de 1 a {SEGMENTS_MAX} trechos por vão')
    points = _points(path, 2)
    # Os extremos são prolongados pelo reflexo do vizinho para que a curva comece e termine neles.
    (ax, az), (bx, bz) = points[:2]
    (cx, cz), (dx, dz) = points[-2:]
    ring = [[2*ax-bx, 2*az-bz], *points, [2*dx-cx, 2*dz-cz]]
    knots = [sqrt(hypot(q[0]-p[0], q[1]-p[1])) for p, q in pairwise(ring)]
    out = []
    for i, (before, span, after) in enumerate(zip(knots, knots[1:], knots[2:])):
        p0, p1, p2, p3 = ring[i:i+4]
        enter = [span*((b-a)/before - (c-a)/(before+span)) + c-b for a, b, c in zip(p0, p1, p2)]
        leave = [c-b + span*((d-c)/after - (d-b)/(span+after)) for b, c, d in zip(p1, p2, p3)]
        for k in range(segments):
            t = k/segments
            s = 1-t
            out.append([(1+2*t)*s*s*b + t*s*s*m + t*t*(3-2*t)*c - t*t*s*n
                        for b, c, m, n in zip(p1, p2, enter, leave)])
    out.append(points[-1])
    return out


# Leitura de opções

def _points(value, least):
    if not isinstance(value, (list, tuple)) or len(value) < least:
        raise ValueError(f'--path deve ser uma lista [[X,Z],...] com ao menos {least} pontos')
    points = [list(space._numbers(item, 2, 'path', '[[X,Z],...]')) for item in value]
    for i, (a, b) in enumerate(pairwise(points)):
        if a == b:
            raise ValueError(f'--path: os pontos {i} e {i+1} coincidem; remova o repetido')
    return points


def _path(doc, p, least):
    if 'path' not in p:
        raise ValueError('informe --path [[X,Z],...]')
    points = _points(p['path'], least)
    if 'relative' not in p:
        return points
    dx, dz = space.point(doc, dict(at=[0, 0], relative=p['relative']))
    return [[x+dx, z+dz] for x, z in points]


def _measure(p, field, default=None, *, zero=False, high=inf):
    """Medida positiva de uma opção; com `zero`, aceita também zero."""
    if field not in p and default is None:
        raise ValueError(f'informe --{field}')
    value = p.get(field, default)
    if type(value) not in (int, float) or not isfinite(value) or value > high or not (value >= 0 if zero else value > 0):
        limit = '' if high == inf else f' e no máximo {high}'
        raise ValueError(f'--{field} deve ser um número {"a partir de" if zero else "maior que"} zero{limit}')
    return value


def _id(p):
    return key(space._text(p.get('id'), 'id'), OWNER)


def _segments(value):
    if value is False:
        return 1
    if value is True:
        return SEGMENTS
    if type(value) is not int or not 2 <= value <= SEGMENTS_MAX:
        raise ValueError(f'--spline deve ser true, false ou um inteiro de 2 a {SEGMENTS_MAX}')
    return value


# Medição

def _stations(ident, spec, spacing):
    """Onde medir em cada ponto do traçado: [(leito, [margens])], fora da transição e das células que ela toca."""
    path, lake = spec['path'], spec['kind'] == 'lake'
    # Uma diagonal de célula de folga: a altura interpolada não mistura leito e margem.
    cell = spacing*sqrt(2)
    units = []
    for (ax, az), (bx, bz) in pairwise(path):
        length = hypot(bx-ax, bz-az)
        units.append(((bx-ax)/length, (bz-az)/length))
    first, last = (units[-1], units[0]) if lake else (units[0], units[-1])
    reach = spec['blend'] + cell + (0 if lake else spec['width']/2)
    # A normal à esquerda do percurso aponta para fora quando a área é positiva.
    outward = 1 if not lake or polygons.area(path) > 0 else -1
    out = []
    for i, ((x, z), (ux, uz), (vx, vz)) in enumerate(zip(path, [first, *units], [*units, last])):
        tx, tz = ux+vx, uz+vz
        length = hypot(tx, tz)
        if length < 1e-9:
            raise Invalid(ident, 'path', f'volta de 180 graus no ponto {i}', 'Afaste os pontos para abrir a curva')
        nx, nz = -tz/length*outward, tx/length*outward
        margin = (x+nx*reach, z+nz*reach)
        if lake:
            out.append(((x-nx*cell, z-nz*cell), [margin]))
        else:
            out.append(((x, z), [margin, (x-nx*reach, z-nz*reach)]))
    return out


def _heights(world, points):
    return {place: None if surface is None else float(surface.height)
            for place, surface in terrain_ops.sample_many(world, points).items()}


def _ground(world, ident, spec):
    """Relevo sem a própria água em cada ponto: [(no traçado, o mais baixo entre ele e as margens)]."""
    infra = {name: item for name, item in world.get('infrastructure', {}).items() if name != ident}
    stations = _stations(ident, spec, float(world['grid']['spacing']))
    path = [tuple(place) for place in spec['path']]
    heights = _heights({**world, 'infrastructure': infra},
                       [*path, *(margin for _, margins in stations for margin in margins)])
    out = []
    for i, (place, (_, margins)) in enumerate(zip(path, stations)):
        if heights[place] is None:
            raise Invalid(ident, 'path', f'ponto {i} fica fora da grade', 'Use pontos dentro dos limites da grade')
        out.append((heights[place], min(heights[at] for at in (place, *margins) if heights[at] is not None)))
    return out


# Comandos

def _lake(doc, p):
    world, ident = space._world(doc), _id(p)
    if 'path' in p:
        if 'at' in p or 'radius' in p:
            raise ValueError('informe --path, ou --at com --radius, não os dois')
        path = _path(doc, p, 3)
        if path[0] != path[-1]:
            path.append(list(path[0]))
    else:
        (x, z), radius = space.point(doc, p), _measure(p, 'radius')
        count = min(max(ceil(pi*radius/world['grid']['spacing']), SHORE_MIN), SHORE_MAX)
        path = [[x+radius*cos(2*pi*k/count), z+radius*sin(2*pi*k/count)] for k in range(count)]
        path.append(list(path[0]))
    spec = dict(kind='lake', path=path, levels=[], width=_measure(p, 'width', LAKE['width']),
                blend=_measure(p, 'blend', LAKE['blend'], zero=True), depth=_measure(p, 'depth', LAKE['depth']))
    if 'level' in p:
        level = space._numbers([p['level']], 1, 'level', 'Y')[0]
    else:
        level = min(low for _, low in _ground(world, ident, spec))
    spec['levels'] = [level]*len(path)
    return _set(doc, world, ident, spec)


def _river(doc, p):
    world, ident = space._world(doc), _id(p)
    control, segments = _path(doc, p, 2), _segments(p.get('spline', False))
    spec = dict(kind='river', path=spline(control, segments), levels=[], width=_measure(p, 'width', RIVER['width']),
                blend=_measure(p, 'blend', RIVER['blend'], zero=True), depth=_measure(p, 'depth', RIVER['depth']))
    if 'levels' in p:
        if 'drop' in p:
            raise ValueError('informe --levels ou --drop, não os dois')
        levels = space._numbers(p['levels'], len(control), 'levels', f'{len(control)} cotas Y,Y,... uma por ponto de --path')
        spec['levels'] = [a+(b-a)*k/segments for a, b in pairwise(levels) for k in range(segments)] + [levels[-1]]
        _stations(ident, spec, world['grid']['spacing'])  # Recusa já aqui a volta que não gera margens no preparo.
        return _set(doc, world, ident, spec)
    drop = _measure(p, 'drop', DROP, high=DROP_MAX)
    ground = _ground(world, ident, spec)
    levels = [ground[0][1]]
    for ((ax, az), (bx, bz)), (_, low) in zip(pairwise(spec['path']), ground[1:]):
        # A água nunca sobe: um trecho de relevo mais alto é cortado pelo leito.
        levels.append(min(low, levels[-1]-drop*hypot(bx-ax, bz-az)))
    spec['levels'] = levels
    return _set(doc, world, ident, spec, cut=max(height-level for (height, _), level in zip(ground, levels)))


def _allowed(doc, world, candidate, ident, spec):
    """As regras de área das vias e construções: proibida recusa o toque; a água não pode criar declive acima do limite."""
    rules = space.spatial(doc).get('constraints', {})
    if not rules:
        return
    shape = query._water(ident, spec)
    for name, rule in sorted(rules.items()):
        if rule.get('forbidden'):
            if query._touches(shape, query._grown(rule['rect'], rule.get('clearance', 0))):
                raise ValueError(f'{ident}: a água ou a margem entra na área proibida {name}, {rule["rect"]}; '
                                 'desvie o traçado')
            continue
        if 'slope_max' not in rule or not query._touches(shape, rule['rect']):
            continue
        area = rule['rect']
        for limits in (shape.row['rect'], space._extent(world['grid'])):
            area = [max(area[0], limits[0]), max(area[1], limits[1]), min(area[2], limits[2]), min(area[3], limits[3])]
        limit = rule['slope_max']
        if (area[0] < area[2] and area[1] < area[3] and query._Relief(world, area).allows(area, limit)
                and not query._Relief(candidate, area).allows(area, limit)):
            raise ValueError(f'{ident}: o leito e as margens criam declive acima de {limit:g} graus na área {name}; '
                             'aumente --blend, reduza --depth ou desvie o traçado')


def _set(doc, world, ident, spec, **extra):
    old = world.get('infrastructure', {}).get(ident)
    candidate = {**world, 'infrastructure': {**world.get('infrastructure', {}), ident: spec}}
    terrain_infra.validate(candidate)  # Antes de medir: o relevo só se compõe com o traçado válido.
    _allowed(doc, world, candidate, ident, spec)
    levels = spec['levels']
    water = dict(id=ident, kind=spec['kind'], replaces=old and old['kind'], points=len(levels), start=levels[0],
                 end=levels[-1], **extra)
    warnings = terrain_ops.water_crossings(candidate, neighborhood.Outdoors(doc), waters={ident})
    return dict(water=water, warnings=warnings, steps=[dict(world=dict(op='water-set', id=ident, spec=spec))])


def _remove(doc, p):
    space._world(doc)
    return dict(steps=[dict(world=dict(op='water-remove', id=_id(p)))])


def _info(doc, p):
    world = space._world(doc)
    found = {ident: spec for ident, spec in sorted(world.get('infrastructure', {}).items()) if spec['kind'] in WATER}
    if 'id' in p:
        ident = _id(p)
        if ident not in found:
            raise ValueError(f'água não encontrada: {ident}; consulte ./bar water info')
        found = {ident: found[ident]}
    return dict(water=[_measured(world, ident, spec) for ident, spec in found.items()])


def _measured(world, ident, spec):
    path, lake = spec['path'], spec['kind'] == 'lake'
    stations = _stations(ident, spec, float(world['grid']['spacing']))
    if lake:
        stations.pop()  # O último ponto repete o primeiro.
        # Num canto estreito o recuo pode sair do lago; ali não há leito a medir.
        stations = [(bed if pcg_space._inside(path, *bed) else None, margins) for bed, margins in stations]
    heights = _heights(world, [at for bed, margins in stations for at in (bed, *margins) if at is not None])
    points, warnings = [], []
    for i, ((x, z), level, (bed, margins)) in enumerate(zip(path, spec['levels'], stations)):
        floor, banks = heights.get(bed), [heights[at] for at in margins]
        points.append(dict(position=[x, level, z], bed=floor, depth=None if floor is None else level-floor, margins=banks))
        if floor is not None and floor > level-TOLERANCE:
            warnings.append(f'ponto {i}: leito na altura da água ou acima dela')
        low = min((bank for bank in banks if bank is not None), default=None)
        if low is None:
            warnings.append(f'ponto {i}: margem fora da grade')
        elif low < level-TOLERANCE:
            warnings.append(f'ponto {i}: terreno em volta {level-low:.2f} m abaixo da água')
    result = dict(id=ident, kind=spec['kind'], width=spec['width'], blend=spec['blend'], depth=spec['depth'],
                  start=spec['levels'][0], end=spec['levels'][-1])
    if lake:
        result['area'] = abs(polygons.area(path))
        if all(point['bed'] is None for point in points):
            warnings.append('lago estreito demais para medir o leito nesta grade')
    else:
        result['length'] = sum(hypot(bx-ax, bz-az) for (ax, az), (bx, bz) in pairwise(path))
    return result | dict(points=points, warnings=warnings)


_HANDLERS = {
    'water lake': _lake,
    'water river': _river,
    'water remove': _remove,
    'water info': _info,
}
