"""Exterior do bairro em setores que o motor carrega e descarta conforme a distância.

Formato SEC1, ao lado do pacote VG10: blocos com malha própria, cada um válido numa faixa de distância."""
from collections import defaultdict
import struct
from typing import NamedTuple

import numpy as np

from scenery import COARSE, DETAIL, OCCLUDER


SIZE = 48.  # Lado de um setor, em metros.
VERTEX = 60  # Bytes de um vértice do VG10.
BASE, NEAR, FAR = range(3)
SWAP = 45.  # Distância em que o detalhe dá lugar à versão simples.
HEADER, CHUNK, BATCH = struct.Struct('<4s4IQ'), struct.Struct('<8f4IQ'), struct.Struct('<6f4I')


class Chunk(NamedTuple):
    sector: tuple
    kind: int
    parts: list  # (sinalizadores, malha), uma por lote de desenho.

    @property
    def reach(self):
        return {BASE: (0., 0.), NEAR: (0., SWAP), FAR: (SWAP, 0.)}[self.kind]


def _kind(flags):
    return NEAR if flags & DETAIL else FAR if flags & COARSE else BASE


def group(pieces, join):
    """Junta peças (x, z, sinalizadores, malha) por setor, faixa e material; quem oculta fica num lote só seu."""
    chunks = defaultdict(lambda: ([], defaultdict(list)))
    for x, z, flags, mesh in pieces:
        if not mesh.indices.size:
            continue
        walls, others = chunks[(int(x//SIZE), int(z//SIZE)), _kind(flags)]
        if flags & OCCLUDER:
            walls.append((OCCLUDER, mesh))
        else:
            others[int(mesh.vertices[0, 8])].append(mesh)
    result = [Chunk(sector, kind, [*walls, *((0, join(meshes)) for _, meshes in sorted(others.items()))])
              for (sector, kind), (walls, others) in chunks.items()]
    # O detalhe por último: ele recebe luz, mas não a rebate nem faz sombra no pré-cálculo.
    return sorted(result, key=lambda chunk: (chunk.kind == NEAR, chunk.sector, chunk.kind))


def write(out, chunks, size):
    """Grava o arquivo do pacote de `size` bytes."""
    batches = sum(len(chunk.parts) for chunk in chunks)
    offset = HEADER.size + len(chunks)*CHUNK.size + batches*BATCH.size
    table, rows = bytearray(), bytearray()
    for chunk in chunks:
        lows, highs, end, vertices = [], [], 0, 0
        for flags, mesh in chunk.parts:
            points = mesh.vertices[:, :3]
            low, high = points.min(axis=0), points.max(axis=0)
            lows.append(low)
            highs.append(high)
            end += mesh.indices.size
            vertices += len(points)
            rows.extend(BATCH.pack(*(low+high)*.5, *(high-low)*.5+.0001, end, 0, int(mesh.vertices[0, 8]), flags))
        low, high = np.min(lows, axis=0), np.max(highs, axis=0)
        table.extend(CHUNK.pack(*(low+high)*.5, *(high-low)*.5+.0001, *chunk.reach,
                                (chunk.sector[0] & 0xffff) | (chunk.sector[1] & 0xffff) << 16, chunk.kind,
                                vertices, end, offset))
        offset += vertices*VERTEX + end*4
    out.write(HEADER.pack(b'SEC1', len(chunks), batches, VERTEX, 0, size))
    out.write(table)
    out.write(rows)
    for chunk in chunks:
        for _, mesh in chunk.parts:
            out.write(np.ascontiguousarray(mesh.vertices).data)
        base = 0
        for _, mesh in chunk.parts:
            out.write((mesh.indices + np.uint32(base)).data)
            base += len(mesh.vertices)
