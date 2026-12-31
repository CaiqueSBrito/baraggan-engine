"""Bloco de alturas do terreno no pacote .studio: cabeçalho em data e matriz float32 após os modelos."""

import struct

import numpy as np

import terrain
import terrain_grid
import terrain_weights
from structure import Invalid

FORMAT = 1
FORMAT_SURFACE = 3
MAX_BYTES = 0xFFFFFFFF
ROWS = 128  # Linhas globais por faixa de decodificação; as faixas não repetem borda.
SURFACE_SAMPLE = 4 + terrain_weights.SAMPLE_BYTES  # Por amostra: altura <f4, seis índices e seis pesos u8.


def attach(data, world, *, check_cancel=None, within=None):
    """Grade completa ou, na prévia, o retângulo das regiões desenhadas, com bordas globais."""
    if world is None or not world['enabled']:
        return b''
    grid = world['grid']
    nx, nz = terrain_grid.validate_grid(grid)
    ox, oz = grid['origin']
    spacing, side = grid['spacing'], grid['region']
    left, top, right, bottom = 0, 0, nx, nz
    spawn = list(world['spawn'])
    if within is not None:
        cells = within.cells(side * spacing, (ox, oz, ox + nx * spacing, oz + nz * spacing), (ox, oz))
        left, top, right, bottom = nx, nz, 0, 0
        for rx, rz in cells:
            left, top = min(left, rx * side), min(top, rz * side)
            right, bottom = max(right, (rx + 1) * side), max(bottom, (rz + 1) * side)
        right, bottom = min(right, nx), min(bottom, nz)
        if right <= left or bottom <= top:
            return b''
        ox, oz = ox + left * spacing, oz + top * spacing
        # O leitor exige um ponto interno. O spawn autoral continua intacto em terrain_info.
        spawn = [min(max(spawn[0], ox), ox + (right-left) * spacing),
                 min(max(spawn[1], oz), oz + (bottom-top) * spacing)]
    bounds = left, top, right, bottom
    width, depth = right - left, bottom - top
    painted = 'surface' in world
    nbytes = (SURFACE_SAMPLE if painted else 4) * (width + 1) * (depth + 1)
    if nbytes > MAX_BYTES:
        raise Invalid('terrain', 'grid', 'bloco de alturas acima de uint32', 'Reduza o tamanho ou aumente o spacing')
    meta = dict(format=FORMAT_SURFACE if painted else FORMAT, origin=[ox, oz], spacing=spacing,
                region=side, nx=width, nz=depth, material=world['material'], spawn=spawn)
    if painted:
        block = _attach_surface(world, nx, nz, bounds, check_cancel)
        meta['palette'] = palette(world)
    else:
        block = terrain.compose(world, bounds=bounds).tobytes(order='C')
    data['height_grid'] = meta
    return struct.pack('<I', nbytes) + block


def palette(world):
    """O que a grade de contato precisa de cada material do catálogo; [] sem superfície."""
    return [dict(id=entry['id'], step=entry['step'], dry=entry['dry'], wet=entry['wet'],
                 **({'rolling_dry': entry['rolling_dry'], 'rolling_wet': entry['rolling_wet']}
                    if 'rolling_dry' in entry else {}))
            for entry in (world or {}).get('surface', {}).get('palette', ())]


def attach_profiles(data, doc):
    """Acrescenta à grade já anexada as faixas de via e água, com as mesmas cotas do desenho; sem grade, nada muda."""
    if 'height_grid' not in data:
        return
    # Locais: o bairro importa este módulo ao gravar o pacote.
    import neighborhood
    import terrain_cover
    import terrain_profile
    cover = terrain_cover.Cover(neighborhood.Outdoors(doc))
    roads = [dict(id=road.id, path=[list(p) for p in road.path], levels=[float(y) for y in road.levels],
                  reach=road.reach) for road in cover.roads]
    waters = [dict(id=ident, kind=spec['kind'], path=spec['path'],
                   levels=terrain_profile.levels(cover.world, spec, cover.raw),
                   width=spec['width'], depth=spec['depth'])
              for ident, spec in sorted((cover.world.get('infrastructure') or {}).items())
              if spec['kind'] in ('river', 'lake')]
    if roads:
        data['height_grid']['roads'] = roads
    if waters:
        data['height_grid']['waters'] = waters


def _attach_surface(world, nx, nz, bounds, check_cancel):
    """Bloco v3: alturas seguidas das amostras de material, decodificadas uma vez por faixa."""
    left, top, right, bottom = bounds
    start, end = max(0, left - 1), min(nx, right + 1)
    raw = terrain.imported(world)
    composer = None
    if bottom - top + 1 > 3 * ROWS and any(
            layer['enabled'] and len(layer['delta']) >= ROWS for layer in world['layers']):
        composer = terrain.Composer(world, imported=raw)
    terrain_weights.check_sides(world)
    # Só um catálogo acima de seis pode estourar uma região: junta os materiais de cada uma pelas faixas.
    side = world['grid']['region']
    crowded = len(world['surface']['palette']) > terrain_weights.SLOTS
    present = {}
    heights_parts = []
    paint_parts = []
    for j0 in range(top, bottom + 1, ROWS):
        if check_cancel:
            check_cancel()
        j1 = min(bottom, j0 + ROWS - 1)
        first = max(0, j0 - 1)
        window = (start, first, end, min(nz, j1 + 1))
        halo = (terrain.compose(world, bounds=window, imported=raw)
                if composer is None else composer.compose(window))
        heights = halo[j0 - first:j1 - first + 1, left - start:right - start + 1]
        weights = terrain_weights.weights(world, (left, j0, right, j1), halo=halo)
        heights_parts.append(heights.tobytes(order='C'))
        if crowded:
            for rz in range(max(top, j0 - 1) // side, min(j1, bottom - 1) // side + 1):
                rows = weights[max(rz * side - j0, 0):rz * side + side - j0 + 1].any(axis=0)
                for rx in range(left // side, -(-right // side)):
                    first_col = rx * side - left
                    found = rows[first_col:first_col + side + 1].any(axis=0)
                    present[rx, rz] = found | present.get((rx, rz), False)
        paint_parts.append(terrain_weights.sparse(weights).tobytes(order='C'))
    for (rx, rz), found in present.items():
        terrain_weights.region_row(found[None].astype(np.uint8), rx, rz)
    return b''.join(heights_parts + paint_parts)
