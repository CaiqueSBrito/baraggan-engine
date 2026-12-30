"""Picape procedural para o projeto que não declara um veículo (vehicle.py): chapa, cabine e rodagem.

X aponta para o capô. As cotas transversais partem do eixo do carro; +Z é o
lado do motorista. O vidro vai para o passe de vidraças, nunca para os sólidos.
"""

from collections.abc import Mapping
from math import cos, pi, sin, tau

from grounds import _Baker, _Mesh, _Surface, _Surfaces, _depth, _tube


_AXIS_Z = -5.575
# Volume sólido, no referencial da casa: centro x/z, meias medidas x/z, base e topo.
BODY = 1.18, _AXIS_Z, 2.58, .94, .04, 1.90
_PAINT = 'pickup_enamel'
_BLACK = 'pickup_rubber'
_STEEL = 'pickup_steel'
_VINYL = _BLACK
_IRON = 'grounds_iron'
_OXIDE = 'grounds_clay'
_IVORY = 'electrical_ivory'

MATERIALS = {
    _PAINT: {'color': [61, 82, 85], 'roughness': .46, 'metalness': .16, 'pattern': 'plaster'},
    _BLACK: {'color': [33, 35, 35], 'roughness': .79, 'metalness': 0},
    _STEEL: {'color': [146, 143, 130], 'roughness': .42, 'metalness': .64},
}
LAYERS = (*MATERIALS, _IRON, _OXIDE, _IVORY)


def _mesh(make_mesh: _Baker[_Mesh], s: _Surface, layer: int) -> _Mesh:
    for i, (x, y, z) in enumerate(s.positions):
        s.positions[i] = x, y, z + _AXIS_Z
    return make_mesh(s.positions, s.normals, s.uv, layer, s.ao, s.faces)


def _profile(s: _Surface, outline, z0: float, z1: float, ao: float = 1.) -> None:
    """Extrusão de um perfil convexo anti-horário no plano da lateral."""
    near = [(x, y, z0) for x, y in outline]
    far = [(x, y, z1) for x, y in outline]
    s.polygon(near[::-1], ao)
    s.polygon(far, ao)
    for i in range(len(outline)):
        s.polygon((near[i-1], near[i], far[i], far[i-1]), ao)


def _wheel(s: _Surfaces, x: float, side: int) -> None:
    rubber, steel, iron = s[_BLACK], s[_STEEL], s[_IRON]
    # Ombros arredondados, dois sulcos na banda e um rebaixo no aro de aço.
    sections = ((.645, .292), (.668, .344), (.693, .36), (.733, .36), (.739, .349),
                (.745, .36), (.800, .36), (.806, .349), (.812, .36), (.852, .36),
                (.877, .344), (.9, .292), (.905, .223))
    for (a, r), (b, t) in zip(sections, sections[1:]):
        _tube(rubber, (x, .36, side*a), (x, .36, side*b), r, t, 24, .86)
    rubber.polygon([(x + .292*cos(i*tau/24), .36 - side*.292*sin(i*tau/24), side*.645)
                    for i in range(24)], .54)
    for material, a, b, r, t in ((steel, .888, .912, .236, .223), (iron, .91, .915, .188, .173),
                                 (steel, .914, .935, .128, .102), (iron, .934, .95, .066, .056)):
        _tube(material, (x, .36, side*a), (x, .36, side*b), r, t, 24, caps=True)
    for i in range(6):
        u, v = x + .082*cos(i*tau/6), .36 + .082*sin(i*tau/6)
        _tube(iron, (u, v, side*.934), (u, v, side*.948), .012, .012, 6, caps=True)


def _fender(s: _Surfaces, x: float, start: float, end: float, side: int) -> None:
    paint = s[_PAINT]
    lo, hi = _depth(0., side, .82, .9)
    # Abertura real na saia: o arco une a chapa externa ao interior da caixa de roda.
    arc = [(x - .414*cos(i*pi/12), .36 + .414*sin(i*pi/12)) for i in range(13)]
    paint.block(start, arc[0][0], .36, .856, lo, hi, .83)
    paint.block(arc[-1][0], end, .36, .856, lo, hi, .83)
    for (a, y), (b, h) in zip(arc, arc[1:]):
        face = ((a, y, side*.9), (b, h, side*.9), (b, .856, side*.9), (a, .856, side*.9))
        paint.polygon(face if side > 0 else face[::-1], .87)
        if x < 0:
            inner = [(u, v, side*.82) for u, v, _ in face]
            paint.polygon(inner[::-1] if side > 0 else inner, .68)
        paint.polygon(((a, y, lo), (b, h, lo), (b, h, hi), (a, y, hi)), .58)
        _tube(paint, (a, y, side*.901), (b, h, side*.901), .016, .016, 6)
    _wheel(s, x, side)


def _chassis(s: _Surfaces) -> None:
    rubber, steel, iron = s[_BLACK], s[_STEEL], s[_IRON]
    for x in (-1.035, 2.225):
        _tube(rubber, (x, .36, -.71), (x, .36, .71), .074, .074, 10, .55)
    for side in (-1, 1):
        iron.block(-1.68, 2.79, .286, .484, *_depth(0., side, .378, .485), .54)
        _fender(s, -1.035, -1.63, .504, side)
        _fender(s, 2.225, 1.79, 2.744, side)
        rubber.block(-1.513, -1.482, .18, .493, *_depth(0., side, .653, .885), .65)
        iron.block(.585, 1.747, .293, .354, *_depth(0., side, .72, .955), .77)
        for z in (.88, .911, .942):
            rubber.block(.608, 1.72, .354, .362, *_depth(0., side, z-.006, z+.006))
    for a, b in ((-1.75, -1.613), (2.726, 2.85)):
        steel.block(a, b, .315, .48, -.926, .926, .88)
        rubber.block(a+.005, b-.005, .48, .51, -.903, .903)


def _bed(s: _Surfaces) -> None:
    paint, rubber, steel = s[_PAINT], s[_BLACK], s[_STEEL]
    paint.block(-1.619, .5, .473, .666, -.63, .63, .64)
    for side in (-1, 1):
        span = _depth(0., side, .63, .82)
        paint.block(-1.619, -1.47, .475, .666, *span, .72)
        paint.block(-.6, .5, .475, .666, *span, .72)
        # Caixa oca: o pneu sobe acima do assoalho da caçamba.
        cover = ((-1.47, .666), (-1.331, .82), (-.739, .82), (-.6, .666))
        for (a, y), (b, h) in zip(cover, cover[1:]):
            paint.polygon(((a, y, span[0]), (a, y, span[1]), (b, h, span[1]), (b, h, span[0])), .76)
        inside = [(x, y, side*.63) for x, y in cover]
        paint.polygon(inside if side > 0 else inside[::-1], .68)
        paint.block(-1.63, .504, .856, 1.143, *_depth(0., side, .82, .9))
        steel.block(-1.65, .51, 1.143, 1.165, *_depth(0., side, .798, .911), .91)
        rubber.block(-1.663, -1.626, .57, 1.093, *_depth(0., side, .725, .894))
        s[_OXIDE].block(-1.682, -1.663, .59, 1.076, *_depth(0., side, .739, .88))
        s[_IVORY].block(-1.686, -1.682, .677, .766, *_depth(0., side, .746, .873))
    paint.block(.448, .504, .662, 1.143, -.82, .82, .84)
    paint.block(-1.639, -1.568, .506, 1.14, -.82, .82)
    rubber.block(-1.652, -1.639, .974, 1.06, -.128, .128)
    steel.block(-1.673, -1.651, 1.017, 1.038, -.101, .101)
    for i in range(-5, 6):
        paint.block(-1.563, .446, .666, .683, i*.11-.021, i*.11+.021, .81)
    # Estojo junto à tampa, no alcance da interação da caçamba.
    iron = s[_IRON]
    iron.block(-1.519, -.987, .683, 1.023, -.491, .491, .8)
    rubber.block(-1.526, -.98, 1.023, 1.045, -.498, .498)
    iron.block(-1.522, -.984, 1.045, 1.096, -.494, .494)
    for side in (-1, 1):
        steel.block(-1.541, -1.515, .968, 1.076, *_depth(0., side, .312, .373))
        iron.block(-1.31, -1.248, 1.096, 1.131, *_depth(0., side, .112, .134))
    rubber.block(-1.31, -1.248, 1.131, 1.157, -.134, .134)


def _nose(s: _Surfaces) -> None:
    paint, rubber, steel = s[_PAINT], s[_BLACK], s[_STEEL]
    rubber.block(1.79, 2.731, .43, 1.03, -.631, .631, .54)
    rubber.block(1.791, 1.809, .54, .85, -.81, .81, .62)
    paint.block(1.79, 2.744, .856, 1.035, -.9, .9)
    _profile(paint, ((1.8, 1.035), (2.752, 1.035), (2.732, 1.102), (1.8, 1.183)), -.89, .89)
    _profile(paint, ((1.896, 1.151), (2.671, 1.102), (2.596, 1.135), (1.896, 1.198)), -.567, .567)
    rubber.block(2.732, 2.762, .508, 1.036, -.895, .895)
    for i in range(5):
        y = .565 + .103*i
        steel.block(2.76, 2.787, y, y+.022, -.506, .506, .83)
    for side in (-1, 1):
        steel.block(2.76, 2.789, .652, 1.008, *_depth(0., side, .515, .875))
        rubber.block(2.787, 2.798, .669, .987, *_depth(0., side, .529, .861))
        s[_IVORY].block(2.797, 2.812, .781, .967, *_depth(0., side, .543, .848))
        s[_OXIDE].block(2.797, 2.81, .688, .758, *_depth(0., side, .543, .848))
        for z in (.485, .238):
            steel.block(2.761, 2.778, .557, 1.002, *_depth(0., side, z, z+.021), .76)


def _door(s: _Surfaces, side: int) -> None:
    paint, rubber, steel, vinyl = s[_PAINT], s[_BLACK], s[_STEEL], s[_VINYL]
    skin = _depth(0., side, .796, .887)
    rubber.block(.54, 1.797, .38, 1.181, *skin, .64)
    paint.block(.55, 1.783, .393, 1.182, *_depth(0., side, .855, .9))
    vinyl.block(.647, 1.773, .588, 1.196, *_depth(0., side, .777, .807), .83)
    vinyl.block(.907, 1.422, .858, .914, *_depth(0., side, .699, .778))
    rubber.block(1.315, 1.51, 1.003, 1.066, *_depth(0., side, .762, .778))
    steel.block(1.338, 1.493, 1.03, 1.049, *_depth(0., side, .75, .762))
    rubber.block(.69, .899, 1.006, 1.073, *_depth(0., side, .897, .913))
    steel.block(.697, .89, 1.04, 1.067, *_depth(0., side, .913, .939))
    # Pestana, pino da trava e canaleta do quebra-vento.
    rubber.block(.63, 1.88, 1.182, 1.221, *_depth(0., side, .787, .89))
    _tube(steel, (.788, 1.21, side*.81), (.788, 1.27, side*.81), .007, .01, 8, caps=True)
    rubber.block(1.575, 1.594, 1.218, 1.817, *_depth(0., side, .829, .865))
    _tube(steel, (1.718, 1.123, side*.891), (1.796, 1.315, side*.95), .016, .016, 8)
    rubber.block(1.753, 1.84, 1.284, 1.485, *_depth(0., side, .907, .975))
    steel.block(1.747, 1.753, 1.3, 1.467, *_depth(0., side, .916, .967))
    for a, b in ((-1.605, .49), (.559, 1.775), (1.802, 2.721)):
        rubber.block(a, b, .872, .915, *_depth(0., side, .9, .914))
        steel.block(a, b, .902, .91, *_depth(0., side, .914, .918), .86)
    # Desgaste localizado da pintura nas quinas baixas, não uma faixa de ferrugem.
    for a, y, length in ((-.492, .391, .24), (.114, .48, .12), (.59, .431, .175), (1.61, .398, .14)):
        chip = ((a, y, side*.901), (a+length, y+.009, side*.901), (a+.027, y+.018, side*.901))
        s[_OXIDE].polygon(chip if side > 0 else chip[::-1], .74)


def _cab(s: _Surfaces) -> None:
    paint, rubber, vinyl = s[_PAINT], s[_BLACK], s[_VINYL]
    rubber.block(.537, 1.806, .397, .541, -.819, .819, .62)
    paint.block(.539, .632, .531, 1.292, -.847, .847, .81)
    paint.block(.539, .633, 1.769, 1.838, -.847, .847)
    _profile(paint, ((.516, 1.827), (1.689, 1.827), (1.647, 1.903), (.597, 1.922)), -.888, .888)
    vinyl.block(.615, 1.632, 1.801, 1.827, -.816, .816, .73)
    for side in (-1, 1):
        _door(s, side)
        paint.block(.539, .728, 1.18, 1.835, *_depth(0., side, .702, .874))
        rubber.block(.704, .747, 1.218, 1.809, *_depth(0., side, .779, .871))
        rubber.block(.63, 1.663, 1.791, 1.833, *_depth(0., side, .785, .872))
        _profile(paint, ((1.848, 1.162), (1.941, 1.162), (1.662, 1.84), (1.569, 1.84)),
                 *_depth(0., side, .774, .882))
        _profile(rubber, ((1.808, 1.199), (1.861, 1.199), (1.609, 1.812), (1.556, 1.812)),
                 *_depth(0., side, .757, .852))
    for z in (-.673, .05):
        _tube(rubber, (1.919, 1.175, z), (1.896, 1.238, z+.254), .008, .008, 6)
        _tube(rubber, (1.894, 1.229, z-.021), (1.883, 1.256, z+.602), .011, .011, 6, caps=True)
    # Banco inteiriço: encosto inclinado e gomos separados no assento.
    vinyl.block(.703, 1.31, .54, .702, -.716, .716, .74)
    for i in range(9):
        z = (i-4)*.16
        _profile(vinyl, ((.774, .701), (1.328, .701), (1.37, .767), (1.331, .818), (.81, .789)),
                 z-.079, z+.079, .91)
        _profile(vinyl, ((.728, .717), (.916, .717), (.827, 1.331), (.701, 1.349), (.671, 1.292)),
                 z-.079, z+.079)


def _steering(s: _Surfaces) -> None:
    rubber, vinyl, iron = s[_BLACK], s[_VINYL], s[_IRON]
    hub = (1.436, 1.168, .422)
    _tube(rubber, (1.72, 1.026, .422), hub, .056, .046, 12)
    _tube(vinyl, hub, (1.4, 1.186, .422), .068, .063, 16, caps=True)
    # Aro contínuo no plano normal à coluna, sem quinas entre segmentos.
    for i in range(33):
        a = tau*(i % 32)/32
        radial = (.4472136*cos(a), .8944272*cos(a), sin(a))
        p = tuple(c + .193*d for c, d in zip(hub, radial))
        if i in (6, 16, 26):
            _tube(iron, hub, p, .028, .013, 8)
        for j in range(9):
            b = tau*(j % 8)/8
            n = tuple(r*cos(b) + t*sin(b) for r, t in zip(radial, (.8944272, -.4472136, 0.)))
            q = rubber.vertex(tuple(c + .017*d for c, d in zip(p, n)), n, (.193*tau*i/32, .017*tau*j/8), .93)
            if i and j:
                rubber.quad(q-10, q-1, q, q-9)


def _dashboard(s: _Surfaces) -> None:
    rubber, vinyl, steel = s[_BLACK], s[_VINYL], s[_STEEL]
    _profile(vinyl, ((1.653, .846), (1.852, .846), (1.916, 1.195), (1.703, 1.206), (1.653, 1.152)),
             -.794, .794, .84)
    rubber.block(1.612, 1.798, 1.06, 1.25, .177, .678)
    for z, radius in ((.275, .047), (.424, .079), (.573, .047)):
        _tube(steel, (1.612, 1.155, z), (1.599, 1.155, z), radius, radius, 20, caps=True)
        _tube(rubber, (1.598, 1.155, z), (1.596, 1.155, z), radius-.006, radius-.006, 20, caps=True)
        _tube(s[_IVORY], (1.593, 1.155, z), (1.593, 1.155+.36*radius, z+.68*radius), .004, .001, 6)
    # Rádio de dois botões, régua de sintonia, teclas e grelha do passageiro.
    rubber.block(1.624, 1.654, .976, 1.102, -.154, .141)
    s[_IVORY].block(1.62, 1.624, 1.046, 1.074, -.09, .08, .7)
    for z in (-.121, .108):
        _tube(steel, (1.624, 1.042, z), (1.598, 1.042, z), .019, .021, 12, caps=True)
    for i in range(5):
        vinyl.block(1.611, 1.624, .998, 1.02, -.091+i*.036, -.061+i*.036)
        rubber.block(1.641, 1.653, 1.051+i*.017, 1.06+i*.017, -.69, -.237)
    _tube(steel, (1.547, .535, .049), (1.413, .947, .049), .018, .012, 8)
    _tube(rubber, (1.42, .912, .049), (1.401, .98, .049), .03, .041, 12, caps=True)
    _tube(s[_IRON], (1.596, 1.811, 0.), (1.535, 1.701, 0.), .012, .012, 8)
    rubber.block(1.507, 1.551, 1.634, 1.712, -.127, .127)
    steel.block(1.503, 1.507, 1.642, 1.704, -.118, .118)
    _steering(s)


def meshes(make_mesh: _Baker[_Mesh], layers: Mapping[str, int]) -> list[_Mesh]:
    """Uma malha opaca por material, na ordem de LAYERS."""
    surfaces = {name: _Surface() for name in LAYERS}
    _chassis(surfaces)
    _bed(surfaces)
    _nose(surfaces)
    _cab(surfaces)
    _dashboard(surfaces)
    return [_mesh(make_mesh, surface, layers[name]) for name, surface in surfaces.items()]


def glazing(make_mesh: _Baker[_Mesh]) -> _Mesh:
    """Unir a windows antes do deslocamento de índices. Não são portais de luz da casa."""
    glass = _Surface()
    for side in (-1, 1):
        z = side*.846
        pane = ((.726, 1.204, z), (1.88, 1.204, z), (1.625, 1.815, z), (.726, 1.815, z))
        glass.polygon(pane if side > 0 else pane[::-1], along=(side, 0., 0.))
    glass.polygon(((.588, 1.279, -.724), (.588, 1.279, .724),
                   (.588, 1.788, .724), (.588, 1.788, -.724)))
    glass.polygon(((1.902, 1.177, .809), (1.902, 1.177, -.809),
                   (1.633, 1.839, -.809), (1.633, 1.839, .809)))
    glass.uv = [(u, -v) for u, v in glass.uv]
    return _mesh(make_mesh, glass, 0)
