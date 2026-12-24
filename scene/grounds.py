"""Geometria métrica do lote de uma casa; sólidos são as caixas de build().

Telhado, calçadas e quintal seguem o contorno dos cômodos de cada pavimento."""

from collections import defaultdict
from collections.abc import Callable, Mapping, Sequence
from dataclasses import dataclass, field
from itertools import pairwise, zip_longest
from math import ceil, cos, hypot, pi, sin, sqrt, tau
from random import Random
from typing import NamedTuple, TypeVar

from structure import carve


_CONCRETE = 'grounds_concrete'
_EARTH = 'grounds_earth'
_CLAY = 'grounds_clay'
_IRON = 'grounds_iron'
_LEAF = 'grounds_leaf'
_WOOD = 'skirting'
_PLASTER = 'limewash'
_BARK = 'frame_recess'
_IVORY = 'electrical_ivory'

MATERIALS = {
    _CONCRETE: {'color': [152, 144, 128], 'roughness': .91, 'metalness': 0, 'pattern': 'plaster'},
    _EARTH: {'color': [102, 85, 65], 'roughness': .98, 'metalness': 0, 'pattern': 'plaster'},
    _CLAY: {'color': [112, 72, 57], 'roughness': .86, 'metalness': 0, 'pattern': 'plaster'},
    _IRON: {'color': [80, 84, 75], 'roughness': .65, 'metalness': .72},
    _LEAF: {'color': [104, 117, 70], 'roughness': .83, 'metalness': 0},
}

_LOT_LEFT, _LOT_RIGHT, _STREET, _BACK = -7., 12., -7., 20.
ROOMS = -6.2, 11.2, -5.5, 19.  # Onde pode haver cômodo: X e Z, no eixo das paredes.
_WALL = .05  # Do eixo à face externa da parede.
_GATE = 4.03  # Meio do portão.
_BACK_PATH = 3.65  # Porta dos fundos que alinha as placas do quintal.
# Os vasos acompanham a casa a partir desta posição de referência.
_SIDE_AT, _FRONT_AT = -2.54, -.78
_BED = ((-2.18, -1.53, -4.08, -3.03), (-1.53, .75, -4.26, -3.03),
        (.75, 2.59, -4.46, -3.23))
_BED_EDGE = ((-2.18, -4.08), (-1.53, -4.08), (-1.53, -4.26), (.75, -4.26),
             (.75, -4.46), (2.59, -4.46), (2.59, -3.23), (.75, -3.23),
             (.75, -3.03), (-2.18, -3.03))
_TREE_X, _TREE_Z = -4.69, .65
_FRONT_POTS = ((-.57, -1.66, .29, .49), (1.16, -1.77, .24, .37))
_SIDE_POT = -3.36, 2.25, .28, .41
_BACK_POTS = ((7.95, 17.01, .32, .52), (8.63, 17.14, .27, .42), (8.36, 17.80, .24, .36))
_WEEDS = ((-6.48, 3.73), (-6.32, 8.74), (-6.42, 12.02), (11.29, .14), (11.36, 3.45), (11.19, 9.10), (11.35, 12.58))
_EAVE, _GUTTER = .37, .18  # Beiral além da parede e calha além do beiral.
_PITCH = 2.18 / 7.41
_LOW_RISE = .85  # Telhado encostado em um pavimento: fica abaixo das janelas de cima.

_Vec = tuple[float, float, float]
_Rect = tuple[float, float, float, float]  # x0, z0, x1, z1
_Outlines = Sequence[Sequence[_Rect]]  # Retângulos do contorno, por pavimento.
_UV = tuple[float, float]
_Face = tuple[int, int, int]
_Box = dict[str, list[float] | str | bool]
_Mesh = TypeVar('_Mesh')
_Baker = Callable[[Sequence[_Vec], Sequence[_Vec], Sequence[_UV], int,
                   Sequence[float], Sequence[_Face]], _Mesh]


def _add(a: _Vec, b: _Vec) -> _Vec:
    return a[0] + b[0], a[1] + b[1], a[2] + b[2]


def _sub(a: _Vec, b: _Vec) -> _Vec:
    return a[0] - b[0], a[1] - b[1], a[2] - b[2]


def _mul(a: _Vec, s: float) -> _Vec:
    return a[0] * s, a[1] * s, a[2] * s


def _dot(a: _Vec, b: _Vec) -> float:
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def _cross(a: _Vec, b: _Vec) -> _Vec:
    return a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]


def _unit(a: _Vec) -> _Vec:
    return _mul(a, 1 / sqrt(_dot(a, a)))


def _basis(axis: _Vec) -> tuple[_Vec, _Vec]:
    u = _unit(_cross((0., 1., 0.) if abs(axis[1]) < .9 else (1., 0., 0.), axis))
    return u, _cross(axis, u)


@dataclass
class _Surface:
    positions: list[_Vec] = field(default_factory=list)
    normals: list[_Vec] = field(default_factory=list)
    uv: list[_UV] = field(default_factory=list)
    ao: list[float] = field(default_factory=list)
    faces: list[_Face] = field(default_factory=list)

    def vertex(self, p: _Vec, n: _Vec, uv: _UV, ao: float) -> int:
        index = len(self.positions)
        self.positions.append(p)
        self.normals.append(n)
        self.uv.append(uv)
        self.ao.append(ao)
        return index

    def polygon(self, points: Sequence[_Vec], ao: float = 1., *, along: _Vec | None = None) -> None:
        # Faces convexas; U × V tem o mesmo sentido da frente.
        edge = _sub(points[1], points[0])
        n = _unit(_cross(edge, _sub(points[2], points[0])))
        u = _unit(edge if along is None else along)
        v = _cross(n, u)
        base = len(self.positions)
        for p in points:
            self.vertex(p, n, (_dot(p, u), _dot(p, v)), ao)
        self.faces.extend((base, base + i, base + i + 1) for i in range(1, len(points) - 1))

    def quad(self, a: int, b: int, c: int, d: int) -> None:
        self.faces.extend(((a, b, c), (a, c, d)))

    def block(self, x0: float, x1: float, y0: float, y1: float, z0: float, z1: float,
              ao: float = 1., *, across: bool = False) -> None:
        a, b, c, d = (x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1)
        e, f, g, h = (x0, y1, z0), (x1, y1, z0), (x1, y1, z1), (x0, y1, z1)
        self.polygon((a, b, c, d), ao, along=(0., 0., 1.) if across else None)
        self.polygon((e, h, g, f), ao, along=(0., 0., 1.) if across else None)
        self.polygon((a, e, f, b), ao, along=(1., 0., 0.))
        self.polygon((b, f, g, c), ao, along=(0., 0., 1.))
        self.polygon((c, g, h, d), ao, along=(1., 0., 0.))
        self.polygon((d, h, e, a), ao, along=(0., 0., 1.))


_Surfaces = dict[str, _Surface]


def _box(out: list[_Box], material: str, x0: float, x1: float, y0: float, y1: float,
         z0: float, z1: float, *, solid: bool = True) -> None:
    out.append({'center': [(x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2],
                'size': [x1 - x0, y1 - y0, z1 - z0], 'material': material, 'solid': solid})


def _weld(values, high: bool) -> dict[float, float]:
    # Desnível de poucos centímetros entre cômodos vizinhos não vira outro telhado.
    groups: list[list[float]] = []
    for value in sorted(set(values)):
        if groups and value - groups[-1][-1] <= .06:
            groups[-1].append(value)
        else:
            groups.append([value])
    return {value: round(group[-1 if high else 0], 3) for group in groups for value in group}


def outlines(zones) -> tuple[tuple[_Rect, ...], ...]:
    """Contorno de cada pavimento: os cômodos até a face externa das paredes."""
    floors = defaultdict(list)
    for _, x0, z0, x1, z1, y in zones:
        floors[y].append((x0 - _WALL, z0 - _WALL, x1 + _WALL, z1 + _WALL))
    edges = [_weld((rect[side] for rects in floors.values() for rect in rects), side > 1) for side in range(4)]
    return tuple(tuple(tuple(edge[value] for edge, value in zip(edges, rect)) for rect in floors[y])
                 for y in sorted(floors))


def fits(outlines: _Outlines) -> bool:
    x0, x1, z0, z1 = ROOMS
    slack = _WALL + .001
    return all(x0 - slack <= a and c <= x1 + slack and z0 - slack <= b and d <= z1 + slack
               for rects in outlines for a, b, c, d in rects)


def _overlap(a: _Rect, b: _Rect) -> bool:
    return min(a[2], b[2]) - max(a[0], b[0]) > .001 and min(a[3], b[3]) - max(a[1], b[1]) > .001


class _Edge(NamedTuple):
    wall: bool  # Encosta em um pavimento mais alto.
    eave: float  # Beiral; zero quando não há espaço para ele.


class _Roof(NamedTuple):
    """Telhado de uma faixa do contorno, com cumeeira ou apoio paralelo à rua."""
    x0: float
    z0: float
    x1: float
    z1: float
    front: _Edge
    back: _Edge
    west: float  # Beirais laterais.
    east: float
    low: bool


def _spans(rects: Sequence[_Rect], x: float) -> list[tuple[float, float]]:
    spans: list[tuple[float, float]] = []
    for z0, z1 in sorted((rect[1], rect[3]) for rect in rects if rect[0] < x < rect[2]):
        if spans and z0 <= spans[-1][1]:
            spans[-1] = spans[-1][0], max(spans[-1][1], z1)
        else:
            spans.append((z0, z1))
    return spans


def _roofs(outline: Sequence[_Rect], above: Sequence[_Rect]) -> list[_Roof]:
    """Divide o que o pavimento de cima não cobre em faixas de profundidade constante."""
    strips: list[list] = []
    current: dict[tuple, list] = {}
    for x0, x1 in pairwise(sorted({rect[side] for rect in (*outline, *above) for side in (0, 2)})):
        x = (x0 + x1) / 2
        spans, walls = _spans(outline, x), _spans(above, x)

        def edge(z: float, sign: int) -> _Edge:
            gaps = [a - z if sign > 0 else z - b for a, b in (*spans, *walls)]
            wall = any(abs((a if sign > 0 else b) - z) < .001 for a, b in walls)
            near = any(-.001 <= gap < _EAVE + _GUTTER + .05 for gap in gaps)
            return _Edge(wall, 0. if wall or near else _EAVE)

        following = {}
        for a, b in spans:
            for _, z0, _, z1 in carve((0., a, 1., b), [(0., c, 1., d) for c, d in walls]):
                key = z0, z1, edge(z0, -1), edge(z1, 1)
                strip = current.get(key)
                if strip is None:
                    strip = [x0, x1, *key]
                    strips.append(strip)
                strip[1] = x1
                following[key] = strip
        current = following
    strips = [strip for strip in strips if strip[1] - strip[0] >= .3 and strip[3] - strip[2] >= .3]
    result = []
    for strip in strips:
        x0, x1, z0, z1, front, back = strip
        others = [(o[0], o[2], o[1], o[3]) for o in strips if o is not strip]

        def free(lo: float, hi: float) -> bool:
            side = lo, z0 - _EAVE, hi, z1 + _EAVE
            return not any(_overlap(side, rect) for rect in (*others, *above))

        touch = x0 - .01, z0, x1 + .01, z1
        result.append(_Roof(x0, z0, x1, z1, front, back, .33 if free(x0 - .5, x0) else 0.,
                            .08 if free(x1, x1 + .5) else 0.,
                            front.wall or back.wall or any(_overlap(touch, rect) for rect in above)))
    return result


def _all_roofs(outlines: _Outlines) -> list[tuple[int, _Roof]]:
    return [(level, roof) for level, rects in enumerate(outlines)
            for roof in _roofs(rects, outlines[level + 1] if level + 1 < len(outlines) else ())]


@dataclass(frozen=True)
class _Site:
    """O que o contorno da casa decide no terreno."""
    outline: Sequence[_Rect]
    left: float
    front: float
    right: float
    rear: float
    straight: bool  # A calçada vai do portão à casa sem desvio.
    walks: Sequence[_Rect]
    shift: float  # Desvio das placas do quintal até a porta dos fundos.
    pots: Sequence[tuple[float, float, float, float]]
    weeds: Sequence[tuple[float, float]]
    bed: bool
    tree: bool
    bench: bool
    line: bool


def _site(outlines: _Outlines, entrances) -> _Site:
    outline = outlines[0]
    x0, z0, x1, z1 = zip(*outline)
    left, front, right, rear = min(x0), min(z0), max(x1), max(z1)
    lo, hi = 3.18, 4.88
    door = min(((x, z) for x, z, sign in entrances if sign < 0), key=lambda at: abs(at[0] - _GATE), default=(_GATE, front))
    straight = abs(door[0] - _GATE) <= .35
    if straight:
        walks = [(lo, _STREET, hi, round(door[1], 3))]
    else:
        # Do portão até a frente da casa, ao longo dela e então até a porta.
        a, b = door[0] - .85, door[0] + .85
        turn = min(rect[1] for rect in outline if rect[0] < max(b, hi) and rect[2] > min(a, lo))
        band = max(turn - 1.3, _STREET + .3)
        walks = [(lo, _STREET, hi, band), (min(a, lo), band, max(b, hi), turn)]
        if door[1] - turn > .01:
            walks.append((a, turn, b, door[1]))
    back = min(((x, z) for x, z, sign in entrances if sign > 0), key=lambda at: abs(at[0] - _BACK_PATH), default=None)
    if back and rear - back[1] > .01:
        walks.append((back[0] - .85, back[1], back[0] + .85, rear))
    doors = [(x - .85, *_depth(z, sign, 0., 1.2), x + .85) for x, z, sign in entrances]
    taken = [*outline, *walks, *((a, z, b, end) for a, z, end, b in doors)]
    everything = [rect for rects in outlines for rect in rects]

    def free(x0: float, z0: float, x1: float, z1: float, rects=taken) -> bool:
        return (x0 > -6.75 and x1 < 11.75 and z0 > -6.7 and z1 < 19.7 and
                not any(_overlap((x0, z0, x1, z1), rect) for rect in rects))

    side, ahead = left - _SIDE_AT, front - _FRONT_AT
    pots = [(round(x + dx, 3), round(z + dz, 3), radius, height) for group, dx, dz in (
        (_FRONT_POTS, 0., ahead), (_BACK_POTS, 0., 0.), ((_SIDE_POT,), side, 0.))
        for x, z, radius, height in group]
    return _Site(outline, left, front, right, rear, straight, walks,
                 0. if back is None else round(back[0] - _BACK_PATH, 3),
                 [pot for pot in pots if free(pot[0] - 1.64*pot[2], pot[1] - 1.64*pot[2],
                                              pot[0] + 1.64*pot[2], pot[1] + 1.64*pot[2])],
                 [(x, z) for x, z in _WEEDS if free(x - .2, z - .2, x + .2, z + .2)],
                 free(-2.24, -4.52, 2.65, -2.97), free(-5.9, -.7, -3.2, 2.1, everything),
                 free(5.78, 16.09, 7.52, 16.73), free(-3.27, 16.5, -2.09, 18.9))


def build(outlines: _Outlines, entrances) -> tuple[list[_Box], list[dict]]:
    """Devolve as caixas do lote; toda a geometria é original, sem assets."""
    site = _site(outlines, entrances)
    boxes: list[_Box] = []
    # Laterais encostam na mureta da frente e no muro dos fundos.
    _box(boxes, _CONCRETE, _LOT_LEFT, _LOT_RIGHT, -.04, 1.72, 19.75, _BACK)
    boxes[-1]['part'] = 'boundary/back'
    _box(boxes, _PLASTER, _LOT_LEFT, -6.76, -.04, 1.534, -6.77, 19.75)
    boxes[-1]['part'] = 'boundary/left'
    _box(boxes, _CONCRETE, 11.76, _LOT_RIGHT, -.04, 1.43, -6.77, 19.75)
    boxes[-1]['part'] = 'boundary/right'
    for lo, hi in ((_LOT_LEFT, 3.10), (4.96, _LOT_RIGHT)):
        _box(boxes, _CONCRETE, lo, hi, -.04, .63, _STREET, -6.77)
        boxes[-1]['part'] = 'boundary/front-left' if lo == _LOT_LEFT else 'boundary/front-right'
    _box(boxes, _IRON, 3.10, 4.96, -.02, .64, _STREET, -6.82)
    boxes[-1]['part'] = 'gate/front'
    for x in (2.96, 5.10):
        _box(boxes, _CONCRETE, x - .15, x + .15, -.03, 1.40, _STREET, -6.66)
        boxes[-1]['part'] = 'post/left' if x < 4 else 'post/right'

    if site.bed:
        for x0, x1, z0, z1 in _BED:
            _box(boxes, _EARTH, x0, x1, -.03, .16, z0, z1)
    if site.tree:
        _box(boxes, _BARK, _TREE_X - .10, _TREE_X + .10, -.03, .82, _TREE_Z - .10, _TREE_Z + .10)
    for x, z, radius, height in site.pots:
        # Núcleo dentro da cerâmica, abaixo do fundo falso de terra.
        d = radius * .54
        _box(boxes, _CLAY, x - d, x + d, .005, height * .78, z - d, z + d)
    if site.bench:
        _box(boxes, _WOOD, 5.78, 7.52, .68, .740, 16.09, 16.73)
    if site.line:
        for z in (16.57, 18.83):
            _box(boxes, _IRON, -2.71, -2.65, -.03, 2.38, z - .03, z + .03)
    for x, z, sign in entrances:
        lo, hi = _depth(z, sign, .044, .141)
        _box(boxes, _IVORY, x - .109, x + .109, 2.233, 2.366, lo, hi, solid=False)
    return boxes, []


def _ground(surface: _Surface, x0: float, x1: float, z0: float, z1: float, *,
            y: float = 0., ao: float = 1., sample: float = 0.) -> None:
    nx, nz = (ceil((x1 - x0) / sample), ceil((z1 - z0) / sample)) if sample else (1, 1)
    base = len(surface.positions)
    for j in range(nz + 1):
        z = z0 + (z1 - z0) * j / nz
        for i in range(nx + 1):
            x = x0 + (x1 - x0) * i / nx
            shade = ao
            if sample:
                # Escurecimento localizado junto às paredes e encontros de drenagem.
                edge = min(x + 7., 12. - x, z + 7., 20. - z)
                shade -= .11 * max(0., 1. - edge / .8)
                shade -= .045 * (.5 + .5 * sin(x * 1.83 + z * 1.38) * cos(z * 2.17 - x))
            q = surface.vertex((x, y, z), (0., 1., 0.), (x, -z), shade)
            if i and j:
                a = base + (j - 1) * (nx + 1) + i - 1
                surface.quad(a, q - 1, q, a + 1)


def _slabs(s: _Surfaces, x0: float, x1: float, edges: Sequence[float], joint: float) -> None:
    for i, (a, b) in enumerate(zip(edges, edges[1:])):
        _ground(s[_CONCRETE], x0, x1, a, b if i == len(edges) - 2 else b - joint,
                ao=.96 + .024 * cos(i * 1.8), sample=.68)
        if i < len(edges) - 2:
            # O rebaixo dá leitura à junta sem colocar duas superfícies no nível zero.
            _ground(s[_EARTH], x0, x1, b - joint, b, y=-.009, ao=.74)
            s[_CONCRETE].polygon(((x0, -.009, b - joint), (x1, -.009, b - joint),
                                  (x1, 0., b - joint), (x0, 0., b - joint)), .80)
            s[_CONCRETE].polygon(((x1, -.009, b), (x0, -.009, b),
                                  (x0, 0., b), (x1, 0., b)), .84)


def _joints(start: float, end: float) -> list[float]:
    marks = -6.05, -5.11, -4.16, -3.22, -2.28, *(round(-1.39 + .94 * i, 3) for i in range(23))
    return [start, *(z for z in marks if start + .3 < z < end - .3), end]


def _paving(s: _Surfaces, site: _Site) -> None:
    earth = s[_EARTH]
    left, front, right, rear = site.left, site.front, site.right, site.rear

    def soil(x0: float, z0: float, x1: float, z1: float, ao: float, sample: float) -> None:
        if x1 > x0 and z1 > z0:
            _ground(earth, x0, x1, z0, z1, ao=ao, sample=sample)

    # Trilhas mais compactadas junto às laterais, sem sobrepor o solo adjacente.
    for x0, x1, shade in ((_LOT_LEFT, -6.04, .89), (-6.04, -5.28, .98), (-5.28, left, .92)):
        soil(x0, front, min(x1, left), rear, shade, .86)
    for x0, x1, shade in ((right, 8.31, .92), (8.31, 9.61, .98), (9.61, _LOT_RIGHT, .91)):
        soil(max(x0, right), front, x1, rear, shade, .86)
    # Recortes da casa e pátios internos.
    for rect in carve((left, front, right, rear), (*site.outline, *site.walks)):
        soil(*rect, .92, .86)
    # As faixas frontal e traseira encostam no perímetro da casa sem avançar sob ele.
    drain = round(front - 1.34, 3), round(front - .76, 3)
    draining = site.straight and drain[0] > _STREET + .3
    if draining:
        yard = ((_LOT_LEFT, _STREET, 2.96, front), (4.88, _STREET, _LOT_RIGHT, front),
                (2.96, _STREET, 3.18, drain[0]), (2.96, drain[1], 3.18, front))
    else:
        yard = carve((_LOT_LEFT, _STREET, _LOT_RIGHT, front), site.walks)
    low, high = max(round(left - 2.34, 3), -6.7), min(round(right + 3.06, 3), 11.7)
    end = min(round(rear + 2.30, 3), 19.4)
    path = round(2.98 + site.shift, 3), round(4.38 + site.shift, 3)
    for rect in (*yard, (_LOT_LEFT, rear, low, end), (high, rear, _LOT_RIGHT, end),
                 (_LOT_LEFT, end, path[0], _BACK), (path[1], end, _LOT_RIGHT, _BACK)):
        soil(*rect, .96, .93)
    for walk in site.walks:
        for x0, z0, x1, z1 in carve(walk, site.outline):
            _slabs(s, x0, x1, _joints(z0, z1), .016)
    joint = round(rear + 1.23, 3)
    rows = (rear, joint, end) if end - joint > .3 else (rear, end)
    scale = (high - low) / 15.48
    columns = [tuple(round(low + (x + 4.88) * scale, 3) for x in pair) for pair in (
        (-4.88, -1.86), (-1.848, 1.11), (1.122, 4.89), (4.902, 7.77), (7.782, 10.60))]
    for i, (lo, hi) in enumerate(columns):
        _slabs(s, lo, hi, rows, .011)
        if i < len(columns) - 1:
            _ground(earth, hi, columns[i + 1][0], rear, end, y=-.007, ao=.70)
    # Placas descontínuas além do cimentado, alternadas com terra batida.
    stones = [z for z in (round(end + d, 3) for d in (0., .72, .97, 1.63, 1.91, 2.61, 2.9)) if z < _BACK - .3]
    for i, (a, b) in enumerate(pairwise((*stones, _BACK))):
        _ground(s[_CONCRETE] if i in (0, 2, 4) else earth, *path, a, b, ao=.92, sample=.60)
    if not draining:
        return
    # Canaleta ao lado das placas: grelha nivelada e fundo rebaixado, ambos transitáveis.
    z0, z1 = drain
    _ground(earth, 2.96, 3.18, z0, z1, y=-.032, ao=.50)
    iron = s[_IRON]
    for x in (2.96, 3.164):
        iron.block(x, x + .016, -.033, 0., z0, z1, .83)
    for i in range(13):
        z = z0 + i * .047
        iron.block(2.977, 3.163, -.015, 0., z, min(z + .016, z1), .82)


def _tube(s: _Surface, start: _Vec, end: _Vec, r0: float, r1: float, sides: int,
          ao: float = 1., *, caps: bool = False) -> None:
    delta = _sub(end, start)
    length = sqrt(_dot(delta, delta))
    axis = _mul(delta, 1 / length)
    u, v = _basis(axis)
    base = len(s.positions)
    for j in range(sides + 1):
        angle = tau * (j % sides) / sides
        radial = _add(_mul(u, cos(angle)), _mul(v, sin(angle)))
        normal = _unit(_add(radial, _mul(axis, (r0 - r1) / length)))
        arc = tau * (r0 + r1) * .5 * j / sides
        s.vertex(_add(start, _mul(radial, r0)), normal, (arc, 0.), ao)
        s.vertex(_add(end, _mul(radial, r1)), normal, (arc, length), ao)
        if j:
            q = base + 2 * j
            s.quad(q - 2, q, q + 1, q - 1)
    if caps:
        s.polygon([s.positions[base + 2 * j] for j in reversed(range(sides))], ao)
        s.polygon([s.positions[base + 2 * j + 1] for j in range(sides)], ao)


def _fencing(s: _Surfaces) -> None:
    iron, cement, clay = s[_IRON], s[_CONCRETE], s[_CLAY]
    for x0, x1 in ((_LOT_LEFT, 2.81), (5.25, _LOT_RIGHT)):
        cement.block(x0, x1, .628, .685, -6.989, -6.738, .95)
        for y in (.74, 1.27):
            iron.block(x0, x1, y, y + .025, -6.912, -6.882, .91)
        for i in range(ceil((x1 - x0) / .223)):
            x = x0 + (i + .5) * (x1 - x0) / ceil((x1 - x0) / .223)
            iron.block(x - .009, x + .009, .678, 1.32, -6.905, -6.888, .90)
    for x in (2.96, 5.10):
        cement.block(x - .167, x + .167, 1.396, 1.462, -7., -6.644, .98)

    # Portão com travessas, batente central e fecho sobre a chapa inferior.
    for y in (.623, 1.285):
        iron.block(3.105, 4.955, y, y + .038, -6.935, -6.859)
    for i in range(10):
        x = 3.115 + i * .203
        w = .037 if i in (0, 9) else .018
        iron.block(x - w / 2, x + w / 2, .635, 1.318, -6.928, -6.861, .87)
    for lo, hi in ((3.12, 4.017), (4.045, 4.94)):
        for y in (.102, .563):
            iron.block(lo, hi, y, y + .028, -6.822, -6.802, .76)
    iron.block(4.015, 4.045, .03, 1.318, -6.82, -6.787, .69)
    _tube(iron, (3.93, .97, -6.799), (4.14, .97, -6.799), .017, .017, 8, .89, caps=True)
    _tube(iron, (3.93, .97, -6.874), (3.93, .97, -6.798), .026, .020, 8, .87, caps=True)

    cement.block(-7., 12., 1.714, 1.79, 19.71, 20., .92)
    for x0, x1, top in ((-7., -6.73, 1.534), (11.73, 12., 1.43)):
        cement.block(x0, x1, top - .006, top + .066, -6.77, 19.71, .89, across=True)
    for x in (-6.53, -2.96, .63, 4.21, 7.79, 11.32):
        cement.block(x - .092, x + .092, -.015, 1.716, 19.667, 19.787, .87)
    # Juntas e perdas pontuais de reboco na face voltada ao pátio.
    for x0, count in ((-5.88, 5), (-1.97, 6), (5.92, 5), (9.77, 4)):
        for row in range(3):
            for i in range(count - row):
                x = x0 + .22 * (i + .5 * row)
                y = .082 + .104 * row + .009 * sin(i * 4. + row)
                z = 19.728 + .008 * cos(i + row)
                shade = .67 + .09 * sin(i * 2. + row)
                clay.polygon(((x + .207, y, z), (x, y, z),
                              (x, y + .081, z), (x + .207, y + .081, z)), shade)
                clay.polygon(((x, y + .081, z), (x, y + .081, 19.751),
                              (x + .207, y + .081, 19.751), (x + .207, y + .081, z)), shade)
    for x in (-5.36, -.72, 5.62, 9.23):
        cement.polygon(((x - .089, .405, 19.745), (x + .007, .72, 19.745),
                        (x + .069, .541, 19.745), (x + .092, .144, 19.745),
                        (x - .04, .148, 19.745)), .65)


def _roof(s: _Surfaces, roof: _Roof) -> None:
    """Telhado sobre a laje do segundo pavimento; meshes() leva cada um ao seu nível."""
    clay, iron, wood, plaster = s[_CLAY], s[_IRON], s[_WOOD], s[_PLASTER]
    x0, x1 = roof.x0, roof.x1
    left, right = round(x0 - roof.west, 3), round(x1 + roof.east, 3)
    # Encostado em um só lado, o telhado é uma água que desce para o lado livre.
    leaning = roof.front.wall != roof.back.wall
    sides = [(-1, roof.front), (1, roof.back)]
    if leaning:
        sides = [side for side in sides if not side[1].wall]
        ridge_z, depth = (roof.z0 if roof.front.wall else roof.z1), roof.z1 - roof.z0
    else:
        ridge_z, depth = (roof.z0 + roof.z1) / 2, (roof.z1 - roof.z0) / 2
    runs = [round(depth + edge.eave, 3) for _, edge in sides]
    eave, rise = 6.007, _PITCH * max(runs)
    if roof.low:
        rise = min(rise, _LOW_RISE)
    for (sign, (against, over)), run in zip(sides, runs):
        along_slope = hypot(1., rise / run)

        def at(x: float, d: float, h: float = 0.) -> _Vec:
            return x, eave + rise * (1 - d / run) + h, ridge_z + sign * d

        deck = (at(left, 0), at(right, 0), at(right, run), at(left, run))
        wood.polygon(deck if sign < 0 else deck[::-1], .74)
        # Fechamentos triangulares só acima da coroa das paredes.
        for x, face in ((x0, -1), (x1, 1)):
            z = ridge_z + sign * (run - over)
            gable = ((x, 5.94, ridge_z), (x, 5.94, z), at(x, 0))
            plaster.polygon(gable if sign * face < 0 else gable[::-1], .88)
            # A faixa inclinada fecha a pequena cunha entre o triângulo e o tabuleiro.
            wedge = (gable[1], at(x, run - over), gable[2])
            plaster.polygon(wedge if sign * face < 0 else wedge[::-1], .89)

        # Telha de encaixe: aba baixa, canal e rolo alto, repetidos com sobreposição.
        columns, courses = max(1, round((right - left) / .5245)), max(1, round(run / .5293))
        pitch = run / courses
        profile = ((0., .021), (.15, .032), (.34, .024), (.57, .018), (.78, .062), (.91, .064))
        rng = Random(109 if sign < 0 else 219)
        for i in range(courses):
            upper = max(0., i * pitch - .055)
            lower = (i + 1) * pitch
            for j in range(columns):
                width = (right - left) / columns
                tile = left + j * width
                ao = rng.uniform(.79, 1.)
                shift = rng.uniform(-.005, .005)
                base = len(clay.positions)
                for k, (u, h) in enumerate(profile):
                    p, q = profile[max(0, k - 1)], profile[min(k + 1, len(profile) - 1)]
                    dx = width * (q[0] - p[0])
                    cross_slope = (q[1] - p[1]) / dx
                    slope = -rise / run + (.029 - .006) / (lower - upper)
                    normal = _unit((-cross_slope, 1., -sign * slope))
                    x = tile + width * u
                    clay.vertex(at(x, upper, h + shift + .006), normal, (x, -sign * upper * along_slope), ao)
                    clay.vertex(at(x, lower, h + shift + .029), normal, (x, -sign * lower * along_slope), ao)
                    if k:
                        a = base + 2 * k - 2
                        if sign < 0:
                            clay.quad(a, a + 2, a + 3, a + 1)
                        else:
                            clay.quad(a, a + 1, a + 3, a + 2)
                if i == courses - 1:
                    # A fiada sobre a calha tem a testa exposta.
                    edge: tuple[int, int] | None = None
                    for k, (u, _) in enumerate(profile):
                        p = at(tile + u * width, lower, .012 + shift)
                        top = clay.positions[base + 2 * k + 1]
                        n = (0., 0., float(sign))
                        a = clay.vertex(p, n, (p[0], sign * p[1]), ao * .82)
                        b = clay.vertex(top, n, (top[0], sign * top[1]), ao * .88)
                        if edge:
                            prev_a, prev_b = edge
                            if sign > 0:
                                clay.quad(prev_a, a, b, prev_b)
                            else:
                                clay.quad(prev_a, prev_b, b, a)
                        edge = (a, b)

        # Testeira horizontal e arremates inclinados, todos sem colisão.
        ze = ridge_z + sign * run
        wall_z = roof.z0 if sign < 0 else roof.z1
        if over:
            wood.block(left, right, 5.944, eave + .025, ze - .024, ze + .024, .83)
            z0, z1 = sorted((ze, wall_z))
            wood.block(left, right, 5.944, 5.961, z0, z1, .86)
        if not against:
            top = at(left, abs(wall_z - ridge_z))[1]
            closure = (x0, 5.94, wall_z), (x1, 5.94, wall_z), (x1, top, wall_z), (x0, top, wall_z)
            plaster.polygon(closure if sign > 0 else closure[::-1], .86)
        for x, end, face, reach in ((left, x0, -1, roof.west), (right, x1, 1, roof.east)):
            a, b = sorted((x, x - .062 * face))
            outer = (at(a, run, .012), at(b, run, .012), at(b, 0, .012), at(a, 0, .012))
            wood.polygon(outer if sign > 0 else outer[::-1], .86, along=(1., 0., 0.))
            # Sem beiral lateral, a testeira fica à frente do oitão.
            edge_x = x if reach else x + .012 * face
            side = (at(edge_x, run, -.061), at(edge_x, 0, -.061), at(edge_x, 0, .012), at(edge_x, run, .012))
            wood.polygon(side if (face < 0) == (sign < 0) else side[::-1], .80)
            if reach:
                a, b = sorted((x, end))
                soffit = (at(a, run, -.056), at(b, run, -.056),
                          at(b, 0, -.056), at(a, 0, -.056))
                wood.polygon(soffit if sign < 0 else soffit[::-1], .83)
        if not over:
            continue

        # Seção dobrada da calha: fundo, aba externa e borda presa à testeira.
        gutter = ((-.018, .005), (.018, -.084), (.115, -.09), (.165, -.054), (.174, .015))
        for (d0, h0), (d1, h1) in zip(gutter, gutter[1:]):
            panel = ((left, eave + h0, ze + sign * d0), (right, eave + h0, ze + sign * d0),
                     (right, eave + h1, ze + sign * d1), (left, eave + h1, ze + sign * d1))
            iron.polygon(panel if sign < 0 else panel[::-1], .82)
            outside = tuple((p[0], p[1] - .008, p[2]) for p in reversed(panel))
            iron.polygon(outside if sign < 0 else outside[::-1], .75)
        for x, face in ((left, -1), (right, 1)):
            cap = tuple((x, eave + h, ze + sign * d) for d, h in gutter)
            iron.polygon(cap if sign * face < 0 else cap[::-1], .80)
        _tube(iron, (left, eave + .014, ze + sign * .174),
              (right, eave + .014, ze + sign * .174), .012, .012, 7, .87, caps=True)
        for j in range(int((right - left - .25) / .99) + 1):
            x = left + .25 + j * .99
            iron.block(x - .014, x + .014, eave - .091, eave - .076,
                       ze + (.01 if sign > 0 else -.119), ze + (.119 if sign > 0 else -.01), .71)

    crown = eave + rise + .033
    if leaning:
        # Rufo entre as telhas e a parede do pavimento de cima.
        iron.block(left, right, crown - .06, crown + .13, *_depth(ridge_z, sides[0][0], .002, .05), .85)
        return
    # Cumeeira curva em peças com anéis estreitos nas emendas.
    pieces = max(1, round((right - left) * 2))
    for j in range(pieces):
        a = left + (right - left) * j / pieces
        b = left + (right - left) * (j + 1) / pieces
        for start, end, radius in ((a, b - .032, .154), (b - .032, b, .166)):
            base = len(clay.positions)
            for k in range(9):
                angle = pi * k / 8
                y, z = sin(angle), cos(angle)
                n = (0., y, z)
                for x in (start, end):
                    clay.vertex((x, crown + radius * y, ridge_z + radius * z), n,
                                (x, radius * angle), .90 + .05 * sin(j * 3.7))
                if k:
                    q = base + 2 * k
                    clay.quad(q - 2, q - 1, q + 1, q)
    for x, radius, face in ((left, .154, -1), (right, .166, 1)):
        cap = [(x, crown + radius * sin(pi * k / 8), ridge_z + radius * cos(pi * k / 8))
               for k in range(9)]
        clay.polygon(cap if face < 0 else cap[::-1], .85)


def _depth(z: float, sign: int, a: float, b: float) -> tuple[float, float]:
    return (z + a, z + b) if sign > 0 else (z - b, z - a)


def _lamp(iron: _Surface, x: float, z: float, sign: int) -> None:
    # Arandelas centrais acima dos batentes, sem cruzar o vão das portas.
    iron.block(x - .100, x + .100, 2.222, 2.400, *_depth(z, sign, .002, .047), .81)
    iron.block(x - .142, x + .142, 2.364, 2.420, *_depth(z, sign, .041, .168), .93)
    iron.block(x - .130, x + .130, 2.209, 2.234, *_depth(z, sign, .041, .157), .82)
    for dx in (-.116, 0., .116):
        iron.block(x + dx - .008, x + dx + .008, 2.228, 2.368, *_depth(z, sign, .137, .151), .78)


def _downpipe(s: _Surfaces, x: float, z: float, sign: int, lift: float, base: float) -> None:
    # Desce da calha pelo canto livre da parede, fora de portas e janelas.
    iron = s[_IRON]
    x -= .18
    line = z + sign * .107
    head, foot = (x, 5.48 + lift, line), (x, base + .24, line)
    gutter, bend = (x, 5.94 + lift, z + sign * .46), (x, 5.71 + lift, z + sign * .46)
    for a, b in ((gutter, bend), (bend, head), (head, foot)):
        _tube(iron, a, b, .039, .039, 9, .85)
    marks = [y for y in (1.32, 2.47, 3.65, 4.85, 6.05, 7.25, 8.45, 9.65, 10.85, 12.05, 13.25)
             if base + .9 < y < head[1] - .5]
    for y in (base + .28, *marks, 5.46 + lift):
        _tube(iron, (x, y, line), (x, y + .054, line), .047, .047, 9, .78)
    _tube(iron, foot, (x - .16, base + .105, line), .043, .042, 9, .74, caps=True)
    if not base:
        # Pequeno espalhador de água, baixo e fora da passagem das portas.
        s[_PLASTER].block(x - .39, x + .09, -.008, .022, *_depth(z, sign, .036, .23), .71)


def _facade(s: _Surfaces, outlines: _Outlines, roofs: Sequence[tuple[int, _Roof]], entrances) -> None:
    pipes = []
    for level, roof in roofs:
        for sign, edge, z in ((-1, roof.front, roof.z0), (1, roof.back, roof.z1)):
            if edge.eave and roof.west:
                # Sobre um pavimento mais largo, a água cai no telhado dele.
                spot = roof.x0 - .23, z + sign * .107 - .05, roof.x0 - .13, z + sign * .107 + .05
                under = [k for k in range(level) if any(_overlap(spot, rect) for rect in outlines[k])]
                pipes.append((roof.x0, z, sign, 3 * (level - 1), 3. * under[-1] + 3.1 if under else 0.))
    for entrance, pipe in zip_longest(entrances, pipes):
        if entrance:
            _lamp(s[_IRON], *entrance)
        if pipe:
            _downpipe(s, *pipe)


def _pot(s: _Surfaces, x: float, z: float, radius: float, h: float, *,
         floor: float = 0., sides: int = 13) -> None:
    clay = s[_CLAY]
    profile = ((.79, .005), (.84, .045), (.86, .16), (.94, .78),
               (1., .81), (1.015, .97), (.98, 1.), (.88, 1.), (.855, .82), (.793, .69))
    stride = sides + 1
    base = len(clay.positions)
    distance = 0.
    for i, (r, y) in enumerate(profile):
        if i:
            prev = profile[i - 1]
            distance += hypot((r - prev[0]) * radius, (y - prev[1]) * h)
        a, b = profile[max(0, i - 1)], profile[min(len(profile) - 1, i + 1)]
        normal_r, normal_y = _unit(((b[1] - a[1]) * h, (a[0] - b[0]) * radius, 0.))[:2]
        for j in range(stride):
            angle = tau * (j % sides) / sides
            dx, dz = cos(angle), -sin(angle)
            q = clay.vertex((x + radius * r * dx, floor + h * y, z + radius * r * dz),
                            (normal_r * dx, normal_y, normal_r * dz),
                            (radius * tau * j / sides, distance), .77 + .20 * min(1., y))
            if i and j:
                clay.quad(q - stride - 1, q - stride, q, q - 1)
    y = floor + .81 * h
    soil = [(x + .855 * radius * cos(tau * j / sides), y,
             z - .855 * radius * sin(tau * j / sides)) for j in range(sides)]
    s[_EARTH].polygon(soil, .81)


def _bed_border(s: _Surfaces) -> None:
    # Segmentos alternados indicam tijolos individuais, sem colidir fora do canteiro.
    clay = s[_CLAY]
    for (x0, z0), (x1, z1) in zip(_BED_EDGE, (*_BED_EDGE[1:], _BED_EDGE[0])):
        length = hypot(x1 - x0, z1 - z0)
        dx, dz = (x1 - x0) / length, (z1 - z0) / length
        count = ceil(length / .25)
        for i in range(count):
            a = i * length / count + .006
            b = (i + 1) * length / count - .006
            coords = ((x0 + a * dx, z0 + a * dz), (x0 + b * dx, z0 + b * dz))
            y = .206 + .008 * sin(x0 * 10 + z0 * 4 + i * 3.2)
            shadow = .83 + .10 * cos(z0 * 7 + i * 13.)
            if dx:
                (lo, zz), (hi, _) = sorted(coords)
                clay.block(lo, hi, .124, y, zz - .055, zz + .055, shadow)
            else:
                (xx, lo), (_, hi) = sorted(coords)
                clay.block(xx - .055, xx + .055, .124, y, lo, hi, shadow)


def _leaf(s: _Surface, start: _Vec, end: _Vec, width: float, bend: float,
          roll: float, ao: float) -> None:
    delta = _sub(end, start)
    axis = _unit(delta)
    u, v = _basis(axis)
    side = _add(_mul(u, cos(roll)), _mul(v, sin(roll)))
    up = _cross(axis, side)
    mid = _add(start, _mul(delta, .46))
    ridge = _add(mid, _mul(up, bend))
    points = (start, _add(mid, _mul(side, width)), end, _add(mid, _mul(side, -width)), ridge)
    length = sqrt(_dot(delta, delta))
    uv = ((-.5 * width, 0.), (-width, .46 * length), (0., length),
          (width, .46 * length), (0., .46 * length))
    for sign in (-1, 1):
        normal = _mul(up, sign)
        base = len(s.positions)
        for i, (p, tex) in enumerate(zip(points, uv)):
            s.vertex(p, normal, tex if sign > 0 else (-tex[0], tex[1]),
                     ao * (.92 if i == 0 else 1.) * (.76 if sign < 0 else 1.))
        for j in range(4):
            a, b = base + j, base + (j + 1) % 4
            s.faces.append((a, b, base + 4) if sign < 0 else (b, a, base + 4))


def _tuft(s: _Surfaces, p: _Vec, spread: float, height: float, count: int, rng: Random) -> None:
    for i in range(count):
        angle = i * 2.399963 + rng.uniform(-.35, .35)
        arm = rng.uniform(.34, 1.)
        dx, dz = cos(angle), sin(angle)
        tip = _add(p, (spread * dx * arm, height * rng.uniform(.44, 1.), spread * dz * arm))
        start = _add(p, (.05 * dx, 0., .05 * dz))
        _leaf(s[_LEAF], start, tip, spread * rng.uniform(.09, .17),
              spread * rng.uniform(.038, .10), rng.uniform(-.65, .65), rng.uniform(.75, 1.))


def _canopy(s: _Surfaces, center: _Vec, radii: _Vec, count: int, length: float, rng: Random) -> None:
    # Pontas e folhas orientadas em 3D, sem cartões dependentes da perspectiva.
    for i in range(count):
        angle = i * 2.399963 + rng.uniform(-.19, .19)
        y = 1. - 2. * (i + .5) / count
        horizontal = sqrt(1. - y * y)
        radial = rng.uniform(.48, 1.)
        p = _add(center, (radii[0] * cos(angle) * horizontal * radial, radii[1] * y * radial,
                          radii[2] * sin(angle) * horizontal * radial))
        heading = angle + rng.uniform(-.85, .85)
        reach = length * rng.uniform(.51, 1.)
        tip = _add(p, (cos(heading) * reach, reach * rng.uniform(-.76, .6), sin(heading) * reach))
        _leaf(s[_LEAF], p, tip, reach * rng.uniform(.16, .31), reach * .17,
              rng.uniform(-1.4, 1.4), rng.uniform(.63, .98))


def _shrub(s: _Surfaces, rng: Random) -> None:
    for i, (x, z) in enumerate(((-1.88, -3.61), (-1.56, -3.75), (-1.12, -3.70), (-.58, -3.60),
                                (-.08, -3.78), (.51, -3.66), (2.21, -3.90), (2.37, -3.71))):
        _tuft(s, (x, .16, z), .22 + .023 * i, .26 + .027 * (i % 4), 7, rng)
    root = (1.36, .14, -3.81)
    for tip, scale in (((1.28, .86, -3.96), 1.), ((1.55, 1.18, -3.83), .88),
                       ((1.22, .74, -3.63), .68), ((1.69, .77, -3.96), .82)):
        _tube(s[_BARK], root, tip, .036, .010, 6, .81)
        _canopy(s, tip, (.24 * scale, .26 * scale, .28 * scale), 26, .19 * scale, rng)


def _tree(s: _Surfaces, rng: Random) -> None:
    # Fuste estreito diante da fachada lateral; a copa não tem AABB própria.
    bark = s[_BARK]
    points = ((_TREE_X, -.017, _TREE_Z), (_TREE_X - .012, .87, _TREE_Z + .009),
              (_TREE_X - .072, 1.89, _TREE_Z + .066), (-4.57, 2.87, .78), (-4.55, 3.93, .91))
    radii = (.211, .173, .111, .061, .013)
    for i, (a, b) in enumerate(zip(points, points[1:])):
        _tube(bark, a, b, radii[i], radii[i + 1], 9, .91)
    for angle in (.31, 2.7, 4.47):
        p = (_TREE_X + cos(angle) * .29, .028, _TREE_Z + sin(angle) * .29)
        _tube(bark, (_TREE_X, .19, _TREE_Z), p, .073, .014, 7, .79)
    limbs = ((2, (-5.29, 2.72, .56), (-5.69, 3.23, .24)),
             (2, (-4.27, 2.52, 1.24), (-3.97, 3.04, 1.54)),
             (3, (-4.77, 3.18, 1.41), (-4.82, 3.55, 1.75)),
             (3, (-4.31, 3.34, .35), (-4.08, 3.74, .23)),
             (3, (-4.96, 3.61, .60), (-5.15, 4.08, .62)))
    for i, mid, tip in limbs:
        _tube(bark, points[i], mid, .067, .038, 8, .88)
        _tube(bark, mid, tip, .039, .009, 7, .89)
        twig = _add(mid, (-.12, .29, .27))
        _tube(bark, mid, twig, .028, .007, 6, .90)
        _canopy(s, tip, (.48, .43, .50), 31, .24, rng)
        _canopy(s, twig, (.36, .33, .39), 18, .21, rng)
    _canopy(s, points[-1], (.53, .45, .47), 35, .23, rng)


def _plants(s: _Surfaces, site: _Site) -> None:
    rng = Random(8701)
    if site.bed:
        _bed_border(s)
    for x, z, radius, height in site.pots:
        _pot(s, x, z, radius, height)
        _tuft(s, (x, .81 * height, z), 1.64 * radius, 2.45 * height, 15, rng)
    if site.bed:
        _shrub(s, rng)
    if site.tree:
        _tree(s, rng)
    for i in range(9):
        x = -6.48 + .36 * (i % 3)
        z = -5.62 + .26 * i
        _tuft(s, (x, 0., z), .12, .19, 4, rng)
    for x, z in site.weeds:
        _tuft(s, (x, 0., z), .17, .22, 5, rng)


def _bench(s: _Surfaces) -> None:
    wood, iron = s[_WOOD], s[_IRON]
    for x in (5.89, 7.39):
        for z in (16.18, 16.61):
            wood.block(x - .043, x + .043, .033, .707, z - .043, z + .043, .91)
            iron.block(x - .047, x + .047, -.007, .046, z - .047, z + .047, .77)
        wood.block(x - .043, x + .043, .155, .227, 16.18, 16.61, .86, across=True)
    for z in (16.192, 16.624):
        wood.block(5.81, 7.485, .578, .680, z - .029, z + .029, .88)
    for i in range(5):
        z = 16.108 + i * .122
        wood.block(5.82, 7.48, .219, .249, z, z + .105, .83)
    # Tábuas apoiadas na travessa sólida, com juntas reais entre as peças.
    for i in range(4):
        z = 16.09 + i * .16
        wood.block(5.78, 7.52, .739, .77, z, z + .151, .91 + .052 * sin(i * 2.4))
    rng = Random(6790)
    for x, z, r in ((6.43, 16.46, .097), (6.70, 16.47, .083), (7.17, 16.38, .113)):
        _pot(s, x, z, r, .144, floor=.77, sides=9)
        _tuft(s, (x, .886, z), r * 1.11, r * 1.8, 5, rng)
    _tube(iron, (5.98, .79, 16.51), (6.28, .79, 16.57), .019, .014, 8, .87, caps=True)
    wood.block(6.21, 6.32, .771, .812, 16.549, 16.584, .93)


def _clothesline(s: _Surfaces) -> None:
    wood, iron, cloth = s[_WOOD], s[_IRON], s[_IVORY]
    # Dois fios baixos no meio do vão, acima da altura de passagem.
    for z in (16.57, 18.83):
        iron.block(-3.26, -2.10, 2.325, 2.378, z - .025, z + .025, .87)
        for x in (-3.25, -2.11):
            _tube(iron, (x, 2.31, z), (x, 2.383, z), .022, .022, 8, .84, caps=True)
    def wire_y(z: float) -> float:
        t = (z - 16.57) / (18.83 - 16.57)
        return 2.36 - .084 * 4. * t * (1. - t)

    for x in (-3.25, -2.11):
        for j in range(10):
            a = 16.57 + j * .226
            b = a + .226
            _tube(iron, (x, wire_y(a), a), (x, wire_y(b), b), .006, .006, 6, .9)
        for z in (16.83, 17.24, 17.82, 18.46):
            y = wire_y(z)
            wood.block(x - .017, x - .003, y - .045, y + .039, z - .010, z + .010, .96)
            wood.block(x + .003, x + .017, y - .042, y + .037, z - .010, z + .010, .92)
            _tube(iron, (x - .02, y - .004, z), (x + .02, y - .004, z), .006, .006, 6, .86, caps=True)
    for sign in (-1, 1):
        x = -3.25
        base = len(cloth.positions)
        for i in range(13):
            t = i / 12
            z = 17.21 + .64 * t
            fold = sin(t * tau * 3. + .38)
            for j in range(7):
                v = j / 6
                y = wire_y(z) - .014 - v * (.64 + .022 * cos(t * tau + .2))
                xx = x + sign * (.011 + .035 * v) + (.008 + .020 * v) * fold
                slope = (.008 + .020 * v) * cos(t * tau * 3. + .38) * (tau * 3. / .64)
                q = cloth.vertex((xx, y, z), _unit((float(sign), 0., -sign * slope)),
                                 (-sign * (z - 17.21), -v * .64), .87 + .10 * abs(fold))
                if i and j:
                    a = base + (i - 1) * 7 + j - 1
                    cloth.quad(a, a + 1, q, q - 1) if sign < 0 else cloth.quad(a, q - 1, q, a + 1)


def meshes(make_mesh: _Baker[_Mesh], layers: Mapping[str, int], outlines: _Outlines, entrances) -> list[_Mesh]:
    """Entrega uma malha estática por material no contrato do empacotador."""
    surfaces = {name: _Surface() for name in (*MATERIALS, _WOOD, _PLASTER, _BARK, _IVORY)}
    site, roofs = _site(outlines, entrances), _all_roofs(outlines)
    _paving(surfaces, site)
    _fencing(surfaces)
    for level, roof in roofs:
        start = {name: len(s.positions) for name, s in surfaces.items()}
        _roof(surfaces, roof)
        if level != 1:
            for name, s in surfaces.items():
                s.positions[start[name]:] = [(x, y + 3 * (level - 1), z) for x, y, z in s.positions[start[name]:]]
    _facade(surfaces, outlines, roofs, entrances)
    _plants(surfaces, site)
    if site.bench:
        _bench(surfaces)
    if site.line:
        _clothesline(surfaces)
    return [make_mesh(s.positions, s.normals, s.uv, layers[name], s.ao, s.faces)
            for name, s in surfaces.items()]
