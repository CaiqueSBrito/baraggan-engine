"""Reconstrução regional do exterior: o que uma edição mudou no bairro e só as famílias SEC2 disso.

`City` resume um estado do bairro em elementos com o lugar que cada um ocupa; `diff` compara os resumos, sem
montar malha; `families` monta de novo apenas os setores e blocos pedidos, com as mesmas funções do preparo."""

from copy import copy
from functools import cached_property
from typing import NamedTuple

import acoustics
import bake
import bar_cmd_space
import editing
import neighborhood
import polygons
import scenery
import sectors
import streets
import studio
import terrain
import terrain_block
import terrain_cover
import terrain_profile
import terrain_resize

_MARGIN = 2.  # Quanto uma rua desenha além da faixa dela: acostamento, sarjeta, tufos.
_AROUND = 3.  # Alcance do que o mobiliário marca no chão em volta: sombra, canteiro, folhas.


class Dirty(NamedTuple):
    sectors: set  # (sx, sz) das famílias de cenário a refazer.
    blocks: set  # (bx, bz) das famílias de bloco a refazer.
    terrain: list  # Retângulos (x0, z0, x1, z1) cujo desenho do terreno muda com as vias e os lotes.
    houses: set  # IDs de casas jogáveis com uma ou mais famílias próprias alteradas.
    profiles: bool = False  # As faixas de via e água da grade de alturas mudaram.


class _Effect(NamedTuple):
    ground: tuple = ()  # (polígono, margem) desenhado no chão: os setores que alcança.
    piece: tuple | None = None  # (x, z) de uma peça inteira, que vai ao setor do centro.
    block: tuple | None = None  # (x, z) de uma construção que se funde com as do bloco.
    terrain: tuple = ()  # Retângulos do terreno a redesenhar.
    house: str | None = None
    profiles: bool = False


def _grown(box, d):
    return box[0]-d, box[1]-d, box[2]+d, box[3]+d


def _cell(x, z, size=sectors.SIZE):
    return int(x//size), int(z//size)


def _range(box, size=sectors.SIZE):
    x0, z0, x1, z1 = box
    return ((i, j) for i in range(int(x0//size), int(x1//size)+1) for j in range(int(z0//size), int(z1//size)+1))


def _cells(poly, margin):
    """Setores que o polígono convexo, com a margem, alcança."""
    size = sectors.SIZE
    for i, j in _range(_grown(polygons.box(poly), margin)):
        square = polygons.rect(*_grown((i*size, j*size, (i+1)*size, (j+1)*size), margin))
        if polygons.overlaps(poly, square):
            yield i, j


def _around(x, z, radius=_AROUND):
    return _Effect(ground=((polygons.rect(x-radius, z-radius, x+radius, z+radius), 0.),))


class City:
    """Um estado do bairro, só para leitura. Guarde o do estado publicado: o próximo `diff` o reaproveita."""

    def __init__(self, doc):
        self.doc = doc
        self.outdoors = doc.outdoors
        self.studio = studio.contents(doc.data)
        self.hidden = bar_cmd_space.concealed(self.studio)
        self.world = self.outdoors.world

    @cached_property
    def roads(self):
        return {road.id: road for road in self.outdoors.streets}

    @cached_property
    def elements(self):
        """{(tipo, identidade...): efeito}; um elemento igual nos dois estados não muda nada."""
        outdoors, plan, result = self.outdoors, self.outdoors.plan, {}
        active = self.world is not None
        spacing = float(outdoors.grid['spacing']) if active else 0.
        hide_roads, hide_buildings = 'roads' in self.hidden, 'buildings' in self.hidden
        size = sectors.SIZE

        for road in outdoors.streets:
            ident = road.id
            bands = plan.bands[ident]
            drawn = (road._key, plan.spans[ident], plan.crosswalks[ident], plan.medians[ident],
                     plan.roads[ident], plan.walks[ident], bands)
            result['rua', ident, hide_roads, repr(drawn)] = _Effect(ground=tuple((p, _MARGIN) for p in bands))
            line = plan.lines[ident][0].points
            if active:
                result['leito', ident, repr((line, road.reach))] = _Effect(terrain=tuple(
                    _grown(polygons.box(p), 1.5*spacing) for p in bands), profiles=True)
            items = outdoors.furniture[ident]
            posts = streets.posts(road, items)
            for i, (x, z, turn) in enumerate(posts):
                result['poste', ident, hide_roads, i, len(posts), x, z, turn] = _around(x, z)
            for i, (a, b) in enumerate(zip(posts, posts[1:])):
                x, z = road.point((items.poles[i]+items.poles[i+1])/2, -road.edge)
                result['fio', ident, hide_roads, i, a, b] = _Effect(piece=(x, z))
            for s, t, height in items.trees:
                x, z = road.point(s, t)
                result['árvore', ident, hide_roads, x, z, height, road.canopy] = _around(x, z)
            for i, (s, t, way, color, skew) in enumerate(items.cars):
                x, z = road.point(s, t)
                heading = road.heading(s)+skew+(0 if way > 0 else 2)
                result['carro', ident, hide_roads, i, x, z, heading, repr(color), road.curb] = _around(x, z)
            for kind, x, z, turn, y, extra in items.items:
                result['peça', ident, hide_roads, kind, x, z, turn, y, repr(extra)] = _around(x, z)

        for gate in outdoors.gates:
            result['portão', hide_roads, gate] = _Effect(ground=((polygons.rect(*gate), 1.5),))
        for ident, rows in neighborhood.pavement_contacts(outdoors, self.studio).items():
            for x, z, turn, half_x, half_z in rows:
                result['contato', ident, hide_roads, x, z, turn, half_x, half_z] = _around(x, z, max(half_x, half_z)+1.)
        for poly in neighborhood.verge_blocks(outdoors, self.studio):
            result['recuo', hide_roads, repr(poly)] = _Effect(ground=((poly, 1.5),))

        hide_earth = 'terrain' in self.hidden
        bounds = None if active else outdoors.outer
        if bounds is not None:
            # Sem mundo ativo, a terra plana entre as vias é parte dos setores.
            for i, j in _range(bounds):
                clipped = (max(bounds[0], i*size), max(bounds[1], j*size),
                           min(bounds[2], (i+1)*size), min(bounds[3], (j+1)*size))
                result['terra', hide_earth, clipped] = _Effect(piece=((i+.5)*size, (j+.5)*size))
            squares = [outdoors.plots[key] for key in outdoors.scenery if outdoors.shape(key)[0] == 'praca']
            for poly in (*(polygons.rect(*r) for r in outdoors.lots.values()), *squares):
                result['máscara', hide_earth, repr(poly)] = _Effect(ground=((poly, 0.),))

        for key in outdoors.scenery:
            x, _, z = outdoors.fields[key]['position']
            arguments = neighborhood.building_arguments(outdoors, key)
            turn = outdoors.sites[key].turn+outdoors.angles[key]
            merged = (x, z) if active and arguments[0] != 'praca' else None
            result['prédio', key, hide_buildings, x, z, turn, repr(arguments)] = _Effect(piece=(x, z), block=merged)
        for key, drop in outdoors.drops.items():
            x, _, z = outdoors.fields[key]['position']
            result['ramal', key, hide_buildings, x, z, repr(drop)] = _Effect(piece=(x, z))

        if active:
            infra = self.world.get('infrastructure') or {}
            waters = sorted(ident for ident, spec in infra.items() if spec['kind'] in ('river', 'lake'))
            if waters:
                meshes = terrain_cover.Cover(outdoors, streets=()).water(bake.make_mesh, 0)
                for ident, (x, z, _, mesh) in zip(waters, meshes):
                    result['água', ident, 'water' in self.hidden, mesh.vertices[:, :3].tobytes()] = _Effect(
                        piece=(x, z), profiles=True)

        for row in self.doc.data['buildings']:
            key = row['id']
            if key not in outdoors.lots:
                continue
            # As instâncias são determinadas pela planta e pela substituição local. Não serializar
            # as caixas e as ferragens de todas as casas para decidir qual delas foi editada.
            result['casa', key, editing.digest(row)] = _Effect(house=key)
            y = outdoors.fields[key]['position'][1]
            result['lote', key, outdoors.lots[key], y] = _Effect(
                terrain=(_grown(outdoors.lots[key], 1.5*spacing),) if active else ())
        return result

    def axis(self, ident, imported):
        """Trechos ((x, z), cota, (x, z), cota) com que o chão de uma via é levantado."""
        road = self.roads.get(ident)
        if road is None:
            return set()
        spec = (self.world.get('infrastructure') or {}).get(ident)
        if spec is not None and spec['kind'] == 'road':
            path, levels = terrain_profile.axis(self.world, spec, imported)
        else:
            path = [(float(x), float(z)) for x, z in road.line.points]
            levels = [0.]*len(path)
        return {(a, float(p), b, float(q)) for a, b, p, q in zip(path, path[1:], levels, levels[1:])}

    def exterior_boxes(self):
        """Colisores do exterior no formato do delta, na ordem em que o pacote os grava."""
        return [dict(center=list(box['center']), size=list(box['size']), axis=list(box.get('axis', (1, 0))),
                     sound=acoustics.MATERIALS.index(box['sound'])) for box in self.outdoors.solids()]

    def profiles(self):
        """Faixas de via e água da grade de alturas: {'roads': [...], 'waters': [...]}."""
        data = dict(height_grid={})
        terrain_block.attach_profiles(data, self.doc)
        return data['height_grid']


def _profile_effects(before, after, rects):
    """Trechos de via cujo levantamento mudou: o perfil que segue o solo depende do relevo editado."""
    old_specs = before.world.get('infrastructure') or {}
    new_specs = after.world.get('infrastructure') or {}
    spacing = float(after.world['grid']['spacing'])
    old_raw = new_raw = None
    for ident in before.roads.keys() | after.roads.keys():
        old, new = old_specs.get(ident), new_specs.get(ident)
        profiles = [spec for spec in (old, new) if spec is not None and spec['kind'] == 'road']
        if not profiles:
            continue
        if old == new:
            if new['mode'] != 'follow':
                continue
            xs, zs = zip(*new['path'])
            box = _grown((min(xs), min(zs), max(xs), max(zs)), spacing)
            if not any(x0 <= box[2] and box[0] <= x1 and z0 <= box[3] and box[1] <= z1 for x0, z0, x1, z1 in rects):
                continue
        old_raw = terrain.imported(before.world) if old_raw is None else old_raw
        new_raw = terrain.imported(after.world) if new_raw is None else new_raw
        for segment in before.axis(ident, old_raw) ^ after.axis(ident, new_raw):
            (ax, az), _, (bx, bz), _ = segment
            box = min(ax, bx), min(az, bz), max(ax, bx), max(az, bz)
            road = after.roads.get(ident) or before.roads[ident]
            blend = max(spec['width']/2+spec['blend'] for spec in profiles)
            yield _Effect(ground=((polygons.rect(*_grown(box, road.reach)), _MARGIN),),
                          terrain=(_grown(box, max(road.reach+1.5*spacing, blend+spacing)),), profiles=True)


def diff(before, after, rects):
    """O que refazer entre dois `City`, desfazer e refazer inclusive. `rects` são os retângulos do terreno alterado.

    None quando a mudança é global (grade sem regiões comuns, mundo ligado ou desligado, ou `rects` None) e pede o
    preparo inteiro. Numa troca de grade incremental só o que o desenho do bairro tira da grade muda, e isso
    está nas regiões de terreno: vias, lotes e instâncias ficam em coordenadas de mundo."""
    old_grid, new_grid = before.outdoors.grid, after.outdoors.grid
    if rects is None or (before.world is None) != (after.world is None) or old_grid != new_grid and (
            old_grid is None or new_grid is None or terrain_resize.resize(old_grid, new_grid) is None):
        return None
    dirty_sectors, blocks, rectangles, houses, profiles = set(), set(), [], set(), False
    old, new = before.elements, after.elements
    changed = [old[key] if key in old else new[key] for key in old.keys() ^ new.keys()]
    if after.world is not None:
        changed += _profile_effects(before, after, rects)
    for effect in changed:
        for poly, margin in effect.ground:
            dirty_sectors.update(_cells(poly, margin))
        if effect.piece:
            dirty_sectors.add(_cell(*effect.piece))
        if effect.block:
            blocks.add(_cell(*effect.block, 2*sectors.SIZE))
        rectangles.extend(effect.terrain)
        if effect.house:
            houses.add(effect.house)
        profiles = profiles or effect.profiles
    return Dirty(dirty_sectors, blocks, list(dict.fromkeys(rectangles)), houses, profiles)


def exterior(before, after, bodies):
    """Troca dos colisores do exterior num pacote com `bodies` corpos, o exterior no fim; None se não mudaram."""
    old, new = before.exterior_boxes(), after.exterior_boxes()
    if old == new:
        return None
    return dict(first=bodies-len(old), boxes=new)


def families(city, dirty, layer_of, cache, reduce_hlod):
    """{(x, z, domínio): [sectors.Chunk]} das famílias de cenário e bloco em `dirty`; lista vazia remove a chave.

    `layer_of(material)` dá a camada do material no atlas residente. As malhas são novas a cada chamada."""
    outdoors, hidden = city.outdoors, city.hidden
    code = neighborhood.exterior_code()
    size = sectors.SIZE
    wanted = set(dirty.sectors) | {(2*x+i, 2*z+j) for x, z in dirty.blocks for i in (0, 1) for j in (0, 1)}
    # A fusão em bloco decide o que sobra em cada setor: monta o bloco inteiro de cada setor pedido.
    needed = {(i//2, j//2) for i, j in wanted}
    pieces, sources = [], []
    for key in outdoors.scenery:
        x, _, z = outdoors.fields[key]['position']
        if _cell(x, z, 2*size) not in needed:
            continue
        loose, block = neighborhood.building_pieces(outdoors, key, cache, code, layer_of, 'buildings' in hidden)
        pieces.extend(loose)
        if block:
            sources.append(block)
    for key in outdoors.drops:
        x, _, z = outdoors.fields[key]['position']
        if _cell(x, z) in wanted:
            pieces.extend(neighborhood.drop_pieces(outdoors, key, cache, code, layer_of, 'buildings' in hidden))
    merged = sectors.blocks(sources, bake.join_meshes, pieces, reduce_hlod)

    if city.world is not None:
        infra = city.world.get('infrastructure') or {}
        if any(spec['kind'] in ('river', 'lake') for spec in infra.values()):
            water = terrain_cover.Cover(outdoors, streets=()).water(bake.make_mesh, layer_of(streets.GUTTER))
            if 'water' not in hidden:
                pieces.extend(piece for piece in water if _cell(*piece[:2]) in wanted)
    bounds = outdoors.urban_bounds if city.world is not None else outdoors.outer
    cells = sorted(wanted.intersection(_range(bounds))) if bounds is not None else []
    if cells:
        _streets(city, cells, pieces, layer_of, cache, code)

    result = {(*cell, sectors.SCENERY): [] for cell in wanted}
    for chunk in sectors.group(pieces, bake.join_meshes):
        if chunk.sector in wanted:
            result[(*chunk.sector, sectors.SCENERY)].append(chunk)
    found = {levels[0].sector: levels for levels in merged}
    for cell in dirty.blocks:
        result[(*cell, sectors.BLOCK)] = found.get(cell, [])
    return result


def street_view(plan, cells):
    """`plan` só com as vias que alcançam os setores `cells` e as vizinhas delas."""
    wanted = set(cells)
    near = {road.id for road in plan.streets
            if any(not wanted.isdisjoint(_cells(p, _AROUND)) for p in plan.bands[road.id])}
    near |= {other.id for ident in list(near) for other in plan.pairs[ident]}
    plan.crosswalks  # O recorte divide os dados já calculados do bairro inteiro.
    view = copy(plan)
    view.streets = [road for road in plan.streets if road.id in near]
    return view


def _streets(city, cells, pieces, layer_of, cache, code):
    """Ruas e terra plana dos setores em `cells`, pintando só as vias que os alcançam e as vizinhas delas."""
    outdoors, hidden, size = city.outdoors, city.hidden, sectors.SIZE
    plan = outdoors.plan
    view = street_view(plan, cells)
    contacts = neighborhood.pavement_contacts(outdoors, city.studio)
    blocked = neighborhood.verge_blocks(outdoors, city.studio)
    active = city.world is not None
    cover = terrain_cover.Cover(outdoors, streets=view.streets) if active else None
    masks = None if active else neighborhood.earth_masks(outdoors)
    meshes = {}

    def street_sector(cell):
        if not meshes:
            meshes.update(neighborhood.street_meshes(outdoors, view, contacts, blocked))
        return meshes.get(cell, scenery.Model())

    layout = bake.digest([(road.id, sorted((k, repr(v)) for k, v in road.values.items()), road.path,
                           outdoors.furniture[road.id]) for road in view.streets],
                         [plan.spans, outdoors.gates, contacts, blocked, size], code)
    for i, j in cells:
        at = (i+.5)*size, (j+.5)*size
        if view.streets:
            items = neighborhood._pieces(cache, ('ruas da região', i, j), (code, layout),
                                         lambda: street_sector((i, j)))
            neighborhood.add_pieces(pieces, items, *at, layer_of, 'roads' in hidden, road_cover=cover)
        if not active:
            neighborhood.add_pieces(pieces, neighborhood.earth_items(masks, i, j, outdoors.outer), *at, layer_of,
                                    'terrain' in hidden)
