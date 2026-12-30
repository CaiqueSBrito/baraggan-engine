"""Ruas do bairro: pista, calçada, canteiro, esquinas, pintura, desgaste e o que fica nelas.

Uma rua é um lote do arquivo com `classification: street`. A antiga traz em `size` as medidas em X e Z, e o
lado maior é o comprimento; a traçada traz em `path` os pontos por onde a linha central passa, relativos a
`position`. No quadro da rua, `s` corre ao longo da linha, com zero no meio, e `t` a atravessa.
Tudo aqui está em coordenadas do bairro."""
from collections import defaultdict
from functools import cached_property, lru_cache
from math import atan2, cos, hypot, pi, sin, tau
from random import Random
from typing import NamedTuple

import furniture as pieces
import grounds
import polygons
import scenery
from structure import Invalid, number, vector


ASPHALT, WORN, COBBLE, DIRT = 'grounds_asphalt', 'rua_asfalto', 'rua_paralelepipedo', 'rua_terra'
TAR, PALE, GUTTER, GRAVEL, FADED = 'rua_remendo_escuro', 'rua_remendo_claro', 'rua_sarjeta', 'rua_brita', 'rua_tinta'
KERB, SLAB, SLAB_DARK = 'rua_guia', 'rua_laje', 'rua_laje_escura'
MATERIALS = {
    ASPHALT: {'color': [58, 60, 61], 'roughness': .9, 'metalness': 0, 'pattern': 'street_asphalt', 'scan': 'asfalto-grao-fino'},
    WORN: {'color': [72, 71, 68], 'roughness': .9, 'metalness': 0, 'pattern': 'street_asphalt', 'scan': 'asfalto-grao-fino'},
    TAR: {'color': [45, 46, 47], 'roughness': .86, 'metalness': 0, 'pattern': 'street_asphalt', 'scan': 'asfalto-grao-fino'},
    PALE: {'color': [92, 89, 83], 'roughness': .94, 'metalness': 0, 'pattern': 'street_asphalt', 'scan': 'asfalto-grao-fino'},
    # O mesmo grão da pista; só esta família pode acumular água.
    GUTTER: {'color': [68, 67, 64], 'roughness': .9, 'metalness': 0, 'pattern': 'street_gutter', 'scan': 'asfalto-grao-fino'},
    GRAVEL: {'color': [118, 110, 98], 'roughness': .96, 'metalness': 0, 'pattern': 'plaster', 'scan': 'cascalho', 'detail2k': 'grounds_gravel'},
    FADED: {'color': [149, 147, 136], 'roughness': .89, 'metalness': 0, 'pattern': 'street_paint'},
    KERB: {'color': [124, 119, 109], 'roughness': .92, 'metalness': 0, 'pattern': 'street_concrete'},
    SLAB: {'color': [127, 122, 111], 'roughness': .92, 'metalness': 0, 'pattern': 'street_concrete'},
    SLAB_DARK: {'color': [106, 102, 94], 'roughness': .94, 'metalness': 0, 'pattern': 'street_concrete'},
    pieces.GLASS: {'color': [88, 100, 108], 'roughness': .09, 'metalness': .72},
    COBBLE: {'color': [104, 99, 90], 'roughness': .78, 'metalness': 0, 'pattern': 'plaster', 'scan': 'paralelepipedo', 'detail2k': True},
    DIRT: {'color': [98, 80, 60], 'roughness': .97, 'metalness': 0, 'pattern': 'plaster', 'scan': 'terra-quintal', 'detail2k': grounds._EARTH},
}
# Uma só captura 2K. O shader conserva o tom e a rugosidade de cada faixa.
for _road in (ASPHALT, WORN, TAR, PALE, GUTTER):
    MATERIALS[_road]['detail2k'] = ASPHALT
for _slab in (KERB, SLAB, SLAB_DARK):
    MATERIALS[_slab]['detail2k'] = grounds._CONCRETE
# Metros por repetição da textura no chão; pista e sarjeta usam a mesma, para o grão seguir de uma à outra.
METERS = {ASPHALT: 3., WORN: 3., TAR: 3., PALE: 3., GUTTER: 3., GRAVEL: 1.12, FADED: 3., KERB: 2., SLAB: 2.,
          SLAB_DARK: 2., COBBLE: 2.4, DIRT: grounds._SOIL_METERS, grounds._CONCRETE: 2., grounds._EARTH: grounds._SOIL_METERS}
FLOORS = {'asfalto': 'Asfalto', 'asfalto_gasto': 'Asfalto gasto', 'paralelepipedo': 'Paralelepípedo', 'terra': 'Terra',
          'concreto': 'Concreto'}
_FLOOR = {'asfalto': ASPHALT, 'asfalto_gasto': WORN, 'paralelepipedo': COBBLE, 'terra': DIRT, 'concreto': grounds._CONCRETE}
KINDS = {'residencial': 'Rua residencial', 'avenida': 'Avenida com canteiro', 'travessa': 'Travessa', 'beco': 'Beco',
         'sem_saida': 'Rua sem saída'}
WIDTH, SIDEWALK = 6., 1.8
LAMP_COLOR = 1., .60, .27
# Campo: (mínimo, máximo). `spacing` e `planting` são a distância entre postes e entre árvores; buracos e
# remendos valem por 100 m, e `drains` é a distância entre bueiros. Acima de 5 cm a guia deixaria no ar os
# pés de quem atravessa, porque a colisão da rua é plana.
RANGES = {'width': (2, 24), 'sidewalk': (0, 6), 'median': (0, 8), 'corner': (0, 10), 'turnaround': (0, 16),
          'curb': (0, .05), 'wear': (0, 1), 'holes': (0, 12), 'patches': (0, 12), 'drains': (0, 80), 'spacing': (8, 80),
          'power': (0, 200), 'range': (2, 40), 'planting': (4, 60), 'canopy': scenery.CANOPY,
          'stops': (0, 6), 'phones': (0, 6), 'bins': (0, 20), 'kiosks': (0, 4)}
COUNTS = 'stops', 'phones', 'bins', 'kiosks'
TOGGLES = {'marks': 'Pintura da pista', 'crossings': 'Faixas de pedestre', 'lamps': 'Postes e luz', 'trees': 'Árvores',
           'cars': 'Carros parados', 'signs': 'Placas com o nome'}
FIELDS = 'kind', 'path', 'name', *RANGES, 'floor', 'color', *TOGGLES
# A rua sem tipo é a das primeiras versões: esquina reta, faixa dupla e nenhum desgaste.
_PLAIN = dict(width=WIDTH, sidewalk=SIDEWALK, median=0, corner=0, turnaround=0, curb=.045, wear=0, holes=0, patches=0,
              drains=0, spacing=26, power=15, range=12, planting=13, canopy=1, stops=0, phones=0, bins=0, kiosks=0, floor='asfalto',
              color=list(LAMP_COLOR), name='', marks=True, crossings=True, lamps=True, trees=True, cars=True, signs=False)
_STREET = _PLAIN | dict(width=7, sidewalk=1.9, corner=3, floor='asfalto_gasto', wear=.4, holes=1, patches=2.5, drains=34,
                        bins=1, signs=True)
_ALLEY = dict(marks=False, crossings=False, trees=False, cars=False)
_DEFAULTS = {
    '': _PLAIN,
    'residencial': _STREET,
    'avenida': _STREET | dict(width=15, sidewalk=3, median=3, corner=5, curb=.05, wear=.25, holes=.5, patches=1.5, drains=28,
                              spacing=24, planting=11, stops=1, phones=1, bins=4, kiosks=1),
    'travessa': _STREET | _ALLEY | dict(width=5, sidewalk=1.2, corner=2, curb=.04, floor='paralelepipedo', holes=0,
                                        patches=1.5, drains=40, bins=0),
    'beco': _STREET | _ALLEY | dict(width=3.4, sidewalk=0, corner=1.5, curb=.02, floor='terra', wear=.6, holes=3, patches=0,
                                    drains=0, spacing=34, power=9, range=10, bins=0, signs=False),
    'sem_saida': _STREET | dict(turnaround=7.5, wear=.5, holes=1.5, crossings=False, bins=0),
}
PAINT, STRIPE = 'paint_ochre', 'limewash'
_CARS = 'grounds_clay', 'pickup_enamel', 'limewash', 'paint_slate', 'paint_moss', 'paint_blue', 'sage', 'paint_rose'
_CAR = -2.14, 2.14, 0., 1.42, -.82, .82  # Colisor do carro parado, no eixo dele.
_NO_CARS = {'ponto': 9., 'proibido': 5.}  # Distância em que ninguém estaciona perto da peça.
_DROP = 24.  # Maior ramal entre o poste e a construção.
_LONGEST = 1200.


def defaults(kind):
    """Todos os ajustes de um tipo de rua; o vazio é a rua sem tipo."""
    return _DEFAULTS[kind]


class Line:
    """Linha central em trechos retos, com as dobras emendadas pela bissetriz."""

    def __init__(self, points, start):
        self.points, self.starts, self.ways = list(points), [start], []
        for (a, b), (c, d) in zip(points, points[1:]):
            length = hypot(c-a, d-b)
            self.ways.append(((c-a)/length, (d-b)/length))
            self.starts.append(self.starts[-1]+length)
        self.start, self.end = start, self.starts[-1]
        across = [(-z, x) for x, z in self.ways]
        self.miters = [across[0]]
        for (a, b), (c, d) in zip(across, across[1:]):
            k = 1+a*c+b*d
            self.miters.append(((a+c)/k, (b+d)/k) if k > .2 else (c, d))
        self.miters.append(across[-1])

    def segment(self, s):
        for i in range(len(self.ways)-1):
            if s < self.starts[i+1]:
                return i
        return len(self.ways)-1

    def point(self, s, t=0.):
        i = self.segment(s)
        (x, z), (u, v), along = self.points[i], self.ways[i], s-self.starts[i]
        return x+u*along-v*t, z+v*along+u*t

    def heading(self, s):
        """Direção em quartos de volta reais: 0 para +X, 1 para +Z."""
        u, v = self.ways[self.segment(s)]
        return atan2(v, u)/(pi/2)

    def joint(self, i, t):
        (x, z), (u, v) = self.points[i], self.miters[i]
        return x+u*t, z+v*t

    def band(self, t0, t1, s0=None, s1=None):
        """Quadriláteros da faixa entre t0 e t1, no trecho pedido."""
        result = []
        for i in range(len(self.ways)):
            a, b = self.starts[i], self.starts[i+1]
            if s0 is not None and b <= s0 or s1 is not None and a >= s1:
                continue
            quad = [self.joint(i, t0), self.joint(i, t1), self.joint(i+1, t1), self.joint(i+1, t0)]
            for s, sign in ((s0, 1), (s1, -1)):
                if s is not None and quad and (a < s if sign > 0 else s < b):
                    (x, z), (u, v), along = self.points[i], self.ways[i], s-a
                    x, z = x+u*along, z+v*along
                    quad = polygons.clip(quad, (x, z), (x-v*sign, z+u*sign))
            if quad:
                result.append(quad)
        return result

    def nearest(self, p):
        """O ponto da linha, estendida nas pontas, mais perto de p: (distância, s, trecho, quanto passa da ponta)."""
        best = None
        for i, (u, v) in enumerate(self.ways):
            (x, z), length = self.points[i], self.starts[i+1]-self.starts[i]
            along = (p[0]-x)*u+(p[1]-z)*v
            low, high = 0. if i else -1e9, length if i < len(self.ways)-1 else 1e9
            inside = min(max(along, low), high)
            away = hypot(x+u*inside-p[0], z+v*inside-p[1])
            if best is None or away < best[0]:
                best = away, self.starts[i]+inside, i, max(0., -inside if not i else 0., inside-length)
        return best


class Street:
    """Uma rua com todos os ajustes resolvidos."""

    def __init__(self, identifier, fields):
        self.id, self.kind = identifier, fields.get('kind', '')
        self.values = dict(defaults(self.kind), **{k: v for k, v in fields.items() if k in FIELDS and k not in ('path', 'kind')},
                           kind=self.kind)
        x, _, z = fields['position']
        if 'path' in fields:
            self.path = [(x+a, z+b) for a, b in fields['path']]
        else:
            w, d = fields['size'][0], fields['size'][2]
            self.path = [(x, z-d/2), (x, z+d/2)] if d > w else [(x-w/2, z), (x+w/2, z)]
            self.values['width'] = min(w, d)
        for name, value in self.values.items():
            setattr(self, name, value)
        points = polygons.smooth(self.path)
        self.length = sum(hypot(c-a, d-b) for (a, b), (c, d) in zip(points, points[1:]))
        self.line = Line(points, -self.length/2)
        self.edge, self.reach = self.width/2, self.width/2+self.sidewalk
        self.material = _FLOOR[self.floor]
        u, v = self.line.ways[0]
        self.straight = len(points) == 2 and (u == 0 or v == 0)
        self.point, self.heading = self.line.point, self.line.heading
        self._key = repr((identifier, self.path, self.values))

    # Ruas de mesmo nome e ajustes são a mesma: `layout` reaproveita a malha delas.
    def __eq__(self, other):
        return isinstance(other, Street) and self._key == other._key

    def __hash__(self):
        return hash(self._key)


def street(identifier, fields):
    return Street(identifier, fields)


def validate(identifier, spec):
    kind = spec.get('kind', '')
    if kind not in _DEFAULTS:
        raise Invalid(identifier, 'kind', f'tipo de rua desconhecido: {kind}', 'Use ' + ', '.join(KINDS))
    if 'size' in spec:
        w, _, d = vector(spec['size'], identifier, 'size')
        if abs(w-d) < 1.:
            raise Invalid(identifier, 'size', 'rua sem direção', 'O comprimento precisa passar da largura em pelo menos 1 m')
        low, high = RANGES['width']
        if not low <= min(w, d) <= high:
            raise Invalid(identifier, 'size', 'largura da pista fora do intervalo', f'Use de {low} a {high} m')
        if max(w, d) > _LONGEST:
            raise Invalid(identifier, 'size', 'rua longa demais', f'Use até {_LONGEST:.0f} m')
    else:
        path = spec.get('path')
        if not isinstance(path, list) or not 2 <= len(path) <= 32 or any(
                not isinstance(p, list) or len(p) != 2 for p in path):
            raise Invalid(identifier, 'path', 'traçado inválido', 'Use de 2 a 32 pontos [x, z] em metros')
        for p in path:
            for value in p:
                number(value, identifier, 'path')
        if any(hypot(c-a, d-b) < 1. for (a, b), (c, d) in zip(path, path[1:])):
            raise Invalid(identifier, 'path', 'pontos juntos demais', 'Afaste os pontos pelo menos 1 m')
    for name, (low, high) in RANGES.items():
        if name in spec and not low <= number(spec[name], identifier, name) <= high:
            raise Invalid(identifier, name, 'valor fora do intervalo', f'Use de {low} a {high}'.replace('.', ','))
    for name in COUNTS:
        if name in spec and type(spec[name]) is not int:
            raise Invalid(identifier, name, 'quantidade inválida', 'Use um número inteiro')
    if spec.get('floor', 'asfalto') not in FLOORS:
        raise Invalid(identifier, 'floor', f'piso desconhecido: {spec["floor"]}', 'Use ' + ', '.join(FLOORS))
    if not all(0 <= channel <= 1 for channel in vector(spec.get('color', LAMP_COLOR), identifier, 'color')):
        raise Invalid(identifier, 'color', 'cor inválida', 'Use três valores de 0 a 1')
    if not isinstance(spec.get('name', ''), str) or len(spec.get('name', '')) > 48:
        raise Invalid(identifier, 'name', 'nome inválido', 'Use um texto de até 48 letras')
    for toggle in TOGGLES:
        if type(spec.get(toggle, True)) is not bool:
            raise Invalid(identifier, toggle, 'opção inválida', 'Use true ou false')
    road = street(identifier, spec)
    if road.length < road.width+1.:
        raise Invalid(identifier, 'path', 'rua curta demais', 'O comprimento precisa passar da largura em pelo menos 1 m')
    if road.length > _LONGEST:
        raise Invalid(identifier, 'path', 'rua longa demais', f'Use até {_LONGEST:.0f} m')
    if road.median and road.median > road.width-4.:
        raise Invalid(identifier, 'median', 'canteiro largo demais', 'Deixe pelo menos 2 m de pista de cada lado')
    if road.turnaround and road.turnaround < road.edge+1.:
        raise Invalid(identifier, 'turnaround', 'retorno menor que a pista', f'Use 0 ou pelo menos {road.edge+1:.1f} m'.replace('.', ','))
    for i, (u, v) in enumerate(road.line.ways):
        for t in (-road.reach, road.reach):
            (a, b), (c, d) = road.line.joint(i, t), road.line.joint(i+1, t)
            if (c-a)*u+(d-b)*v < .02:
                raise Invalid(identifier, 'path', 'curva fechada demais', 'Afaste os pontos ou estreite a rua')


def _disc(x, z, radius, count=24):
    return [(x+radius*sin(i*tau/count), z+radius*cos(i*tau/count)) for i in range(count)]


def _cross(a, b):
    return a[0]*b[1]-a[1]*b[0]


class Span(NamedTuple):
    """Trecho da rua tomado por outra: de a até b, com a calçada da outra e se é emenda de ponta com ponta."""
    a: float
    b: float
    walk: float
    joined: bool


class Corner(NamedTuple):
    """Quina entre as bordas de duas ruas: ponto, direções que saem dela e onde a guia começa a virar."""
    a: str
    b: str
    at: tuple
    out: tuple  # Para dentro da calçada, na bissetriz.
    curve: list  # Do começo ao fim da guia arredondada; só o ponto na esquina reta.


class Layout:
    """O chão de um conjunto de ruas. `roads`, `walks`, `medians` e `bands` são polígonos convexos por rua, que
    ainda se sobrepõem entre ruas; `bands` cobre a pista e a calçada."""

    def __init__(self, streets):
        self.streets = list(streets)
        self.by_id = {road.id: road for road in self.streets}
        self.roads, self.walks, self.medians, self.bands = ({road.id: [] for road in self.streets} for _ in range(4))
        self.lines, self.corners, self.meetings = {}, [], defaultdict(list)
        tangents = defaultdict(list)
        boxes = {road.id: polygons.box([p for quad in road.line.band(-road.reach, road.reach) for p in quad]) for road in self.streets}
        self.pairs = {road.id: [other for other in self.streets if other is not road and self._close(boxes[road.id], boxes[other.id])]
                      for road in self.streets}
        discs = []
        for road in self.streets:
            self.lines[road.id] = self._reach(road, discs)
        for road in self.streets:
            line, foot = self.lines[road.id]
            if road.floor == 'terra' and not road.sidewalk:
                quads = self._ragged(road, line)
                self.roads[road.id].extend(quads)
                self.bands[road.id].extend(quads)
            else:
                self.roads[road.id].extend(line.band(-road.edge, road.edge))
                self.bands[road.id].extend(foot.band(-road.reach, road.reach))
            if road.sidewalk:
                for sign in (-1, 1):
                    self.walks[road.id].extend(foot.band(*sorted((sign*road.edge, sign*road.reach))))
            if road.turnaround:
                discs.append((road, road.path[-1], road.turnaround))
        for road, (x, z), radius in discs:
            self.roads[road.id].append(_disc(x, z, radius))
            self.bands[road.id].append(_disc(x, z, radius+road.sidewalk))
            if road.sidewalk:
                self.walks[road.id].append(_disc(x, z, radius+road.sidewalk))
        for i, road in enumerate(self.streets):
            for other in self.pairs[road.id]:
                if i < self.streets.index(other):
                    self._round(road, other, tangents)
        self.spans = {road.id: self._crossings(road, tangents[road.id]) for road in self.streets}
        for road in self.streets:
            if road.median:
                self._median(road)
        # A guia não entra na pista: o que sobra de cada calçada sem as pistas de todas as ruas.
        roads = polygons.Masks(quad for road in self.streets for quad in self.roads[road.id])
        for road in self.streets:
            self.walks[road.id] = [piece for quad in self.walks[road.id]
                                   for piece in polygons.carve(quad, roads.near(quad))]

    @staticmethod
    def _close(a, b, slack=8.):
        return a[0] < b[2]+slack and b[0]-slack < a[2] and a[1] < b[3]+slack and b[1]-slack < a[3]

    def _reach(self, road, discs):
        """Linha central da pista e a da calçada, prolongadas em cada ponta até a rua em que ela encosta."""
        grow = [(0., 0.), (0., 0.)]
        line = road.line
        for other in self.pairs[road.id]:
            round_ = max(road.corner, other.corner)
            for end, sign in enumerate((-1, 1)):
                p, (u, v) = line.points[-end], line.ways[-end]
                u, v = u*sign, v*sign
                away, s, i, past = other.line.nearest(p)
                if away > other.reach+(.6 if round_ else .01) or past > road.width+.01:
                    continue
                way = other.line.ways[i]
                slope = _cross((u, v), way)
                if abs(slope) < .34:
                    # Emenda: as duas seguem quase na mesma direção.
                    if round_ and self._ends(other, p, road):
                        self.meetings[road.id].append((other.id, sign*road.length/2))
                        discs.append((road, p, road.edge))
                    continue
                if not round_:
                    grow[end] = max(grow[end], (other.edge, other.reach))
                    continue
                q = other.line.point(s)
                length = min(max(0., _cross((q[0]-p[0], q[1]-p[1]), way)/slope), 3*(other.reach+road.edge))
                grow[end] = max(grow[end], (length, length))
                meet = p[0]+u*length, p[1]+v*length
                if self._ends(other, meet, road):
                    self.meetings[road.id].append((other.id, sign*road.length/2))
                    discs.append((road, meet, road.edge))
        (a, pa), (b, pb) = grow
        return self._stretched(line, a, b), self._stretched(line, pa, pb)

    @staticmethod
    def _ends(other, p, road):
        return min(hypot(x-p[0], z-p[1]) for x, z in (other.line.points[0], other.line.points[-1])) <= max(other.edge, road.edge)+.6

    @staticmethod
    def _stretched(line, a, b):
        if not a and not b:
            return line
        (x, z), (u, v), (p, q), (c, d) = line.points[0], line.ways[0], line.points[-1], line.ways[-1]
        return Line([(x-u*a, z-v*a), *line.points[1:-1], (p+c*b, q+d*b)], line.start-a)

    @staticmethod
    def _ragged(road, line):
        """Pista de terra: a borda ondula, como a de um caminho batido pelo uso."""
        rng = Random(f'terra/{road.id}')
        count = max(1, round((line.end-line.start)/2.2))
        points = [line.point(line.start+(line.end-line.start)*i/count) for i in range(count+1)]
        path = Line(points, line.start)
        rows = []
        for i in range(count+1):
            left, right = (road.edge+rng.uniform(-.3, .25) for _ in range(2))
            rows.append((path.joint(i, -left), path.joint(i, right)))
        return [[a, b, d, c] for (a, b), (c, d) in zip(rows, rows[1:])]

    def _round(self, road, other, tangents):
        """Quinas entre as bordas das duas ruas; com raio, a guia arredonda e o leque vira pista."""
        radius = max(road.corner, other.corner)
        walk = max(road.sidewalk, other.sidewalk)
        owner = road if road.width >= other.width else other
        for reach_a, reach_b, r, target in ((road.edge, other.edge, radius, 0), (road.reach, other.reach, max(radius-walk, .5), 1)):
            if target and not (walk and radius):
                continue
            for at, a, b, out in self._edges(road, other, reach_a, reach_b):
                curve = [at]
                if radius and a and b:
                    (line_a, s_a, sign_a, t_a), (line_b, s_b, sign_b, t_b) = a, b
                    half = max(.12, out[1]/2)
                    length = min(r/(sin(half)/cos(half)), 9., *(max(0., room) for room in (
                        line_a.end-s_a if sign_a > 0 else s_a-line_a.start, line_b.end-s_b if sign_b > 0 else s_b-line_b.start)))
                    if not target and other.sidewalk:
                        length = self._inside(line_a, s_a, sign_a, t_a, self.lines[other.id][0], other.reach, length)
                    if not target and road.sidewalk:
                        length = self._inside(line_b, s_b, sign_b, t_b, self.lines[road.id][0], road.reach, length)
                    if length > .3:
                        first, last = line_a.point(s_a+sign_a*length, t_a), line_b.point(s_b+sign_b*length, t_b)
                        curve = [tuple((1-k)**2*p+2*k*(1-k)*x+k*k*q for p, x, q in zip(first, at, last))
                                 for k in (i/8 for i in range(9))]
                        fan = [[at, p, q] for p, q in zip(curve, curve[1:])]
                        fan = [t if polygons.area(t) > 0 else t[::-1] for t in fan if abs(polygons.area(t)) > 1e-5]
                        if not target:
                            self.roads[owner.id].extend(fan)
                            tangents[road.id].append((other.id, s_a+sign_a*length))
                            tangents[other.id].append((road.id, s_b+sign_b*length))
                        elif owner.sidewalk or walk:
                            self.walks[owner.id].extend(fan)
                        self.bands[owner.id].extend(fan)
                if not target:
                    self.corners.append(Corner(road.id, other.id, at, out[0], curve))

    @staticmethod
    def _inside(line, s, sign, t, other, limit, length):
        """Maior trecho, até `length`, em que a borda `t` de `line` fica a no máximo `limit` da linha `other`."""
        if other.nearest(line.point(s, t))[0] <= limit:
            lo, hi = 0., length
            for _ in range(16):
                mid = (lo+hi)/2
                if other.nearest(line.point(s+sign*mid, t))[0] > limit:
                    hi = mid
                else:
                    lo = mid
            return lo
        return 0.

    def _edges(self, road, other, reach_a, reach_b):
        """Cruzamentos das bordas a ±reach: ponto, borda de cada rua que sai dele e (bissetriz, ângulo) da quina."""
        one, two = self.lines[road.id][0], self.lines[other.id][0]
        edges = {side: [two.joint(j, side*reach_b) for j in range(len(two.points))] for side in (-1, 1)}
        for side_a in (-1, 1):
            t_a = side_a*reach_a
            edge = [one.joint(i, t_a) for i in range(len(one.points))]
            for i, (p, q) in enumerate(zip(edge, edge[1:])):
                for side_b in (-1, 1):
                    t_b = side_b*reach_b
                    facing = edges[side_b]
                    for j, (c, d) in enumerate(zip(facing, facing[1:])):
                        if min(p[0], q[0]) > max(c[0], d[0]) or min(c[0], d[0]) > max(p[0], q[0]) or \
                                min(p[1], q[1]) > max(c[1], d[1]) or min(c[1], d[1]) > max(p[1], q[1]):
                            continue
                        e, f = (q[0]-p[0], q[1]-p[1]), (d[0]-c[0], d[1]-c[1])
                        k = _cross(e, f)
                        if abs(k) < .05*hypot(*e)*hypot(*f):
                            continue
                        g = c[0]-p[0], c[1]-p[1]
                        a, b = _cross(g, f)/k, _cross(g, e)/k
                        if not (0 <= a < 1 and 0 <= b < 1):
                            continue
                        (u, v), (x, z) = one.ways[i], two.ways[j]
                        # Cada borda segue para fora da outra rua.
                        sign_a = 1 if (-u*z+v*x)*side_b > 0 else -1
                        sign_b = 1 if (-x*v+z*u)*side_a > 0 else -1
                        way_a, way_b = (u*sign_a, v*sign_a), (x*sign_b, z*sign_b)
                        middle = way_a[0]+way_b[0], way_a[1]+way_b[1]
                        size = max(1e-6, hypot(*middle))
                        angle = atan2(abs(_cross(way_a, way_b)), way_a[0]*way_b[0]+way_a[1]*way_b[1])
                        yield ((p[0]+e[0]*a, p[1]+e[1]*a),
                               (one, one.starts[i]+a*(one.starts[i+1]-one.starts[i]), sign_a, t_a),
                               (two, two.starts[j]+b*(two.starts[j+1]-two.starts[j]), sign_b, t_b),
                               ((middle[0]/size, middle[1]/size), angle))

    def _crossings(self, road, tangents):
        half, spans = road.length/2, []
        line = self.lines[road.id][0]
        mine = line.band(-road.reach, road.reach)
        joined = {name for name, _ in self.meetings[road.id]}
        for other in self.pairs[road.id]:
            theirs = polygons.Masks([*self.lines[other.id][0].band(-other.reach, other.reach), *self.roads[other.id]])
            found = []
            for i, quad in enumerate(mine):
                (x, z), (u, v), start = line.points[i], line.ways[i], line.starts[i]
                for mask in theirs.near(quad):
                    if common := polygons.intersect(quad, mask):
                        along = [start+(p-x)*u+(q-z)*v for p, q in common]
                        found.append([min(along), max(along)])
            merged = []
            for a, b in sorted(found):
                if merged and a <= merged[-1][1]+1.:
                    merged[-1][1] = max(merged[-1][1], b)
                else:
                    merged.append([a, b])
            for a, b in merged:
                near = [s for name, s in tangents if name == other.id and a-10 < s < b+10]
                a, b = min(a, *near, a), max(b, *near, b)
                if b > -half and a < half:
                    spans.append(Span(a, b, other.sidewalk, other.id in joined))
        if road.turnaround:
            spans.append(Span(half-road.turnaround, half+road.turnaround, 0., True))
        return sorted(spans)

    def _median(self, road):
        half, at = road.length/2, -road.length/2+2.
        for a, b in (*((span.a-1.5, span.b+1.5) for span in self.spans[road.id]), (half-2., half)):
            if a-at > 2*road.median:
                self.medians[road.id].append((at, a))
            at = max(at, b)

    def median(self, road, inset=0.):
        """Polígonos dos canteiros de uma rua, com as pontas redondas."""
        r = road.median/2-inset
        for a, b in self.medians[road.id]:
            lo, hi = a+road.median/2, b-road.median/2
            yield from road.line.band(-r, r, lo, hi)
            for s, sign in ((lo, -1), (hi, 1)):
                turn = road.heading(s)
                x, z = road.point(s)
                cap = [(sign*r*cos(i*pi/8), r*sin(i*pi/8)) for i in range(-4, 5)]
                cap = [(x+u, z+v) for u, v in (scenery.turned(*p, turn) for p in cap)]
                yield cap if polygons.area(cap) > 0 else cap[::-1]

    @cached_property
    def crosswalks(self):
        """Faixas de pedestre de cada rua, em trechos de s."""
        result = {}
        for road in self.streets:
            half, spans, found = road.length/2, self.spans[road.id], []
            for span in spans if road.crossings else ():
                if not span.walk or span.joined:
                    continue
                for s0, s1 in ((span.a-3.3, span.a-.9), (span.b+.9, span.b+3.3)):
                    if s0 >= -half and s1 <= half and (not road.kind or not any(o.a < s1 and s0 < o.b for o in spans)):
                        found.append((s0, s1))
            result[road.id] = found
        return result


@lru_cache(maxsize=4)
def _layout(streets):
    return Layout(streets)


def layout(streets):
    """Malha das ruas, só para leitura: é a mesma enquanto nenhuma rua muda."""
    return _layout(tuple(streets))


def network(plan):
    """Ruas como caminhos para quem anda por elas: linhas, encontros e travessias."""
    nodes = []
    for road in plan.streets:
        for other in plan.pairs[road.id]:
            if road.id < other.id:
                common = [p for quad in plan.lines[road.id][0].band(-road.edge, road.edge)
                          for mask in plan.lines[other.id][0].band(-other.edge, other.edge)
                          if polygons.overlaps(quad, mask) and (p := polygons.intersect(quad, mask))]
                for p in common:
                    x, z = polygons.centroid(p)
                    radius = max(hypot(u-x, v-z) for u, v in p)
                    near = next((n for n in nodes if hypot(n['x']-x, n['z']-z) < max(2., n['radius'])), None)
                    if near is None:
                        nodes.append(near := dict(x=x, z=z, radius=radius, ways=[]))
                    near['radius'] = max(near['radius'], radius)
                    near['ways'].extend(name for name in (road.id, other.id) if name not in near['ways'])
        if road.turnaround:
            x, z = road.path[-1]
            nodes.append(dict(x=x, z=z, radius=road.turnaround, ways=[road.id]))
    crossings = []
    for road in plan.streets:
        for s0, s1 in plan.crosswalks[road.id]:
            x, z = road.point((s0+s1)/2)
            crossings.append(dict(way=road.id, x=x, z=z, heading=road.heading((s0+s1)/2), length=road.width))
    ways = [dict(id=road.id, name=road.name, kind=road.kind, width=road.width, sidewalk=road.sidewalk, median=road.median,
                 line=[list(p) for p in plan.lines[road.id][0].points]) for road in plan.streets]
    return dict(ways=ways, nodes=nodes, crossings=crossings)


def pavement(plan):
    """Piso sob quem anda: [x, z, meio ao longo, meio através, eixo x, eixo z, som]; as pistas antes das calçadas."""
    rows = []
    for walk in (False, True):
        for road in plan.streets:
            if walk and not road.sidewalk:
                continue
            line, reach = plan.lines[road.id][walk], road.reach if walk else road.edge
            for (a, b), (c, d), (u, v) in zip(line.points, line.points[1:], line.ways):
                # A dobra de fora fica coberta pelo avanço de cada trecho.
                rows.append([round(value, 3) for value in (
                    (a+c)/2, (b+d)/2, hypot(c-a, d-b)/2+.2*(len(line.ways) > 1), reach, u, v)] +
                    [-1 if road.floor == 'terra' and not walk else 0])
            if road.turnaround:
                x, z = road.path[-1]
                size = road.turnaround*.9+(road.sidewalk if walk else 0)
                rows.append([round(x, 3), round(z, 3), size, size, 1, 0, -1 if road.floor == 'terra' and not walk else 0])
    return rows


def _clear(s, spans, margin):
    return all(s < span.a-margin or s > span.b+margin for span in spans)


class Furniture(NamedTuple):
    poles: list  # Ao longo da rua.
    trees: list  # (ao longo, através, altura)
    cars: list   # (ao longo, através, sentido, cor, desvio do alinhamento em quartos de volta)
    items: list  # (peça, x, z, giro, altura do chão, textos da placa ou semente)


def _parked(road, s, t, way, color):
    """Carro encostado à guia, um pouco torto; None se a curva é fechada demais para ele caber na pista."""
    look = Random(f'vaga/{road.id}/{s:.2f}/{t > 0}')
    skew, side = look.uniform(-.03, .03), 1 if t > 0 else -1
    t -= side*look.uniform(0., .1)
    x, z = road.point(s, t)
    corners = (scenery.turned(u, v, road.heading(s)+skew) for u in _CAR[:2] for v in _CAR[4:])
    over = max(road.line.nearest((x+u, z+v))[0] for u, v in corners)-(road.edge-.05)
    return None if over > .5 else (s, t-side*max(0., over), way, color, skew)


def furniture(road, plan, gates=(), doors=()):
    """O que fica na rua. `gates` são retângulos que ficam livres diante das casas jogáveis; `doors`, os pontos (x, z)
    das entradas de cenário na beira da calçada, diante das quais não se põe mobiliário."""
    spans = plan.spans[road.id]
    edge, half = road.edge, road.length/2
    rng = Random(f'rua/{road.id}')
    kerb = edge+.36

    def free(s, t, margin):
        if not _clear(s, spans, margin):
            return False
        (x, z), (u, v) = road.point(s, t), road.line.ways[road.line.segment(s)]
        a, b = abs(u)*margin+abs(v), abs(v)*margin+abs(u)
        return not any(x0-a < x < x1+a and z0-b < z < z1+b for x0, z0, x1, z1 in gates)

    poles, trees, cars, items = [], [], [], []
    count = max(1, round(road.length/road.spacing))
    if road.lamps and (road.sidewalk >= .8 or road.kind):
        for i in range(count):
            s = -half+(i+.5)*road.length/count
            s = next((s+shift for shift in (0., 3., -3., 6., -6., 9., -9.)
                      if free(s+shift, -kerb, .6) and (not poles or s+shift > poles[-1]+4.)), None)
            if s is not None:
                poles.append(s)
        # Por dentro da curva o vão cortaria os lotes: entra mais um poste onde o fio passa da calçada.
        i = 1
        while i < len(poles):
            a, b = poles[i-1], poles[i]
            middle = [(p+q)/2 for p, q in zip(road.point(a, -kerb), road.point(b, -kerb))]
            if b-a > 10. and road.line.nearest(middle)[0] > kerb+1.2 and free((a+b)/2, -kerb, .6):
                poles.insert(i, (a+b)/2)
            else:
                i += 1
    if road.trees and road.sidewalk >= .8:
        for sign in (-1, 1):
            step = road.planting
            for i in range(int(road.length/step)):
                s = -half+(i+.5)*step+rng.uniform(-1.2, 1.2)
                height = rng.uniform(5.4, 7.6)
                if rng.random() < .3 or not free(s, sign*kerb, 1.4) or (sign < 0 and any(abs(s-p) < 3.4 for p in poles)):
                    continue
                trees.append((s, sign*(edge+.52), height))
    if road.cars and road.width >= 5.:
        s = -half+6.
        while s < half-6.:
            color, skip, way = rng.choice(_CARS), rng.random(), rng.choice((-1, 1))
            if skip < .42 and free(s, edge, 5.):
                cars.append(_parked(road, s, edge-1.02, 1 if road.kind else way, color))
            s += 6.4+rng.uniform(0., 5.)
    if road.kind:
        _dress(road, plan, free, kerb, poles, trees, cars, items, doors)
    return Furniture(poles, trees, [car for car in cars if car], items)


def _dress(road, plan, free, kerb, poles, trees, cars, items, doors):
    """O que só as ruas com tipo têm: canteiro plantado, a outra mão, placas, pontos, orelhões, lixeiras, bancas e bueiros."""
    rng = Random(f'mobiliário/{road.id}')
    half, edge = road.length/2, road.edge
    if road.trees and road.median >= 1.5:
        for a, b in plan.medians[road.id]:
            for i in range(int((b-a)/road.planting)):
                trees.append((a+(i+.5)*(b-a)/int((b-a)/road.planting)+rng.uniform(-.8, .8), 0., rng.uniform(5., 7.)))
    if road.cars and road.width >= 7.:
        s = -half+8.
        while s < half-6.:
            if rng.random() < .34 and free(s, -edge, 5.):
                cars.append(_parked(road, s, 1.02-edge, -1, rng.choice(_CARS)))
            s += 6.4+rng.uniform(0., 6.)
    taken = [(s, -kerb, .3) for s in poles] + [(s, t, .4) for s, t, _ in trees]

    # Entradas que dão para esta rua, no quadro dela.
    entries = []
    for door in doors:
        away, s, i, _ = road.line.nearest(door)
        if away < road.reach+3.:
            (x, z), (u, v) = road.point(s), road.line.ways[i]
            entries.append((s, (door[1]-z)*u-(door[0]-x)*v > 0))

    def reachable(s, t, wide):
        return free(s, t, wide+.6) and all(abs(s-at) > wide+.8 for at, side in entries if side == (t > 0))

    def set_down(kind, count, first):
        wide, deep, *_ = pieces.SIZE[kind]
        if road.sidewalk < 2*deep+.45:
            return
        for i in range(count):
            side = (-1, 1)[(i+first) % 2]
            t = side*(edge+.3+deep)
            base = -half+(i+(.35 if first else .6))*road.length/max(1, count)
            for shift in (k*2.*sign for k in range(16) for sign in (1, -1)):
                s = base+shift
                if abs(s) < half-wide-1 and reachable(s, t, wide) and all(
                        abs(s-p) > wide+size+.5 or abs(t-q) > deep+size+.3 for p, q, size in taken):
                    turn = 0 if side < 0 else 2
                    taken.append((s, t, wide))
                    items.append((kind, *road.point(s, t), road.heading(s)+turn, 0.,
                                  rng.randrange(1 << 30) if kind == 'proibido' else None))
                    if kind == 'lixeira' and i % 2 == 0:
                        beside(s, t, turn)
                    break

    def beside(s, t, turn):
        """Saco de lixo no chão, ao lado da lixeira."""
        wide, deep, *_ = pieces.SIZE['saco']
        for at in (s+.68, s-.68):
            if reachable(at, t, wide) and all(abs(at-p) > wide+size or abs(t-q) > deep+size
                                            for p, q, size in taken if p != s):
                taken.append((at, t, wide))
                items.append(('saco', *road.point(at, t), road.heading(at)+turn, 0., rng.randrange(1 << 30)))
                return

    for kind, count, first in (('ponto', road.stops, 1), ('banca', road.kiosks, 0), ('orelhao', road.phones, 1),
                               ('lixeira', road.bins, 0),
                               ('proibido', max(1, int(road.length/80)) if road.signs and road.cars else 0, 1)):
        set_down(kind, count, first)
    # Ninguém estaciona no ponto de ônibus nem diante da placa.
    kept = [(x, z, _NO_CARS[kind]) for kind, x, z, *_ in items if kind in _NO_CARS]
    cars[:] = [car for car in cars if car and all(hypot(x-u, z-v) > reach for u, v, reach in kept
                                                  for x, z in (road.point(*car[:2]),))]
    if road.drains:
        for i in range(int(road.length/road.drains)):
            s, side = -half+(i+.5)*road.drains, (-1, 1)[i % 2]
            if _clear(s, plan.spans[road.id], 1.):
                items.append(('bueiro', *road.point(s, side*(edge-pieces.DRAIN[1]-.04)), road.heading(s), -road.curb, None))
                s += road.drains*.4
                if _clear(s, plan.spans[road.id], 1.) and s < half:
                    items.append(('tampa', *road.point(s, side*(road.median/2+edge)/2), road.heading(s), -road.curb, None))


def drains(items):
    """Recortes da pista sob as grelhas dos bueiros de uma rua."""
    wide, deep = pieces.DRAIN
    return [polygons.turned(polygons.rect(x-wide, z-deep, x+wide, z+deep), x, z, turn)
            for kind, x, z, turn, *_ in items.items if kind == 'bueiro']


def posts(road, items):
    """Postes de uma rua: (x, z, giro)."""
    return [(*road.point(s, -(road.edge+.36)), road.heading(s)) for s in items.poles]


def drops(roads, furniture, houses, plots):
    """Ramal de cada construção até o poste livre mais perto diante da fachada: {id: pieces.Drop}.

    `houses` é {id: (x, z, giro, tipo, frente, altura, fundo)} e `plots`, o contorno de cada uma: o ramal não passa
    por cima da construção de outro. Sem poste ao alcance, a construção fica sem ramal."""
    standing = [post for road in roads for post in posts(road, furniture[road.id])]
    masks, result = polygons.Masks(plots.values()), {}
    for key, (x, z, turn, kind, *size) in houses.items():
        options = []
        for at in pieces.entries(kind, *size):
            u, v = scenery.turned(at[0], at[2], turn)
            u, v = x+u, z+v
            for px, pz, _ in standing:
                away = hypot(px-u, pz-v)
                reach = -scenery.turned(px-u, pz-v, -turn)[1]
                if 1. < away < _DROP and reach > .8:
                    options.append((away, reach, at, (u, v), (px, pz)))
        for away, reach, at, (u, v), (px, pz) in sorted(options):
            a, b = (u-px)/away, (v-pz)/away
            # Sai ao lado do eixo do poste, para não atravessar o braço da luminária.
            drop = pieces.Drop(kind, x, z, turn, size[1], at, (px+.09*a-.09*b, pz+.09*b+.09*a))
            strip = [(px-.15*b, pz+.15*a), (u-.15*b, v+.15*a), (u+.15*b, v-.15*a), (px+.15*b, pz-.15*a)]
            if pieces.clears_eave(drop, reach) and not any(
                    mask is not plots[key] and polygons.overlaps(strip, mask) for mask in masks.near(strip)):
                result[key] = drop
                break
    return result


def drop_solids(drops):
    """Colisores do que os ramais põem no chão."""
    return [dict(scenery.oriented(box, drop.x, drop.z, drop.turn), sound='alvenaria')
            for drop in drops.values() if (box := pieces.drop_solid(drop))]


def signs(plan, gates=()):
    """Um poste de placas por encontro de ruas com nome: {rua: [peça]}."""
    result, seen = defaultdict(list), []
    for corner in plan.corners:
        a, b = plan.by_id[corner.a], plan.by_id[corner.b]
        named = [road for road in (a, b) if road.name]
        if not named or not (a.signs or b.signs):
            continue
        # Atrás da guia, no meio da curva dela.
        x, z = corner.curve[len(corner.curve)//2]
        x, z = x+corner.out[0]*.75, z+corner.out[1]*.75
        if any(hypot(x-u, z-v) < 22. for u, v in seen) or any(x0-1 < x < x1+1 and z0-1 < z < z1+1 for x0, z0, x1, z1 in gates):
            continue
        spot = [(x-.1, z-.1), (x-.1, z+.1), (x+.1, z+.1), (x+.1, z-.1)]
        if any(polygons.overlaps(spot, road) for name in plan.roads for road in plan.roads[name]):
            continue
        seen.append((x, z))
        turns = [road.heading(road.line.nearest((x, z))[1]) for road in named]
        result[named[0].id].append(('placa', x, z, turns[0], 0., [(road.name, turn-turns[0]) for road, turn in zip(named, turns)]))
    return result


def lights(road, items):
    """Luzes dos postes, para a tabela de entidades da partida."""
    result = {}
    for i, s in enumerate(items.poles, 1):
        x, z = road.point(s, -(road.edge+.36)+pieces.ARM)
        result[f'{road.id}/light/poste-{i:02d}'] = dict(
            kind='light', public=True, position=[x, pieces.HEAD-.2, z], power=road.power, range=road.range, radius=.12,
            color=list(road.color), direction=[0., -1., 0.], angle=146.)
    return result


def solids(road, items):
    """Colisores do que fica na rua: centro, medidas, eixo e som."""
    result = []
    radius, height = pieces.POLE
    for x, z, _ in posts(road, items):
        result.append(dict(scenery.oriented((-radius, radius, 0., height, -radius, radius), x, z, 0), sound='alvenaria'))
    for s, t, _ in items.trees:
        x, z = road.point(s, t)
        result.append(dict(scenery.oriented((-.18, .18, 0., 2.6, -.18, .18), x, z, 0), sound='madeira'))
    for s, t, _, _, skew in items.cars:
        x, z = road.point(s, t)
        a,b,low,high,c,d = _CAR
        result.append(dict(scenery.oriented((a,b,low-road.curb,high-road.curb,c,d),x,z,road.heading(s)+skew),sound='metal'))
    for kind, x, z, turn, *_ in items.items:
        if box := pieces.solid(kind):
            result.append(dict(scenery.oriented(box, x, z, turn), sound=pieces.SIZE[kind][3]))
    return result
