"""Exterior do bairro em setores que o motor carrega e descarta conforme a distância.

SEC1 (bairros legados) e SEC2 (famílias de representação independentes) acompanham o pacote VG10."""
from collections import defaultdict
from math import ceil, floor
import struct
from typing import NamedTuple

import numpy as np

from scenery import BACKED_GLASS, CLOSED, COARSE, DETAIL, OCCLUDER, SMALL


SIZE = 48.  # Lado de um setor, em metros.
VERTEX = 60  # Bytes de um vértice do VG10.
BASE, NEAR, FAR, VERY_FAR, LAST = range(5)
SCENERY, TERRAIN, BLOCK, HOUSE = range(4)  # HOUSE: casa do bairro em família própria, só com o nível BASE.
SWAP = 45.  # Distância em que o detalhe dá lugar à versão simples.
HEADER, CHUNK, BATCH = struct.Struct('<4s4IQ'), struct.Struct('<8f4IQ'), struct.Struct('<6f4I')
FAMILY = struct.Struct('<iiII')  # X, Z, domínio, reservado. Chunk.sector passa a ser o índice.


class Chunk(NamedTuple):
    sector: tuple
    kind: int
    parts: list  # (sinalizadores, malha), uma por lote de desenho.

    domain: int = SCENERY
    distance: tuple = (0., 0.)

    @property
    def reach(self):
        if self.domain != SCENERY:
            return self.distance
        return {BASE: (0., 0.), NEAR: (0., SWAP), FAR: (SWAP, 0.)}[self.kind]


class Region(NamedTuple):
    """Recorte da prévia em volta da câmera: centro (x, z) e raio, em metros."""
    x: float
    z: float
    radius: float

    def touches(self, x0, z0, x1, z1):
        dx, dz = max(x0-self.x, 0., self.x-x1), max(z0-self.z, 0., self.z-z1)
        return dx*dx + dz*dz <= self.radius*self.radius

    def cells(self, size, bounds, origin=(0., 0.)):
        """Células (i, j), de lado `size` a partir de `origin`, que cruzam `bounds` e alcançam o recorte.

        O custo acompanha o raio, não o tamanho do mapa."""
        (x0, z0, x1, z1), (ox, oz), r = bounds, origin, self.radius
        columns = range(floor((max(x0, self.x-r)-ox)/size + 1e-6), ceil((min(x1, self.x+r)-ox)/size - 1e-6))
        rows = range(floor((max(z0, self.z-r)-oz)/size + 1e-6), ceil((min(z1, self.z+r)-oz)/size - 1e-6))
        for i in columns:
            for j in rows:
                if self.touches(ox+i*size, oz+j*size, ox+(i+1)*size, oz+(j+1)*size):
                    yield i, j


def terrain_family(sector, levels):
    """Uma família para toda a região, sem misturar com detalhes das construções."""
    if len(levels) == 1:
        return [Chunk(sector, BASE, [(0, levels[0])], TERRAIN)]
    distances = (0., SWAP, 120., 200.)[:len(levels)] + (0.,)
    return [Chunk(sector, i+1, [(0, mesh)], TERRAIN, distances[i:i+2])
            for i, mesh in enumerate(levels)]


def blocks(parts, join, pieces, reduce_hlod):
    """Agrupa 2×2 setores de fachadas sem estado; transparências não saem de seus lotes."""
    size = 2*SIZE
    by_cell = defaultdict(list)
    for x, z, surfaces in parts:
        key = (int(x//size), int(z//size))
        by_cell[key].append(surfaces)
    out = []
    def bands(buildings, coarse):
        drop = DETAIL if coarse else COARSE
        return [(flags & (OCCLUDER | CLOSED | SMALL), mesh) for building in buildings
                for _, _, flags, mesh in building if not flags & drop and mesh.indices.size]
    for cell, buildings in sorted(by_cell.items()):
        if len(buildings) < 2:
            for building in buildings:
                pieces.extend(building)
            continue
        near, middle = bands(buildings, False), bands(buildings, True)
        if not near or not middle:
            for building in buildings:
                pieces.extend(building)
            continue
        merged = defaultdict(list)
        for flags, mesh in middle:
            # O agregado simplifica a casca distante; só faces certificadas podem ocultar.
            merged[(int(mesh.vertices[0, 8]), flags & CLOSED)].append(mesh)
        far = [(flags, reduce_hlod(join(meshes))) for (_,flags), meshes in sorted(merged.items())]
        if len(far) >= len(middle):
            for building in buildings:
                pieces.extend(building)
            continue
        out.append([Chunk(cell, NEAR, near, BLOCK, (0., SWAP)),
                    Chunk(cell, FAR, middle, BLOCK, (SWAP, 120.)),
                    Chunk(cell, VERY_FAR, far, BLOCK, (120., 0.))])
    return out


def prepare(pieces, join, families=()):
    """Prefixo assado: cobertura única por família; base e casca distante das construções.

    O prefixo faz sombra e rebate a luz de todos os níveis. No terreno ele é o nível fino: os outros só têm
    vértices dele, e a malha distante passaria por cima dos vértices finos das baixadas, que veriam o avesso dela."""
    exterior = group(pieces, join)
    lit = [chunk for chunk in exterior if chunk.kind != NEAR]
    others = [chunk for chunk in exterior if chunk.kind == NEAR]
    if families:
        for levels in families:
            cover = 0 if levels[0].domain == TERRAIN else len(levels)-1
            lit.append(levels[cover])
            others.extend(levels[:cover] + levels[cover+1:])
    return lit + others, len(lit)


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
            others[int(mesh.vertices[0, 8]), flags & (BACKED_GLASS | CLOSED | SMALL)].append(mesh)
    result = [Chunk(sector, kind, [*walls, *((flags, join(meshes)) for (_,flags), meshes in sorted(others.items()))])
              for (sector, kind), (walls, others) in chunks.items()]
    # O detalhe por último: ele recebe luz, mas não a rebate nem faz sombra no pré-cálculo.
    return sorted(result, key=lambda chunk: (chunk.kind == NEAR, chunk.sector, chunk.kind))


# Extensão opcional entre lotes e vértices. Dois cortes de uma superfície
# contínua: teto do corte baixo, piso do alto. Nunca usar o topo da AABB.
RIDGE = struct.Struct('<II6f')


def _ridges(number, mesh):
    heights = mesh.vertices[:, 1]
    if float(heights.max()) - float(heights.min()) < .5:
        return
    points = mesh.vertices[:, :3].astype(np.float64)
    if not np.isfinite(points).all():
        return
    faces = mesh.indices.reshape(-1, 3)
    lo, hi = points.min(axis=0), points.max(axis=0)
    # Uma simplificação pode deixar uma fenda (triângulo vertical
    # eliminado). Só aceitamos discos orientados com borda retangular.
    a, b, c = points[faces].transpose(1, 0, 2)
    if np.any((b[:, 0]-a[:, 0])*(c[:, 2]-a[:, 2]) >= (c[:, 0]-a[:, 0])*(b[:, 2]-a[:, 2])):
        return
    u = faces.ravel().astype(np.int64)
    v = np.roll(faces, -1, axis=1).ravel().astype(np.int64)
    border = np.zeros(len(u), dtype=bool)
    for axis in (0, 2):
        for end in (lo[axis], hi[axis]):
            side = (points[u, axis] == end) & (points[v, axis] == end)
            other = 2-axis
            x = np.sort(points[u[side], other])
            y = np.sort(points[v[side], other])
            if not len(x):
                return
            if x[0] > y[0]:
                x, y = y, x
            if x[0] != lo[other] or y[-1] != hi[other] or not np.array_equal(x[1:], y[:-1]):
                return
            border |= side
    u, v = u[~border], v[~border]
    if not np.array_equal(np.sort(u*len(points)+v), np.sort(v*len(points)+u)):
        return
    low = np.minimum(np.minimum(a, b), c)
    high = np.maximum(np.maximum(a, b), c)
    for axis in (0, 2):
        other = 2-axis
        cuts = np.linspace(lo[axis], hi[axis], 9, dtype=np.float32)
        bands = np.linspace(lo[other], hi[other], 5, dtype=np.float32)
        # Incluir todos os vértices dos triângulos que podem tocar o corte,
        # mesmo que só uma pequena parte dele esteja na faixa.
        bottom = np.empty((9, 4))
        top = np.empty_like(bottom)
        for i, cut in enumerate(cuts):
            mask = (low[:, axis] <= cut) & (high[:, axis] >= cut)
            l, h = low[mask], high[mask]
            for j in range(4):
                hit = (l[:, other] <= bands[j+1]) & (h[:, other] >= bands[j])
                if not hit.any():
                    return
                bottom[i, j], top[i, j] = l[hit, 1].min(), h[hit, 1].max()
        for width in (4, 2, 1):
            for j in range(0, 4, width):
                floor = bottom[:, j:j+width].min(axis=1)
                ceiling = top[:, j:j+width].max(axis=1)
                gain = floor[None, :] - ceiling[:, None]
                for slope in (np.triu(gain, 1), np.tril(gain, -1)):
                    p, q = np.unravel_index(slope.argmax(), slope.shape)
                    if slope[p, q] >= .5:
                        yield RIDGE.pack(number, axis, cuts[p], cuts[q], bands[j], bands[j+width], ceiling[p], floor[q])


def write(out, chunks, size, *, modern=False):
    """Grava o arquivo do pacote de `size` bytes; size 0 e modern marcam um delta regional, sempre SEC2."""
    batches = sum(len(chunk.parts) for chunk in chunks)
    modern = modern or any(chunk.domain != SCENERY for chunk in chunks)
    families = {}
    if modern:
        for chunk in chunks:
            key = (*chunk.sector, chunk.domain)
            if key not in families:
                families[key] = len(families)
    offset = HEADER.size + len(families)*FAMILY.size + len(chunks)*CHUNK.size + batches*BATCH.size
    # Os dois bytes altos identificam páginas detail2k, não a cobertura do lote.
    ridges = b''.join(record for i, chunk in enumerate(chunks)
                      if chunk.domain == TERRAIN and len(chunk.parts) == 1 and not (chunk.parts[0][0] & 0xffff)
                      for record in _ridges(i, chunk.parts[0][1]))
    if ridges:
        ridges = struct.pack('<4sI', b'RDG1', len(ridges)//RIDGE.size) + ridges
    offset += len(ridges)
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
            # Nas casas, cada lote tem um só byte de movimento (55): o motor recorta e anima a folha por ele.
            motion = int(mesh.vertices.view(np.uint8)[0, 55]) if chunk.domain == HOUSE else 0
            rows.extend(BATCH.pack(*(low+high)*.5, *(high-low)*.5+.0001, end, motion, int(mesh.vertices[0, 8]), flags))
        low, high = np.min(lows, axis=0), np.max(highs, axis=0)
        sector = (families[(*chunk.sector, chunk.domain)] if modern else
                  (chunk.sector[0] & 0xffff) | (chunk.sector[1] & 0xffff) << 16)
        table.extend(CHUNK.pack(*(low+high)*.5, *(high-low)*.5+.0001, *chunk.reach,
                                sector, chunk.kind, vertices, end, offset))
        offset += vertices*VERTEX + end*4
    out.write(HEADER.pack(b'SEC2' if modern else b'SEC1', len(chunks), batches, VERTEX, len(families), size))
    for x, z, domain in families:
        out.write(FAMILY.pack(x, z, domain, 0))
    out.write(table)
    out.write(rows)
    out.write(ridges)
    for chunk in chunks:
        for _, mesh in chunk.parts:
            out.write(np.ascontiguousarray(mesh.vertices).data)
        base = 0
        for _, mesh in chunk.parts:
            indices = mesh.indices + np.uint32(base) if base else np.ascontiguousarray(mesh.indices)
            out.write(indices.data)
            base += len(mesh.vertices)
