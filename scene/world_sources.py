"""Arquivos que podem mudar sem mudar o documento do mundo."""
from pathlib import Path

import project
import scans


def stamp(path):
    try:
        info = path.stat()
    except FileNotFoundError:
        return None
    # Sem ctime: criar ou apagar uma cópia por link do arquivo o altera sem tocar no conteúdo.
    return [info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns]


def _maps(entry):
    root = scans.ROOT if entry['source'] == 'engine' else project.ROOT / 'superficies'
    return [(root / f"{entry['file']}_{channel}.{ext}").resolve() for channel, ext in scans._EXT.items()]


def _vehicle_path(path):
    vehicle = project.read_manifest(path.parent)['VEHICLE']
    return ['vehicle-path-v1', str(vehicle) if vehicle is not None else None]


def files(doc, index):
    import atlas
    paths = set(atlas.Atlas(index).sources())
    # A escolha do perfil e os pivôs também afetam a malha, mesmo sem trocar uma textura.
    paths.add(project.MANIFEST)
    if project.VEHICLE is not None:
        import vehicle
        paths.update((project.VEHICLE, (project.MODELS / vehicle.load().resource).resolve()))
    for entry in doc.world.get('surface', {}).get('palette', ()):
        paths.update(_maps(entry))
    vehicle = project.VEHICLE
    return {str(path): (['vehicle-path-v1', str(vehicle) if vehicle is not None else None]
                        if path == project.MANIFEST else stamp(path)) for path in sorted(paths)}


def changes(previous):
    """A lista é a do pacote anterior: inclusão de material passa pela edição da cena."""
    result = {}
    for name, token in previous.items():
        path = Path(name)
        current = _vehicle_path(path) if path == project.MANIFEST else stamp(path)
        if current != token:
            if path == project.MANIFEST:
                project.refresh()
            result[path] = current
    return result


def chunk_layers(chunks, textures):
    """A família inteira usa a união dos lotes e das páginas de detalhe dos seus níveis."""
    used = {}
    for chunk in chunks:
        x, z = chunk.sector
        layers = used.setdefault(f'{x},{z},{chunk.domain}', set())
        for _, mesh in chunk.parts:
            ident = int(mesh.vertices[0, 8])
            if ident in layers:
                continue
            layers.add(ident)
            first, count = textures.detail(ident)
            if count:
                layers.update(range(first, first+count))
    return {key: sorted(layers) for key, layers in used.items()}


def soil_key(grid, at):
    import sectors
    import terrain_grid
    x, z = terrain_grid.region_key(grid, *at)
    return f'{x},{z},{sectors.TERRAIN}'


def dependencies(index, meta, chunks, before, after, sources, textures):
    """Atualiza a lista de consumidores por chave espacial, inclusive ao encolher o mapa."""
    old = {entry['id']: entry for entry in before.world.get('surface', {}).get('palette', ())}
    new = {entry['id']: entry for entry in after.world.get('surface', {}).get('palette', ())}
    layers = index.get('chunk_layers', {})
    soil = index.get('chunk_soil', {})
    if chunks or meta['removed']:
        layers = {**layers, **chunk_layers(chunks, textures)}
        soil = soil.copy()
        for key in meta['removed']:
            name = ','.join(map(str, key))
            layers.pop(name, None)
            soil.pop(name, None)
        for cut in meta['terrain']:
            name = soil_key(after.world['grid'], cut['region'])
            if cut.get('materials') and name in layers:
                soil[name] = cut['materials']
            else:
                soil.pop(name, None)
        index = dict(index, chunk_layers=layers, chunk_soil=soil)
    if sources or old != new or textures.fresh:
        changed = {name for name, entry in new.items()
                   if old.get(name) != entry or (sources and any(path in sources for path in _maps(entry)))}
        affected = {name for name, ids in soil.items() if not changed.isdisjoint(ids)}
        if textures.fresh:
            affected.update(name for name, ids in layers.items() if not textures.fresh.isdisjoint(ids))
        meta['material_chunks'] = sorted(affected)
        index = dict(index, **textures.fields())
        index['source_stamps'] = files(after, index)
    return index


def vehicle_changed(changed):
    if project.MANIFEST in changed or project.VEHICLE in changed:
        return True
    if project.VEHICLE is None or not any(path.suffix.lower() == '.glb' for path in changed):
        return False
    import vehicle
    return (project.MODELS / vehicle.load().resource).resolve() in changed


def houses(doc, changed):
    glbs = {path for path in changed if path.suffix.lower() == '.glb'}
    if not glbs:
        return set()
    return {key for key, building in doc.buildings.items() if any(
        item.kind == 'asset' and (project.MODELS / item.components['resource']).resolve() in glbs
        for item in building.entities.values())}
