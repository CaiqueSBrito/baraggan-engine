"""Comandos `road` do BAR CLI: ruas, estradas, calçadas, cruzamentos e o perfil de altura de cada via.

Metros em XZ globais e cotas em Y. As mudanças devolvem {steps: [propostas de change]} e nunca gravam. O traçado e
os ajustes passam pelas operações do bairro; o relevo sob a via, por profile-set. As duas partes vão na mesma
proposta porque um perfil só vale para a planta exata da via. O bairro é simulado antes para conhecer o ID da via
nova e a linha já curvada, de onde o perfil tira os pontos.
"""
from itertools import combinations, pairwise
from math import atan, atan2, degrees, hypot, inf, radians, tan
from typing import NamedTuple

import numpy as np

import bar_cmd_hydro as hydro
import bar_cmd_organize as organize
import bar_cmd_query as query
import bar_cmd_space as space
import change
import neighborhood
import polygons
import streets
import studio
import terrain
import terrain_access
import terrain_infra
import terrain_ops
import terrain_profile

KIND = 'residencial'
MODES = ('auto', 'follow', 'grade', 'none')
BLEND, MAX_SLOPE, STEEPEST = 2, 12, 45  # Os padrões são os de terrain_access.defaults.
POINTS = 32  # Limite de pontos do traçado em streets.validate.
STATION, NEAR = 20., 2.  # Maior vão entre os pontos de cota acrescentados e o menor entre dois deles, em metros.
GAP = .1  # Folga, em metros, entre a ponta da via e a construção que ela atende.
SLACK = .98  # Parte do declive usada na rampa automática; o resto absorve o acerto fino nos cruzamentos.
EXACT = 1e-7  # Diferença de cota, em metros, tratada como nenhuma.

_RANGES = '; '.join(f'--{name} {low:g} a {high:g}' for name, (low, high) in streets.RANGES.items())
_LOOK = (f'--kind {"|".join(streets.KINDS)}; --name TEXTO; --floor {"|".join(streets.FLOORS)}; {_RANGES}; '
         f'--color R,G,B em lista JSON de 0 a 1; {", ".join("--"+name for name in streets.TOGGLES)} true|false; null volta ao '
         'padrão do tipo. width é a pista e sidewalk, a calçada de cada lado; medidas em m, holes e patches por 100 m')
_PROFILE = (f'--mode {"|".join(MODES)}: follow segue o relevo, grade usa cotas próprias, auto prefere follow e passa a grade '
            'se o declive ou um cruzamento pedir, none dispensa ou remove o perfil; --levels Y,Y,... (m, uma cota por '
            f'ponto do traçado, implica grade); --blend m de transição (>= 0, padrão {BLEND}); '
            f'--max-slope graus (> 0 a {STEEPEST}, padrão {MAX_SLOPE})')
_PATH = f'--path [[X,Z],...] (m, 2 a {POINTS} pontos, até {streets._LONGEST:g} m); --relative REGIÃO|ID|X,Z desloca o traçado'
_FRESH = ('Com mundo, a via nova recebe perfil auto; em grade sem --levels, o traçado ganha pontos de cota. '
          'O ID criado volta em road.id')
COMMANDS = {
    'road connect': 'Ligar dois lugares com uma via nova: --from e --to, cada um ID ou X,Z (m); a ponta encosta no eixo '
                    'de uma rua, diante do portão de uma casa ou na borda de outro elemento; --via [[X,Z],...] pontos '
                    f'intermediários; --relative REGIÃO|ID|X,Z vale para os pares. Aceita os ajustes e o perfil de road '
                    f'street. {_FRESH}',
    'road street': f'Traçar uma via com {_PATH}, ou ajustar a existente com --id ID, sem --path. Ajustes: {_LOOK} '
                   f'(tipo padrão {KIND}). Perfil: {_PROFILE}. {_FRESH}',
    'road path': f'Trocar o traçado de uma via e refazer o perfil que ela tiver: --id ID; {_PATH}. Perfil: {_PROFILE}',
    'road spline': f'Traçar uma via por curva, ou redesenhar a de --id: {_PATH}; --segments 1 a {hydro.SEGMENTS_MAX} trechos '
                   f'por vão (padrão {hydro.SEGMENTS}, ou menos para caber em {POINTS} pontos no total); --levels tem uma '
                   f'cota por ponto de --path. Aceita os ajustes e o perfil de road street. {_FRESH}',
    'road profile': 'Consultar cotas, declive e cruzamentos dos perfis: --ids ID,ID (sem --ids, todas as vias). Com ao '
                    f'menos uma opção de perfil, muda as vias de --ids em conjunto: {_PROFILE}. --levels só com um ID. '
                    'No cruzamento os eixos precisam da mesma cota; via sem perfil vale cota 0',
    'road intersection': 'Consultar encontros de vias com ponto, cotas e esquina: --ids ID,ID (sem --ids, todos). Para '
                         'mudar, --ids com ao menos duas vias que se encontram e --corner 0 a '
                         f'{streets.RANGES["corner"][1]} (m) ou --crossings true|false, que valem para a via inteira, ou '
                         '--level m, que leva os perfis à mesma cota em grade; --at X,Z escolhe o cruzamento quando há '
                         f'mais de um; --relative REGIÃO|ID|X,Z; --blend m; --max-slope graus (> 0 a {STEEPEST})',
}
_FIELDS = set(streets.FIELDS)-{'path'}
_TERMS = {'mode', 'levels', 'blend', 'max_slope'}
_OPTIONS = {
    'road connect': {'from', 'to', 'via', 'relative'} | _FIELDS | _TERMS,
    'road street': {'id', 'path', 'relative'} | _FIELDS | _TERMS,
    'road path': {'id', 'path', 'relative'} | _TERMS,
    'road spline': {'id', 'path', 'relative', 'segments'} | _FIELDS | _TERMS,
    'road profile': {'ids'} | _TERMS,
    'road intersection': {'ids', 'corner', 'crossings', 'level', 'at', 'relative', 'blend', 'max_slope'},
}


class _Draft(NamedTuple):
    """Bairro simulado com a via criada ou alterada."""
    ident: str
    actions: list  # Vazia quando a planta fica igual.
    doc: object
    outdoors: object

    @property
    def road(self):
        return self.outdoors.plan.by_id[self.ident]


class _Terms(NamedTuple):
    mode: str
    blend: float
    slope: float


class _Meeting(NamedTuple):
    """Encontro no trecho `i` do eixo, na fração `t`, com a cota que a outra via tem ali."""
    other: str
    i: int
    t: float
    level: float
    at: tuple


class _Fit(NamedTuple):
    """Perfil calculado, seu eixo com cotas e os cruzamentos considerados."""
    spec: dict | None
    points: list
    heights: list
    meetings: list


def execute(doc, name, p):
    if name not in COMMANDS:
        raise ValueError(f'comando desconhecido: {name}')
    extra = sorted(p.keys() - _OPTIONS[name] - space._SHARED)
    if extra:
        raise ValueError(f'{name}: opções desconhecidas: {", ".join("--" + item.replace("_", "-") for item in extra)}')
    space._district(doc)
    return _HANDLERS[name](doc, p)


# Leitura de opções

def _roads(doc):
    return neighborhood.Outdoors(doc).plan.by_id


def _known(roads, ids):
    missing = [ident for ident in ids if ident not in roads]
    if missing:
        raise ValueError(f'vias não encontradas: {", ".join(missing)}; consulte ./bar road profile')
    return ids


def _unlocked(doc, ids):
    """Recusa mudar uma via protegida."""
    protected = space.spatial(doc).get('protected', {})
    held = [ident for ident in ids if protected.get(ident)]
    if held:
        raise ValueError(f'vias protegidas: {", ".join(held)}; use ./bar unprotect selected --ids {",".join(held)}')


def _target(doc, p):
    ident = space._text(p.get('id'), 'id')
    _known(_roads(doc), [ident])
    _unlocked(doc, [ident])
    return ident


def _fields(p):
    fields = {name: p[name] for name in streets.FIELDS if name in p and name != 'path'}
    for name in ('kind', 'floor'):
        if not isinstance(fields.get(name), (str, type(None))):
            raise ValueError(f'--{name} deve ser um texto')
    if fields.get('name') is not None and fields['name'] != '':
        fields['name'] = space._text(fields['name'], 'name')
    return fields


def _profile_of(world, ident):
    spec = (world or {}).get('infrastructure', {}).get(ident)
    return spec if spec is not None and spec['kind'] == 'road' else None


def _terms(p, old, absent):
    """Opções de perfil completadas pelo perfil atual; `absent` é o modo de quem não tem perfil."""
    mode = p.get('mode', 'grade' if 'levels' in p else old['mode'] if old else absent)
    if mode not in MODES:
        raise ValueError(f'--mode deve ser {", ".join(MODES)}')
    if 'levels' in p and mode != 'grade':
        raise ValueError('--levels só vale com --mode grade')
    if mode == 'none' and p.keys() & {'blend', 'max_slope'}:
        raise ValueError('--blend e --max-slope dependem de um perfil: use --mode auto, follow ou grade')
    blend = query._number(p, 'blend', old['blend'] if old else BLEND, 0, inf, 'metros')
    slope = query._number(p, 'max_slope', old['maxSlope'] if old else MAX_SLOPE, 0, STEEPEST, 'graus')
    if slope == 0:
        raise ValueError('--max-slope deve ser maior que zero')
    return _Terms(mode, blend, slope)


# Planta

def _simulate(doc, ident, path, fields):
    """Aplica as operações do bairro sem gravar; `ident` None cria a via com o próximo ID livre."""
    content = studio.contents(doc.data)
    actions = []
    if ident is not None:
        if fields:
            actions.append(dict(op='fields', id=ident, fields=fields))
        if path is not None:
            actions.append(dict(op='path', id=ident, path=path))
    elif fields.keys() <= {'kind', 'width'}:
        actions.append(dict(op='street', path=path, **fields))
    else:
        # Calçada, canteiro e retorno se conferem com a largura: a via nasce no menor tipo e recebe tudo de uma vez.
        actions.append(dict(op='street', path=path, kind='beco'))
    lots, created, _ = change._district(doc, dict(actions=actions), content)
    if ident is None:
        ident = created[0]['created'][0]
        if not fields.keys() <= {'kind', 'width'}:
            actions.append(dict(op='fields', id=ident, fields=fields))
            lots, _, _ = change._district(doc, dict(actions=actions), content)
    if lots is None:
        return _Draft(ident, [], doc, neighborhood.Outdoors(doc))
    state = doc._candidate(dict(doc.data, buildings=lots))
    return _Draft(ident, actions, state, neighborhood.Outdoors(state))


def _allowed(doc, draft):
    """Recusa pista e calçada em área proibida ou sobre um elemento protegido."""
    ident, bands = draft.ident, draft.outdoors.plan.bands[draft.ident]
    data = space.spatial(doc)
    for name, rule in sorted(data.get('constraints', {}).items()):
        if rule.get('forbidden'):
            area = polygons.rect(*query._grown(rule['rect'], rule.get('clearance', 0)))
            if any(polygons.overlaps(quad, area) for quad in bands):
                raise ValueError(f'{ident}: a via entra na área proibida {name}, {rule["rect"]}; desvie o traçado')
    protected = {owner for owner, flag in data.get('protected', {}).items() if flag}
    protected.update(((doc.world or {}).get('pcg') or {}).get('protected', ()))
    if not protected:
        return
    x, z = draft.road.point(0.)
    shape = query._shape(ident, 'street', (x, 0., z), bands, 'roads')
    for item in query._shapes(draft.doc):
        row = item.row
        if (row['id'] in protected and row['kind'] != 'street' and query._crosses(shape.row['rect'], row['rect']) and
                query._distance(shape, item) == 0):
            raise ValueError(f'{ident}: a via passa sobre {row["id"]}, protegido; desvie o traçado ou retire a proteção')


def _refine(road, marks):
    """Traçado com pontos de cota nos cruzamentos `marks` e a cada STATION metros, dentro do limite de pontos.

    Os pontos novos ficam sobre a linha já curvada, então o desenho da via não muda."""
    line = road.line
    knots = [line.starts[i] for i in _controls(road)]
    if len(knots) < POINTS:
        for s in sorted(marks):
            if len(knots) < POINTS and all(abs(s-other) >= NEAR for other in knots):
                knots.append(s)
        knots.sort()
    while len(knots) < POINTS:
        width, i = max(((b-a, -i) for i, (a, b) in enumerate(pairwise(knots))))
        if width <= STATION:
            break
        knots.insert(1-i, knots[-i]+width/2)
    return [list(line.point(s)) for s in knots]


def _controls(road):
    """Índice de cada ponto do traçado na linha curvada, que passa por todos eles em ordem."""
    found = []
    for i, point in enumerate(road.line.points):
        if len(found) < len(road.path) and point == tuple(road.path[len(found)]):
            found.append(i)
    return found


# Perfil

class _Net:
    """Vias e perfis em vigor durante um cálculo, com o eixo de cada uma lido uma vez."""

    def __init__(self, world, roads):
        self.world, self.roads = world, roads
        self.imported = None if world is None else terrain.imported(world)
        self.specs = {ident: spec for ident in roads if (spec := _profile_of(world, ident))}
        self.axes = {}

    def set(self, ident, spec):
        self.axes.pop(ident, None)
        if spec is None:
            self.specs.pop(ident, None)
        else:
            self.specs[ident] = spec

    def axis(self, ident):
        """Pontos e cotas do eixo; sem perfil, o jogo põe a via na cota 0."""
        if ident not in self.axes:
            spec = self.specs.get(ident)
            points = self.roads[ident].line.points
            self.axes[ident] = ((points, [0.]*len(points)) if spec is None else
                                terrain_profile.axis(self.world, spec, self.imported))
        return self.axes[ident]

    def meetings(self, ident, points, skip=()):
        """Cruzamentos de `points` com as outras vias, menos as de `skip`."""
        found, box = [], polygons.box(points)
        for other, road in sorted(self.roads.items()):
            if other == ident or other in skip or not _touch(box, polygons.box(road.line.points)):
                continue
            if next(terrain_infra.intersections(points, road.line.points), None) is None:
                continue
            line, heights = self.axis(other)
            for i, t, j, u in terrain_infra.intersections(points, line):
                found.append(_Meeting(other, i, t, terrain_access._lerp(heights, j, u), terrain_access._at(points, i, t)))
        return found


def _touch(a, b):
    return a[0] <= b[2] and b[0] <= a[2] and a[1] <= b[3] and b[1] <= a[3]


def _spec(road, terms, mode, levels):
    return dict(kind='road', mode=mode, path=[list(point) for point in road.line.points], levels=levels,
                width=2*road.reach, blend=terms.blend, maxSlope=terms.slope)


def _follow(net, road, terms, skip=()):
    """Perfil que segue o relevo; em auto, None quando o declive ou um cruzamento não permite."""
    spec = _spec(road, terms, 'follow', [])
    terrain_infra._road(road.id, spec, terrain_infra._extent(net.world['grid']))
    points, heights = terrain_profile.axis(net.world, spec, net.imported)
    meetings = net.meetings(road.id, points, skip)
    if terms.mode == 'auto' and (
            _steepest(points, heights) > terms.slope or
            any(abs(terrain_access._lerp(heights, item.i, item.t)-item.level) > terrain_access.LEVEL_TOL for item in meetings)):
        return None
    return _Fit(spec, points, heights, meetings)


def _grade(net, road, terms, *, old=None, levels=None, fixed=(), skip=()):
    """Perfil com cotas próprias: as informadas, ou as mais próximas do relevo que cabem no declive e nos cruzamentos.

    `old` é o perfil cujas cotas valem onde o traçado continua o mesmo; `fixed`, encontros com cota imposta."""
    points = road.line.points
    terrain_infra._path([list(point) for point in points], road.id, terrain_infra._extent(net.world['grid']))
    at = np.array(road.line.starts)-road.line.start
    # A cota imposta num encontro vale mais que a que a outra via tem hoje.
    meetings = [*fixed, *(item for item in net.meetings(road.id, points, skip) if not any(
        item.other == pin.other and hypot(item.at[0]-pin.at[0], item.at[1]-pin.at[1]) <= .01 for pin in fixed))]
    pins = np.array([item.level for item in meetings])
    rows = np.zeros((len(meetings), len(points)))
    for row, item in zip(rows, meetings):
        row[item.i], row[item.i+1] = 1-item.t, item.t
    steep = tan(radians(terms.slope))
    if levels is not None:
        heights = np.interp(at, at[_controls(road)], levels)
        for item, height in zip(meetings, rows@heights):
            if abs(height-item.level) > terrain_access.LEVEL_TOL:
                x, z = item.at
                raise ValueError(f'{road.id}: --levels dá cota {height:.3f} m no cruzamento com {item.other} em ({x:.2f}, '
                                 f'{z:.2f}), onde {item.other} tem {item.level:.3f} m; ajuste as cotas ou o outro perfil')
    else:
        heights = _goal(net, road, old)
        if np.any(np.abs(rows@heights-pins) > EXACT) or np.any(np.abs(np.diff(heights)) > steep*np.diff(at)):
            heights = _ramp(at, heights, rows@at, pins, steep*SLACK)
    if meetings and np.any(np.abs(rows@heights-pins) > EXACT):
        # Menor acerto que põe o eixo na cota exata dos cruzamentos, mesmo no meio de um trecho.
        heights = heights+np.linalg.lstsq(rows, pins-rows@heights, rcond=None)[0]
    if meetings and np.any(np.abs(rows@heights-pins) > EXACT) or np.any(np.abs(np.diff(heights)) > steep*np.diff(at)*(1+1e-9)):
        marks = ', '.join(dict.fromkeys(f'{item.other} em {item.level:.2f} m' for item in meetings)) or 'nenhum'
        raise ValueError(f'{road.id}: sem rampa de até {terms.slope:g}° para as cotas pedidas; cruzamentos: {marks}. '
                         'Aumente --max-slope, acrescente pontos ao traçado ou mude as cotas e os perfis vizinhos')
    heights = heights.tolist()
    return _Fit(_spec(road, terms, 'grade', heights), points, heights, meetings)


def _goal(net, road, old):
    """Cota desejada em cada ponto: a do perfil anterior onde a via continua no lugar; fora dele, a do relevo."""
    points = road.line.points
    if old is not None and old['mode'] == 'grade' and old['path'] == [list(point) for point in points]:
        return np.array(old['levels'], dtype=float)
    base = {name: value for name, value in net.world.items() if name != 'infrastructure'}
    base['layers'] = [layer for layer in net.world['layers'] if layer['stage'] == 'sculpt']
    ground = hydro._heights(base, points)
    heights = np.array([ground[point] for point in points], dtype=float)
    if old is not None and old['mode'] == 'grade':
        away, level = terrain_profile.project(*np.array(points).T, old['path'], old['levels'])
        heights = np.where(away <= old['width']/2, level, heights)
    return heights


def _ramp(at, goal, places, pins, steep):
    """Cotas sem trecho acima de `steep`, a meio caminho entre corte e aterro mínimos, que passam por `pins`."""
    reach = np.abs(at[:, None]-at[None, :])*steep
    heights = ((goal+reach).min(axis=1)+(goal-reach).max(axis=1))/2
    if len(pins):
        reach = np.abs(at[:, None]-places[None, :])*steep
        heights = np.minimum(np.maximum(heights, (pins-reach).max(axis=1)), (pins+reach).min(axis=1))
    return heights


def _steepest(points, heights):
    """Maior declive do eixo, em graus."""
    return max(degrees(atan(abs(b-a)/hypot(r-p, s-q)))
               for ((p, q), (r, s)), (a, b) in zip(pairwise(points), pairwise(heights)))


def _gentle(doc, ident, fit):
    """Recusa trecho mais íngreme que o slope_max de uma restrição que ele atravessa."""
    for name, rule in sorted(space.spatial(doc).get('constraints', {}).items()):
        if 'slope_max' not in rule:
            continue
        x0, z0, x1, z1 = rule['rect']
        border = [(x0, z0), (x1, z0), (x1, z1), (x0, z1), (x0, z0)]
        for part, heights in zip(pairwise(fit.points), pairwise(fit.heights)):
            slope = _steepest(part, heights)
            if slope > rule['slope_max']+1e-9 and (
                    x0 <= part[0][0] <= x1 and z0 <= part[0][1] <= z1 or
                    next(terrain_infra.intersections(part, border), None) is not None):
                raise ValueError(f'{ident}: declive de {slope:.1f}° na área {name}, que aceita até {rule["slope_max"]:g}°; '
                                 'use --mode grade com --max-slope menor ou desvie o traçado')


def _operation(ident, spec):
    if spec is None:
        return dict(op='profile-remove', id=ident)
    return dict(op='profile-set', id=ident, spec=spec)


def _steps(world, roads, specs):
    """Propostas que levam os perfis a `specs`; vazio quando nada muda."""
    old = {ident: _profile_of(world, ident) for ident in specs}
    specs = {ident: spec for ident, spec in specs.items() if spec != old[ident]}
    sets = [dict(world=_operation(ident, spec)) for ident, spec in specs.items()]
    if not any(_places(roads, a, b) for a, b in combinations(specs, 2)):
        return sets
    # Vias que se cruzam mudam de cota juntas, e cada proposta traz um só perfil: entre a primeira e a última o
    # cruzamento ficaria em duas cotas. Com o mundo desligado esse meio-termo passa; religá-lo confere tudo.
    steps = [dict(world=_operation(ident, None)) for ident in specs if old[ident] is not None]
    steps += [step for step, spec in zip(sets, specs.values()) if spec is not None]
    if not world['enabled']:
        return steps
    return [dict(world=dict(op='enable', enabled=False)), *steps, dict(world=dict(op='enable', enabled=True))]


# Relato

def _row(road, fit):
    row = dict(id=road.id, name=road.name, kind=road.kind, length=road.length, width=road.width, sidewalk=road.sidewalk,
               path=[list(point) for point in road.path], profile=None)
    if fit is None:
        return row
    if fit.spec is not None:
        row['profile'] = dict(mode=fit.spec['mode'], points=len(fit.spec['path']), start=fit.heights[0], end=fit.heights[-1],
                              low=min(fit.heights), high=max(fit.heights), slope=_steepest(fit.points, fit.heights),
                              max_slope=fit.spec['maxSlope'], blend=fit.spec['blend'])
    crossings = {}
    for item in fit.meetings:
        (x, z), level = item.at, terrain_access._lerp(fit.heights, item.i, item.t)
        crossings.setdefault((item.other, round(x, 2), round(z, 2)), dict(
            id=item.other, position=[x, level, z], level=item.level, gap=abs(level-item.level)))
    return row | dict(crossings=list(crossings.values()))


def _warnings(net, fits):
    """Vias que obrigaram um perfil com cotas a descer ou subir até a cota 0."""
    lows = {(item.other, ident) for ident, fit in fits.items() if fit is not None and fit.spec is not None
            and fit.spec['mode'] == 'grade' for item in fit.meetings if item.other not in net.specs}
    return [f'{ident} encontra {other}, que não tem perfil e vale cota 0; use ./bar road profile --ids {other} --mode auto'
            for other, ident in sorted(lows)]


def _wet(world, outdoors, specs):
    """Avisos das vias de `specs` sobre a água, já com o perfil proposto (None é sem perfil)."""
    if world is None:
        return []
    infra = dict(world.get('infrastructure', {}))
    for ident, spec in specs.items():
        if spec is None:
            infra.pop(ident, None)
        else:
            infra[ident] = spec
    return terrain_ops.water_crossings(world | dict(infrastructure=infra), outdoors, roads=set(specs))


# Comandos de traçado

def _draw(doc, p, ident, path, levels=None):
    """Cria ou altera uma via e o perfil dela numa proposta só."""
    fields = _fields(p)
    if ident is None:
        # Numa via nova não há ajuste a desfazer: nulo é o mesmo que não informar.
        fields = dict(kind=KIND) | {name: value for name, value in fields.items() if value is not None}
    world = doc.world
    old = None if ident is None else _profile_of(world, ident)
    if world is None and p.keys() & _TERMS:
        raise ValueError('o perfil depende do relevo e a cena não tem mundo; use ./bar world create --size LxP')
    terms = _terms(p, old, 'auto' if ident is None and world is not None else 'none')
    draft = _simulate(doc, ident, path, fields)
    before = None if ident is None else _roads(doc)[ident]
    if before is None or (before.path, before.reach, before.turnaround) != (
            draft.road.path, draft.road.reach, draft.road.turnaround):
        _allowed(doc, draft)
    if 'levels' in p and levels is None:
        count = len(draft.road.path)
        levels = space._numbers(p['levels'], count, 'levels', f'{count} cotas Y,Y,... uma por ponto do traçado')
    fit, net = None, _Net(world, draft.outdoors.plan.by_id)
    if terms.mode != 'none':
        if terms.mode != 'grade':
            fit = _follow(net, draft.road, terms)
        if fit is None:
            if levels is None and path is not None:
                line = draft.road.line
                marks = [line.starts[item.i]+item.t*(line.starts[item.i+1]-line.starts[item.i])
                         for item in net.meetings(draft.ident, line.points)]
                finer = _refine(draft.road, marks)
                if len(finer) > len(draft.road.path):
                    draft = _simulate(doc, ident, finer, fields)
                    net = _Net(world, draft.outdoors.plan.by_id)
            fit = _grade(net, draft.road, terms, old=None if 'mode' in p else old, levels=levels)
        _gentle(doc, draft.ident, fit)
    step = {}
    if draft.actions:
        step['district'] = dict(actions=draft.actions)
    spec = None if fit is None else fit.spec
    if spec != old:
        step['world'] = _operation(draft.ident, spec)
    if not step:
        raise ValueError(f'{ident}: a via já tem esse traçado, esses ajustes e esse perfil')
    row = dict(_row(draft.road, fit), created=ident is None)
    warnings = _warnings(net, {draft.ident: fit}) + _wet(world, draft.outdoors, {draft.ident: spec})
    return dict(road=row, warnings=warnings, steps=[step])


def _street(doc, p):
    if 'id' in p:
        if 'path' in p:
            raise ValueError('informe --path para criar ou --id para ajustar; para trocar o traçado use ./bar road path')
        return _draw(doc, p, _target(doc, p), None)
    return _draw(doc, p, None, hydro._path(doc, p, 2))


def _path(doc, p):
    return _draw(doc, p, _target(doc, p), hydro._path(doc, p, 2))


def _spline(doc, p):
    control = hydro._path(doc, p, 2)
    spans = len(control)-1
    segments = p.get('segments', max(1, min(hydro.SEGMENTS, (POINTS-1)//spans)))
    path = hydro.spline(control, segments)
    if len(path) > POINTS:
        raise ValueError(f'a curva teria {len(path)} pontos e a via aceita {POINTS}; reduza --segments ou os pontos de --path')
    levels = None
    if 'levels' in p:
        given = space._numbers(p['levels'], len(control), 'levels', f'{len(control)} cotas Y,Y,... uma por ponto de --path')
        levels = [a+(b-a)*k/segments for a, b in pairwise(given) for k in range(segments)]+[given[-1]]
    return _draw(doc, p, _target(doc, p) if 'id' in p else None, path, levels)


def _connect(doc, p):
    ends = []
    for option in ('from', 'to'):
        if option not in p:
            raise ValueError(f'informe --{option} com um ID ou X,Z')
        value = p[option]
        if isinstance(value, list) or isinstance(value, str) and ',' in value:
            ends.append(_shifted(doc, p, [value], option)[0])
        else:
            ends.append(query._find(doc, value, option).row)
    start, end = ends
    if isinstance(start, dict) and isinstance(end, dict) and start['id'] == end['id']:
        raise ValueError('--from e --to indicam o mesmo elemento')
    via = p.get('via', [])
    if not isinstance(via, list):
        raise ValueError('--via deve ser uma lista [[X,Z],...]')
    via = _shifted(doc, p, via, 'via')
    fields = _fields(p)
    kind = KIND if fields.get('kind') is None else fields['kind']
    values = streets.defaults(kind) if kind in ('', *streets.KINDS) else streets.defaults(KIND)
    width, sidewalk = (values[name] if fields.get(name) is None else fields[name] for name in ('width', 'sidewalk'))
    if any(type(value) not in (int, float) for value in (width, sidewalk)):
        raise ValueError('--width e --sidewalk devem ser números em metros')
    outdoors, reach = neighborhood.Outdoors(doc), width/2+sidewalk
    first = _dock(outdoors, start, via[0] if via else _center(end), reach)
    last = _dock(outdoors, end, via[-1] if via else first, reach)
    if not via:
        first = _dock(outdoors, start, last, reach)
    path = [first, *via, last]
    if any(hypot(c-a, d-b) < 1 for (a, b), (c, d) in pairwise(path)):
        raise ValueError(f'pontas ou pontos de --via a menos de 1 m: {path}; os lugares já se encostam ou falta --via')
    return _draw(doc, p, None, path)


def _shifted(doc, p, points, option):
    dx, dz = space._origin(doc, p)
    form = 'um ID ou X,Z' if option != 'via' else '[[X,Z],...]'
    return [[x+dx, z+dz] for x, z in (space._numbers(item, 2, option, form) for item in points)]


def _center(end):
    return [end['position'][0], end['position'][2]] if isinstance(end, dict) else end


def _dock(outdoors, end, toward, reach):
    """Ponta da via: o ponto dado, o eixo da rua, a frente do portão ou a borda do elemento, no lado de `toward`."""
    if not isinstance(end, dict):
        return end
    if end['kind'] == 'street':
        return min((_nearest(toward, a, b) for a, b in pairwise(outdoors.plan.by_id[end['id']].line.points)),
                   key=lambda point: hypot(point[0]-toward[0], point[1]-toward[1]))
    if end['id'] in outdoors.lots:
        x0, _, x1, front = outdoors.gates[list(outdoors.lots).index(end['id'])]
        return [(x0+x1)/2, front-reach-GAP]
    # A meia largura afasta a pista e a calçada do elemento em qualquer direção de chegada.
    x0, z0, x1, z1 = query._grown(end['rect'], reach+GAP)
    return [min(max(toward[0], x0), x1), min(max(toward[1], z0), z1)]


def _nearest(point, a, b):
    dx, dz = b[0]-a[0], b[1]-a[1]
    t = min(max(((point[0]-a[0])*dx+(point[1]-a[1])*dz)/(dx*dx+dz*dz), 0.), 1.)
    return [a[0]+dx*t, a[1]+dz*t]


# Perfis e cruzamentos

def _profile(doc, p):
    outdoors = neighborhood.Outdoors(doc)
    roads = outdoors.plan.by_id
    ids = _known(roads, organize._texts(p['ids'], 'ids')) if 'ids' in p else sorted(roads)
    if not p.keys() & _TERMS:
        net = _Net(doc.world, roads)
        rows = []
        for ident in ids:
            points, heights = net.axis(ident)
            rows.append(_row(roads[ident], _Fit(net.specs.get(ident), points, heights, net.meetings(ident, points))))
        return dict(roads=rows, warnings=terrain_ops.water_crossings(doc.world, outdoors, roads=set(ids)))
    world = space._world(doc)
    if 'ids' not in p:
        raise ValueError('informe --ids com as vias a mudar')
    if 'levels' in p and len(ids) != 1:
        raise ValueError('--levels vale para uma via por vez')
    _unlocked(doc, ids)
    net, fits = _Net(world, roads), {}
    for n, ident in enumerate(ids):
        old, road, fit = _profile_of(world, ident), roads[ident], None
        terms = _terms(p, old, 'auto')
        if terms.mode != 'none':
            # As vias que ainda serão calculadas não prendem esta; elas é que se ajustam a ela depois.
            skip = ids[n+1:]
            if terms.mode != 'grade':
                fit = _follow(net, road, terms, skip)
            if fit is None:
                levels = None
                if 'levels' in p:
                    count = len(road.path)
                    levels = space._numbers(p['levels'], count, 'levels', f'{count} cotas Y,Y,... uma por ponto do traçado')
                fit = _grade(net, road, terms, old=None if 'mode' in p else old, levels=levels, skip=skip)
            _gentle(doc, ident, fit)
        fits[ident] = fit
        net.set(ident, None if fit is None else fit.spec)
    steps = _steps(world, roads, _specs(fits))
    if not steps:
        raise ValueError('as vias já têm esse perfil')
    warnings = _warnings(net, fits) + _wet(world, outdoors, _specs(fits))
    return dict(roads=[_row(roads[ident], fit) for ident, fit in fits.items()], warnings=warnings, steps=steps)


def _specs(fits):
    return {ident: None if fit is None else fit.spec for ident, fit in fits.items()}


def _places(roads, a, b):
    """Pontos em que dois eixos se tocam, sem repetir o vértice comum a dois trechos."""
    one, two = roads[a].line.points, roads[b].line.points
    found = {}
    if _touch(polygons.box(one), polygons.box(two)):
        for i, t, _, _ in terrain_infra.intersections(one, two):
            x, z = terrain_access._at(one, i, t)
            found.setdefault((round(x, 2), round(z, 2)), (x, z))
    return list(found.values())


def _intersection(doc, p):
    outdoors = neighborhood.Outdoors(doc)
    plan = outdoors.plan
    roads = plan.by_id
    ids = _known(roads, organize._texts(p['ids'], 'ids')) if 'ids' in p else None
    chosen = roads if ids is None else ids
    # A quina também vale: a pista pode encostar na outra sem os eixos se tocarem.
    corners = {}
    for corner in plan.corners:
        corners.setdefault(frozenset((corner.a, corner.b)), corner.at)
    pairs = {}
    for a, b in combinations(sorted(roads), 2):
        wanted = a in chosen or b in chosen if ids is None or len(ids) == 1 else a in chosen and b in chosen
        if wanted and ((places := _places(roads, a, b)) or frozenset((a, b)) in corners):
            pairs[a, b] = places
    if not p.keys() & {'corner', 'crossings', 'level'}:
        if extra := sorted(p.keys() & {'at', 'relative', 'blend', 'max_slope'}):
            raise ValueError(f'--{extra[0].replace("_", "-")} só vale com --level')
        return dict(intersections=_encounters(_Net(doc.world, roads), plan, pairs, corners))
    if ids is None or len(ids) < 2:
        raise ValueError('informe --ids com ao menos duas vias que se encontram')
    apart = [ident for ident in ids if not any(ident in pair for pair in pairs)]
    if apart:
        raise ValueError(f'vias que não encontram as outras de --ids: {", ".join(apart)}; ligue-as com ./bar road connect')
    _unlocked(doc, ids)
    steps, result = [], dict(ids=ids)
    if fields := {name: p[name] for name in ('corner', 'crossings') if name in p}:
        actions = [dict(op='fields', id=ident, fields=fields) for ident in ids]
        if change._district(doc, dict(actions=actions), studio.contents(doc.data))[0] is not None:
            steps.append(dict(district=dict(actions=actions)))
    if 'level' in p:
        level = space._numbers([p['level']], 1, 'level', 'Y')[0]
        fits, net = _level(doc, p, roads, ids, pairs, float(level))
        steps += _steps(doc.world, roads, _specs(fits))
        result.update(roads=[_row(roads[ident], fit) for ident, fit in fits.items()],
                      warnings=_warnings(net, fits) + _wet(doc.world, outdoors, _specs(fits)))
    elif extra := sorted(p.keys() & {'at', 'relative', 'blend', 'max_slope'}):
        raise ValueError(f'--{extra[0].replace("_", "-")} só vale com --level')
    if not steps:
        raise ValueError('o cruzamento já tem esses ajustes')
    return result | dict(steps=steps)


def _encounters(net, plan, pairs, corners):
    rows = []
    for (a, b), places in pairs.items():
        one, two = plan.by_id[a], plan.by_id[b]
        base = dict(ids=[a, b], corner=max(one.corner, two.corner),
                    crosswalks={road.id: len(plan.crosswalks[road.id]) for road in (one, two)})
        if not places:
            rows.append(base | dict(at=list(corners[frozenset((a, b))]), axes=False, angle=None, levels=None))
            continue
        (pa, la), (pb, lb) = net.axis(a), net.axis(b)
        seen = set()
        for i, t, j, u in terrain_infra.intersections(pa, pb):
            x, z = terrain_access._at(pa, i, t)
            if (round(x, 2), round(z, 2)) in seen:
                continue
            seen.add((round(x, 2), round(z, 2)))
            (p, q), (r, s) = (terrain_infra._sub(line[k+1], line[k]) for line, k in ((pa, i), (pb, j)))
            angle = degrees(atan2(abs(p*s-q*r), abs(p*r+q*s)))
            rows.append(base | dict(at=[x, z], axes=True, angle=angle, levels={
                a: terrain_access._lerp(la, i, t), b: terrain_access._lerp(lb, j, u)}))
    return rows


def _level(doc, p, roads, ids, pairs, level):
    """Perfis em grade que passam por `level` no cruzamento escolhido das vias de `ids`."""
    world = space._world(doc)
    aim = space.point(doc, p) if 'at' in p else None
    if aim is None and 'relative' in p:
        raise ValueError('--relative só vale com --at')
    fixed = {ident: [] for ident in ids}
    for (a, b), places in pairs.items():
        if not places:
            continue
        if aim is not None:
            places = [min(places, key=lambda place: hypot(place[0]-aim[0], place[1]-aim[1]))]
        elif len(places) > 1:
            listed = '; '.join(f'{x:.2f},{z:.2f}' for x, z in places)
            raise ValueError(f'{a} e {b} se cruzam em {listed}; escolha com --at X,Z')
        (x, z), one, two = places[0], roads[a].line.points, roads[b].line.points
        for i, t, j, u in terrain_infra.intersections(one, two):
            place = terrain_access._at(one, i, t)
            if hypot(place[0]-x, place[1]-z) <= .01:
                fixed[a].append(_Meeting(b, i, t, level, place))
                fixed[b].append(_Meeting(a, j, u, level, terrain_access._at(two, j, u)))
    loose = [ident for ident, pins in fixed.items() if not pins]
    if loose:
        raise ValueError(f'o eixo não toca o das outras vias: {", ".join(loose)}; estenda o traçado com ./bar road path')
    net, fits = _Net(world, roads), {}
    for n, ident in enumerate(ids):
        old = _profile_of(world, ident)
        terms = _terms({name: p[name] for name in ('blend', 'max_slope') if name in p}, old, 'grade')
        fits[ident] = _grade(net, roads[ident], terms, old=old, fixed=fixed[ident], skip=ids[n+1:])
        _gentle(doc, ident, fits[ident])
        net.set(ident, fits[ident].spec)
    return fits, net


_HANDLERS = {
    'road connect': _connect,
    'road street': _street,
    'road path': _path,
    'road spline': _spline,
    'road profile': _profile,
    'road intersection': _intersection,
}
