"""Malha do chão das ruas: pista, remendos, buracos, sarjeta, pintura, calçada, guia, rampas, canteiros, detrito e
mobiliário.

Cada polígono sai em ordem canônica (área positiva), e cada face plana olha para cima. A malha é dividida em
setores de `size` metros; cada peça vai ao setor onde está o seu centro."""
from collections import defaultdict
from math import cos, hypot, pi, sin
from random import Random
from typing import NamedTuple

import furniture as pieces
import grounds
import polygons
import scenery
import streets
from scenery import DETAIL, Model, place

_CONCRETE, _EARTH, _CLAY = grounds._CONCRETE, grounds._EARTH, grounds._CLAY
_SPAN = 44.  # Maior vão de fio entre dois postes.
_JOINT = .018  # Junta entre as lajes da calçada da rua sem tipo.
_STRIP = .15  # Largura da guia no topo da calçada.
_SUNK = .009  # Fundo da junta entre as placas, abaixo da calçada.
_BRICK = .1  # Largura da moldura de tijolo do canteiro de árvore.
_SOIL = .014  # Terra do canteiro de árvore, abaixo da calçada.
_TARRED = streets.ASPHALT, streets.WORN  # Pisos com sarjeta e depressões.


class Finish(NamedTuple):
    """Acabamento de um pedaço de calçada. Cada plano é (x, z, u, v): a borda, e a direção para dentro da placa."""
    material: str
    kerb: tuple = None  # Plano que separa a guia da placa.
    planes: tuple = ()  # Bordas com junta e chanfro.
    gap: float = 0.     # Meia junta.
    bevel: float = 0.   # Largura do chanfro gasto.
    slope: tuple | None = None  # Plano (x, z, dx, dz) do leve desnível no topo.


class Bed(NamedTuple):
    """Canteiro quadrado de uma árvore de calçada, rente ao piso."""
    x: float
    z: float
    turn: float   # Direção da rua, em quartos de volta.
    half: float   # Metade do lado.
    trunk: float  # Do centro ao tronco, através da rua.

    @property
    def outline(self):
        return _square(self.x, self.z, self.turn, self.half)


def _square(x, z, turn, half):
    return polygons.turned(polygons.rect(x-half, z-half, x+half, z+half), x, z, turn)


def _canon(p):
    """Ordem canônica: área positiva, para que a normal das faces aponte para cima."""
    return p if polygons.area(p) > 0 else p[::-1]


def _sector(sectors, x, z, size):
    return sectors[int(x//size), int(z//size)]


def flat(sectors, material, p, y, ao, sample, size, lift=None, sink=None, normal=(0., 1., 0.)):
    """Malha plana de p em y, dividida em passos de `sample` metros; `lift(x, z)` soma altura, e `sink(x, z)` tira
    da oclusão."""
    scale = streets.METERS.get(material, 1)
    for piece, (i, j) in polygons.grid(_canon(p), sample):
        s = sectors[int((i*sample+sample/2)//size), int((j*sample+sample/2)//size)][material]
        first = len(s.positions)
        for x, z in piece:
            shade = ao-.05*(.5+.5*sin(x*.83+z*.38)*cos(z*.67-x*.4))-(sink(x, z) if sink else 0.)
            s.vertex((x, y+(lift(x, z) if lift else 0.), z), normal, (x/scale, -z/scale), shade)
        s.faces.extend((first, first+k, first+k+1) for k in range(1, len(piece)-1)
                       if abs(polygons.area([piece[0], piece[k], piece[k+1]])) > 1e-12)


def _falloff(distance):
    """A marca perde força suavemente até a borda."""
    t = max(0., 1.-distance)
    return t*t*(3.-2.*t)


class _Contacts:
    """Sombras de contato assadas na própria malha, sem placas sobre a pista."""
    def __init__(self):
        self.index = polygons.Masks(cell=4.)
        self.fields = {}

    def add(self, x, z, turn, length, width, dark, power=2):
        a = turn*pi/2
        u, v = cos(a), sin(a)
        bounds = polygons.turned(polygons.rect(-length,-width,length,width),0.,0.,turn)
        bounds = [(x+px,z+pz) for px,pz in bounds]
        self.index.add(bounds)
        self.fields[id(bounds)] = x,z,u,v,1/length,1/width,dark,power

    def around(self, piece):
        bounds = self.index.near(piece)
        return self.shade(bounds) if bounds else None

    def shade(self, bounds):
        fields = tuple(self.fields[id(p)] for p in bounds)

        def sample(x, z):
            dark = 0.
            for ox,oz,u,v,along,across,weight,power in fields:
                dx, dz = x-ox,z-oz
                a, b = abs((u*dx+v*dz)*along), abs((-v*dx+u*dz)*across)
                if a < 1. and b < 1.:
                    dark = max(dark,weight*_falloff(a**power+b**power))
            return dark

        return sample


def _face(s, pts, ao, toward):
    """Face de pts, virada para `toward`."""
    normal = grounds._cross(grounds._sub(pts[1], pts[0]), grounds._sub(pts[2], pts[0]))
    s.polygon(pts if grounds._dot(normal, toward) >= 0 else pts[::-1], ao)


def _tilted(sectors, material, pts, ao, size, flags=0):
    """Face inclinada, virada para cima, com a textura projetada do alto."""
    normal = grounds._cross(grounds._sub(pts[1], pts[0]), grounds._sub(pts[2], pts[0]))
    length = hypot(*normal)
    if length < 1e-9:
        return
    if normal[1] < 0:
        pts, length = pts[::-1], -length
    normal, scale = tuple(v/length for v in normal), streets.METERS.get(material, 1)
    s = _sector(sectors, sum(p[0] for p in pts)/len(pts), sum(p[2] for p in pts)/len(pts), size).surfaces[flags, material]
    first = len(s.positions)
    for x, y, z in pts:
        s.vertex((x, y, z), normal, (x/scale, -z/scale), ao)
    s.faces.extend((first, first+k, first+k+1) for k in range(1, len(pts)-1))


def _halves(p, plane, at):
    """Partes de p dentro e fora do plano recuado `at` metros; None onde só sobra lasca."""
    x, z, u, v = plane
    x, z = x+u*at, z+v*at
    return [q if len(q) > 2 and polygons.area(q) > polygons._THIN else None
            for q in polygons._split(p, (x, z), (x-v, z+u))]


def _inset(p, width):
    """Polígono convexo com todas as bordas recuadas; vazio se não sobra nada."""
    q = p
    for (ax, az), (bx, bz) in zip(p, p[1:]+p[:1]):
        length = hypot(bx-ax, bz-az)
        u, v = (bz-az)/length*width, (ax-bx)/length*width
        q = polygons.clip(q, (ax+u, az+v), (bx+u, bz+v))
        if not q:
            return ()
    return q


def _free(p, taken, cut):
    """Pedaços de p fora do que já foi tomado e de `cut` (Masks)."""
    return [q for piece in polygons.carve(p, taken.near(p)) for q in polygons.carve(piece, cut.near(piece))]


def _open(road, spans, s, t, reserve):
    """Fora dos cruzamentos, com `reserve` de folga, e longe do canteiro quando há um."""
    return all(not sp.a-reserve < s < sp.b+reserve for sp in spans) and (
        road.median == 0 or abs(t) >= road.median/2+.8)


def _holes(road, spans, rng):
    """Buracos sorteados na pista: (centro, aro) de cada um."""
    half, found = road.length/2, []
    for _ in range(round(road.holes*road.length/100)):
        for _ in range(6):
            rx, rz = rng.uniform(.28, .8), rng.uniform(.25, .6)
            # Na terra, a borda da pista ondula até .3 m para dentro.
            room = max(0., road.edge-max(rx, rz)-(.35 if road.floor == 'terra' else .1))
            s, t = rng.uniform(-half, half), rng.uniform(-room, room)
            x, z = road.point(s, t)
            if not _open(road, spans, s, t, 4.5) or any(hypot(x-u, z-v) < 1.8 for u, v, _ in found):
                continue
            count = rng.randint(8, 11)
            # Pontos numa elipse: o aro é irregular e continua convexo, como o recorte exige.
            outline = [(rx*cos(a), rz*sin(a)) for a in ((i+rng.uniform(-.38, .38))*2*pi/count for i in range(count))]
            rim = [(x+u, z+v) for u, v in polygons.turned(outline, 0., 0., road.heading(s)+rng.uniform(-.4, .4))]
            found.append((x, z, _canon(rim)))
            break
    return found


def _patch(road, rng):
    """Contorno de um remendo em torno da origem: retângulo cortado à serra, vala atravessada ou mancha de tapa-buraco."""
    roll = rng.random()
    if roll < .28:
        w, h = rng.uniform(.6, 1.5), rng.uniform(.5, 1.2)
        return [(w/2*cos(a), h/2*sin(a)) for a in ((i+rng.uniform(-.3, .3))*pi/4 for i in range(8))]
    if roll < .46:
        w, h = rng.uniform(.45, .8), rng.uniform(.4, .92)*(road.edge-road.median/2)*(1 if road.median else 2)
    else:
        w, h = rng.uniform(.9, 3.2), rng.uniform(.7, 1.8)
    skew = min(w, h)*.08
    return [(x+rng.uniform(-skew, skew), z+rng.uniform(-skew, skew)) for x, z in polygons.rect(-w/2, -h/2, w/2, h/2)]


def _patches(road, spans, rng):
    """Remendos inteiros dentro da pista, fora dos cruzamentos e sem sobrepor outro da mesma rua."""
    half, found = road.length/2, []
    count = 0 if road.floor == 'terra' else round(road.patches*road.length/100)
    for _ in range(count):
        for _ in range(10):
            box = polygons.turned(_patch(road, rng), 0., 0., rng.uniform(-.05, .05))
            along, across = (max(abs(p[k]) for p in box) for k in (0, 1))
            if along > half or across > road.edge-.04:
                continue
            room = road.edge-.04-across
            s, t = rng.uniform(along-half, half-along), rng.uniform(-room, room)
            if not _open(road, spans, s, t, 4.5):
                continue
            x, z = road.point(s, t)
            patch = _canon([(x+u, z+v) for u, v in polygons.turned(box, 0., 0., road.heading(s))])
            if not any(polygons.overlaps(patch, q) for q in found) and all(
                    road.line.nearest(p)[0] < road.edge-.02 for p in patch):
                found.append(patch)
                break
    return found


def _dips(road, spans, crosswalks, rng):
    """Depressões da pista onde a água fica: (contorno, fundura de 0 na borda a 1 no centro)."""
    half, found = road.length/2, []
    for _ in range(round(road.wear*road.length/11)):
        for _ in range(6):
            a, b = rng.uniform(.5, 1.6), rng.uniform(.3, .75)
            low, high = road.median/2+b+.3, road.edge-b-.1
            if a > half or low > high:
                continue
            s, t = rng.uniform(a-half, half-a), rng.choice((-1, 1))*rng.uniform(low, high)
            if not streets._clear(s, spans, a+.3) or any(s0-a < s < s1+a for s0, s1 in crosswalks):
                continue
            x, z = road.point(s, t)
            turn = road.heading(s)+rng.uniform(-.08, .08)
            outline = polygons.turned([(a*cos(k), b*sin(k)) for k in ((i+rng.uniform(-.3, .3))*pi/6 for i in range(12))],
                                      0., 0., turn)
            p = _canon([(x+u, z+v) for u, v in outline])
            if any(polygons.overlaps(p, q) for q, _ in found) or any(road.line.nearest(q)[0] > road.edge-.02 for q in p):
                continue

            def deep(px, pz, x=x, z=z, a=a, b=b, turn=turn):
                (u, v), = polygons.turned([(px-x, pz-z)], 0., 0., -turn)
                return max(0., 1.-(u/a)**2-(v/b)**2)

            found.append((p, deep))
            break
    return found


def _gutters(road, spans, rng):
    """Sarjeta: beira da pista junto à guia, de largura irregular, em (polígono, fundura de 0 dentro a 1 na guia)."""
    if not road.sidewalk or road.curb <= 0:
        return []
    found, half = [], road.length/2
    count = max(1, round(road.length/1.5))
    for sign in (-1, 1):
        # De vez em quando a pista afunda junto à guia e a faixa alarga.
        widths = [rng.uniform(.4, .75) if rng.random() < .1+.12*road.wear else rng.uniform(.13, .3) for _ in range(count+1)]
        for i, (w0, w1) in enumerate(zip(widths, widths[1:])):
            s0, s1 = -half+road.length*i/count, -half+road.length*(i+1)/count
            if any(sp.a < s1 and s0 < sp.b for sp in spans):
                continue
            a, b = road.point(s0, sign*(road.edge-w0)), road.point(s1, sign*(road.edge-w1))
            if sign < 0:
                a, b = b, a

            def deep(x, z, width=min(w0, w1)):
                return max(0., 1.-max(0., road.edge-road.line.nearest((x, z))[0])/width)

            for q in road.line.band(*sorted((sign*(road.edge-max(w0, w1)), sign*road.edge)), s0, s1):
                if q := polygons.clip(_canon(q), b, a):
                    found.append((q, deep))
    return found


def _double_line(road, spans):
    """Dupla linha central da rua sem tipo, parada 4,1 m antes de cada cruzamento."""
    half, segments, start = road.length/2, [], -road.length/2
    for sp in spans:
        segments.append((start, sp.a-4.1))
        start = sp.b+4.1
    segments.append((start, half))
    return [(streets.PAINT, t0, t1, a, b) for a, b in segments if b-a > 1
            for t0, t1 in ((-.16, -.06), (.06, .16))]


def _dashes(road, spans, material, t0, t1, length, pitch):
    """Traços de `length` m a cada `pitch` m, sem os que encostam nos cruzamentos."""
    half = road.length/2
    marks = []
    for k in range(int(road.length//pitch)):
        s = -half+k*pitch+(pitch-length)/2
        if s+length <= half and all(s+length < sp.a-4.6 or s > sp.b+4.6 for sp in spans):
            marks.append((material, t0, t1, s, s+length))
    return marks


def _lanes(road, spans):
    """Eixo da rua com tipo: traço central sem canteiro, ou um tracejado em cada faixa."""
    if road.median:
        c = (road.median/2+road.edge)/2
        return [m for sign in (-1, 1) for m in _dashes(road, spans, streets.FADED, sign*c-.05, sign*c+.05, 2., 6.)]
    return _dashes(road, spans, streets.FADED, -.06, .06, 2., 5.)


def _stops(road, spans, crossings):
    """Linha de parada antes de cada faixa de pedestre, na faixa de quem vem daquele lado."""
    marks = []
    for s0, s1 in crossings:
        span = min(spans, key=lambda sp: min(abs(sp.a-s1), abs(sp.b-s0)))
        if abs(span.a-s1) < abs(span.b-s0):
            marks.append((streets.FADED, road.median/2+.15, road.edge-.25, s0-.9, s0-.6))
        else:
            marks.append((streets.FADED, -(road.edge-.25), -(road.median/2+.15), s1+.6, s1+.9))
    return marks


def _stripes(road, crossings):
    """Listras de cada faixa de pedestre, de uma borda da pista à outra."""
    marks, material = [], streets.FADED if road.kind else streets.STRIPE
    for s0, s1 in crossings:
        count = int((road.width-.6)/.9)
        for i in range(count):
            t = -road.edge+.3+(road.width-.6)*(i+.25)/count
            marks.append((material, t, t+.45*(road.width-.6)/count, s0, s1))
    return marks


def _worn(marks, wear, rng):
    """Corta cada traço em pedaços de .7 m e tira alguns, conforme o desgaste."""
    out = []
    for material, t0, t1, s0, s1 in marks:
        s = s0
        while s < s1:
            e = min(s+.7, s1)
            if rng.random() >= wear*.55:
                out.append((material, t0, t1, s, e))
            s = e
    return out


def _frayed(p, wear, rng):
    """Pedaço de tinta com um dos cantos comido pelo desgaste."""
    if rng.random() >= wear:
        return p
    i = rng.randrange(len(p))
    (x, z), ends = p[i], (p[i-1], p[(i+1) % len(p)])
    cut = [(x+(u-x)*k, z+(v-z)*k) for (u, v), k in zip(ends, (rng.uniform(.2, .8), rng.uniform(.2, .8)))]
    return p[:i]+cut+p[i+1:]


def _paint(road, spans, crossings, rng):
    """Pintura da pista e das faixas de pedestre: [(material, polígono)]."""
    marks = []
    if road.marks and not road.kind:
        marks += _double_line(road, spans)
    if road.marks and road.kind and (road.median or road.width >= 6):
        marks += _lanes(road, spans)+_stops(road, spans, crossings)
    marks += _stripes(road, crossings)
    if road.wear:
        marks = _worn(marks, road.wear, rng)
    return [(m, _frayed(_canon(q), road.wear, rng)) for m, t0, t1, s0, s1 in marks for q in road.line.band(t0, t1, s0, s1)]


def _within(x, z, poly):
    """Ponto (x, z) dentro de polígono simples, pela regra do raio."""
    inside = False
    for i in range(len(poly)):
        (ax, az), (bx, bz) = poly[i-1], poly[i]
        if (az > z) != (bz > z) and x < (bx-ax)*(z-az)/(bz-az)+ax:
            inside = not inside
    return inside


def _median_tufts(sectors, road, inner, size):
    """Mato solto no miolo do canteiro: de 1 a 2 tufos a cada .55 m, só onde o ponto cai dentro do miolo."""
    rng, half, reach = Random(f'canteiro/{road.id}'), road.length/2, road.median/2-.3
    for k in range(int(road.length/.55)):
        s = -half+(k+.5)*.55
        for _ in range(rng.randint(1, 2)):
            x, z = road.point(s, rng.uniform(-reach, reach))
            if any(_within(x, z, p) for p in inner):
                grounds._tuft(_sector(sectors, x, z, size).layer(DETAIL), (x, 0., z),
                              rng.uniform(.22, .38), rng.uniform(.10, .24), 6, rng)


def _medians(sectors, taken, stone, plan, size):
    """Canteiros: anel de concreto na volta e miolo de terra por dentro, com mato solto."""
    for road in plan.streets:
        if not road.median:
            continue
        inner = [_canon(p) for p in plan.median(road, .18)]
        for p in plan.median(road):
            p = _canon(p)
            stone.extend((road, .95, piece, Finish(streets.KERB)) for piece in polygons.carve(p, inner))
            taken.add(p)
        for p in inner:
            flat(sectors, _EARTH, p, 0., .8, 2., size)
        _median_tufts(sectors, road, inner, size)


def _hole(sectors, road, level, rim, center, size, rng):
    """Buraco raso: a capa quebrada na beira, o talude de brita e o fundo de terra; na pista asfaltada, alguns guardam água."""
    bottom, (cx, cz) = min(level-.03, -.062), center

    def ring(low, high, y):
        return [(cx+k*(x-cx), y, cz+k*(z-cz)) for x, z in rim for k in (rng.uniform(low, high),)]

    wall = streets.DIRT if road.material == streets.DIRT else streets.TAR
    top = [(x, level, z) for x, z in rim]
    ledge = ring(.84, .95, level+(bottom-level)*.55)
    foot = ring(.45, .72, bottom)
    for material, ao, outer, inner in ((wall, .62, top, ledge), (streets.GRAVEL, .66, ledge, foot)):
        for i in range(len(rim)):
            j = (i+1) % len(rim)
            _tilted(sectors, material, (outer[i], outer[j], inner[j]), ao, size)
            _tilted(sectors, material, (outer[i], inner[j], inner[i]), ao, size)
    floor = streets.GUTTER if road.material in _TARRED and rng.random() < .3 else _EARTH
    for i in range(len(rim)):
        _tilted(sectors, floor, ((cx, bottom, cz), foot[i], foot[(i+1) % len(rim)]), .55, size)
    for _ in range(rng.randint(4, 8)):
        # Brita solta: parte no fundo, parte espalhada na pista em volta.
        x, z = rng.choice(rim)
        inside = rng.random() < .4
        k = rng.uniform(.05, .4) if inside else rng.uniform(1.05, 1.5)
        x, z = cx+(x-cx)*k, cz+(z-cz)*k
        if inside or road.line.nearest((x, z))[0] < road.edge-.05:
            _pebble(sectors, x, bottom if inside else level, z, size, rng)


def _road_contacts(road, spans, crossings, items, footprints):
    fields = _Contacts()
    for x,z,turn,along,across in footprints:
        fields.add(x,z,turn,along+.05,across+.035,.65,6)
    for s,t,way,_,skew in items.cars:
        x,z = road.point(s,t)
        turn = road.heading(s)+skew+(0 if way > 0 else 2)
        fields.add(x,z,turn,2.02,.81,.59,6)
        for axle in pieces.AXLES:
            for offset in (-.68,.68):
                dx,dz = scenery.turned(axle,offset,turn)
                fields.add(x+dx,z+dz,turn,.35,.19,.49)
    if not road.kind or road.material not in _TARRED:
        return fields
    rng, half = Random(f'pneus/{road.id}'), road.length/2
    count = round(road.length*road.wear/8)
    for i in range(count):
        s = -half+(i+.5)*road.length/count+rng.uniform(-2.,2.)
        reach = rng.uniform(1.25,3.35)
        if abs(s)+reach >= half or not streets._clear(s,spans,reach) or any(
                a-reach < s < b+reach for a,b in crossings):
            continue
        mid = (road.edge+road.median*.5)*.5
        offset = min(.61,(road.edge-road.median*.5)*.27)
        side = rng.choice((-1,1))
        for t in (mid-offset,mid+offset):
            fields.add(*road.point(s,side*t),road.heading(s),reach,rng.uniform(.11,.18),rng.uniform(.08,.15),4)
    return fields


def _micro_patches(road, spans):
    """Pequenas marcas de reparo sem a junta escura dos recortes grandes."""
    if not road.kind or road.material not in _TARRED:
        return
    rng, half = Random(f'tapa-buracos/{road.id}'), road.length/2
    for _ in range(round(road.length*road.wear/6)):
        s = rng.uniform(-half+.4,half-.4)
        inner = road.median*.5+.24
        if inner >= road.edge-.28 or not streets._clear(s,spans,.6):
            continue
        t = rng.choice((-1,1))*rng.uniform(inner,road.edge-.28)
        width, depth = rng.uniform(.11,.39),rng.uniform(.065,.19)
        x,z = road.point(s,t)
        shape = [(width*cos(a),depth*sin(a)) for a in
                 ((k+rng.uniform(-.23,.23))*pi/4 for k in range(8))]
        p = _canon(polygons.turned([(x+u,z+v) for u,v in shape],x,z,road.heading(s)+rng.uniform(-.14,.14)))
        if all(road.median*.5 < road.line.nearest(q)[0] < road.edge for q in p):
            yield p,rng.uniform(.65,.79)


def _surface(sectors, taken, plan, road, items, size, footprints):
    """Pista com buracos, remendos, pintura, depressões e sarjeta, que saem antes; a pista recorta-se deles.

    Tudo respeita o vão dos bueiros, que o mobiliário fecha."""
    level, spans, ao = -road.curb, plan.spans[road.id], .9-.12*road.wear
    rng = Random(f'pista/{road.id}')
    drains = streets.drains(items)
    over = polygons.Masks(drains)
    contacts = _road_contacts(road,spans,plan.crosswalks[road.id],items,footprints)

    def lane(material, p, shade, sample, basin=None):
        # Na sarjeta a oclusão marca a fundura da água; um pneu não cria outra poça.
        if not basin and (bounds := contacts.index.near(p)):
            local = contacts.shade(bounds)
            masked = []
            for q in bounds:
                if hit := polygons.intersect(p,q):
                    for patch in polygons.carve(hit,masked):
                        flat(sectors,material,patch,level,shade,.16,size,sink=local)
                    masked.append(hit)
            for patch in polygons.carve(p,masked):
                flat(sectors,material,patch,level,shade,sample,size)
        else:
            flat(sectors,material,p,level,shade,sample,size,sink=basin)

    def claim(p):
        """O que p ainda encontra livre, que passa a ser dele."""
        pieces = _free(p, taken, over)
        for q in pieces:
            over.add(q)
        return pieces

    for x, z, rim in _holes(road, spans, rng):
        if any(polygons.overlaps(rim, p) for p in drains):
            continue
        over.add(rim)
        _hole(sectors, road, level, rim, (x, z), size, rng)
    tones = rng.sample((streets.ASPHALT, streets.TAR, streets.PALE), 3)
    for i, p in enumerate(_patches(road, spans, rng)):
        material, shade = tones[i % 3], rng.uniform(.76, .92)
        # Junta de betume em volta; nos remendos mais velhos ela já sumiu.
        inner = _inset(p, rng.uniform(.025, .055)) if rng.random() < .75 else p
        for q in claim(p):
            if inner and (middle := polygons.intersect(q, inner)):
                lane(material,middle,shade,3.)
            for seam in polygons.carve(q, [inner] if inner else ()):
                lane(streets.TAR,seam,.55,3.)
    for m, p in _paint(road, spans, plan.crosswalks[road.id], rng):
        for q in claim(p):
            lane(m,q,.82-.3*road.wear if m != streets.FADED else ao,6.)
    if road.kind and road.material in _TARRED:
        for wet, sample in ((_dips(road, spans, plan.crosswalks[road.id], rng), .5), (_gutters(road, spans, rng), 3.)):
            for p, deep in wet:
                for q in claim(p):
                    lane(streets.GUTTER,q,ao,sample,lambda x,z: .23*deep(x,z))
    for p, shade in _micro_patches(road,spans):
        for q in claim(p):
            lane(road.material,q,shade,3.)
    for p in plan.roads[road.id]:
        p = _canon(p)
        # Um quadrado de cada vez: só os recortes dele repartem a pista.
        for cell, _ in polygons.grid(p, 3.):
            for q in _free(cell, taken, over):
                lane(road.material,q,ao,3.)
        taken.add(p)


def _ramps(sectors, walked, roads, road, crossing, size):
    """Rampa de cada lado da faixa de pedestre: desce do nível da pista até a calçada; nunca sobre pista."""
    level, middle, f = -road.curb, (crossing[0]+crossing[1])/2, min(1., road.sidewalk-.4)

    def lift(x, z):
        away = road.line.nearest((x, z))[0]
        return level*(1-min(1., max(0., (away-road.edge)/f)))

    for sign in (-1, 1):
        for q in road.line.band(*sorted((sign*road.edge, sign*(road.edge+f))), middle-.8, middle+.8):
            q = _canon(q)
            for piece in _free(q, walked, roads):
                flat(sectors, streets.KERB, piece, 0., .86, 2., size, lift)
            walked.add(q)
        for end, toward in ((middle-.8, 1.), (middle+.8, -1.)):
            (x0, z0), (x1, z1) = road.point(end, sign*road.edge), road.point(end, sign*(road.edge+f))
            u, v = road.line.ways[road.line.segment(end)]
            _face(_sector(sectors, (x0+x1)/2, (z0+z1)/2, size)[streets.KERB],
                  [(x0, level, z0), (x0, 0., z0), (x1, 0., z1)], .86, (u*toward, 0., v*toward))


def _slabs(road, foot, rng):
    """Placas da calçada da rua com tipo, em fileiras desencontradas: (polígono, oclusão, acabamento)."""
    rows = max(1, round((road.sidewalk-_STRIP)/.9))
    for sign in (-1, 1):
        lines = [road.edge+_STRIP+(road.sidewalk-_STRIP)*i/rows+(rng.uniform(-.07, .07) if 0 < i < rows else 0.)
                 for i in range(rows+1)]
        for row in range(rows):
            near, far = lines[row], lines[row+1]
            lo = foot.start
            while lo < foot.end:
                hi = lo+rng.uniform(.75, 1.35)
                if foot.end-hi < .5:
                    hi = foot.end
                gap, bevel = rng.uniform(.005, .012), .006+.02*road.wear*rng.random()
                material = streets.SLAB_DARK if rng.random() < .38 else streets.SLAB
                ao = rng.uniform(.76, .96)
                # Cantos lascados só nas juntas: a guia fica inteira.
                chips = [(end, side, rng.uniform(.03, .13)) for end in (0, 1) for side in (0, 1)
                         if 0 < row+side < rows and rng.random() < .35*road.wear]
                for q in foot.band(*sorted((sign*(near if row else road.edge), sign*far)), lo, hi):
                    q = _canon(q)
                    i = foot.segment(foot.nearest(polygons.centroid(q))[1])
                    (px, pz), (u, v), start = foot.points[i], foot.ways[i], foot.starts[i]

                    def plane(s, t, along, across):
                        """Plano que passa por (s, t) do lado `sign`, com a direção dada no quadro da rua."""
                        s, t, across = s-start, sign*t, sign*across
                        return px+u*s-v*t, pz+v*s+u*t, u*along-v*across, v*along+u*across

                    # Numa dobra, cada trecho só tem a junta que cai nele.
                    ends = start <= lo, hi <= foot.starts[i+1]
                    planes = [plane(s, 0., along, 0.) for s, along, here in ((lo, 1., ends[0]), (hi, -1., ends[1])) if here]
                    if row:
                        planes.append(plane(0., near, 0., 1.))
                    if row < rows-1:
                        planes.append(plane(0., far, 0., -1.))
                    for end, side, chip in chips:
                        if not ends[end]:
                            continue
                        along, across = (-.7071 if end else .7071), (-.7071 if side else .7071)
                        planes.append(plane((hi if end else lo)+along*chip, (far if side else near)+across*chip, along, across))
                    kerb = None if row else plane(0., near, 0., 1.)
                    tilt = (ao-.86)*.065*road.wear
                    slope = plane((lo+hi)/2, (near+far)/2, tilt, -.6*tilt) if abs(tilt) > .0005 else None
                    yield q, ao, Finish(material, kerb, tuple(planes), gap, bevel, slope)
                lo = hi


def _slab(sectors, piece, ao, finish, size, grime=None):
    """Um pedaço de placa: guia, junta de terra, chanfro e topo."""
    material, kerb, planes, gap, bevel, slope = finish
    top, normal = None, (0., 1., 0.)
    if slope:
        cx, cz, dx, dz = slope

        def top(x, z):
            return (x-cx)*dx+(z-cz)*dz

        normal = grounds._unit((-dx, 1., -dz))
    if kerb:
        piece, edge = _halves(piece, kerb, 0.)
        if edge:
            flat(sectors, streets.KERB, edge, 0., .95, 2., size)
    for plane in planes:
        if piece:
            piece, joint = _halves(piece, plane, gap)
            if joint:
                flat(sectors, _EARTH, joint, -_SUNK, .72, 6., size)

    def height(x, z):
        away = min((x-a)*u+(z-b)*v for a, b, u, v in planes)-gap
        progress = min(1., max(0., away/bevel))
        return -.7*_SUNK*(1.-progress) + (top(x, z)*progress if slope else 0.)

    for plane in planes:
        if piece:
            piece, worn = _halves(piece, plane, gap+bevel)
            if worn:
                _tilted(sectors, material, [(x, height(x, z), z) for x, z in worn], ao-.08, size)
    if piece:
        flat(sectors,material,piece,0.,ao,.34 if grime else 2.,size,lift=top,sink=grime,normal=normal)


def _walk(sectors, walked, roads, stone, plan, road, size):
    """Rampas nas faixas, placas da calçada com junta de terra e o que sobrar dela; nunca sobre pista."""
    if road.kind and road.sidewalk > .8:
        for crossing in plan.crosswalks[road.id]:
            _ramps(sectors, walked, roads, road, crossing, size)
    if not road.sidewalk:
        return
    foot = plan.lines[road.id][1]
    plain = Finish(streets.SLAB if road.kind else _CONCRETE)
    if road.kind:
        for q, ao, finish in _slabs(road, foot, Random(f'placas/{road.id}')):
            stone.extend((road, ao, piece, finish) for piece in _free(q, walked, roads))
            walked.add(q)
    else:
        count = max(1, round((foot.end-foot.start)/1.6))
        for sign in (-1, 1):
            side = sorted((sign*road.edge, sign*road.reach))
            for i in range(count):
                lo = foot.start+(foot.end-foot.start)*i/count
                hi = foot.start+(foot.end-foot.start)*(i+1)/count
                ao = .9+.06*sin(2.3*lo+sign)
                slabs = [_canon(q) for q in foot.band(*side, lo, hi-_JOINT)]
                joints = [_canon(q) for q in foot.band(*side, hi-_JOINT, hi)]
                for q in slabs:
                    stone.extend((road, ao, piece, plain) for piece in _free(q, walked, roads))
                for q in joints:
                    for piece in _free(q, walked, roads):
                        flat(sectors, _EARTH, piece, -.006, .8, 6., size)
                for q in slabs+joints:
                    walked.add(q)
    for w in plan.walks[road.id]:
        w = _canon(w)
        stone.extend((road, .9, piece, plain) for piece in _free(w, walked, roads))
        walked.add(w)


def _bed(road, roads, crosswalks, s, t):
    """Canteiro da árvore em (s, t), junto à guia; None onde ele tomaria uma travessia, a pista ou o lote."""
    wide = min(max(.72, min(.9, road.sidewalk/2)), road.sidewalk-_STRIP-.01)
    if any(a < s+wide/2 and s-wide/2 < b for a, b in crosswalks):
        return None
    turn, side = road.heading(s), 1 if t > 0 else -1
    # Por fora de uma curva a guia avança sobre o quadrado: ele recua até soltar a fita dela.
    for back in (0., .04, .08, .12):
        across = side*(road.edge+_STRIP+.01+back+wide/2)
        bed = Bed(*road.point(s, across), turn, wide/2, t-across)
        room = _square(bed.x, bed.z, turn, wide/2+_STRIP)
        if all(road.line.nearest(p)[0] <= road.reach+1e-6 for p in bed.outline) and not any(
                polygons.overlaps(room, q) for q in roads.near(room)):
            return bed
    return None


def _beds(plan, items, roads):
    """Canteiros das árvores de calçada: {rua: [Bed]}. As do canteiro central já nascem na terra."""
    return {road.id: [bed for s, t, _ in items[road.id].trees if abs(t) > road.edge
                      and (bed := _bed(road, roads, plan.crosswalks[road.id], s, t))] for road in plan.streets}


def _brick(s, base, rng):
    """Tijolo gasto da moldura: quina comida e topo torto, no máximo 6 mm acima da calçada."""
    cx, cz = polygons.centroid(base)
    level, ao = rng.uniform(-.007, .003), rng.uniform(.66, .92)
    top = []
    for x, z in base:
        k = 1.-rng.uniform(.03, .14)
        top.append((cx+(x-cx)*k, level+rng.uniform(-.003, .003), cz+(z-cz)*k))
    _face(s, top, ao, (0., 1., 0.))
    for i, (x, z) in enumerate(base):
        u, v = base[i-1]
        _face(s, [(u, -_SOIL, v), (x, -_SOIL, z), top[i], top[i-1]], ao*.8, ((u+x)/2-cx, 0., (v+z)/2-cz))


def _planter(sectors, bed, wear, size, rng):
    """Terra escura, moldura de tijolo com falhas e mato rasteiro; a calçada já saiu recortada."""
    half = bed.half
    flat(sectors, streets.DIRT, bed.outline, -_SOIL, .56, 3., size)
    m, count = Model(), round((2*half-_BRICK)/.2)
    pitch = (2*half-_BRICK)/count
    for side in range(4):
        # Espessura da laje à vista no corte, por trás das juntas e dos tijolos que faltam.
        (ax, az), (bx, bz), (u, v) = (scenery.turned(*p, side) for p in ((-half, -half), (half, -half), (0., 1.)))
        _face(m[_EARTH], [(ax, 0., az), (bx, 0., bz), (bx, -_SOIL, bz), (ax, -_SOIL, az)], .5, (u, 0., v))
        for i in range(count):
            if rng.random() < .04+.1*wear:
                continue
            a = -half+i*pitch
            base = polygons.rect(a+.005, -half+.004, a+pitch-.005, -half+_BRICK-rng.uniform(0., .012))
            _brick(m[_CLAY], [scenery.turned(*p, side) for p in base], rng)
    tufts, room = m.layer(DETAIL), half-_BRICK
    for _ in range(rng.randint(9, 15)):
        # Em volta do tronco; o que passaria da terra fica encostado nos tijolos.
        a, r = rng.uniform(0., 2*pi), rng.uniform(.23, .5)
        x, z = (min(room, max(-room, c)) for c in (r*cos(a), bed.trunk+r*sin(a)))
        grounds._grass(tufts,(x,-_SOIL,z),rng.uniform(.045,.075),9,.0028,.37,rng)
    place(_sector(sectors, bed.x, bed.z, size), m, bed.x, bed.z, bed.turn)


def _pebble(sectors, x, y, z, size, rng):
    """Pedrisco: cone baixo e torto, visível só de perto."""
    r, count = rng.uniform(.008, .026), rng.randint(4, 5)
    base = [(x+r*k*cos(a), y, z+r*k*sin(a)) for a, k in (((i+rng.uniform(-.2, .2))*2*pi/count, rng.uniform(.7, 1.2))
                                                         for i in range(count))]
    top = x+rng.uniform(-.3, .3)*r, y+r*rng.uniform(.6, 1.), z+rng.uniform(-.3, .3)*r
    for i in range(count):
        _tilted(sectors, streets.GRAVEL, (base[i-1], base[i], top), .85, size, DETAIL | scenery.SMALL)


def _litter(sectors, plan, road, items, gates, size):
    """Pedrisco e folhas na sarjeta e tufos nas juntas da guia e do muro, fora de cruzamentos, faixas e portões."""
    if not road.kind or not road.sidewalk:
        return
    rng, half, level = Random(f'detrito/{road.id}'), road.length/2, -road.curb
    spans, crosswalks = plan.spans[road.id], plan.crosswalks[road.id]
    drains = polygons.Masks(streets.drains(items))

    def spot(s, t):
        """O ponto do bairro, ou None onde a rua precisa ficar limpa."""
        if abs(s) > half or not streets._clear(s, spans, .5) or any(a-.3 < s < b+.3 for a, b in crosswalks):
            return None
        x, z = road.point(s, t)
        if any(x0-.6 < x < x1+.6 and z0-.6 < z < z1+.6 for x0,z0,x1,z1 in gates):
            return None
        patch = polygons.rect(x-.07,z-.07,x+.07,z+.07)
        return None if any(polygons.overlaps(patch,p) for p in drains.near(patch)) else (x,z)

    for sign in (-1, 1):
        for k in range(int(road.length/1.2)):
            s = -half+(k+rng.random())*1.2
            if rng.random() < .1+.35*road.wear:
                for _ in range(rng.randint(2, 5)):
                    if at := spot(s+rng.gauss(0., .22), sign*(road.edge-rng.uniform(.03, .28))):
                        _pebble(sectors, at[0], level, at[1], size, rng)
            for t, y in ((road.edge-.02, level), (road.reach-.05, 0.)):
                if rng.random() < .04+.3*road.wear and (at := spot(s+rng.uniform(-.4, .4), sign*t)):
                    grounds._grass(_sector(sectors,*at,size).layer(DETAIL),(at[0],y,at[1]),
                                   rng.uniform(.055,.12),rng.randint(7,14),.0027,.39,rng)
    for s, t, _ in items.trees:
        if abs(t) < road.edge:
            continue
        for _ in range(rng.randint(7,14)):
            if at := spot(s+rng.gauss(0.,.77),(road.edge-rng.uniform(.075,.36))*(1 if t > 0 else -1)):
                a,r = rng.uniform(0.,2*pi),rng.uniform(.021,.053)
                u,v = r*cos(a),r*sin(a)
                (x,z),y = at,level+.004
                material = rng.choice((_CLAY,grounds._GRASS[2],grounds._BARK))
                _tilted(sectors,material,((x-u,y,z-v),(x-.42*v,y+.005,z+.42*u),
                        (x+u,y+.002,z+v),(x+.31*v,y+.003,z-.31*u)),rng.uniform(.61,.9),size,DETAIL | scenery.SMALL)


def verges(sectors, plan, blocked, size, level):
    """Pedrisco e capim só sobre a terra livre do lado de fora da calçada."""
    for road in plan.streets:
        if road.sidewalk <= 0. or not road.kind:
            continue
        rng = Random(f'acostamento/{road.id}')
        plants = Random(f'folhagem/{road.id}')
        spans, crossings = plan.spans[road.id], plan.crosswalks[road.id]
        half = road.length / 2

        def sample(s, t, margin):
            if abs(s)+margin > half or not streets._clear(s, spans, margin) or any(a-margin < s < b+margin for a,b in crossings):
                return None
            x, z = road.point(s, t)
            box = polygons.rect(x-margin, z-margin, x+margin, z+margin)
            if any(polygons.overlaps(box, p) for p in blocked.near(box)):
                return None
            return x, z

        for side in (-1, 1):
            for k in range(int(road.length / 1.55)):
                if rng.random() > .35 + .48 * road.wear:
                    continue
                s = -half + (k+.5)*1.55 + rng.uniform(-.32,.32)
                if plants.random() < .48:
                    t = side * (road.reach + plants.uniform(.58, 1.32))
                    if at := sample(s, t, .46):
                        x, z = at
                        bed = _sector(sectors, x, z, size).layer(DETAIL)
                        grounds._tuft(bed, (x, level, z), plants.uniform(.22, .34),
                                      plants.uniform(.30, .58), 15, plants)
                # Junto à laje há brita miúda; o capim nasce mais atrás em grupos quebrados.
                for _ in range(rng.randint(4, 9)):
                    if at := sample(s+rng.uniform(-.42,.42), side*(road.reach+rng.uniform(.065,.39)), .042):
                        _pebble(sectors, at[0], level, at[1], size, rng)
                for _ in range(rng.randint(1, 3)):
                    if at := sample(s+rng.uniform(-.47,.47), side*(road.reach+rng.uniform(.30,.84)), .24):
                        x, z = at
                        grounds._grass(_sector(sectors,x,z,size).layer(DETAIL),(x,level,z),
                                       rng.uniform(.075,.155),rng.randint(8,16),.0032,rng.uniform(.34,.66),rng)


def _side_contacts(road, items):
    marks = _Contacts()
    for x,z,turn in streets.posts(road,items):
        marks.add(x,z,turn,.46,.37,.34)
    for kind,x,z,turn,*_ in items.items:
        if kind in ('lixeira','saco'):
            marks.add(x,z,turn,.41,.34,.28)
    return marks


def _walk_grime(road, p, contacts, gates):
    """Faixas na base do muro e da guia, mais a sombra localizada dos pés do mobiliário."""
    local = contacts.around(p)
    edge = road.kind and any(min(abs(away-road.edge),abs(away-road.reach)) < .31
                             for away in (road.line.nearest(at)[0] for at in p))
    if not local and not edge:
        return None

    def grime(x,z):
        dark = local(x,z) if local else 0.
        if not edge:
            return dark
        t, s, *_ = road.line.nearest((x,z))
        uneven = .79+.13*sin(s*1.71)+.08*sin(s*7.2)
        curb = .22*_falloff(abs(t-road.edge)/(.26*uneven))
        if abs(t-road.reach) < .3 and not any(a < x < c and b < z < d for a,b,c,d in gates):
            return max(dark,curb,.28*uneven*_falloff(abs(t-road.reach)/(.31*uneven)))
        return max(dark,curb)

    return grime


def _curbs(sectors, plan, stone, items, gates, size):
    """Guias: face vertical onde o concreto encontra a pista; nas ruas com tipo, fita de `_STRIP` m no concreto."""
    roads = polygons.Masks([_canon(p) for road in plan.streets for p in plan.roads[road.id]])
    strips = []
    for owner, _, piece, _ in stone:
        level = -owner.curb
        chamfer = min(.014, owner.curb*.4)
        for i in range(len(piece)):
            (ax, az), (bx, bz) = piece[i-1], piece[i]
            length = hypot(bx-ax, bz-az)
            if length < .01 or level > -.001:
                continue
            ex, ez = (bx-ax)/length, (bz-az)/length
            box = polygons.rect(min(ax, bx)-.01, min(az, bz)-.01, max(ax, bx)+.01, max(az, bz)+.01)
            for q in roads.near(box):
                for j in range(len(q)):
                    (cx, cz), (dx, dz) = q[j-1], q[j]
                    if ex*(dx-cx)+ez*(dz-cz) >= 0 or abs(ex*(cz-az)-ez*(cx-ax)) > 1e-3 \
                            or abs(ex*(dz-az)-ez*(dx-ax)) > 1e-3:
                        continue
                    ta, tb = ex*(cx-ax)+ez*(cz-az), ex*(dx-ax)+ez*(dz-az)
                    lo, hi = max(0., min(ta, tb)), min(length, max(ta, tb))
                    if hi-lo < .01:
                        continue
                    p0, p1 = (ax+ex*lo, az+ez*lo), (ax+ex*hi, az+ez*hi)
                    kerb = _sector(sectors,(p0[0]+p1[0])/2,(p0[1]+p1[1])/2,size)[
                        streets.KERB if owner.kind else _CONCRETE]
                    if owner.kind:
                        start = len(kerb.positions)
                        for x,y,z,shade in ((p0[0],-chamfer,p0[1],.84),(p1[0],-chamfer,p1[1],.84),
                                            (p1[0],level,p1[1],.47),(p0[0],level,p0[1],.47)):
                            kerb.vertex((x,y,z),(-ez,0.,ex),((x*ex+z*ez)*.5,y*.5),shade+.05*sin(x*3.9+z*2.3))
                        kerb.quad(start,start+3,start+2,start+1)
                    else:
                        _face(kerb,[(p0[0],0.,p0[1]),(p1[0],0.,p1[1]),(p1[0],level,p1[1]),(p0[0],level,p0[1])],
                              .7,(-ez,0.,ex))
                    if owner.kind:
                        # A fita fica do lado do concreto: o lado oposto ao centro da pista.
                        ox, oz = ez*_STRIP, -ex*_STRIP
                        mx, mz = polygons.centroid(q)
                        if ox*(mx-p0[0])+oz*(mz-p0[1]) > 0:
                            ox, oz = -ox, -oz
                        strips.append((_canon([p0,p1,(p1[0]+ox,p1[1]+oz),(p0[0]+ox,p0[1]+oz)]),
                                       owner, p0, ox*chamfer/(_STRIP**2), oz*chamfer/(_STRIP**2), chamfer))
    cut = polygons.Masks(p for p,*_ in strips)
    contacts = {road.id: _side_contacts(road,items[road.id]) for road in plan.streets}
    for owner, ao, piece, finish in stone:
        for q in polygons.carve(piece, cut.near(piece)):
            _slab(sectors,q,ao,finish,size,_walk_grime(owner,q,contacts[owner.id],gates))
    medians = polygons.Masks(_canon(p) for road in plan.streets for p in plan.median(road))
    asphalt = polygons.Masks(q for road in plan.streets for p in plan.roads[road.id]
                             for q in polygons.carve(_canon(p), medians.near(_canon(p))))
    placed = polygons.Masks()
    for strip, owner, (x0, z0), dx, dz, chamfer in strips:
        def lift(x, z):
            return (x-x0)*dx+(z-z0)*dz-chamfer

        normal = grounds._unit((-dx, 1., -dz))
        for piece in polygons.carve(strip, asphalt.near(strip)):
            for q in polygons.carve(piece, placed.near(piece)):
                flat(sectors,streets.KERB,q,0.,.91,.25,size,lift=lift,
                     sink=_walk_grime(owner,q,contacts[owner.id],gates),normal=normal)
                placed.add(q)


def _furnish(sectors, plan, road, items, size):
    """Postes e fios, árvores, carros e o mobiliário; cada peça vai ao setor onde fica."""
    rng = Random(f'copas/{road.id}')
    posts = streets.posts(road, items)
    # Um transformador a cada quatro postes.
    turn_of = Random(f'transformador/{road.id}').randrange(4) % max(1, min(4, len(posts)))
    for i, (x, z, turn) in enumerate(posts):
        m = Model()
        pieces.pole(m, Random(f'poste/{road.id}/{i}'), i % 4 == turn_of)
        place(_sector(sectors, x, z, size), m, x, z, turn)
    for i, (a, b) in enumerate(zip(items.poles, items.poles[1:])):
        if b-a <= _SPAN:
            x, z = road.point((a+b)/2, -road.edge)
            pieces.wires(_sector(sectors, x, z, size), posts[i], posts[i+1], Random(f'fios/{road.id}/{i}'))
    for s, t, height in items.trees:
        x, z = road.point(s, t)
        scenery.tree(_sector(sectors, x, z, size), rng, x, z, height, road.canopy)
    for i, (s, t, way, color, skew) in enumerate(items.cars):
        x, z = road.point(s, t)
        m = Model()
        pieces.car(m, color, Random(f'carro/{road.id}/{i}'))
        place(_sector(sectors,x,z,size),m,x,z,road.heading(s)+skew+(0 if way > 0 else 2),-road.curb)
    for kind, x, z, turn, y, extra in items.items:
        m = Model()
        pieces.build(kind, m, extra)
        place(_sector(sectors, x, z, size), m, x, z, turn, y)
    if road.floor == 'terra' and not road.sidewalk:
        _tufts(sectors, road, plan.spans[road.id], size)


def _tufts(sectors, road, spans, size):
    """Mato junto às margens dos becos de terra, fora dos cruzamentos."""
    rng, half = Random(f'mato/{road.id}'), road.length/2
    for k in range(int(road.length/.9)):
        s = -half+(k+.5)*.9
        for sign in (-1, 1):
            if rng.random() < .55 and all(s < sp.a or sp.b < s for sp in spans):
                x, z = road.point(s, sign*(road.edge+rng.uniform(.1, .5)))
                grounds._tuft(_sector(sectors, x, z, size).layer(DETAIL), (x, 0., z), .3,
                              rng.uniform(.25, .5), 6, rng)


def build(plan, items, size, gates=(), *, contacts=None):
    """Malhas das ruas por setor; `gates` são entradas sem detrito e `contacts` são pegadas de modelos por rua."""
    sectors = defaultdict(Model)
    taken, stone = polygons.Masks(), []
    roads = polygons.Masks(q for road in plan.streets for q in plan.roads[road.id])
    beds = _beds(plan, items, roads)
    # Antes de qualquer placa: a calçada de todas as ruas já sai recortada em volta das árvores.
    walked = polygons.Masks(bed.outline for found in beds.values() for bed in found)
    _medians(sectors, taken, stone, plan, size)
    for road in sorted(plan.streets, key=lambda r: -r.width):
        _surface(sectors,taken,plan,road,items[road.id],size,contacts.get(road.id,()) if contacts else ())
        _walk(sectors, walked, roads, stone, plan, road, size)
        _furnish(sectors, plan, road, items[road.id], size)
        rng = Random(f'pé de árvore/{road.id}')
        for bed in beds[road.id]:
            _planter(sectors, bed, road.wear, size, rng)
        _litter(sectors, plan, road, items[road.id], gates, size)
    _curbs(sectors,plan,stone,items,gates,size)
    return sectors
