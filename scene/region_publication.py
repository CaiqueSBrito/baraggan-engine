"""Leitura das tabelas e das fontes associadas à publicação regional, sem alterá-la."""
import hashlib
import json
import math
import struct
from pathlib import Path

import atlas
import bake
import house_index
import pack
import project
import sectors
import terrain_grid
import world_sources


def _read(file, size):
    data = file.read(size)
    if len(data) != size:
        raise ValueError('tabela ou bloco truncado')
    return data


def _block(file, limit):
    size, = struct.unpack('<I', _read(file, 4))
    start = file.tell()
    if size > limit - start:
        raise ValueError('bloco fora do arquivo studio')
    return start, size


def _tables(file, start, size, package_size, origin, path):
    file.seek(start)
    if size < sectors.HEADER.size:
        raise ValueError('cabeçalho SEC2 truncado')
    magic, count, batches, stride, n, package = sectors.HEADER.unpack(_read(file, sectors.HEADER.size))
    if magic != b'SEC2' or stride != sectors.VERTEX or package != package_size or not 0 < n <= count:
        raise ValueError('cabeçalho SEC2 incompatível')
    tables = sectors.HEADER.size + n * sectors.FAMILY.size + count * sectors.CHUNK.size
    minimum = tables + batches * sectors.BATCH.size
    if minimum > size:
        raise ValueError('tabelas SEC2 fora do arquivo')
    keys, seen = [], set()
    for x, z, domain, reserved in sectors.FAMILY.iter_unpack(_read(file, n * sectors.FAMILY.size)):
        key = (x, z, domain)
        if domain > sectors.HOUSE or reserved or key in seen:
            raise ValueError('família SEC2 inválida ou duplicada')
        keys.append(key)
        seen.add(key)
    rows = _read(file, count * sectors.CHUNK.size)
    result, spans = {}, []
    for row in sectors.CHUNK.iter_unpack(rows):
        cx, cy, cz, hx, hy, hz, near, far, family, level, vertices, indices, offset = row
        length = vertices * sectors.VERTEX + indices * 4
        if (family >= n or level > sectors.LAST or not vertices or not indices or
                not all(math.isfinite(v) for v in row[:8]) or min(hx, hy, hz) < 0 or
                offset < minimum or offset + length > size):
            raise ValueError('nível SEC2 inválido ou fora do arquivo')
        spans.append((offset, offset + length))
        key = keys[family]
        levels = result.setdefault(key, [])
        if any(item['lod'] == level for item in levels):
            raise ValueError('nível SEC2 duplicado')
        levels.append(dict(lod=level, vertices=vertices, indices=indices, bytes=length,
                           offset=offset, file_offset=start + offset, path=str(path), origin=origin,
                           bounds=[cx-hx, cz-hz, cx+hx, cz+hz], near=near, far=far))
    if len(result) != n:
        raise ValueError('família SEC2 sem níveis')
    spans.sort()
    if any(end > next_start for (_, end), (next_start, _) in zip(spans, spans[1:])):
        raise ValueError('níveis SEC2 sobrepostos')
    for levels in result.values():
        levels.sort(key=lambda row: row['lod'])
    return result


def _source(path, stamps):
    path = Path(path).resolve()
    name = str(path)
    current = world_sources.stamp(path)
    known = name in stamps
    previous = stamps.get(name)
    return dict(path=name, stamp=current, published_stamp=previous, known=known,
                state='missing' if current is None else 'changed' if known and previous != current else
                      'current' if known else 'unknown')


class Publication:
    def __init__(self):
        self.path = project.BUILD / 'casa.vig'
        self.state = 'missing'
        self.cause = 'publicação ausente'
        self.index = None
        self.studio = None
        self.families = {}
        self.snapshot = None
        self.entry = None

    def details(self, key):
        try:
            return self._details(key)
        except (AttributeError, IndexError, KeyError, TypeError) as error:
            raise ValueError(f'índice da publicação inválido: {error}') from error

    def _details(self, key):
        if self.index is None:
            return None
        index = self.index
        text = ','.join(map(str, key))
        stamps = index.get('source_stamps', {})
        textures = atlas.Atlas(index)
        layers = []
        for ident in index.get('chunk_layers', {}).get(text, []):
            if type(ident) is not int or not 0 <= ident < len(textures.names):
                raise ValueError(f'índice de camada inválido: {ident}')
            label = textures.names[ident]
            labels = textures.labels(ident)
            chain, paths = [], set()
            for source_label in labels:
                current = source_label
                seen = set()
                while current not in seen:
                    seen.add(current)
                    parsed = textures.catalog.parse(current)
                    chain.append(dict(label=current, from_label=source_label,
                                      recipe=textures.recipes.get(current)))
                    if not parsed or parsed[0] not in ('aux', 'finish'):
                        break
                    current = parsed[1] if parsed[0] == 'aux' else parsed[1][0]
                paths.update(Path(path).resolve() for path in textures.catalog.paths(source_label))
            layers.append(dict(id=ident, label=label, labels=labels, ancestors=chain,
                               published_stamp=textures.stamps[ident],
                               sources=[_source(path, stamps) for path in sorted(paths)]))
        world = (self.snapshot or {}).get('world') or {}
        soil = index.get('chunk_soil', {}).get(text, [])
        palette = {item['id']: item for item in world.get('surface', {}).get('palette', [])}
        materials = [dict(id=ident, entry=palette.get(ident),
                          sources=[_source(path, stamps) for path in world_sources._maps(palette[ident])]
                          if ident in palette else []) for ident in soil]
        houses = []
        if key[2] == sectors.HOUSE:
            rows = {row['id']: row for row in self.snapshot.get('buildings', [])}
            for ident, record in index.get('houses', {}).items():
                if key[:2] not in house_index.keys(record):
                    continue
                row = rows.get(ident)
                plan = row.get('plan') if row else None
                path = project.world_path().parent / plan if plan else None
                published = self.entry.get('plans', {}).get(plan)
                source = _source(path, stamps) if path else None
                if source and not source['known']:
                    try:
                        value = json.loads(path.read_bytes())
                        value.pop('studio', None)
                        fresh = hashlib.sha256(json.dumps(value).encode()).hexdigest()
                    except (OSError, ValueError, TypeError, AttributeError):
                        fresh = None
                    source['current_signature'] = fresh
                    source['state'] = ('unknown' if fresh is None or published is None else
                                       'current' if fresh == published else 'changed')
                houses.append(dict(id=ident, row=row, plan=str(path) if path else None,
                                   plan_signature=published, plan_source=source))
        terrain = None
        if key[2] == sectors.TERRAIN and world.get('grid'):
            grid = world['grid']
            nx, nz = terrain_grid.validate_grid(grid)
            first = terrain_grid.region_key(grid, 0, 0)
            rx, rz = key[0] - first[0], key[1] - first[1]
            region = grid['region']
            if 0 <= rx < -(-nx // region) and 0 <= rz < -(-nz // region):
                bounds = [max(0, rx*region-1), max(0, rz*region-1),
                          min(nx, (rx+1)*region+1), min(nz, (rz+1)*region+1)]
                active = []
                for layer in world.get('layers', []):
                    if not layer.get('enabled'):
                        continue
                    channels = []
                    for channel in ('delta', 'paint', 'mask'):
                        for cell in layer.get(channel, {}):
                            i, j = map(int, cell.split(','))
                            if bounds[0] <= i <= bounds[2] and bounds[1] <= j <= bounds[3]:
                                channels.append(channel)
                                break
                    if channels:
                        active.append(dict(id=layer['id'], stage=layer['stage'], channels=channels))
                terrain = dict(region=[rx, rz], sample_halo=bounds, base=world.get('base', {}).get('kind'),
                               layers=active, source=_source(project.world_path(), stamps),
                               snapshot=str(project.BUILD / 'dev' / 'mundo-base.json'))
        return dict(levels=self.families.get(key, []), layers=layers, soil=materials, houses=houses, terrain=terrain)


def publication():
    result = Publication()
    state_file = project.BUILD / pack.STATE_FILE
    journal = project.BUILD / pack._JOURNAL_FILE
    if journal.exists():
        result.state, result.cause = 'invalid', 'publicação interrompida: journal presente'
        return result
    if not state_file.exists() and not result.path.exists():
        return result
    identity = None
    try:
        info = state_file.stat()
        identity = (info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns)
        state = pack._read_state()
        if state is None:
            raise ValueError('estado da publicação ausente ou inválido')
        entry = state['pacotes'].get('casa')
        if not isinstance(entry, dict) or not isinstance(entry.get('digest'), str):
            raise ValueError('registro do pacote ausente ou inválido')
        if not pack._package_current(state, 'casa', entry['digest']):
            raise ValueError('saídas da publicação ausentes ou incompatíveis')
        snapshot = project.BUILD / 'dev' / 'mundo-base.json'
        if not snapshot.is_file() or pack._sha256_file(snapshot) != entry.get('source'):
            raise ValueError('documento publicado ausente ou incompatível')
        data = json.loads(snapshot.read_bytes())
        if not isinstance(data, dict):
            raise ValueError('documento publicado inválido')
        index = bake.require_base(result.path, result.path.with_suffix('.edit.json'))
        package_size = result.path.stat().st_size
        base = result.path.with_suffix('.sectors')
        families = {}
        if 'casa.sectors' in entry['saidas']:
            with base.open('rb') as file:
                families = _tables(file, 0, base.stat().st_size, package_size, 'base', base)
        studio_path = result.path.with_suffix('.studio')
        with studio_path.open('rb') as file:
            size = studio_path.stat().st_size
            _, length = _block(file, size)
            studio = json.loads(_read(file, length))
            if not isinstance(studio, dict):
                raise ValueError('metadados studio inválidos')
            _, length = _block(file, size)
            file.seek(length, 1)
            overlay = studio.get('regional')
            if overlay:
                start, length = _block(file, size)
                sector_size = overlay['sectors']
                if type(sector_size) is not int or not 0 <= sector_size <= length:
                    raise ValueError('tamanho regional inválido')
                for key in overlay.get('removed', []):
                    if not isinstance(key, list) or len(key) != 3 or any(type(v) is not int for v in key) or not 0 <= key[2] <= 3:
                        raise ValueError('chave removida inválida')
                    families.pop(tuple(key), None)
                if sector_size:
                    families.update(_tables(file, start, sector_size, 0, 'delta', studio_path))
        result.index, result.studio, result.families = index, studio, families
        result.snapshot, result.entry = data, entry
        try:
            current = (pack._package_current(state, 'casa', pack._compute_digest('casa')) and
                       not world_sources.changes(index.get('source_stamps', {})))
        except (OSError, ValueError, KeyError, TypeError) as error:
            result.state, result.cause = 'stale', f'fontes indisponíveis ou inválidas: {error}'
        else:
            if current:
                result.state, result.cause = 'current', None
            else:
                result.state, result.cause = 'stale', 'fontes divergentes da publicação'
    except (OSError, ValueError, TypeError, KeyError, IndexError, struct.error) as error:
        result.state, result.cause = 'invalid', str(error)
    if identity is not None:
        try:
            info = state_file.stat()
            changed = identity != (info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns)
        except OSError:
            changed = True
        if changed or journal.exists():
            result = Publication()
            result.state, result.cause = 'invalid', 'publicação mudou durante a consulta'
    if result.state == 'invalid':
        result.index = result.studio = result.snapshot = result.entry = None
        result.families = {}
    return result
