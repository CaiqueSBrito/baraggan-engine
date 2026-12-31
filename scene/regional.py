"""Delta de um bairro já preparado: só as peças que uma edição alterou, com a luz delas.

O pacote carregado não é reescrito. A carga começa pelas famílias SEC2 refeitas (size 0) e segue com o recorte
de alturas e pesos de cada região do terreno; o motor troca uns e outros em memória."""
from functools import lru_cache
import io
import math
from pathlib import Path

import numpy as np

import atlas
import bake
import editing
import house_index
from host import DAYLIGHT
import regional_changes
import regional_city
import scenery
import sectors
import terrain
import terrain_block
import terrain_cover
import terrain_grid
import terrain_mesh
import terrain_resize
import world_sources
import terrain_weights
import vehicle
import vehicle_visual

LIBRARY = Path(__file__).resolve().parents[1] / 'build' / DAYLIGHT
SUN_REACH = 36.  # Alcance do raio mais longo do pré-cálculo (daylight.cpp), em metros.
CONTACT = .46  # Alcance da oclusão de contato.
STEEP = 4.  # Um desnível h só pesa na luz do chão até 4h de distância.
BUILDING_REACH = 16.  # O mesmo, para uma construção de cenário de até dois pavimentos.
LAMP_REACH = 14.  # Alcance do rebote de um poste.
_CHANGED = 1e-4  # Diferença de altura, em metros, que muda o desenho.
_PROCEDURAL = 'procedural: '


class NeedsRebuild(Exception):
    """A mudança não cabe em regiões: o chamador faz o preparo completo."""


def exterior_index(index, exterior):
    bodies = index['sound']['bodies'][:exterior['first']]
    # Na tabela de som um material explícito, que não é camada do atlas, é -(id+1).
    bodies.extend(-1-box['sound'] for box in exterior['boxes'])
    return dict(index, sound=dict(index['sound'], bodies=bodies))


def _base_light(path):
    """Vista das 24 fatias originais. Só é necessária se mudar a disposição do atlas."""
    with path.open('rb') as file:
        header = bake.HEADER.unpack(file.read(bake.HEADER.size))
    x, y, z, resident = header[27:31]
    tail = 3*bake.texture_bytes(*bake.PANORAMA_SIZE) + 2*(header[4]-resident)*bake.LAYER_BYTES
    return np.memmap(path, '<u4', mode='r', offset=path.stat().st_size-tail-24*x*y*z*4,
                     shape=(4, 6, z, y, x))


def _lights(package, before, after, fields):
    """Se o atlas mudou de tamanho, transfere de novo sem recalcular a luz das outras casas."""
    if before['grid'] == after['grid'] and before['order'] == after['order'] and all(
            a[2:] == b[2:] for a, b in zip(before['volumes'], after['volumes'])):
        return
    if not after['order']:
        # Sem interiores não há luz indireta de casas no ponto de chegada.
        x, y, z = after['grid']
        fields[None] = np.zeros((4, 6, z, y, x), '<u4')
        return
    previous = dict(zip(before['order'], before['volumes']))
    saved = package.fields or {}
    base = None
    for key, volume in zip(after['order'], after['volumes']):
        if key in fields:
            continue
        _, _, at, width, depth = previous[key]
        if key in saved:
            source = np.frombuffer(saved[key], '<u4').reshape(4, 6, depth, -1, width)
        else:
            if base is None:
                base = _base_light(package.path)
            source = base[:, :, :depth, :, at:at+width]
        fields[key] = np.ascontiguousarray(source[:, :, :, :after['grid'][1]])


def _houses(old, new, dirty, index, primary, changed_plans, meta, regions, check_cancel, package, fields, textures):
    """Troca as famílias alteradas. As tabelas compactas são derivadas dos registros, não das malhas."""
    import house_mesh
    import neighborhood
    order = neighborhood._playable(new.doc, primary)
    affected = dirty.houses
    affected.update(row['id'] for row in new.doc.data['buildings'] if row.get('plan') in changed_plans)
    removed = set(old.studio.get('removed', ())) ^ set(new.studio.get('removed', ()))
    affected.update(name.partition('/')[0] for name in removed)
    old_finishes, new_finishes = (city.studio.get('finishes', {}) for city in (old, new))
    if old_finishes != new_finishes or primary != index.get('primary'):
        # Só variantes dos materiais vão na malha. Luzes e decalques seguem na tabela do Studio.
        def materials(finishes, key):
            return finishes.get(key, {}).get('materials', {})
        affected.update(key for key in order if materials(old_finishes, key) != materials(new_finishes, key))
        # A primária pinta diretamente a camada comum. As demais precisam de uma variante
        # quando passam a compartilhar (ou deixam de compartilhar) essa camada com ela.
        if materials(old_finishes, index.get('primary')).keys() != materials(new_finishes, primary).keys():
            affected.update(order)
    if 'houses' not in index:
        if affected:
            raise NeedsRebuild('o pacote não tem diretório de casas')
        return index, []
    previous = index['houses']
    if primary != index['primary']:
        affected.update(key for key in (primary, index['primary']) if key is not None)
    reordered = index['housing']['order'] != order
    if not affected and not reordered:
        return index, []

    houses = {key: previous[key] for key in order if key in previous}
    working = dict(index, houses=houses)
    chunks = []
    for key in order:
        if key not in affected and key in houses:
            continue
        check_cancel()
        houses[key], parts, field = house_mesh.build(new.doc, key, primary, working, check_cancel, textures=textures)
        if field is not None:
            fields[key] = field
        chunks.extend(parts)
    before = index['housing']
    index, housing = house_index.assemble(new.doc, index, houses, primary)
    _lights(package, before, housing, fields)
    changed = house_index.changes(previous, houses)
    meta['removed'].extend([x, z, sectors.HOUSE] for x, z in changed['removed'])
    meta.update(housing=dict(housing), residential=index['residential'], houses=sorted(affected),
                families=changed['upsert'], structure=reordered)
    if 'exterior' in meta:
        meta['exterior']['first'] = index['residential']

    # Um móvel não muda o céu nem a sombra assada do lote. Uma estrutura que saiu
    # e outra que chegou afetam as duas vizinhanças, nunca a faixa entre elas.
    for key in affected:
        was, now = previous.get(key), houses.get(key)
        if was and now and was['structure'] == now['structure']:
            continue
        meta['structure'] = True
        for record in (was, now):
            if record is None:
                continue
            *rect, height = record['volume']
            box = regional_city._grown(rect, min(SUN_REACH, STEEP*height + CONTACT))
            regions.update(_regions_in(new.world['grid'], box, 0))
            dirty.sectors.update(regional_city._range(box))
    return index, chunks


@bake.cache_activity
def build(before, after, package, regions, *, check_cancel, primary=None, changed_plans=(), sources=None, receivers=(),
          selection=None):
    """(metadados, carga, índice) que levam o pacote do estado `before` ao `after`, dois `editing.Document`.

    `package` é o pacote carregado (.path e .index) e `regions`, as regiões (rx, rz) sujas do terreno; entram
    além delas as que a luz do que mudou alcança. `check_cancel` é chamado entre as etapas e levanta para
    abandonar. `receivers` são malhas avulsas que só recebem a luz do lugar, sem sombrear nem ir na carga.
    Levanta NeedsRebuild quando a representação da base muda."""
    rects = regional_changes.rects(before, after)
    if rects is None or regions is None:
        raise NeedsRebuild('o mundo mudou por inteiro')
    old, new = _city(before), _city(after)
    if old.hidden != new.hidden:
        raise NeedsRebuild('camadas ocultas mudaram')
    # Um pincel longe da infraestrutura não invalida o traçado, os móveis nem os corpos do bairro.
    same_city = (before.buildings is after.buildings and old.studio == new.studio
                 and before.world.get('infrastructure') == after.world.get('infrastructure'))
    if same_city:
        dirty = regional_city.Dirty(set(), set(), [], set())
        for effect in regional_city._profile_effects(old, new, rects):
            for poly, margin in effect.ground:
                dirty.sectors.update(regional_city._cells(poly, margin))
            dirty.terrain.extend(effect.terrain)
            dirty = dirty._replace(profiles=True)
    else:
        dirty = regional_city.diff(old, new, rects)
    if dirty is None:
        raise NeedsRebuild('o bairro mudou por inteiro')
    if selection is not None:
        dirty.houses.update(selection['houses'])
        dirty.sectors.update(selection['scenery'])
        dirty.blocks.update(selection['blocks'])
    check_cancel()
    index = package.index
    meta = dict(sectors=0, removed=[], terrain=[])
    if not same_city and (outside := regional_city.exterior(old, new, len(index['sound']['bodies']))) is not None:
        meta['exterior'] = outside
        index = exterior_index(index, outside)
    if dirty.profiles:
        meta['strips'] = new.profiles()
    regions = set(regions)
    textures = atlas.Atlas(index)
    if sources:
        textures.refresh(sources)
        dirty.houses.update(world_sources.houses(after, sources))
        _LAYERS.clear()
    home = index.get('primary') if primary is None else primary  # A janela não informa a primária.
    if home is not None and home in after.buildings:
        vehicle_edited = world_sources.vehicle_changed(sources or ())
        position = after.buildings[home].entities[home].components['position']
        was = before.buildings.get(home)
        if vehicle_edited or was and was.entities[home].components['position'] != position:
            # A malha residente já foi trocada por vehicle_swap; a que sobra diferente pede o preparo.
            shape = vehicle_visual.shape(vehicle.load(), position)
            if shape != index.get('driven'):
                raise NeedsRebuild('a malha do veículo que anda mudou')
            if shape is None and vehicle_edited and primary is not None:
                dirty.houses.add(primary)
    houses, fields = [], {}
    if not same_city or changed_plans or dirty.houses:
        index, houses = _houses(old, new, dirty, index, primary, changed_plans, meta, regions, check_cancel,
                                package, fields, textures)
    layer_of = textures.material
    world = new.world
    step = None
    if old.world['grid'] != world['grid']:
        step = terrain_resize.resize(old.world['grid'], world['grid'])
        nx, nz = terrain_grid.validate_grid(world['grid'])
        meta['layout'] = dict(origin=world['grid']['origin'], nx=nx, nz=nz, shift=[step.di, step.dj])
        meta['removed'].extend([*terrain_grid.region_key(old.world['grid'], *at), sectors.TERRAIN]
                               for at in sorted(step.gone))
        regions.update(step.fresh)
    if terrain_block.palette(old.world) != terrain_block.palette(world):
        meta['palette'] = terrain_block.palette(world)
    samples = {}
    emitted = _terrain_regions(old, new, dirty.terrain, regions, samples, check_cancel, same_city, step)
    cells = set(dirty.sectors) | {(2*x+i, 2*z+j) for x, z in dirty.blocks for i in (0, 1) for j in (0, 1)}
    boxes = [_region_box(world['grid'], at) for at in emitted]
    boxes += [(x*sectors.SIZE, z*sectors.SIZE, (x+1)*sectors.SIZE, (z+1)*sectors.SIZE) for x, z in cells]
    if receivers:
        points = np.concatenate([mesh.vertices[:, :3] for mesh in receivers])
        boxes.append((*points.min(axis=0)[[0, 2]].tolist(), *points.max(axis=0)[[0, 2]].tolist()))

    if not boxes:
        return _encode(meta, houses, index, emitted, samples, before, after, fields, sources, textures)

    materials = bake.material_catalog()
    cache = bake.Cache()

    # As peças do bairro: as pedidas e, em volta, as que só fazem sombra e rebatem luz.
    # Mudanças distantes no mesmo lote de comandos não devem refazer tudo entre elas.
    reaches = [regional_city._grown(bounds, SUN_REACH) for bounds in boxes]
    around = regional_city.Dirty(cells | {at for bounds in reaches for at in regional_city._range(bounds)},
                                 dirty.blocks | {at for bounds in reaches for at in regional_city._range(bounds, 2*sectors.SIZE)},
                                 [], set())
    families = regional_city.families(new, around, layer_of, cache, bake.hlod_reducer(LIBRARY))
    keys = [(*at, sectors.SCENERY) for at in sorted(cells)] + [(*at, sectors.BLOCK) for at in sorted(dirty.blocks)]
    check_cancel()

    # O terreno: as regiões pedidas e o anel que as sombreia.
    ground = {}
    drawn = world is not None and 'terrain' not in new.hidden
    if world is not None:
        layer = layer_of(world['material'])
        ring = {at for bounds in reaches for at in _regions_in(world['grid'], bounds, 0)} - emitted if drawn else set()
        cover, raw = terrain_cover.Cover(new.outdoors), terrain.imported(world)
        for at in sorted(emitted | ring):
            check_cancel()
            if at not in samples:
                samples[at] = terrain_mesh.sample(world, *at, raw=raw, cover=cover)
            if drawn:
                ground[at] = terrain_mesh.mesh(bake.make_mesh, world['grid'], layer, samples[at])

    # Marcas de material dos vértices, como o preparo completo as grava.
    names = {name: i for i, name in enumerate(textures.names)}
    by_layer = {i: materials[name[len(_PROCEDURAL):]] for name, i in names.items()
                if name.startswith(_PROCEDURAL) and name[len(_PROCEDURAL):] in materials}
    pages = textures.pages()

    def mark(mesh):
        layer = int(mesh.vertices[0, 8])
        vertices = mesh.vertices.view(np.uint8)
        if vertices[0, 47] == 240:  # Solo pintado: os pesos vão nas UV.
            return
        bake.mark_detail(mesh.vertices, bake.grain_family(by_layer[layer]))
        if layer in pages and pages[layer][0] < 255:
            np.maximum(vertices[:, 59], pages[layer][0] + 1, out=vertices[:, 59])

    def paged(flags, mesh):
        return flags | atlas.page_flags(pages.get(int(mesh.vertices[0, 8]), (0, 0)))

    # (malha, alvo, resolvida com rebatimentos e sombra)
    meshes = []
    leaf = names.get(_PROCEDURAL + scenery.TREE_LEAF)
    own = {key: [] for key in keys}  # As famílias que vão no delta.
    for key, found in families.items():
        for chunk in found:
            lit = chunk.kind == sectors.VERY_FAR if chunk.domain == sectors.BLOCK else chunk.kind != sectors.NEAR
            target = key in own
            if not target and not lit:
                continue
            # Níveis podem repetir a mesma malha, e cada um recebe a sua luz.
            parts = [(flags, bake.Mesh(mesh.vertices.copy(), mesh.indices)) for flags, mesh in chunk.parts]
            if target:
                own[key].append(chunk._replace(parts=parts))
            for flags, mesh in parts:
                mark(mesh)
                casts = lit and not flags & scenery.BACKED_GLASS and mesh.vertices[0, 8] != leaf
                meshes.append((mesh, target, lit, casts))
    for at, mesh in ground.items():
        mark(mesh)
        meshes.append((mesh, at in emitted, True, True))
    meshes.extend((mesh, True, True, False) for mesh in receivers)

    posts = [[*lamp['position'], lamp['power'], lamp['radius']] for lamp in new.outdoors.lamps().values()
             if any(a-LAMP_REACH <= lamp['position'][0] <= c+LAMP_REACH and
                    b-LAMP_REACH <= lamp['position'][2] <= d+LAMP_REACH for a, b, c, d in boxes)]
    check_cancel()
    if any(target for _, target, *_ in meshes):
        if index.get('houses') and 'buildings' not in new.hidden:
            import house_mesh
            meshes.extend((mesh, False, True, True)
                          for mesh in house_mesh.occluders(after, reaches, layer_of, cache))
        _light(cache, package.path, meshes, posts, materials, textures, (sorted(emitted), keys))
    check_cancel()

    chunks = []
    for key, found in own.items():
        if not found:
            meta['removed'].append(list(key))
        chunks.extend(found)
    for at in sorted(emitted):
        key = terrain_grid.region_key(world['grid'], *at)
        if drawn:
            chunks.extend(sectors.terrain_family(key, terrain_mesh.levels(ground[at])))
        else:
            meta['removed'].append([*key, sectors.TERRAIN])
    chunks = [chunk._replace(parts=[(paged(flags, mesh), mesh) for flags, mesh in chunk.parts]) for chunk in chunks]

    chunks.extend(houses)
    return _encode(meta, chunks, index, emitted, samples, before, after, fields, sources, textures)


def _encode(meta, chunks, index, emitted, samples, before, after, fields, sources, textures):
    world = after.world
    payload = io.BytesIO()
    if chunks:
        sectors.write(payload, chunks, 0, modern=True)
        meta['sectors'] = payload.tell()
    if fields:
        housing = meta['housing']
        housing['fields'] = []
        for i, key in enumerate(housing['order'] or [None]):
            if key in fields:
                field = memoryview(fields[key]).cast('B')
                housing['fields'].append(dict(volume=i, offset=payload.tell(), bytes=len(field)))
                payload.write(field)
    if emitted:
        meta['height_format'] = terrain_block.FORMAT_SURFACE if 'surface' in world else terrain_block.FORMAT
        for at in sorted(emitted):
            meta['terrain'].append(dict(region=list(at), materials=list(samples[at].materials)))
    index = world_sources.dependencies(index, meta, chunks, before, after, sources, textures)
    if block := textures.block():
        payload.write(bytes(-payload.tell() % 16))
        meta['textures'] = dict(offset=payload.tell(), bytes=len(block))
        payload.write(block)
    for record in meta['terrain']:
        _cut(payload, record, samples[tuple(record['region'])])
    return meta, payload.getvalue(), index


def _cut(payload, record, area):
    """Grava as alturas e os pesos de uma região, alinhados em 4 bytes, e anota onde ficaram."""
    i0, j0, i1, j1 = area.bounds
    hi0, hj0, _, _ = area.window
    heights = area.base[j0-hj0:j1-hj0+1, i0-hi0:i1-hi0+1].astype('<f4')
    if not np.isfinite(heights).all():
        raise NeedsRebuild('altura não finita no terreno')
    payload.write(bytes(-payload.tell() % 4))
    record.update(bounds=list(area.bounds), offset=payload.tell(), weights=None)
    payload.write(heights.data)
    if area.weights is not None:
        record['weights'] = payload.tell()
        payload.write(terrain_weights.sparse(area.weights).data)


@lru_cache(maxsize=3)
def _city(doc):
    return regional_city.City(doc)


def _region_box(grid, at):
    nx, nz = terrain_grid.validate_grid(grid)
    region, spacing = grid['region'], float(grid['spacing'])
    ox, oz = (float(v) for v in grid['origin'])
    rx, rz = at
    return (ox+rx*region*spacing, oz+rz*region*spacing,
            ox+min(rx*region+region, nx)*spacing, oz+min(rz*region+region, nz)*spacing)


def _regions_in(grid, rect, halo):
    """Regiões com amostra no retângulo em metros, alargado de halo amostras."""
    spacing = float(grid['spacing'])
    ox, oz = (float(v) for v in grid['origin'])
    x0, z0, x1, z1 = rect
    return terrain_grid.affected(grid, (math.floor((x0-ox)/spacing), math.floor((z0-oz)/spacing),
                                        math.ceil((x1-ox)/spacing), math.ceil((z1-oz)/spacing)), halo)


def _terrain_regions(old, new, rects, regions, samples, check_cancel, same_city, step):
    """Regiões a emitir: as pedidas e as que o relevo, a pintura ou uma construção alterados alcançam.

    `rects` são os retângulos em metros onde procurar diferenças. Guarda em `samples` as leituras do estado novo."""
    world = new.world
    if world is None:
        return set()
    grid = world['grid']
    nx, nz = terrain_grid.validate_grid(grid)
    columns, rows = -(-nx // grid['region']), -(-nz // grid['region'])
    emitted = {(rx, rz) for rx, rz in regions if 0 <= rx < columns and 0 <= rz < rows}
    examined = emitted.union(*(_regions_in(grid, rect, 0) for rect in rects))
    first, second = old.world.get('surface'), world.get('surface')
    if first and second and first != second:
        # Mudar os texels, a escala ou o contato não muda a malha. Ao alterar regras,
        # compare os pesos de cada região, mas só emita os trechos que de fato mudaram.
        ids = [entry['id'] for entry in first['palette']]
        if (any(first[k] != second[k] for k in ('base', 'water', 'rules')) or
                ids != [entry['id'] for entry in second['palette'][:len(ids)]]):
            examined.update((i, j) for i in range(columns) for j in range(rows))
    if examined or step:
        raw = terrain.imported(world)
        previous = terrain.imported(old.world) if step else raw
        covers = terrain_cover.Cover(old.outdoors), terrain_cover.Cover(new.outdoors)

        def shadow(bounds, rise):
            if rise > _CHANGED:
                halo = math.ceil((min(SUN_REACH, STEEP*rise) + CONTACT) / float(grid['spacing']))
                emitted.update(_regions_in(grid, bounds, halo))

        for at in sorted(examined):
            check_cancel()
            other = step.previous(at) if step else at
            was = (terrain_mesh.sample(old.world, *other, raw=previous, cover=covers[0])
                   if other is not None else None)
            now = terrain_mesh.sample(world, *at, raw=raw, cover=covers[1])
            if step and at in step.fresh:
                shadow(_region_box(grid, at), terrain_resize.rise(was, now))
            else:
                emitted.update(_influence(grid, was, now))
                if now.materials != was.materials:
                    emitted.add(at)
            if at in emitted:
                samples[at] = now
        if step:
            for at in step.gone:
                check_cancel()
                was = terrain_mesh.sample(old.world, *at, raw=previous, cover=covers[0])
                shadow(_region_box(old.world['grid'], at), terrain_resize.rise(was))
    # Uma construção que saiu ou chegou muda a sombra e o céu do chão em volta.
    if same_city:
        return emitted
    for key in old.elements.keys() ^ new.elements.keys():
        if key[0] == 'prédio':
            x, z = key[3], key[4]
            emitted.update(_regions_in(grid, (x-BUILDING_REACH, z-BUILDING_REACH,
                                              x+BUILDING_REACH, z+BUILDING_REACH), 0))
    return emitted


def _influence(grid, was, now):
    """Regiões que a diferença entre duas leituras de uma região alcança.

    O relevo alcança as normais vizinhas e, conforme o desnível, a luz; a pintura, só quem tem a amostra."""
    found = set()
    hi0, hj0, _, _ = now.window
    rise = np.maximum(np.abs(now.halo - was.halo), np.abs(now.base - was.base))
    rows, cols = np.nonzero(rise > _CHANGED)
    if rows.size:
        halo = math.ceil((min(SUN_REACH, STEEP*float(rise.max())) + CONTACT) / float(grid['spacing']))
        found.update(terrain_grid.affected(grid, (hi0+int(cols.min()), hj0+int(rows.min()),
                                                  hi0+int(cols.max()), hj0+int(rows.max())), halo))
    if now.weights is not None and was.weights is not None:
        i0, j0, _, _ = now.bounds
        # O catálogo pode ter crescido entre os dois estados: o canal que falta vale zero.
        before, after = was.weights, now.weights
        width = min(before.shape[-1], after.shape[-1])
        changed = (after[..., :width] != before[..., :width]).any(axis=-1)
        if before.shape != after.shape:
            larger = before if before.shape[-1] > width else after
            changed |= larger[..., width:].any(axis=-1)
        rows, cols = np.nonzero(changed)
        if rows.size:
            found.update(terrain_grid.affected(grid, (i0+int(cols.min()), j0+int(rows.min()),
                                                      i0+int(cols.max()), j0+int(rows.max())), 0))
    return found


_LAYERS = {}


def _atlas_layer(cache, materials, material):
    key = material, editing.digest(materials[material])
    if key not in _LAYERS:
        _LAYERS[key] = bake.material_layer(cache, materials, material)
    return _LAYERS[key]


def _light(cache, path, meshes, posts, materials, textures, regions):
    """A geometria de sombra vem das casas atuais, não do estado inicial do bairro."""
    with path.open('rb') as file:
        header = bake.HEADER.unpack(file.read(bake.HEADER.size))
    sun = np.array(header[15:24], dtype='<f4').reshape(3, 3)
    parts = [mesh for mesh, *_ in meshes]
    joined = bake.join_meshes(parts)
    ends = np.cumsum([0, *(len(mesh.vertices) for mesh in parts)])
    count = len(joined.vertices)
    group = np.full(count, 255, dtype=np.uint8)
    mask = np.zeros(count, dtype=np.uint8)
    casting = []
    for (mesh, target, lit, casts), start, end in zip(meshes, ends, ends[1:]):
        if target:
            mask[start:end] = 1
            if lit:
                group[start:end] = 0
        if casts:
            casting.append(mesh.indices + np.uint32(start))
    shadows = np.concatenate(casting) if casting else np.empty(0, dtype='<u4')

    # Refletância do atlas: só as camadas presentes, renumeradas.
    layer = joined.vertices[:, 8]
    present, compact = np.unique(layer.astype(np.intp), return_inverse=True)
    names = [textures.names[i] for i in present]
    lamps = np.array([[0, -1000, 0, 0, 1], *posts], dtype='<f4')
    data = joined.vertices.view(np.uint8)
    targets = mask.view(bool)

    def calculate():
        atlas = [_atlas_layer(cache, materials, name[len(_PROCEDURAL):]) if name.startswith(_PROCEDURAL)
                 else textures.catalog.layer(name) for name in names]
        original = layer.copy()
        layer[:] = compact
        reflectance = bake.diffuse_reflectance(LIBRARY, joined, atlas)
        layer[:] = original
        metadata = data[:, [47, 51, 55, 59]]
        bake.solve_light(LIBRARY, joined, 0, 0, shadows, np.empty((0, 3, 3), dtype='<f4'), sun, lamps, len(posts),
                         reflectance, np.zeros(3, dtype='<u4'), [], mask, np.zeros(1, dtype=np.uint8),
                         lambda share: None, groups=group)
        data[:, [47, 51, 55, 59]] = metadata
        return (data[targets, 36:],)

    # O anel de sombra participa da chave, mas só a luz do recorte editado vai ao disco.
    # A máscara e o grupo distinguem vizinhos, receptores simples e superfícies com rebote.
    stamps = [textures.catalog.stamp(name) for name in names]
    if all(stamps):
        key = bake.digest(LIBRARY.read_bytes(), bake.source(bake.solve_light, bake.diffuse_reflectance, _light),
                          joined.vertices[:, :9], shadows, sun, lamps, names, stamps, group, mask)
        light, = cache.arrays('lighting', ('regional', regions), key, calculate, label='luz regional')
    else:
        light, = calculate()
    at = 0
    for mesh, target, *_ in meshes:
        if target:
            rows = mesh.vertices.view(np.uint8)
            saved = light[at:at+len(rows)]
            for columns in bake.LIGHT_BYTES:
                rows[:, columns] = saved[:, columns.start - 36:columns.stop - 36]
            at += len(rows)
