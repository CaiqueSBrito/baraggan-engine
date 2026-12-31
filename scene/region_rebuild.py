"""Seleção de fontes para a publicação regional canônica."""

import atlas
import house_index
import oven
import regional
import regional_changes
import regional_city
import sectors
import terrain_grid
import terrain_infra
import terrain_resize
import world_sources
from structure import Invalid


def _outside(cause):
    raise Invalid('region', 'region', cause, 'Selecione uma região atingida ou execute project build',
                  code='region_out_of_scope')


def validate(doc, selection):
    if not doc or not doc.world or not doc.world.get('enabled'):
        _outside('o projeto não tem mundo ativo')
    if not isinstance(selection, (list, tuple)) or len(selection) != 2 or any(type(v) is not int for v in selection):
        _outside('a região deve conter dois índices inteiros')
    nx, nz = terrain_grid.validate_grid(doc.world['grid'])
    size = doc.world['grid']['region']
    if not (0 <= selection[0] < -(-nx // size) and 0 <= selection[1] < -(-nz // size)):
        _outside('índice de região fora da grade')


def rebuild(selection):
    import pack
    oven.limit_workers()
    return pack.build(quiet=True, region=selection)


def _overlap(a, b):
    return a[0] <= b[2] and b[0] <= a[2] and a[1] <= b[3] and b[1] <= a[3]


def _families(index, box, domain, size):
    result = set()
    for name in index.get('chunk_layers', {}):
        x, z, kind = map(int, name.split(','))
        if kind == domain and _overlap(box, (x*size, z*size, (x+1)*size, (z+1)*size)):
            result.add((x, z))
    return result


def _touches_lot(doc, key, box):
    lot = doc.outdoors.lots.get(key)
    return lot is not None and _overlap(lot, box)


def select(before, after, selection, index, changed_plans):
    selection = tuple(selection)
    grid = after.world['grid']
    box = regional._region_box(grid, selection)
    houses = {key for key, record in index.get('houses', {}).items() if _overlap(record['volume'][:4], box)}
    houses.update(key for doc in (before, after) for key in doc.outdoors.lots if _touches_lot(doc, key, box))
    scope = dict(regions={selection}, houses=houses,
                 scenery=_families(index, box, sectors.SCENERY, sectors.SIZE),
                 blocks=_families(index, box, sectors.BLOCK, 2*sectors.SIZE))
    old, new = before.world, after.world
    if ('surface' in old) != ('surface' in new):
        raise regional.NeedsRebuild('formato global da grade de terreno mudou (surface)')
    changed_regions = regional_changes.regions(before, after)
    if changed_regions is None:
        return after, False, scope

    aligned = terrain_resize.reindex(old, grid)[0] if old['grid'] != grid else old
    layers_old, layers_new = aligned['layers'], new['layers']
    old_layers = {layer['id']: layer for layer in layers_old}
    new_layers = {layer['id']: layer for layer in layers_new}
    common = old_layers.keys() & new_layers.keys()

    def reaches(layers):
        cells = {tuple(map(int, name.split(','))) for layer in layers if layer
                 for channel in regional_changes._CHANNELS for name in layer.get(channel, {})}
        return selection in regional_changes.cell_regions(grid, cells)

    if ([layer['id'] for layer in layers_old if layer['id'] in common] !=
            [layer['id'] for layer in layers_new if layer['id'] in common] and
            not reaches(tuple(layer for layer in (*layers_old, *layers_new) if layer['id'] in common))):
        _outside('ordem das camadas não alcança a seleção')
    for ident in old_layers.keys() | new_layers.keys():
        a, b = old_layers.get(ident), new_layers.get(ident)
        meta_a = {k: v for k, v in a.items() if k not in regional_changes._CHANNELS} if a else None
        meta_b = {k: v for k, v in b.items() if k not in regional_changes._CHANNELS} if b else None
        if meta_a != meta_b and not reaches((a, b)):
            _outside(f'camada {ident} não alcança a seleção')
    if old['grid'] != grid and selection not in changed_regions:
        _outside('mudança de grade não alcança a seleção')

    pending = False
    candidate = after
    modified = None
    for n, b in enumerate(layers_new):
        a = old_layers.get(b['id'], {})
        for channel in regional_changes._CHANNELS:
            first, second = a.get(channel, {}), b.get(channel, {})
            for name in first.keys() | second.keys():
                if name in first and name in second and first[name] == second[name]:
                    continue
                point = tuple(map(int, name.split(',')))
                if selection in regional_changes.cell_regions(grid, {point}):
                    continue
                # O delta distante fica pendente; o candidato conserva a amostra publicada.
                if modified is None:
                    modified = dict(after.data)
                    modified['world'] = dict(after.world)
                    modified['world']['layers'] = [
                        {**layer, **{key: dict(layer[key]) for key in regional_changes._CHANNELS
                                     if key in layer}} for layer in layers_new]
                target = modified['world']['layers'][n].setdefault(channel, {})
                if name in first:
                    target[name] = first[name]
                else:
                    target.pop(name, None)
                pending = True
    if modified is not None:
        for layer in modified['world']['layers']:
            for channel in regional_changes._CHANNELS:
                if channel not in new_layers[layer['id']] and not layer.get(channel):
                    layer.pop(channel, None)
        candidate = after._candidate(modified)

    for ident in (old.get('infrastructure') or {}).keys() | (new.get('infrastructure') or {}).keys():
        first = (old.get('infrastructure') or {}).get(ident)
        second = (new.get('infrastructure') or {}).get(ident)
        if first != second and not any(
                selection in terrain_grid.affected(grid, terrain_infra.bounds(grid, spec), 0)
                for spec in (first, second) if spec is not None):
            _outside(f'infraestrutura {ident} não alcança a seleção')

    rects = regional_changes.rects(before, candidate)
    old_city, new_city = regional_city.City(before), regional_city.City(candidate)
    dirty_city = regional_city.diff(old_city, new_city, rects)
    if dirty_city is None:
        return candidate, pending, scope
    # Elementos derivados da mesma via ou lote pertencem à mesma origem espacial.
    groups = {}
    road_kinds = {'rua', 'leito', 'poste', 'fio', 'árvore', 'carro', 'peça'}
    lot_kinds = {'prédio', 'ramal', 'casa', 'lote'}
    for key in old_city.elements.keys() ^ new_city.elements.keys():
        kind = key[0]
        if kind not in road_kinds | lot_kinds:
            continue
        origin = ('via' if kind in road_kinds else 'lote', key[1])
        effect = old_city.elements.get(key) or new_city.elements[key]
        touches = effect.house in houses if effect.house else False
        touches |= any(_overlap(regional_city._grown(regional_city.polygons.box(poly), margin), box)
                       for poly, margin in effect.ground)
        touches |= any(_overlap(rect, box) for rect in effect.terrain)
        if effect.piece:
            x, z = effect.piece
            touches |= box[0] <= x <= box[2] and box[1] <= z <= box[3]
        if effect.block:
            x, z = regional_city._cell(*effect.block, 2*sectors.SIZE)
            size = 2*sectors.SIZE
            touches |= _overlap(box, (x*size, z*size, (x+1)*size, (z+1)*size))
        groups[origin] = groups.get(origin, False) or touches
    for (kind, ident), touches in groups.items():
        if not touches:
            _outside(f'{kind} {ident} não alcança a seleção')

    known_houses = set(index.get('houses', {}))
    known_houses.update(row['id'] for doc in (before, after) for row in doc.data['buildings'])
    removed = set(old_city.studio.get('removed', ())) ^ set(new_city.studio.get('removed', ()))
    for name in sorted(removed):
        owner = name.partition('/')[0]
        if owner in known_houses and owner not in houses:
            _outside(f'peça {name} de casa fora da seleção')
    old_finishes, new_finishes = (city.studio.get('finishes', {}) for city in (old_city, new_city))
    for name in sorted(old_finishes.keys() | new_finishes.keys()):
        if old_finishes.get(name) != new_finishes.get(name) and name not in houses:
            _outside(f'acabamento de {name} fora da seleção')

    for key in dirty_city.houses:
        if key not in houses:
            _outside('casa alterada não alcança a seleção')
    for plan in changed_plans:
        rows = [row for doc in (before, candidate) for row in doc.data['buildings'] if row.get('plan') == plan]
        if rows and not any(row['id'] in houses for row in rows):
            _outside('planta alterada não tem instância na seleção')
    for ident, pair in regional_changes._pcg_diff(before.world, candidate.world).items():
        if not any(item and (selection == tuple(item['region']) or selection in map(tuple, item['refs'])) for item in pair):
            _outside(f'objeto procedural {ident} não alcança a seleção')

    changed_sources = set(world_sources.changes(index.get('source_stamps', {})))
    if changed_sources and world_sources.vehicle_changed(changed_sources):
        raise regional.NeedsRebuild('manifesto ou veículo alterado')
    if changed_sources:
        textures = atlas.Atlas(index)
        selected_keys = {','.join(map(str, (*at, sectors.SCENERY))) for at in scope['scenery']}
        selected_keys |= {','.join(map(str, (*at, sectors.BLOCK))) for at in scope['blocks']}
        selected_keys |= {','.join(map(str, (*at, sectors.HOUSE))) for ident in scope['houses']
                          if ident in index.get('houses', {}) for at in house_index.keys(index['houses'][ident])}
        selected_keys.add(world_sources.soil_key(grid, selection))
        for source in changed_sources:
            layers = {i for i in range(len(textures.names))
                      if any(source in textures.catalog.paths(label) for label in textures.labels(i))}
            palette = {entry['id'] for entry in candidate.world.get('surface', {}).get('palette', ())
                       if source in world_sources._maps(entry)}
            used = any(not layers.isdisjoint(index.get('chunk_layers', {}).get(key, ())) or
                       not palette.isdisjoint(index.get('chunk_soil', {}).get(key, ())) for key in selected_keys)
            used = used or not houses.isdisjoint(world_sources.houses(candidate, {source}))
            if not used:
                _outside(f'fonte externa alterada sem consumidor na seleção: {source}')
    return candidate, pending, scope
