"""Troca, num pacote já preparado, só a malha residente do veículo que anda: modelo, posição, vidro ou rig novos.

Terreno, setores, casas e grade de luz seguem como estão. Mudam os lotes do veículo, a luz dos vértices deles e as
camadas dos materiais dele, num pacote novo: o anterior nunca é alterado."""
from dataclasses import replace
import json
import mmap
from pathlib import Path
import shutil
import struct

import numpy as np

import atlas
import bake
import regional
import sectors
import vehicle
import vehicle_visual

_CLUES_AND_STAIRS = 52  # Bytes entre o cabeçalho e os ambientes do VG10.
_ZONE, _BODY = 68, 32
_BATCH = struct.Struct('<6f4I')  # Centro, meia caixa, fim dos índices, movimento, camada, sinalizadores.


def write(doc, base, destination, primary, progress):
    """Grava junto de `destination` a base com a malha atual do veículo; None se a do pacote ainda serve.

    `base` é o `world_delta.Base` carregado. Devolve (base nova, bloco TXL1 das camadas que ela mudou, arquivos
    derivados que deixaram de existir). Levanta regional.NeedsRebuild quando o pacote não permite a troca."""
    index = base.index
    # Sem resumo da malha, o pacote não diz o que tem: quem recusa é regional.build, se o veículo mudou.
    if primary is None or not isinstance(index.get('driven'), str):
        return None
    truck = vehicle.load()
    position = doc.buildings[primary].entities[primary].components['position']
    shape = vehicle_visual.shape(truck, position)
    if shape is None or shape == index['driven']:
        return None
    if 'houses' not in index:
        raise regional.NeedsRebuild('o pacote não tem as casas em setores')
    progress('Trocando a malha do veículo', .05)
    textures = atlas.Atlas(index)
    opaque, glazing, flags = _meshes(truck, position, textures)
    index = dict(index, **textures.fields(), driven=shape)
    regional.build(doc, doc, replace(base, index=index), set(), check_cancel=lambda: None, receivers=opaque)

    fresh = set(textures.fresh)
    target = destination.with_suffix('.vig')
    with bake.staged(target) as out:
        layers = _splice(base.path, out, opaque, glazing, flags, textures.names, fresh, _pages(textures))
        size = out.tell()
        out.seek(0)
        digest = bake.structure_digest(size, out.read(min(size, bake.STRUCTURE_HEAD_BYTES)))
        bake.replace(out, target)

    index['bytes'] = size
    destination.with_suffix('.edit.json').write_bytes(bake.encode(index))
    structure = json.loads(base.path.with_suffix('.estrutura').read_bytes())
    structure.update(package_bytes=size, package_digest=digest)
    destination.with_suffix('.estrutura').write_bytes(json.dumps(
        structure, ensure_ascii=False, separators=(',', ':'), allow_nan=False).encode('utf-8'))
    _rebind_sectors(base.path, destination, size)
    changed = fresh | set(range(layers, len(textures.names)))
    dropped = _high_pages(base.path, destination, size, digest, textures, changed)
    return replace(base, path=target, index=index), textures.block(), dropped


def _meshes(truck, position, textures):
    """(peças opacas, vidros, sinalizadores por peça) do veículo, com os materiais em `textures`."""
    cache = textures.catalog.cache
    layers = {}

    def model_mesh(identity, name, glb, primitive, matrix):
        material = primitive.get('material')
        label = bake.model_label(name, glb, material)
        dependencies = bake.model_dependencies(glb, material)
        _, content, finish, regions = dependencies
        shared = None if finish is not None or regions else bake.digest(content)
        at = textures.model(label, shared, bake.digest(dependencies))
        if at not in layers:
            layers[at] = bake.model_layer(cache, glb, name, material, label)
        layer = layers[at]
        part, uv = glb.mesh(primitive, matrix, layer.uv_set)
        part.vertices[:, 8] = at
        if layer.occlusion is not None:
            part.vertices[:, 9] = bake.sample_occlusion(layer.occlusion, uv)
        return part, at

    lamps = {part.node for part in truck.parts if part.kind in vehicle_visual.LAMPS}
    family = 0 if Path(truck.resource).stem in ('pendant', 'kilim', 'lamp') else 3  # Como no preparo completo.
    opaque, glazing, flags = [], [], {}
    glb = textures.catalog.glb(truck.resource)
    for node, _, part, at in bake.vehicle_parts(truck, glb, position, model_mesh):
        if at is None:
            glazing.append(part)
            continue
        aux = textures.add_aux(at) if layers[at].aux is not None else None
        code = aux + 1 if aux is not None and aux < 255 else 0
        bake.mark_detail(part.vertices, family)
        marks = part.vertices.view(np.uint8)
        if node in lamps:
            marks[:, 47] = vehicle_visual.LENS
        marks[:, 51] = 0
        marks[:, 59] = code
        flags[id(part)] = code << 8 | (8 if layers[at].blend else 0)
        opaque.append(part)
    return opaque, glazing, flags


def _pages(textures):
    """Os mapas BC7 (cor, normal) de uma camada do atlas."""
    def pages(ident):
        label = textures.names[ident]
        layer = textures.catalog.layer(label) if textures.catalog.stamp(label) is not None else None
        if layer is None:
            raise regional.NeedsRebuild(f'camada sem fonte para refazer: {label}')
        return tuple(bake.compress(textures.catalog.cache, regional.LIBRARY, label, attr,
                                   getattr(layer, attr)).tobytes() for attr in ('base', 'normal'))
    return pages


def _splice(source, out, opaque, glazing, flags, names, fresh, pages):
    """Copia o VG10 de `source` para `out` com outro veículo e o atlas de `names`; devolve as camadas que tinha.

    Os lotes parados abrem a parte residente e ficam; os do rig, o resto dela e os vidros são o veículo."""
    with source.open('rb') as file, mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ) as data, \
            memoryview(data) as view:
        header = list(bake.HEADER.unpack_from(view))
        vertices, indices, layers = header[1], header[2], header[4]
        bodies, batches, gx, gy, gz, resident, zones = *header[25:31], header[33]
        streamed = layers - resident
        start = bake.HEADER.size + _CLUES_AND_STAIRS + zones*_ZONE + bodies*_BODY
        layer_bytes, small = bake.LAYER_BYTES, bake.THUMBNAIL_BYTES
        fixed = 24*4*gx*gy*gz + 3*bake.texture_bytes(*bake.PANORAMA_SIZE)
        mesh_at = (len(view) - 2*(resident*layer_bytes + streamed*small) - fixed - 2*streamed*layer_bytes
                   - indices*4 - vertices*bake.VERTEX_SIZE)
        if start + batches*_BATCH.size > mesh_at or len(names) < layers:
            raise regional.NeedsRebuild('o leiaute do pacote não confere')

        rows = list(_BATCH.iter_unpack(view[start:start + batches*_BATCH.size]))
        kept = next((i for i, row in enumerate(rows) if row[7] >= vehicle.RIG), len(rows))
        if any(row[7] < vehicle.RIG for row in rows[kept:]):
            raise regional.NeedsRebuild('o veículo não fecha a parte residente')
        end = rows[kept-1][6] if kept else 0
        index_at = mesh_at + vertices*bake.VERTEX_SIZE
        still = np.frombuffer(view[index_at:index_at + end*4], '<u4').copy()
        count = int(still.max()) + 1 if end else 0
        anchor = bake.Mesh(np.frombuffer(view[mesh_at:mesh_at + count*bake.VERTEX_SIZE], '<f4').reshape(-1, 15).copy(),
                           still)
        solid = bake.join_meshes([anchor, *opaque])
        windows = bake.join_meshes(glazing) if glazing else bake.Mesh(
            np.empty((0, 15), dtype='<f4'), np.empty(0, dtype='<u4'))
        table = bytearray(view[start:start + kept*_BATCH.size])
        for row in _BATCH.iter_unpack(bake.draw_batches(opaque, (), 0, flags)):
            table += _BATCH.pack(*row[:6], end + row[6], *row[7:])

        replaced = sorted(ident for ident in fresh if ident < layers)
        if replaced and replaced[0] < resident:
            raise regional.NeedsRebuild('o veículo mudaria uma camada residente')
        maps = {ident: pages(ident) for ident in (*replaced, *range(layers, len(names)))}

        header[1] = len(solid.vertices) + len(windows.vertices)
        header[2] = solid.indices.size + windows.indices.size
        header[3] = solid.indices.size
        header[4] = len(names)
        header[26] = len(table) // _BATCH.size
        out.write(bake.HEADER.pack(*header))
        out.write(view[bake.HEADER.size:start])
        out.write(table)
        out.write(view[start + batches*_BATCH.size:mesh_at])
        out.write(solid.vertices.tobytes())
        out.write(windows.vertices.tobytes())
        out.write(solid.indices.astype('<u4').tobytes())
        out.write((windows.indices + np.uint32(len(solid.vertices))).astype('<u4').tobytes())

        at = index_at + indices*4

        def section(size, changed, added):
            """Uma fileira de páginas sob demanda: troca as de `changed` e acrescenta `added` no fim."""
            nonlocal at
            cursor = at
            for ident, page in changed:
                offset = at + (ident-resident)*size
                out.write(view[cursor:offset])
                out.write(page)
                cursor = offset + size
            at += streamed*size
            out.write(view[cursor:at])
            for page in added:
                out.write(page)

        def copy(size):
            nonlocal at
            out.write(view[at:at+size])
            at += size

        added = range(layers, len(names))
        copy(2*resident*layer_bytes)
        for attr in (0, 1):
            section(small, [(i, maps[i][attr][-small:]) for i in replaced], (maps[i][attr][-small:] for i in added))
        copy(fixed)
        section(2*layer_bytes, [(i, b''.join(maps[i])) for i in replaced], (b''.join(maps[i]) for i in added))
    return layers


def _rebind_sectors(source, destination, size):
    """O SEC2 não muda: só o tamanho do pacote a que ele pertence."""
    target = destination.with_suffix('.sectors')
    shutil.copyfile(source.with_suffix('.sectors'), target)
    with target.open('r+b') as file:
        head = list(sectors.HEADER.unpack(file.read(sectors.HEADER.size)))
        head[-1] = size
        file.seek(0)
        file.write(sectors.HEADER.pack(*head))


def _high_pages(source, destination, size, digest, textures, changed):
    """Refaz o `.texhi`: as camadas de `changed` ganham as páginas atuais e as outras são copiadas.

    Devolve os arquivos que deixaram de existir."""
    old = source.with_suffix('.texhi')
    kept = {}
    if old.is_file():
        with old.open('rb') as file:
            _, count, _, _ = bake.HIGH_PAGES_HEADER.unpack(file.read(bake.HIGH_PAGES_HEADER.size))
            for ident, side, offset, length in bake.HIGH_PAGES_ROW.iter_unpack(
                    file.read(count*bake.HIGH_PAGES_ROW.size)):
                if ident not in changed:
                    kept[ident] = side, offset, length
    fresh = {}
    for ident in changed:
        if high := textures.catalog.high(textures.names[ident]):
            fresh[ident] = high
    ordered = sorted(kept.keys() | fresh.keys())
    if not ordered:
        return ['casa.texhi'] if old.is_file() else []
    with destination.with_suffix('.texhi').open('wb') as out:
        out.write(bake.HIGH_PAGES_HEADER.pack(b'TXH1', len(ordered), size, digest.encode('ascii')))
        at = bake.HIGH_PAGES_HEADER.size + len(ordered)*bake.HIGH_PAGES_ROW.size
        for ident in ordered:
            side = kept[ident][0] if ident in kept else fresh[ident][0]
            length = 2*bake.texture_bytes(side, side)
            out.write(bake.HIGH_PAGES_ROW.pack(ident, side, at, length))
            at += length
        source_file = old.open('rb') if kept else None
        try:
            for ident in ordered:
                if ident in kept:
                    _, offset, length = kept[ident]
                    source_file.seek(offset)
                    out.write(source_file.read(length))
                    continue
                side, layer = fresh[ident]
                for attr in ('base', 'normal'):
                    out.write(bake.compress(textures.catalog.cache, regional.LIBRARY,
                                            f'{textures.names[ident]}/{side}', attr, getattr(layer, attr)))
        finally:
            if source_file:
                source_file.close()
    return []
