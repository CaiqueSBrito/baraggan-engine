"""Malha do chão das ruas: pista, remendos, buracos, pintura, calçada, guia, rampas e mobiliário.

Cada polígono sai em ordem canônica (área positiva), e cada face plana olha para cima. A malha é dividida em
setores de `size` metros; cada peça vai ao setor onde está o seu centro."""
from collections import defaultdict
from math import atan2, cos, hypot, pi, sin
from random import Random

import furniture as pieces
import grounds
import polygons
import scenery
import streets
from scenery import DETAIL, Model, place

_CONCRETE, _EARTH, _LEAF = grounds._CONCRETE, grounds._EARTH, grounds._LEAF
_SPAN = 44.  # Maior vão de fio entre dois postes.
_JOINT = .018  # Junta entre as lajes da calçada.


def _canon(p):
    """Ordem canônica: área positiva, para que a normal das faces aponte para cima."""
    return p if polygons.area(p) > 0 else p[::-1]


def _sector(sectors, x, z, size):
    return sectors[int(x//size), int(z//size)]


def flat(sectors, material, p, y, ao, sample, size, lift=None):
    """Malha plana de p em y (mais `lift(x, z)`, se dado), dividida em passos de `sample` metros."""
    scale = streets.METERS.get(material, 1)
    for piece, (i, j) in polygons.grid(_canon(p), sample):
        s = sectors[int((i*sample+sample/2)//size), int((j*sample+sample/2)//size)][material]
        first = len(s.positions)
        for x, z in piece:
            shade = ao-.05*(.5+.5*sin(x*.83+z*.38)*cos(z*.67-x*.4))
            s.vertex((x, y+(lift(x, z) if lift else 0.), z), (0., 1., 0.), (x/scale, -z/scale), shade)
        s.faces.extend((first, first+k, first+k+1) for k in range(1, len(piece)-1)
                       if abs(polygons.area([piece[0], piece[k], piece[k+1]])) > 1e-12)


def _face(s, pts, ao, toward):
    """Face de pts, virada para `toward`."""
    normal = grounds._cross(grounds._sub(pts[1], pts[0]), grounds._sub(pts[2], pts[0]))
    s.polygon(pts if grounds._dot(normal, toward) >= 0 else pts[::-1], ao)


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
            s, t = rng.uniform(-half, half), rng.uniform(-(road.edge-.9), road.edge-.9)
            x, z = road.point(s, t)
            if not _open(road, spans, s, t, 4.5) or any(hypot(x-u, z-v) < 1.6 for u, v, _ in found):
                continue
            rx, rz = rng.uniform(.35, .75), rng.uniform(.35, .75)
            outline = [(rx*cos(a), rz*sin(a)) for a in (i*pi/4+rng.uniform(-.2, .2) for i in range(8))]
            rim = [(x+u, z+v) for u, v in polygons.turned(outline, 0., 0., road.heading(s))]
            found.append((x, z, _canon(rim)))
            break
    return found


def _patches(road, spans, rng):
    """Remendos retangulares alinhados com a rua, sem sobrepor outro remendo da mesma rua."""
    half, found = road.length/2, []
    count = 0 if road.floor == 'terra' else round(road.patches*road.length/100)
    for _ in range(count):
        for _ in range(6):
            s, t = rng.uniform(-half, half), rng.uniform(-(road.edge-.5), road.edge-.5)
            w, h = rng.uniform(1., 3.), rng.uniform(.8, 1.8)
            turn = road.heading(s)+rng.uniform(-.06, .06)*pi/2
            if not _open(road, spans, s, t, 4.5):
                continue
            x, z = road.point(s, t)
            box = polygons.turned(polygons.rect(-w/2, -h/2, w/2, h/2), 0., 0., turn)
            patch = _canon([(x+u, z+v) for u, v in box])
            if not any(polygons.overlaps(patch, q) for q in found):
                found.append(patch)
                break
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
        return [m for sign in (-1, 1) for m in _dashes(road, spans, streets.STRIPE, sign*c-.05, sign*c+.05, 2., 6.)]
    return _dashes(road, spans, streets.PAINT, -.06, .06, 2., 5.)


def _stops(road, spans, crossings):
    """Linha de parada antes de cada faixa de pedestre, na faixa de quem vem daquele lado."""
    marks = []
    for s0, s1 in crossings:
        span = min(spans, key=lambda sp: min(abs(sp.a-s1), abs(sp.b-s0)))
        if abs(span.a-s1) < abs(span.b-s0):
            marks.append((streets.STRIPE, road.median/2+.15, road.edge-.25, s0-.9, s0-.6))
        else:
            marks.append((streets.STRIPE, -(road.edge-.25), -(road.median/2+.15), s1+.6, s1+.9))
    return marks


def _stripes(road, crossings):
    """Listras de cada faixa de pedestre, de uma borda da pista à outra."""
    marks = []
    for s0, s1 in crossings:
        count = int((road.width-.6)/.9)
        for i in range(count):
            t = -road.edge+.3+(road.width-.6)*(i+.25)/count
            marks.append((streets.STRIPE, t, t+.45*(road.width-.6)/count, s0, s1))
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
    return [(m, _canon(q)) for m, t0, t1, s0, s1 in marks for q in road.line.band(t0, t1, s0, s1)]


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
            stone.extend((road, .95, piece) for piece in polygons.carve(p, inner))
            taken.add(p)
        for p in inner:
            flat(sectors, _EARTH, p, 0., .8, 2., size)
        _median_tufts(sectors, road, inner, size)


def _hole(sectors, road, level, rim, center, size):
    """Buraco: aro no nível da pista e paredes rasas até um fundo de terra."""
    bottom, (cx, cz) = min(level-.03, -.062), center
    inner = [(cx+.6*(x-cx), cz+.6*(z-cz)) for x, z in rim]
    wall = streets.DIRT if road.material == streets.DIRT else streets.ASPHALT
    flat(sectors, _EARTH, inner, bottom, .55, 3., size)
    for i, (ax, az) in enumerate(rim):
        bx, bz = rim[(i+1) % len(rim)]
        dx, dz = inner[(i+1) % len(rim)], inner[i]
        mx, mz = (ax+bx)/2, (az+bz)/2
        quad = [(ax, level, az), (bx, level, bz), (dx[0], bottom, dx[1]), (dz[0], bottom, dz[1])]
        _face(_sector(sectors, mx, mz, size)[wall], quad, .7, (cx-mx, 1., cz-mz))


def _surface(sectors, taken, plan, road, size):
    """Pista com buracos, remendos e pintura; remendos e pintura saem antes, e a pista recorta-se deles."""
    level, spans = -road.curb, plan.spans[road.id]
    rng = Random(f'pista/{road.id}')
    holes = _holes(road, spans, rng)
    rims = [rim for _, _, rim in holes]
    patches = [q for p in _patches(road, spans, rng) for q in _free(p, taken, polygons.Masks(rims))]
    paint = [(m, q) for m, p in _paint(road, spans, plan.crosswalks[road.id], rng)
             for q in _free(p, taken, polygons.Masks(rims+patches))]
    over = polygons.Masks(rims+patches+[q for _, q in paint])
    for x, z, rim in holes:
        _hole(sectors, road, level, rim, (x, z), size)
    for q in patches:
        flat(sectors, streets.ASPHALT, q, level, .72, 3., size)
    for m, q in paint:
        flat(sectors, m, q, level, .82-.3*road.wear, 6., size)
    for p in plan.roads[road.id]:
        p = _canon(p)
        for piece in polygons.carve(p, taken.near(p)):
            for q in polygons.carve(piece, over.near(piece)):
                flat(sectors, road.material, q, level, .9-.12*road.wear, 3., size)
        taken.add(p)


def _ramps(sectors, walked, roads, road, crossing, size):
    """Rampa de cada lado da faixa de pedestre: desce do nível da pista até a calçada; nunca sobre pista."""
    level, middle, f = -road.curb, (crossing[0]+crossing[1])/2, min(1., road.sidewalk-.4)

    def lift(x, z):
        away = road.line.nearest((x, z))[0]
        return level*(1-min(1., max(0., (away-road.edge)/f)))

    for sign in (-1, 1):
        for q in road.line.band(sign*road.edge, sign*(road.edge+f), middle-.8, middle+.8):
            q = _canon(q)
            for piece in _free(q, walked, roads):
                flat(sectors, _CONCRETE, piece, 0., .86, 2., size, lift)
            walked.add(q)
        for end, toward in ((middle-.8, 1.), (middle+.8, -1.)):
            (x0, z0), (x1, z1) = road.point(end, sign*road.edge), road.point(end, sign*(road.edge+f))
            u, v = road.line.ways[road.line.segment(end)]
            _face(_sector(sectors, (x0+x1)/2, (z0+z1)/2, size)[_CONCRETE],
                  [(x0, level, z0), (x0, 0., z0), (x1, 0., z1)], .86, (u*toward, 0., v*toward))


def _walk(sectors, walked, roads, stone, plan, road, size):
    """Rampas nas faixas, lajes da calçada com junta de terra e o que sobrar dela; nunca sobre pista."""
    if road.kind and road.sidewalk > .8:
        for crossing in plan.crosswalks[road.id]:
            _ramps(sectors, walked, roads, road, crossing, size)
    if not road.sidewalk:
        return
    foot = plan.lines[road.id][1]
    count = max(1, round((foot.end-foot.start)/1.6))
    for sign in (-1, 1):
        for i in range(count):
            lo = foot.start+(foot.end-foot.start)*i/count
            hi = foot.start+(foot.end-foot.start)*(i+1)/count
            ao = .9+.06*sin(2.3*lo+sign)
            slabs = [_canon(q) for q in foot.band(sign*road.edge, sign*road.reach, lo, hi-_JOINT)]
            joints = [_canon(q) for q in foot.band(sign*road.edge, sign*road.reach, hi-_JOINT, hi)]
            for q in slabs:
                stone.extend((road, ao, piece) for piece in _free(q, walked, roads))
            for q in joints:
                for piece in _free(q, walked, roads):
                    flat(sectors, _EARTH, piece, -.006, .8, 6., size)
            for q in slabs+joints:
                walked.add(q)
    for w in plan.walks[road.id]:
        w = _canon(w)
        stone.extend((road, .9, piece) for piece in _free(w, walked, roads))
        walked.add(w)


def _curbs(sectors, plan, stone, size):
    """Guias: face vertical onde o concreto encontra a pista; nas ruas com tipo, fita de .15 m no concreto."""
    roads = polygons.Masks([_canon(p) for road in plan.streets for p in plan.roads[road.id]])
    strips = []
    for owner, _, piece in stone:
        level = -owner.curb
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
                    _face(_sector(sectors, (p0[0]+p1[0])/2, (p0[1]+p1[1])/2, size)[_CONCRETE],
                          [(p0[0], 0., p0[1]), (p1[0], 0., p1[1]), (p1[0], level, p1[1]), (p0[0], level, p0[1])],
                          .7, (-ez, 0., ex))
                    if owner.kind:
                        # A fita fica do lado do concreto: o lado oposto ao centro da pista.
                        ox, oz = ez*.15, -ex*.15
                        mx, mz = polygons.centroid(q)
                        if ox*(mx-p0[0])+oz*(mz-p0[1]) > 0:
                            ox, oz = -ox, -oz
                        strips.append(_canon([p0, p1, (p1[0]+ox, p1[1]+oz), (p0[0]+ox, p0[1]+oz)]))
    cut = polygons.Masks(strips)
    for owner, ao, piece in stone:
        for q in polygons.carve(piece, cut.near(piece)):
            flat(sectors, _CONCRETE, q, 0., ao, 2., size)
    medians = polygons.Masks(_canon(p) for road in plan.streets for p in plan.median(road))
    asphalt = polygons.Masks(q for road in plan.streets for p in plan.roads[road.id]
                             for q in polygons.carve(_canon(p), medians.near(_canon(p))))
    placed = polygons.Masks()
    for strip in strips:
        for piece in polygons.carve(strip, asphalt.near(strip)):
            for q in polygons.carve(piece, placed.near(piece)):
                flat(sectors, _CONCRETE, q, .004, 1., 2., size)
                placed.add(q)


def _furnish(sectors, plan, road, items, size):
    """Postes e fios, árvores, carros e o mobiliário; cada peça vai ao setor onde fica."""
    edge, rng = road.edge, Random(f'copas/{road.id}')
    for s in items.poles:
        x, z = road.point(s, -(edge+.36))
        m = Model()
        pieces.pole(m)
        place(_sector(sectors, x, z, size), m, x, z, road.heading(s))
    for a, b in zip(items.poles, items.poles[1:]):
        if b-a > _SPAN:
            continue
        (x0, z0), (x1, z1) = road.point(a, -(edge+.36)), road.point(b, -(edge+.36))
        m = Model()
        pieces.wires(m, hypot(x1-x0, z1-z0))
        mx, mz = road.point((a+b)/2, -edge)
        place(_sector(sectors, mx, mz, size), m, x0, z0, atan2(z1-z0, x1-x0)/(pi/2))
    for s, t, height in items.trees:
        x, z = road.point(s, t)
        scenery.tree(_sector(sectors, x, z, size), rng, x, z, height)
    for s, t, way, color in items.cars:
        x, z = road.point(s, t)
        m = Model()
        pieces.car(m, color)
        place(_sector(sectors, x, z, size), m, x, z, road.heading(s)+(0 if way > 0 else 2))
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


def build(plan, items, size):
    """Malhas das ruas: {(i, j): Model}, um por setor de `size` metros; `items` é {id: Furniture}."""
    sectors = defaultdict(Model)
    taken, stone = polygons.Masks(), []
    walked = polygons.Masks()
    roads = polygons.Masks(q for road in plan.streets for q in plan.roads[road.id])
    _medians(sectors, taken, stone, plan, size)
    for road in sorted(plan.streets, key=lambda r: -r.width):
        _surface(sectors, taken, plan, road, size)
        _walk(sectors, walked, roads, stone, plan, road, size)
        _furnish(sectors, plan, road, items[road.id], size)
    _curbs(sectors, plan, stone, size)
    return sectors
