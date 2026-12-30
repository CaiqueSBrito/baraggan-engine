"""Mobiliário de rua: postes, fios, ramais, placas, abrigos, lixeiras, bueiros e carros parados, em malha por código.

Cada peça nasce em (0, 0) com a rua do lado +Z e fica dentro de |x| e |z| dos valores de `SIZE`."""
import unicodedata
from math import asin, cos, dist, hypot, pi, sin, sqrt, tau
from random import Random
from typing import NamedTuple

import grounds
import scenery
from grounds import _CLAY, _CONCRETE, _EARTH, _IRON, _IVORY, _add, _cross, _dot, _sub, _tube, _unit
from scenery import _DARK, DETAIL

# Meia largura, meia profundidade, altura e som (material sonoro dos colisores) de cada peça.
SIZE = {
    'placa': (.8, .8, 2.7, 'metal'),
    'ponto': (1.6, .85, 2.5, 'alvenaria'),
    'orelhao': (.48, .47, 2.2, 'metal'),
    'lixeira': (.3, .22, 1.14, 'metal'),
    'saco': (.32, .28, .6, 'tecido'),
    'proibido': (.27, .27, 2.6, 'metal'),
    'banca': (1.6, 1.25, 2.5, 'metal'),
    'bueiro': (.47, .22, .004, 'metal'),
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
DRAIN = .4, .18  # Meio recorte da pista sob a grelha; a moldura passa 2 cm dele.
ARM, HEAD = 1.9, 6.1  # Braço da luminária sobre a pista e altura dela.
POLE, _TIP = (.17, 9.1), .1  # Raio do pé e altura do poste; raio do topo.
_BESIDE = .13  # Da linha do poste à cruzeta, que fica encostada nele.
# Fios de um vão: altura e afastamento no poste, raio e flecha por metro. Três de alta tensão na cruzeta, a baixa
# tensão na armação e o feixe de telefonia, em que nenhum cabo cai igual ao outro.
_LINES = ((8.93, -.85, .009, .013), (8.93, .3, .009, .014), (8.93, .85, .009, .0125),
          (7.05, -.2, .017, .019), (6.86, -.2, .009, .024),
          (6.02, -.19, .011, .021), (5.95, -.21, .006, .031), (5.88, -.19, .014, .018), (5.8, -.21, .005, .036),
          (5.74, -.19, .008, .027))
_DROPS = (7.05, 0., .008, .03), (5.9, -.18, .005, .045)  # Ramal: altura no poste, desnível na casa, raio e flecha.
_MAST = 5.2  # Construção mais baixa que isto recebe o ramal num pontalete acima do telhado.
GLASS = 'carro_vidro'  # Vidro escuro e opaco dos carros: quase tudo que se vê nele é reflexo.
AXLES, _WHEEL, _ARCH, _TRACK = (-1.28, 1.3), .3, .355, .77  # Eixos, raio da roda e do recorte, e face externa do pneu.
_SILL, _WELL, _NOSE = .22, .5, 2.045  # Fundo da carroceria, parede interna da caixa de roda e meia lataria no comprimento.
# Perfis da carroceria ao longo do carro, em (x, valor): meia largura, topo antes do chanfro e borda de baixo.
_WIDE = ((-2.045, .69), (-2.01, .73), (-1.93, .758), (-1.75, .772), (-1.3, .775), (1.3, .775), (1.7, .77),
         (1.93, .752), (2.01, .722), (2.045, .68))
_TOP = ((-2.045, .835), (-2.01, .88), (-1.93, .91), (-1.43, .945), (-.3, .945), (.87, .93), (1.35, .9),
        (1.8, .855), (1.95, .83), (2.01, .8), (2.045, .76))
_LOW = (-2.045, .31), (-1.93, .25), (-1.75, _SILL), (1.75, _SILL), (1.93, .24), (2.045, .3)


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


def _loft(s, rows, ao, *, out=None, loop=False, normal=None):
    """Superfície lisa que passa por `rows`, linhas de pontos de mesmo tamanho. `ao` é um valor ou função do ponto;
    `loop` fecha cada linha, e `out` diz para onde a face olha: sem ele, para longe do meio da peça. `normal(i, j)`
    pode dar a normal de um ponto, ou None para tirá-la dos vizinhos."""
    if loop:
        rows = [[*row, row[0]] for row in rows]
    count, last = len(rows[0]), len(rows)-1
    normals = []
    for i, row in enumerate(rows):
        below, above = rows[max(0, i-1)], rows[min(last, i+1)]
        for j in range(count):
            left = row[j-1] if j else row[-2] if loop else row[0]
            right = row[j+1] if j < count-1 else row[1] if loop else row[-1]
            normals.append(_cross(_sub(right, left), _sub(above[j], below[j])))
    points = [p for row in rows for p in row]
    middle = [sum(axis)/len(points) for axis in zip(*points)]
    back = sum(_dot(n, out or _sub(p, middle)) for n, p in zip(normals, points)) < 0
    if back:
        normals = [(-x, -y, -z) for x, y, z in normals]
    grid, v = [], 0.
    for i, row in enumerate(rows):
        if i:
            v += sum(map(dist, row, rows[i-1]))/count
        along = [0.]
        for p, q in zip(row, row[1:]):
            along.append(along[-1]+dist(p, q))
        grid.append([s.vertex(p, normal and normal(i, j) or _unit(normals[i*count+j]), (along[j]-along[-1]/2, v),
                              ao(p) if callable(ao) else ao) for j, p in enumerate(row)])
    for low, high in zip(grid, grid[1:]):
        for j in range(count-1):
            s.quad(low[j], *((high[j], high[j+1], low[j+1]) if back else (low[j+1], high[j+1], high[j])))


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


def _bin(m, seed=0):
    """Lixeira de grade gasta: aros amassados, arames tortos, ferrugem onde a água para e um saco dentro."""
    rng, iron, detail = Random(seed), m[_IRON], m.layer(DETAIL)
    x, z, low, high = .28, .2, .74, 1.12
    _tube(iron, (0., 0., 0.), (0., .015, 0.), .1, .1, 10, .8, caps=True)
    _tube(iron, (0., .015, 0.), (0., low, 0.), .025, .025, 8, .85)
    _tube(detail[_CLAY], (0., .014, 0.), (0., rng.uniform(.07, .16), 0.), .034, .0262, 8, .6)
    _tube(detail[_CLAY], (0., low-rng.uniform(.05, .1), 0.), (0., low, 0.), .0262, .03, 8, .6)

    def bent(a, b, steps, most):
        """Pontos de um arame de a até b, com o meio empurrado para dentro do cesto."""
        push = [0., *(rng.uniform(0., most) for _ in range(steps-1)), 0.]
        for k in range(steps+1):
            u, y, v = _mix(a, b, k/steps)
            yield u-push[k]*(abs(u) > x-.001)*(1 if u > 0 else -1), y, v-push[k]*(abs(v) > z-.001)*(1 if v > 0 else -1)

    def wire(a, b, radius, steps, most, sides, surfaces, rust):
        points = list(bent(a, b, steps, most))
        for p, q in zip(points, points[1:]):
            _tube(surfaces[_CLAY if rng.random() < rust else _IRON], p, q, radius, radius, sides, .8)

    corners = (-x, -z), (x, -z), (x, z), (-x, z)
    for (a, b), (c, d) in zip(corners, corners[1:]+corners[:1]):
        wire((a, low, b), (c, low, d), .009, 3, .004, 5, m, .45)
        wire((a, high, b), (c, high, d), .009, 4, .02, 5, m, .2)
        wire((a, low, b), (a, high, b), .009, 1, 0., 5, m, .2)
        for y in (low+.13, low+.26):
            wire((a, y, b), (c, y, d), .004, 3, .012, 4, detail, .3)
        count = round(hypot(c-a, d-b)/.05)
        for k in range(1, count):
            if rng.random() < .07:
                continue  # Arame que já se soltou.
            u, v = a+(c-a)*k/count, b+(d-b)*k/count
            wire((u, low, v), (u, high, v), .004, 2, .016, 4, detail, .3)
    for k in range(9):
        u = -x+2*x*k/8
        _tube(iron if k == 4 else detail[_IRON], (u, low, -z), (u, low, z), .005, .005, 4, .75)
    _sack(m, Random(seed), 0., low+.01, 0., .145, .3)


def _sack(m, rng, x, y, z, radius, height):
    """Saco cheio e amarrado: barriga arriada no apoio, plástico amassado e franzido até o nó, e a boca em orelhas."""
    # (raio, altura, pregas): as pregas nascem na barriga e fecham no nó.
    profile = ((.93, 0., .02), (1.04, .045, .03), (1.07, .13, .035), (1.04, .24, .04), (.96, .36, .05), (.82, .48, .08),
               (.6, .61, .15), (.31, .72, .2), (.13, .8, .16), (.12, .84, .16), (.25, .91, .22), (.35, 1., .3))
    nu, phases = 28, [rng.uniform(0., tau) for _ in range(4)]
    lean, turn = rng.uniform(.05, .38), rng.uniform(0., tau)
    # Mossas do que está dentro: (direção, altura, profundidade).
    dents = [(rng.uniform(0., tau), rng.uniform(.1, .55), rng.uniform(.07, .17)) for _ in range(6)]

    def point(k, r, h, fold):
        a = tau*k/nu
        lump = 1.+.06*sin(2*a+phases[0]+h*2.)+.04*sin(3*a+phases[1]-h*3.)+fold*(sin(8*a+phases[2]+2.*h)+rng.uniform(-.6, .3))
        for at, level, depth in dents:
            lump -= depth*max(0., cos(a-at))**6*max(0., 1.-abs(h-level)/.2)
        shift = lean*h*h
        return (x+radius*(r*lump*cos(a)+shift*cos(turn)),
                y+height*(h+(.05*r*h+.05*max(0., h-.84)*6.)*sin(2*a+phases[3])*.9),
                z+radius*(r*lump*sin(a)+shift*sin(turn)))

    black = m['pickup_rubber']
    rows = [[point(k, *ring) for k in range(nu)] for ring in profile]
    _loft(black, rows, lambda p: min(.92, .42+.55*(p[1]-y)/height), loop=True)
    # O fundo da boca fica no nó, abaixo das orelhas.
    knot = rows[9]
    middle = tuple(sum(axis)/nu for axis in zip(*knot))
    for k in range(nu):
        _face(black, (rows[-1][k-1], rows[-1][k], middle), (0., 1., 0.), .45)
    cord = m.layer(DETAIL)[_IVORY]
    ring = [_mix(middle, p, 1.25) for p in knot[::2]]
    for a, b in zip(ring, ring[1:]+ring[:1]):
        _tube(cord, a, b, radius*.028, radius*.028, 4, .75)


def _sacks(m, seed):
    """De um a três sacos pretos de tamanhos diferentes, encostados uns nos outros e assentados na calçada."""
    rng, sink = Random(seed), -.006
    side = rng.choice((-1, 1))
    _sack(m, rng, -side*.1, sink, rng.uniform(-.02, .02), rng.uniform(.145, .17), rng.uniform(.34, .48))
    if rng.random() < .8:
        _sack(m, rng, side*.15, sink, rng.uniform(-.07, .07), rng.uniform(.1, .13), rng.uniform(.2, .31))
    if rng.random() < .5:
        _sack(m, rng, side*rng.uniform(0., .07), sink, rng.choice((-1, 1))*.165, rng.uniform(.068, .085),
              rng.uniform(.13, .19))


def _drain(m):
    """Grelha de ferro embutida: a moldura fecha o recorte da pista e as barras ficam sobre a caixa escura. Por fora
    a sujeira faz um ressalto baixo que morre na pista; por dentro, um rebaixo que desce até o fundo."""
    iron, dirt, low, top = m[_IRON], m.layer(DETAIL)[_EARTH], -.03, .004
    x, z = DRAIN
    _face(m[_DARK], ((-x, low, -z), (x, low, -z), (x, low, z), (-x, low, z)), (0., 1., 0.), .35)
    rng = Random(0)
    edge = [(-1.+k/6, -1.) for k in range(12)]+[(1., -1.+k/3) for k in range(6)]
    edge += [(-u, -v) for u, v in edge]

    def ring(wide, deep, y, slack_x=0., slack_z=0.):
        return [(u*(wide+rng.uniform(0., slack_x)), y, v*(deep+rng.uniform(0., slack_z))) for u, v in edge]

    # Do lado da guia só há 2 cm livres além da moldura.
    _loft(dirt, [ring(x+.02, z+.02, top-.001), ring(x+.034, z+.031, -.001, .036, .009)], .5, out=(0., 1., 0.), loop=True)
    _loft(dirt, [ring(x-.02, z-.02, -.008), ring(x-.08, z-.065, low+.001, .035, .03)], .42, out=(0., 1., 0.), loop=True)
    for side in (-1, 1):
        iron.block(-x-.02, x+.02, low, top, *sorted((side*(z-.02), side*(z+.02))), .8)
        iron.block(*sorted((side*(x-.02), side*(x+.02))), low, top, -z+.02, z-.02, .8)
    iron.block(-x+.02, x-.02, low, top-.002, -.009, .009, .75)
    for k in range(1, 15):
        u = (-x+.02)+(2*x-.04)*k/15
        iron.block(u-.009, u+.009, low, top-.001, -z+.02, z-.02, .75)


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


def _stroke(s, a, b, z, turn, sign, half=_HALF):
    """Traço fino de a a b, num plano paralelo à placa a 2 mm dela; `sign` escolhe a face."""
    (ax, ay), (bx, by) = a, b
    length = hypot(bx-ax, by-ay)
    px, py = -(by-ay)/length*half, (bx-ax)/length*half
    corners = ((ax+px, ay+py), (bx+px, by+py), (bx-px, by-py), (ax-px, ay-py))
    points = [_rot((x, y, z), turn) for x, y in corners]
    _face(s, points, _rot((0., 0., sign), turn))


def _plate_width(name):
    return min(1.5, max(.95, len(name)*_TEXT_PITCH+_GAP))


def _sign(m, name, turn, yc):
    """Placa azul com o nome em letras brancas, girada `turn` quartos de volta em torno do poste e caída da ponta
    solta; devolve o ponto em que o braço a segura."""
    width = _plate_width(name)
    pitch = min(_TEXT_PITCH, (width-_GAP)/len(name))
    plate = scenery.Model()
    plate['paint_blue'].block(-width/2, width/2, yc-.13, yc+.13, _PLATE_Z-.01, _PLATE_Z+.01, .85)
    letters = plate.layer(DETAIL)['limewash']
    span = len(name)*pitch
    for i, ch in enumerate(name.upper()):
        cx = -span/2+pitch*(i+.5)
        for line in _strokes(ch.upper()):
            for (u0, v0), (u1, v1) in zip(line, line[1:]):
                a = (cx+(u0-.5)*pitch*.78, yc+(v0-.5)*_CAP)
                b = (cx+(u1-.5)*pitch*.78, yc+(v1-.5)*_CAP)
                # A face de -Z é espelhada em x, para o nome sair legível de lá.
                _stroke(letters, a, b, _PLATE_Z+_GLYPH_Z, 0, 1)
                _stroke(letters, (-a[0], a[1]), (-b[0], b[1]), _PLATE_Z-_GLYPH_Z, 0, -1)
    held, slope = .03-width/2, Random(f'placa/{name}').uniform(-.035, .008)
    for surface in plate.surfaces.values():
        surface.positions = [(x, y+(x-held)*slope, z) for x, y, z in surface.positions]
    scenery.place(m, plate, 0., 0., turn)
    return _rot((held, yc, _PLATE_Z-.01), turn)


def _pole_sign(m, plates):
    """Poste de ferro na borda esquerda, fora das letras; cada placa fica presa a ele por um braço."""
    if not 1 <= len(plates) <= 2:
        raise ValueError('placa: uma ou duas placas por poste')
    iron = m['grounds_iron']
    _tube(iron, (_POLE_X, 0., 0.), (_POLE_X, 2.7, 0.), .035, .035, 8, .85, caps=True)
    heights = (2.52, 2.14) if len(plates) == 2 else (2.4,)
    for (name, turn), yc in zip(plates, heights):
        _tube(iron, (_POLE_X, yc, 0.), _sign(m, name, turn, yc), .02, .02, 6, .85)


def _no_parking(m, seed):
    """Proibido estacionar, envelhecida: haste torta e disco voltado para quem vem pela mão deste lado (+X)."""
    rng, iron, detail = Random(seed), m[_IRON], m.layer(DETAIL)
    lean, y, r = (rng.uniform(-.05, .05), rng.uniform(-.05, .05)), 2.3, .25
    top = lean[0], SIZE['proibido'][2]-.03, lean[1]
    _tube(m[_CONCRETE], (0., 0., 0.), (0., .03, 0.), .11, .09, 9, .8, caps=True)
    _tube(iron, (0., 0., 0.), top, .024, .024, 8, .85, caps=True)
    x, z = lean[0]*y/top[1]+.03, lean[1]*y/top[1]
    _tube(iron, (x, y, z), (x+.008, y, z), r, r, 24, .8, caps=True)
    plate = scenery.Model()

    def ring(radius, k):
        return radius*cos(tau*k/24), radius*sin(tau*k/24)

    def face(material, points, layer):
        _face(plate[material], [_rot((u, v, .002*layer), 3) for u, v in points], (1., 0., 0.), .82)

    face('limewash', [ring(r-.045, k) for k in range(24)], 1)
    for k in range(24):
        face(_CLAY, (ring(r-.045, k), ring(r-.004, k), ring(r-.004, k+1), ring(r-.045, k+1)), 1)
    for line in _FONT['E']:
        for (a, b), (c, d) in zip(line, line[1:]):
            _stroke(plate['pickup_rubber'], ((a-.5)*.15, (b-.5)*.23), ((c-.5)*.15, (d-.5)*.23), .004, 3, 1, .017)
    _stroke(plate[_CLAY], (-.14, .14), (.14, -.14), .006, 3, 1, .018)
    # Ferrugem que entra pela borda e escorre; de longe a placa fica só desbotada.
    for _ in range(7):
        a, reach, fall = rng.uniform(0., tau), rng.uniform(.03, .08), rng.uniform(.03, .12)
        u, v = (r-.06)*cos(a), (r-.06)*sin(a)
        blot = [(u-reach*.5, v), (u-reach*.2, v+reach*.4), (u+reach*.4, v+reach*.3), (u+reach*.5, v-reach*.1),
                (u, v-fall)]
        if all(hypot(p, q) < r-.003 for p, q in blot):
            _face(detail[_EARTH], [(x+.016, y+q, z-p) for p, q in blot], (1., 0., 0.), .7)
    # O disco cedeu no parafuso: tudo o que está pintado nele gira junto.
    roll = rng.uniform(-.16, .16)
    c, s = cos(roll), sin(roll)
    for surface in plate.surfaces.values():
        surface.positions = [(u, v*c-w*s, v*s+w*c) for u, v, w in surface.positions]
    scenery.place(m, plate, x+.008, z, 0, y)


_BUILDERS = {'placa': _pole_sign, 'ponto': _shelter, 'orelhao': _booth, 'lixeira': _bin, 'saco': _sacks,
             'proibido': _no_parking, 'banca': _kiosk, 'bueiro': _drain, 'tampa': _cover}
# Colisores locais (x0, x1, y0, y1, z0, z1); bueiro e tampa ficam no chão e não bloqueiam.
_SOLID = {
    'placa': (_POLE_X-.035, _POLE_X+.035, 0., 2.7, -.035, .035),
    'ponto': (-1.6, 1.6, .12, 1.25, -.78, -.72),
    'orelhao': (-.475, .475, 0., _SHELL[0]+_SHELL[2], -.4, .47),
    'lixeira': (-.28, .28, 0., 1.12, -.2, .2),
    'saco': (-.29, .29, 0., .5, -.2, .2),
    'proibido': (-.03, .03, 0., SIZE['proibido'][2], -.03, .03),
    'banca': (-1.5, 1.5, 0., 2.2, -.8, .8),
    'bueiro': None,
    'tampa': None,
}


def build(kind, model, extra=None):
    """Desenha a peça em `model`; `extra` traz as placas [(nome, turn_relativo), …] ou a semente da peça variada."""
    _BUILDERS[kind](model, *(() if extra is None else (extra,)))


def solid(kind):
    """Caixa de colisão local da peça, ou None quando ela não bloqueia."""
    return _SOLID[kind]


def _girth(y):
    return POLE[0]+(_TIP-POLE[0])*y/POLE[1]


def _insulator(s, x, y, z, height):
    """Isolador de pino: saia larga embaixo e cabeça estreita."""
    _tube(s, (x, y, z), (x, y+height*.55, z), .055, .04, 8, .85, caps=True)
    _tube(s, (x, y+height*.55, z), (x, y+height, z), .028, .032, 8, .95, caps=True)


def _streak(s, angle, low, high, half):
    """Mancha vertical colada ao concreto do poste."""
    n = cos(angle), 0., sin(angle)
    points = []
    for y, side in ((low, -.35), (low, .35), (high, 1.), (high, -1.)):
        r = _girth(y)+.003
        points.append((n[0]*r-n[2]*half*side, y, n[2]*r+n[0]*half*side))
    _face(s, points, n, .7)


def pole(m, rng, transformer=False):
    """Poste de concreto em (0, 0) com a luminária para +Z; `rng` sorteia só o desgaste."""
    concrete, iron, wood, ivory = m[_CONCRETE], m[_IRON], m[_DARK], m[_IVORY]
    detail, black = m.layer(DETAIL), m['pickup_rubber']
    # O pé respingado escurece; cada lance do fuste tem o próprio tom.
    cuts = (-.05, .35, 1.6, 4., 6.6, POLE[1])
    for i, (a, b) in enumerate(zip(cuts, cuts[1:])):
        _tube(concrete, (0., a, 0.), (0., b, 0.), _girth(a), _girth(b), 14, .62 if not i else rng.uniform(.78, .94))
    _tube(concrete, (0., POLE[1], 0.), (0., POLE[1]+.03, 0.), _TIP, .05, 14, .85, caps=True)
    for _ in range(rng.randint(5, 8)):
        low = rng.uniform(.3, 6.5)
        _streak(detail[rng.choice((_EARTH, _DARK))], rng.uniform(0., tau), low, low+rng.uniform(.3, 1.5), rng.uniform(.008, .028))
    # Reboco caído, com a ferragem à mostra.
    angle, low = rng.uniform(0., tau), rng.uniform(.5, 2.6)
    _streak(detail[_EARTH], angle, low, low+rng.uniform(.18, .4), .035)
    n, r = (cos(angle), sin(angle)), _girth(low)+.004
    _tube(detail[_IRON], (n[0]*r, low+.02, n[1]*r), (n[0]*r, low+.17, n[1]*r), .005, .005, 4, .7)
    detail[_IVORY].block(-.055, .055, 2.1, 2.24, .13, _girth(2.1)+.012, .85)
    # Cruzeta de alta tensão, presa de lado, com as mãos-francesas.
    wood.block(_BESIDE-.05, _BESIDE+.05, 8.6, 8.71, -.97, .97, .85)
    for side in (-1, 1):
        _tube(iron, (_BESIDE, 8.62, side*.6), (.05, 8.12, side*.06), .012, .012, 5, .8)
    for y, t, *_ in _LINES[:3]:
        _insulator(ivory, _BESIDE, 8.71, t, y-8.71)
    # Armação da baixa tensão, do lado da calçada, e cintas.
    iron.block(-.025, .025, 6.72, 7.18, -.16, -.13, .8)
    for y, t, *_ in _LINES[3:5]:
        _tube(ivory, (0., y-.05, t), (0., y+.05, t), .035, .035, 8, .9, caps=True)
        iron.block(-.012, .012, y-.07, y-.055, t-.01, -.14, .8)
    for y in (5.55, 5.88, 6.8, 7.1, 8.1):
        _tube(detail[_IRON], (0., y-.02, 0.), (0., y+.02, 0.), _girth(y)+.006, _girth(y)+.006, 12, .75)
    detail[_IRON].block(-.02, .02, 5.7, 6.06, -.2, -.11, .75)
    if rng.random() < .55:
        # Sobra de cabo enrolada e pendurada no poste.
        for k, radius in enumerate((.24, .21, .27)):
            loop = [(radius*sin(tau*i/14), 5.46+radius*cos(tau*i/14), -.17-.014*k) for i in range(15)]
            for a, b in zip(loop, loop[1:]):
                _tube(detail['pickup_rubber'], a, b, .007, .007, 4, .75)
    if transformer:
        _transformer(m)
    start, bend, end = (5.5, .12), (6.32, .5), (HEAD+.09, ARM-.27)
    arm = [(0., *((1-k)**2*a+2*k*(1-k)*b+k*k*c for a, b, c in zip(start, bend, end))) for k in (i/8 for i in range(9))]
    for a, b in zip(arm, arm[1:]):
        _tube(iron, a, b, .03, .03, 8, .85)
    _tube(iron, (0., 5.95, .1), arm[4], .012, .012, 5, .8)
    # Cabeça da luminária: um fuso achatado, com o refletor embaixo.
    base, middle = len(iron.positions), HEAD+.08
    for (z0, r0), (z1, r1) in (((ARM-.32, .045), (ARM-.02, .14)), ((ARM-.02, .14), (ARM+.3, .1)), ((ARM+.3, .1), (ARM+.36, .04))):
        _tube(iron, (0., middle, z0), (0., middle, z1), r0, r1, 10, .85, caps=z1 > ARM+.3)
    for i in range(base, len(iron.positions)):
        (x, y, z), (u, v, w) = iron.positions[i], iron.normals[i]
        iron.positions[i], iron.normals[i] = (x, middle+(y-middle)*.55, z), _unit((u, v/.55, w))
    m['window_glow'].block(-.085, .085, HEAD-.04, HEAD+.03, ARM-.17, ARM+.21)


def _transformer(m):
    """Transformador cilíndrico do lado da pista, com aletas, buchas, chaves fusíveis e as descidas."""
    tank, detail, ivory, black = m['pickup_enamel'], m.layer(DETAIL), m[_IVORY], m['pickup_rubber']
    low, high, z, r = 7.15, 7.98, .46, .27
    _tube(tank, (0., low, z), (0., high, z), r, r, 16, .85, caps=True)
    _tube(tank, (0., high, z), (0., high+.05, z), r+.02, r*.7, 16, .9, caps=True)
    for y in (low+.03, high-.05):
        _tube(detail['pickup_enamel'], (0., y, z), (0., y+.03, z), r+.012, r+.012, 16, .8, caps=True)
    for k in range(11):
        a = -.25*pi+1.5*pi*k/10
        _tube(detail['pickup_enamel'], ((r+.03)*cos(a), low+.12, z+(r+.03)*sin(a)),
              ((r+.03)*cos(a), high-.12, z+(r+.03)*sin(a)), .014, .014, 4, .75)
    for y in (low+.2, high-.2):
        m[_IRON].block(-.07, .07, y-.03, y+.03, .08, z-r+.03, .8)
    detail[_CLAY].polygon([(x, y, z+r+.004) for x, y in ((-.04, low+.02), (.03, low+.02), (.045, low+.2), (-.01, low+.34))], .7)
    m[_DARK].block(_BESIDE-.045, _BESIDE+.045, 8.2, 8.29, -.12, .95, .85)
    for (y, t, *_), at in zip(_LINES, (.1, .46, .82)):
        out = _BESIDE+.13
        _tube(ivory, (_BESIDE+.04, 8.25, at), (out, 8.25, at), .02, .02, 6, .85)
        _tube(ivory, (out, 8.1, at), (out, 8.42, at), .024, .024, 6, .9, caps=True)
        bushing = (at-.46)*.4
        _insulator(ivory, bushing*.6, high+.03, z+bushing, .17)
        for a, b, sag in (((_BESIDE, y, t), (out, 8.42, at), .06), ((out, 8.1, at), (bushing*.6, high+.2, z+bushing), .03)):
            _cable(black, a, b, sag, .005, 4)
    for x in (-.08, .08):
        _cable(black, (x, low+.1, z-r+.02), (0., _LINES[3][0], _LINES[3][1]), .16, .009, 6)


def _hang(start, end, sag, k):
    """Ponto do cabo em k de 0 a 1; com esta flecha, a parábola não se distingue da catenária."""
    x, y, z = _mix(start, end, k)
    return x, y-4*sag*k*(1-k), z


def _cable(s, start, end, sag, radius, steps=12):
    points = [_hang(start, end, sag, i/steps) for i in range(steps+1)]
    for a, b in zip(points, points[1:]):
        _tube(s, a, b, radius, radius, 3 if radius < .012 else 5, .8)


def _held(post, y, t):
    """Onde um fio se prende no poste (x, z, giro), em coordenadas do bairro."""
    x, z, turn = post
    u, v = scenery.turned(_BESIDE if y > 8. else 0., t, turn)
    return x+u, y, z+v


def wires(m, a, b, rng):
    """Fios entre dois postes (x, z, giro): cada um sai do próprio isolador, mesmo quando a rua vira entre eles."""
    black = m['pickup_rubber']
    for y, t, radius, slack in _LINES:
        start, end = _held(a, y, t), _held(b, y, t)
        length = dist(start, end)
        sag = slack*length*(1. if y > 8. else rng.uniform(.85, 1.25))
        _cable(black, start, end, sag, radius)
        if radius == .014 and rng.random() < .4:
            # Caixa de emenda pendurada no cabo, perto do poste.
            box = [_hang(start, end, sag, k/length) for k in (.9, 1.35)]
            _tube(black, *((x, h-.07, z) for x, h, z in box), .055, .055, 8, .75, caps=True)


class Drop(NamedTuple):
    """Ramal de uma construção: onde ela está, o ponto de chegada local e os pontos (x, z) de saída no poste."""
    kind: str
    x: float
    z: float
    turn: float
    height: float  # Das paredes.
    at: tuple
    pole: tuple


def entries(kind, w, h, d):
    """Pontos locais em que um ramal pode chegar à fachada, que olha para -Z. `terreno` é o lote das casas jogáveis."""
    if kind == 'praca':
        return ()
    if kind == 'terreno':
        return (grounds._LOT_LEFT+.34, 4.6, grounds._STREET+.33),
    # Junto à quina, longe das janelas; o prédio tem sacadas e pede menos folga.
    side = w/2-(.14 if kind == 'predio' else .28)
    front = -d/2+(1.4 if kind == 'igreja' else 0.)-.16
    y = h+1.2 if h < _MAST else min(h-.55, 6.)
    return (-side, y, front), (side, y, front)


def _drop_cables(drop):
    """(início, fim, flecha, raio) de cada cabo do ramal."""
    u, v = scenery.turned(drop.at[0], drop.at[2], drop.turn)
    for y, fall, radius, slack in _DROPS:
        start, end = (drop.pole[0], y, drop.pole[1]), (drop.x+u, drop.at[1]+fall, drop.z+v)
        yield start, end, slack*dist(start, end), radius


def clears_eave(drop, reach):
    """O ramal preso à parede passa por baixo do beiral? `reach` é a distância do poste ao plano da fachada."""
    if drop.kind not in ('casa', 'galpao') or drop.height < _MAST:
        return True
    start, end, sag, _ = next(_drop_cables(drop))
    return _hang(end, start, sag, min(1., .31/reach))[1] < drop.height-.28


def drop(spec):
    """Malha de um ramal em coordenadas do bairro: os cabos e a peça que os recebe."""
    m, fitting = scenery.Model(), scenery.Model()
    for start, end, sag, radius in _drop_cables(spec):
        _cable(m['pickup_rubber'], start, end, sag, radius, 10)
    x, y, z = spec.at
    iron, ivory, detail = fitting[_IRON], fitting[_IVORY], fitting.layer(DETAIL)
    if spec.kind == 'terreno':
        # Padrão de entrada: poste com o medidor voltado para a rua.
        fitting[_CONCRETE].block(x-.06, x+.06, 0., y+.1, z-.06, z+.06, .85)
        iron.block(x-.15, x+.15, 1.66, 2.08, z-.2, z-.06, .85)
        detail[_IVORY].block(x-.12, x+.12, 1.7, 2.04, z-.21, z-.2, .85)
        detail[_DARK].block(x-.06, x+.06, 1.84, 1.98, z-.216, z-.21, .7)
        _tube(iron, (x, 2.08, z-.08), (x, y-.25, z-.08), .018, .018, 6, .8)
    elif spec.height < _MAST:
        low = spec.height-.6
        _tube(iron, (x, low, z), (x, y+.1, z), .028, .028, 8, .85, caps=True)
        for at in (low+.08, low+.4):
            iron.block(x-.02, x+.02, at, at+.04, z, z+.16, .8)
    else:
        _tube(iron, (x, y, z+.16), (x, y, z), .014, .014, 6, .8)
        iron.block(x-.07, x+.07, y-.24, y-.03, z+.07, z+.16, .85)
    for _, fall, *_ in _DROPS:
        _tube(ivory, (x, y+fall-.035, z), (x, y+fall+.035, z), .038, .038, 8, .9, caps=True)
    scenery.place(m, fitting, spec.x, spec.z, spec.turn)
    return m


def drop_solid(spec):
    """Caixa local do que o ramal põe no chão, ou None: só o padrão de entrada alcança quem anda."""
    x, y, z = spec.at
    return (x-.06, x+.06, 0., y+.1, z-.06, z+.06) if spec.kind == 'terreno' else None


def _at(profile, x):
    """Valor de um perfil do carro em x."""
    for (a, p), (b, q) in zip(profile, profile[1:]):
        if x <= b:
            return p+(q-p)*max(0., x-a)/(b-a)
    return profile[-1][1]


def _side(x, y):
    """Meia largura da carroceria: a lateral é abaulada e fecha para a soleira e para a linha das janelas."""
    return _at(_WIDE, x)-.3*(y-.55)**2


def _edge(x):
    """Borda de baixo da lateral, com as caixas de roda recortadas."""
    for axle in AXLES:
        if abs(x-axle) < _ARCH-.001:
            return _WHEEL+sqrt(_ARCH**2-(x-axle)**2)
    return _at(_LOW, x)


def _lid(x, z):
    """Altura do capô e da tampa traseira, entre os chanfros."""
    top = _at(_TOP, x)
    return top-.002+.02*(1-(z/(_side(x, top-.05)-.04))**2)


def _columns():
    """Estações da lateral em x: as dos perfis e as que dão a volta em cada caixa de roda."""
    # Nas duas pontas do arco a borda desce reta até a soleira.
    turns = 0., *(.11+(pi-.22)*k/8 for k in range(9)), pi
    around = [axle-_ARCH*cos(a) for axle in AXLES for a in turns]
    return sorted([*around, -2.045, -2.01, -1.93, -1.75, -.28, .4, .87, 1.75, 1.93, 2.01, 2.045])


def _section(x):
    """Meia seção transversal em x, da soleira ao eixo do carro, em (y, z)."""
    low, top = _edge(x), _at(_TOP, x)
    shoulder = top-.05
    z = _side(x, shoulder)
    rows = [(y, _side(x, y)) for y in (low+(shoulder-low)*k/3 for k in range(4))]
    return [*rows, (top-.02, z-.011), (top-.002, z-.04), (_lid(x, (z-.04)/2), (z-.04)/2)]


def _hull(m, paint, ao):
    """Lataria: laterais, chanfros, capô e tampa numa casca só, com as caixas de roda, o fundo e as duas pontas."""
    dark, xs = m['pickup_rubber'], _columns()
    rows = []
    for x in xs:
        half = _section(x)
        rows.append([(x, y, -z) for y, z in half]+[(x, _lid(x, 0.), 0.)]+[(x, y, z) for y, z in half[::-1]])

    def normal(i, j):
        # Junto ao recorte os vizinhos correm todos ao longo do arco: a lateral dá a própria normal.
        if 3 < j < 11:
            return None
        x, y, z = rows[i][j]
        slope = (_side(min(_NOSE, x+.02), y)-_side(max(-_NOSE, x-.02), y))/(min(_NOSE, x+.02)-max(-_NOSE, x-.02))
        return _unit((-slope, .6*(y-.55), 1. if z > 0 else -1.))

    _loft(paint, rows, lambda p: ao*min(1., .6+.7*(p[1]-_SILL)), out=(0., 1., 0.), normal=normal)
    for row, way in ((rows[0], -1.), (rows[-1], 1.)):
        _face(paint, row, (way, 0., 0.), ao*.85)
    for side in (-1, 1):
        for a, b in zip(xs, xs[1:]):
            (ya, za), (yb, zb) = ((_edge(x), _side(x, _edge(x))) for x in (a, b))
            axle = next((c for c in AXLES if abs((a+b)/2-c) < _ARCH), None)
            want = (0., -1., 0.) if axle is None else (axle-(a+b)/2, _WHEEL-(ya+yb)/2, 0.)
            _face(dark, ((a, ya, side*za), (b, yb, side*zb), (b, yb, side*_WELL), (a, ya, side*_WELL)), want, .4)
        for axle in AXLES:
            arch = [x for x in xs if abs(x-axle) < _ARCH+.001]
            _face(dark, [(x, _edge(x), side*_WELL) for x in arch], (0., 0., side), .35)
            # Aba dobrada para fora em volta do recorte.
            lip = []
            for x in arch:
                u, v = (x-axle)/_ARCH, (_edge(x)-_WHEEL)/_ARCH
                lip.append([(axle+u*r, _WHEEL+v*r, side*(_side(axle+u*r, _WHEEL+v*r)+out))
                            for r, out in ((_ARCH+.035, .001), (_ARCH+.014, .012), (_ARCH, .012), (_ARCH-.004, -.012))])
            _loft(paint, lip, ao*.9, out=(0., 0., side))
    _face(dark, [(x, _SILL, z) for x, z in ((-1.75, -_WELL), (1.75, -_WELL), (1.75, _WELL), (-1.75, _WELL))], (0., -1., 0.), .3)


def _glazing(m, paint, corners, out, ao, *, base, top, left, right, bulge):
    """Vão envidraçado entre quatro cantos (base esquerda, base direita, alto direito, alto esquerdo): moldura da
    lataria com as larguras dadas, borracha e o vidro recuado, abaulado de `bulge` metros."""
    a, b, c, d = corners
    n = _unit(_cross(_sub(b, a), _sub(d, a)))
    if _dot(n, out) < 0:
        n = tuple(-k for k in n)
    tall = dist(_mix(a, b, .5), _mix(d, c, .5))

    def at(u, v, depth=0.):
        # u de 0 a 1 entre as molduras laterais, v entre a de baixo e a de cima.
        v = (base+(tall-base-top)*v)/tall
        p, q = _mix(a, d, v), _mix(b, c, v)
        wide = dist(p, q)
        return tuple(k-w*depth for k, w in zip(_mix(p, q, (left+(wide-left-right)*u)/wide), n))

    inner = [at(u, v) for u, v in ((0, 0), (1, 0), (1, 1), (0, 1))]
    sunk = [at(u, v, .014) for u, v in ((0, 0), (1, 0), (1, 1), (0, 1))]
    middle = at(.5, .5)
    for k in range(4):
        _face(paint, (corners[k-1], corners[k], inner[k], inner[k-1]), n, ao)
        _face(m['pickup_rubber'], (inner[k-1], inner[k], sunk[k], sunk[k-1]), _sub(middle, _mix(inner[k-1], inner[k], .5)), .6)
    steps = 6 if bulge > .015 else 2
    rows = [[at(i/steps, j/2, .014-bulge*(1-(2*i/steps-1)**2)*(1-.5*(j-1)**2)) for i in range(steps+1)] for j in range(3)]
    _loft(m[GLASS], rows, .9, out=n)


def _cabin(m, paint, ao):
    """Cabine: teto com calha e bordas chanfradas, colunas e os vidros recuados na moldura."""
    def wall(x, y, side):
        return x, y, side*(.712-.23*(y-.93))

    front, back = ((.87, .925), (.34, 1.372)), ((-1.43, .935), (-.985, 1.378))
    for side in (-1, 1):
        post = [wall(-.28, y, side) for y in (.925, 1.368)]
        lead, tail = [wall(.81, .925, side), wall(.285, 1.368, side)], [wall(-1.37, .935, side), wall(-.93, 1.368, side)]
        _glazing(m, paint, (post[0], lead[0], lead[1], post[1]), (0., 0., side), ao,
                 base=.05, top=.025, left=.03, right=.035, bulge=.006)
        _glazing(m, paint, (tail[0], post[0], post[1], tail[1]), (0., 0., side), ao,
                 base=.05, top=.025, left=.13, right=.03, bulge=.006)
        for edge, ((x0, y0), (x1, y1)), way in ((lead, front, 1.), (tail, back, -1.)):
            _face(paint, (edge[0], edge[1], (x1, y1, side*.56), (x0, y0, side*.65)), (way, 0., side), ao)
    for ((x0, y0), (x1, y1)), way, sag in ((front, 1., .035), (back, -1., .025)):
        _glazing(m, paint, ((x0, y0, -.65), (x0, y0, .65), (x1, y1, .56), (x1, y1, -.56)), (way, .5, 0.), ao,
                 base=.05, top=.02, left=.03, right=.03, bulge=sag)
    rows = []
    for x, wide, y in ((-1.012, .575, 0.), (-1.0, .6, .5), (-.94, .625, .85), (-.6, .635, 1.), (-.05, .635, 1.),
                       (.26, .622, .85), (.345, .59, .5), (.36, .565, 0.)):
        # Do lado da calha ao meio do teto; nas pontas tudo desce até a moldura do vidro.
        half = [(wide-.028, 1.364), (wide, 1.367), (wide-.004, 1.367+.012*y), (wide-.045, 1.367+.035*y),
                (wide*.5, 1.367+.047*y)]
        rows.append([(x, h, -z) for z, h in half]+[(x, 1.367+.051*y, 0.)]+[(x, h, z) for z, h in half[::-1]])
    _loft(paint, rows, ao, out=(0., 1., 0.))


def _wheel(m, axle, side):
    """Roda: pneu de ombro redondo, assentado no chão, aro fundo, calota e as fendas da chapa."""
    rubber, steel, dark = m['pickup_rubber'], m['pickup_steel'], m.layer(DETAIL)['pickup_rubber']

    def rings(profile, sides):
        return [[(axle+r*cos(tau*k/sides), max(0., _WHEEL-.006+r*sin(tau*k/sides)), side*(_TRACK-deep)) for k in range(sides)]
                for r, deep in profile]

    tyre = (.22, .17), (.285, .168), (_WHEEL, .145), (_WHEEL, .03), (.287, .006), (.245, 0.), (.198, .012)
    _loft(rubber, rings(tyre, 20), .7, loop=True)
    hub = rings(((.2, .008), (.188, .01), (.176, .04), (.105, .034), (.09, .012), (.05, .002)), 16)
    _loft(steel, hub, .85, out=(0., 0., side), loop=True)
    _face(steel, hub[-1], (0., 0., side), .9)
    for k in range(8):
        a = tau*(k+.5)/8
        _face(dark, [(axle+r*cos(a+w), _WHEEL-.006+r*sin(a+w), side*(_TRACK-deep+.003))
                     for r, deep, w in ((.124, .036, -.09), (.124, .036, .09), (.163, .039, .1), (.163, .039, -.1))],
              (0., 0., side), .5)


def _bumper(m, way):
    """Para-choque cromado e solto da lataria: barra de cantos redondos que dá a volta até as laterais."""
    path = [(1.73, -.78, 0., -1.)]+[(1.93+.165*sin(a), -.615-.165*cos(a), sin(a), -cos(a)) for a in (0., pi/6, pi/3, pi/2)]
    path += [(x, -z, u, -v) for x, z, u, v in path[::-1]]
    ring = ((-.028, .008), (-.028, .102), (-.012, .118), (.014, .118), (.032, .098), (.032, .02), (.014, 0.), (-.012, 0.))

    def bar(section):
        return [[(way*(x+u*out), .4+y, z+v*out) for out, y in section] for x, z, u, v in path]

    steel, detail = m['pickup_steel'], m.layer(DETAIL)
    rows = bar(ring)
    _loft(steel, rows, .85, loop=True)
    for row, out in ((rows[0], -1.), (rows[-1], 1.)):
        _face(steel, row, (-way, 0., out*.1), .7)
    for y, want in ((.042, -1.), (.078, 1.)):
        # Friso de borracha: a face e as duas quinas.
        inside, outside = bar(((.03, y),)), bar(((.037, .06+(y-.06)*.7),))
        for (a,), (b,), (c,), (d,) in zip(inside, inside[1:], outside[1:], outside):
            _face(detail['pickup_rubber'], (a, b, c, d), (0., want, 0.), .7)
    face = bar(((.037, .0474), (.037, .0726)))
    for (a, b), (d, c), (_, _, u, v), (_, _, p, q) in zip(face, face[1:], path, path[1:]):
        _face(detail['pickup_rubber'], (a, d, c, b), (way*(u+p), 0., v+q), .7)
    for z in (-.42, .42):
        m['pickup_rubber'].block(*sorted((way*2.03, way*2.075)), .42, .5, z-.03, z+.03, .5)
    detail[_IVORY].block(*sorted((way*2.126, way*2.137)), .405, .515, -.2, .2, .75)


def _lens(m, material, way, y0, y1, z0, z1, ribs):
    """Lente em relevo na ponta do carro: moldura escura, borda chanfrada e `ribs` gomos verticais."""
    base, rim, crest = _NOSE, _NOSE+.012, _NOSE+.026
    m['pickup_rubber'].block(*sorted((way*(base-.01), way*(base+.008))), y0-.012, y1+.012, z0-.012, z1+.012, .6)
    s, edge = m[material], .012
    outer = [(way*(base+.008), y, z) for y, z in ((y0, z0), (y0, z1), (y1, z1), (y1, z0))]
    inner = [(way*rim, y, z) for y, z in ((y0+edge, z0+edge), (y0+edge, z1-edge), (y1-edge, z1-edge), (y1-edge, z0+edge))]
    middle = (way*base, (y0+y1)/2, (z0+z1)/2)
    for k in range(4):
        _face(s, (outer[k-1], outer[k], inner[k], inner[k-1]), _add(_sub(outer[k], middle), _sub(outer[k-1], middle)), .85)
    rows = []
    for k in range(2*ribs+1):
        z, x = z0+edge+(z1-z0-2*edge)*k/(2*ribs), way*(crest if k % 2 else rim)
        rows.append([(x, y0+edge, z), (x, y1-edge, z)])
    for (a, b), (d, c) in zip(rows, rows[1:]):
        _face(s, (a, d, c, b), (way, 0., 0.), .9)
    for k in range(1, 2*ribs, 2):
        for j, want in ((0, -1.), (1, 1.)):
            _face(s, (rows[k-1][j], rows[k][j], rows[k+1][j]), (0., want, 0.), .85)


def _mirror(m, side):
    """Retrovisor na base da coluna dianteira: haste, concha afilada para a frente e o espelho virado para trás."""
    shell = m['pickup_rubber']
    _tube(shell, (.63, .945, side*.69), (.62, .985, side*.785), .014, .012, 6, .7)
    outline = (-.07, -.03), (-.055, -.045), (.055, -.045), (.07, -.03), (.07, .03), (.055, .045), (-.055, .045), (-.07, .03)
    rows = [[(x, 1.005+v*k, side*(.835+u*k)) for u, v in outline] for x, k in ((.575, .95), (.6, 1.), (.64, .9), (.665, .55))]
    _loft(shell, rows, .8, loop=True)
    _face(shell, rows[-1], (1., 0., 0.), .8)
    _face(shell, rows[0], (-1., 0., 0.), .6)
    _face(m[GLASS], [(.573, 1.005+v*.8, side*(.835+u*.8)) for u, v in outline], (-1., 0., 0.), .95)


def _trim(m, side):
    """Frestas das portas, friso e maçanetas, colados à lateral."""
    detail = m.layer(DETAIL)

    def strip(material, points, u, v, out, ao):
        """Fita ao longo de `points` (x, y), com meia largura (u, v)."""
        for (a, b), (c, d) in zip(points, points[1:]):
            corners = (a-u, b-v), (c-u, d-v), (c+u, d+v), (a+u, b+v)
            _face(detail[material], [(x, y, side*(_side(x, y)+out)) for x, y in corners], (0., 0., side), ao)

    for x in (-.28, .8):
        low, high = _edge(x), _at(_TOP, x)-.05
        strip('pickup_rubber', [(x, low+(high-low)*k/6) for k in range(7)], .004, 0., .0035, .4)
    span = AXLES[0]+_ARCH+.045, AXLES[1]-_ARCH-.045
    strip('pickup_rubber', [(x, .27) for x in span], 0., .004, .0035, .4)
    strip('pickup_steel', [(x, .56) for x in span], 0., .013, .007, .8)
    for x in (-.86, .02):
        z = _side(x, .8)
        detail['pickup_rubber'].block(x-.075, x+.075, .785, .82, *sorted((side*(z-.01), side*(z+.004))), .5)
        detail['pickup_steel'].block(x-.065, x+.065, .797, .813, *sorted((side*z, side*(z+.024))), .85)


def _shut_lines(m):
    """Frestas do capô e da tampa traseira."""
    dark = m.layer(DETAIL)['pickup_rubber']
    for x0, x1 in ((.96, 1.93), (-1.52, -1.93)):
        xs = [x0+(x1-x0)*k/4 for k in range(5)]
        for side in (-1, 1):
            for a, b in zip(xs, xs[1:]):
                _face(dark, [(x, _lid(x, side*z)+.003, side*z) for x, z in ((a, .636), (b, .636), (b, .644), (a, .644))],
                      (0., 1., 0.), .4)
        for a, b in zip((-.64, -.32, 0., .32), (-.32, 0., .32, .64)):
            _face(dark, [(x, _lid(x, z)+.003, z) for x, z in ((x0-.004, a), (x0-.004, b), (x0+.004, b), (x0+.004, a))],
                  (0., 1., 0.), .4)


def _grime(m, rng, color):
    """Barro na soleira e em volta das rodas, ferrugem e, em parte dos carros, uma porta de outra cor."""
    detail, xs = m.layer(DETAIL), _columns()
    for side in (-1, 1):
        def mark(material, points, out, ao):
            _face(detail[material], [(x, y, side*(_side(x, y)+out)) for x, y in points], (0., 0., side), ao)

        if rng.random() < .22:
            other = rng.choice([c for c in (_CLAY, 'paint_slate', 'limewash', 'pickup_enamel') if c != color])
            for a, b in ((-.272, .4), (.4, .792)):
                # As mesmas alturas da lataria, para a folha seguir rente a ela.
                cuts = [[(x, .275 if not k else _SILL+(_at(_TOP, x)-.05-_SILL)*k/3) for k in range(4)] for x in (a, b)]
                for k in range(3):
                    mark(other, (cuts[0][k], cuts[1][k], cuts[1][k+1], cuts[0][k+1]), .002, .8)
        level = rng.uniform(.27, .33)
        # Em volta da roda o respingo acompanha o recorte.
        tops = [max(_edge(x+shift) for shift in (-.004, 0., .004)) for x in xs]
        rise = [y+rng.uniform(.02, .05) if y > level else level+rng.uniform(-.02, .05) for y in tops]
        for i in range(2, len(xs)-3):
            a, b = xs[i], xs[i+1]
            mark(_EARTH, ((a, _edge(a)), (b, _edge(b)), (b, rise[i+1]), (a, rise[i])), .013, .7)
        for axle in AXLES:
            # Ferrugem que nasce na aba e sobe em ponta.
            a, reach = rng.uniform(.25, .75)*pi, rng.uniform(.03, .075)
            blot = [(axle+r*cos(a+w), _WHEEL+r*sin(a+w)) for r, w in
                    ((_ARCH+.03, -.14), (_ARCH+.03, .12), (_ARCH+.03+reach*.7, .07), (_ARCH+.03+reach, -.02),
                     (_ARCH+.03+reach*.5, -.11))]
            mark(_CLAY, blot, .006, .65)


def car(m, color, rng):
    """Sedã de época virado para +X; `rng` sorteia o tom e a sujeira. O detalhe miúdo some de longe."""
    paint, ao = m[color], .95*rng.uniform(.72, 1.)
    detail = m.layer(DETAIL)
    _hull(m, paint, ao)
    _cabin(m, paint, ao)
    _shut_lines(m)
    for way in (-1, 1):
        _bumper(m, way)
    for side in (-1, 1):
        for axle in AXLES:
            _wheel(m, axle, side)
        _mirror(m, side)
        _trim(m, side)
        for material, way, z0, z1, ribs in (('pickup_steel', 1, .33, .54, 5), ('paint_ochre', 1, .568, .635, 2),
                                            (_CLAY, -1, .48, .635, 4), ('paint_ochre', -1, .39, .456, 2), (_IVORY, -1, .3, .366, 2)):
            _lens(m, material, way, .57, .7, *sorted((side*z0, side*z1)), ribs)
    # Grade do radiador entre os faróis.
    m['pickup_rubber'].block(_NOSE-.01, _NOSE+.004, .575, .695, -.3, .3, .4)
    for k in range(5):
        y = .583+.026*k
        detail['pickup_steel'].block(_NOSE+.004, _NOSE+.016, y-.004, y+.004, -.298, .298, .75)
    _tube(m[_IRON], (-1.95, .235, .42), (-2.09, .235, .42), .022, .022, 8, .6)
    _grime(m, rng, color)
