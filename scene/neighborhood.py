"""Monta o bairro, suas casas jogáveis e os setores de terreno e cenário."""
from collections import defaultdict
from copy import deepcopy
from dataclasses import replace
from functools import cached_property
from itertools import chain, combinations, islice
from math import atan2, ceil, floor, isfinite, pi
import json
import os
from pathlib import Path
import struct
from typing import NamedTuple

import numpy as np

import acoustics
import bake
import bar_cmd_space
import cast
import construction
from architecture import FACADE
import editing
import fracture
import furniture
import grounds
import house
import life
import models
import vehicle
import vehicle_visual
import paving
import polygons
import project
import scenery
import sectors
import seats
import stage
import streets
import studio
import terrain_grid
import terrain_tiles
from structure import Building, Invalid


_MARGIN = 16.  # Terra em volta do último lote ou rua.
_PLAIN = 260., -.09  # O chão liso que continua até o horizonte: alcance e altura.
MAX_DOORS, MAX_SOUNDS = 120, 32


class PlayRegion(sectors.Region):
    """Retângulo do primeiro espaço jogável, com centro e raio em metros."""
    __slots__ = ()

    def touches(self, x0, z0, x1, z1):
        return (x0 <= self.x + self.radius and x1 >= self.x - self.radius
                and z0 <= self.z + self.radius and z1 >= self.z - self.radius)


def preview_region():
    """Recorte pedido pela janela ao processo da prévia temporária: BARAGGAN_PREVIEW_REGION=[x, z, raio em metros]."""
    text = os.environ.get('BARAGGAN_PREVIEW_REGION')
    if text is None:
        return None
    values = json.loads(text)
    if (not isinstance(values, list) or len(values) != 3
            or not all(type(v) in (int, float) and isfinite(v) for v in values) or values[2] <= 0):
        raise ValueError(f'BARAGGAN_PREVIEW_REGION inválida: {text}; use [x, z, raio] em metros')
    return sectors.Region(*map(float, values))


def _reaches(region, mesh):
    x, z = mesh.vertices[:, 0], mesh.vertices[:, 2]
    return region.touches(x.min(), z.min(), x.max(), z.max())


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


def _world(plan, offset, door_base):
    x, y, z = offset
    moved = set()

    def box_world(box):
        if id(box) in moved:
            return
        moved.add(id(box))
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
        world = doc.data.get('world')
        self.grid = world['grid'] if world is not None else None
        self.world = world if world is not None and world['enabled'] else None

    @cached_property
    def urban_bounds(self):
        """Retângulo com margem das construções, lotes e ruas; None sem nenhuma caixa."""
        boxes = [*self.lots.values(), *map(polygons.box, self.plots.values()),
                 *(polygons.box(p) for polys in (*self.plan.roads.values(), *self.plan.walks.values()) for p in polys)]
        if not boxes:
            return None
        x0, z0, x1, z1 = zip(*boxes)
        return min(x0)-_MARGIN, min(z0)-_MARGIN, max(x1)+_MARGIN, max(z1)+_MARGIN

    @cached_property
    def outer(self):
        """Retângulo externo do terreno (x0, z0, x1, z1): o declarado pela grade do mundo, se houver."""
        if self.world is None:
            bounds = self.urban_bounds
            if bounds is not None:
                return bounds
        if self.grid is None:
            # Bairro vazio sem grade: área plana de edição, sem rua nem casa.
            return -_MARGIN, -_MARGIN, _MARGIN, _MARGIN
        ox, oz = (float(v) for v in self.grid['origin'])
        width, depth = (float(v) for v in self.grid['size'])
        return ox, oz, ox+width, oz+depth

    @cached_property
    def gates(self):
        """Faixas livres diante dos portões das casas jogáveis, até o outro lado da rua."""
        hinge = grounds._GATE_HINGE[0]
        return [(x0-grounds._LOT_LEFT+hinge-.6, z0-14., x0-grounds._LOT_LEFT+hinge+2.6, z0)
                for x0, z0, *_ in self.lots.values()]

    @cached_property
    def doors(self):
        """Entradas das construções de cenário, na beira da calçada."""
        result = []
        for key, site in self.sites.items():
            kind, _, w, h, d, _ = self.shape(key)
            if site.yard is not None and (spot := scenery.porch(key, kind, w, h, d, True)):
                x, _, z = self.fields[key]['position']
                u, v = scenery.turned(spot[0], -d/2-site.yard, site.turn+self.angles[key])
                result.append((x+u, z+v))
        return result

    @cached_property
    def furniture(self):
        signs = streets.signs(self.plan, self.gates)
        result = {}
        for road in self.streets:
            f = streets.furniture(road, self.plan, self.gates, self.doors)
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

    @cached_property
    def aligned_solids(self):
        """Todas as chegadas neste bairro consultam as mesmas caixas."""
        return _aligned(self.solids())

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
        result += [dict(s, solid=True) for s in streets.drop_solids(self.drops)]
        return result

    @cached_property
    def drops(self):
        """Ramais de luz e telefone, do poste à fachada, por construção."""
        houses = {key: (*self.fields[key]['position'][::2], 0, 'terreno', 0., 0., 0.) for key in self.lots}
        for key, site in self.sites.items():
            kind, _, w, h, d, _ = self.shape(key)
            houses[key] = (*self.fields[key]['position'][::2], site.turn+self.angles[key], kind, w, h, d)
        return streets.drops(self.streets, self.furniture, houses, self.plots)

    def lamps(self):
        """Postes, portas e uma luz por fachada acesa, em coordenadas do bairro."""
        result = {}
        for road in self.streets:
            result.update(streets.lights(road, self.furniture[road.id]))
        for key, site in self.sites.items():
            kind, _, w, h, d, lamp = self.shape(key)
            x, _, z = self.fields[key]['position']
            turn = site.turn + self.angles[key]
            if spot := scenery.porch(key, kind, w, h, d, lamp):
                result.update(scenery.lights(key, spot, x, z, turn))
            result.update(islice(scenery.window_lights(key, kind, w, h, d, x, z, turn), 1))
        return result


def ground(doc):
    """Retângulo externo do terreno (x0, z0, x1, z1), do bairro ou da planta isolada."""
    if not doc.neighborhood:
        x0, z0, x1, z1 = _lot((0, 0, 0))
        return x0-12., z0-12., x1+12., z1+12.
    return doc.outdoors.outer


def volumes(doc):
    """Caixas sólidas do cenário e das ruas, em coordenadas do bairro; as giradas viram caixas alinhadas por faixas de .5 m."""
    return doc.outdoors.aligned_solids


def _aligned(solids):
    result = []
    for solid in solids:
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
    outdoors = doc.outdoors
    rows = []
    for key, building in doc.buildings.items():
        fields = outdoors.fields[key]
        position = fields['position']
        row = dict(id=key, type=fields['classification'], position=[position[0], position[2]])
        if key in outdoors.lots:
            rooms = [e.components for e in building.entities.values() if e.kind == 'room']
            row.update(rect=outdoors.lots[key], plan=fields['resource'], color=fields.get('color'), floors=1+max(room['floor'] for room in rooms),
                       rooms=[_rect(room['rect'], position) for room in rooms if room['floor'] == 0])
        elif key in outdoors.scenery:
            site = outdoors.sites[key]
            row.update(rect=outdoors.scenery[key], size=fields['size'], kind=fields.get('kind', 'casa'),
                       color=fields.get('color'), turn=fields.get('turn'), lamp=fields.get('lamp'), front=site.turn,
                       angle=fields.get('angle', 0), canopy=fields.get('canopy', 1))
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
                options=dict(kinds=list(scenery.KINDS.items()), colors=list(scenery.COLORS.items()), canopy=scenery.CANOPY,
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


_EARTH_LEVEL = -.016  # A terra entre as vias fica logo abaixo da pista.


def exterior_code():
    """Fontes que mudam a malha do exterior: a chave do cache."""
    return bake.source(streets, paving, polygons, furniture, scenery, grounds, bake.make_mesh)


def add_pieces(pieces, items, x, z, layer_of, hidden, turn=None, road_cover=None):
    """Junta a `pieces` as peças (x, z, sinalizadores, malha), com a camada do material gravada nos vértices."""
    for flags, material, mesh in items:
        # O material entra no atlas mesmo oculto: a ordem das camadas não muda.
        mesh.vertices[:, 8] = layer_of(material)
        if hidden:
            continue
        if turn is not None:
            _placed(mesh.vertices, x, z, turn)
        if road_cover is not None:
            mesh = road_cover.drape(mesh)
        pieces.append((x, z, flags, mesh))


def building_arguments(outdoors, key):
    """Argumentos de `scenery.build` para uma construção, na ordem dele."""
    site, shape = outdoors.sites[key], outdoors.shape(key)
    yard = site.yard if scenery.fenced(shape[0], site.yard) else None
    return (*shape, yard, site.left, site.right, outdoors.fields[key].get('canopy', 1))


def building_pieces(outdoors, key, cache, code, layer_of, hidden):
    """Peças de uma construção de cenário: (soltas, bloco), onde bloco é None ou (x, z, opacas) a fundir com as vizinhas."""
    x, _, z = outdoors.fields[key]['position']
    site, arguments = outdoors.sites[key], building_arguments(outdoors, key)
    rows = []
    add_pieces(rows, _pieces(cache, ('construção', key), (code, arguments), lambda: scenery.build(key, *arguments)),
               x, z, layer_of, hidden, site.turn+outdoors.angles[key])
    if outdoors.world is None or arguments[0] == 'praca':
        return rows, None
    loose = [row for row in rows if row[2] & scenery.BACKED_GLASS]
    opaque = [row for row in rows if not row[2] & scenery.BACKED_GLASS]
    return loose, (x, z, opaque) if opaque else None


def drop_pieces(outdoors, key, cache, code, layer_of, hidden):
    """Peças do ramal de luz de uma construção."""
    x, _, z = outdoors.fields[key]['position']
    drop, rows = outdoors.drops[key], []
    add_pieces(rows, _pieces(cache, ('ramal', key), (code, drop), lambda: furniture.drop(drop)), x, z, layer_of, hidden)
    return rows


def pavement_contacts(outdoors, studio_data):
    """Pegadas dos GLBs sólidos apoiados na pista, a partir dos limites da importação."""
    contacts = defaultdict(list)
    roads = outdoors.streets
    if not roads:
        return contacts
    for name, item in studio_data['instances'].items():
        if not item.get('solid', True):
            continue
        bounds = studio_data['imports'].get(item['resource'], {}).get('bounds')
        if not bounds:
            continue
        low, high = bounds
        scale, turn = item.get('scale', 1.), -item.get('yaw', 0.)/90
        half_x, half_z = (high[0]-low[0])*.5*scale, (high[2]-low[2])*.5*scale
        if min(half_x, half_z) < .24:
            continue
        ox, oz = scenery.turned((high[0]+low[0])*.5*scale, (high[2]+low[2])*.5*scale, turn)
        x, y, z = _point(item['position'], outdoors.fields[name.partition('/')[0]]['position'])
        x, z = x+ox, z+oz
        for road in roads:
            if abs(y + low[1]*scale + road.curb) > .07:
                continue
            if road.line.nearest((x, z))[0] < road.edge:
                contacts[road.id].append((x, z, turn, half_x, half_z))
    return contacts


def verge_blocks(outdoors, studio_data):
    """Contornos fora das calçadas onde o acostamento não planta: terrenos, portões, portas e objetos no chão."""
    blocked = [*outdoors.plots.values(), *(polygons.rect(*r) for r in outdoors.gates),
               *(polygons.rect(x-1.2, z-1.2, x+1.2, z+1.2) for x, z in outdoors.doors)]
    for name, item in studio_data['instances'].items():
        bounds = studio_data['imports'].get(item['resource'], {}).get('bounds')
        if bounds is None:
            continue
        lo, hi = bounds
        x, y, z = _point(item['position'], outdoors.fields[name.partition('/')[0]]['position'])
        scale, turn = item.get('scale', 1.), -item.get('yaw', 0.)/90
        if y + lo[1]*scale <= .09 and hi[0] > lo[0] and hi[2] > lo[2]:
            shape = polygons.rect(lo[0]*scale, lo[2]*scale, hi[0]*scale, hi[2]*scale)
            blocked.append([(x+u, z+v) for u, v in (scenery.turned(*p, turn) for p in shape)])
    return blocked


def street_meshes(outdoors, plan, contacts, blocked):
    """Malhas das ruas de `plan` por setor, com o acostamento; `plan` pode ser um recorte das ruas de `outdoors`."""
    meshes = paving.build(plan, outdoors.furniture, sectors.SIZE, gates=outdoors.gates, contacts=contacts)
    bands = [p for row in plan.bands.values() for p in row]
    paving.verges(meshes, plan, polygons.Masks([*bands, *blocked]), sectors.SIZE, _EARTH_LEVEL)
    return meshes


def earth_masks(outdoors):
    """Lotes, calçadas, faixas de rua e praças: onde a terra plana (sem mundo ativo) não entra."""
    bands = [p for row in outdoors.plan.bands.values() for p in row]
    return polygons.Masks([*(polygons.rect(*r) for r in outdoors.lots.values()), *bands,
                           *(outdoors.plots[key] for key in outdoors.scenery if outdoors.shape(key)[0] == 'praca')])


def earth_items(masks, i, j, bounds):
    """Peças de terra do setor (i, j) dentro de `bounds`, menos o que as máscaras cobrem."""
    size = sectors.SIZE
    x0, z0, x1, z1 = bounds
    lo_x, lo_z = max(x0, i*size), max(z0, j*size)
    hi_x, hi_z = min(x1, (i+1)*size), min(z1, (j+1)*size)
    if lo_x >= hi_x or lo_z >= hi_z:
        return []
    earth = defaultdict(scenery.Model)
    for piece, _ in polygons.grid(polygons.rect(lo_x, lo_z, hi_x, hi_z), 12.):
        for rest in polygons.carve(piece, masks.near(piece)):
            paving.flat(earth, grounds._EARTH, rest, _EARTH_LEVEL, .94, 6., size)
    return [(0, material, _mesh(surface, bake.make_mesh, 0))
            for model in earth.values() for (_, material), surface in model.surfaces.items() if surface.faces]


class _Neighborhood:
    # Materiais do exterior que as casas também usam.
    # O terreno já reservou seus materiais de malha. Areia e brita são canais, não alvos editáveis.
    PALETTE = (*scenery.COLORS, 'frame_recess', 'frame_walnut', 'interior_worktop', 'brass',
               'electrical_ivory', 'pickup_enamel', 'pickup_steel', 'pickup_rubber')

    preview = None  # Região local jogável ou prévia temporária; None monta o bairro inteiro.

    def __init__(self, source, impacts, primary, only=None):
        self.primary = primary
        self.doc = source if isinstance(source, editing.Document) else editing.Document(source, neighborhood=True)
        self.positions = {key: building.entities[key].components['position']
                          for key, building in self.doc.buildings.items()}
        playable = _playable(self.doc, primary) if only is None else [only]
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
        self.variants = {}  # Acabamento de casa que não a primária: {chave: (material, ajustes)}.
        self.fragments = []
        self.layouts = {}
        self.lost_switches = set()
        self.studio = studio.contents(self.doc.data)
        self.entities = studio.validate(self.doc, self.studio)
        self.concealed = bar_cmd_space.concealed(self.studio)
        if only is None:
            _capacity(self.before, self.entities)
        self.outdoors = self.doc.outdoors

    def shows(self, key):
        """A construção `key` alcança o recorte da prévia? Sem prévia, todas."""
        return self.preview is None or self.preview.touches(*polygons.box(self.outdoors.plots[key]))

    def viewpoint(self):
        """Câmera inicial sem casa: sobre o spawn do mundo ativo; senão, em pé na primeira rua."""
        world = self.outdoors.world
        if world is not None:
            import terrain_ops
            x, z = world['spawn']
            y = terrain_ops.sample(world, x, z).height + 1.7
            return [x, y, z], [x, y, z+1.]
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
            if key != self.primary:
                self._finish(key, after)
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

    def _finish(self, key, plan):
        """Marca as peças cujo acabamento o motor não separa: ele só lê o da casa primária.

        Uma peça ganha camada própria quando a casa ajusta o material, ou quando a primária o ajusta
        e a casa precisa continuar com o original. Ajustes iguais dividem a camada."""
        for box in chain(plan.boxes, *plan.attachments.values()):
            if (variant := self._variant(key, box['material'])) is not None:
                box['finish'] = variant

    def _variant(self, key, material):
        """Chave do acabamento que o material ganha na casa `key`, ou None se ele usa a camada comum."""
        if key == self.primary:
            return None
        finishes = self.studio.get('finishes', {})
        own = finishes.get(key, {}).get('materials', {})
        primary = finishes.get(self.primary, {}).get('materials', {}) if self.primary is not None else {}
        if material.startswith(FACADE):
            # A fachada segue a cor que a casa deu a essa tinta, nunca a textura ou o relevo dos cômodos.
            paint = own.get(f'procedural: {material.removeprefix(FACADE)}', {})
            settings = {k: paint[k] for k in ('color', 'roughness') if k in paint}
            if not settings:
                return None
            variant = f'{material}@{editing.digest(settings)[:8]}'
            self.variants[variant] = material, settings
            return variant
        label = f'procedural: {material}'
        if label not in own and label not in primary:
            return None
        settings = own.get(label, {})
        variant = f'{material}@{editing.digest(settings)[:8]}'
        self.variants[variant] = material, settings
        return variant

    def volumes(self):
        return self.outdoors.solids()

    def posts(self):
        """Postes e luzes de porta para o rebote da luz na rua: posição, potência e raio."""
        return [[*lamp['position'], lamp['power'], lamp['radius']] for lamp in self.outdoors.lamps().values()]

    def lots(self):
        # As entradas e os contornos continuam locais à geometria do lote.
        for key, plan in self.before.items():
            yield (self.positions[key], plan.outlines, plan.entrances, plan.facade,
                   self._variant(key, plan.facade))

    def plain(self, make_mesh, procedural_index):
        """Chão liso em volta e por baixo de tudo: fecha o horizonte e o que ainda não carregou."""
        surface = grounds._Surface()
        x0, z0, x1, z1 = self.outdoors.outer
        reach, level = _PLAIN
        scenery.floor(surface, x0-reach, x1+reach, z0-reach, z1+reach, y=level, ao=.94, sample=40.)
        return _mesh(surface, make_mesh, procedural_index(grounds._EARTH))

    def anchor(self, make_mesh, layer):
        """Triângulo de 1 cm enterrado sob o ponto inicial: a malha que o VG10 exige quando não há casa.

        O relevo fica inteiro nos setores, porque só neles o motor lê os pesos do solo pintado."""
        import terrain_ops
        world = self.outdoors.world
        x, z = world['spawn']
        y = terrain_ops.sample(world, x, z).height-1.
        return make_mesh(np.array([[x, y, z], [x, y, z+.01], [x+.01, y, z]]), np.tile([0., 1., 0.], (3, 1)),
                         np.zeros((3, 2)), layer, 1., np.array([[0, 1, 2]]))

    def chunks(self, cache, procedural_index, *, reduce_hlod):
        """Ruas, terreno e construções, com a camada de cada material, repartidos em setores."""
        outdoors = self.outdoors
        code = exterior_code()
        pieces = []
        block_sources = []
        active = outdoors.world is not None
        for key in filter(self.shows, outdoors.scenery):
            loose, block = building_pieces(outdoors, key, cache, code, procedural_index, 'buildings' in self.concealed)
            pieces.extend(loose)
            if block:
                block_sources.append(block)
        for key in filter(self.shows, outdoors.drops):
            pieces.extend(drop_pieces(outdoors, key, cache, code, procedural_index, 'buildings' in self.concealed))
        size = sectors.SIZE
        contacts = pavement_contacts(outdoors, self.studio)

        # Com mundo ativo, o terreno regional substitui a terra plana entre as vias.
        cover = None
        families = sectors.blocks(block_sources, bake.join_meshes, pieces, reduce_hlod)
        if active:
            import terrain_cover
            import terrain_grid
            import terrain_mesh
            cover = terrain_cover.Cover(outdoors)
            # Sem o desenho do chão, a colisão continua na grade de alturas do bloco do terreno.
            self.soil = {}
            ground = [] if 'terrain' in self.concealed else list(terrain_mesh.pieces(
                outdoors.world, bake.make_mesh, procedural_index(outdoors.world['material']), cache, cover=cover,
                used=self.soil, within=self.preview))
            grid = outdoors.world['grid']
            ox, oz = grid['origin']
            span = grid['region'] * grid['spacing']
            for x, z, _, mesh in ground:
                key = terrain_grid.region_key(grid, int((x-ox)/span), int((z-oz)/span))
                families.append(sectors.terrain_family(key, terrain_mesh.levels(mesh)))
            infra = outdoors.world.get('infrastructure', {}).values()
            if any(spec['kind'] in ('river', 'lake') for spec in infra):
                water = cover.water(bake.make_mesh, procedural_index(streets.GUTTER))  # Valida os contornos.
                if 'water' not in self.concealed:
                    pieces.extend(piece for piece in water
                                  if self.preview is None or _reaches(self.preview, piece[3]))
            if outdoors.urban_bounds is None:
                return sectors.prepare(pieces, bake.join_meshes, families)

        # As ruas se cruzam: a malha delas vale para o conjunto, guardada setor por setor.
        x0, z0, x1, z1 = bounds = outdoors.urban_bounds if active else outdoors.outer
        masks = None if active else earth_masks(outdoors)
        blocked = verge_blocks(outdoors, self.studio)
        plan = outdoors.plan
        if self.preview is None:
            cells = [(i, j) for i in range(int(x0//size), int(x1//size)+1)
                     for j in range(int(z0//size), int(z1//size)+1)]
        else:
            import regional_city  # Local: regional_city importa este módulo.
            cells = list(self.preview.cells(size, bounds))
            plan = regional_city.street_view(plan, cells)
        roads = {}

        def street_sector(cell):
            if not roads:
                roads.update(street_meshes(outdoors, plan, contacts, blocked))
            return roads.get(cell, scenery.Model())

        layout = bake.digest([(road.id, sorted((k, repr(v)) for k, v in road.values.items()), road.path)
                              for road in plan.streets], [outdoors.gates, outdoors.furniture, contacts, blocked, size], code)
        name = 'ruas' if self.preview is None else 'ruas da prévia'
        for i, j in cells:
            at = (i+.5)*size, (j+.5)*size
            if self.preview is None or plan.streets:
                add_pieces(pieces, _pieces(cache, (name, i, j), (code, layout), lambda: street_sector((i, j))), *at,
                           procedural_index, 'roads' in self.concealed, road_cover=cover)
            if not active:
                add_pieces(pieces, earth_items(masks, i, j, bounds), *at, procedural_index,
                           'terrain' in self.concealed)
        return sectors.prepare(pieces, bake.join_meshes, families)

    def write_studio(self, output, index, *, within=None):
        import terrain_block
        data, payload = game_table(self.doc, index, self.primary, self.entities,
                                   fragments=self.fragments, lost=self.lost_switches,
                                   parallel_models=within is None)
        extra = terrain_block.attach(data, self.doc.data.get('world'), within=within)
        terrain_block.attach_profiles(data, self.doc)
        if 'housing' in index:
            data['regional'] = dict(sectors=0, removed=[], terrain=[], housing=index['housing'])
        with bake.staged(output) as file:
            file.write(stage.block(data))
            file.write(struct.pack('<I', len(payload)))
            file.write(payload)
            if 'regional' in data:
                file.write(struct.pack('<I', 0))
            file.write(extra)
            bake.replace(file, output)


def game_table(doc, index, primary, entities=None, *, fragments=(), lost=(), parallel_models=False):
    """A tabela da partida não precisa montar de novo as plantas que já têm índice."""
    d = studio.contents(doc.data)
    if entities is None:
        entities = studio.validate(doc, d)
    data, payload, _ = table(doc, d, entities, index, primary, fragments=fragments, lost=lost,
                             parallel_models=parallel_models)
    # Vegetação oculta fica como instância parada, que leva a marca de fora do desenho.
    runtime = {} if 'vegetation' in bar_cmd_space.concealed(d) else pcg_runtime_graphs(doc.world)
    if runtime:
        data['pcg_runtime'] = dict(format=1, graphs=runtime)
        for graph in runtime.values():
            for ident in graph['slots']:
                del data['entities'][ident]
                del data['studio']['instances'][ident]
    return data, payload


def district_pack(d, instances=None):
    """Pacote do bairro: as instâncias dadas, na ordem dada (padrão: as de `d`), mais as peças da vida."""
    city = d.get('life', {}) if life.active(d.get('life', {})) else None
    moving = {} if city is None else {f'district/instance/frota-{i}': dict(resource=name)
                                      for i, name in enumerate(life.resources(city))}
    if instances is None:
        instances = d['instances'].values()
    return dict(d, instances={**{f'district/instance/{i}': item for i, item in enumerate(instances)}, **moving})


def pcg_items(world):
    """Itens PCG ativos de `world`, por ID: resultados não excluídos mais os manuais."""
    if world is None or not world['enabled']:
        return {}
    pcg = world.get('pcg')
    if pcg is None:
        return {}
    excluded = set(pcg['excluded'])
    items = {ident: item for ident, item in pcg['results'].items() if ident not in excluded}
    for ident, item in pcg['manual'].items():  # Manual não some quando o ID está em excluded.
        if ident in items:
            raise Invalid('pcg', 'id', f'ID {ident} aparece em results e manual', 'Remova a duplicata antes de montar o bairro')
        items[ident] = item
    return items


def pcg_runtime_graphs(world):
    """Grafos de runtime do mundo ativo, com o apoio no terreno: slots por ID, sem objetos já resolvidos.

    Só resultados de grafos com `runtime` verdadeiro, fora de excluded, manual e protected. Grafos sem slots não entram."""
    if world is None or not world['enabled']:
        return {}
    pcg = world.get('pcg')
    if pcg is None:
        return {}
    runtime = {name for name, graph in pcg['graphs'].items() if graph['runtime']}
    skipped = set(pcg['excluded']) | set(pcg['manual']) | set(pcg['protected'])
    eligible = {ident: item for ident, item in pcg['results'].items() if item['graph'] in runtime and ident not in skipped}
    if not eligible:
        return {}
    import terrain_ops  # Local: terrain_ops importa pcg_ops, que importa este módulo.
    points = [(item['position'][0], item['position'][2]) for item in eligible.values()]
    ground = terrain_ops.sample_many(world, points)
    graphs = {}
    for ident, item in eligible.items():
        x, y, z = item['position']
        surface = ground[(x, z)]
        if surface is None:
            raise Invalid('pcg', 'position', f'{ident} fora da grade do terreno', 'Mova o grafo para dentro do terreno')
        slot = dict(resource=item['resource'], xz=[x, z], offset=y-surface.height, yaw=item['yaw'],
                    scale=item['scale'], solid=item['solid'], normal=item['normal'])
        if 'trunk' in item:
            slot['trunk'] = item['trunk']
        graph = graphs.setdefault(item['graph'], dict(seed=pcg['graphs'][item['graph']]['seed'], slots={}))
        graph['slots'][ident] = slot
    return graphs


def pcg_entries(doc, d, world):
    """Instâncias e entidades do mundo derivadas dos itens PCG, com recursos validados."""
    instances, entities = {}, {}
    for ident, item in pcg_items(world).items():
        _pcg_resource(doc, d, item['resource'])
        instances[ident] = dict(item)
        entities[ident] = dict(item, kind='asset', sound=0, name=ident)
    return instances, entities


def _pcg_resource(doc, d, resource):
    """Recurso PCG: importado, ou relativo a MODELS sem escapar da pasta, e sempre um GLB existente."""
    try:
        file = models.source(doc.path.parent, d['imports'], resource)
    except ValueError as error:
        raise Invalid('pcg', 'resource', str(error), 'Importe o GLB ou use um caminho dentro de modelos') from error
    if resource not in d['imports'] and not file.is_relative_to(project.MODELS.resolve()):
        raise Invalid('pcg', 'resource', f'{resource}: fora da pasta de modelos', 'Use um caminho dentro de modelos')
    if not file.is_file():
        raise Invalid('pcg', 'resource', f'{resource}: GLB ausente', 'Importe o GLB ou corrija o caminho')
    return file


def _cards(world, instances):
    if not instances:
        return {}
    import pcg_schema
    active = {item['resource'] for item in instances.values()}
    return {key: start for key, start in sorted(pcg_schema.impostors(world['pcg']['graphs']).items())
            if key in active}


def _district_pack_pcg(d, instances):
    """Pacote do bairro com as instâncias da fonte e as PCG dadas, sem gravar nada em `d`."""
    return district_pack(d, chain(d['instances'].values(), instances.values()))


def terrain_budget(doc, d, world):
    """Custo do atlas do bairro com a paleta de solo de `world`; None sem superfície nem PCG ativos."""
    if world is None or not world['enabled']:
        return None
    instances, _ = pcg_entries(doc, d, world)
    if 'surface' not in world and not instances:
        return None
    palette = 0
    if 'surface' in world:
        terrain_tiles.signature(world)  # Valida as texturas antes de contar as camadas.
        palette = len(world['surface']['palette'])
    return models.budget(doc.path, _district_pack_pcg(d, instances), 'district', palette,
                         cards=_cards(world, instances))


def terrain_capacity(doc, d):
    """Capacidade do atlas do bairro só com as camadas de modelo, antes de escolher a paleta."""
    instances, _ = pcg_entries(doc, d, doc.data.get('world'))
    return models.budget(doc.path, _district_pack_pcg(d, instances), 'district', 0,
                         cards=_cards(doc.data.get('world'), instances))


def table(doc, d, entities, index, primary=None, previous=None, *, ready=True, fragments=(), lost=(),
          packed=None, parallel_models=False):
    """Tabela do Studio do bairro inteiro, em coordenadas de mundo: (dados, modelos, chave dos modelos).

    Como em `stage.prepare`, `d` e `entities` podem ser de um rascunho, e a chave devolvida, passada em
    `previous` evita reempacotar os mesmos modelos. `index` é o do pacote preparado com a mesma primária."""
    city = d.get('life', {}) if life.active(d.get('life', {})) else None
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
    outdoors = doc.outdoors
    world.update(outdoors.lamps())
    pcg_instances, pcg_entities = pcg_entries(doc, d, doc.data.get('world'))
    clash = pcg_instances.keys() & (world.keys() | d['instances'].keys())
    if clash:
        raise Invalid('pcg', 'id', f'ID {sorted(clash)[0]} colide com entidade do bairro', 'Troque o ID do grafo')
    if 'vegetation' in bar_cmd_space.concealed(d):
        for item in pcg_entities.values():
            item['concealed'] = True
    world.update(pcg_entities)
    instances = {name: dict(item, position=world[name]['position']) for name, item in d['instances'].items()}
    # O empacotador precisa de um único prefixo para indexar os recursos.
    # Os IDs reais permanecem no Studio; modelos e texturas são deduplicados juntos.
    # As peças da vida entram só no pacote: no Studio elas não são editáveis.
    pack = district_pack(d, chain(instances.values(), pcg_instances.values()))
    key = stage.model_key(pack, 'district')
    terrain = doc.data.get('world')
    textured = terrain is not None and terrain['enabled'] and 'surface' in terrain
    cards = _cards(terrain, pcg_instances)
    if cards:
        key = (key, 'cards-v1', tuple(cards))
    if textured:
        key = (key, terrain_tiles.signature(terrain))
    if packed is not None:
        # Na abertura do mundo a janela lê os modelos direto do mesmo .studio.
        names, payload = packed['names'], b''
    elif previous and previous[0] == key:
        names, payload = previous[1], b''
    else:
        names, payload = models.pack(doc.path, pack, 'district', cards=cards,
                                     terrain_tiles=terrain_tiles.tiles(terrain) if textured else (),
                                     parallel=parallel_models)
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
    if primary is not None:
        # Os decalques das outras casas, já em coordenadas de mundo, seguem com os da primária até o limite do motor.
        others = [mark for owner, item in finishes.items() if owner != primary for mark in item.get('decals', ())]
        if others:
            home = finishes.setdefault(primary, {})
            home['decals'] = [*home.get('decals', ()), *others][:8]
    removed = [[obj['batch'], obj['count'], obj['body'], obj['bodies']] for obj in index['objects']
               if obj['path'] in d.get('removed', {})]
    if 'absent' in index:
        removed.append([0, 0, *index['absent']])
    bindings = {name: graph for name, graph in d['bindings'].items() if name in world}
    npcs = {name: dict(npc, position=world[name]['position']) for name, npc in d.get('npcs', {}).items()}
    root = primary or ''
    studio_data = dict(instances={**instances, **pcg_instances}, graphs=d['graphs'], bindings=bindings, finishes=finishes,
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
    if cards:
        # Mantém a associação mesmo quando write_studio troca as entidades por slots de runtime.
        first = max(names.values()) + 1
        by_resource = {key: [first+i, start] for i, (key, start) in enumerate(cards.items())}
        data['impostors'] = {ident: by_resource[item['resource']] for ident, item in pcg_instances.items()
                             if item['resource'] in cards}
    if ready:  # Antes disso, o pacote ainda tem as portas da planta anterior.
        data['doors'] = [name for key in _playable(doc, primary) for name in stage.doors(doc.buildings[key])]
    if city is not None:
        data['city'] = life.table(city, outdoors, names)
    if primary in positions and (truck := vehicle.load()) is not None:
        data.update(vehicle_visual.package(truck, positions[primary]))
    if packed is not None:
        # A publicação já resolveu o apoio dos móveis nas mesmas poses em coordenadas de mundo.
        for field in ('seats', 'rests'):
            if field in packed:
                data[field] = packed[field]
    else:
        if seated := seats.find(doc.path.parent, d, world):
            data['seats'] = seated
        if rests := seats.rests(doc.path.parent, d, world):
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


def build(source, impacts, output, library, primary='A', progress=lambda stage, share: None, *,
          for_editor=False, play_region=None):
    """Prepara o VG10, seu índice, o Studio e o relatório isolado do bairro.

    `source` é o arquivo do bairro ou um `editing.Document` já montado, com rascunho por exemplo.
    A casa primária dá a câmera inicial, o abajur, os objetos interativos, a picape e os acabamentos.
    Com `primary=None` o pacote é a área do bairro: as casas, se houver, são todas secundárias.
    Para o editor, prepara os modelos em vez de publicar a tabela fechada do Studio.
    `play_region` é um recorte retangular jogável (x, z, raio em metros), não uma prévia do editor."""
    if play_region is not None and for_editor:
        raise ValueError('A região jogável não é uma prévia do editor.')
    neighborhood = _Neighborhood(source, impacts, primary)
    if play_region is not None:
        message = 'A abertura local deve ficar dentro do terreno jogável.'
        world = neighborhood.doc.data.get('world')
        try:
            if (not world or not world['enabled'] or len(play_region) != 3
                    or not all(type(v) in (int, float) and isfinite(v) for v in play_region)):
                raise ValueError(message)
            play_region = PlayRegion(*map(float, play_region))
            grid = world['grid']
            nx, nz = terrain_grid.validate_grid(grid)
            ox, oz = grid['origin']
            spacing = grid['spacing']
            if (play_region.radius <= 0 or not ox <= play_region.x <= ox + nx * spacing
                    or not oz <= play_region.z <= oz + nz * spacing):
                raise ValueError(message)
        except (KeyError, TypeError, ValueError, OverflowError) as error:
            raise ValueError(message) from error
    neighborhood.preview = play_region if play_region is not None else preview_region() if for_editor else None
    output, library = Path(output), Path(library)
    output.parent.mkdir(parents=True, exist_ok=True)
    scene = house.read_json(bake.SCENE_DIR / 'scene.json')
    if primary is None:
        scene['camera'], scene['target'] = neighborhood.viewpoint()
    else:
        for field in ('camera', 'target'):
            scene[field] = _point(scene[field], neighborhood.positions[primary])
    import house_mesh
    house_mesh.lighting(scene, neighborhood.studio)
    report = bake.bake(scene, neighborhood, library, output, removed=neighborhood.studio.get('removed', {}),
                       report_path=output.with_suffix('.report.json'), progress=progress)
    index_path = output.with_suffix('.edit.json')
    index = house.read_json(index_path)
    if neighborhood.outdoors.world is not None and 'houses' in index:
        import world_sources
        index['source_stamps'] = world_sources.files(neighborhood.doc, index)
        grid = neighborhood.outdoors.world['grid']
        index['chunk_soil'] = {world_sources.soil_key(grid, at): list(ids)
                               for at, ids in neighborhood.soil.items() if ids}
        index_path.write_bytes(stage.block(index)[4:])
    if for_editor:
        # A janela monta a tabela com o rascunho vigente, que pode mudar durante o preparo.
        d = neighborhood.studio
        resources = {item['resource'] for item in d['instances'].values()}
        resources.update(item['resource'] for item in pcg_items(neighborhood.doc.data.get('world')).values())
        if life.active(d.get('life', {})):
            resources.update(life.resources(d['life']))
        models.warm(neighborhood.doc.path.parent, d['imports'], resources,
                    lambda n, total: progress(f'Preparando modelos ({n}/{total})', .92 + .07*n/total))
        progress('Abrindo a cena', .99)
    else:
        neighborhood.write_studio(output.with_suffix('.studio'), index, within=play_region)
    return report
