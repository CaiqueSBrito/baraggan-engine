"""Mobiliário de rua: placas, abrigos, orelhões, lixeiras, bancas e bueiros, em malha por código.

Cada peça nasce em (0, 0) com a rua do lado +Z e fica dentro de |x| e |z| dos valores de `SIZE`."""
import unicodedata
from math import asin, cos, hypot, pi, radians, sin, sqrt

import scenery
from grounds import _IRON, _cross, _dot, _sub, _tube, _unit
from scenery import _DARK, DETAIL

# Meia largura, meia profundidade, altura e som (material sonoro dos colisores) de cada peça.
SIZE = {
    'placa': (.8, .8, 2.7, 'metal'),
    'ponto': (1.6, .85, 2.5, 'alvenaria'),
    'orelhao': (.48, .47, 2.2, 'metal'),
    'lixeira': (.22, .32, 1.12, 'metal'),
    'banca': (1.6, 1.25, 2.5, 'metal'),
    'bueiro': (.4, .18, .006, 'metal'),
    'tampa': (.32, .32, .03, 'metal'),
}
_CAP = .1  # Altura das maiúsculas na placa.
_POLE_X = -.765  # Poste na borda esquerda da área da placa (x do eixo), para não cruzar as letras.
_PLATE_Z = .05  # Centro da placa à frente do eixo do poste (a rua fica em +Z).
_HALF = .0085  # Meio traço das letras.
_GLYPH_Z = .012  # Letras a 2 mm da face da placa (meia espessura de .01).
_GAP = .24  # Margem total da placa ao redor do nome.
_TEXT_PITCH = .085  # Passo normal entre letras; abaixo disso o nome é comprimido.
_SHELL = 1.15, .475, 1.05, .4, .02  # Base, raio em X, altura, raio em Z e espessura da casca do orelhão.
_MOUTH = .31, .43, 1.63  # Meia largura, meia altura e centro em Y da boca oval, aberta para −Z.
ARM, HEAD = 1.9, 6.1  # Braço da luminária sobre a pista e altura dela.
_WIRES = (8.17, -.87), (8.17, -.36), (8.17, .36), (8.17, .87), (6.72, .12)  # Cabos (y, t) de um vão.


def _face(s, points, want, ao=1.):
    """Face plana, com a normal voltada para `want`."""
    if _dot(_cross(_sub(points[1], points[0]), _sub(points[2], points[0])), want) < 0:
        points = points[::-1]
    s.polygon(points, ao)


def _quad(s, a, b, c, d):
    """Quad entre vértices de `s`, com a ordem que casa com a normal do vértice `a`."""
    if _dot(_cross(_sub(s.positions[b], s.positions[a]), _sub(s.positions[c], s.positions[a])), s.normals[a]) >= 0:
        s.quad(a, b, c, d)
    else:
        s.quad(a, d, c, b)


def _mix(p, q, w):
    return tuple(x+(y-x)*w for x, y in zip(p, q))


def _egg(m):
    """Casca de elipsoide em pé: fechada em cima, atrás e nos lados, aberta embaixo e com boca oval para -Z.
    Cada anel de latitude vai de -Z+m a -Z+2π-m, com m a meia abertura da boca naquela altura; cada borda aberta
    (boca ou base) ganha parede com a espessura da casca."""
    base, ax, ay, az, t = _SHELL
    mx, mh, my = _MOUTH
    outer, inner = m['paint_blue'], m['paint_ochre']
    nu = 24
    # Anéis de latitude, mais densos onde a boca corta a casca.
    phis = [pi*d/180 for d in (0., 30., 36., 42., 48., 56., 64., 72., 78., 84., 87.5, 90.)]
    nv = len(phis)-1

    def point(ang, phi, depth):
        # ang: a partir de -Z, de 0 a 2π; phi: de 0 (topo) a π/2 (borda de baixo).
        rx, ry, rz = ax-t*depth, ay-t*depth, az-t*depth
        s = sin(phi)
        p = (rx*s*sin(ang), base+ry*cos(phi), -rz*s*cos(ang))
        n = _unit((s*sin(ang)/ax, cos(phi)/ay, -s*cos(ang)/az))
        return p, n

    def half_mouth(phi):
        """Meia abertura, em radianos, da boca no anel `phi`; zero onde a boca não chega."""
        v = (base+ay*cos(phi)-my)/mh
        if abs(v) >= 1:
            return 0.
        return asin(min(1., mx*sqrt(1-v*v)/(ax*sin(phi))))

    half = [half_mouth(phi) for phi in phis]
    out_p, in_p, vo, vi = {}, {}, {}, {}
    for j, phi in enumerate(phis):
        for k in range(nu+1):
            ang = half[j]+(2*pi-2*half[j])*k/nu
            uv = (k/nu, j/nv)
            out_p[k, j], n = point(ang, phi, 0.)
            vo[k, j] = outer.vertex(out_p[k, j], n, uv, .85)
            in_p[k, j], n = point(ang, phi, 1.)
            vi[k, j] = inner.vertex(in_p[k, j], (-n[0], -n[1], -n[2]), uv, .8)
    for k in range(nu):
        for j in range(nv):
            _quad(outer, vo[k, j], vo[k+1, j], vo[k+1, j+1], vo[k, j+1])
            _quad(inner, vi[k, j], vi[k+1, j], vi[k+1, j+1], vi[k, j+1])

    def wall(cell, a, b):
        """Parede da aresta `a`-`b`, com a normal voltada para fora da casca; `cell` são os cantos da célula."""
        center = [sum(c)/4 for c in zip(*(out_p[c] for c in cell))]
        _face(outer, [out_p[a], out_p[b], in_p[b], in_p[a]], _sub(_mix(out_p[a], out_p[b], .5), center), .85)

    for j in range(nv):
        if half[j] or half[j+1]:
            wall([(0, j), (1, j), (1, j+1), (0, j+1)], (0, j), (0, j+1))
            wall([(nu-1, j), (nu, j), (nu, j+1), (nu-1, j+1)], (nu, j), (nu, j+1))
    for k in range(nu):
        wall([(k, nv-1), (k+1, nv-1), (k+1, nv), (k, nv)], (k, nv), (k+1, nv))


def _booth(m):
    """Orelhão: poste por trás da casca, aparelho preso no fundo dentro, fone pendurado num gancho e teclado."""
    iron, ivory, rubber = m['grounds_iron'], m['electrical_ivory'], m['pickup_rubber']
    enamel, detail = m['pickup_enamel'], m.layer(DETAIL)
    _tube(iron, (0., 0., .42), (0., _SHELL[0]+.05, .42), .035, .035, 8, .85)
    m['grounds_concrete'].block(-.09, .09, 0., .06, .37, .47, .9)
    _egg(m)
    ivory.block(-.16, .16, 1.24, 1.66, .14, .29, .85)
    _tube(iron, (0., 1.45, .28), (0., 1.45, .37), .018, .018, 6, .85)
    enamel.block(-.25, -.16, 1.41, 1.45, .19, .24, .9)
    detail['pickup_rubber'].block(-.25, -.16, 1.45, 1.53, .18, .23, .8)
    _tube(rubber, (-.21, 1.45, .2), (-.2, 1.34, .19), .006, .006, 6, .8)
    _tube(rubber, (-.2, 1.34, .19), (-.16, 1.28, .15), .006, .006, 6, .8)
    detail['pickup_steel'].block(-.08, .08, 1.5, 1.56, .125, .14, .7)
    for col in (-.04, 0., .04):
        for row in range(4):
            y = 1.29+row*.04
            detail['pickup_rubber'].block(col-.012, col+.012, y-.012, y+.012, .13, .14, .8)


def _kiosk(m):
    """Banca: porta de enrolar erguida na frente −Z, balcão e revistas; cobertura com beiral e faixa atrás."""
    steel, enamel, counter = m['pickup_steel'], m['pickup_enamel'], m['interior_worktop']
    detail = m.layer(DETAIL)
    palette = ('paint_rose', 'paint_blue', 'paint_ochre', 'sage', 'limewash', 'paint_moss')
    m['grounds_concrete'].block(-1.6, 1.6, 0., .12, -.9, .9, .9)
    enamel.block(-1.5, -1.46, .12, 2.12, -.8, .76, .85)
    enamel.block(1.46, 1.5, .12, 2.12, -.8, .76, .85)
    enamel.block(-1.46, 1.46, .12, 2.12, .72, .76, .85)
    enamel.block(-1.46, 1.46, .12, .92, -.8, -.76, .85)
    enamel.block(-1.5, 1.5, 2.02, 2.12, -.8, -.76, .85)
    steel.block(-1.6, 1.6, 2.12, 2.2, -.92, .92, .9)
    steel.block(-1.44, 1.44, 1.96, 2.02, -.84, -.78, .9)
    counter.block(-1.46, 1.46, .92, .97, -.8, -.46, .9)
    detail['pickup_steel'].block(-1.45, -1.42, .97, 1.96, -.84, -.8, .9)
    detail['pickup_steel'].block(1.42, 1.45, .97, 1.96, -.84, -.8, .9)
    # Faixa de cor e emendas de chapa na parede de trás, voltada para a rua.
    detail['paint_ochre'].block(-1.46, 1.46, 1., 1.2, .76, .775, .85)
    for x in (-.97, 0., .97):
        detail['pickup_steel'].block(x-.008, x+.008, .12, 2.12, .76, .775, .7)
    detail['pickup_steel'].block(-1.46, 1.46, 1.6, 1.612, .76, .775, .7)
    for shelf, y in enumerate((1.2, 1.5, 1.8)):
        detail['pickup_steel'].block(-1.42, 1.42, y-.02, y, .42, .72, .8)
        for k in range(12):
            x = -1.4+k*.24
            detail[palette[(shelf+k) % len(palette)]].block(x, x+.11, y, y+.24, .6, .615, .9)
    for k in range(8):
        x = -1.4+k*.36
        detail[palette[(k+1) % len(palette)]].block(x, x+.2, .97, .99, -.7, -.5, .9)
    # Toldo curto, logo abaixo da cobertura da porta.
    m['paint_rose'].polygon(((-1.5, 2., -.8), (1.5, 2., -.8), (1.5, 1.86, -1.2), (-1.5, 1.86, -1.2)), .9)


def _shelter(m):
    """Abrigo de ônibus: laje com beiral, dois pilares na frente, banco corrido e fundo meia-altura."""
    concrete, iron, detail = m['grounds_concrete'], m['grounds_iron'], m.layer(DETAIL)
    concrete.block(-1.6, 1.6, 0., .12, -.8, .85, .9)
    concrete.block(-1.6, 1.6, .12, 1.25, -.78, -.72, .9)
    concrete.block(-1.5, 1.5, .42, .5, -.72, -.44, .9)
    concrete.block(-1.6, 1.6, 2.33, 2.45, -.78, .85, .9)
    for x in (-1.5, 1.5):
        _tube(iron, (x, .12, .7), (x, 2.33, .7), .07, .07, 10, .85)
    for x in (-1.4, 1.4):
        detail['grounds_iron'].block(x-.03, x+.03, .12, .42, -.66, -.5, .8)


def _bin(m):
    """Lixeira: cesto de ferro inclinado para a calçada sobre um poste."""
    iron, detail = m['grounds_iron'], m.layer(DETAIL)
    tilt = radians(15)
    axis = (0., cos(tilt), -sin(tilt))
    low, high = (0., .66, 0.), (0., .66+.45*cos(tilt), -.45*sin(tilt))
    _tube(iron, (0., 0., 0.), (0., .02, 0.), .09, .09, 10, .85, caps=True)
    _tube(iron, (0., .02, 0.), low, .03, .03, 8, .85)
    base = len(iron.positions)
    _tube(iron, low, high, .15, .19, 12, .85)
    iron.polygon([iron.positions[base+2*j] for j in reversed(range(12))], .85)
    _tube(iron, (high[0]-axis[0]*.015, high[1]-axis[1]*.015, high[2]-axis[2]*.015), high, .19, .195, 12, .8)
    for k in range(8):
        a = 2*pi*k/8
        radial = (cos(a), sin(a)*sin(tilt), sin(a)*cos(tilt))
        start = tuple(low[i]+radial[i]*.155 for i in range(3))
        end = tuple(high[i]+radial[i]*.195 for i in range(3))
        _tube(detail['grounds_iron'], start, end, .007, .007, 6, .8)


def _drain(m):
    """Grelha de ferro rente ao chão, com o fundo escuro abaixo das barras."""
    iron = m['grounds_iron']
    _face(m['frame_recess'], ((-.38, -.04, -.16), (.38, -.04, -.16), (.38, -.04, .16), (-.38, -.04, .16)),
          (0., 1., 0.), .6)
    iron.block(-.4, .4, 0., .006, -.18, -.16, .85)
    iron.block(-.4, .4, 0., .006, .16, .18, .85)
    iron.block(-.4, -.38, 0., .006, -.16, .16, .85)
    iron.block(.38, .4, 0., .006, -.16, .16, .85)
    for k in range(7):
        z = -.12+k*.04
        iron.block(-.38, .38, 0., .006, z-.007, z+.007, .8)


def _cover(m):
    """Tampa de bueiro: disco de ferro com ressalto central e nervuras em cruz."""
    iron, detail = m['grounds_iron'], m.layer(DETAIL)
    _tube(iron, (0., 0., 0.), (0., .012, 0.), .32, .32, 18, .85, caps=True)
    _tube(iron, (0., .012, 0.), (0., .02, 0.), .24, .24, 18, .9, caps=True)
    detail['grounds_iron'].block(-.2, .2, .02, .03, -.015, .015, .8)
    detail['grounds_iron'].block(-.015, .015, .02, .03, -.2, .2, .8)


def _rot(p, turn):
    """Gira um ponto da placa em quartos de volta."""
    x, z = scenery.turned(p[0], p[2], turn)
    return x, p[1], z


_ACUTE = (((.55, 1.12), (.8, 1.32)),)
_CIRCUM = (((.3, 1.12), (.5, 1.32), (.7, 1.12)),)
_TILDE = (((.25, 1.18), (.4, 1.28), (.6, 1.18), (.75, 1.28)),)
_GRAVE = (((.55, 1.32), (.8, 1.12)),)
_CEDILLA = (((.5, 0.), (.5, -.2), (.25, -.22)),)
# Anel pequeno no alto, para º e ª.
_RING = (((.63, .85), (.565, .963), (.435, .963), (.37, .85), (.435, .737), (.565, .737), (.63, .85)),)
_FONT = {
    ' ': (),
    'A': (((0, 0), (.5, 1), (1, 0)), ((.2, .4), (.8, .4))),
    'B': (((0, 0), (0, 1), (.7, 1), (.9, .8), (.7, .52), (0, .52)), ((.7, .52), (.95, .28), (.7, 0), (0, 0))),
    'C': (((1, .85), (.8, 1), (.2, 1), (0, .8), (0, .2), (.2, 0), (.8, 0), (1, .15)),),
    'D': (((0, 0), (0, 1), (.6, 1), (1, .7), (1, .3), (.6, 0), (0, 0)),),
    'E': (((1, 0), (0, 0), (0, 1), (1, 1)), ((0, .5), (.7, .5))),
    'F': (((0, 0), (0, 1), (1, 1)), ((0, .5), (.7, .5))),
    'G': (((1, .85), (.8, 1), (.2, 1), (0, .8), (0, .2), (.2, 0), (.8, 0), (1, .2), (1, .5), (.55, .5)),),
    'H': (((0, 0), (0, 1)), ((1, 0), (1, 1)), ((0, .5), (1, .5))),
    'I': (((.5, 0), (.5, 1)), ((.2, 1), (.8, 1)), ((.2, 0), (.8, 0))),
    'J': (((1, 1), (1, .2), (.8, 0), (.2, 0), (0, .2)),),
    'K': (((0, 0), (0, 1)), ((1, 1), (0, .4)), ((.3, .6), (1, 0))),
    'L': (((0, 1), (0, 0), (1, 0)),),
    'M': (((0, 0), (0, 1), (.5, .4), (1, 1), (1, 0)),),
    'N': (((0, 0), (0, 1), (1, 0), (1, 1)),),
    'O': (((.2, 0), (.8, 0), (1, .2), (1, .8), (.8, 1), (.2, 1), (0, .8), (0, .2), (.2, 0)),),
    'P': (((0, 0), (0, 1), (.8, 1), (1, .8), (1, .6), (.8, .45), (0, .45)),),
    'Q': (((.2, 0), (.8, 0), (1, .2), (1, .8), (.8, 1), (.2, 1), (0, .8), (0, .2), (.2, 0)), ((.6, .3), (1, -.1))),
    'R': (((0, 0), (0, 1), (.8, 1), (1, .8), (1, .6), (.8, .45), (0, .45)), ((.5, .45), (1, 0))),
    'S': (((1, .85), (.8, 1), (.2, 1), (0, .85), (0, .6), (.2, .5), (.8, .5), (1, .4), (1, .15), (.8, 0), (.2, 0),
           (0, .15)),),
    'T': (((0, 1), (1, 1)), ((.5, 1), (.5, 0))),
    'U': (((0, 1), (0, .2), (.2, 0), (.8, 0), (1, .2), (1, 1)),),
    'V': (((0, 1), (.5, 0), (1, 1)),),
    'W': (((0, 1), (.25, 0), (.5, .6), (.75, 0), (1, 1)),),
    'X': (((0, 0), (1, 1)), ((0, 1), (1, 0))),
    'Y': (((0, 1), (.5, .5), (1, 1)), ((.5, .5), (.5, 0))),
    'Z': (((0, 1), (1, 1), (0, 0), (1, 0)),),
    '0': (((.2, 0), (.8, 0), (1, .2), (1, .8), (.8, 1), (.2, 1), (0, .8), (0, .2), (.2, 0)), ((.2, .2), (.8, .8))),
    '1': (((.2, .8), (.55, 1), (.55, 0)), ((.2, 0), (.9, 0))),
    '2': (((0, .8), (.2, 1), (.8, 1), (1, .8), (1, .6), (0, 0), (1, 0)),),
    '3': (((0, .85), (.2, 1), (.8, 1), (1, .85), (1, .65), (.8, .5), (.35, .5)),
          ((.8, .5), (1, .35), (1, .15), (.8, 0), (.2, 0), (0, .15))),
    '4': (((.8, 0), (.8, 1), (0, .3), (1, .3)),),
    '5': (((1, 1), (0, 1), (0, .55), (.8, .55), (1, .4), (1, .15), (.8, 0), (.2, 0), (0, .15)),),
    '6': (((1, .9), (.8, 1), (.2, 1), (0, .8), (0, .2), (.2, 0), (.8, 0), (1, .2), (1, .4), (.8, .5), (0, .5)),),
    '7': (((0, 1), (1, 1), (.4, 0)),),
    '8': (((.2, .5), (0, .7), (.2, 1), (.8, 1), (1, .7), (.8, .5), (.2, .5), (0, .3), (.2, 0), (.8, 0), (1, .3),
           (.8, .5)),),
    '9': (((0, .1), (.2, 0), (.8, 0), (1, .2), (1, .8), (.8, 1), (.2, 1), (0, .8), (0, .6), (.2, .5), (1, .5)),),
    '.': (((.45, .02), (.55, .02)),),
    '-': (((.15, .5), (.85, .5)),),
    "'": (((.5, 1), (.45, .72)),),
    ',': (((.5, .08), (.4, -.18)),),
    '/': (((0, 0), (1, 1)),),
    '(': (((.7, 1.1), (.35, .8), (.35, .2), (.7, -.1)),),
    ')': (((.3, 1.1), (.65, .8), (.65, .2), (.3, -.1)),),
    'º': _RING,
    'ª': _RING,
}
_ACCENTED = {'Á': ('A', _ACUTE), 'Â': ('A', _CIRCUM), 'Ã': ('A', _TILDE), 'À': ('A', _GRAVE), 'É': ('E', _ACUTE),
             'Ê': ('E', _CIRCUM), 'Í': ('I', _ACUTE), 'Ó': ('O', _ACUTE), 'Ô': ('O', _CIRCUM), 'Õ': ('O', _TILDE),
             'Ú': ('U', _ACUTE), 'Ç': ('C', _CEDILLA)}


def _strokes(ch):
    if ch in _ACCENTED:
        base, mark = _ACCENTED[ch]
        return _FONT[base]+mark
    if ch in _FONT:
        return _FONT[ch]
    # Sem a tabela, usa a letra sem acento; emoji e símbolo ficam em branco.
    return _FONT.get(unicodedata.normalize('NFD', ch)[0], ())


def _stroke(s, a, b, z, turn, sign):
    """Traço fino de a a b, num plano paralelo à placa a 2 mm dela; `sign` escolhe a face."""
    (ax, ay), (bx, by) = a, b
    length = hypot(bx-ax, by-ay)
    px, py = -(by-ay)/length*_HALF, (bx-ax)/length*_HALF
    corners = ((ax+px, ay+py), (bx+px, by+py), (bx-px, by-py), (ax-px, ay-py))
    points = [_rot((x, y, z), turn) for x, y in corners]
    _face(s, points, _rot((0., 0., sign), turn))


def _plate_width(name):
    return min(1.5, max(.95, len(name)*_TEXT_PITCH+_GAP))


def _sign(m, name, turn, yc):
    """Placa azul com o nome em letras brancas, girada `turn` quartos de volta em torno do poste."""
    width = _plate_width(name)
    pitch = min(_TEXT_PITCH, (width-_GAP)/len(name))
    x0, x1, y0, y1, z0, z1 = scenery.world_box(
        (-width/2, width/2, yc-.13, yc+.13, _PLATE_Z-.01, _PLATE_Z+.01), 0, 0, turn)
    m['paint_blue'].block(x0, x1, y0, y1, z0, z1, .85)
    letters = m.layer(DETAIL)['limewash']
    span = len(name)*pitch
    for i, ch in enumerate(name.upper()):
        cx = -span/2+pitch*(i+.5)
        for line in _strokes(ch.upper()):
            for (u0, v0), (u1, v1) in zip(line, line[1:]):
                a = (cx+(u0-.5)*pitch*.78, yc+(v0-.5)*_CAP)
                b = (cx+(u1-.5)*pitch*.78, yc+(v1-.5)*_CAP)
                # A face de -Z é espelhada em x, para o nome sair legível de lá.
                _stroke(letters, a, b, _PLATE_Z+_GLYPH_Z, turn, 1)
                _stroke(letters, (-a[0], a[1]), (-b[0], b[1]), _PLATE_Z-_GLYPH_Z, turn, -1)


def _pole_sign(m, plates):
    """Poste de ferro na borda esquerda, fora das letras; cada placa fica presa a ele por um braço."""
    if not 1 <= len(plates) <= 2:
        raise ValueError('placa: uma ou duas placas por poste')
    iron = m['grounds_iron']
    _tube(iron, (_POLE_X, 0., 0.), (_POLE_X, 2.7, 0.), .035, .035, 8, .85, caps=True)
    heights = (2.52, 2.14) if len(plates) == 2 else (2.4,)
    for (name, turn), yc in zip(plates, heights):
        _sign(m, name, turn, yc)
        edge = _rot((-_plate_width(name)/2+.03, yc, _PLATE_Z-.01), turn)
        _tube(iron, (_POLE_X, yc, 0.), edge, .02, .02, 6, .85)


_BUILDERS = {'ponto': _shelter, 'orelhao': _booth, 'lixeira': _bin, 'banca': _kiosk, 'bueiro': _drain,
             'tampa': _cover}
# Colisores locais (x0, x1, y0, y1, z0, z1); bueiro e tampa ficam no chão e não bloqueiam.
_SOLID = {
    'placa': (_POLE_X-.035, _POLE_X+.035, 0., 2.7, -.035, .035),
    'ponto': (-1.6, 1.6, .12, 1.25, -.78, -.72),
    'orelhao': (-.475, .475, 0., _SHELL[0]+_SHELL[2], -.4, .47),
    'lixeira': (-.19, .19, .66, 1.1, -.31, .19),
    'banca': (-1.5, 1.5, 0., 2.2, -.8, .8),
    'bueiro': None,
    'tampa': None,
}


def build(kind, model, extra=None):
    """Desenha a peça em `model`; `extra` é a lista [(nome, turn_relativo), …] das placas."""
    if kind == 'placa':
        _pole_sign(model, extra)
    else:
        _BUILDERS[kind](model)


def solid(kind):
    """Caixa de colisão local da peça, ou None quando ela não bloqueia."""
    return _SOLID[kind]


def pole(m, lamp=True):
    """Poste em (0, 0) com o braço para +Z."""
    wood, iron, detail = m[_DARK], m[_IRON], m.layer(DETAIL)
    _tube(wood, (0., -.05, 0.), (0., 8.3, 0.), .13, .09, 8, .85, caps=True)
    for y, reach in ((7.95, .95), (7.3, .7)):
        wood.block(-.05, .05, y, y+.1, -reach, reach, .85)
        for t in (-reach+.08, -.36, .36, reach-.08):
            _tube(detail['electrical_ivory'], (0., y+.1, t), (0., y+.22, t), .035, .025, 6)
    if lamp:
        _tube(iron, (0., 5.55, .08), (0., HEAD+.06, .75), .035, .03, 6, .85)
        _tube(iron, (0., HEAD+.06, .75), (0., HEAD+.1, ARM-.2), .03, .03, 6, .85)
        iron.block(-.14, .14, HEAD, HEAD+.13, ARM-.3, ARM+.34, .85)
        m['window_glow'].block(-.1, .1, HEAD-.055, HEAD, ARM-.24, ARM+.26)
    for y in (1.8, 2.05):
        _tube(detail[_IRON], (0., y, 0.), (0., y+.04, 0.), .135, .135, 8, .8)


def wires(m, length):
    """Cabos em catenária entre dois postes, de (0, 0) a (length, 0)."""
    steps = 8
    for index, (y, t) in enumerate(_WIRES):
        sag = .016*length+.05*(index % 3)
        points = [(length*i/steps, y-sag*4*(i/steps)*(1-i/steps), t) for i in range(steps+1)]
        for a, b in zip(points, points[1:]):
            _tube(m['pickup_rubber'], a, b, .013, .013, 3, .8)


def car(m, color):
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
