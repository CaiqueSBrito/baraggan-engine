"""Uma troca regional entre documentos, para a janela, o cache de autoria e o jogo."""
from dataclasses import dataclass
import json
from pathlib import Path
import struct

import bar_cmd_space
import regional
import regional_changes
import sectors
import world_sources
import numpy as np


@dataclass(frozen=True)
class Base:
    path: Path
    index: dict
    fields: dict | None = None


def compatible(before, after):
    """Casas, atlas e horário podem mudar sem trocar o pacote-base do mundo."""
    if not before.world or not before.world['enabled'] or not after.world or not after.world['enabled']:
        return False
    old, new = (doc.data.get('studio', {}) for doc in (before, after))
    if old is not new:
        if (bar_cmd_space.concealed(old) ^ bar_cmd_space.concealed(new)) - bar_cmd_space.TABLE_ONLY:
            return False
    return True


def prepare(before, after, package, check_cancel, report=None, *, primary=None, changed_plans=(), selection=None):
    """None pede troca da base. Nunca altere o índice compartilhado com outra vista ou prévia."""
    if not compatible(before, after):
        if selection is not None:
            raise regional.NeedsRebuild('documento incompatível com a base publicada')
        return None
    dirty = regional_changes.regions(before, after, report)
    if dirty is None:
        if selection is not None:
            old, new = before.world or {}, after.world or {}
            fields = [key for key in (*regional_changes._GLOBAL, 'base', 'grid') if old.get(key) != new.get(key)]
            raise regional.NeedsRebuild('campos globais alterados: ' + ', '.join(fields))
        return None
    if selection is not None:
        dirty.update(selection['regions'])
    index = package.index
    sources = world_sources.changes(index.get('source_stamps', {}))
    if not dirty and not changed_plans and not sources and before.data == after.data:
        return dict(sectors=0, terrain=[], removed=[]), b'', index
    check_cancel()
    try:
        options = {} if selection is None else {'selection': selection}
        meta, payload, index = regional.build(before, after, package, dirty, check_cancel=check_cancel,
                                              primary=primary, changed_plans=changed_plans, sources=sources, **options)
    except regional.NeedsRebuild:
        if selection is not None:
            raise
        return None
    check_cancel()
    return meta, payload, index


def _families(data):
    """Vistas das tabelas SEC2 de uma sobreposição, sem ler os vértices do exterior base."""
    if not data:
        return {}
    head, family, chunk, batch = sectors.HEADER, sectors.FAMILY, sectors.CHUNK, sectors.BATCH
    magic, count, rows, stride, n, size = head.unpack_from(data)
    if magic != b'SEC2' or size or stride != sectors.VERTEX or not 0 < n <= count:
        raise ValueError('Diretório de setores regionais inválido')
    start = head.size + family.size*n
    keys = [entry[:3] for entry in family.iter_unpack(data[head.size:start])]
    first = start + chunk.size*count
    end = first + batch.size*rows
    chunks = list(chunk.iter_unpack(data[start:first]))
    ridges = {}
    if end != chunks[0][-1]:
        tag, number = struct.unpack_from('<4sI', data, end)
        if tag != b'RDG1' or end+8+number*sectors.RIDGE.size != chunks[0][-1]:
            raise ValueError('Diretório de cristas regionais inválido')
        for i, *values in sectors.RIDGE.iter_unpack(data[end+8:chunks[0][-1]]):
            ridges.setdefault(i, []).append(values)
    result = {}
    for i, record in enumerate(chunks):
        key, _, vertices, indices, offset = record[8:]
        at = first
        while first < end:
            first += batch.size
            if batch.unpack_from(data, first-batch.size)[6] == indices:
                break
        limit = offset+vertices*stride+indices*4
        if at == first or limit > len(data):
            raise ValueError('Setor regional truncado')
        result.setdefault(keys[key], []).append((record, data[at:first], ridges.get(i, ()), data[offset:limit]))
    return result


def light_fields(meta, payload, previous=None):
    """Volumes substituídos por ID, independentes da renumeração e do deslocamento dos setores."""
    if 'housing' not in meta:
        return previous or {}
    housing = meta['housing']
    order = housing['order'] or [None]
    result = {key: previous[key] for key in order if previous and key in previous}
    for item in housing.get('fields', ()):
        start, size = item['offset'], item['bytes']
        if start < meta['sectors'] or start+size > len(payload):
            raise ValueError('Campo de luz regional truncado')
        result[order[item['volume']]] = memoryview(payload)[start:start+size]
    return result


def _with_light(info, parts, fields):
    if not fields:
        return info, parts
    offset = info['sectors']
    housing = info['housing'] = dict(info['housing'], fields=[])
    extra = []
    for i, key in enumerate(housing['order'] or [None]):
        if key in fields:
            field = fields[key]
            housing['fields'].append(dict(volume=i, offset=offset, bytes=len(field)))
            extra.append(field)
            offset += len(field)
    return info, (*parts, *extra)


def prefix_size(meta):
    """Partes comuns ao primeiro envio da janela e ao arquivo, antes dos cortes de grade."""
    size = meta['sectors'] + sum(item['bytes'] for item in meta.get('housing', {}).get('fields', ()))
    if textures := meta.get('textures'):
        if textures['offset'] != (size+15)//16*16 or textures['bytes'] <= 0:
            raise ValueError('Diretório de texturas regionais inválido')
        size = textures['offset']+textures['bytes']
    return size


def _textures(meta, payload):
    if 'textures' not in meta:
        return b''
    end = prefix_size(meta)
    if end > len(payload):
        raise ValueError('Bloco de texturas regionais truncado')
    return memoryview(payload)[meta['textures']['offset']:end]


def _with_textures(info, parts, previous, current):
    if not previous and not current:
        return info, parts
    import atlas
    block = atlas.merge(previous, current) if previous and current else previous or current
    size = prefix_size(info)
    padding = bytes(-size % 16)
    info['textures'] = dict(offset=size+len(padding), bytes=len(block))
    return info, (*parts, padding, block)


def overlay(old, previous, meta, payload, textures=b''):
    """Funde só as famílias já substituídas; pincelar o mesmo lugar não aumenta o arquivo a cada gravação.

    `textures` é um bloco TXL1 anterior a `meta` e posterior ao que já estava guardado."""
    import atlas
    fields = light_fields(meta, payload, light_fields(old, previous))
    def finish(info, parts):
        stored = _textures(old, previous)
        if textures:
            stored = atlas.merge(stored, textures)
        return _with_textures(*_with_light(info, parts, fields), stored, _textures(meta, payload))

    families = _families(memoryview(previous)[:old.get('sectors', 0)])
    removed = set(map(tuple, old.get('removed', ())))
    for key in map(tuple, meta['removed']):
        families.pop(key, None)
        removed.add(key)
    fresh = _families(memoryview(payload)[:meta['sectors']])
    removed.difference_update(fresh)
    families.update(fresh)
    info = dict(terrain=[], removed=sorted(removed), sectors=0)
    for name in ('housing', 'exterior'):
        if name in meta or name in old:
            info[name] = meta.get(name, old.get(name))
    if 'housing' in meta and 'exterior' in info:
        info['exterior'] = dict(info['exterior'], first=meta['residential'])
    if not families:
        return finish(info, ())
    table, rows, ridges, pieces = bytearray(), [], bytearray(), []
    for number, (key, levels) in enumerate(families.items()):
        table.extend(sectors.FAMILY.pack(*key, 0))
        for record, batches, bands, vertices in levels:
            for band in bands:
                ridges.extend(sectors.RIDGE.pack(len(rows), *band))
            rows.append((record, number, batches))
            pieces.append(vertices)
    if ridges:
        ridges[:0] = struct.pack('<4sI', b'RDG1', len(ridges)//sectors.RIDGE.size)
    nb = sum(len(row) for _, _, row in rows)
    header = sectors.HEADER.pack(b'SEC2', len(rows), nb//sectors.BATCH.size, sectors.VERTEX, len(families), 0)
    offset = len(header)+len(table)+len(rows)*sectors.CHUNK.size+nb+len(ridges)
    for (record, number, _), piece in zip(rows, pieces):
        table.extend(sectors.CHUNK.pack(*record[:8], number, *record[9:12], offset))
        offset += len(piece)
    info['sectors'] = offset
    return finish(info, (header, table, *(row for _, _, row in rows), ridges, *pieces))


def block(file):
    size, = struct.unpack('<I', file.read(4))
    data = file.read(size)
    if len(data) != size:
        raise ValueError('Bloco regional truncado')
    return data


def publish(before, after, base, destination, primary, progress, changed_plans=(), *, selection=None):
    """Nunca altera o VG10 nem o SEC2 carregados. Publica a sobreposição e, se mudou uma casa, os índices de jogo.

    Malha nova do veículo que anda grava, junto de `destination`, a base trocada por vehicle_swap. None pede o
    preparo completo."""
    import neighborhood
    import stage
    import terrain_block
    import terrain_resize
    import vehicle_swap
    stored = base.path.with_suffix('.studio')
    try:
        swapped = vehicle_swap.write(after, base, destination, primary, progress)
    except regional.NeedsRebuild:
        if selection is not None:
            raise
        return None
    textures, dropped = b'', []
    if swapped:
        base, textures, dropped = swapped
    progress('Calculando regiões alteradas', .1)
    with stored.open('rb') as source:
        previous = json.loads(block(source))
        source.seek(struct.unpack('<I', source.read(4))[0], 1)
        old = previous.get('regional', {})
        sectors_before = block(source) if old else b''
        grid = previous['height_grid']
        index = base.index
        if exterior := old.get('exterior'):
            index = regional.exterior_index(index, exterior)
        result = prepare(before, after, Base(base.path, index, light_fields(old, sectors_before)), lambda: None,
                         primary=primary, changed_plans=changed_plans, selection=selection)
        if result is None:
            return None
        meta, payload, index = result
        info, pieces = overlay(old, sectors_before, meta, payload, textures)
        progress('Montando tabelas do mundo', .75)
        data, models = neighborhood.game_table(after, index, primary)
        if index is not base.index:
            destination.with_suffix('.edit.json').write_bytes(stage.block(index)[4:])
        if meta.get('structure'):
            import house_index
            old_structure = json.loads(base.path.with_suffix('.estrutura').read_bytes())
            structure = house_index.structure(index['houses'], meta['housing']['order'],
                                              old_structure['package_bytes'], old_structure['package_digest'])
            destination.with_suffix('.estrutura').write_bytes(stage.block(structure)[4:])
        if 'strips' in meta:
            for name in ('roads', 'waters'):
                grid.pop(name, None)
            grid.update(meta['strips'])
        grid['spawn'] = after.world['spawn']
        width, depth = grid['nx']+1, grid['nz']+1
        size, = struct.unpack('<I', source.read(4))
        stride = {terrain_block.FORMAT: 4, terrain_block.FORMAT_SURFACE: terrain_block.SURFACE_SAMPLE}.get(grid['format'])
        if not stride or size != width*depth*stride:
            raise ValueError('Grade de terreno anterior incompatível')
        # A cópia privada suja só as páginas tocadas. O arquivo publicado nunca é alterado no lugar.
        samples = np.memmap(source, dtype=np.uint8, mode='c', offset=source.tell(), shape=size)
        if 'layout' in meta:
            grid, samples = terrain_resize.block(samples, grid, after.world['grid'])
            width, depth = grid['nx']+1, grid['nz']+1
        if 'palette' in meta:
            if meta['palette']:
                grid['palette'] = meta['palette']
                if grid['format'] == terrain_block.FORMAT:
                    # A primeira pintura traz todos os cortes, inclusive as alturas.
                    samples = np.empty(width*depth*terrain_block.SURFACE_SAMPLE, np.uint8)
                    grid['format'] = terrain_block.FORMAT_SURFACE
            else:
                grid.pop('palette', None)
                samples = samples[:width*depth*4]
                grid['format'] = terrain_block.FORMAT
        size = samples.nbytes
        data.update(height_grid=grid, regional=info)
        for cut in meta['terrain']:
            i, j, x, z = cut['bounds']
            for field, offset, stride in [('offset', 0, 4), ('weights', width*depth*4, terrain_block.SURFACE_SAMPLE-4)]:
                if cut[field] is not None:
                    target = np.ndarray((depth, width, stride), np.uint8, samples, offset)
                    target[j:z+1, i:x+1] = np.ndarray((z-j+1, x-i+1, stride), np.uint8, payload, cut[field])
        with destination.open('wb') as out:
            out.write(stage.block(data))
            out.write(struct.pack('<I', len(models)))
            out.write(models)
            out.write(struct.pack('<I', sum(map(len, pieces))))
            out.writelines(pieces)
            out.write(struct.pack('<I', size))
            out.write(samples)
    return dict(regions=[cut['region'] for cut in meta['terrain']], sector_bytes=meta['sectors'],
                houses=meta.get('houses', []), families=meta.get('families', []),
                texture_bytes=meta.get('textures', {}).get('bytes', 0),
                material_chunks=meta.get('material_chunks', []), dropped=dropped,
                removed=meta.get('removed', []),
                changed_families=[list(key) for key in _families(memoryview(payload)[:meta['sectors']])],
                overlay_bytes=destination.stat().st_size)
