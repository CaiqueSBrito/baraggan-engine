"""Construções de cenário: volumes sem interior, vistas da rua.

Cada peça nasce num referencial próprio, com a frente em -Z, e `place` a leva ao lote em quartos de volta.
Lotes base ficam sempre visíveis; `DETAIL` só aparece de perto e `COARSE` só de longe."""
from collections import defaultdict
from math import ceil, cos, hypot, pi, sin, tau
from random import Random

import grounds
from grounds import _Surface, _canopy, _leaf, _tube, _tuft


OCCLUDER, DETAIL, COARSE = 1, 4, 16
MATERIALS = {
    # A própria cor da camada é a luz emitida: não gasta uma camada auxiliar.
    'window_glow': {'color': [255, 186, 104], 'roughness': .5, 'metalness': 0, 'emission': True},
}
KINDS = {'casa': 'Casa', 'predio': 'Prédio', 'comercio': 'Comércio', 'galpao': 'Galpão',
         'igreja': 'Igreja', 'praca': 'Praça'}
# Menor lado e menor altura em que a fachada de cada tipo cabe, em metros.
LEAST = {'casa': (4, 2.5), 'predio': (6, 5), 'comercio': (5, 3), 'galpao': (8, 4.5), 'igreja': (8, 4.5), 'praca': (6, 0)}
COLORS = {'limewash': 'Cal', 'sage': 'Sálvia', 'paint_moss': 'Musgo', 'paint_slate': 'Ardósia',
          'paint_ochre': 'Ocre', 'paint_rose': 'Rosa', 'paint_blue': 'Azul'}
_CONCRETE, _CLAY, _IRON, _LEAF, _EARTH = (grounds._CONCRETE, grounds._CLAY, grounds._IRON, grounds._LEAF,
                                          grounds._EARTH)
_DARK, _WOOD, _GLOW, _BOARD = 'frame_recess', 'frame_walnut', 'window_glow', 'interior_worktop'
_LIT = .3  # Parcela das janelas acesas.
_FENCE = 1.2, 9.  # Recuos em que a casa ganha muro na calçada.


class Model:
    """Superfícies por (sinalizadores, material)."""

    def __init__(self):
        self.surfaces = defaultdict(_Surface)

    def __getitem__(self, material):
        return self.surfaces[0, material]

    def layer(self, flags):
        return _Layer(self.surfaces, flags)


class _Layer:
    def __init__(self, surfaces, flags):
        self.surfaces, self.flags = surfaces, flags

    def __getitem__(self, material):
        return self.surfaces[self.flags, material]


def turned(x, z, turn):
    """Gira um ponto em quartos de volta: a frente -Z vai para +X, +Z e -X; fração gira por cos e sin."""
    if turn == int(turn):
        return ((x, z), (-z, x), (-x, -z), (z, -x))[int(turn) % 4]
    c, s = cos(turn*pi/2), sin(turn*pi/2)
    return x*c-z*s, x*s+z*c


def place(target, model, x, z, turn=0, y=0.):
    """Leva a peça ao ponto (x, z), girada `turn` quartos de volta e elevada `y`."""
    for key, source in model.surfaces.items():
        out = target.surfaces[key]
        base = len(out.positions)
        for px, py, pz in source.positions:
            u, v = turned(px, pz, turn)
            out.positions.append((x+u, y+py, z+v))
        for nx, ny, nz in source.normals:
            u, v = turned(nx, nz, turn)
            out.normals.append((u, ny, v))
        out.uv.extend(source.uv)
        out.ao.extend(source.ao)
        out.faces.extend((a+base, b+base, c+base) for a, b, c in source.faces)


def world_box(box, x, z, turn):
    """Caixa local (x0, x1, y0, y1, z0, z1) no referencial do bairro."""
    x0, x1, y0, y1, z0, z1 = box
    (a, c), (b, d) = turned(x0, z0, turn), turned(x1, z1, turn)
    return x+min(a, b), x+max(a, b), y0, y1, z+min(c, d), z+max(c, d)


def oriented(box, x, z, turn):
    """Caixa local no bairro: centro, medidas e eixo X (cos, sin) quando o giro é fracionário."""
    if turn == int(turn):
        x0, x1, y0, y1, z0, z1 = world_box(box, x, z, turn)
        return dict(center=[(x0+x1)/2, (y0+y1)/2, (z0+z1)/2], size=[x1-x0, y1-y0, z1-z0], axis=[1., 0.])
    x0, x1, y0, y1, z0, z1 = box
    u, v = turned((x0+x1)/2, (z0+z1)/2, turn)
    return dict(center=[x+u, (y0+y1)/2, z+v], size=[x1-x0, y1-y0, z1-z0], axis=[cos(turn*pi/2), sin(turn*pi/2)])


def floor(s, x0, x1, z0, z1, *, y=0., ao=1., sample=0.):
    """Chão plano dividido em passos de `sample` metros, para receber a luz indireta."""
    nx, nz = (max(1, ceil((x1-x0)/sample)), max(1, ceil((z1-z0)/sample))) if sample else (1, 1)
    base = len(s.positions)
    for j in range(nz+1):
        z = z0+(z1-z0)*j/nz
        for i in range(nx+1):
            x = x0+(x1-x0)*i/nx
            shade = ao-.05*(.5+.5*sin(x*.83+z*.38)*cos(z*.67-x*.4)) if sample else ao
            q = s.vertex((x, y, z), (0., 1., 0.), (x, -z), shade)
            if i and j:
                a = base+(j-1)*(nx+1)+i-1
                s.quad(a, q-1, q, a+1)


def _sheet(s, length, y0, y1, *, cell=1.7, x=0.):
    """Parede em z = 0 virada para -Z, dividida para receber a luz indireta."""
    nu, nv = max(1, ceil(length/cell)), max(1, ceil((y1-y0)/cell))
    base = len(s.positions)
    for j in range(nv+1):
        y = y0+(y1-y0)*j/nv
        for i in range(nu+1):
            u = x+length*(.5-i/nu)
            q = s.vertex((u, y, 0.), (0., 0., -1.), (-u, y), .8+.16*min(1., y/1.4))
            if i and j:
                a = base+(j-1)*(nu+1)+i-1
                s.quad(a, a+1, q, q-1)


def _panel(s, u, v, w, h, inner, outer, ao=1.):
    s.block(u-w/2, u+w/2, v, v+h, -outer, -inner, ao)


def _pane(s, u, v, w, h, out=.014, ao=1.):
    a, b = u-w/2, u+w/2
    s.polygon(((b, v, -out), (a, v, -out), (a, v+h, -out), (b, v+h, -out)), ao)


def _window(m, rng, u, sill, w, h, *, shutters=None, lit=True):
    detail = m.layer(DETAIL)
    glow = lit and rng.random() < _LIT
    _pane(m[_GLOW if glow else _DARK], u, sill, w, h, ao=1. if glow else .8)
    for side in (-1, 1):
        _panel(detail[_CONCRETE], u+side*(w/2+.055), sill, .11, h, .0, .05)
        if shutters:
            # Folha aberta contra a parede, com as réguas visíveis de perto.
            at = u+side*(w/2+.13+w*.24)
            _panel(m[shutters], at, sill-.02, w*.46, h+.04, .0, .045)
            for i in range(int(h/.16)):
                _panel(detail[shutters], at, sill+.05+.16*i, w*.38, .05, .045, .062, .86)
    _panel(m[_CONCRETE], u, sill-.09, w+.26, .09, .0, .11)
    _panel(detail[_CONCRETE], u, sill+h, w+.22, .12, .0, .06)
    _panel(detail[_WOOD], u, sill, .055, h, .014, .038)
    _panel(detail[_WOOD], u, sill+h*.62, w, .05, .014, .036)


def _door(m, u, w, h, *, step=True):
    detail = m.layer(DETAIL)
    _pane(m[_WOOD], u, .02, w, h, ao=.82)
    for side in (-1, 1):
        _panel(detail[_CONCRETE], u+side*(w/2+.07), 0., .14, h+.14, .0, .06)
        for v in (.24, h*.52):
            _panel(detail[_WOOD], u+side*w*.235, v, w*.36, h*.38, .014, .034, .9)
    _panel(detail[_CONCRETE], u, h, w+.28, .14, .0, .06)
    _panel(detail['brass'], u+w*.38, 1.02, .05, .13, .014, .06)
    if step:
        _panel(m[_CONCRETE], u, 0., w+.5, .13, .0, .42, .9)


def _bays(length, pitch):
    count = max(1, round(length/pitch))
    return count, [(i+.5)*length/count-length/2 for i in range(count)], length/count


def _tiles(m, x0, x1, eave, ridge, z0, z1, wall=None):
    """Água de telha entre o beiral (z0, eave) e a cumeeira (z1, ridge), em fiadas sobrepostas."""
    clay, detail = m[_CLAY], m.layer(DETAIL)[_CLAY]
    run, rise = z1-z0, ridge-eave
    count = max(2, round(hypot(run, rise)/.42))
    middle = (x0+x1)/2
    sign = 1 if run > 0 else -1

    def strip(s, a, b, ao):
        for lo, hi in ((x0, middle), (middle, x1)):
            points = (lo, *a), (hi, *a), (hi, *b), (lo, *b)
            s.polygon([(x, y, z) for x, y, z in (points[::-1] if sign > 0 else points)], ao, along=(1., 0., 0.))

    for i in range(count):
        a, b = i/count, (i+1)/count
        low, high = (eave+rise*a+.05, z0+run*a), (eave+rise*b+.012, z0+run*b)
        strip(clay, low, high, .88+.1*((i*7) % 5)/4)
        strip(clay, (low[0]-.05, low[1]), low, .6)
    # Rolos entre as fiadas dão o relevo da telha perto da câmera.
    rows = max(1, round((x1-x0)/.62))
    for i in range(rows+1):
        x = x0+(x1-x0)*i/rows
        _tube(detail, (x, eave+.045, z0), (x, ridge+.045, z1), .045, .045, 4, .84)


def _gable(m, w, d, top, rise, color):
    eave, side = .42, .28
    x0, x1 = -w/2-side, w/2+side
    drop = rise*eave/(d/2)
    for sign in (-1, 1):
        _tiles(m, x0, x1, top-drop, top+rise, sign*(d/2+eave), 0.)
        soffit = [(x0, top-drop, sign*(d/2+eave)), (x1, top-drop, sign*(d/2+eave)), (x1, top-.01, sign*d/2),
                  (x0, top-.01, sign*d/2)]
        m[_DARK].polygon(soffit if sign < 0 else soffit[::-1], .6)
        _tube(m.layer(DETAIL)[_IRON], (x0, top-drop+.02, sign*(d/2+eave+.05)), (x1, top-drop+.02, sign*(d/2+eave+.05)),
              .07, .07, 6, .8)
        triangle = [(sign*w/2, top, d/2), (sign*w/2, top, -d/2), (sign*w/2, top+rise, 0.)]
        m[color].polygon(triangle if sign > 0 else [triangle[1], triangle[0], triangle[2]], .9)
        under = [(sign*w/2, top-.01, -d/2), (sign*w/2, top+rise-.02, 0.), (sign*(w/2+side), top+rise-.02, 0.),
                 (sign*(w/2+side), top-.01, -d/2)]
        back = [(x, y, -z) for x, y, z in under]
        m[_DARK].polygon(under if sign > 0 else under[::-1], .6)
        m[_DARK].polygon(back[::-1] if sign > 0 else back, .6)
    _tube(m[_CLAY], (x0, top+rise+.04, 0.), (x1, top+rise+.04, 0.), .11, .11, 6, .95, caps=True)


def _flat(m, w, d, top, color, parapet):
    """Laje com platibanda."""
    detail = m.layer(DETAIL)
    m[_CONCRETE].polygon(((-w/2, top, d/2), (w/2, top, d/2), (w/2, top, -d/2), (-w/2, top, -d/2)), .8)
    t = .16
    for x0, x1, z0, z1 in ((-w/2, w/2, -d/2, -d/2+t), (-w/2, w/2, d/2-t, d/2),
                           (-w/2, -w/2+t, -d/2+t, d/2-t), (w/2-t, w/2, -d/2+t, d/2-t)):
        m[color].block(x0, x1, top, top+parapet, z0, z1, .93)
        detail[_CONCRETE].block(x0-.05, x1+.05, top+parapet, top+parapet+.07, z0-.05, z1+.05)


def _antenna(m, x, y, z, height):
    iron = m.layer(DETAIL)[_IRON]
    _tube(iron, (x, y, z), (x, y+height, z), .018, .012, 5)
    for i, reach in enumerate((.52, .44, .36, .28)):
        _tube(iron, (x-reach, y+height-.08, z-.3+.2*i), (x+reach, y+height-.08, z-.3+.2*i), .008, .008, 4)
    _tube(iron, (x, y+height-.08, z-.36), (x, y+height-.08, z+.36), .01, .01, 4)


def _side(m, target, w, d, turn):
    """Encaixa uma fachada desenhada em z = 0 no lado `turn` do volume."""
    reach = d/2 if turn % 2 == 0 else w/2
    x, z = turned(0., -reach, turn)
    place(target, m, x, z, turn)


def _shell(m, w, h, d, color, flags=OCCLUDER):
    """Paredes lisas num lote próprio: a caixa delas esconde o que está atrás."""
    for turn in range(4):
        wall = Model()
        _sheet(wall.layer(flags)[color], w if turn % 2 == 0 else d, 0., h)
        _side(wall, m, w, d, turn)


def _house(m, rng, w, h, d, color, entrance):
    floors = max(1, round(h/3.05))
    rise = min(2.6, d*rng.uniform(.17, .23))
    shutters = rng.choice((None, 'paint_moss', 'paint_moss', _BOARD)) if color != 'paint_moss' else _BOARD
    _shell(m, w, h, d, color)
    storey = h/floors
    for turn in range(4):
        face = Model()
        length = w if turn % 2 == 0 else d
        _panel(face[_CONCRETE], 0., 0., length+.08, .38, .0, .04, .82)
        _, at, pitch = _bays(length, 3.1)
        front = turn == 0
        for level in range(floors):
            for u in at:
                if front and not level and u == entrance:
                    _door(face, u, 1.02, 2.14)
                elif turn % 2 == 0 or rng.random() < .55:
                    width = min(pitch*.44, 1.35)
                    _window(face, rng, u, level*storey+.95, width, min(1.35, storey-1.4),
                            shutters=shutters if front else None)
        if front and floors > 1 and rng.random() < .6:
            # Telhadinho corrido sobre o térreo, como na casa de referência.
            porch = Model()
            _tiles(porch, -length/2-.1, length/2+.1, storey-.38, storey+.02, -1.15, 0.)
            place(face, porch, 0., 0.)
            for u in (-length/2+.1, length/2-.1):
                face[_CONCRETE].block(u-.09, u+.09, 0., storey-.34, -1.08, -.9, .9)
        elif front:
            _panel(face[_CLAY], entrance, 2.42, 1.9, .07, .0, .85, .9)
        _side(face, m, w, d, turn)
    _gable(m, w, d, h, rise, color)
    x = w*rng.uniform(-.32, .32)
    m[color].block(x-.3, x+.3, h+rise*.4, h+rise+.55, d*.12, d*.12+.5, .92)
    m[_CONCRETE].block(x-.37, x+.37, h+rise+.55, h+rise+.64, d*.12-.07, d*.12+.57)
    if rng.random() < .6:
        _antenna(m, -x*.8, h+rise, .1, 1.7)


def _block(m, rng, w, h, d, color):
    floors = max(2, round(h/2.95))
    storey = h/floors
    _shell(m, w, h, d, color)
    trim = _CONCRETE if color != 'limewash' else 'sage'
    balconies = rng.random() < .7
    for turn in range(4):
        face = Model()
        detail = face.layer(DETAIL)
        length = w if turn % 2 == 0 else d
        count, at, pitch = _bays(length, 2.9)
        front = turn == 0
        _panel(face[_CONCRETE], 0., 0., length+.08, .6, .0, .05, .82)
        for level in range(1, floors):
            _panel(face[trim], 0., level*storey-.1, length+.1, .16, .0, .07, .95)
        for level in range(floors):
            for i, u in enumerate(at):
                if front and not level and i == count//2:
                    _door(face, u, 1.6, 2.3)
                    _panel(face[_CONCRETE], u, 2.55, 2.8, .14, .0, 1.1)
                    continue
                balcony = front and level and balconies and (i+count) % 2
                sill = level*storey+(.12 if balcony else .95)
                _window(face, rng, u, sill, pitch*(.5 if balcony else .42), storey-(.85 if balcony else 1.55))
                if balcony:
                    base = level*storey
                    _panel(face[_CONCRETE], u, base-.1, pitch*.82, .14, .0, .95, .85)
                    for v in (.5, .98):
                        detail[_IRON].block(u-pitch*.41, u+pitch*.41, base+v, base+v+.035, -.94, -.9)
                    for k in range(9):
                        x = u+pitch*(-.41+.82*k/8)
                        _tube(detail[_IRON], (x, base+.04, -.92), (x, base+1., -.92), .012, .012, 4)
        _side(face, m, w, d, turn)
    _flat(m, w, d, h, color, .75)
    x, z = w*rng.uniform(-.2, .2), d*.18
    m[color].block(x-1.4, x+1.4, h, h+2.1, z-1.1, z+1.1, .9)
    _tube(m[_CONCRETE], (x, h+2.1, z), (x, h+3.2, z), .8, .8, 12, .9, caps=True)
    _antenna(m, x+1.1, h+2.1, z, 2.4)


def _store(m, rng, w, h, d, color):
    _shell(m, w, h, d, color)
    floors = max(1, round(h/3.6))
    ground = h/floors
    for turn in range(4):
        face = Model()
        detail = face.layer(DETAIL)
        length = w if turn % 2 == 0 else d
        count, at, pitch = _bays(length, 3.4)
        if turn == 0:
            awning = rng.choice(('paint_moss', _CLAY, 'paint_ochre', 'paint_slate'))
            lit = rng.randrange(count) if rng.random() < .5 else -1
            for i, u in enumerate(at):
                width = pitch*.8
                if i == lit:
                    _pane(face[_GLOW], u, .5, width, 2.05)
                    for k in range(1, 4):
                        _panel(detail[_WOOD], u-width/2+width*k/4, .5, .06, 2.05, .014, .05)
                    _panel(face[_WOOD], u, .12, width, .38, .0, .06)
                else:
                    _pane(face[_IRON], u, .1, width, 2.5, ao=.72)
                    for k in range(17):
                        _panel(detail[_IRON], u, .12+.145*k, width, .1, .014, .045, .82)
                _panel(face[_CONCRETE], u-pitch/2+pitch*.05, 0., pitch*.1, 2.7, .0, .06, .92)
            # Toldo inclinado com saia, e a faixa do letreiro acima.
            for a, b, ao in (((2.95, -.02), (2.5, -1.15), .95), ((2.5, -1.15), (2.28, -1.15), .8)):
                quad = [(-length*.47, *a), (length*.47, *a), (length*.47, *b), (-length*.47, *b)]
                face[awning].polygon(quad, ao)
                face[awning].polygon(quad[::-1], ao*.6)
            _panel(face[_BOARD], 0., 3.02, length*.86, .52, .0, .09, .9)
            _panel(detail['brass'], 0., 3.24, length*.5, .08, .09, .11)
        else:
            _panel(face[_CONCRETE], 0., 0., length+.08, .38, .0, .04, .82)
        for level in range(floors):
            if turn == 0 and not level:
                continue
            for u in at:
                if turn % 2 == 0 or rng.random() < .5:
                    _window(face, rng, u, level*ground+1.1, pitch*.4, 1.3)
        _side(face, m, w, d, turn)
    _flat(m, w, d, h, color, .95)


def _shed(m, rng, w, h, d, color):
    _shell(m, w, h, d, color)
    for turn in range(4):
        face = Model()
        detail = face.layer(DETAIL)
        length = w if turn % 2 == 0 else d
        count, at, pitch = _bays(length, 4.)
        for i in range(count+1):
            _panel(face[_CONCRETE], -length/2+i*pitch, 0., .32, h, .0, .1, .9)
        gate = min(4.2, length*.5)
        if turn == 0:
            _pane(face[_IRON], 0., .05, gate, 3.7, out=.03, ao=.75)
            for k in range(19):
                _panel(detail[_IRON], -gate/2+gate*k/18, .05, .05, 3.7, .03, .06, .85)
        for u in at:
            if turn or abs(u) > gate/2+pitch*.3:
                _window(face, rng, u, h-1.5, pitch*.62, .8, lit=False)
        _side(face, m, w, d, turn)
    _gable(m, w, d, h, d*.13, color)


def _church(m, rng, w, h, d, color):
    """Nave com frontão, torre sineira ao lado da porta e escadaria."""
    tower = min(3.4, w*.3)
    nave, depth = w-tower, d-1.4
    body = Model()
    _shell(body, nave, h, depth, color)
    # O telhado corre da frente ao fundo: a nave é montada de lado e girada.
    roof = Model()
    _gable(roof, depth, nave, h, nave*.36, color)
    place(body, roof, 0., 0., 1)
    for turn in range(4):
        face = Model()
        length = nave if turn % 2 == 0 else depth
        _panel(face[_CONCRETE], 0., 0., length+.08, .5, .0, .06, .82)
        if turn == 0:
            _door(face, 0., 1.9, 3.1, step=False)
            ring = [(.72*cos(i*tau/16), h+.35+.72*sin(i*tau/16)) for i in range(16)]
            face[_GLOW].polygon([(x, y, -.05) for x, y in reversed(ring)])
            for (a, b), (c, e) in zip(ring, ring[1:]+ring[:1]):
                _tube(face[_CONCRETE], (a, b, -.05), (c, e, -.05), .08, .08, 5)
            for k in range(4):
                x, y = .7*cos(k*tau/8), .7*sin(k*tau/8)
                _tube(face.layer(DETAIL)[_WOOD], (-x, h+.35-y, -.06), (x, h+.35+y, -.06), .025, .025, 4)
        elif turn != 2:
            for u in _bays(length, 3.4)[1]:
                _window(face, rng, u, 1.7, .8, h-3.)
        _side(face, body, nave, depth, turn)
    place(m, body, tower/2, .7)
    top, x = h*1.75, -w/2+tower/2
    spire = Model()
    _shell(spire, tower, top, tower, color, 0)  # Mais alta que a nave: juntas, a caixa esconderia o céu.
    for turn in range(4):
        face = Model()
        for y in (h*.55, h):
            _panel(face[_CONCRETE], 0., y, tower+.16, .18, .0, .08)
        _pane(face[_DARK], 0., top-2.2, tower*.42, 1.6, ao=.5)
        for side in (-1, 1):
            _panel(face[_CONCRETE], side*tower*.25, top-2.3, .14, 1.8, .0, .07)
        _panel(face[_CONCRETE], 0., top-.12, tower+.3, .22, .0, .15)
        _side(face, spire, tower, tower, turn)
        a, b = turned(-tower/2-.15, -tower/2-.15, turn), turned(tower/2+.15, -tower/2-.15, turn)
        spire[_CLAY].polygon(((b[0], top+.1, b[1]), (a[0], top+.1, a[1]), (0., top+tower*.95, 0.)), .92)
    peak = top+tower*.95
    _tube(spire[_IRON], (0., peak-.1, 0.), (0., peak+1.2, 0.), .05, .04, 6)
    _tube(spire[_IRON], (-.36, peak+.8, 0.), (.36, peak+.8, 0.), .04, .04, 6, caps=True)
    place(m, spire, x, -d/2+1.4+tower/2)
    for i in range(3):
        m[_CONCRETE].block(tower/2-1.9+.2*i, tower/2+1.9-.2*i, .14*i, .14*(i+1), -d/2+.35*i, -d/2+1.42, .9)


def _garden(identifier, w, d):
    """Copas e bancos da praça, os mesmos na malha e na colisão."""
    rng = Random(f'praca/{identifier}')
    trees, benches = [], []
    for x in range(max(1, int(w//7))):
        for z in range(max(1, int(d//7))):
            u, v = (x+.5)*w/max(1, int(w//7))-w/2, (z+.5)*d/max(1, int(d//7))-d/2
            if min(abs(u), abs(v)) > 2. and hypot(u, v) > 4.5:
                trees.append((u+rng.uniform(-.8, .8), v+rng.uniform(-.8, .8), rng.uniform(5.2, 7.2)))
    for turn in range(4):
        u, v = turned(1.9, -min(w, d)*.32, turn)
        benches.append((u, v, turn))
    return trees, benches


def _plaza(m, rng, identifier, w, d):
    lawn = m[_LEAF]
    for a, b in ((-1, -1), (-1, 1), (1, -1), (1, 1)):
        floor(lawn, *sorted((a*1.3, a*w/2)), *sorted((b*1.3, b*d/2)), y=-.004, ao=.62, sample=2.6)
    walk = m[_CONCRETE]
    floor(walk, -w/2, w/2, -1.3, 1.3, ao=.9, sample=2.6)
    for a, b in ((-d/2, -1.3), (1.3, d/2)):
        floor(walk, -1.3, 1.3, a, b, ao=.9, sample=2.6)
    # Chafariz seco no cruzamento dos caminhos.
    for low, high, r0, r1 in ((0., .5, 1.25, 1.25), (.5, 1.5, .22, .16)):
        _tube(walk, (0., low, 0.), (0., high, 0.), r0, r1, 14, .9, caps=True)
    _tube(walk, (0., 1.42, 0.), (0., 1.6, 0.), .3, .74, 14, .92, caps=True)
    trees, benches = _garden(identifier, w, d)
    for x, z, height in trees:
        tree(m, rng, x, z, height)
    for x, z, turn in benches:
        bench = Model()
        for i in range(4):
            bench[_WOOD].block(-.85, .85, .44, .48, -.2+.13*i, -.1+.13*i, .92)
        for i in range(3):
            bench[_WOOD].block(-.85, .85, .58+.14*i, .68+.14*i, .3, .34, .92)
        for side in (-.7, .7):
            bench[_IRON].block(side-.03, side+.03, 0., .95, .26, .32, .85)
            bench[_IRON].block(side-.03, side+.03, 0., .44, -.18, -.12, .85)
        place(m, bench, x, z, (turn+1) % 4)
    for _ in range(int(w*d/22)):
        x, z = rng.uniform(-w/2, w/2), rng.uniform(-d/2, d/2)
        if min(abs(x), abs(z)) > 1.6:
            _tuft(m.layer(DETAIL), (x, 0., z), .3, .28, 5, rng)


def _foliage(s, center, radii, count, length, rng):
    """Copa de losangos nas duas faces: metade da malha de uma folha de vaso, para caber muito mais folhas."""
    for i in range(count):
        angle = i*2.399963+rng.uniform(-.2, .2)
        y = 1.-2.*(i+.5)/count
        flat, radial = (1.-y*y)**.5, rng.uniform(.5, 1.)
        x0, y0, z0 = (c+r*k*radial for c, r, k in zip(center, radii, (cos(angle)*flat, y, sin(angle)*flat)))
        heading, reach = angle+rng.uniform(-1., 1.), length*rng.uniform(.6, 1.)
        fall, half, roll = rng.uniform(-.7, .35), reach*rng.uniform(.2, .3), rng.uniform(-.8, .8)
        ax, az = cos(heading), sin(heading)
        side = -az*half, half*roll, ax*half
        middle = x0+ax*reach*.5, y0+fall*reach*.5, z0+az*reach*.5
        points = ((x0, y0, z0), tuple(p+q for p, q in zip(middle, side)), (x0+ax*reach, y0+fall*reach, z0+az*reach),
                  tuple(p-q for p, q in zip(middle, side)))
        ao = rng.uniform(.62, .84)+.14*radial*max(0., y)
        s.polygon(points, ao)
        s.polygon(points[::-1], ao*.85)


def tree(m, rng, x, z, height):
    """Árvore de rua. De perto, folhas; de longe, a mesma copa em poucas massas."""
    bark = m['frame_recess']
    lean = rng.uniform(-.25, .25), rng.uniform(-.25, .25)
    fork = (x+lean[0], height*.42, z+lean[1])
    _tube(bark, (x, -.02, z), (x+lean[0]*.4, height*.2, z+lean[1]*.4), .19, .15, 8, .85)
    _tube(bark, (x+lean[0]*.4, height*.2, z+lean[1]*.4), fork, .15, .12, 8, .9)
    near, far = m.layer(DETAIL), m.layer(COARSE)
    start = rng.uniform(0., tau)
    limbs = 5
    for i in range(limbs+1):
        angle = start+i*tau/limbs+rng.uniform(-.3, .3)
        reach = height*(.27 if i < limbs else .04)*rng.uniform(.8, 1.1)
        tip = (fork[0]+cos(angle)*reach, height*(.7 if i < limbs else .84)*rng.uniform(.93, 1.05), fork[2]+sin(angle)*reach)
        _tube(bark, fork, tip, .085, .02, 5, .85)
        size = height*rng.uniform(.17, .22)
        radii = size, size*.72, size
        _foliage(near[_LEAF], tip, radii, 135, .44, rng)
        _canopy(far, tip, radii, 11, 1.75, rng)


def _yard(m, rng, w, front, yard, left, right, entrance, color):
    """Muro baixo, gradil, portão e canteiro entre a frente da casa e a calçada."""
    detail = m.layer(DETAIL)
    line = front-yard
    x0, x1 = -w/2-left, w/2+right
    a, b = entrance-.62, entrance+.62
    cap = [x for x in (x0+.14, a-.14, b+.14, x1-.14)]
    for lo, hi in ((x0, a), (b, x1)):
        m[color].block(lo, hi, 0., .56, line+.04, line+.2, .86)
        m[_CONCRETE].block(lo, hi, .56, .62, line+.01, line+.23, .95)
        inner = max(1, round((hi-lo)/3.2))
        cap.extend(lo+(hi-lo)*i/inner for i in range(1, inner))
        for y in (.72, 1.24):
            m[_IRON].block(lo, hi, y, y+.03, line+.105, line+.135, .9)
        for i in range(int((hi-lo)/.17)):
            _tube(detail[_IRON], (lo+.09+.17*i, .62, line+.12), (lo+.09+.17*i, 1.38, line+.12), .009, .006, 4, .9)
    for x in cap:
        m[color].block(x-.14, x+.14, 0., 1.42, line, line+.28, .9)
        m[_CONCRETE].block(x-.18, x+.18, 1.42, 1.5, line-.04, line+.32)
    for y in (.16, .8, 1.3):
        m[_IRON].block(a, b, y, y+.04, line+.1, line+.14, .88)
    for i in range(10):
        x = a+.05+(b-a-.1)*i/9
        _tube(detail[_IRON], (x, .16, line+.12), (x, 1.42, line+.12), .011, .008, 4, .9)
    for x, side in ((x0, 0.), (x1, -.14)):
        m[color].block(x+side, x+side+.14, 0., 1.5, line+.28, front, .84)
    floor(m[_CONCRETE], a, b, line+.04, front, y=.002, ao=.88)
    for lo, hi in ((x0+.2, a-.2), (b+.2, x1-.2)):
        floor(m[_LEAF], lo, hi, line+.24, front, y=.001, ao=.55, sample=2.)
        for _ in range(int((hi-lo)*yard/3)):
            p = rng.uniform(lo+.2, hi-.2), 0., rng.uniform(line+.5, front-.25)
            _tuft(detail, p, .34, rng.uniform(.35, .8), 7, rng)
    if yard > 2.6 and x1-b > 2.4 and rng.random() < .35:
        tree(m, rng, x1-1.3, line+yard*.5, rng.uniform(4.2, 5.4))


def _middle(length, pitch):
    count, at, _ = _bays(length, pitch)
    return at[count//2]


def _entrance(identifier, w):
    """Vão da porta da frente de uma casa."""
    count, at, _ = _bays(w, 3.1)
    return at[count//2 if count % 2 else count//2-Random(f'porta/{identifier}').randrange(2)]


def porch(identifier, kind, w, h, d, lamp=None):
    """Lugar local da luz sobre a porta, ou None. `lamp` nulo deixa cerca de metade das portas acesas."""
    if kind == 'praca' or not (Random(f'luz/{identifier}').random() < .5 if lamp is None else lamp):
        return None
    x, y, out = {'casa': (_entrance(identifier, w), 2.3, .3), 'predio': (_middle(w, 2.9), 2.46, .55),
                 'comercio': (0., min(3.9, h-.25), .3), 'galpao': (0., 4.2, .3),
                 'igreja': (min(3.4, w*.3)/2, min(3.7, h-.3), -1.1)}[kind]
    return x, y, -d/2-out


def lights(identifier, spot, x, z, turn):
    """Luz da porta, para a tabela de entidades da partida."""
    u, v = turned(spot[0], spot[2], turn)
    return {f'{identifier}/light/porta': dict(
        kind='light', public=True, position=[x+u, spot[1]-.12, z+v], power=3.2, range=7., radius=.06,
        color=[1., .72, .42], direction=[0., -1., 0.], angle=160.)}


def yard_solids(w, front, yard, left, right):
    x0, x1, line = -w/2-left, w/2+right, front-yard
    return [(x0, x1, 0., 1.5, line, line+.26), (x0, x0+.14, 0., 1.5, line, front), (x1-.14, x1, 0., 1.5, line, front)]


def fenced(kind, yard):
    return kind == 'casa' and yard is not None and _FENCE[0] <= yard <= _FENCE[1]


def solids(identifier, kind, w, h, d):
    """Colisores locais: (x0, x1, y0, y1, z0, z1)."""
    if kind != 'praca':
        return [(-w/2, w/2, 0., h, -d/2, d/2)]
    trees, benches = _garden(identifier, w, d)
    result = [(-1.25, 1.25, 0., 1.6, -1.25, 1.25)]
    result.extend((x-.19, x+.19, 0., 3., z-.19, z+.19) for x, z, _ in trees)
    for x, z, turn in benches:
        result.append(world_box((-.85, .85, 0., .95, -.22, .34), x, z, (turn+1) % 4))
    return result


def build(identifier, kind, color, w, h, d, lamp=None, yard=None, left=0., right=0.):
    """Malha local de uma construção; `yard` é o recuo até a calçada e os lados, a folga dos vizinhos."""
    rng = Random(f'cenario/{identifier}')
    color = color or rng.choice(list(COLORS))
    m = Model()
    if kind == 'casa':
        entrance = _entrance(identifier, w)
        _house(m, rng, w, h, d, color, entrance)
        if fenced(kind, yard):
            _yard(m, rng, w, -d/2, yard, left, right, entrance, color)
    elif kind == 'praca':
        _plaza(m, rng, identifier, w, d)
    else:
        {'predio': _block, 'comercio': _store, 'galpao': _shed, 'igreja': _church}[kind](m, rng, w, h, d, color)
    if spot := porch(identifier, kind, w, h, d, lamp):
        x, y, z = spot
        m[_GLOW].block(x-.07, x+.07, y-.09, y+.03, z-.07, z+.07)
        m[_IRON].block(x-.1, x+.1, y+.03, y+.06, z-.1, z+.1, .85)
        m.layer(DETAIL)[_IRON].block(x-.015, x+.015, y+.06, y+.09, z, z+(.3 if kind != 'igreja' else .1), .85)
    return m
