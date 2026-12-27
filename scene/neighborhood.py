"""Monta as residências jogáveis no pacote VG10 e as ruas e o cenário nos setores ao lado dele."""
from collections import defaultdict
from copy import deepcopy
from dataclasses import replace
from functools import cached_property
from itertools import combinations
from math import atan2, ceil, floor, pi
from pathlib import Path
import struct
from typing import NamedTuple

import numpy as np

import acoustics
import bake
import cast
import construction
import editing
import fracture
import furniture
import grounds
import house
import life
import models
import paving
import polygons
import project
import scenery
import sectors
import seats
import stage
import streets
import studio
from structure import Building, Invalid


_MARGIN = 16.  # Terra em volta do último lote ou rua.
_PLAIN = 260., -.09  # O chão liso que continua até o horizonte: alcance e altura.
MAX_DOORS, MAX_SOUNDS = 120, 32
_GATE_HINGE = 3.10, grounds._STREET+.09


def _point(point, offset):
    return [p + d for p, d in zip(point, offset)]


def _rect(rect, offset):
    x, _, z = offset
    x0, z0, x1, z1 = rect
    return x0+x, z0+z, x1+x, z1+z


def _wall(wall, offset):
    x, y, z = offset
    # u e d continuam locais ao perfil; só a origem muda de referencial.
    return replace(wall, x=wall.x+x, floor=wall.floor+y, z=wall.z+z)


def _open_gate(x, z):
    a, b = _GATE_HINGE
    return a-(z-b), b+(x-a)


def _world(plan, offset, door_base):
    x, y, z = offset
    moved = set()

    def box_world(box):
        if id(box) in moved:
            return
        moved.add(id(box))
        if box.get('part') == 'gate/front':
            # Mesmo quarto de volta da serralheria em place_lot, sem um mover extra.
            cx, cy, cz = box['center']
            w, h, d = box['size']
            a, b = _open_gate(cx, cz)
            box['center'] = [a, cy, b]
            box['size'] = [d, h, w]
        box['center'] = _point(box['center'], offset)
        if 'motion' in box:
            box['motion'] += door_base
        if 'footprint' in box:
            cx, cz, u, v, a, b, low, high = box['footprint']
            box['footprint'] = cx+x, cz+z, u, v, a, b, low+y, high+y

    for box in plan.boxes:
        box_world(box)
    for boxes in plan.attachments.values():
        for box in boxes:
            box_world(box)
    for entity in plan.building.entities.values():
        fields = entity.components
        if 'position' in fields and entity.kind != 'building':
            fields['position'] = _point(fields['position'], offset)
        for end in ('a', 'b'):
            if end in fields:
                a, b = fields[end]
                fields[end] = a+x, b+z
        if 'opening' in fields:
            opening = fields['opening']
            fields['opening'] = dict(opening, center=_point(opening['center'], offset))
        if entity.kind == 'stairs':
            left, right, first, last = fields['rect']
            fields['rect'] = left+x, right+x, first+z, last+z
            fields['feet'] = 3*fields['floor'] + y
        elif 'rect' in fields:
            fields['rect'] = _rect(fields['rect'], offset)
        for box in entity.boxes:
            box_world(box)
    for asset in plan.assets:
        asset['position'] = _point(asset['position'], offset)
    plan.doors = [replace(door, wall=_wall(door.wall, offset)) for door in plan.doors]
    plan.panes = [(_point(center, offset), horizontal, vertical) for center, horizontal, vertical in plan.panes]
    plan.curtains = [(_wall(wall, offset), u) for wall, u in plan.curtains]
    if plan.stairs is not None:
        left, right, first, last = plan.stairs
        plan.stairs = left+x, right+x, first+z, last+z


def _homes(doc):
    return [key for key, building in doc.buildings.items()
            if building.entities[key].components['classification'] == 'playable']


def _playable(doc, primary):
    """Casas jogáveis na ordem das peças no pacote: a primária, se houver, vai à frente."""
    keys = _homes(doc)
    if primary is not None:
        if primary not in keys:
            raise Invalid(primary, 'classification', 'casa primária jogável ausente',
                          f'Declare {primary} com uma planta jogável')
        keys.remove(primary)
        keys.insert(0, primary)
    for key in keys:
        if doc.buildings[key].entities[key].components['position'][1] != 0:
            raise Invalid(key, 'position', 'casa jogável fora do nível da rua',
                          'Use Y = 0 para que a grade de luz e a rua tenham a mesma origem vertical')
    return keys


def _capacity(plans, items):
    doors = sum(len(plan.doors) for plan in plans.values())
    if doors > MAX_DOORS:
        raise ValueError(f'O bairro tem {doors} portas articuladas; o máximo do pacote é {MAX_DOORS}')
    sounds = sum(item['kind'] == 'sound' for item in items.values())
    if sounds > MAX_SOUNDS:
        raise ValueError(f'O bairro soma {sounds} sons nas casas jogáveis; o máximo do pacote é {MAX_SOUNDS}')


def _shared_area(road, other):
    """Área de pista em comum entre duas ruas quase paralelas; cruzamentos em ângulo não contam."""
    quads_a = road.line.band(-road.edge, road.edge)
    quads_b = other.line.band(-other.edge, other.edge)
    total = 0.
    for i, a in enumerate(quads_a):
        ua, va = road.line.ways[i]
        for j, b in enumerate(quads_b):
            u, v = other.line.ways[j]
            if abs(ua*v-va*u) < .34 and (common := polygons.intersect(a, b)):
                total += abs(polygons.area(common))
    return total


def check(doc, items):
    """Recusa na edição o que o preparo do pacote recusaria depois."""
    homes = _playable(doc, None)
    plans = {key: construction.plan(doc, key, []) for key in homes}
    _capacity(plans, items)
    for plan in plans.values():
        bake.light_grid(plan)
    outdoors = Outdoors(doc)
    terrains = {key: polygons.rect(*rect) for key, rect in outdoors.lots.items()}
    for a, b in combinations(terrains, 2):
        if polygons.overlaps(terrains[a], terrains[b]):
            raise Invalid(b, 'position', f'terreno sobre o de {a}', 'Afaste os terrenos das casas')
    plan = outdoors.plan
    for road in plan.streets:
        for other in plan.pairs[road.id]:
            if road.id < other.id and _shared_area(road, other) > 1.5*road.width*other.width:
                raise Invalid(other.id, 'position', f'rua sobre a rua {road.id}', 'Separe as ruas paralelas ou use uma só')
    owner = {id(quad): key for key, quads in plan.bands.items() for quad in quads}
    masks = polygons.Masks(quad for quads in plan.bands.values() for quad in quads)
    footprints = [(key, polygons.rect(*rect)) for key, rect in outdoors.lots.items()]
    footprints += outdoors.plots.items()
    for key, footprint in footprints:
        for mask in masks.near(footprint):
            if polygons.overlaps(footprint, mask):
                raise Invalid(key, 'position', f'construção sobre a rua {owner[id(mask)]}', 'Deixe livres a pista e a calçada')


def _lot(position):
    return _rect((grounds._LOT_LEFT, grounds._STREET, grounds._LOT_RIGHT, grounds._BACK), position)


def _footprint(building):
    root = building.entities[building.id]
    x, _, z = root.components['position']
    w, _, d = root.boxes[0]['size']
    return x-w/2, z-d/2, x+w/2, z+d/2


class Site(NamedTuple):
    """Lugar de uma construção de cenário: quartos de volta da frente e folgas até a calçada e os vizinhos."""
    turn: int
    yard: float | None
    left: float
    right: float


def _gap(rect, other, turn):
    """Distância do lado `turn` de `rect` até `other`, ou None se ele não estiver diante desse lado."""
    x0, z0, x1, z1 = rect
    a, b, c, d = other
    across = min(x1, c)-max(x0, a) if turn % 2 == 0 else min(z1, d)-max(z0, b)
    gap = (z0-d, a-x1, b-z1, x0-c)[turn]
    return gap if across > .5 and gap > -1e-6 else None


_REACH = 14.  # Até onde uma construção procura a rua para se virar.
_SIDE = 2.5  # Avanço máximo do muro para cada lado da casa.


def _strips(road, line, t0, t1):
    """Faixa de uma linha da rua; numa rua torta, em pedaços de até 4 m que acompanham a curva."""
    if road.straight:
        return line.band(t0, t1)
    steps = ceil((line.end-line.start)/4)
    return [quad for i in range(steps)
            for quad in line.band(t0, t1, line.start+4*i, min(line.start+4*i+4, line.end))]


def _near(box, rect):
    """A caixa está a até _REACH+10 metros do retângulo?"""
    reach = _REACH+10.
    return box[0] < rect[2]+reach and rect[0]-reach < box[2] and box[1] < rect[3]+reach and rect[1]-reach < box[3]


def _view(p, box, x, z, angle):
    """Caixa de p vista da construção em (x, z): gira de volta quando ela é girada."""
    return polygons.box(polygons.turned(p, x, z, -angle)) if angle else box


def _seen(items, rect, x, z, angle, dense):
    """Caixas dos pares (polígono, caixa) vistas da construção; numa planta densa, só as perto dela."""
    if dense:
        items = [item for item in items if _near(item[1], rect)]
    return [_view(p, box, x, z, angle) for p, box in items]


class Outdoors:
    """Ruas, terrenos e construções de cenário de um bairro, com o que se deduz da posição deles."""

    def __init__(self, doc):
        self.streets, self.lots, self.scenery, self.fields = [], {}, {}, {}
        self.angles, self.plots = {}, {}
        for key, building in doc.buildings.items():
            fields = building.entities[key].components
            self.fields[key] = fields
            self.angles[key] = fields.get('angle', 0)/90
            if fields['classification'] == 'street':
                self.streets.append(streets.street(key, fields))
                continue
            if fields['classification'] == 'playable':
                self.lots[key] = rect = _lot(fields['position'])
            else:
                self.scenery[key] = rect = _footprint(building)
            x, _, z = fields['position']
            p = polygons.rect(*rect)
            self.plots[key] = polygons.turned(p, x, z, self.angles[key]) if self.angles[key] else p
        self.plan = streets.layout(self.streets)
        self.streets = self.plan.streets

    @cached_property
    def outer(self):
        """Retângulo externo do terreno (x0, z0, x1, z1)."""
        boxes = [*self.lots.values(), *map(polygons.box, self.plots.values()),
                 *(polygons.box(p) for polys in (*self.plan.roads.values(), *self.plan.walks.values()) for p in polys)]
        x0, z0, x1, z1 = zip(*boxes)
        return min(x0)-_MARGIN, min(z0)-_MARGIN, max(x1)+_MARGIN, max(z1)+_MARGIN

    @cached_property
    def gates(self):
        """Faixas livres diante dos portões das casas jogáveis, até o outro lado da rua."""
        hinge = _GATE_HINGE[0]
        return [(x0-grounds._LOT_LEFT+hinge-.6, z0-14., x0-grounds._LOT_LEFT+hinge+2.6, z0)
                for x0, z0, *_ in self.lots.values()]

    @cached_property
    def furniture(self):
        signs = streets.signs(self.plan, self.gates)
        result = {}
        for road in self.streets:
            f = streets.furniture(road, self.plan, self.gates)
            result[road.id] = f._replace(items=[*f.items, *signs.get(road.id, ())])
        return result

    @cached_property
    def sites(self):
        edges, paved = [], []
        for road in self.streets:
            line, walk = self.plan.lines[road.id]
            pista = _strips(road, line, -road.edge, road.edge)
            if road.sidewalk:
                bordas = [quad for sign in (-1, 1)
                          for quad in _strips(road, walk, *sorted((sign*road.edge, sign*road.reach)))]
                edges += bordas
                paved += bordas
            else:
                edges += pista
            paved += pista
        dense = any(not road.straight for road in self.streets) or any(self.angles.values())
        # Caixas sem giro, calculadas uma vez; cada construção as vê girando de volta quando tem ângulo.
        edge_items = [(p, polygons.box(p)) for p in edges]
        paved_items = [(p, polygons.box(p)) for p in paved]
        neighbour_items = [(key, p, polygons.box(p)) for key, p in
                           (*((key, polygons.rect(*r)) for key, r in self.lots.items()),
                            *((key, self.plots[key]) for key in self.scenery))]
        result = {}
        for key, rect in self.scenery.items():
            x, _, z = self.fields[key]['position']
            angle = self.angles[key]
            seen_edges = _seen(edge_items, rect, x, z, angle, dense)
            seen_paved = _seen(paved_items, rect, x, z, angle, dense)
            neighbours = _seen([(p, box) for other, p, box in neighbour_items if other != key],
                               rect, x, z, angle, dense)
            fronts = {turn: min((gap for edge in seen_edges if (gap := _gap(rect, edge, turn)) is not None), default=None)
                      for turn in range(4)}
            near = [(gap, turn) for turn, gap in fronts.items() if gap is not None and gap <= _REACH]
            turn = self.fields[key].get('turn')
            if turn is None:
                turn = min(near)[1] if near else 0
            sides = []
            for side in (turn+3) % 4, (turn+1) % 4:
                room = min((gap/2 for other in neighbours if (gap := _gap(rect, other, side)) is not None), default=_SIDE)
                road = min((gap for other in seen_paved if (gap := _gap(rect, other, side)) is not None), default=_SIDE)
                sides.append(max(0., min(room, road, _SIDE)))
            result[key] = Site(turn, fronts[turn], *sides)
        return result

    def shape(self, key):
        """Tipo, cor, medidas locais (frente, altura, fundo) e luz na porta de uma construção."""
        fields = self.fields[key]
        w, h, d = fields['size']
        if self.sites[key].turn % 2:
            w, d = d, w
        return fields.get('kind', 'casa'), fields.get('color'), w, h, d, fields.get('lamp')

    def solids(self):
        """Caixas sólidas do exterior, em coordenadas do bairro e na ordem do arquivo."""
        result = []
        for key in self.scenery:
            x, _, z = self.fields[key]['position']
            site = self.sites[key]
            kind, _, w, h, d, _ = self.shape(key)
            boxes = scenery.solids(key, kind, w, h, d)
            if scenery.fenced(kind, site.yard):
                boxes += scenery.yard_solids(w, -d/2, site.yard, site.left, site.right)
            turn = site.turn+self.angles[key]
            result += [dict(scenery.oriented(box, x, z, turn), sound='alvenaria', solid=True) for box in boxes]
        for road in self.streets:
            result += [dict(s, solid=True) for s in streets.solids(road, self.furniture[road.id])]
        return result

    def lamps(self):
        """Luzes dos postes e das portas, por ID, em coordenadas do bairro."""
        result = {}
        for road in self.streets:
            result.update(streets.lights(road, self.furniture[road.id]))
        for key, site in self.sites.items():
            kind, _, *shape = self.shape(key)
            if spot := scenery.porch(key, kind, *shape):
                x, _, z = self.fields[key]['position']
                result.update(scenery.lights(key, spot, x, z, site.turn+self.angles[key]))
        return result


def ground(doc):
    """Retângulo externo do terreno (x0, z0, x1, z1), do bairro ou da planta isolada."""
    if not doc.neighborhood:
        x0, z0, x1, z1 = _lot((0, 0, 0))
        return x0-12., z0-12., x1+12., z1+12.
    return Outdoors(doc).outer


def volumes(doc):
    """Caixas sólidas do cenário e das ruas, em coordenadas do bairro; as giradas viram caixas alinhadas por faixas de .5 m."""
    result = []
    for solid in Outdoors(doc).solids():
        if list(solid['axis']) == [1, 0]:
            result.append(solid)
            continue
        x, y, z = solid['center']
        w, h, d = solid['size']
        cos, sin = solid['axis']
        p = polygons.turned(polygons.rect(x-w/2, z-d/2, x+w/2, z+d/2), x, z, atan2(sin, cos)/(pi/2))
        xs, zs = [px for px, _ in p], [pz for _, pz in p]
        x0, x1 = min(xs), max(xs)
        for k in range(floor(min(zs)*2), ceil(max(zs)*2)):
            q = polygons.intersect(p, polygons.rect(x0, k/2, x1, k/2+.5))
            if q:
                bx0, bz0, bx1, bz1 = polygons.box(q)
                result.append(dict(center=[(bx0+bx1)/2, y, (bz0+bz1)/2], size=[bx1-bx0, h, bz1-bz0],
                                   sound=solid['sound'], solid=solid['solid']))
    return result


def _rounded(polys):
    """Polígonos como listas de [x, z] arredondadas a milímetros, para o editor."""
    return [[[round(x, 3), round(z, 3)] for x, z in p] for p in polys]


def sheet(doc):
    """Planta do bairro para o editor: lotes, ruas, cômodos do térreo e terreno de uma casa na origem."""
    outdoors = Outdoors(doc)
    rows = []
    for key, building in doc.buildings.items():
        fields = outdoors.fields[key]
        position = fields['position']
        row = dict(id=key, type=fields['classification'], position=[position[0], position[2]])
        if key in outdoors.lots:
            rooms = [e.components for e in building.entities.values() if e.kind == 'room']
            row.update(rect=outdoors.lots[key], plan=fields['resource'], floors=1+max(room['floor'] for room in rooms),
                       rooms=[_rect(room['rect'], position) for room in rooms if room['floor'] == 0])
        elif key in outdoors.scenery:
            site = outdoors.sites[key]
            row.update(rect=outdoors.scenery[key], size=fields['size'], kind=fields.get('kind', 'casa'),
                       color=fields.get('color'), turn=fields.get('turn'), lamp=fields.get('lamp'), front=site.turn,
                       angle=fields.get('angle', 0))
        else:
            road = next(road for road in outdoors.streets if road.id == key)
            furniture = outdoors.furniture[key]
            row.update(rect=polygons.box([p for quad in road.line.band(-road.edge, road.edge) for p in quad]),
                       fields={name: fields[name] for name in streets.FIELDS if name in fields and name != 'path'},
                       path=[list(p) for p in road.path], line=[list(p) for p in road.line.points],
                       width=road.width, values=road.values,
                       lamps=[road.point(s, -(road.edge+.36)) for s in furniture.poles],
                       trees=[road.point(s, t) for s, t, _ in furniture.trees],
                       cars=[road.point(s, t) for s, t, *_ in furniture.cars],
                       items=[[x, z] for piece, x, z, *_ in furniture.items if piece not in ('bueiro', 'tampa')])
            if 'size' in fields:
                row['size'] = fields['size']
        rows.append(row)
    plan = outdoors.plan
    roads = [dict(id=road.id, road=_rounded(plan.roads[road.id]), walks=_rounded(plan.walks[road.id]),
                  medians=_rounded(plan.median(road))) for road in outdoors.streets]
    return dict(lots=rows, roads=roads, terrain=_lot((0, 0, 0)), exterior=doc.data.get('studio', {}).get('exterior', {}),
                options=dict(kinds=list(scenery.KINDS.items()), colors=list(scenery.COLORS.items()),
                             street=dict(kinds=[['', 'Clássica'], *map(list, streets.KINDS.items())],
                                         floors=list(streets.FLOORS.items()), ranges=streets.RANGES,
                                         toggles=list(streets.TOGGLES.items()),
                                         defaults={k: streets.defaults(k) for k in ('', *streets.KINDS)}),
                             exterior=studio.EXTERIOR_RANGE, life=life.options()))


def houses(doc, primary):
    """Plantas inteiras em coordenadas do bairro, na ordem do pacote, e a identidade do conjunto.

    Sem primária, todas as casas entram na ordem do arquivo; pode não haver nenhuma."""
    plans, layouts, doors = {}, {}, 0
    for key in _playable(doc, primary):
        plan = construction.plan(doc, key, [])
        layouts[key] = house.layout(plan.building)
        _world(plan, plan.building.entities[key].components['position'], doors)
        plans[key] = plan
        doors += len(plan.doors)
    return plans, bake.digest(list(layouts.items()))


def _mesh(surface, make_mesh, layer):
    return make_mesh(surface.positions, surface.normals, surface.uv, layer, surface.ao, surface.faces)


class _CombinedPlan(house.Plan):
    outdoors, volumes = None, ()

    def light_limits(self):
        # Sem casas, a grade guarda a luz ao ar livre: quem está fora dela usa a borda.
        return self.light_volumes()[0]

    def light_volumes(self):
        return self.volumes or [self.outdoors]


def _pieces(cache, key, dependencies, create):
    """Malhas de um `scenery.Model` do cache: [(sinalizadores, material, malha)]."""
    def build():
        model = create()
        items = [(flags, material, surface) for (flags, material), surface in model.surfaces.items() if surface.faces]
        yield np.array([flags for flags, *_ in items], dtype='<u4')
        yield np.array([material for _, material, _ in items])
        for *_, s in items:
            mesh = bake.make_mesh(s.positions, s.normals, s.uv, 0, s.ao, s.faces)
            yield mesh.vertices
            yield mesh.indices

    flags, materials, *arrays = cache.arrays('exterior', key, dependencies, build, label='ruas e cenário')
    return [(int(flag), str(material), bake.Mesh(*arrays[2*i:2*i+2]))
            for i, (flag, material) in enumerate(zip(flags, materials))]


def _placed(vertices, x, z, turn):
    """Leva uma malha local ao lote, em quartos de volta."""
    a, b = scenery.turned(1, 0, turn)
    rotation = np.array([[a, b], [-b, a]], dtype='<f4')  # Linhas: imagens de +X e +Z.
    vertices[:, [0, 2]] = vertices[:, [0, 2]] @ rotation + np.array([x, z], dtype='<f4')
    vertices[:, [3, 5]] = vertices[:, [3, 5]] @ rotation


class _Neighborhood:
    # Materiais do exterior que as casas também usam.
    PALETTE = (*grounds.MATERIALS, *scenery.COLORS, 'frame_recess', 'frame_walnut', 'interior_worktop', 'brass',
               'electrical_ivory', 'pickup_enamel', 'pickup_steel', 'pickup_rubber')

    def __init__(self, source, impacts, primary):
        self.primary = primary
        self.doc = source if isinstance(source, editing.Document) else editing.Document(source, neighborhood=True)
        self.positions = {key: building.entities[key].components['position']
                          for key, building in self.doc.buildings.items()}
        playable = _playable(self.doc, primary)
        self.hits = defaultdict(list)
        if not isinstance(impacts, (list, tuple)):
            raise ValueError('Informe uma sequência ordenada de impactos do bairro')
        for hit in impacts:
            target = hit.get('id') if isinstance(hit, dict) else None
            root, _, part = target.partition('/') if isinstance(target, str) else ('', '', '')
            if not part or root not in playable:
                raise Invalid(str(target), 'id', 'impacto fora de uma casa jogável', 'Use o ID completo da peça da casa')
            self.hits[root].append(hit)
        self.before = {key: construction.plan(self.doc, key, []) for key in playable}
        self.plans = {}
        self.fragments = []
        self.layouts = {}
        self.lost_switches = set()
        self.studio = studio.contents(self.doc.data)
        self.entities = studio.validate(self.doc, self.studio)
        _capacity(self.before, self.entities)
        self.outdoors = Outdoors(self.doc)

    def viewpoint(self):
        """Câmera inicial sem casa: em pé no meio da primeira rua, olhando ao longo dela."""
        if not self.outdoors.streets:
            x0, z0, x1, z1 = self.outdoors.outer
            return [(x0+x1)/2, 1.7, z0+4.], [(x0+x1)/2, 1.7, z1]
        road = self.outdoors.streets[0]
        (x, z), (u, v) = road.point(0.), road.point(min(8., road.length/2))
        return [x, 1.7, z], [u, 1.7, v]

    def compose(self, layer_names, procedural_index):
        # Registre a planta sem dano no mesmo atlas que renderiza a geometria final.
        # Até uma camada inteiramente arrancada segue com seu rótulo e índice reais.
        for plan in self.before.values():
            for box in plan.boxes:
                procedural_index(box['material'])
            for boxes in plan.attachments.values():
                for box in boxes:
                    procedural_index(box['material'])
        index = dict(layers=layer_names)
        # Sem primária, o prédio que reúne as peças não é nenhuma casa do bairro.
        combined = _CombinedPlan(Building('bairro', 'playable', (0, 0, 0)) if self.primary is None else
                                 Building(self.primary, 'playable', self.positions[self.primary]))
        combined.volumes = []
        x, _, z = self.viewpoint()[0]
        combined.outdoors = x-2, z-2, x+2, z+2, 3.
        for key, before in self.before.items():
            offset = self.positions[key]
            if self.hits[key]:
                after = construction.plan(self.doc, key, self.hits[key])
                for part in fracture.fracture(before, after, index)['fragments']:
                    for box in part['boxes']:
                        box['center'] = _point(box['center'], offset)
                    self.fragments.append(part)
                self.lost_switches.update(e.id for e in after.building.entities.values()
                                          if e.kind == 'switch' and not e.boxes)
            else:
                after = before
            self.layouts[key] = house.layout(after.building)
            names = {e.components['name']: f'{key}/{e.id.rsplit("/", 1)[-1]}'
                     for e in after.building.entities.values() if e.kind == 'room'}
            _world(after, offset, len(combined.doors))
            self.plans[key] = after
            combined.building.entities.update(after.building.entities)
            x, y, z = offset
            x0, z0, x1, z1, top = after.light_limits()
            combined.volumes.append((x0+x, z0+z, x1+x, z1+z, top+y))
            combined.zones.extend((names[name], a+x, b+z, c+x, d+z, floor+y)
                                  for name, a, b, c, d, floor in after.zones)
            for attr in ('boxes', 'doors', 'panes', 'curtains', 'lights', 'assets'):
                getattr(combined, attr).extend(getattr(after, attr))
            combined.attachments.update(after.attachments)
            if key == self.primary:
                combined.stairs = after.stairs
                combined.entrances = after.entrances
            elif lamp := after.building.entities.get(key+'/light/abajur'):
                combined.lights.append(lamp.components)
        return combined

    def volumes(self):
        return self.outdoors.solids()

    def posts(self):
        """Postes e luzes de porta para o rebote da luz na rua: posição, potência e raio."""
        return [[*lamp['position'], lamp['power'], lamp['radius']] for lamp in self.outdoors.lamps().values()]

    def lots(self):
        # As entradas e os contornos continuam locais à geometria do lote.
        for key, plan in self.before.items():
            yield self.positions[key], plan.outlines, plan.entrances

    def place_lot(self, meshes, offset, iron_layer):
        for mesh in meshes:
            vertices = mesh.vertices
            if len(vertices) and vertices[0, 8] == iron_layer:
                # A serralheria de grounds é agrupada; só a folha está no vão
                # entre pilares, na faixa do alinhamento frontal do terreno.
                x, y, z = vertices[:, :3].T
                gate = ((3.08 <= x) & (x <= 4.98) & (y <= 1.34) &
                        (grounds._STREET+.05 <= z) & (z <= grounds._STREET+.25))
                x[gate], z[gate] = _open_gate(x[gate], z[gate])
                vertices[gate, 3], vertices[gate, 5] = -vertices[gate, 5], vertices[gate, 3]
            if any(offset):
                vertices[:, :3] += offset

    def plain(self, make_mesh, procedural_index):
        """Chão liso em volta e por baixo de tudo: fecha o horizonte e o que ainda não carregou."""
        surface = grounds._Surface()
        x0, z0, x1, z1 = self.outdoors.outer
        reach, level = _PLAIN
        scenery.floor(surface, x0-reach, x1+reach, z0-reach, z1+reach, y=level, ao=.94, sample=40.)
        return _mesh(surface, make_mesh, procedural_index(grounds._EARTH))

    def chunks(self, cache, procedural_index):
        """Ruas, terreno e construções, com a camada de cada material, repartidos em setores."""
        outdoors = self.outdoors
        code = bake.source(streets, paving, polygons, furniture, scenery, grounds, bake.make_mesh)
        pieces = []

        def add(items, x, z, turn=None):
            for flags, material, mesh in items:
                mesh.vertices[:, 8] = procedural_index(material)
                if turn is not None:
                    _placed(mesh.vertices, x, z, turn)
                pieces.append((x, z, flags, mesh))

        for key in outdoors.scenery:
            x, _, z = self.positions[key]
            site, shape = outdoors.sites[key], outdoors.shape(key)
            yard = site.yard if scenery.fenced(shape[0], site.yard) else None
            arguments = (*shape, yard, site.left, site.right)
            add(_pieces(cache, ('construção', key), (code, arguments), lambda: scenery.build(key, *arguments)),
                x, z, site.turn+outdoors.angles[key])
        size = sectors.SIZE
        roads = {}

        def street_sector(cell):
            if not roads:
                roads.update(paving.build(outdoors.plan, outdoors.furniture, size))
            return roads.get(cell, scenery.Model())

        # As ruas se cruzam: a malha delas vale para o conjunto, guardada setor por setor.
        x0, z0, x1, z1 = outdoors.outer
        # A terra fica fora de lotes, calçadas, faixas de rua e praças.
        masks = polygons.Masks([*(polygons.rect(*r) for r in outdoors.lots.values()),
                                *(p for bands in outdoors.plan.bands.values() for p in bands),
                                *(outdoors.plots[key] for key in outdoors.scenery if outdoors.shape(key)[0] == 'praca')])
        layout = bake.digest([(road.id, sorted((k, repr(v)) for k, v in road.values.items()), road.path)
                              for road in outdoors.streets], [outdoors.gates, size], code)
        for i in range(int(x0//size), int(x1//size)+1):
            for j in range(int(z0//size), int(z1//size)+1):
                at = (i+.5)*size, (j+.5)*size
                add(_pieces(cache, ('ruas', i, j), (code, layout), lambda: street_sector((i, j))), *at)
                lo_x, lo_z = max(x0, i*size), max(z0, j*size)
                hi_x, hi_z = min(x1, (i+1)*size), min(z1, (j+1)*size)
                if lo_x >= hi_x or lo_z >= hi_z:
                    continue
                square = polygons.rect(lo_x, lo_z, hi_x, hi_z)
                earth = defaultdict(scenery.Model)
                for piece, _ in polygons.grid(square, 12.):
                    for rest in polygons.carve(piece, masks.near(piece)):
                        paving.flat(earth, grounds._EARTH, rest, -.016, .94, 6., size)
                add(((0, material, _mesh(surface, bake.make_mesh, 0))
                     for model in earth.values() for (_, material), surface in model.surfaces.items()
                     if surface.faces), *at)
        return sectors.group(pieces, bake.join_meshes)

    def write_studio(self, output, index):
        data, payload, _ = table(self.doc, self.studio, self.entities, index, self.primary,
                                 fragments=self.fragments, lost=self.lost_switches)
        with bake.staged(output) as file:
            file.write(stage.block(data))
            file.write(struct.pack('<I', len(payload)))
            file.write(payload)
            bake.replace(file, output)


def table(doc, d, entities, index, primary=None, previous=None, *, ready=True, fragments=(), lost=()):
    """Tabela do Studio do bairro inteiro, em coordenadas de mundo: (dados, modelos, chave dos modelos).

    Como em `stage.prepare`, `d` e `entities` podem ser de um rascunho, e a chave devolvida, passada em
    `previous`, evita reempacotar os mesmos modelos. `index` é o do pacote preparado com a mesma primária."""
    if ready:
        studio.validate_finishes(doc, d, entities, layers=index['layers'])
    positions = {key: building.entities[key].components['position'] for key, building in doc.buildings.items()}
    world = {}
    for name, entity in entities.items():
        if name in lost:
            continue
        if entity['kind'] == 'regra':  # Não tem lugar no mundo.
            world[name] = entity
            continue
        root = name.partition('/')[0]
        item = dict(entity, position=_point(entity['position'], positions[root]))
        if item.get('role') in ('table', 'chair', 'rug', 'radiogram') and root != primary:
            item['role'] = None
        if item['kind'] == 'asset' and name in d['bindings'] and name not in d['instances']:
            path = project.MODELS / item['resource']
            center, half = editing._shape(item['resource'], path.stat().st_mtime_ns)
            item.update(center=center.tolist(), half=half.tolist())
        if name in d['instances']:
            item['sound'] = acoustics.instance(d, name)
        world[name] = item
    stage.describe(d, world, index)
    outdoors = Outdoors(doc)
    world.update(outdoors.lamps())
    instances = {name: dict(item, position=world[name]['position']) for name, item in d['instances'].items()}
    # O empacotador precisa de um único prefixo para indexar os recursos.
    # Os IDs reais permanecem no Studio; modelos e texturas são deduplicados juntos.
    # As peças da vida entram só no pacote: no Studio elas não são editáveis.
    city = d.get('life', {}) if life.active(d.get('life', {})) else None
    moving = {} if city is None else {f'district/instance/frota-{i}': dict(resource=name)
                                      for i, name in enumerate(life.resources(city))}
    pack = dict(d, instances={**{f'district/instance/{i}': item for i, item in enumerate(instances.values())}, **moving})
    key = stage.model_key(pack, 'district')
    if previous and previous[0] == key:
        names, payload = previous[1], b''
    else:
        names, payload = models.pack(doc.path, pack, 'district')
    finishes = deepcopy(d.get('finishes', {}))
    for owner, item in finishes.items():
        for control in (*item.get('decals', ()), *item.get('lights', {}).values()):
            if 'position' in control:
                control['position'] = _point(control['position'], positions[owner])
        if owner != primary:
            # O motor só lê os acabamentos da primária; nas outras casas, o ajuste vai na própria luz.
            for name, light in item.get('lights', {}).items():
                if name in world:
                    world[name].update(light)
    removed = [[obj['batch'], obj['count'], obj['body'], obj['bodies']] for obj in index['objects']
               if obj['path'] in d.get('removed', {})]
    if 'absent' in index:
        removed.append([0, 0, *index['absent']])
    bindings = {name: graph for name, graph in d['bindings'].items() if name in world}
    npcs = {name: dict(npc, position=world[name]['position']) for name, npc in d.get('npcs', {}).items()}
    root = primary or ''
    studio_data = dict(instances=instances, graphs=d['graphs'], bindings=bindings, finishes=finishes,
                       npcs=npcs, motion=cast.bundle_motion(d.get('motion', {})))
    for section in ('players', 'rules', 'properties', 'items', 'actions'):
        if d.get(section):
            studio_data[section] = d[section]
    if paved := streets.pavement(outdoors.plan):
        studio_data['pavement'] = paved
    if d.get('treatments'):
        studio_data['treatments'] = d['treatments']
    data = dict(entities=world, names=names, removed=removed, layers=index['layers'],
                lamps=index['lamps'], root=root, sound=acoustics.resolve(d, index, root),
                devices=stage.devices(d, world), fragments=list(fragments),
                exterior=d.get('exterior', {}), ambients=d.get('ambients', {}),
                studio=studio_data)
    if ready:  # Antes disso, o pacote ainda tem as portas da planta anterior.
        data['doors'] = [name for key in _playable(doc, primary) for name in stage.doors(doc.buildings[key])]
    if city is not None:
        data['city'] = life.table(city, outdoors, names)
    seated = seats.find(doc.path.parent, d, world)
    if seated:
        data['seats'] = seated
    rests = seats.rests(doc.path.parent, d, world)
    if rests:
        data['rests'] = rests
    slip = acoustics.slips(d, index, root)
    if any(slip):
        data['slips'] = slip
    if primary in d.get('start', {}):
        start = d['start'][primary]
        data['start'] = dict(start, position=[a + b for a, b in zip(start['position'], positions[primary])])
    if creatures := stage.creatures(d, positions):
        data['creatures'] = creatures
        data['species'] = stage.species(creatures, ready)
    return data, payload, (key, names)


def build(source, impacts, output, library, primary='A', progress=lambda stage, share: None):
    """Prepara o VG10, seu índice, o Studio e o relatório isolado do bairro.

    `source` é o arquivo do bairro ou um `editing.Document` já montado, com rascunho por exemplo.
    A casa primária dá a câmera inicial, o abajur, os objetos interativos, a picape e os acabamentos.
    Com `primary=None` o pacote é a área do bairro: as casas, se houver, são todas secundárias."""
    neighborhood = _Neighborhood(source, impacts, primary)
    output, library = Path(output), Path(library)
    output.parent.mkdir(parents=True, exist_ok=True)
    scene = house.read_json(bake.SCENE_DIR / 'scene.json')
    if primary is None:
        scene['camera'], scene['target'] = neighborhood.viewpoint()
    else:
        for field in ('camera', 'target'):
            scene[field] = _point(scene[field], neighborhood.positions[primary])
    report = bake.bake(scene, neighborhood, library, output, removed=neighborhood.studio.get('removed', {}),
                       report_path=output.with_suffix('.report.json'), progress=progress)
    neighborhood.write_studio(output.with_suffix('.studio'), house.read_json(output.with_suffix('.edit.json')))
    return report
