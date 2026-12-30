"""Construções de cenário: volumes sem interior, vistas da rua.

Cada peça nasce num referencial próprio, com a frente em -Z, e `place` a leva ao lote em quartos de volta.
Lotes base ficam sempre visíveis; `DETAIL` só aparece de perto e `COARSE` só de longe."""
from collections import defaultdict
from itertools import pairwise
from math import ceil, copysign, cos, exp, hypot, pi, sin, tau
from random import Random
from typing import NamedTuple

import grounds
from grounds import (_GRASS_REACH, _SOIL, _SOIL_METERS, _Surface, _bare, _damp, _fade, _grass, _moisture, _sheet, _tube,
                     _tuft, _wound)
import polygons


OCCLUDER, DETAIL, BACKED_GLASS, COARSE = 1, 4, 8, 16  # Vidro com fundo opaco: vai ao passe translúcido.
SMALL = 64  # Ornamento descartável, sem interação nem cobertura substituta.
CLOSED = 32  # A malha é opaca, fechada e com winding voltado para fora.
TREE_LEAF, WINDOW_GLASS = 'tree_leaf', 'window_glass'
MATERIALS = {
    # A própria cor da camada é a luz emitida: não gasta uma camada auxiliar.
    'window_glow': {'color': [255, 186, 104], 'roughness': .5, 'metalness': 0, 'emission': True},
    'window_curtain_glow': {'color': [169, 99, 48], 'roughness': .8, 'metalness': 0, 'emission': True},
    # O shader tira a opacidade do Fresnel; não há camada de alfa.
    WINDOW_GLASS: {'color': [20, 26, 32], 'roughness': .11, 'metalness': 0, 'pattern': 'window_glass'},
    'window_curtain': {'color': [92, 84, 70], 'roughness': .9, 'metalness': 0},
    'water_tank': {'color': [52, 96, 138], 'roughness': .62, 'metalness': 0, 'pattern': 'plaster'},
    TREE_LEAF: {'color': [80, 96, 52], 'roughness': .77, 'metalness': 0, 'pattern': 'leaf_card'},
}
KINDS = {'casa': 'Casa', 'predio': 'Prédio', 'comercio': 'Comércio', 'galpao': 'Galpão',
         'igreja': 'Igreja', 'praca': 'Praça'}
CANOPY = .25, 2  # Faixa da densidade de copa: multiplica as folhas de cada raminho; 1 é a copa padrão.
# Menor lado e menor altura em que a fachada de cada tipo cabe, em metros.
LEAST = {'casa': (4, 2.5), 'predio': (6, 5), 'comercio': (5, 3), 'galpao': (8, 4.5), 'igreja': (8, 4.5), 'praca': (6, 0)}
COLORS = {'limewash': 'Cal', 'sage': 'Sálvia', 'paint_moss': 'Musgo', 'paint_slate': 'Ardósia',
          'paint_ochre': 'Ocre', 'paint_rose': 'Rosa', 'paint_blue': 'Azul'}
_CONCRETE, _CLAY, _IRON, _LEAF, _EARTH = (grounds._CONCRETE, grounds._CLAY, grounds._IRON, grounds._LEAF,
                                          grounds._EARTH)
_DARK, _WOOD, _GLOW, _BOARD = 'frame_recess', 'frame_walnut', 'window_glow', 'frame_recess'
_CLOTH, _MOSS = 'window_curtain', 'paint_moss'
_LIT = .3  # Parcela das janelas acesas.
_PITCH = {'casa': 3.1, 'predio': 2.9, 'comercio': 3.4, 'galpao': 4., 'igreja': 3.4}  # Passo dos vãos de uma fachada.
_FENCE = 1.2, 9.  # Recuos em que a casa ganha muro na calçada.
_EAVE, _VERGE = .42, .28  # Beiral do telhado além da parede: nas águas e nas empenas.
_REVEAL = .2  # Espessura da parede à vista nos vãos.
# Adornos de uma casa; cada lote fica com alguns, para vizinhos não se repetirem.
_TRAITS = 'caixa', 'parabolica', 'condensadora', 'marquise', 'vasos', 'correio', 'concertina', 'trepadeira'
_GOODS = 'paint_ochre', 'paint_rose', 'paint_blue', 'limewash', _CLAY, 'brass'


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


def _cap(m, rng, x0, x1, y0, y1, z0, z1, *, across=False, back=True, far=True):
    """Tampa ou pingadeira de concreto velho dentro da caixa dada: quinas gastas, lascas, umidade e limo.

    Corre em X, ou em Z com `across`. Sem `back`, o fundo encosta na parede. De longe volta a ser a caixa lisa."""
    if far:
        m.layer(COARSE | CLOSED)[_CONCRETE].block(x0, x1, y0, y1, z0, z1, .82, across=across)
    near = m.layer(DETAIL)
    concrete = near[_CONCRETE]
    if across:
        x0, x1, z0, z1 = z0, z1, -x1, -x0
    length, height, depth = x1-x0, y1-y0, z1-z0
    count = max(2, round(length/.42))
    step = length/count

    def corner(chip=False):
        # Quanto a quina desce e quanto entra na tampa.
        return ((height*rng.uniform(.35, .62), min(.055, depth*.3)*rng.uniform(.6, 1.)) if chip else
                (min(.014, height*.25)*rng.uniform(.4, 1.), min(.014, depth*.12)*rng.uniform(.4, 1.)))

    ends = [(.05, height*rng.uniform(.3, .5)) if rng.random() < .3 else (.015, height*.12) for _ in range(2)]
    # (posição, rebaixo do topo, quina da frente, quina de trás); a lasca tem bordas curtas dos dois lados.
    stations = [(x0, ends[0][1], corner(), corner()), (x0+ends[0][0], 0., corner(), corner())]
    for i in range(1, count):
        x, chip = x0+(i+rng.uniform(-.2, .2))*step, rng.random()
        if chip < .45:
            a, b = (min(.07, .28*step)*rng.uniform(.35, 1.) for _ in range(2))
            stations += [(x-a, 0., corner(), corner()), (x, 0., corner(chip < .3), corner(chip >= .3)),
                         (x+b, 0., corner(), corner())]
        else:
            stations.append((x, 0., corner(), corner()))
    stations += [(x1-ends[1][0], 0., corner(), corner()), (x1, ends[1][1], corner(), corner())]

    def polygon(surface, points, ao, along=None):
        surface.polygon([(-z, y, x) if across else (x, y, z) for x, y, z in points], along=along)
        surface.ao[-len(points):] = ao

    profiles, damp = [], rng.random()
    for x, drop, (fall, bite), (fell, bitten) in stations:
        damp = .55*damp+.45*rng.random()
        top, worn = y1-drop, .92-.42*damp
        points = [(x, y0, z0), (x, top-fall, z0), (x, top, z0+bite), (x, top, z0+depth*rng.uniform(.36, .64))]
        shades = [rng.uniform(.46, .64), worn-.06, worn+.08 if fall < .3*height else .5, worn]
        if back:
            points += [(x, top, z1-bitten), (x, top-fell, z1), (x, y0, z1)]
            shades += [worn+.06 if fell < .3*height else .5, worn-.08, rng.uniform(.46, .64)]
        else:
            points.append((x, top, z1))
            shades.append(worn*.8)  # Água parada no encontro com a parede.
        profiles.append((points, shades, damp))
    run = (0., 0., 1.) if across else (1., 0., 0.)
    for (points, shades, wet), (others, tones, _) in pairwise(profiles):
        for k in range(len(points)-1):
            quad = [points[k], points[k+1], others[k+1], others[k]]
            ao = [shades[k], shades[k+1], tones[k+1], tones[k]]
            if k in (2, 3) and wet > .5 and rng.random() < .3:
                # O limo toma meia célula do topo no lugar do concreto, sem face por cima.
                polygon(near[_MOSS], quad[:3], ao[:3], run)
                polygon(concrete, [quad[0], *quad[2:]], [ao[0], *ao[2:]], run)
            else:
                polygon(concrete, quad, ao, run)
    foot = [] if back else [(x0, y0, z1)]
    points, shades, _ = profiles[0]
    polygon(concrete, (points+foot)[::-1], (shades+[.6]*len(foot))[::-1])
    points, shades, _ = profiles[-1]
    foot = [] if back else [(x1, y0, z1)]
    polygon(concrete, points+foot, shades+[.6]*len(foot))
    polygon(concrete, ((x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1)), [.5]*4, run)


def _shade(y):
    """Sombra de contato de uma parede limpa na altura `y`."""
    return .8+.16*min(1., y/1.4)


class Window(NamedTuple):
    u: float  # Meio do vão ao longo da fachada.
    sill: float
    w: float
    h: float
    lit: bool
    veil: tuple = (0., 0.)  # Parte do vão que a cortina toma de cada lado, com a luz apagada.
    seed: int = 0  # Sorteio próprio do desgaste e das dobras, fora da sequência da construção.


def _floors(kind, h):
    least, pitch = {'casa': (1, 3.05), 'predio': (2, 2.95), 'comercio': (1, 3.6)}.get(kind, (1, h))
    return max(least, round(h/pitch))


def _bodied(kind, w, d):
    """Medidas do corpo com janelas e o meio dele no lote; só a nave da igreja não o ocupa inteiro."""
    tower = min(3.4, w*.3) if kind == 'igreja' else 0.
    return (w-tower, d-1.4, tower/2, .7) if tower else (w, d, 0., 0.)


def windows(identifier, kind, w, h, d):
    """Janelas e vitrines acesas por (lado, andar, vão), sem montar a malha, que é aberta nestes mesmos vãos."""
    result = {}
    if kind == 'praca':
        return result
    w, d, _, _ = _bodied(kind, w, d)
    floors = _floors(kind, h)
    storey = h/floors
    entrance = _entrance(identifier, w) if kind == 'casa' else None
    balconies = Random(f'varandas/{identifier}').random() < .7
    for turn in range(4):
        length, front = w if turn % 2 == 0 else d, turn == 0
        count, at, pitch = _bays(length, _PITCH[kind])
        for level in range(floors):
            for i, u in enumerate(at):
                rng = Random(f'janela/{identifier}/{turn}/{level}/{i}')
                lit, open_ = rng.random() < _LIT, turn % 2 == 0 or rng.random() < .55
                base, ground = level*storey, front and not level
                if kind == 'casa' and open_ and not (ground and u == entrance):
                    window = Window(u, base+.95, min(pitch*.44, 1.35), min(1.35, storey-1.4), lit)
                elif kind == 'predio' and not (ground and i == count//2):
                    balcony = front and level and balconies and (i+count) % 2
                    window = (Window(u, base+.12, pitch*.5, storey-.85, lit) if balcony else
                              Window(u, base+.95, pitch*.42, storey-1.55, lit))
                elif kind == 'comercio' and open_ and not ground:
                    window = Window(u, base+1.1, pitch*.4, 1.3, lit)
                elif kind == 'galpao' and (turn or abs(u) > min(4.2, length*.5)/2+pitch*.33):
                    window = Window(u, h-1.5, pitch*.62, .8, False)
                elif kind == 'igreja' and turn % 2:
                    window = Window(u, 1.7, .8, h-3., lit)
                else:
                    continue
                veil = tuple(rng.uniform(.14, .4) if rng.random() < .65 else 0. for _ in range(2))
                result[turn, level, i] = window._replace(
                    veil=veil if kind in ('casa', 'predio', 'comercio') else (0., 0.), seed=rng.getrandbits(32))
        if kind == 'comercio' and front:
            rng = Random(f'vitrine/{identifier}')
            if rng.random() < .5:
                i = rng.randrange(count)
                result[0, 0, i] = Window(at[i], .55, pitch*.8, 1.95, True)
    return result


def _pierce(s, wounds):
    """Abre as falhas de reboco nas camadas finas de pintura e umidade coladas à parede."""
    faces, s.faces = s.faces, []
    for face in faces:
        points = [s.positions[i] for i in face]
        z, plan = points[0][2], [p[:2] for p in points]
        masks = []
        if -.03 < z < 0. and all(p[2] == z for p in points):
            x0, y0, x1, y1 = polygons.box(plan)
            masks = [band for wound in wounds if wound.rect[0] < x1 and x0 < wound.rect[1] and
                     wound.rect[2] < y1 and y0 < wound.rect[3] for band in wound.bands()]
        size = 2*polygons.area(plan)
        if not masks or abs(size) < 1e-9 or not any(polygons.overlaps(plan, mask) for mask in masks):
            s.faces.append(face)
            continue
        (ax, ay), (bx, by), (cx, cy) = plan
        for piece in polygons.carve(plan if size > 0 else plan[::-1], masks):
            corners = []
            for x, y in piece if size > 0 else reversed(piece):
                b = ((y-ay)*(cx-ax)-(x-ax)*(cy-ay))/size
                c = ((by-ay)*(x-ax)-(bx-ax)*(y-ay))/size
                weights = tuple(zip((1-b-c, b, c), face))
                corners.append(s.vertex((x, y, z), s.normals[face[0]],
                                        tuple(sum(w*s.uv[i][k] for w, i in weights) for k in (0, 1)),
                                        sum(w*s.ao[i] for w, i in weights)))
            s.faces.extend((corners[0], b, c) for b, c in pairwise(corners[1:]))


class _Face(Model):
    """Fachada de um volume, desenhada em z = 0 e virada para -Z; `close` ergue a parede em volta dos vãos."""

    def __init__(self, w, h, d, turn, color, flags=OCCLUDER):
        super().__init__()
        self.length, self.reach = (w, d/2) if turn % 2 == 0 else (d, w/2)
        self.height, self.turn, self.color, self.flags = h, turn, color, flags
        self.holes, self.busy, self.wounds = [], [], []
        self.base = 0.  # Topo do rodapé.
        self.shade, self.cell = lambda x, y: _shade(y), 1.7

    def opening(self, u, v, w, h, joinery, depth=_REVEAL):
        """Abre o vão, com a espessura da parede à vista e a esquadria no fundo dela."""
        a, b, top = u-w/2, u+w/2, v+h
        self.holes.append((a, b, v, top))
        self.busy.append((a-.18, b+.18, v-.14, top+.17))
        wall = self[self.color]
        left = (a, v, 0.), (a, top, 0.), (a, top, depth), (a, v, depth)
        wall.polygon(left, .64)
        wall.polygon([(b, y, z) for _, y, z in reversed(left)], .64)
        wall.polygon(((a, top, 0.), (b, top, 0.), (b, top, depth), (a, top, depth)), .5)
        if v > 0:
            self[_CONCRETE].polygon(((a, v, depth), (b, v, depth), (b, v, 0.), (a, v, 0.)), .78)
        place(self, joinery, 0., depth)

    def clear(self, a, b, low, top):
        """Se o trecho cabe na parede sem tocar no que já a ocupa."""
        return not (a < -self.length/2+.05 or b > self.length/2-.05 or top > self.height or
                    any(a < x1 and x0 < b and low < y1 and y0 < top for x0, x1, y0, y1 in self.busy))

    def take(self, u, v, w, h):
        """Reserva um trecho livre da parede; falso se algo já ocupa parte dele."""
        a, b, top = u-w/2, u+w/2, v+h
        if not self.clear(a, b, v, top):
            return False
        self.busy.append((a, b, v, top))
        return True

    def close(self, target):
        """Ergue a parede e leva a fachada ao lado dela no volume."""
        if self.wounds:
            for surface in self.surfaces.values():
                _pierce(surface, self.wounds)
        _sheet(self.layer(self.flags)[self.color], -self.length/2, self.length/2, 0., self.height, self.shade,
               self.holes, self.wounds, cell=self.cell)
        x, z = turned(0., -self.reach, self.turn)
        place(target, self, x, z, self.turn)


def _panel(s, u, v, w, h, inner, outer, ao=1.):
    s.block(u-w/2, u+w/2, v, v+h, -outer, -inner, ao)


def _pane(s, u, v, w, h, out=.014, ao=1.):
    a, b = u-w/2, u+w/2
    s.polygon(((b, v, -out), (a, v, -out), (a, v+h, -out), (b, v+h, -out)), ao)


def _frame(s, u, v, w, h, width, inner, outer, ao=1.):
    """Batente por dentro do vão, sem travessa embaixo."""
    for side in (-1, 1):
        _panel(s, u+side*(w-width)/2, v, width, h, inner, outer, ao)
    _panel(s, u, v+h-width, w-2*width, width, inner, outer, ao)


def _louvers(m, u, v, w, h, material):
    """Folha de veneziana, com as réguas visíveis de perto."""
    _panel(m[material], u, v, w, h, .0, .045)
    detail = m.layer(DETAIL)[material]
    for i in range(int((h-.08)/.16)):
        _panel(detail, u, v+.07+.16*i, w*.82, .05, .045, .062, .86)


def _unlit(m, rng, window):
    """Vão apagado: a lâmina de vidro e, atrás dela, a cortina e um fundo escuro que fecha o volume."""
    u, sill, w, h, _, veil, _ = window
    a, b, top, deep = u-w/2, u+w/2, sill+h, .3
    lining = m[_DARK]
    lining.polygon(((a, sill, 0.), (a, sill, deep), (b, sill, deep), (b, sill, 0.)), .5)
    lining.polygon(((b, top, 0.), (b, top, deep), (a, top, deep), (a, top, 0.)), .3)
    lining.polygon(((a, sill, 0.), (a, top, 0.), (a, top, deep), (a, sill, deep)), .4)
    lining.polygon(((b, sill, deep), (b, top, deep), (b, top, 0.), (b, sill, 0.)), .4)
    _pane(lining, u, sill, w, h, -deep, .3)
    for side, share in zip((-1, 1), veil):
        if share:
            width = share*w
            x0, folds = a if side < 0 else b-width, max(2, 2*round(width/.13))
            points = [(x0+width*(k+(rng.uniform(-.25, .25) if 0 < k < folds else 0.))/folds, .1 if k % 2 else .06)
                      for k in range(folds+1)]
            for k, ((x, z), (x1, z1)) in enumerate(pairwise(points)):
                m[_CLOTH].polygon(((x1, sill, z1), (x, sill, z), (x, top, z), (x1, top, z1)),
                                  rng.uniform(.5, .66) if k % 2 else rng.uniform(.78, .95))
    _pane(m.layer(BACKED_GLASS)[WINDOW_GLASS], u, sill, w, h)


def _window(face, window, *, shutters=None, grille=False, closed=False):
    u, sill, w, h, glow, _, seed = window
    m, detail, wear = Model(), face.layer(DETAIL), Random(seed)
    inner = m.layer(DETAIL)
    if shutters and closed and not glow:
        # Veneziana fechada: as duas folhas ficam no fundo do vão.
        for side in (-1, 1):
            _louvers(m, u+side*w/4, sill, w/2-.012, h, shutters)
    else:
        if not glow:
            _unlit(m, wear, window)
        else:
            _pane(m[_GLOW], u, sill, w, h)
            # O pano cobre parte do vidro. As frestas não têm larguras iguais e sobrevivem à névoa.
            for side, width in ((-1, .27), (1, .32)):
                covered = width*w
                center = u+side*(w-covered)*.5
                _pane(m['window_curtain_glow'], center, sill, covered, h, .016)
                for fraction in (-.27, -.02, .29):
                    _pane(inner[_GLOW], center+fraction*covered, sill+.06*h, .035*covered, .87*h, .017)
        _frame(m[_WOOD], u, sill, w, h, .05, .0, .06, .9)
        _panel(inner[_WOOD], u, sill, .055, h, .014, .038)
        _panel(inner[_WOOD], u, sill+h*.62, w, .05, .014, .036)
        _panel(inner[_WOOD], u, sill, w, .045, .014, .06)
        if shutters:
            for side in (-1, 1):
                # Folha aberta contra a parede.
                _louvers(face, u+side*(w/2+.13+w*.24), sill-.02, w*.46, h+.04, shutters)
                face.busy.append((u-w-.2, u+w+.2, sill-.1, sill+h+.1))
    for side in (-1, 1):
        _panel(detail[_CONCRETE], u+side*(w/2+.055), sill, .11, h, .0, .05)
    _cap(face, wear, u-w/2-.13, u+w/2+.13, sill-.09, sill, -.11, 0., back=False)
    _panel(detail[_CONCRETE], u, sill+h, w+.22, .12, .0, .06)
    # Pingadeiras: o lábio sob o peitoril e a aba sobre a verga.
    _panel(detail[_CONCRETE], u, sill-.115, w+.22, .025, .085, .11, .8)
    _cap(face, wear, u-w/2-.15, u+w/2+.15, sill+h+.12, sill+h+.155, -.1, 0., back=False, far=False)
    if grille:
        bars = max(3, round(w/.17))
        for i in range(1, bars):
            _panel(detail[_IRON], u-w/2+w*i/bars, sill, .016, h, -.052, -.036, .85)
        for v in (.05, .5, .95):
            _panel(detail[_IRON], u, sill+h*v-.01, w, .02, -.056, -.032, .85)
    face.opening(u, sill, w, h, m)


def _door(face, u, w, h, *, step=True):
    m, detail = Model(), face.layer(DETAIL)
    inner = m.layer(DETAIL)
    _pane(m[_WOOD], u, .02, w, h, ao=.82)
    _frame(m[_WOOD], u, .02, w, h, .06, .0, .09, .9)
    for side in (-1, 1):
        for v in (.24, h*.52):
            _panel(inner[_WOOD], u+side*w*.225, v, w*.34, h*.36, .014, .034, .9)
        _panel(detail[_CONCRETE], u+side*(w/2+.07), 0., .14, h+.02, .0, .06)
    _panel(inner['brass'], u+w*.38, 1.02, .05, .13, .014, .06)
    _panel(m[_CONCRETE], u, 0., w, .13, .0, _REVEAL, .85)
    _panel(detail[_CONCRETE], u, h+.02, w+.28, .14, .0, .06)
    if step:
        _panel(face[_CONCRETE], u, 0., w+.5, .13, .0, .42, .9)
    face.opening(u, 0., w, h+.02, m)


def _vent(m, u, v, w, h, *, through=False):
    """Respiro com moldura e venezianas; `through` abre a parede da fachada `m`, em vez de só encostar nela."""
    detail, inside = m.layer(DETAIL), Model() if through else m
    slats = inside.layer(DETAIL)[_IRON]
    _pane(inside[_DARK], u, v, w, h, ao=.45 if through else .6)
    for side in (-1, 1):
        _panel(detail[_CONCRETE], u+side*(w/2+.025), v-.05, .05, h+.1, .0, .045)
        _panel(detail[_CONCRETE], u, v+h/2+side*(h/2+.025)-.025, w, .05, .0, .045)
    count = max(2, round(h/.07))
    for i in range(count):
        _panel(slats, u, v+h*(i+.25)/count, w, h*.5/count, .014, .036, .85)
    if through:
        m.opening(u, v, w, h, inside, .15)


def _downpipe(m, material, u, top, low, out, gutter=None):
    """Descida de água com braçadeiras e curva no pé; `gutter` é (altura, afastamento) da calha."""
    pipe, detail = m[material], m.layer(DETAIL)
    if gutter:
        _tube(pipe, (u, gutter[0], -gutter[1]), (u, top, -out), .042, .042, 7, .82)
    _tube(pipe, (u, low, -out), (u, top, -out), .042, .042, 7, .88)
    _tube(detail[material], (u, low+.02, -out), (u, low-.09, -out-.13), .042, .042, 7, .8, caps=True)
    count = max(2, round((top-low)/1.6))
    for i in range(count):
        _panel(detail[_IRON], u, low+(top-low)*(i+.5)/count, .12, .03, .0, out+.048, .8)


def _spout(face, material, side):
    """Coletor na platibanda, junto à quina `side`, e a descida da água da laje."""
    u = side*(face.length/2-.1)
    _panel(face[material], u, face.height+.08, .24, .24, .0, .24, .88)
    _downpipe(face, material, u, face.height+.1, .16, .14)
    face.busy.append((u-.14, u+.14, 0., face.height))


def _eave_pipe(face, material, side, rise, run, out, low=.16):
    """Descida da calha de um telhado que sobe `rise` em `run`, junto à quina `side` da fachada."""
    u, eave = side*(face.length/2-.07), face.height-rise*_EAVE/run
    _downpipe(face, material, u, eave-.42, low, out, (eave-.02, _EAVE+.05))
    face.busy.append((u-.1, u+.1, 0., face.height))


def _wear(s, rng, x0, x1, low, high, out):
    """Reboco gasto pela umidade do chão: contorno irregular entre `low` e `high`."""
    count = max(2, round((x1-x0)/.24))
    level = rng.random()
    a, top = x0, low+.04+(high-low-.04)*level*level
    for i in range(1, count+1):
        level = .6*level+.4*rng.random()
        b = x0+(x1-x0)*(i+(rng.uniform(-.3, .3) if i < count else 0.))/count
        rise = low+.04+(high-low-.04)*level*level
        s.polygon(((b, low, -out), (a, low, -out), (a, top, -out), (b, rise, -out)), .74)
        a, top = b, rise


def _skirt(face, rng, *, height=.38, out=.04, dado=None, door=None, half=.65):
    """Rodapé, barrado de pintura, umidade e desgaste junto ao chão, interrompidos no vão da porta em `door`."""
    detail, length = face.layer(DETAIL), face.length
    face.base = height
    top = .84  # Abaixo dos peitoris: acima daqui a mancha cobriria os vãos.
    for a, b in (((-length/2, length/2),) if door is None else
                 ((-length/2, door-half), (door+half, length/2))):
        middle, width = (a+b)/2, b-a
        if width < .1:
            continue
        _panel(face[_CONCRETE], middle, 0., width+2*out, height, .0, out, .82)
        if dado:
            _pane(face[dado], middle, height, width+.028, .42, ao=.9)
            _panel(detail[dado], middle, height+.41, width+.04, .03, .0, .024)
            _damp(detail[dado], rng, a, b, height, height+.4, -.017, lambda y: .9)
        else:
            _damp(detail[face.color], rng, a, b, height, top, -.002, _shade)
        _wear(detail[_CONCRETE], rng, a, b, height, min(height+.34, top), .02 if dado else .006)


def _stain(face, rng, window):
    """Escorrido sob o peitoril de parte das janelas: a pintura escurece e volta ao tom da parede."""
    if rng.random() > .6:
        return
    u, w, top, count = window.u, window.w, window.sill-.09, 8
    spots = [(u+(w/2+.14)*(1-2*i/count), min(top-.05, rng.uniform(.22, .8))*(1. if i % 2 else .55))
             for i in range(count+1)]
    # Nas pontas do peitoril a água cai mais; nas bordas a mancha some.
    ends = {0: _shade(top), count: _shade(top), 1: .58, count-1: .58}
    _fade(face.layer(DETAIL)[face.color],
          [[(x, top-fall, _shade(top-fall)) for x, fall in spots],
           [(x, top-fall*.45, _shade(top) if i in (0, count) else rng.uniform(.66, .8))
            for i, (x, fall) in enumerate(spots)],
           [(x, top, ends.get(i, .65)) for i, (x, _) in enumerate(spots)]], -.003)


def _breaks(face, rng, count, skin=0.):
    """Abre até `count` falhas de reboco onde a parede está livre; `skin` é a espessura do barrado, embaixo."""
    for _ in range(count):
        for _ in range(8):
            w, h = rng.uniform(.5, 1.25), rng.uniform(.4, .8)
            u = rng.uniform(-.5, .5)*(face.length-w-.2)
            if grounded := rng.random() < .55:
                # Desce até o rodapé; com barrado, acaba antes do filete que o arremata.
                v, h = max(0., face.base-.03), min(h, .43) if skin else h
            else:
                v = rng.uniform(.9, max(1., face.height-h-.3))
            if face.take(u, v, w, h):
                wound = _wound(rng, u-w/2, u+w/2, v, v+h, grounded=grounded)
                face.wounds.append(wound)
                _bare(face, face.layer(DETAIL), rng, wound, skin=skin if grounded else 0.)
                break


def _refrigerant(face, u, v, pitch, storey):
    """Par de tubos da condensadora: sobe, corre sob o teto do pavimento e entra na parede por um espelho.

    Sem parede livre para isso, só sobe até o alto do aparelho."""
    detail = face.layer(DETAIL)
    high = (int(v/storey)+1)*storey-.24
    reach = pitch*(.35+.25*((u*3.7+v) % 1))
    routed, way, end = high-v > .85 and face.clear(u+.4, u+.53, v+.71, high+.07), 0, u+.465
    if routed:
        for side in (-copysign(1, u), copysign(1, u)):
            a, b = sorted((u+.465, u+.465+side*reach))
            if face.clear(a-.08, b+.08, high-.05, high+.09):
                way, end = side, u+.465+side*reach
                break
    for x, material, radius, outer in ((u+.44, 'electrical_ivory', .017, way > 0),
                                       (u+.49, 'pickup_rubber', .014, way < 0)):
        pipe, top = detail[material], high+.045*outer if routed else v+.72
        _tube(pipe, (u+.38, v+.2, -.2), (x, v+.2, -.05), radius, radius, 5, .75)
        _tube(pipe, (x, v+.2, -.05), (x, top, -.05), radius, radius, 5, .75, caps=True)
        if way:
            _tube(pipe, (x, top, -.05), (end, top, -.05), radius, radius, 5, .78, caps=True)
        if routed:
            _tube(pipe, (end if way else x, top, -.05), (end if way else x, top, 0.), radius, radius, 5, .7)
    if routed:
        _panel(detail['electrical_ivory'], end, high-.05, .15, .15, .0, .012, .8)
        face.busy.append((end-.08, end+.08, high-.05, high+.1))
        for k in range(1, 1+int((high-v-.3)/.55)):
            _panel(detail[_IRON], u+.465, v+.2+.55*k, .11, .025, .0, .07, .8)
    if way:
        for t in (.3, .75):
            _panel(detail[_IRON], u+.465+way*reach*t, high-.03, .025, .105, .0, .07, .8)


def _drain(face, x, v):
    """Mangueira do dreno, presa à parede, até perto do chão ou do que houver embaixo."""
    floor_ = max((y1 for x0, x1, _, y1 in face.busy if x0 < x+.05 and x-.05 < x1 and y1 < v+.01), default=0.)
    low, out = max(.3, floor_+.12), .1  # O afastamento passa por fora das faixas e do rodapé.
    if v-low < .4:
        return
    detail = face.layer(DETAIL)
    hose = detail['electrical_ivory']
    _tube(hose, (x, v+.09, -.24), (x, v-.05, -out), .013, .013, 5, .75)
    _tube(hose, (x, low, -out), (x, v-.05, -out), .013, .013, 5, .8)
    _tube(hose, (x, low, -out), (x, low-.07, -out-.06), .013, .013, 5, .7, caps=True)
    count = max(1, round((v-low)/1.1))
    for i in range(count):
        _panel(detail[_IRON], x, low+(v-low)*(i+.5)/count, .05, .02, .0, out+.018, .8)


def _condenser(face, rng, pitch, storey):
    """Condensadora na mão-francesa, entre dois vãos do pavimento mais alto em que couber."""
    count = round(face.length/pitch)
    spots = [(i*pitch-face.length/2, level*storey+v) for level in reversed(range(max(1, int(face.height/storey+.01))))
             for v in (1.5, .95) for i in rng.sample(range(1, count), count-1)]
    spots.extend((side*(face.length/2-.62), 1.5) for side in (-1, 1))
    spot = next((spot for spot in spots if face.take(*spot, .86, .7)), None)
    if spot is None:
        return
    (u, v), detail = spot, face.layer(DETAIL)
    case, iron = face['electrical_ivory'], detail[_IRON]
    _panel(case, u, v+.08, .8, .56, .08, .4, .84)
    fan = [(u-.13+.21*cos(i*tau/10), v+.36+.21*sin(i*tau/10), -.403) for i in range(10)]
    detail[_DARK].polygon(fan[::-1], .55)
    for i in range(5):
        _panel(iron, u-.13, v+.2+.08*i, .44, .01, .403, .412, .9)
    _panel(iron, u+.27, v+.14, .012, .44, .4, .406, .7)
    for side in (-.3, .3):
        _panel(iron, u+side, v+.04, .04, .04, .0, .42, .8)
        _tube(iron, (u+side, v-.16, -.01), (u+side, v+.05, -.36), .014, .014, 4, .8)
    _refrigerant(face, u, v, pitch, storey)
    _drain(face, u+.36, v)
    # O dreno pinga na parede.
    x, low = u+.2, max(.4, v-rng.uniform(.5, 1.1))
    _fade(detail[face.color], [[(x+.1, low, _shade(low)), (x, low, _shade(low)), (x-.08, low, _shade(low))],
                               [(x+.1, v, _shade(v)), (x, v, .36), (x-.08, v, _shade(v))]], -.003)


def _mailbox(m, u, v):
    """Caixa de correio de chapa, com aba e fresta."""
    detail = m.layer(DETAIL)
    _panel(m[_IRON], u, v, .23, .3, .0, .11, .95)
    _panel(detail[_IRON], u, v+.3, .27, .02, .0, .15, .8)
    _panel(detail[_DARK], u, v+.225, .17, .022, .11, .113, .5)
    _panel(detail['electrical_ivory'], u, v+.1, .13, .07, .11, .114, .9)
    _panel(detail['brass'], u+.075, v+.04, .02, .03, .11, .118)


def _pot(m, rng, x, y, z, radius, height):
    """Vaso de barro com folhagem, só de perto."""
    detail = m.layer(DETAIL)
    grounds._pot(detail, x, z, radius, height, floor=y, sides=9)
    _tuft(detail, (x, y+.81*height, z), radius*rng.uniform(1.3, 2.1), height*rng.uniform(1., 2.2), 11, rng)


def _vine(face, rng, u, v, width, height):
    """Trepadeira que sobe de `v`, ou pende dele quando `height` é negativo, sem cobrir os vãos."""
    near, far, stem = face.layer(DETAIL)[_LEAF], face.layer(COARSE)[_LEAF], face.layer(DETAIL)[_DARK]
    way, edge = copysign(1, height), face.length/2-.06

    def covers(x, y):
        return any(x0-.08 < x < x1+.08 and y0-.08 < y < y1+.08 for x0, x1, y0, y1 in face.holes)

    def leaf(s, x, y, size):
        if covers(x, y):
            return
        half, sway, out = size*rng.uniform(.3, .46), size*rng.uniform(-.5, .5), rng.uniform(.03, .13)
        points = ((x, y+size*.5, -out*.4), (x+half, y+sway*.2, -out), (x+sway, y-size*.5, -out*rng.uniform(.8, 1.7)),
                  (x-half, y-sway*.2, -out*.7))
        s.polygon(points, rng.uniform(.5, 1.))

    for _ in range(max(3, round(width/.24))):
        x, y = u+rng.uniform(-.5, .5)*width*(.5 if way > 0 else 1.), v
        end, drift = v+height*rng.uniform(.35, 1.), rng.uniform(-.07, .07)
        while (end-y)*way > 0:
            a, b = max(-edge, min(edge, x+drift+rng.uniform(-.13, .13))), y+way*rng.uniform(.16, .26)
            if covers(a, b):
                break
            _tube(stem, (x, y, -.018), (a, b, -.018), .012, .01, 3, .7)
            for i in range(7):
                t = rng.random()
                leaf(near, x+(a-x)*t+rng.gauss(0., .11), y+(b-y)*t+rng.uniform(-.1, .1), rng.uniform(.1, .2))
            leaf(far, a, b, rng.uniform(.4, .6))
            x, y = a, b


def _coil(m, a, b, y, z):
    """Concertina sobre um muro ao longo de X: espiral, hastes e arame de sustentação."""
    wire, iron = m.layer(DETAIL)['pickup_steel'], m.layer(DETAIL)[_IRON]
    steps, radius = 7, .15
    count = max(1, round((b-a)/.25))*steps
    points = [(a+(b-a)*i/count, y+.17+radius*sin(i*tau/steps), z+radius*cos(i*tau/steps)) for i in range(count+1)]
    for i, (p, q) in enumerate(pairwise(points)):
        _tube(wire, p, q, .007, .007, 3, .85)
        if i % 2:
            # Lâmina de duas pontas atravessada no fio.
            barb = (p[0]-.035, p[1], p[2]), (p[0], p[1]+.012, p[2]), (p[0]+.035, p[1], p[2]), (p[0], p[1]-.012, p[2])
            wire.polygon(barb, .95)
            wire.polygon(barb[::-1], .95)
    posts = max(1, round((b-a)/2.2))
    for i in range(posts+1):
        x = a+.03+(b-a-.06)*i/posts
        _tube(iron, (x, y-.02, z), (x, y+.36, z), .013, .013, 5, .85, caps=True)
    for low in (.04, .3):
        _tube(wire, (a, y+low, z), (b, y+low, z), .005, .005, 3, .85)


def _bays(length, pitch):
    count = max(1, round(length/pitch))
    return count, [(i+.5)*length/count-length/2 for i in range(count)], length/count


def _roll(s, x, a, b, radius, ao):
    """Telha capa: meia-cana na linha da água entre os pontos (y, z) `a` e `b`, com a boca fechada em `a`."""
    dy, dz = b[0]-a[0], b[1]-a[1]
    length, sign = hypot(dy, dz), 1 if dz > 0 else -1
    up = sign*dz/length, -sign*dy/length  # Perpendicular à água, no plano YZ.
    base, sides = len(s.positions), 4
    for i in range(sides+1):
        c, r = cos(pi*i/sides), sin(pi*i/sides)
        for end, (y, z) in enumerate((a, b)):
            q = s.vertex((x+radius*c, y+radius*r*up[0], z+radius*r*up[1]), (c, r*up[0], r*up[1]),
                         (radius*pi*i/sides, length*end), ao)
        if i:
            corners = q-3, q-1, q, q-2
            s.quad(*(corners if sign > 0 else corners[::-1]))
    mouth = [s.positions[base+2*i] for i in range(sides+1)]
    s.polygon(mouth[::-1] if sign > 0 else mouth, ao*.55)


def _tiles(m, x0, x1, eave, ridge, z0, z1):
    """Água de telha entre o beiral (z0, eave) e a cumeeira (z1, ridge), em fiadas sobrepostas."""
    clay, detail = m[_CLAY], m.layer(DETAIL)[_CLAY]
    run, rise = z1-z0, ridge-eave
    slope = hypot(run, rise)
    count = max(2, round(slope/.42))
    middle = (x0+x1)/2
    sign = 1 if run > 0 else -1

    def strip(s, a, b, ao):
        for lo, hi in ((x0, middle), (middle, x1)):
            points = (lo, *a), (hi, *a), (hi, *b), (lo, *b)
            s.polygon([(x, y, z) for x, y, z in (points[::-1] if sign > 0 else points)], ao, along=(1., 0., 0.))

    for i in range(count):
        a, b = i/count, (i+1)/count
        low, high = (eave+rise*a+.05, z0+run*a), (eave+rise*b+.012, z0+run*b)
        strip(clay, low, high, .7+.22*((i*7) % 5)/4)
        strip(clay, (low[0]-.05, low[1]), low, .5)
    # Capas sobre os canais, em lances sobrepostos: cada coluna assenta um pouco fora do prumo das outras.
    rows, spans = max(1, round((x1-x0)/.31)), max(1, round(slope/2.3))
    for i in range(rows+1):
        x, lap = x0+(x1-x0)*i/rows, .02*((i*5) % 3)
        for k in range(spans):
            a, b = (k-(lap+.03 if k == 0 else .06)/slope*spans)/spans, (k+1)/spans
            lift = .052+.012*((i*3+k*5) % 4)/3
            _roll(detail, x, (eave+rise*a+lift+.016, z0+run*a), (eave+rise*b+lift, z0+run*b), .07,
                  .7+.3*((i*11+k*7) % 9)/8)


def _gutter(m, x0, x1, y, z, radius=.07):
    """Calha de meia-cana aberta ao longo de X, com as pontas fechadas e ferros de apoio."""
    iron = m.layer(DETAIL)[_IRON]
    arc = [(y-radius*sin(pi*i/4), z-radius*cos(pi*i/4)) for i in range(5)]
    for a, b in pairwise(arc):
        shell = (x0, *a), (x1, *a), (x1, *b), (x0, *b)
        iron.polygon(shell, .8)
        iron.polygon(shell[::-1], .5)
    iron.polygon([(x0, *p) for p in arc], .76)
    iron.polygon([(x1, *p) for p in reversed(arc)], .76)
    count = max(2, round((x1-x0)/1.6))
    for i in range(count):
        x = x0+(x1-x0)*(i+.5)/count
        iron.block(x-.014, x+.014, y-radius-.012, y-radius+.004, z-radius, z+radius, .68)


def _gable(m, w, d, top, rise, color):
    eave, side = _EAVE, _VERGE
    x0, x1 = -w/2-side, w/2+side
    drop = rise*eave/(d/2)
    for sign in (-1, 1):
        _tiles(m, x0, x1, top-drop, top+rise, sign*(d/2+eave), 0.)
        soffit = [(x0, top-drop, sign*(d/2+eave)), (x1, top-drop, sign*(d/2+eave)), (x1, top-.01, sign*d/2),
                  (x0, top-.01, sign*d/2)]
        m[_DARK].polygon(soffit if sign < 0 else soffit[::-1], .6)
        _gutter(m, x0, x1, top-drop+.02, sign*(d/2+eave+.05))
        triangle = [(sign*w/2, top, d/2), (sign*w/2, top, -d/2), (sign*w/2, top+rise, 0.)]
        m[color].polygon(triangle if sign > 0 else [triangle[1], triangle[0], triangle[2]], .9)
        under = [(sign*w/2, top-.01, -d/2), (sign*w/2, top+rise-.02, 0.), (sign*(w/2+side), top+rise-.02, 0.),
                 (sign*(w/2+side), top-.01, -d/2)]
        back = [(x, y, -z) for x, y, z in under]
        m[_DARK].polygon(under if sign > 0 else under[::-1], .6)
        m[_DARK].polygon(back[::-1] if sign > 0 else back, .6)
    _tube(m[_CLAY], (x0, top+rise+.04, 0.), (x1, top+rise+.04, 0.), .11, .11, 6, .95, caps=True)


def _flat(m, wear, w, d, top, color, parapet):
    """Laje com platibanda."""
    m[_CONCRETE].polygon(((-w/2, top, d/2), (w/2, top, d/2), (w/2, top, -d/2), (-w/2, top, -d/2)), .8)
    t = .16
    for x0, x1, z0, z1 in ((-w/2, w/2, -d/2, -d/2+t), (-w/2, w/2, d/2-t, d/2),
                           (-w/2, -w/2+t, -d/2+t, d/2-t), (w/2-t, w/2, -d/2+t, d/2-t)):
        m[color].block(x0, x1, top, top+parapet, z0, z1, .93)
        # As tampas laterais encostam nas da frente e dos fundos, sem repetir o topo no canto.
        across = z1-z0 > t+.01
        a, b = (z0+.05, z1-.05) if across else (z0-.05, z1+.05)
        _cap(m, wear, x0-.05, x1+.05, top+parapet, top+parapet+.07, a, b, across=across, far=False)


def _antenna(m, x, y, z, height):
    """Espinha-de-peixe: haste, gôndola e varetas que encurtam na direção do sinal."""
    iron = m.layer(DETAIL)[_IRON]
    top = y+height-.08
    _tube(iron, (x, y, z), (x, y+height, z), .02, .014, 5, caps=True)
    _tube(iron, (x, top, z-.62), (x, top, z+.5), .012, .012, 4, caps=True)
    for i in range(8):
        reach = .56-.045*i
        _tube(iron, (x-reach, top, z+.46-.15*i), (x+reach, top, z+.46-.15*i), .009, .009, 4, caps=True)
    for side in (-1, 1):
        _tube(iron, (x+side*.5, y-.05, z+.3), (x, y+height*.6, z), .004, .004, 3, .8)


def _dish(m, x, y, z, radius, heading):
    """Antena parabólica num mastro, virada para o céu na direção `heading`, em quartos de volta."""
    dish = Model()
    shell, iron = dish['electrical_ivory'], dish[_IRON]
    tilt, sides = .7, 12
    hub, axis, up = (0., radius+.32, 0.), (sin(tilt), -cos(tilt)), (cos(tilt), sin(tilt))

    def point(rho, i):
        deep, a = .3*rho*rho/radius, i*tau/sides
        return rho*cos(a), hub[1]+rho*sin(a)*up[0]+deep*axis[0], rho*sin(a)*up[1]+deep*axis[1]

    for r0, r1 in ((0., radius*.5), (radius*.5, radius)):
        for i in range(sides):
            points = (([point(r0, i)] if not r0 else [point(r0, i+1), point(r0, i)])+[point(r1, i), point(r1, i+1)])
            shell.polygon(points[::-1], .92)
            shell.polygon(points, .62)
    focus = hub[0], hub[1]+radius*.8*axis[0], radius*.8*axis[1]
    detail = dish.layer(DETAIL)[_IRON]
    for i in (3, 7, 11):
        _tube(detail, point(radius*.96, i), focus, .011, .011, 4, .85)
    _tube(iron, focus, (focus[0], focus[1]+.12*axis[0], focus[2]+.12*axis[1]), .04, .05, 6, .8, caps=True)
    _tube(iron, (0., -.3, .07), (0., hub[1], .07), .035, .035, 6, .85, caps=True)
    place(m, dish, x, z, heading, y)


def _tank(m, x, y, z, radius):
    """Caixa-d'água de polietileno: corpo que alarga, borda e tampa."""
    blue, detail = m['water_tank'], m.layer(DETAIL)
    top = y+radius*1.3
    _tube(blue, (x, y, z), (x, top, z), radius*.84, radius, 14, .84)
    _tube(blue, (x, top, z), (x, top+.06, z), radius*1.05, radius*1.05, 14, .96, caps=True)
    _tube(blue, (x, top+.06, z), (x, top+.06+radius*.24, z), radius*1.02, radius*.3, 14, 1., caps=True)
    for t in (.3, .65):
        _tube(detail['water_tank'], (x, y+(top-y)*t, z), (x, y+(top-y)*t+.05, z),
              radius*(.86+.16*t), radius*(.87+.16*t), 14, .72)
    _tube(detail['electrical_ivory'], (x+radius*.95, y-.5, z), (x+radius*.95, y+.18, z), .03, .03, 6, .8, caps=True)


def _eaves(m, w, d, top, rise):
    """Caibros aparentes sob os beirais e tabeiras nas empenas."""
    drop = rise*_EAVE/(d/2)
    rafters, board = m.layer(DETAIL)[_WOOD], m[_WOOD]
    count = max(2, round(w/.6))
    for sign in (-1, 1):
        for i in range(count+1):
            x = (w+.2)*(i/count-.5)
            _tube(rafters, (x, top-drop*.86-.03, sign*(d/2+_EAVE*.86)), (x, top-.04, sign*d/2), .046, .046, 4, .72)
        x = sign*(w/2+_VERGE+.01)
        for z in (-d/2-_EAVE, d/2+_EAVE):
            points = ((x, top-drop-.14, z), (x, top+rise-.14, 0.), (x, top+rise+.01, 0.), (x, top-drop+.01, z))
            board.polygon(points, .85)
            board.polygon(points[::-1], .85)


def _meter(m, u, top):
    """Caixa do medidor de luz com visor, tampa e eletroduto até `top`."""
    detail = m.layer(DETAIL)
    _panel(m[_IRON], u, 1.3, .26, .4, .0, .12, .9)
    _panel(detail['electrical_ivory'], u, 1.33, .2, .34, .12, .13)
    _panel(detail[_DARK], u, 1.48, .11, .12, .13, .136, .7)
    _tube(detail[_IRON], (u, 1.7, -.04), (u, top, -.04), .015, .015, 5, .85, caps=True)


def _marquee(face, v, reach):
    """Marquise corrida de concreto, com pingadeira e o ferro à vista onde a borda quebrou."""
    slab, detail = face[_CONCRETE], face.layer(DETAIL)
    _panel(slab, 0., v, face.length+.1, .12, .0, reach, .88)
    _panel(detail[_CONCRETE], 0., v-.03, face.length+.06, .03, reach-.09, reach-.03, .6)
    face.busy.append((-face.length/2, face.length/2, v-.1, v+.2))
    for i in range(max(1, round(face.length/4))):
        u = face.length*((i*.618+.27) % 1-.5)*.9
        _panel(detail[_DARK], u, v+.02, .34, .07, reach, reach+.003, .5)
        for low in (.035, .07):
            _panel(detail[_CLAY], u, v+low, .3, .009, reach, reach+.01, .9)


def _house(m, rng, look, traits, panes, w, h, d, color, entrance):
    floors = _floors('casa', h)
    rise = min(2.6, d*rng.uniform(.17, .23))
    shutters = rng.choice((None, 'paint_moss', 'paint_moss', _BOARD)) if color != 'paint_moss' else _BOARD
    # `look` sorteia só o acabamento: as janelas acesas e o telhado de cada casa não dependem dele.
    dado = look.choice([c for c in ('paint_moss', 'paint_slate', 'paint_ochre', _CLAY) if c != color])
    dado = dado if look.random() < .45 else None
    grille, pipe = look.random() < .5, look.choice((_IRON, 'electrical_ivory'))
    storey = h/floors
    cooled = look.choice((1, 3)) if 'condensadora' in traits else None
    for turn in range(4):
        face = _Face(w, h, d, turn, color)
        length, detail = face.length, face.layer(DETAIL)
        _, at, pitch = _bays(length, _PITCH['casa'])
        front = turn == 0
        _skirt(face, look, dado=dado, door=entrance if front else None)
        for level in range(floors):
            for i, u in enumerate(at):
                if front and not level and u == entrance:
                    _door(face, u, 1.02, 2.14)
                elif window := panes.get((turn, level, i)):
                    _window(face, window, shutters=shutters if front else None, grille=grille and not level,
                            closed=look.random() < .3)
                    _stain(face, look, window)
                else:
                    v = level*storey+min(storey-.55, 2.1)
                    _vent(face, u, v, .42, .26, through=True)
        covered = front and floors > 1 and rng.random() < .6
        if covered:
            # Telhadinho corrido sobre o térreo, como na casa de referência.
            porch = Model()
            _tiles(porch, -length/2-.1, length/2+.1, storey-.38, storey+.02, -1.15, 0.)
            place(face, porch, 0., 0.)
            a, b, low, high = -length/2-.1, length/2+.1, storey-.4, storey
            face[_WOOD].polygon(((a, low, -1.14), (b, low, -1.14), (b, high, 0.), (a, high, 0.)), .6)
            face.busy.append((-length/2, length/2, storey-.45, storey+.1))
            for u in (-length/2+.1, length/2-.1):
                face[_CONCRETE].block(u-.09, u+.09, 0., storey-.34, -1.08, -.9, .9)
                for y0, y1 in ((0., .22), (storey-.54, storey-.44)):
                    detail[_CONCRETE].block(u-.12, u+.12, y0, y1, -1.11, -.87, .88)
            face[_WOOD].block(-length/2+.02, length/2-.02, storey-.44, storey-.35, -1.05, -.93, .8)
        elif front and 'marquise' in traits:
            _marquee(face, 2.46, .95)
        elif front:
            _panel(face[_CLAY], entrance, 2.42, 1.9, .07, .0, .85, .9)
            _panel(detail[_CONCRETE], entrance, 2.395, 1.9, .025, .81, .85, .8)
            for side in (-.78, .78):
                _tube(detail[_IRON], (entrance+side, 2.02, -.01), (entrance+side, 2.42, -.7), .016, .016, 5, .85)
                _panel(detail[_IRON], entrance+side, 1.97, .05, .16, .0, .02, .85)
        corner = look.choice((-1, 1))
        if front:
            # Do lado de dentro do lote: o outro pode ser a quina, onde passa a descida da calha.
            side = -copysign(1, entrance) if abs(entrance) > .01 else look.choice((-1, 1))
            _meter(face, entrance+side, storey-.3)
            face.busy.append((entrance+side-.2, entrance+side+.2, 1.2, storey))
        if not covered:
            for level in range(1, floors):
                _panel(face[_CONCRETE], 0., level*storey-.06, length+.1, .12, .0, .05, .92)
        if turn % 2:
            _vent(face, 0., h+rise*.25, .6, min(.36, rise*.35))
        else:
            # Com telhadinho na frente, a descida deságua sobre ele.
            _eave_pipe(face, pipe, corner, rise, d/2, .09, storey+.28 if covered else .16)
        if turn == cooled:
            _condenser(face, look, pitch, storey)
        _breaks(face, look, 2 if front else look.randint(1, 3), .02 if dado else 0.)
        if front and 'trepadeira' in traits:
            _vine(face, look, -corner*(length/2-.55), .02, 1.3, min(h-.3, look.uniform(2.4, 4.6)))
        face.close(m)
    _gable(m, w, d, h, rise, color)
    _eaves(m, w, d, h, rise)
    x, z = w*rng.uniform(-.32, .32), d*.12+.25
    if 'caixa' in traits:
        # Torre da caixa-d'água, com a laje acima da cumeeira.
        top = h+rise+.12
        m[color].block(x-.6, x+.6, h+rise*.3, top, z-.6, z+.6, .9)
        m[_CONCRETE].block(x-.78, x+.78, top, top+.1, z-.78, z+.78, .9)
        _tank(m, x, top+.1, z, .62)
    else:
        m[color].block(x-.3, x+.3, h+rise*.4, h+rise+.55, z-.25, z+.25, .92)
        m[_CONCRETE].block(x-.37, x+.37, h+rise+.55, h+rise+.64, z-.32, z+.32)
    # Respiro do esgoto na água dos fundos, longe da chaminé.
    u, y = -copysign(w*.3, x), h+rise*.4
    _tube(m[pipe], (u, y-.1, d*.3), (u, y+.55, d*.3), .04, .04, 6, .9)
    _tube(m.layer(DETAIL)[pipe], (u, y+.55, d*.3), (u, y+.64, d*.3), .075, .03, 6, .85, caps=True)
    if 'parabolica' in traits:
        _dish(m, -copysign(w*.36, x), h+rise*.72, -d*.14, look.uniform(.42, .62), look.uniform(-.8, .8))
    if rng.random() < .6:
        _antenna(m, -x*.8, h+rise, .1, 1.7)


def _block(m, rng, look, wear, panes, w, h, d, color):
    floors = _floors('predio', h)
    storey = h/floors
    trim = _CONCRETE if color != 'limewash' else 'sage'
    for turn in range(4):
        face = _Face(w, h, d, turn, color)
        detail, length = face.layer(DETAIL), face.length
        count, at, pitch = _bays(length, _PITCH['predio'])
        front = turn == 0
        _skirt(face, look, height=.6, out=.05, door=at[count//2] if front else None, half=.94)
        for level in range(1, floors):
            _panel(face[trim], 0., level*storey-.1, length+.1, .16, .0, .07, .95)
        for level in range(floors):
            for i, u in enumerate(at):
                if front and not level and i == count//2:
                    _door(face, u, 1.6, 2.3)
                    _panel(face[_CONCRETE], u, 2.55, 2.8, .14, .0, 1.1)
                    continue
                window, base = panes[turn, level, i], level*storey
                _window(face, window)
                if window.sill > base+.5:
                    _stain(face, look, window)
                else:
                    _panel(face[_CONCRETE], u, base-.1, pitch*.82, .14, .0, .95, .85)
                    for v in (.5, .98):
                        detail[_IRON].block(u-pitch*.41, u+pitch*.41, base+v, base+v+.035, -.94, -.9)
                    for k in range(9):
                        x = u+pitch*(-.41+.82*k/8)
                        _tube(detail[_IRON], (x, base+.04, -.92), (x, base+1., -.92), .012, .012, 4)
        if turn % 2 == 0:
            _spout(face, _IRON, wear.choice((-1, 1)))
        if not front:
            for _ in range(look.randint(0, 3)):
                _condenser(face, look, pitch, storey)
        _breaks(face, look, look.randint(1, 3))
        face.close(m)
    _flat(m, wear, w, d, h, color, .75)
    x, z = w*rng.uniform(-.2, .2), d*.18
    m[color].block(x-1.4, x+1.4, h, h+2.1, z-1.1, z+1.1, .9)
    _tank(m, x, h+2.1, z, .85)
    _antenna(m, x+1.1, h+2.1, z, 2.4)
    for side in (-1, 1):
        if look.random() < .6:
            _dish(m, side*w*look.uniform(.3, .4), h+.05, -d*look.uniform(.1, .34), look.uniform(.5, .8),
                  look.uniform(-.8, .8))


def _showcase(m, rng, u, w, lit, base):
    """Vitrine: mureta, peitoril, vidro com caixilho e mercadoria em duas prateleiras."""
    detail = m.layer(DETAIL)
    _panel(m[base], u, 0., w, .5, .0, .07, .86)
    _panel(m[_CONCRETE], u, .5, w, .05, .0, .12)
    _pane(m[_GLOW if lit else _DARK], u, .55, w, 1.95, ao=1. if lit else .8)
    for side in (-1, 1):
        _panel(m[_WOOD], u+side*(w/2-.03), .55, .06, 1.95, .0, .07)
    _panel(m[_WOOD], u, 2.5, w, .08, .0, .08)
    _panel(detail[_WOOD], u, 2.08, w, .04, .014, .05)
    panes = max(1, round(w/.95))
    for k in range(1, panes):
        _panel(detail[_WOOD], u-w/2+w*k/panes, .55, .045, 1.95, .014, .055)
    for v in (.575, 1.28):
        _panel(detail[_BOARD], u, v-.025, w-.12, .025, .014, .06)
        x, end = u-w/2+.1, u+w/2-.1
        while (width := rng.uniform(.06, .17)) < end-x:
            _panel(detail[rng.choice(_GOODS)], x+width/2, v, width, rng.uniform(.1, .34), .014, .044, .82)
            x += width+rng.uniform(.03, .24)


def _shopfront(m, rng, u, w, lit, base):
    """Entrada da loja: porta envidraçada com bandeira entre duas vitrines."""
    detail = m.layer(DETAIL)
    glass, shade = (_GLOW, 1.) if lit else (_DARK, .8)
    door = min(1.5, w*.5)
    side, leaves = (w-door)/2, 2 if door >= 1.3 else 1
    for sign in (-1, 1):
        _showcase(m, rng, u+sign*(door+side)/2, side, lit, base)
    _panel(m[_CONCRETE], u, 0., door+.3, .07, .0, .34, .9)
    leaf = door/leaves
    for i in range(leaves):
        x = u-door/2+leaf*(i+.5)
        _pane(m[_WOOD], x, .07, leaf, 2.13, ao=.85)
        _pane(m[glass], x, .78, leaf-.22, 1.26, .02, shade)
        for edge in (-1, 1):
            _panel(detail[_WOOD], x+edge*(leaf/2-.06), .07, .1, 2.13, .014, .045)
        for v, height in ((.07, .06), (.7, .08), (1.42, .03), (2.04, .16)):
            _panel(detail[_WOOD], x, v, leaf-.22, height, .014, .045)
        _panel(detail['pickup_steel'], x, .13, leaf-.22, .2, .014, .024)
        _panel(detail[_WOOD], x, .39, leaf-.3, .26, .014, .034, .9)
        # Puxadores no encontro das folhas.
        grip = x+(leaf/2-.06)*(1 if i == 0 else -1)
        _tube(detail['brass'], (grip, .95, -.09), (grip, 1.35, -.09), .014, .014, 6, caps=True)
        for v in (1., 1.27):
            _panel(detail['brass'], grip, v, .03, .03, .045, .09)
    _panel(m[_WOOD], u, 2.2, door, .08, .0, .06)
    _pane(m[glass], u, 2.28, door, .22, ao=shade)
    for k in (1, 2):
        _panel(detail[_WOOD], u-door/2+door*k/3, 2.28, .04, .22, .014, .05)
    _panel(m[_WOOD], u, 2.5, door, .08, .0, .08)


def _shutter(m, u, w):
    """Porta de enrolar: réguas, guias, caixa do rolo, soleira e cadeados."""
    detail = m.layer(DETAIL)
    _pane(m[_IRON], u, .04, w, 2.46, ao=.72)
    for k in range(17):
        _panel(detail[_IRON], u, .12+.14*k, w, .1, .014, .045, .82)
    _panel(m[_IRON], u, 2.48, w+.08, .24, .0, .17, .85)
    _panel(m[_CONCRETE], u, 0., w, .04, .0, .14, .85)
    _panel(detail[_IRON], u, .04, w, .07, .014, .06, .9)
    for side in (-1, 1):
        _panel(detail[_IRON], u+side*(w/2-.035), .04, .07, 2.44, .0, .075, .78)
        _panel(detail['pickup_steel'], u+side*w*.34, .06, .07, .1, .06, .085, .9)


def _awning(m, length, cloth, stripe):
    """Toldo de lona em panos, com saia recortada, varão e braços."""
    half = length*.47
    count = max(3, 2*round(length/.9)+1)  # Ímpar: as duas pontas ficam da mesma cor.
    for i in range(count):
        a, b = -half+2*half*i/count, -half+2*half*(i+1)/count
        lona = m[stripe if stripe and i % 2 else cloth]
        for points, ao in ((((a, 2.95, -.02), (b, 2.95, -.02), (b, 2.5, -1.15), (a, 2.5, -1.15)), .95),
                           (((a, 2.5, -1.15), (b, 2.5, -1.15), (b, 2.31, -1.15), ((a+b)/2, 2.24, -1.15),
                             (a, 2.31, -1.15)), .8)):
            lona.polygon(points, ao)
            lona.polygon(points[::-1], ao*.6)
    iron = m.layer(DETAIL)[_IRON]
    _tube(iron, (-half, 2.48, -1.12), (half, 2.48, -1.12), .018, .018, 6, .8, caps=True)
    arms = max(1, round(length/3.4))
    for i in range(arms+1):
        x = (2*half-.06)*(i/arms-.5)
        _tube(iron, (x, 2.9, -.03), (x, 2.47, -1.12), .014, .014, 5, .75)
        _tube(iron, (x, 2.3, -.02), (x, 2.47, -1.1), .014, .014, 5, .75)


def _duct(m, u, low, high):
    """Duto de exaustão preso à parede, com flanges, chapéu e grelha embaixo."""
    detail = m.layer(DETAIL)
    _panel(m[_IRON], u, low, .32, high-low, .0, .36, .88)
    count = max(2, round((high-low)/1.2))
    for i in range(count+1):
        _panel(detail[_IRON], u, low+(high-low-.04)*i/count, .37, .04, .0, .385, .8)
    _tube(m[_IRON], (u, high, -.18), (u, high+.16, -.18), .1, .1, 8, .8)
    _tube(m[_IRON], (u, high+.16, -.18), (u, high+.3, -.18), .27, .05, 8, .9, caps=True)
    _vent(m, u, low-.4, .34, .3)


def _store(m, rng, look, wear, panes, w, h, d, color, left, right):
    floors = _floors('comercio', h)
    ground = h/floors
    base = look.choice([c for c in (_CLAY, 'paint_moss', 'paint_slate', _CONCRETE) if c != color])
    pipe = look.choice((_IRON, 'electrical_ivory'))
    # O duto sobe pelo lado com mais folga; sem folga para ele, pelos fundos.
    ducted = 2 if max(left, right) < .5 else 1 if right >= left else 3
    # Uma condensadora sobre o toldo, quando há andar, ou no lado oposto ao do duto.
    cooled = (0 if floors > 1 else 4-ducted) if look.random() < .7 else None
    slab = look.random() < .35
    for turn in range(4):
        face = _Face(w, h, d, turn, color)
        detail, length = face.layer(DETAIL), face.length
        count, at, pitch = _bays(length, _PITCH['comercio'])
        if turn == 0:
            awning = rng.choice(('paint_moss', _CLAY, 'paint_ochre', 'paint_slate'))
            for i, u in enumerate(at):
                width, top, joinery, lit = pitch*.8, 2.58, Model(), (0, 0, i) in panes
                if i == count//2:
                    _shopfront(joinery, look, u, width, lit, base)
                elif lit or look.random() < .3:
                    _showcase(joinery, look, u, width, lit, base)
                else:
                    top = 2.72
                    _shutter(joinery, u, width)
                face.opening(u, 0., width, top, joinery, .26)
            for i in range(count+1):
                # Pilares entre os vãos; os das pontas têm meia largura.
                a, b = max(0., i*pitch-pitch*.1)-length/2, min(length, i*pitch+pitch*.1)-length/2
                middle, width = (a+b)/2, b-a
                _panel(face[_CONCRETE], middle, 0., width, 2.78, .0, .09, .92)
                _panel(detail[_CONCRETE], middle, 0., width+.04, .3, .0, .11, .78)
                _panel(detail[_CONCRETE], middle, 2.66, width+.06, .12, .0, .12)
            if slab:
                _marquee(face, 2.8, 1.1)
            else:
                _awning(face, length, awning, 'limewash' if look.random() < .6 else None)
            face.busy.append((-length/2, length/2, 0., 3.6))
            # Letreiro com moldura; o miolo fica livre para o nome da loja.
            _panel(face[_BOARD], 0., 3.02, length*.86, .52, .0, .09, .9)
            for v in (3.02, 3.505):
                _panel(detail['brass'], 0., v, length*.86, .035, .09, .11)
            for side in (-1, 1):
                _panel(detail['brass'], side*(length*.43-.0175), 3.055, .035, .45, .09, .11)
        else:
            _skirt(face, look)
        for level in range(floors):
            if turn == 0 and not level:
                continue
            for i, u in enumerate(at):
                if window := panes.get((turn, level, i)):
                    _window(face, window, grille=not level)
                    _stain(face, look, window)
                else:
                    _vent(face, u, level*ground+2.1, .5, .3, through=True)
        for level in range(1, floors):
            if turn or ground > 3.62:  # Mais baixa, a faixa cruzaria o toldo e o letreiro.
                _panel(face[_CONCRETE], 0., level*ground-.06, length+.1, .12, .0, .05, .92)
        if turn or h > 3.7:
            _panel(face[_CONCRETE], 0., h-.06, length+.16, .16, .0, .08, .94)
        if turn % 2 == 0:
            _spout(face, pipe, look.choice((-1, 1)))
        if turn == ducted:
            # Entre dois vãos, longe das janelas; num vão só, junto à quina.
            u = count//2*pitch-length/2 if count > 1 else length/2-.4
            _duct(face, u, 2.5, h+1.4)
            face.busy.append((u-.25, u+.25, 2., h))
        if turn == cooled:
            _condenser(face, look, pitch, ground)
        _breaks(face, look, look.randint(1, 3))
        face.close(m)
    _flat(m, wear, w, d, h, color, .95)
    if look.random() < .5:
        # Frontão escalonado sobre a platibanda da frente.
        for half, low, high in ((w*.3, .95, 1.25), (w*.18, 1.25, 1.5)):
            m[color].block(-half, half, h+low, h+high, -d/2, -d/2+.16, .93)
            _cap(m, wear, -half-.04, half+.04, h+high, h+high+.06, -d/2-.05, -d/2+.21, far=False)
    if look.random() < .6:
        # Caixa-d'água sobre base de alvenaria.
        x, z = look.choice((-1, 1))*w*.24, d*.14
        m[color].block(x-.7, x+.7, h, h+1.1, z-.7, z+.7, .9)
        _tank(m, x, h+1.1, z, .66)
    if look.random() < .5:
        _dish(m, look.uniform(-.3, .3)*w, h+.05, -d*.3, look.uniform(.5, .75), look.uniform(-.8, .8))


def _shed(m, rng, look, panes, w, h, d, color):
    rise = d*.13
    for turn in range(4):
        face = _Face(w, h, d, turn, color)
        length = face.length
        count, _, pitch = _bays(length, _PITCH['galpao'])
        for i in range(count+1):
            _panel(face[_CONCRETE], -length/2+i*pitch, 0., .32, h, .0, .1, .9)
        gate = min(4.2, length*.5)
        _skirt(face, look, height=.3, out=.03, door=None if turn else 0., half=gate/2)
        if turn == 0:
            leaf = Model()
            _pane(leaf[_IRON], 0., .05, gate, 3.7, out=.03, ao=.75)
            for k in range(19):
                _panel(leaf.layer(DETAIL)[_IRON], -gate/2+gate*k/18, .05, .05, 3.7, .03, .06, .85)
            face.opening(0., 0., gate, 3.75, leaf)
        for (side, *_), window in panes.items():
            if side == turn:
                _window(face, window)
                _stain(face, look, window)
        if turn % 2 == 0:
            _eave_pipe(face, _IRON, look.choice((-1, 1)), rise, d/2, .15)  # À frente do pilar da quina.
        _breaks(face, look, look.randint(1, 3))
        face.close(m)
    _gable(m, w, d, h, rise, color)


def _church(m, rng, look, panes, w, h, d, color):
    """Nave com frontão, torre sineira ao lado da porta e escadaria."""
    nave, depth, shift, back = _bodied('igreja', w, d)
    tower, rise = w-nave, nave*.36
    body = Model()
    # O telhado corre da frente ao fundo: a nave é montada de lado e girada.
    roof = Model()
    _gable(roof, depth, nave, h, rise, color)
    place(body, roof, 0., 0., 1)
    for turn in range(4):
        face = _Face(nave, h, depth, turn, color)
        _skirt(face, look, height=.5, out=.06, door=None if turn else 0., half=1.09)
        if turn == 0:
            _door(face, 0., 1.9, 3.1, step=False)
            ring = [(.72*cos(i*tau/16), h+.35+.72*sin(i*tau/16)) for i in range(16)]
            face[_GLOW].polygon([(x, y, -.05) for x, y in reversed(ring)])
            for (a, b), (c, e) in zip(ring, ring[1:]+ring[:1]):
                _tube(face[_CONCRETE], (a, b, -.05), (c, e, -.05), .08, .08, 5)
            for k in range(4):
                x, y = .7*cos(k*tau/8), .7*sin(k*tau/8)
                _tube(face.layer(DETAIL)[_WOOD], (-x, h+.35-y, -.06), (x, h+.35+y, -.06), .025, .025, 4)
        for (side, *_), window in panes.items():
            if side == turn:
                _window(face, window)
                _stain(face, look, window)
        if turn % 2:
            _eave_pipe(face, _IRON, 1 if turn == 1 else -1, rise, nave/2, .11)  # Na quina dos fundos.
        if turn:
            _breaks(face, look, look.randint(1, 2))
        face.close(body)
    place(m, body, shift, back)
    top, x = h*1.75, -w/2+tower/2
    spire = Model()
    for turn in range(4):
        # Mais alta que a nave: juntas, a caixa esconderia o céu.
        face = _Face(tower, top, tower, turn, color, 0)
        for y in (h*.55, h):
            _panel(face[_CONCRETE], 0., y, tower+.16, .18, .0, .08)
        belfry = Model()
        _pane(belfry[_DARK], 0., top-2.2, tower*.42, 1.6, ao=.5)
        face.opening(0., top-2.2, tower*.42, 1.6, belfry, .3)
        for side in (-1, 1):
            _panel(face[_CONCRETE], side*tower*.25, top-2.3, .14, 1.8, .0, .07)
        _panel(face[_CONCRETE], 0., top-.12, tower+.3, .22, .0, .15)
        face.close(spire)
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


def _plaza(m, rng, identifier, w, d, canopy):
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
        tree(m, rng, x, z, height, canopy)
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


def _foliage(s, twigs, count, length, rng):
    """Cartões bifaciais presos pelo pecíolo a cada raminho (pé, meio, ponta), em hélice da base até a ponta."""
    for twig in twigs:
        for i in range(count):
            t = (i+.6)/count
            half = int(t >= .5)
            a, b = twig[half], twig[half+1]
            way = grounds._unit(grounds._sub(b, a))
            p = grounds._add(a, grounds._mul(grounds._sub(b, a), 2*t-half))
            side = grounds._unit(grounds._cross(way, (0., 1., 0.)))
            roll, spread = i*2.399963+rng.uniform(-.4, .4), .15 if i == count-1 else rng.uniform(.6, 1.25)
            out = grounds._add(grounds._mul(side, cos(roll)), grounds._mul(grounds._cross(side, way), .7*sin(roll)))
            along = grounds._add(grounds._mul(way, cos(spread)), grounds._mul(out, sin(spread)))
            along = grounds._unit(grounds._add(along, (0., rng.uniform(-.3, .08), 0.)))
            face, tilt = rng.uniform(0., tau), rng.uniform(.3, 1.5)
            across = grounds._unit(grounds._cross(along, (tilt*cos(face), .8, tilt*sin(face))))
            reach = length*rng.uniform(.68, 1.16)
            u, w = grounds._mul(along, reach), grounds._mul(across, reach*rng.uniform(.33, .48))
            n = grounds._unit(grounds._cross(u, w))
            # No recorte, o talo começa em (.05, .445): é esse ponto que encosta no raminho.
            foot = grounds._add(p, grounds._sub(grounds._mul(w, .11), grounds._mul(u, .05)))
            base, ao = len(s.positions), rng.uniform(.6, .76)+.2*t
            for q, x in ((foot, 0.), (grounds._add(foot, u), 1.)):
                s.vertex(grounds._sub(q, w), n, (x, 0.), ao)
                s.vertex(grounds._add(q, w), n, (x, 1.), ao)
            s.quad(base, base+2, base+3, base+1)


def _limb(s, points, radii, sides, ao):
    """Galho contínuo que passa por `points`: os anéis são partilhados e não abrem fresta nas curvas."""
    base, last, along, u = len(s.positions), len(points)-1, 0., None
    for j, (p, r) in enumerate(zip(points, radii)):
        axis = grounds._unit(grounds._sub(points[min(last, j+1)], points[max(0, j-1)]))
        # O anel acompanha o anterior, para as faces não torcerem.
        u = grounds._basis(axis)[0] if u is None else grounds._unit(
            grounds._sub(u, grounds._mul(axis, grounds._dot(u, axis))))
        v = grounds._cross(axis, u)
        along += hypot(*grounds._sub(p, points[j-1])) if j else 0.
        for i in range(sides+1):
            a = tau*(i % sides)/sides
            n = grounds._add(grounds._mul(u, cos(a)), grounds._mul(v, sin(a)))
            q = s.vertex(grounds._add(p, grounds._mul(n, r)), n, (tau*radii[0]*i/sides, along), ao)
            if i and j:
                s.quad(q-sides-2, q-sides-1, q, q-1)


def _arc(a, b, c):
    """Cinco pontos da curva suave que sai de `a`, passa por `b` e chega a `c`."""
    return (a, tuple((3*p+6*q-r)/8 for p, q, r in zip(a, b, c)), b,
            tuple((6*q+3*r-p)/8 for p, q, r in zip(a, b, c)), c)


_BOLE = 0., .008, .02, .038, .065, .105, .155, .21, .265, .32, .375, .43  # Alturas dos anéis do tronco, em parcelas da árvore.
_RIDGES = 10  # Placas de casca em volta do tronco, cada uma entre duas fendas.
_ROOT = .26  # Alcance da raiz à vista: do tronco à moldura do canteiro do lado da guia.


def _bole(s, rng, axis, height, thick, roots):
    """Tronco afilado com fendas verticais na casca; o pé se abre em sapopemas na direção de `roots`."""
    sides, phase, pitch, parts = 3*_RIDGES, rng.uniform(0., tau), tau/_RIDGES, (0., .24, .7)
    depths = [rng.uniform(.07, .15) for _ in range(_RIDGES)]
    rows, shades = [], []
    for j, t in enumerate(_BOLE):
        x, y, z = axis(t)
        y, rise = y if j else -.04, height*t/thick
        row, shade = [], []
        for i in range(sides):
            # Fenda estreita entre dois ombros; ela serpenteia e muda de fundura a cada anel.
            crack, part = divmod(i, 3)
            if not part:
                drift, depth = rng.uniform(-.1, .1), depths[crack]*rng.uniform(.5, 1.15)
            a = pitch*(crack+parts[part]+drift)
            lobe = max(max(0., cos(a-root))**4 for root in roots)
            r = .125-.07*t+.02*exp(-rise/.12)+.07*lobe*exp(-rise/.28)
            r *= thick*(1.+.03*sin(2*a+phase+9*t)-(0. if part else depth))
            row.append((x+r*cos(a), y, z+r*sin(a)))
            shade.append((.9 if part else .9-2.2*depth)*(.68+.32*min(1., rise/.3)))
        rows.append(row)
        shades.append(shade)
    # Fecha o topo por dentro dos galhos.
    x, y, z = axis(_BOLE[-1])
    rows.append([(x+(p-x)*.2, y+.07*thick, z+(q-z)*.2) for p, _, q in rows[-1]])
    shades.append([.6]*sides)
    for j, row in enumerate(rows):
        low, high = rows[max(0, j-1)], rows[min(len(rows)-1, j+1)]
        for i in range(sides+1):
            k = i % sides
            n = grounds._unit(grounds._cross(grounds._sub(high[k], low[k]), grounds._sub(row[(k+1) % sides], row[k-1])))
            q = s.vertex(row[k], n, (-pitch*(i//3+parts[i % 3])*.15*thick, row[k][1]), shades[j][k])
            if i and j:
                s.quad(q-1, q, q-sides-1, q-sides-2)


def tree(m, rng, x, z, height, canopy=1):
    """Árvore de rua: casca em relevo, raízes que entram na terra e folhas presas a raminhos ligados aos galhos.

    `canopy` multiplica as folhas vistas de perto; tronco, galhos e os cartões de longe não mudam."""
    bark, wood = m[_DARK], m.layer(DETAIL)[_DARK]
    near, far = m.layer(DETAIL)[TREE_LEAF], m.layer(COARSE)[TREE_LEAF]
    heading, sway, thick = rng.uniform(0., tau), rng.uniform(.12, .24), height/6.6
    swing = rng.uniform(-.05, .05)

    def axis(t):
        """Eixo do tronco: sai a prumo do chão e serpenteia até a forquilha."""
        ramp = min(1., t/.12)
        k, side = sway*ramp*sin(8.7*t), swing*ramp*sin(15*t)
        return x+cos(heading)*k-sin(heading)*side, height*t, z+sin(heading)*k+cos(heading)*side

    count = rng.choice((4, 5))
    roots = [heading+i*tau/count+rng.uniform(-.35, .35) for i in range(count)]
    _bole(bark, rng, axis, height, thick, roots)
    for a in roots:
        reach, bend = min(.36*thick, _ROOT), rng.uniform(-.15, .15)
        spine = [(x+cos(a+bend*k*k)*reach*k, y*thick, z+sin(a+bend*k*k)*reach*k)
                 for k, y in ((.35, .15), (.65, .065), (.86, .008), (1.04, -.035))]
        _limb(bark, spine, [r*thick for r in (.046, .044, .032, .014)], 6, .62)
    fork, limbs = axis(_BOLE[-1]), rng.choice((4, 5))

    def crown(tip, size, count, turn):
        """Da ponta do galho saem três braços; em cada ponta, raminhos arqueados com as folhas."""
        perches = [(tip, turn)]
        for a in (turn-.85, turn+.8, turn+2.1):
            end = grounds._add(tip, (size*.54*cos(a), size*rng.uniform(.08, .24), size*.54*sin(a)))
            _limb(wood, (tip, end), (.018*thick, .009*thick), 4, .76)
            perches.append((end, a))
        twigs = []
        for start, angle in perches:
            for k in (-.95, .05, 1.):
                a, rise = angle+k+rng.uniform(-.3, .3), rng.uniform(-.12, .55)
                reach = size*rng.uniform(.34, .52)
                flat = reach*cos(rise)
                mid = grounds._add(start, (flat*.5*cos(a), reach*(.5*sin(rise)+.08), flat*.5*sin(a)))
                a += rng.uniform(-.35, .35)
                end = grounds._add(mid, (flat*.5*cos(a), reach*(.5*sin(rise)-.1), flat*.5*sin(a)))
                twigs.append((start, mid, end))
                _limb(wood, twigs[-1], (.0085*thick, .006*thick, .003*thick), 3, .74)
        seed = rng.getrandbits(32)
        # A semente própria das folhas deixa o resto da árvore igual em qualquer densidade.
        _foliage(near, twigs, max(1, round(count*canopy)), .49, Random(seed))
        points = [point for twig in twigs for point in twig]
        low = tuple(min(point[i] for point in points) for i in range(3))
        high = tuple(max(point[i] for point in points) for i in range(3))
        center = tuple((low[i]+high[i])*.5 for i in range(3))
        bottom = low[1] - .35*(high[1]-low[1])
        half_width = max(hypot(point[0]-center[0], point[2]-center[2]) for point in points)
        for i in range(3):
            a = turn+i*pi/3
            dx, dz = half_width*cos(a), half_width*sin(a)
            normal = (-sin(a), 0, cos(a))
            corners = ((center[0]-dx, bottom, center[2]-dz),
                       (center[0]+dx, bottom, center[2]+dz),
                       (center[0]+dx, high[1], center[2]+dz),
                       (center[0]-dx, high[1], center[2]-dz))
            vertices = [far.vertex(p, normal, uv, .8) for p, uv in
                        zip(corners, ((0, 1), (1, 1), (1, 0), (0, 0)))]
            far.quad(*vertices)

    def reach_to(angle, reach, size, level):
        reach = min(reach, .53*height-size-.62)
        return fork[0]+cos(angle)*reach, height*level, fork[2]+sin(angle)*reach

    for i in range(limbs+1):
        size, angle = height*rng.uniform(.15, .21), heading+i*tau/limbs+rng.uniform(-.4, .4)
        if i == limbs:
            start, tip = fork, reach_to(angle, height*.06, size, rng.uniform(.79, .86))
        else:
            # Os galhos saem de alturas diferentes, de dentro do tronco.
            start = axis(rng.uniform(.355, .425))
            tip = reach_to(angle, height*rng.uniform(.2, .34), size, rng.uniform(.63, .78))
        # O galho sobe antes de abrir e desvia para o lado no meio do caminho.
        k, turn = rng.uniform(.42, .58), rng.uniform(-.14, .14)*height*.4
        elbow = (start[0]+(tip[0]-start[0])*k-sin(angle)*turn, start[1]+(tip[1]-start[1])*(k+.07),
                 start[2]+(tip[2]-start[2])*k+cos(angle)*turn)
        _limb(bark, _arc(start, elbow, tip), [r*thick for r in (.082, .068, .054, .036, .018)], 6, .82)
        crown(tip, size, 9, angle)
        if i < limbs:
            side = rng.choice((-1, 1))*rng.uniform(.5, .95)
            twig = reach_to(angle+side, height*rng.uniform(.18, .33), size*.7, rng.uniform(.62, .73))
            middle = grounds._add(grounds._mul(grounds._add(elbow, twig), .5), (0., .02*height, 0.))
            _limb(bark, (elbow, middle, twig), (.045*thick, .031*thick, .016*thick), 5, .8)
            crown(twig, size*.7, 6, angle+side)


_GROUPS = 7  # Maior número de grupos de touceiras de cada lado do caminho.


def _weeds(m, rng, x0, x1, z0, z1, blocked):
    """Grupos de touceiras com terra à vista entre eles, mais cheios nas beiras e fora dos círculos `blocked` (x, z, raio)."""
    room = min(x1-x0, z1-z0)
    if room < .4:
        return
    near, far = m.layer(DETAIL), m.layer(COARSE)
    for _ in range(min(_GROUPS, max(1, round((x1-x0)*(z1-z0)*.7)))):
        gx, gz = (a+(b-a)*(.5-.5*cos(pi*rng.random())) for a, b in ((x0, x1), (z0, z1)))
        dry = rng.uniform(.08, .55)
        for _ in range(rng.randint(2, 4)):
            size = min(rng.uniform(.13, .3), room*.34)
            reach = size*_GRASS_REACH
            x = min(max(gx+rng.uniform(-.3, .3), x0+reach), x1-reach)
            z = min(max(gz+rng.uniform(-.3, .3), z0+reach), z1-reach)
            if any(hypot(x-u, z-v) < r+reach for u, v, r in blocked):
                continue
            _grass(near, (x, 0., z), size, round(size*170), .0055, dry, rng)
            _grass(far, (x, 0., z), size, 4, .03, dry, rng)


def _pillar(m, wear, x, top, line, color):
    """Pilar do muro, com a umidade do chão e a que escorre da tampa na própria face da rua."""
    wall, spots = m[color], [x+.14-.07*i for i in range(5)]
    wall.block(x-.14, x+.14, 0., top, line, line+.28, .9, front=False)
    _fade(wall, [[(u, 0., wear.uniform(.5, .64)) for u in spots],
                 [(u, wear.uniform(.2, .5), wear.uniform(.74, .9)) for u in spots],
                 [(u, top*.65, .9) for u in spots],
                 [(u, top-wear.uniform(.08, .38), wear.uniform(.78, .9)) for u in spots],
                 [(u, top, wear.uniform(.46, .74)) for u in spots]], line)
    _cap(m, wear, x-.18, x+.18, top, top+.08, line-.04, line+.32)


def _climber(m, wear, left, right, line, color):
    """Trepadeira num trecho do gradil entre dois pilares: moita, brotos soltos e ramos que pendem do alto."""
    width = right-left
    rail = _Face(width, 1.5, 0., 0, color)
    spread = min(width-.2, wear.uniform(.6, 1.9))
    u = wear.uniform(-.5, .5)*(width-spread)
    _vine(rail, wear, u, .6, spread, wear.uniform(.65, .95))
    _vine(rail, wear, wear.uniform(-.4, .4)*width, .6, .35, wear.uniform(.3, .6))
    _vine(rail, wear, u+wear.uniform(-.2, .2)*spread, 1.32, spread*wear.uniform(.35, .7), -wear.uniform(.3, .6))
    place(m, rail, (left+right)/2, line+.09)


def _yard(m, rng, look, wear, traits, w, front, yard, left, right, entrance, color, canopy):
    """Muro com gradil ou de alvenaria inteira, portão e canteiro entre a frente da casa e a calçada."""
    detail = m.layer(DETAIL)
    line = front-yard
    x0, x1 = -w/2-left, w/2+right
    a, b = entrance-.62, entrance+.62
    cap = [x for x in (x0+.14, a-.14, b+.14, x1-.14)]
    solid = look.random() < .5
    top = 1.36 if solid else .56
    spans = []  # Trechos livres entre pilares.
    for lo, hi in ((x0, a), (b, x1)):
        m[color].block(lo+.05, hi-.05, 0., top, line+.04, line+.2, .86, front=False)
        # A umidade faz parte da própria face, sem uma segunda parede quase coplanar que sombreie a primeira.
        face, center = _Face(hi-lo-.1, top, 0., 0, color, 0), (lo+hi)/2
        face.shade, face.cell = _moisture(wear, -face.length/2, face.length/2, top, .86), .34
        _cap(m, wear, lo, hi, top, top+.06, line+.01, line+.23)
        inner = max(1, round((hi-lo)/3.2))
        cap.extend(lo+(hi-lo)*i/inner for i in range(1, inner))
        spans.extend((lo+(hi-lo)*i/inner+(.14 if i else .28), lo+(hi-lo)*(i+1)/inner-(.14 if i+1 < inner else .28))
                     for i in range(inner))
        if not solid:
            for y in (.72, 1.24):
                m[_IRON].block(lo, hi, y, y+.03, line+.105, line+.135, .9)
            for i in range(int((hi-lo)/.17)):
                _tube(detail[_IRON], (lo+.09+.17*i, .62, line+.12), (lo+.09+.17*i, 1.38, line+.12), .009, .006, 4, .9)
        # Rebordo de tijolo exposto entre os pilares.
        for i in range(inner):
            middle, span = lo+(hi-lo)*(i+.5)/inner, (hi-lo)/inner-.5
            if span > .5 and look.random() < .55:
                width = min(span, look.uniform(.6, 1.6))
                u = middle-center+look.uniform(-.5, .5)*(span-width)
                wound = _wound(look, u-width/2, u+width/2, 0., min(top-.06, look.uniform(.36, .82)), grounded=True)
                face.wounds.append(wound)
                _bare(face, face.layer(DETAIL), look, wound)
        wall = Model()
        face.close(wall)
        place(m, wall, center, line+.04)
    for x in cap:
        _pillar(m, wear, x, 1.42, line, color)
    for y in (.16, .8, 1.3):
        m[_IRON].block(a, b, y, y+.04, line+.1, line+.14, .88)
    for i in range(10):
        x = a+.05+(b-a-.1)*i/9
        _tube(detail[_IRON], (x, .16, line+.12), (x, 1.42, line+.12), .011, .008, 4, .9)
    if solid:
        m[_IRON].block(a+.02, b-.02, .16, 1.32, line+.125, line+.135, .74)
    for x, side in ((x0, 0.), (x1, -.14)):
        _cap(m, wear, x+side-.03, x+side+.17, 1.5, 1.55, line+.28, front, across=True)
        # A face do vizinho também mofa.
        length, wall = front-line-.28, Model()
        wall[color].block(-length/2, length/2, 0., 1.5, 0., .14, .84, front=False)
        outer = _Face(length, 1.5, 0., 0, color, 0)
        outer.shade = lambda x, y: .84
        if length > 1.5:
            _damp(outer.layer(DETAIL)[color], look, -length/2, length/2, 0., 1.05, -.002, lambda y: .84)
            u = look.uniform(-.25, .25)*(length-1.)
            wound = _wound(look, u-.45, u+.45, 0., look.uniform(.42, .92), grounded=True)
            outer.wounds.append(wound)
            _bare(outer, outer.layer(DETAIL), look, wound)
        outer.close(wall)
        place(m, wall, x, front-length/2, 1 if side else 3)
    if 'concertina' in traits:
        for lo, hi in ((x0, a-.32), (b+.32, x1)):
            if hi-lo > .5:
                _coil(m, lo, hi, 1.5, line+.14)
    if 'correio' in traits:
        box = Model()
        _mailbox(box, b+.14, .98)
        place(m, box, 0., line)
    if 'vasos' in traits and 'concertina' not in traits:
        for x in cap[:4]:
            if look.random() < .6:
                _pot(m, look, x, 1.5, line+.14, look.uniform(.12, .16), look.uniform(.2, .28))
    if 'trepadeira' in traits and solid:
        # Transborda do muro no lado mais largo.
        lo, hi = max(((x0, a), (b, x1)), key=lambda side: side[1]-side[0])
        hang = _Face(hi-lo, 1.5, 0., 0, color)
        _vine(hang, look, look.uniform(-.2, .2)*(hi-lo), 1.52, min(hi-lo-.4, look.uniform(1.6, 3.2)), -1.2)
        place(m, hang, (lo+hi)/2, line)
    elif 'trepadeira' in traits:
        spans = [span for span in spans if span[1]-span[0] > .7]
        widest = max(spans, key=lambda span: span[1]-span[0], default=None)
        for span in spans:
            if span == widest or wear.random() < .4:
                _climber(m, wear, *span, line, color)
    floor(m[_CONCRETE], a, b, line+.04, front, y=.002, ao=.88)
    weeds = Random(rng.random())
    # Pilares do telhadinho da frente, que nem toda casa tem.
    blocked = [(side*(w/2-.1), front-.99, .2) for side in (-1, 1)]
    if 'vasos' in traits:
        blocked.extend((entrance+side*1.04, front-.35, .34) for side in (-1, 1))
    if yard > 2.6 and x1-b > 2.4 and rng.random() < .35:
        x, z = x1-1.3, line+yard*.5
        tree(m, rng, x, z, rng.uniform(4.2, 5.4), canopy)
        blocked.append((x, z, .32))
    soil = m[_SOIL]
    for lo, hi in ((x0+.1, a), (b, x1-.1)):
        floor(soil, lo, hi, line+.16, front, y=.001, ao=.92, sample=.9)
    soil.uv = [(u/_SOIL_METERS, v/_SOIL_METERS) for u, v in soil.uv]
    for lo, hi in ((x0+.18, a), (b, x1-.18)):
        _weeds(m, weeds, lo, hi, line+.34, front-.1, blocked)


def _middle(length, pitch):
    count, at, _ = _bays(length, pitch)
    return at[count//2]


def _entrance(identifier, w):
    """Vão da porta da frente de uma casa."""
    count, at, _ = _bays(w, _PITCH['casa'])
    return at[count//2 if count % 2 else count//2-Random(f'porta/{identifier}').randrange(2)]


def porch(identifier, kind, w, h, d, lamp=None):
    """Lugar local da luz sobre a porta, ou None. `lamp` nulo deixa cerca de metade das portas acesas."""
    if kind == 'praca' or not (Random(f'luz/{identifier}').random() < .5 if lamp is None else lamp):
        return None
    x, y, out = {'casa': (_entrance(identifier, w), 2.3, .3), 'predio': (_middle(w, _PITCH['predio']), 2.46, .55),
                 'comercio': (0., min(3.9, h-.25), .3), 'galpao': (0., 4.2, .3),
                 'igreja': (min(3.4, w*.3)/2, min(3.7, h-.3), -1.1)}[kind]
    return x, y, -d/2-out


def lights(identifier, spot, x, z, turn):
    """Luz da porta, para a tabela de entidades da partida."""
    u, v = turned(spot[0], spot[2], turn)
    return {f'{identifier}/light/porta': dict(
        kind='light', public=True, position=[x+u, spot[1]-.12, z+v], power=3.2, range=7., radius=.06,
        color=[1., .72, .42], direction=[0., -1., 0.], angle=160.)}


def window_lights(identifier, kind, w, h, d, x, z, turn):
    """Itera (ID, luz) das janelas acesas, para a tabela de entidades, sem montar a malha; as da frente vêm primeiro."""
    bw, bd, shift, back = _bodied(kind, w, d)
    for (side, level, i), window in windows(identifier, kind, w, h, d).items():
        if window.lit:
            a, b = turned(window.u, -(bd if side % 2 == 0 else bw)/2-.3, side)
            u, v = turned(a+shift, b+back, turn)
            out = turned(0., -.8, side+turn)
            yield f'{identifier}/light/janela-{side}-{level}-{i}', dict(
                kind='light', public=True, position=[x+u, window.sill+window.h*.6, z+v], power=1.6, range=5., radius=.12,
                color=[1., .66, .36], direction=[out[0], -.6, out[1]], angle=150.)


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


def build(identifier, kind, color, w, h, d, lamp=None, yard=None, left=0., right=0., canopy=1):
    """Malha local de uma construção; `yard` é o recuo até a calçada, os lados, a folga dos vizinhos, e `canopy`,
    a densidade das copas da praça e do jardim."""
    rng, look = Random(f'cenario/{identifier}'), Random(f'acabamento/{identifier}')
    wear = Random(f'desgaste/{identifier}')  # Sequência à parte: o desgaste não muda o que as outras sorteiam.
    color = color or rng.choice(list(COLORS))
    m, panes = Model(), windows(identifier, kind, w, h, d)
    if kind == 'casa':
        entrance = _entrance(identifier, w)
        traits = set(Random(f'adornos/{identifier}').sample(_TRAITS, 4))
        _house(m, rng, look, traits, panes, w, h, d, color, entrance)
        if fenced(kind, yard):
            _yard(m, rng, look, wear, traits, w, -d/2, yard, left, right, entrance, color, canopy)
        elif 'correio' in traits:
            box = Model()
            _mailbox(box, entrance+copysign(.86, entrance), 1.1)
            place(m, box, 0., -d/2)
        if 'vasos' in traits:
            for side in (-1, 1):
                _pot(m, look, entrance+side*look.uniform(.98, 1.1), 0., -d/2-look.uniform(.3, .4),
                     look.uniform(.16, .24), look.uniform(.3, .46))
    elif kind == 'comercio':
        _store(m, rng, look, wear, panes, w, h, d, color, left, right)
    elif kind == 'praca':
        _plaza(m, rng, identifier, w, d, canopy)
    elif kind == 'predio':
        _block(m, rng, look, wear, panes, w, h, d, color)
    else:
        {'galpao': _shed, 'igreja': _church}[kind](m, rng, look, panes, w, h, d, color)
    if spot := porch(identifier, kind, w, h, d, lamp):
        x, y, z = spot
        m[_GLOW].block(x-.07, x+.07, y-.09, y+.03, z-.07, z+.07)
        m[_IRON].block(x-.1, x+.1, y+.03, y+.06, z-.1, z+.1, .85)
        m.layer(DETAIL)[_IRON].block(x-.015, x+.015, y+.06, y+.09, z, z+(.3 if kind != 'igreja' else .1), .85)
    return m
