"""Geometria métrica do lote dos Venn; sólidos são as caixas de build()."""

from collections.abc import Callable, Mapping, Sequence
from dataclasses import dataclass, field
from math import ceil, cos, hypot, pi, sin, sqrt, tau
from random import Random
from typing import TypeVar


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
_HOUSE_LEFT, _HOUSE_RIGHT, _FRONT, _REAR = -2.54, 7.54, -.78, 13.30
_APRON_END = 15.60
_BED = ((-2.18, -1.53, -4.08, -3.03), (-1.53, .75, -4.26, -3.03),
        (.75, 2.59, -4.46, -3.23))
_BED_EDGE = ((-2.18, -4.08), (-1.53, -4.08), (-1.53, -4.26), (.75, -4.26),
             (.75, -4.46), (2.59, -4.46), (2.59, -3.23), (.75, -3.23),
             (.75, -3.03), (-2.18, -3.03))
_TREE_X, _TREE_Z = -4.69, .65
_FRONT_POTS = ((-.57, -1.66, .29, .49), (1.16, -1.77, .24, .37))
_BACK_POTS = ((7.95, 17.01, .32, .52), (8.63, 17.14, .27, .42), (8.36, 17.80, .24, .36))

_Vec = tuple[float, float, float]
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


def build(entrances) -> tuple[list[_Box], list[dict]]:
    """Devolve as caixas do lote; toda a geometria é original, sem assets."""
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

    for x0, x1, z0, z1 in _BED:
        _box(boxes, _EARTH, x0, x1, -.03, .16, z0, z1)
    _box(boxes, _BARK, _TREE_X - .10, _TREE_X + .10, -.03, .82, _TREE_Z - .10, _TREE_Z + .10)
    for x, z, radius, height in (*_FRONT_POTS, *_BACK_POTS, (-3.36, 2.25, .28, .41)):
        # Núcleo dentro da cerâmica, abaixo do fundo falso de terra.
        d = radius * .54
        _box(boxes, _CLAY, x - d, x + d, .005, height * .78, z - d, z + d)
    _box(boxes, _WOOD, 5.78, 7.52, .68, .740, 16.09, 16.73)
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


def _paving(s: _Surfaces) -> None:
    earth = s[_EARTH]
    # Trilhas mais compactadas junto às laterais, sem sobrepor o solo adjacente.
    for x0, x1, shade in ((_LOT_LEFT, -6.04, .89), (-6.04, -5.28, .98),
                          (-5.28, _HOUSE_LEFT, .92), (_HOUSE_RIGHT, 8.31, .92),
                          (8.31, 9.61, .98), (9.61, _LOT_RIGHT, .91)):
        _ground(earth, x0, x1, _FRONT, _REAR, ao=shade, sample=.86)
    # As faixas frontal e traseira encostam no perímetro da casa sem avançar sob ele.
    for x0, x1, z0, z1 in ((_LOT_LEFT, 2.96, _STREET, _FRONT), (4.88, _LOT_RIGHT, _STREET, _FRONT),
                           (2.96, 3.18, _STREET, -2.12), (2.96, 3.18, -1.54, _FRONT),
                           (_LOT_LEFT, -4.88, _REAR, _APRON_END), (10.6, _LOT_RIGHT, _REAR, _APRON_END),
                           (_LOT_LEFT, 2.98, _APRON_END, _BACK), (4.38, _LOT_RIGHT, _APRON_END, _BACK)):
        _ground(earth, x0, x1, z0, z1, ao=.96, sample=.93)
    _slabs(s, 3.18, 4.88, (_STREET, -6.05, -5.11, -4.16, -3.22, -2.28, -1.39, _FRONT), .016)
    for lo, hi in ((-4.88, -1.86), (-1.848, 1.11), (1.122, 4.89), (4.902, 7.77), (7.782, 10.60)):
        _slabs(s, lo, hi, (_REAR, 14.53, _APRON_END), .011)
        if hi < 10.60:
            _ground(earth, hi, hi + .012, _REAR, _APRON_END, y=-.007, ao=.70)
    # Placas descontínuas além do cimentado, alternadas com terra batida.
    for i, (a, b) in enumerate(zip((15.60, 16.32, 16.57, 17.23, 17.51, 18.21, 18.5),
                                   (16.32, 16.57, 17.23, 17.51, 18.21, 18.5, 20.))):
        _ground(s[_CONCRETE] if i in (0, 2, 4) else earth, 2.98, 4.38, a, b,
                ao=.92, sample=.60)
    # Canaleta ao lado das placas: grelha nivelada e fundo rebaixado, ambos transitáveis.
    _ground(earth, 2.96, 3.18, -2.12, -1.54, y=-.032, ao=.50)
    iron = s[_IRON]
    for x in (2.96, 3.164):
        iron.block(x, x + .016, -.033, 0., -2.12, -1.54, .83)
    for i in range(13):
        z = -2.12 + i * .047
        iron.block(2.977, 3.163, -.015, 0., z, min(z + .016, -1.54), .82)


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


def _roof(s: _Surfaces) -> None:
    clay, iron, wood, plaster = s[_CLAY], s[_IRON], s[_WOOD], s[_PLASTER]
    left, right = -2.87, 7.62
    ridge_z = (_FRONT + _REAR) / 2
    run, eave, rise = 7.41, 6.007, 2.18
    along_slope = hypot(1., rise / run)
    for sign in (-1, 1):
        def at(x: float, d: float, h: float = 0.) -> _Vec:
            return x, eave + rise * (1 - d / run) + h, ridge_z + sign * d

        deck = (at(left, 0), at(right, 0), at(right, run), at(left, run))
        wood.polygon(deck if sign < 0 else deck[::-1], .74)
        # Fechamentos triangulares só acima da coroa das paredes.
        for x, face in ((_HOUSE_LEFT, -1), (_HOUSE_RIGHT, 1)):
            z = ridge_z + sign * (run - .37)
            gable = ((x, 5.94, ridge_z), (x, 5.94, z), at(x, 0))
            plaster.polygon(gable if sign * face < 0 else gable[::-1], .88)
            # A faixa inclinada fecha a pequena cunha entre o triângulo e o tabuleiro.
            wedge = (gable[1], at(x, run - .37), gable[2])
            plaster.polygon(wedge if sign * face < 0 else wedge[::-1], .89)

        # Telha de encaixe: aba baixa, canal e rolo alto, repetidos com sobreposição.
        columns, courses = 20, 14
        pitch = run / courses
        profile = ((0., .021), (.15, .032), (.34, .024), (.57, .018), (.78, .062), (.91, .064))
        rng = Random(109 if sign < 0 else 219)
        for i in range(courses):
            upper = max(0., i * pitch - .055)
            lower = (i + 1) * pitch
            for j in range(columns):
                width = (right - left) / columns
                x0 = left + j * width
                ao = rng.uniform(.79, 1.)
                shift = rng.uniform(-.005, .005)
                base = len(clay.positions)
                for k, (u, h) in enumerate(profile):
                    p, q = profile[max(0, k - 1)], profile[min(k + 1, len(profile) - 1)]
                    dx = width * (q[0] - p[0])
                    cross_slope = (q[1] - p[1]) / dx
                    slope = -rise / run + (.029 - .006) / (lower - upper)
                    normal = _unit((-cross_slope, 1., -sign * slope))
                    x = x0 + width * u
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
                        p = at(x0 + u * width, lower, .012 + shift)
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
        wood.block(left, right, 5.944, eave + .025, ze - .024, ze + .024, .83)
        wall_z = _FRONT if sign < 0 else _REAR
        z0, z1 = sorted((ze, wall_z))
        wood.block(left, right, 5.944, 5.961, z0, z1, .86)
        top = at(left, abs(wall_z - ridge_z))[1]
        closure = ((_HOUSE_LEFT, 5.94, wall_z), (_HOUSE_RIGHT, 5.94, wall_z),
                   (_HOUSE_RIGHT, top, wall_z), (_HOUSE_LEFT, top, wall_z))
        plaster.polygon(closure if sign > 0 else closure[::-1], .86)
        for x in (left, right):
            other = x + (.062 if x == left else -.062)
            a, b = sorted((x, other))
            outer = (at(a, run, .012), at(b, run, .012), at(b, 0, .012), at(a, 0, .012))
            wood.polygon(outer if sign > 0 else outer[::-1], .86, along=(1., 0., 0.))
            edge_x = a if x == left else b
            side = (at(edge_x, run, -.061), at(edge_x, 0, -.061), at(edge_x, 0, .012), at(edge_x, run, .012))
            wood.polygon(side if (x == left) == (sign < 0) else side[::-1], .80)
            a, b = sorted((x, _HOUSE_LEFT if x == left else _HOUSE_RIGHT))
            soffit = (at(a, run, -.056), at(b, run, -.056),
                      at(b, 0, -.056), at(a, 0, -.056))
            wood.polygon(soffit if sign < 0 else soffit[::-1], .83)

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
        for j in range(11):
            x = left + .25 + j * .99
            iron.block(x - .014, x + .014, eave - .091, eave - .076,
                       ze + (.01 if sign > 0 else -.119), ze + (.119 if sign > 0 else -.01), .71)

    # Cumeeira curva em peças com anéis estreitos nas emendas.
    crown = eave + rise + .033
    for j in range(21):
        a = left + (right - left) * j / 21
        b = left + (right - left) * (j + 1) / 21
        for x0, x1, radius in ((a, b - .032, .154), (b - .032, b, .166)):
            base = len(clay.positions)
            for k in range(9):
                angle = pi * k / 8
                y, z = sin(angle), cos(angle)
                n = (0., y, z)
                for x in (x0, x1):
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


def _facade(s: _Surfaces, entrances) -> None:
    iron, plaster = s[_IRON], s[_PLASTER]
    for x, z, sign in entrances:
        # Arandelas centrais acima dos batentes, sem cruzar o vão das portas.
        iron.block(x - .100, x + .100, 2.222, 2.400, *_depth(z, sign, .002, .047), .81)
        iron.block(x - .142, x + .142, 2.364, 2.420, *_depth(z, sign, .041, .168), .93)
        iron.block(x - .130, x + .130, 2.209, 2.234, *_depth(z, sign, .041, .157), .82)
        for dx in (-.116, 0., .116):
            iron.block(x + dx - .008, x + dx + .008, 2.228, 2.368, *_depth(z, sign, .137, .151), .78)
        # Ralo de descida fora da projeção horizontal das paredes e vãos.
        g = (_HOUSE_LEFT - .18, 5.94, z + sign * .46)
        bend = (g[0], 5.71, g[2])
        head = (g[0], 5.48, z + sign * .107)
        foot = (head[0], .24, head[2])
        outlet = (g[0] - .16, .105, head[2])
        for a, b in ((g, bend), (bend, head), (head, foot)):
            _tube(iron, a, b, .039, .039, 9, .85)
        for y in (.28, 1.32, 2.47, 3.65, 4.85, 5.46):
            _tube(iron, (head[0], y, head[2]), (head[0], y + .054, head[2]), .047, .047, 9, .78)
        _tube(iron, foot, outlet, .043, .042, 9, .74, caps=True)
        # Pequeno espalhador de água, baixo e fora da passagem das portas.
        z0, z1 = _depth(z, sign, .036, .23)
        plaster.block(g[0] - .39, g[0] + .09, -.008, .022, z0, z1, .71)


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


def _plants(s: _Surfaces) -> None:
    rng = Random(8701)
    _bed_border(s)
    for x, z, radius, height in (*_FRONT_POTS, *_BACK_POTS, (-3.36, 2.25, .28, .41)):
        _pot(s, x, z, radius, height)
        _tuft(s, (x, .81 * height, z), 1.64 * radius, 2.45 * height, 15, rng)
    for i, (x, z) in enumerate(((-1.88, -3.61), (-1.56, -3.75), (-1.12, -3.70), (-.58, -3.60),
                                (-.08, -3.78), (.51, -3.66), (2.21, -3.90), (2.37, -3.71))):
        _tuft(s, (x, .16, z), .22 + .023 * i, .26 + .027 * (i % 4), 7, rng)
    root = (1.36, .14, -3.81)
    for tip, scale in (((1.28, .86, -3.96), 1.), ((1.55, 1.18, -3.83), .88),
                       ((1.22, .74, -3.63), .68), ((1.69, .77, -3.96), .82)):
        _tube(s[_BARK], root, tip, .036, .010, 6, .81)
        _canopy(s, tip, (.24 * scale, .26 * scale, .28 * scale), 26, .19 * scale, rng)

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
    for i in range(9):
        x = -6.48 + .36 * (i % 3)
        z = -5.62 + .26 * i
        _tuft(s, (x, 0., z), .12, .19, 4, rng)
    for x, z in ((-6.48, 3.73), (-6.32, 8.74), (-6.42, 12.02),
                 (11.29, .14), (11.36, 3.45), (11.19, 9.10), (11.35, 12.58)):
        _tuft(s, (x, 0., z), .17, .22, 5, rng)


def _yard(s: _Surfaces) -> None:
    wood, iron, cloth = s[_WOOD], s[_IRON], s[_IVORY]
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


def meshes(make_mesh: _Baker[_Mesh], layers: Mapping[str, int], entrances, roof_offset: float = 0.) -> list[_Mesh]:
    """Entrega uma malha estática por material no contrato do empacotador."""
    surfaces = {name: _Surface() for name in (*MATERIALS, _WOOD, _PLASTER, _BARK, _IVORY)}
    _paving(surfaces)
    _fencing(surfaces)
    if roof_offset:
        start = {name: len(s.positions) for name, s in surfaces.items()}
        _roof(surfaces)
        for name, s in surfaces.items():
            for i in range(start[name], len(s.positions)):
                x, y, z = s.positions[i]
                s.positions[i] = (x, y + roof_offset, z)
    else:
        _roof(surfaces)
    _facade(surfaces, entrances)
    _plants(surfaces)
    _yard(surfaces)
    return [make_mesh(s.positions, s.normals, s.uv, layers[name], s.ao, s.faces)
            for name, s in surfaces.items()]
