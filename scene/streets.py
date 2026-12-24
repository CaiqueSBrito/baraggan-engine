"""Ruas do bairro: pista, calçada, faixas, postes com fios e luz, árvores e carros parados.

Uma rua é um lote do arquivo com `classification: street`: centro em `position` e, em `size`,
as medidas em X e Z; o lado maior é o comprimento. Tudo aqui está em coordenadas do bairro."""
from collections import defaultdict
from math import cos, sin, tau
from random import Random
from typing import NamedTuple

import grounds
import scenery
from grounds import _tube
from scenery import DETAIL, Model, place, turned, world_box
from structure import Invalid, carve, number, vector


ASPHALT = 'grounds_asphalt'
MATERIALS = {ASPHALT: {'color': [58, 60, 61], 'roughness': .9, 'metalness': 0, 'pattern': 'plaster'}}
WIDTH, SIDEWALK = 6., 1.8
PROPS = {'lamps': 'Postes e luz', 'trees': 'Árvores', 'cars': 'Carros parados'}
# Campo: (padrão, mínimo, máximo). O passo é a distância entre postes e entre árvores, em metros.
CONTROLS = {'sidewalk': (SIDEWALK, 0, 6), 'spacing': (26., 8, 80), 'power': (15., 0, 200), 'range': (12., 2, 40),
            'planting': (13., 4, 60)}
LAMP_COLOR = 1., .60, .27
FIELDS = 'name', *CONTROLS, 'color', *PROPS
_LEVEL = -.045  # Um meio-fio mais alto deixaria os pés de quem atravessa no ar.
_CONCRETE, _IRON, _EARTH, _DARK = grounds._CONCRETE, grounds._IRON, grounds._EARTH, 'frame_recess'
_PAINT, _STRIPE = 'paint_ochre', 'limewash'
_SPAN = 44.  # Maior vão de fio.
_CARS = 'grounds_clay', 'pickup_enamel', 'limewash', 'paint_slate', 'paint_moss'


class Street(NamedTuple):
    id: str
    name: str
    x: float
    z: float
    length: float
    width: float
    turn: int  # 0 ao longo de X; 1 ao longo de Z.
    sidewalk: float
    spacing: float
    power: float
    range: float
    planting: float
    color: tuple
    props: frozenset

    def rect(self, along, across):
        """Retângulo centrado na rua com meias medidas ao longo e através dela."""
        a, b = (along, across) if self.turn == 0 else (across, along)
        return self.x-a, self.z-b, self.x+a, self.z+b

    def part(self, s0, s1, t0, t1):
        """Retângulo do trecho local (ao longo, através)."""
        x0, x1, _, _, z0, z1 = world_box((s0, s1, 0., 0., t0, t1), self.x, self.z, self.turn)
        return x0, z0, x1, z1

    def point(self, s, t):
        u, v = turned(s, t, self.turn)
        return self.x+u, self.z+v

    def local(self, rect):
        x0, z0, x1, z1 = rect
        (a, c), (b, d) = (turned(x-self.x, z-self.z, -self.turn) for x, z in ((x0, z0), (x1, z1)))
        return min(a, b), max(a, b), min(c, d), max(c, d)


def street(identifier, fields):
    x, _, z = fields['position']
    w, d = fields['size'][0], fields['size'][2]
    return Street(identifier, fields.get('name', ''), x, z, max(w, d), min(w, d), int(d > w),
                  *(fields.get(name, default) for name, (default, *_) in CONTROLS.items()),
                  tuple(fields.get('color', LAMP_COLOR)), frozenset(prop for prop in PROPS if fields.get(prop, True)))


def validate(identifier, spec):
    w, _, d = spec['size']
    if abs(w-d) < 1.:
        raise Invalid(identifier, 'size', 'rua sem direção', 'O comprimento precisa passar da largura em pelo menos 1 m')
    if not 3. <= min(w, d) <= 16.:
        raise Invalid(identifier, 'size', 'largura da pista fora do intervalo', 'Use de 3 a 16 m')
    if max(w, d) > 600.:
        raise Invalid(identifier, 'size', 'rua longa demais', 'Use até 600 m')
    for name, (default, low, high) in CONTROLS.items():
        if not low <= number(spec.get(name, default), identifier, name) <= high:
            raise Invalid(identifier, name, 'valor fora do intervalo', f'Use de {low} a {high}')
    if not all(0 <= channel <= 1 for channel in vector(spec.get('color', LAMP_COLOR), identifier, 'color')):
        raise Invalid(identifier, 'color', 'cor inválida', 'Use três valores de 0 a 1')
    if not isinstance(spec.get('name', ''), str) or len(spec.get('name', '')) > 48:
        raise Invalid(identifier, 'name', 'nome inválido', 'Use um texto de até 48 letras')
    for prop in PROPS:
        if type(spec.get(prop, True)) is not bool:
            raise Invalid(identifier, prop, 'opção inválida', 'Use true ou false')


def _touch(a, b, slack=0.):
    return a[0] < b[2]+slack and b[0]-slack < a[2] and a[1] < b[3]+slack and b[1]-slack < a[3]


def _reach(road, others):
    """Quanto a rua avança em cada ponta para fechar a esquina com a que ela encontra."""
    grow = [(0., 0.), (0., 0.)]
    for other in others:
        if other.turn == road.turn:
            continue
        for end, sign in enumerate((-1, 1)):
            x, z = road.point(sign*road.length/2, 0.)
            if _touch((x, z, x, z), other.rect(other.length/2+road.width, other.width/2+other.sidewalk), .01):
                grow[end] = max(grow[end], (other.width/2, other.sidewalk))
    return grow


def layout(streets):
    """Pistas e calçadas de cada rua, já fechadas nas esquinas: ({id: rect}, {id: [rect, rect]})."""
    roads, walks = {}, {}
    for road in streets:
        (a, pa), (b, pb) = _reach(road, [other for other in streets if other is not road])
        half, edge = road.length/2, road.width/2
        roads[road.id] = road.part(-half-a, half+b, -edge, edge)
        walks[road.id] = [road.part(-half-a-pa, half+b+pb, *sorted((sign*edge, sign*(edge+road.sidewalk))))
                          for sign in (-1, 1)] if road.sidewalk else []
    return roads, walks


def paving(streets):
    """Superfícies sem sobreposição: calçadas e pistas."""
    roads, walks = layout(streets)
    asphalt, taken = [], []
    for road in streets:
        asphalt.extend((road, part) for part in carve(roads[road.id], taken))
        taken.append(roads[road.id])
    stone = []
    for road in streets:
        for walk in walks[road.id]:
            stone.extend((road, part) for part in carve(walk, taken))
            taken.append(walk)
    return asphalt, stone


def _crossings(road, streets):
    """Trechos locais ocupados pelos cruzamentos, com as calçadas da outra rua."""
    spans = []
    mine = road.rect(road.length/2, road.width/2+road.sidewalk)
    for other in streets:
        if other.turn == road.turn:
            continue
        rect = other.rect(other.length/2+.01, other.width/2+other.sidewalk)
        if _touch(mine, rect):
            a, b, _, _ = road.local(rect)
            spans.append((a, b, other.sidewalk))
    return sorted(spans)


def _clear(s, spans, margin):
    return all(s < a-margin or s > b+margin for a, b, *_ in spans)


class Furniture(NamedTuple):
    poles: list  # (ao longo, com luz)
    trees: list  # (ao longo, através, altura)
    cars: list   # (ao longo, sentido, cor)


def furniture(road, streets, gates=()):
    """Mobiliário da rua. `gates` são retângulos que ficam livres diante das casas jogáveis."""
    spans = _crossings(road, streets)
    blocked = [road.local(gate) for gate in gates]
    edge, half = road.width/2, road.length/2
    rng = Random(f'rua/{road.id}')
    kerb = edge+.36

    def free(s, t, margin):
        return _clear(s, spans, margin) and not any(
            a-margin < s < b+margin and c-1. < t < d+1. for a, b, c, d in blocked)

    poles, trees, cars = [], [], []
    count = max(1, round(road.length/road.spacing))
    if road.sidewalk >= .8:
        if 'lamps' in road.props:
            for i in range(count):
                s = -half+(i+.5)*road.length/count
                s = next((s+shift for shift in (0., 3., -3., 6., -6., 9., -9.) if free(s+shift, -kerb, .6)), None)
                if s is not None:
                    poles.append(s)
        if 'trees' in road.props:
            for sign in (-1, 1):
                step = road.planting
                for i in range(int(road.length/step)):
                    s = -half+(i+.5)*step+rng.uniform(-1.2, 1.2)
                    height = rng.uniform(5.4, 7.6)
                    if rng.random() < .3 or not free(s, sign*kerb, 1.4) or (sign < 0 and any(abs(s-p) < 3.4 for p in poles)):
                        continue
                    trees.append((s, sign*(edge+.52), height))
    if 'cars' in road.props and road.width >= 5.:
        s = -half+6.
        while s < half-6.:
            color, skip, way = rng.choice(_CARS), rng.random(), rng.choice((-1, 1))
            if skip < .42 and free(s, edge, 5.):
                cars.append((s, way, color))
            s += 6.4+rng.uniform(0., 5.)
    return Furniture(poles, trees, cars)


_ARM, _HEAD = 1.9, 6.1  # Braço da luminária sobre a pista e altura dela.
_CAR = -2.08, 2.08, 0., 1.42, -.82, .82


def lights(road, items):
    """Luzes dos postes, para a tabela de entidades da partida."""
    result = {}
    for i, s in enumerate(items.poles, 1):
        x, z = road.point(s, -(road.width/2+.36)+_ARM)
        result[f'{road.id}/light/poste-{i:02d}'] = dict(
            kind='light', public=True, position=[x, _HEAD-.2, z], power=road.power, range=road.range, radius=.12,
            color=list(road.color), direction=[0., -1., 0.], angle=146.)
    return result


def solids(road, items):
    """Colisores (x0, x1, y0, y1, z0, z1, material sonoro) do mobiliário."""
    edge = road.width/2
    result = []
    for s in items.poles:
        x, z = road.point(s, -(edge+.36))
        result.append((x-.13, x+.13, 0., 7.6, z-.13, z+.13, 'madeira'))
    for s, t, _ in items.trees:
        x, z = road.point(s, t)
        result.append((x-.18, x+.18, 0., 2.6, z-.18, z+.18, 'madeira'))
    for s, _, _ in items.cars:
        x, z = road.point(s, edge-1.02)
        result.append((*world_box(_CAR, x, z, road.turn), 'metal'))
    return result


def _pole(m, lamp=True):
    """Poste em (0, 0) com o braço para +Z."""
    wood, iron, detail = m[_DARK], m[_IRON], m.layer(DETAIL)
    _tube(wood, (0., -.05, 0.), (0., 8.3, 0.), .13, .09, 8, .85, caps=True)
    for y, reach in ((7.95, .95), (7.3, .7)):
        wood.block(-.05, .05, y, y+.1, -reach, reach, .85)
        for t in (-reach+.08, -.36, .36, reach-.08):
            _tube(detail['electrical_ivory'], (0., y+.1, t), (0., y+.22, t), .035, .025, 6)
    if lamp:
        _tube(iron, (0., 5.55, .08), (0., _HEAD+.06, .75), .035, .03, 6, .85)
        _tube(iron, (0., _HEAD+.06, .75), (0., _HEAD+.1, _ARM-.2), .03, .03, 6, .85)
        iron.block(-.14, .14, _HEAD, _HEAD+.13, _ARM-.3, _ARM+.34, .85)
        m['window_glow'].block(-.1, .1, _HEAD-.055, _HEAD, _ARM-.24, _ARM+.26)
    for y in (1.8, 2.05):
        _tube(detail[_IRON], (0., y, 0.), (0., y+.04, 0.), .135, .135, 8, .8)


_WIRES = (8.17, -.87), (8.17, -.36), (8.17, .36), (8.17, .87), (6.72, .12)


def _wires(m, length):
    """Cabos em catenária entre dois postes, de (0, 0) a (length, 0)."""
    steps = 8
    for index, (y, t) in enumerate(_WIRES):
        sag = .016*length+.05*(index % 3)
        points = [(length*i/steps, y-sag*4*(i/steps)*(1-i/steps), t) for i in range(steps+1)]
        for a, b in zip(points, points[1:]):
            _tube(m['pickup_rubber'], a, b, .013, .013, 3, .8)


def _car(m, color):
    """Sedã de época virado para +X: carroceria, cabine e rodas."""
    paint, glass, steel, rubber = m[color], m[_DARK], m['pickup_steel'], m['pickup_rubber']
    detail = m.layer(DETAIL)
    half = .8
    body = ((-2.05, .42), (2.03, .42), (2.08, .62), (2.02, .84), (.92, .94), (-1.5, .95), (-2.06, .9))
    cabin = ((-1.42, .94), (.86, .93), (.3, 1.4), (-.98, 1.42))
    for outline, z, ao in ((body, half, .9), (cabin, half-.12, 1.)):
        s = paint
        near, far = [(x, y, -z) for x, y in outline], [(x, y, z) for x, y in outline]
        s.polygon(near[::-1], ao)
        s.polygon(far, ao)
        for i in range(len(outline)):
            s.polygon((near[i-1], near[i], far[i], far[i-1]), ao)
    for side in (-1, 1):
        z = side*(half-.108)
        for outline in (((-1.24, .97), (-.32, .97), (-.32, 1.34), (-.9, 1.35)),
                        ((-.24, .97), (.7, .97), (.27, 1.33), (-.24, 1.34))):
            points = [(x, y, z) for x, y in outline]
            glass.polygon(points if side > 0 else points[::-1], .85)
        for x in (-1.28, 1.3):
            a, b = side*(half-.2), side*(half+.015)
            _tube(rubber, (x, .3, a), (x, .3, b), .3, .3, 14, .75, caps=True)
            _tube(steel, (x, .3, b), (x, .3, b+side*.012), .17, .15, 10, .9, caps=True)
        for x, y in ((-1.28, .62), (1.3, .62)):
            detail[color].block(x-.4, x+.4, y, y+.035, *sorted((side*half, side*(half+.02))), .9)
        detail[_IRON].block(-.6, -.45, .82, .85, *sorted((side*half, side*(half+.03))))
        steel.block(2.06, 2.09, .6, .76, *sorted((side*.4, side*.68)))
        m['grounds_clay'].block(-2.09, -2.05, .64, .8, *sorted((side*.4, side*.7)))
    for (x0, y0), (x1, y1) in (((.82, .97), (.34, 1.37)), ((-1.38, .98), (-1.02, 1.38))):
        front = x0 > 0
        points = [(x0+(.012 if front else -.012), y0, -.6), (x0+(.012 if front else -.012), y0, .6),
                  (x1+(.03 if front else -.03), y1, .56), (x1+(.03 if front else -.03), y1, -.56)]
        glass.polygon(points[::-1] if front else points, .85)
    for x in (-2.12, 2.08):
        steel.block(x, x+.06, .42, .54, -.82, .82, .9)


def _marks(road, spans):
    """Faixa dupla contínua no eixo e faixas de pedestre antes de cada cruzamento."""
    half, edge = road.length/2, road.width/2
    lines, stripes = [], []
    at = -half
    for a, b, walk in (*spans, (half, half, None)):
        # A faixa para antes da de pedestre.
        start, end = at+(4.1 if at > -half else 0.), a-(4.1 if walk is not None else 0.)
        if end-start > 1.:
            lines.extend((start, end, t, t+.1) for t in (-.16, .06))
        at = max(at, b)
        if walk is None or not walk:
            continue
        for s0, s1 in ((a-3.3, a-.9), (b+.9, b+3.3)):
            if s0 < -half or s1 > half:
                continue
            count = int((road.width-.6)/.9)
            for i in range(count):
                t = -edge+.3+(road.width-.6)*(i+.25)/count
                stripes.append((s0, s1, t, t+.45*(road.width-.6)/count))
    return [road.part(*line) for line in lines], [road.part(*stripe) for stripe in stripes]


def _slab(s, rect, y, ao, sample):
    x0, z0, x1, z1 = rect
    scenery.floor(s, x0, x1, z0, z1, y=y, ao=ao, sample=sample)


def split(rect, size):
    """Corta o retângulo nas divisas de uma malha quadrada."""
    x0, z0, x1, z1 = rect
    xs, zs = ([lo, *(k*size for k in range(int(lo//size)+1, int(hi//size)+1) if lo < k*size < hi), hi]
              for lo, hi in ((x0, x1), (z0, z1)))
    for a, c in zip(xs, xs[1:]):
        for b, d in zip(zs, zs[1:]):
            yield a, b, c, d


def build(streets, gates, size):
    """Malhas das ruas, um `Model` por setor de `size` metros: {(i, j): Model}."""
    sectors = defaultdict(Model)

    def sector(x, z):
        return sectors[int(x//size), int(z//size)]

    def pieces(rect):
        for part in split(rect, size):
            yield part, sector((part[0]+part[2])/2, (part[1]+part[3])/2)

    asphalt, stone = paving(streets)
    marks = []
    for road in streets:
        lines, stripes = _marks(road, _crossings(road, streets))
        marks.extend((rect, _PAINT) for rect in lines)
        marks.extend((rect, _STRIPE) for rect in stripes)

    for _, piece in asphalt:
        for rect, m in pieces(piece):
            over = [mark for mark, _ in marks if _touch(mark, rect)]
            for part in carve(rect, over):
                _slab(m[ASPHALT], part, _LEVEL, .9, 3.)
    for mark, material in marks:
        for rect, m in pieces(mark):
            _slab(m[material], rect, _LEVEL, .82, 6.)
    joint = .018
    for road, piece in stone:
        for rect, m in pieces(piece):
            x0, z0, x1, z1 = rect
            along = x1-x0 >= z1-z0
            a, b = (x0, x1) if along else (z0, z1)
            count = max(1, round((b-a)/1.6))
            for i in range(count):
                lo, hi = a+(b-a)*i/count, a+(b-a)*(i+1)/count
                shade = .9+.06*sin(2.3*(lo+x0+z0))
                for s0, s1, material, y in ((lo, hi-joint, _CONCRETE, 0.), (hi-joint, hi, _EARTH, -.006)):
                    part = (s0, z0, s1, z1) if along else (x0, s0, x1, s1)
                    _slab(m[material], part, y, shade, 0. if material == _EARTH else 2.)
    # Meio-fio: a face que desce da calçada até a pista.
    for _, piece in stone:
        x0, z0, x1, z1 = piece
        for _, black in asphalt:
            a0, b0, a1, b1 = black
            lo, hi = max(x0, a0), min(x1, a1)
            if hi-lo > .01:
                if abs(z0-b1) < 1e-6:
                    sector((lo+hi)/2, z0)[_CONCRETE].polygon(((lo, _LEVEL, z0), (lo, 0., z0), (hi, 0., z0), (hi, _LEVEL, z0)), .7)
                if abs(z1-b0) < 1e-6:
                    sector((lo+hi)/2, z1)[_CONCRETE].polygon(((lo, _LEVEL, z1), (hi, _LEVEL, z1), (hi, 0., z1), (lo, 0., z1)), .7)
            lo, hi = max(z0, b0), min(z1, b1)
            if hi-lo > .01:
                if abs(x0-a1) < 1e-6:
                    sector(x0, (lo+hi)/2)[_CONCRETE].polygon(((x0, _LEVEL, lo), (x0, _LEVEL, hi), (x0, 0., hi), (x0, 0., lo)), .7)
                if abs(x1-a0) < 1e-6:
                    sector(x1, (lo+hi)/2)[_CONCRETE].polygon(((x1, _LEVEL, lo), (x1, 0., lo), (x1, 0., hi), (x1, _LEVEL, hi)), .7)
    for road in streets:
        items = furniture(road, streets, gates)
        edge = road.width/2
        rng = Random(f'copas/{road.id}')
        for s in items.poles:
            pole = Model()
            _pole(pole)
            x, z = road.point(s, -(edge+.36))
            place(sector(x, z), pole, x, z, road.turn)
        for a, b in zip(items.poles, items.poles[1:]):
            if b-a <= _SPAN:
                wires = Model()
                _wires(wires, b-a)
                x, z = road.point(a, -(edge+.36))
                place(sector(*road.point((a+b)/2, -edge)), wires, x, z, road.turn)
        for s, t, height in items.trees:
            x, z = road.point(s, t)
            scenery.tree(sector(x, z), rng, x, z, height)
        for s, way, color in items.cars:
            car = Model()
            _car(car, color)
            x, z = road.point(s, edge-1.02)
            place(sector(x, z), car, x, z, road.turn+(0 if way > 0 else 2))
    return sectors
