"""Planta 2D em polígonos convexos: recorte, interseção, malha e curva por pontos.

Um polígono é uma lista de (x, z) na ordem que olha para cima: a soma de z·x' − x·z' é positiva."""
from collections import defaultdict
from math import ceil, cos, floor, hypot, pi, sin


_THIN = 1e-5  # Área das lascas descartadas, em m².


def rect(x0, z0, x1, z1):
    return [(x0, z0), (x0, z1), (x1, z1), (x1, z0)]


def box(p):
    xs, zs = zip(*p)
    return min(xs), min(zs), max(xs), max(zs)


def area(p):
    x, z = p[-1]
    total = 0.
    for u, v in p:
        total += z*u - x*v
        x, z = u, v
    return total/2


def centroid(p):
    whole = area(p)*6
    if abs(whole) < 1e-12:
        return sum(x for x, _ in p)/len(p), sum(z for _, z in p)/len(p)
    cx = cz = 0.
    x, z = p[-1]
    for u, v in p:
        k = z*u - x*v
        cx, cz = cx+(x+u)*k, cz+(z+v)*k
        x, z = u, v
    return cx/whole, cz/whole


def turned(p, x, z, turn):
    """Gira o polígono em quartos de volta reais em torno de (x, z)."""
    c, s = cos(turn*pi/2), sin(turn*pi/2)
    return [(x+(u-x)*c-(v-z)*s, z+(u-x)*s+(v-z)*c) for u, v in p]


def _side(a, b, p):
    """Distância de p para dentro da aresta a→b, vezes o comprimento dela."""
    return (b[1]-a[1])*(p[0]-a[0]) - (b[0]-a[0])*(p[1]-a[1])


def _split(p, a, b):
    """As partes de p dentro e fora da reta a→b."""
    slack = 1e-7*hypot(b[0]-a[0], b[1]-a[1])
    sides = [_side(a, b, q) for q in p]
    if min(sides) >= -slack:
        return p, ()
    if max(sides) <= slack:
        return (), p
    inside, outside = [], []
    for i, q in enumerate(p):
        d, before, e = sides[i], p[i-1], sides[i-1]
        if d > slack and e < -slack or d < -slack and e > slack:
            t = e/(e-d)
            cut = before[0]+(q[0]-before[0])*t, before[1]+(q[1]-before[1])*t
            inside.append(cut)
            outside.append(cut)
        if d >= -slack:
            inside.append(q)
        if d <= slack:
            outside.append(q)
    return inside, outside


def clip(p, a, b):
    """Parte de p do lado de dentro da reta a→b; vazia se não sobra nada."""
    inside, _ = _split(p, a, b)
    return inside if len(inside) > 2 and area(inside) > _THIN else ()


def intersect(a, b):
    for i in range(len(b)):
        a = clip(a, b[i-1], b[i])
        if not a:
            return ()
    return a


def overlaps(a, b, slack=1e-4):
    """Há área em comum? Encostar, ou cruzar por até `slack` metros, não conta. Vale em qualquer sentido."""
    for p in (a, b):
        x0, z0 = p[-1]
        for x1, z1 in p:
            nx, nz = z1-z0, x0-x1
            x0, z0 = x1, z1
            length = hypot(nx, nz)
            if length < 1e-9:
                continue
            mine, theirs = [x*nx+z*nz for x, z in a], [x*nx+z*nz for x, z in b]
            if max(mine) <= min(theirs)+slack*length or max(theirs) <= min(mine)+slack*length:
                return False
    return True


class Masks:
    """Polígonos num índice espacial."""

    def __init__(self, polygons=(), cell=16.):
        self.cell, self.cells = cell, defaultdict(list)
        for p in polygons:
            self.add(p)

    def _span(self, bounds):
        x0, z0, x1, z1 = (floor(v/self.cell) for v in bounds)
        return ((i, j) for i in range(x0, x1+1) for j in range(z0, z1+1))

    def add(self, p):
        bounds = box(p)
        for at in self._span(bounds):
            self.cells[at].append((bounds, p))

    def near(self, p):
        """Os que têm a caixa sobre a de p, na ordem em que entraram em cada célula."""
        x0, z0, x1, z1 = bounds = box(p)
        found = {}
        for at in self._span(bounds):
            for (a, b, c, d), mask in self.cells.get(at, ()):
                if a < x1 and x0 < c and b < z1 and z0 < d:
                    found[id(mask)] = mask
        return list(found.values())


def carve(p, masks):
    """O que sobra de p sem os polígonos convexos de `masks`."""
    pieces = [p]
    for mask in masks:
        rest = []
        for piece in pieces:
            if not overlaps(piece, mask, 1e-6):
                rest.append(piece)
                continue
            for i in range(len(mask)):
                piece, out = _split(piece, mask[i-1], mask[i])
                if len(out) > 2 and area(out) > _THIN:
                    rest.append(out)
                if len(piece) < 3:
                    break
        pieces = rest
    return pieces


def grid(p, size):
    """Corta p na malha quadrada do mundo: pares (peça, (coluna, linha))."""
    x0, z0, x1, z1 = box(p)
    for i in range(floor(x0/size), ceil(x1/size) or 1):
        column = p
        if i*size > x0:
            column = clip(column, (i*size, 0.), (i*size, 1.))
        if column and (i+1)*size < x1:
            column = clip(column, ((i+1)*size, 1.), ((i+1)*size, 0.))
        if not column:
            continue
        _, low, _, high = box(column)
        for j in range(floor(low/size), ceil(high/size) or 1):
            piece = column
            if j*size > low:
                piece = clip(piece, (1., j*size), (0., j*size))
            if piece and (j+1)*size < high:
                piece = clip(piece, (0., (j+1)*size), (1., (j+1)*size))
            if piece:
                yield piece, (i, j)


def _simplify(points, slack):
    a, b = points[0], points[-1]
    length = hypot(b[0]-a[0], b[1]-a[1])
    far, at = 0., 0
    for i in range(1, len(points)-1):
        p = points[i]
        away = abs(_side(a, b, p))/length if length > 1e-9 else hypot(p[0]-a[0], p[1]-a[1])
        if away > far:
            far, at = away, i
    if far <= slack:
        return [a, b]
    return _simplify(points[:at+1], slack)[:-1]+_simplify(points[at:], slack)


def smooth(points, step=1.5, slack=.015):
    """Curva de Catmull-Rom centrípeta que passa pelos pontos, sem os trechos retos repetidos."""
    points = [(float(x), float(z)) for x, z in points]
    if len(points) < 3:
        return points
    first = tuple(2*a-b for a, b in zip(points[0], points[1]))
    last = tuple(2*a-b for a, b in zip(points[-1], points[-2]))
    knots = [first, *points, last]
    result = [points[0]]
    for i in range(1, len(knots)-2):
        p = knots[i-1:i+3]
        t = [0.]
        for a, b in zip(p, p[1:]):
            t.append(t[-1]+max(1e-6, hypot(b[0]-a[0], b[1]-a[1]))**.5)
        count = max(2, ceil(hypot(p[2][0]-p[1][0], p[2][1]-p[1][1])/step))
        piece = [p[1]]
        for k in range(1, count):
            u = t[1]+(t[2]-t[1])*k/count

            def mix(a, b, lo, hi):
                w = (u-lo)/(hi-lo)
                return a[0]+(b[0]-a[0])*w, a[1]+(b[1]-a[1])*w

            a, b, c = mix(p[0], p[1], t[0], t[1]), mix(p[1], p[2], t[1], t[2]), mix(p[2], p[3], t[2], t[3])
            piece.append(mix(mix(a, b, t[0], t[2]), mix(b, c, t[1], t[3]), t[1], t[2]))
        piece.append(p[2])
        result.extend(_simplify(piece, slack)[1:])
    return result
