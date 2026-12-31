"""Mapas de iluminação e cadeias BC7 da engine. O índice fica no fim para gerar em uma passagem."""
import json
import mmap
from pathlib import Path
import struct

import numpy as np


PATH = Path(__file__).resolve().parents[1] / 'build/livre/materiais.pack'
FOOTER = struct.Struct('<4sQ')
MAGIC = b'MAT1'


class Bank:
    def __init__(self, path):
        with path.open('rb') as stream:
            stream.seek(-FOOTER.size, 2)
            magic, index = FOOTER.unpack(stream.read(FOOTER.size))
            if magic != MAGIC or index >= stream.tell() - FOOTER.size:
                raise ValueError(f'biblioteca de materiais inválida: {path}')
            self.data = mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ)
        manifest = json.loads(self.data[index:-FOOTER.size])
        self.limit = index
        self.entries = manifest['entries']
        self.encoder = manifest['encoder']
        self.blocks = {int(offset): value for offset, value in manifest['blocks'].items()}
        self.start = np.frombuffer(self.data, 'u1', 1).ctypes.data

    def arrays(self, key):
        if rows := self.entries.get(key):
            return tuple(np.ndarray(shape, dtype, buffer=self.data, offset=offset) for dtype, shape, offset in rows)

    def compressed(self, pixels, attr):
        # Só o mapa original, imutável. Cópias, recortes e acabamentos ajustados seguem o compressor normal.
        row = self.blocks.get(pixels.ctypes.data - self.start)
        if row and (attr, pixels.nbytes) == (row[0], row[1]):
            if row[2] < 0 or row[2] + row[3] > self.limit:
                raise ValueError('página BC7 fora da biblioteca de materiais')
            return np.frombuffer(self.data, 'u1', row[3], row[2])


def build(library, output):
    import bake
    import sky_pages
    import unity_finishes

    output.parent.mkdir(parents=True, exist_ok=True)
    entries, blocks = {}, {}
    with bake.staged(output) as stream:
        def store(array):
            offset = stream.tell()
            stream.write(np.ascontiguousarray(array))
            return offset

        class Compiler(bake.Cache):
            def arrays(self, kind, resource, dependencies, create, *, label=None):
                arrays = super().arrays(kind, resource, dependencies, create, label=label)
                if kind not in ('materials', 'procedural', 'sky'):
                    return arrays
                key = self.material_key(kind, resource, dependencies)
                rows = entries[key] = []
                # Variantes de uma mesma fonte podem dividir a normal.
                shared = {}
                for array in arrays:
                    if id(array) not in shared:
                        shared[id(array)] = store(array)
                    offset = shared[id(array)]
                    rows.append((array.dtype.str, array.shape, offset))
                    if array.ndim == 3:
                        self.offsets[id(array)] = offset
                return arrays

        cache = Compiler()
        cache.bank = None
        cache.offsets = {}

        def include(name, layer):
            for attr in ('base', 'normal'):
                pixels = getattr(layer, attr)
                offset = cache.offsets[id(pixels)]
                if offset in blocks:
                    continue
                page = bake.compress(cache, library, name, attr, pixels)
                blocks[offset] = (attr, pixels.nbytes, store(page), page.nbytes)

        for name, layer in zip(bake.BUILTIN_LAYERS, bake.builtin_layers(cache), strict=True):
            include(name, layer)
        for name, pair in zip(unity_finishes.catalog_names(), bake.unity_layers(cache), strict=True):
            include(name, bake.Layer(*pair))
        include('reserva nativa', bake.reserve_layer(cache))
        materials = bake.material_catalog()
        for name in materials:
            include(f'procedural: {name}', bake.material_layer(cache, materials, name))
        for name in dict.fromkeys(key for _, group in bake._detail_groups(materials, materials) for key in group):
            tiles = bake.detail_tiles(cache, materials[name], name)
            for i in range(4):
                include(f'2K: {name} {i}', bake.Layer(*tiles[2*i:2*i+2]))
        sky_pages.pages(cache, library)
        index = stream.tell()
        stream.write(bake.encode(dict(entries=entries, blocks=blocks, encoder=bake.encoder_key())))
        stream.write(FOOTER.pack(MAGIC, index))
        bake.replace(stream, output)


if __name__ == '__main__':
    import sys
    build(*map(Path, sys.argv[1:]))
