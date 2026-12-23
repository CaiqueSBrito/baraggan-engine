"""Empacota o elenco da Casa dos Venn em VACT v4: python actors.py OUTPUT ...

Os personagens vêm do catálogo data-driven (characters.json por padrão, ou
--catalog): uma lista de personagens selecionáveis (kind=0) seguida dos
modelos extras da ocorrência (kind=1 criatura, kind=2 jogador).

Os GLBs são lidos do caminho indicado no catálogo, as texturas externas seguem
os mapas HDRP -> (sRGB+roughness/alpha, normal+metallic) em 256x256 (com
fallback para texturas PBR embutidas no GLB) e as animações vêm de
actor_motion.py.

Formato VACT v4 little-endian:
    Header: 'VACT', version=4, model_count, layer_count.
    LayerInfo[layer_count]: cutoff (u8), shadow_cutoff (u8), roughness (u8), flags (u8).
    Por modelo: kind (u8), id_len (u16), id_utf8, name_len (u16), name_utf8,
                default_height (f32), default_radius (f32),
                joints (u32), floor (f32), rig+clipes (se joints > 0), LOD0, LOD1.
    Cada clipe: frames (u32), flags (u32, bit 0 = loop), duration (f32), stride (f32),
                samples[frames*joints] (7*f32), contact[frames] (2*f32 se stride > 0).
    Fim do arquivo: todas as camadas RGBA8 256x256 de cor, seguidas das normais.

Peças com recorte por alpha (cabelo, barba, cílios, sobrancelhas) são incluídas
com alpha linear em color.a e rugosidade constante em LayerInfo. Camadas transparentes
(EyeOcclusion, Tearline) continuam excluídas com relato explícito.
"""

import argparse
from dataclasses import dataclass
import hashlib
import io
import json
import math
import mmap
import os
from pathlib import Path
import re
import struct

import numpy as np
from PIL import Image

import actor_motion
import bake


DEFAULT_CATALOG = Path(__file__).resolve().parent / 'characters.json'
REPO_ROOT = Path(__file__).resolve().parents[2]
KIND_CHARACTER = 0
KIND_CREATURE = 1
KIND_PLAYER = 2
EXTRA_KINDS = {'creature': KIND_CREATURE, 'player': KIND_PLAYER}
REQUIRED_BONES = ('Hips', 'Spine', 'Chest', 'Head',
                  'Thigh.L', 'Shin.L', 'Foot.L', 'Thigh.R', 'Shin.R', 'Foot.R')
PARTS = ('Mantle', 'LeftMembrane', 'RightMembrane', 'Filaments', 'Nodule')
TILE = 256
MAX_LAYERS = 128
MAX_LOD_VERTS = 260000
MAX_LOD_INDICES = 1500000
MAX_PACKAGE_BYTES = 512 * 1024 * 1024

VERTEX = np.dtype([
    ('position', '<f4', 3), ('normal', '<f4', 3), ('uv', '<f4', 2),
    ('layer', '<u4'), ('ao', '<f4'), ('joint', 'u1', 4), ('weight', 'u1', 4),
])
MORPH = np.dtype([('index', '<u4'), ('delta', '<f4', (3, 2, 3))])

# Canais de expressão facial compatíveis com VACT (talk, blink, wound).
MORPH_CHANNELS = (
    ('jawOpen',),
    ('eyeBlinkLeft', 'eyeBlinkRight'),
    ('browDownLeft', 'browDownRight', 'mouthFrownLeft', 'mouthFrownRight'),
)
MORPH_EPSILON = 3.0e-4

# Materiais têxteis/couro cujos *_mask.png possuem R=1.0 espúrio (VennRoom.cs:422 usa metallic=0).
NON_METALLIC_GARMENTS = frozenset({
    'Couro', 'Forro', 'Grafite', 'Lona', 'Indigo', 'Petroleo', 'Vinho',
    'Canela', 'Marfim', 'Mostarda', 'Musgo', 'Linha', 'Sombra',
})

# Cores sólidas usadas por VennRoom.cs:414-421 para acabamentos sem textura.
# Unity aplica .gamma em cima dos valores lineares abaixo (convertidos para sRGB).
SOLID_FINISHES = {
    'Linha': ((0.38, 0.29, 0.19), 0.72, 0.0),
    'Latão': ((0.39, 0.235, 0.104), 0.41, 0.78),
    'Sombra': ((0.023, 0.017, 0.013), 0.72, 0.0),
}


@dataclass
class Mesh:
    vertices: np.ndarray
    faces: np.ndarray
    morph: np.ndarray


class SourceGlb:
    """Leitor mínimo de GLB 2 a partir de um caminho absoluto."""

    def __init__(self, path):
        self.path = Path(path).resolve()
        self.filename = self.path.name
        with self.path.open('rb') as handle:
            stat = os.fstat(handle.fileno())
            if stat.st_size < 12:
                raise ValueError(f'{self.path}: cabeçalho GLB 2 inválido')
            raw = mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ)
        if struct.unpack_from('<4s2I', raw) != (b'glTF', 2, len(raw)):
            raise ValueError(f'{self.path}: cabeçalho GLB 2 inválido')

        self.data = None
        self.binary = None
        offset = 12
        while offset < len(raw):
            size, kind = struct.unpack_from('<I4s', raw, offset)
            start = offset + 8
            offset = start + size
            if offset > len(raw):
                raise ValueError(f'{self.path}: bloco GLB truncado')
            if kind == b'JSON':
                self.data = json.loads(raw[start:offset])
            elif kind == b'BIN\x00':
                self.binary = memoryview(raw)[start:offset]
        if self.data is None or self.binary is None:
            raise ValueError(f'{self.path}: faltam blocos JSON ou BIN')
        if self.data.get('extensionsRequired'):
            raise ValueError(f'{self.path}: extensões obrigatórias não suportadas: '
                             f'{self.data["extensionsRequired"]}')

    def buffer_view(self, number):
        view = self.data['bufferViews'][number]
        if view['buffer'] != 0:
            raise ValueError(f'{self.filename}: apenas buffer BIN interno é suportado')
        start = view.get('byteOffset', 0)
        end = start + view['byteLength']
        if start < 0 or end > len(self.binary):
            raise ValueError(f'{self.filename}: bufferView fora do bloco BIN')
        return self.binary[start:end]

    def read_elements(self, view, offset, count, width, dtype, stride):
        return np.ndarray((count, width), dtype=dtype, buffer=self.buffer_view(view),
                          offset=offset, strides=(stride, dtype.itemsize))

    def accessor(self, index):
        spec = self.data['accessors'][index]
        width = bake.ELEMENT_WIDTHS[spec['type']]
        dtype = np.dtype(bake.COMPONENT_TYPES[spec['componentType']])
        count = spec['count']
        packed = width * dtype.itemsize
        view = spec.get('bufferView')
        if view is None:
            values = np.zeros((count, width), dtype=dtype)
        else:
            stride = self.data['bufferViews'][view].get('byteStride', packed)
            values = self.read_elements(view, spec.get('byteOffset', 0), count, width, dtype, stride)
        if 'sparse' in spec:
            sparse = spec['sparse']
            idx_spec = sparse['indices']
            val_spec = sparse['values']
            idx_dtype = np.dtype(bake.COMPONENT_TYPES[idx_spec['componentType']])
            rows = self.read_elements(idx_spec['bufferView'], idx_spec.get('byteOffset', 0),
                                      sparse['count'], 1, idx_dtype, idx_dtype.itemsize)[:, 0]
            if view is not None:
                values = values.copy()
            values[rows] = self.read_elements(val_spec['bufferView'], val_spec.get('byteOffset', 0),
                                              sparse['count'], width, dtype, packed)
        if spec.get('normalized', False):
            return np.maximum(values.astype(np.float32) / np.iinfo(dtype).max, -1.0)
        return values

    def inverse_binds(self, skin):
        spec = self.data['accessors'][skin['inverseBindMatrices']]
        if spec['type'] != 'MAT4' or spec['componentType'] != 5126 or 'sparse' in spec:
            raise ValueError(f'{self.filename}: inverseBindMatrices não é MAT4 float denso')
        view = spec['bufferView']
        stride = self.data['bufferViews'][view].get('byteStride', 64)
        return self.read_elements(view, spec.get('byteOffset', 0), spec['count'],
                                  16, np.dtype('<f4'), stride).reshape(-1, 4, 4).transpose(0, 2, 1)


def primitive_faces(glb, primitive):
    count = glb.data['accessors'][primitive['attributes']['POSITION']]['count']
    source = (glb.accessor(primitive['indices'])[:, 0] if 'indices' in primitive
              else np.arange(count))
    faces = bake.triangle_indices(source, primitive.get('mode', 4)).astype(np.int32)
    if not len(faces) or faces.min() < 0 or faces.max() >= count:
        raise ValueError(f'{glb.filename}: índices de primitiva inválidos')
    return faces


def compact(mesh, faces):
    keep, index = np.unique(faces.ravel(), return_inverse=True)
    return Mesh(mesh.vertices[keep], index.reshape(-1, 3), mesh.morph[keep])


def join_meshes(meshes):
    offset = 0
    faces = []
    for mesh in meshes:
        faces.append(mesh.faces + offset)
        offset += len(mesh.vertices)
    return Mesh(
        np.concatenate([m.vertices for m in meshes]),
        np.concatenate(faces),
        np.concatenate([m.morph for m in meshes]),
    )


def weld_exact(mesh):
    """Solda apenas vértices com todos os atributos (incluindo morph) idênticos."""
    v = mesh.vertices
    n = len(v)
    key = np.column_stack((
        np.rint(v['position'].astype(np.float64) * 1e5).astype(np.int64),
        np.rint(v['normal'].astype(np.float64) * 1e3).astype(np.int64),
        np.rint(v['uv'].astype(np.float64) * 1e5).astype(np.int64),
        v['layer'].astype(np.int64),
        np.rint(v['ao'].astype(np.float64) * 1e3).astype(np.int64),
        v['joint'].astype(np.int64),
        v['weight'].astype(np.int64),
        np.rint(mesh.morph[:, :, 0].reshape(n, 9).astype(np.float64) * 1e5).astype(np.int64),
    ))
    _, keep, inverse = np.unique(key, axis=0, return_index=True, return_inverse=True)
    faces = inverse[mesh.faces]
    valid = (faces[:, 0] != faces[:, 1]) & (faces[:, 1] != faces[:, 2]) & (faces[:, 2] != faces[:, 0])
    return compact(Mesh(v[keep], faces[valid], mesh.morph[keep]), faces[valid])


def quantize_weights_batch(joints_in, weights_in, joint_count):
    """Ordena top-4 influências decrescentes, soma exata 255, zeros só no fim."""
    n = len(weights_in)
    w = np.maximum(np.asarray(weights_in, dtype=np.float64), 0.0)
    j = np.asarray(joints_in, dtype=np.int32)
    if np.any(j[w > 0.0] >= joint_count) or np.any(j[w > 0.0] < 0):
        raise ValueError('índice de junta fora da faixa em pesos de pele')

    # Soma duplicatas de junta por vértice quando existirem.
    if w.shape[1] > 1:
        for slot_a in range(w.shape[1]):
            for slot_b in range(slot_a + 1, w.shape[1]):
                dup = (w[:, slot_b] > 0.0) & (j[:, slot_a] == j[:, slot_b]) & (w[:, slot_a] > 0.0)
                if np.any(dup):
                    w[dup, slot_a] += w[dup, slot_b]
                    w[dup, slot_b] = 0.0

    total = w.sum(axis=1, keepdims=True)
    if np.any(total <= 0.0):
        raise ValueError('vértice sem influência de pele')

    order = np.argsort(-w, axis=1, kind='stable')[:, :4]
    ws = np.take_along_axis(w, order, axis=1)
    js = np.take_along_axis(j, order, axis=1)
    totals = ws.sum(axis=1, keepdims=True)
    scaled = ws * (255.0 / totals)
    quant = np.floor(scaled).astype(np.int32)
    rem = 255 - quant.sum(axis=1)
    frac = scaled - quant
    # Distribui resto nos maiores resíduos fracionários.
    frac_order = np.argsort(-frac, axis=1, kind='stable')
    for k in range(4):
        need = rem > k
        if np.any(need):
            idx = np.flatnonzero(need)
            quant[idx, frac_order[idx, k]] += 1

    js = np.where(quant > 0, js, 0)
    # Reordena para garantir decrescente + zeros no fim após arredondamento.
    final_order = np.argsort(-quant, axis=1, kind='stable')
    quant = np.take_along_axis(quant, final_order, axis=1)
    js = np.take_along_axis(js, final_order, axis=1)
    if np.any(quant.sum(axis=1) != 255) or np.any(quant[:, :-1] < quant[:, 1:]):
        raise ValueError('falha na normalização uint8 dos pesos')
    return js.astype(np.uint8), quant.astype(np.uint8)


def area2(triangles):
    a = triangles[:, 1] - triangles[:, 0]
    b = triangles[:, 2] - triangles[:, 0]
    return a[:, 0] * b[:, 1] - a[:, 1] * b[:, 0]


def face_vectors(triangles):
    return np.cross(triangles[:, 1] - triangles[:, 0], triangles[:, 2] - triangles[:, 0])


def _uv_island_ids(num_verts, faces):
    """Calcula um ID de componente conexo por vértice a partir das arestas dos triângulos."""
    parent = np.arange(num_verts, dtype=np.int32)

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a

    def union(a, b):
        ra, rb = find(a), find(b)
        if ra != rb:
            if ra < rb:
                parent[rb] = ra
            else:
                parent[ra] = rb

    for a, b, c in faces.tolist():
        union(a, b)
        union(b, c)
    # Comprime todos os caminhos.
    for i in range(num_verts):
        r = i
        while parent[r] != r:
            r = parent[r]
        cur = i
        while cur != r:
            nxt = parent[cur]
            parent[cur] = r
            cur = nxt
    return parent.astype(np.int64)


def cluster_mesh(mesh, cell_size, joint_count=0):
    """Agrupa vértices espacialmente sem soldar ilhas de UV nem abrir fendas em costuras."""
    v = mesh.vertices
    if len(v) == 0 or len(mesh.faces) == 0:
        return mesh
    pos = v['position'].astype(np.float64)
    cell = np.floor(pos / cell_size).astype(np.int64)
    primary_joint = v['joint'][:, 0].astype(np.int64)
    islands = _uv_island_ids(len(v), mesh.faces)
    # Sub-balde fino (1/32) impede misturar ilhas próximas em texturas atlas (ex.: pele vs roupa).
    uv_bucket = np.floor(v['uv'].astype(np.float64) * 32.0).astype(np.int64)

    # Posição 3D média por célula espacial + junta dominante fecha costuras entre ilhas.
    seam_key = np.column_stack((cell, primary_joint))
    _, seam_inv, seam_counts = np.unique(seam_key, axis=0, return_inverse=True, return_counts=True)
    seam_pos = np.zeros((len(seam_counts), 3), dtype=np.float64)
    np.add.at(seam_pos, seam_inv, pos)
    seam_pos /= seam_counts[:, None]

    # Vértice de saída separado por ilha de UV e sub-balde de UV para não misturar ilhas.
    out_key = np.column_stack((cell, primary_joint, v['layer'].astype(np.int64), islands, uv_bucket))
    _, keep, inverse, group_counts = np.unique(out_key, axis=0, return_index=True, return_inverse=True, return_counts=True)
    num_out = len(keep)

    faces = inverse[mesh.faces]
    valid = (faces[:, 0] != faces[:, 1]) & (faces[:, 1] != faces[:, 2]) & (faces[:, 2] != faces[:, 0])
    if not np.any(valid):
        return mesh

    out_v = v[keep].copy()
    out_v['position'] = seam_pos[seam_inv[keep]].astype(np.float32)

    # Mantém a UV de um vértice real do grupo (evita puxar UV para fora da ilha no atlas).
    nrm_sum = np.zeros((num_out, 3), dtype=np.float64)
    ao_sum = np.zeros(num_out, dtype=np.float64)
    np.add.at(nrm_sum, inverse, v['normal'].astype(np.float64))
    np.add.at(ao_sum, inverse, v['ao'].astype(np.float64))
    out_v['normal'] = bake.unit_vectors(nrm_sum, (0.0, 1.0, 0.0)).astype(np.float32)
    out_v['ao'] = np.clip(ao_sum / group_counts, 0.0, 1.0).astype(np.float32)

    # Média e renormalização dos pesos de skin quando houver rig.
    if joint_count > 0:
        # Preserva pesos de cada grupo agregando até 4 influências por vértice de saída.
        # Apenas renormaliza se o grupo tiver mais de 1 vértice (otimização).
        multi = np.flatnonzero(group_counts > 1)
        if len(multi) > 0:
            # Mapeia cada vértice para o grupo; recalcula só os grupos mesclados.
            order = np.argsort(inverse, kind='stable')
            inv_sorted = inverse[order]
            starts = np.searchsorted(inv_sorted, multi, side='left')
            ends = np.searchsorted(inv_sorted, multi, side='right')
            joints_src = v['joint'].astype(np.int32)
            weights_src = v['weight'].astype(np.float64)
            new_j = np.zeros((len(multi), 4), dtype=np.float64)
            new_w = np.zeros((len(multi), 4), dtype=np.float64)
            for idx_m, (s, e) in enumerate(zip(starts, ends)):
                members = order[s:e]
                acc = {}
                for m in members:
                    for k in range(4):
                        wt = weights_src[m, k]
                        if wt > 0.0:
                            jt = int(joints_src[m, k])
                            acc[jt] = acc.get(jt, 0.0) + wt
                top = sorted(acc.items(), key=lambda kv: (-kv[1], kv[0]))[:4]
                for k, (jt, wt) in enumerate(top):
                    new_j[idx_m, k] = jt
                    new_w[idx_m, k] = wt
            qj, qw = quantize_weights_batch(new_j, new_w, joint_count)
            out_v['joint'][multi] = qj
            out_v['weight'][multi] = qw

    out_morph = np.zeros((num_out, 3, 2, 3), dtype='<f4')
    if np.any(mesh.morph != 0):
        morph_sum = np.zeros((num_out, 3, 2, 3), dtype=np.float64)
        np.add.at(morph_sum, inverse, mesh.morph.astype(np.float64))
        out_morph = (morph_sum / group_counts[:, None, None, None]).astype('<f4')
    return compact(Mesh(out_v, faces[valid], out_morph), faces[valid])


def decimate_cutout_by_area(mesh, fraction):
    """Reduz cartões de cabelo/barba no LOD1 selecionando os triângulos de maior área sem soldar UVs."""
    if len(mesh.faces) <= 32 or fraction >= 0.99:
        return mesh
    pos = mesh.vertices['position'].astype(np.float64)
    area = np.linalg.norm(face_vectors(pos[mesh.faces]), axis=1)
    keep_count = max(16, int(round(len(mesh.faces) * fraction)))
    if keep_count >= len(mesh.faces):
        return mesh
    selected = np.argpartition(-area, keep_count)[:keep_count]
    selected.sort()
    faces = mesh.faces[selected]
    return compact(Mesh(mesh.vertices, faces, np.zeros((len(mesh.vertices), 3, 2, 3), dtype='<f4')), faces)


def reduce_opaque_to_target(mesh, target_verts, joint_count=0, cells=(0.002, 0.003, 0.004, 0.0055, 0.007, 0.009, 0.012, 0.016, 0.022, 0.03, 0.04)):
    """Reduz malha opaca de corpo/roupa com cluster_mesh UV-safe até <= target_verts."""
    if len(mesh.vertices) <= target_verts:
        return mesh
    best = mesh
    for cell in cells:
        candidate = cluster_mesh(mesh, cell, joint_count)
        if len(candidate.vertices) <= target_verts and len(candidate.faces) > 0:
            return candidate
        if len(candidate.vertices) < len(best.vertices) and len(candidate.faces) > 0:
            best = candidate
    return best


def strip_morphs(mesh):
    return Mesh(mesh.vertices, mesh.faces, np.zeros((len(mesh.vertices), 3, 2, 3), dtype='<f4'))


def reduce_to_vertex_limit(mesh, max_verts, joint_count=0):
    """Garante <= max_verts mantendo atributos válidos e triângulos não degenerados."""
    if len(mesh.vertices) <= max_verts:
        return mesh
    best = reduce_opaque_to_target(mesh, max_verts, joint_count)
    if len(best.vertices) > max_verts:
        raise ValueError(f'não foi possível reduzir malha de {len(mesh.vertices)} para <= {max_verts} vértices')
    return best


def reduce_mesh(mesh, fraction, protected, atlas, joint_count=0):
    """Colapsa arestas pelo erro quádrico, mantendo um extremo e seus atributos."""
    v, f = mesh.vertices, mesh.faces
    if len(f) > 80000:
        target_v = max(128, int(len(v) * math.sqrt(fraction)))
        return reduce_opaque_to_target(mesh, target_v, joint_count, (0.003, 0.005, 0.0075, 0.01, 0.014, 0.02, 0.028, 0.04, 0.06))

    pos, uv = v['position'], v['uv']
    limit = int(len(f) * fraction)
    area = face_vectors(pos[f])
    planes = bake.unit_vectors(area)
    planes = np.column_stack((planes, -np.einsum('ij,ij->i', planes, pos[f[:, 0]])))
    error = planes[:, :, None] * planes[:, None, :]
    quadrics = np.zeros((len(v), 4, 4), dtype=np.float64)
    for corner in f.T:
        np.add.at(quadrics, corner, error)
    points = np.column_stack((pos, np.ones(len(pos))))
    morph = mesh.morph[:, :, 0].reshape(len(pos), -1)
    weights = np.zeros((len(v), joint_count), dtype=np.float32)
    if joint_count:
        np.add.at(weights, (np.arange(len(v))[:, None], v['joint']), v['weight'] / 255.)

    while len(f) > limit:
        edges = np.concatenate((f[:, (0, 1)], f[:, (1, 2)], f[:, (0, 2)]))
        edges, count = np.unique(np.sort(edges, axis=1), axis=0, return_counts=True)
        pinned = protected.copy()
        pinned[edges[count != 2].ravel()] = True
        u, w = edges[count == 2].T
        valid = ~(pinned[u] & pinned[w]) & (np.einsum('ij,ij->i', v['normal'][u], v['normal'][w]) > .65)
        if joint_count:
            valid &= np.abs(weights[u] - weights[w]).sum(axis=1) < .48
        u, w = u[valid], w[valid]
        if not len(u):
            break
        q = quadrics[u] + quadrics[w]
        a = np.maximum(0, np.einsum('ij,ijk,ik->i', points[u], q, points[u]))
        b = np.maximum(0, np.einsum('ij,ijk,ik->i', points[w], q, points[w]))
        use_u = pinned[u] | (~pinned[w] & (a <= b))
        keep, drop = np.where(use_u, u, w), np.where(use_u, w, u)
        cost = np.where(use_u, a, b)
        cost += .04 * ((pos[u] - pos[w]) ** 2).sum(axis=1)
        cost += (.12 if atlas else .013) ** 2 * ((uv[u] - uv[w]) ** 2).sum(axis=1)
        cost += .8 * ((morph[u] - morph[w]) ** 2).sum(axis=1)
        if joint_count:
            cost += .03 ** 2 * ((weights[u] - weights[w]) ** 2).sum(axis=1)

        rings = [set() for _ in v]
        for number, triangle in enumerate(f.tolist()):
            for vertex in triangle:
                rings[vertex].add(number)
        new_index = np.arange(len(v))
        blocked = np.zeros(len(v), dtype=bool)
        removed = 0
        for candidate in np.argsort(cost, kind='stable'):
            a_idx, b_idx = int(keep[candidate]), int(drop[candidate])
            if blocked[a_idx] or blocked[b_idx]:
                continue
            edge_faces = rings[a_idx] & rings[b_idx]
            if len(edge_faces) != 2:
                continue
            na = set(f[sorted(rings[a_idx])].ravel())
            nb = set(f[sorted(rings[b_idx])].ravel())
            if na & nb != set(f[sorted(edge_faces)].ravel()):
                continue
            old = f[sorted(rings[b_idx] - edge_faces)]
            new = np.where(old == b_idx, a_idx, old)
            surviving = np.concatenate((f[sorted(rings[a_idx] - edge_faces)], new))
            if len({tuple(sorted(tri)) for tri in surviving.tolist()}) != len(surviving):
                continue
            v0, v1 = face_vectors(pos[old]), face_vectors(pos[new])
            size0, size1 = np.linalg.norm(v0, axis=1), np.linalg.norm(v1, axis=1)
            if np.any(size1 < .07 * size0) or np.any(np.einsum('ij,ij->i', v0, v1) < .3 * size0 * size1):
                continue
            if atlas:
                t0, t1 = area2(uv[old]), area2(uv[new])
                if np.any((abs(t0) > 1e-10) & (t1 * np.sign(t0) < .05 * abs(t0))):
                    continue
            new_index[b_idx] = a_idx
            quadrics[a_idx] += quadrics[b_idx]
            blocked[list(na | nb)] = True
            removed += 2
            if len(f) - removed <= limit:
                break
        if not removed:
            break
        f = new_index[f]
        f = f[(f[:, 0] != f[:, 1]) & (f[:, 1] != f[:, 2]) & (f[:, 2] != f[:, 0])]
    return compact(mesh, f)


def _dilate_masked_rgb(rgb, valid_mask, iterations=4):
    """Propaga pixels válidos para áreas mascaradas (padding branco ou fundo transparente)."""
    out = rgb.copy()
    valid = valid_mask.copy()
    shifts = ((-1, 0), (1, 0), (0, -1), (0, 1), (-1, -1), (-1, 1), (1, -1), (1, 1))
    for _ in range(iterations):
        need = ~valid
        if not np.any(need):
            break
        acc = np.zeros_like(out, dtype=np.float32)
        cnt = np.zeros(valid.shape, dtype=np.float32)
        for dy, dx in shifts:
            src_rgb = np.roll(np.roll(out, dy, axis=0), dx, axis=1)
            src_val = np.roll(np.roll(valid, dy, axis=0), dx, axis=1)
            # Evita wrap nas bordas do tile.
            if dy > 0:
                src_val[:dy, :] = False
            elif dy < 0:
                src_val[dy:, :] = False
            if dx > 0:
                src_val[:, :dx] = False
            elif dx < 0:
                src_val[:, dx:] = False
            w = src_val.astype(np.float32)
            acc += src_rgb * w[..., None]
            cnt += w
        fill = need & (cnt > 0)
        if not np.any(fill):
            break
        out[fill] = acc[fill] / cnt[fill, None]
        valid[fill] = True
    return out, valid


def sanitize_tangent_normal(rgb_f32):
    """Remove padding branco (255,255,255) ou normais degeneradas antes do downscale."""
    white = np.all(rgb_f32 >= (250.0 / 255.0), axis=-1)
    vec = rgb_f32 * 2.0 - 1.0
    mag = np.linalg.norm(vec, axis=-1)
    valid = (~white) & (mag >= 0.5) & (mag <= 1.35)
    if np.all(valid) or not np.any(valid):
        return rgb_f32
    dilated, still_valid = _dilate_masked_rgb(rgb_f32, valid, iterations=4)
    dilated[~still_valid] = (0.5, 0.5, 1.0)
    return dilated


def _resize_rgb_f32(rgb_f32, size=(TILE, TILE)):
    if rgb_f32.shape[:2] == size:
        return rgb_f32
    img = Image.fromarray(bake.unorm8(rgb_f32), mode='RGB')
    img = img.resize(size, Image.Resampling.LANCZOS)
    return np.asarray(img, dtype=np.float32) / 255.0


NYQUIST_BAND_MAX = 0.08
NYQUIST_KNEE = 124


def _nyquist_band(rgb_f32):
    """Energia espectral em |k| >= NYQUIST_KNEE (alternância de ~1 px) nos canais tangentes."""
    n = rgb_f32.shape[0]
    near = np.abs(np.fft.fftfreq(n)) * n >= NYQUIST_KNEE
    mask = np.zeros((n, n), bool)
    mask[near, :] = True
    mask[:, near] = True
    spec = (np.abs(np.fft.fft2(rgb_f32[..., :2], axes=(0, 1))) ** 2).mean(axis=2)
    return float(spec[mask].sum()) / (n * n)


def _null_nyquist_band(rgb_f32):
    """Anula a banda de Nyquist com [1 2 1]/4 separável e padding em wrap.

    Trama de tecido com período múltiplo do fator de redução vira alternância de
    1 px no tile, que mips e anisotropia não representam: aparece como risco/moiré
    na roupa renderizada. Uma passada zera Nyquist e poupa o resto do espectro.
    """
    pad = np.concatenate((rgb_f32[:, -1:], rgb_f32, rgb_f32[:, :1]), axis=1)
    out = (pad[:, :-2] + 2.0 * pad[:, 1:-1] + pad[:, 2:]) * 0.25
    pad = np.concatenate((out[-1:, :], out, out[:1, :]), axis=0)
    out = (pad[:-2, :] + 2.0 * pad[1:-1, :] + pad[2:, :]) * 0.25
    return out.astype(np.float32)


def _resize_channel_box(channel_f32, size=(TILE, TILE)):
    if channel_f32.shape[:2] == size:
        return channel_f32
    img = Image.fromarray(np.clip(channel_f32, 0.0, 1.0), mode='F')
    img = img.resize(size, Image.Resampling.BOX)
    return np.clip(np.asarray(img, dtype=np.float32), 0.0, 1.0)


def _preserve_alpha_coverage(alpha_orig, alpha_small, cutoff):
    """Ajusta o ganho de alpha em 256x256 para preservar a fração >= cutoff da origem."""
    orig_cov = float(np.mean(alpha_orig >= cutoff))
    if orig_cov <= 0.001 or orig_cov >= 0.999:
        return alpha_small
    lo, hi = 0.5, 4.0
    best = alpha_small
    for _ in range(12):
        mid = 0.5 * (lo + hi)
        scaled = np.clip(alpha_small * mid, 0.0, 1.0)
        cov = float(np.mean(scaled >= cutoff))
        best = scaled
        if cov < orig_cov:
            lo = mid
        else:
            hi = mid
    return best


class MaterialBank:
    """Converte texturas HDRP ou cores sólidas em tiles RGBA8 256x256 deduplicados."""

    def __init__(self, deps):
        self.deps = deps
        self.tiles = []
        self.layer_info = []  # (cutoff_u8, shadow_cutoff_u8, roughness_u8, flags_u8)
        self.layer_names = []
        self.ao_maps = {}
        self.by_key = {}
        self.by_hash = {}

    def _load_rgb_f32(self, path):
        path = Path(path).resolve()
        self.deps.add(path)
        with Image.open(path) as img:
            img = img.convert('RGB')
            if img.size != (TILE, TILE):
                img = img.resize((TILE, TILE), Image.Resampling.LANCZOS)
            return np.asarray(img, dtype=np.float32) / 255.0

    def _load_rgb_raw_f32(self, path):
        path = Path(path).resolve()
        self.deps.add(path)
        with Image.open(path) as img:
            return np.asarray(img.convert('RGB'), dtype=np.float32) / 255.0

    def _load_rgba_raw_f32(self, path):
        path = Path(path).resolve()
        self.deps.add(path)
        with Image.open(path) as img:
            return np.asarray(img.convert('RGBA'), dtype=np.float32) / 255.0

    def _load_rgba_f32(self, path):
        path = Path(path).resolve()
        self.deps.add(path)
        with Image.open(path) as img:
            img = img.convert('RGBA')
            if img.size != (TILE, TILE):
                img = img.resize((TILE, TILE), Image.Resampling.LANCZOS)
            return np.asarray(img, dtype=np.float32) / 255.0

    def _load_ao(self, mask_path):
        key = str(Path(mask_path).resolve())
        if key not in self.ao_maps:
            path = Path(key)
            self.deps.add(path)
            with Image.open(path) as img:
                rgba = np.asarray(img.convert('RGBA'), dtype=np.float32) / 255.0
                self.ao_maps[key] = np.ascontiguousarray(rgba[..., 1], dtype=np.float32)
        return self.ao_maps[key]

    def _store_tile(self, color_tile, normal_tile, info, name, key=None):
        h = hashlib.blake2b(digest_size=16)
        h.update(color_tile.tobytes())
        h.update(normal_tile.tobytes())
        h.update(struct.pack('<4B', *info))
        digest = h.digest()
        if digest in self.by_hash:
            layer = self.by_hash[digest]
            if key is not None:
                self.by_key[key] = layer
            return layer
        if len(self.tiles) >= MAX_LAYERS:
            raise ValueError(f'limite de {MAX_LAYERS} camadas de textura excedido')
        layer = len(self.tiles)
        self.tiles.append((color_tile, normal_tile))
        self.layer_info.append(info)
        self.layer_names.append(name)
        self.by_hash[digest] = layer
        if key is not None:
            self.by_key[key] = layer
        return layer

    def register_textures(
        self,
        albedo_path='',
        normal_path='',
        mask_path='',
        base_color=(1.0, 1.0, 1.0, 1.0),
        normal_scale=1.0,
        metallic=0.0,
        smoothness=0.5,
        metallic_remap=(0.0, 1.0),
        smoothness_remap=(0.0, 1.0),
        cutoff=0.0,
        shadow_cutoff=0.0,
        metallic_override=None,
        name='',
    ):
        key = (
            'tex',
            str(Path(albedo_path).resolve()) if albedo_path else '',
            str(Path(normal_path).resolve()) if normal_path else '',
            str(Path(mask_path).resolve()) if mask_path else '',
            tuple(round(float(c), 4) for c in base_color),
            round(float(normal_scale), 4),
            round(float(metallic), 4),
            round(float(smoothness), 4),
            tuple(round(float(x), 4) for x in metallic_remap),
            tuple(round(float(x), 4) for x in smoothness_remap),
            round(float(cutoff), 4),
            round(float(shadow_cutoff), 4),
            None if metallic_override is None else round(float(metallic_override), 4),
        )
        if key in self.by_key:
            return self.by_key[key], (self._load_ao(mask_path) if mask_path else None)

        color_tile = np.empty((TILE, TILE, 4), dtype=np.uint8)
        normal_tile = np.empty((TILE, TILE, 4), dtype=np.uint8)
        tint = np.asarray(base_color[:3], dtype=np.float32)
        is_cutout = float(cutoff) > 0.0

        ao_image = None
        if mask_path:
            mask = self._load_rgba_f32(mask_path)
            s_min, s_max = float(smoothness_remap[0]), float(smoothness_remap[1])
            smooth = s_min + (s_max - s_min) * mask[..., 3]
            rough_map = np.clip(1.0 - smooth, 0.0, 1.0)
            if metallic_override is not None:
                metal_map = np.full((TILE, TILE), float(metallic_override), dtype=np.float32)
            else:
                m_min, m_max = float(metallic_remap[0]), float(metallic_remap[1])
                metal_map = np.clip(m_min + (m_max - m_min) * mask[..., 0], 0.0, 1.0)
            rough_const = float(rough_map.mean())
            ao_image = self._load_ao(mask_path)
        else:
            rough_const = float(np.clip(1.0 - float(smoothness), 0.0, 1.0))
            rough_map = np.full((TILE, TILE), rough_const, dtype=np.float32)
            m_val = float(metallic_override if metallic_override is not None else metallic)
            metal_map = np.full((TILE, TILE), np.clip(m_val, 0.0, 1.0), dtype=np.float32)

        if albedo_path:
            if is_cutout:
                rgba_raw = self._load_rgba_raw_f32(albedo_path)
                alpha_raw = rgba_raw[..., 3]
                # Dilatação de RGB de pixels opacos para evitar halos escuros nos fios.
                rgb_dilated, _ = _dilate_masked_rgb(rgba_raw[..., :3], alpha_raw > 0.1, iterations=6)
                srgb = _resize_rgb_f32(rgb_dilated, (TILE, TILE))
                alpha_small = _resize_channel_box(alpha_raw, (TILE, TILE))
                alpha_small = _preserve_alpha_coverage(alpha_raw, alpha_small, float(cutoff))
                if not np.allclose(tint, 1.0, atol=1e-4):
                    lin = bake.srgb_to_linear(srgb) * bake.srgb_to_linear(tint)
                    color_tile[..., :3] = bake.unorm8(bake.linear_to_srgb(lin))
                else:
                    color_tile[..., :3] = bake.unorm8(srgb)
                color_tile[..., 3] = bake.unorm8(alpha_small)
            else:
                srgb = self._load_rgb_f32(albedo_path)
                if not np.allclose(tint, 1.0, atol=1e-4):
                    lin = bake.srgb_to_linear(srgb) * bake.srgb_to_linear(tint)
                    color_tile[..., :3] = bake.unorm8(bake.linear_to_srgb(lin))
                else:
                    color_tile[..., :3] = bake.unorm8(srgb)
                color_tile[..., 3] = bake.unorm8(rough_map)
        else:
            color_tile[..., :3] = bake.unorm8(tint)
            color_tile[..., 3] = bake.unorm8(np.float32(1.0 if is_cutout else rough_const))

        normal_tile[..., 3] = bake.unorm8(metal_map)
        if normal_path:
            n_raw = self._load_rgb_raw_f32(normal_path)
            n_clean = sanitize_tangent_normal(n_raw)
            n_rgb = _resize_rgb_f32(n_clean, (TILE, TILE))
            if _nyquist_band(n_rgb) > NYQUIST_BAND_MAX:
                n_rgb = _null_nyquist_band(n_rgb)
            vec = n_rgb * 2.0 - 1.0
            vec[..., :2] *= float(normal_scale)
            vec[..., 2] = np.maximum(vec[..., 2], 1e-4)
            vec = bake.unit_vectors(vec, (0.0, 0.0, 1.0))
            normal_tile[..., :3] = bake.unorm8(vec * 0.5 + 0.5)
        else:
            normal_tile[..., :3] = (128, 128, 255)

        cutoff_u8 = max(1, int(round(np.clip(cutoff, 0.0, 1.0) * 255.0))) if is_cutout else 0
        shadow_u8 = (max(1, int(round(np.clip(shadow_cutoff, 0.0, 1.0) * 255.0)))
                     if (is_cutout and float(shadow_cutoff) > 0.0) else 0)
        rough_u8 = int(round(np.clip(rough_const, 0.0, 1.0) * 255.0))
        info = (cutoff_u8, shadow_u8, rough_u8, 0)
        label = name or (Path(albedo_path).stem if albedo_path else 'solid_tex')
        layer = self._store_tile(color_tile, normal_tile, info, label, key=key)
        return layer, ao_image

    def register_solid(self, rgb_linear, roughness, metalness, name='solid'):
        key = ('solid', tuple(round(float(c), 4) for c in rgb_linear), round(float(roughness), 4),
               round(float(metalness), 4))
        if key in self.by_key:
            return self.by_key[key], None
        color_tile = np.empty((TILE, TILE, 4), dtype=np.uint8)
        normal_tile = np.empty((TILE, TILE, 4), dtype=np.uint8)
        srgb = bake.linear_to_srgb(np.asarray(rgb_linear, dtype=np.float32))
        color_tile[..., :3] = bake.unorm8(srgb)
        color_tile[..., 3] = bake.unorm8(np.float32(roughness))
        normal_tile[..., :3] = (128, 128, 255)
        normal_tile[..., 3] = bake.unorm8(np.float32(metalness))
        rough_u8 = int(round(np.clip(roughness, 0.0, 1.0) * 255.0))
        layer = self._store_tile(color_tile, normal_tile, (0, 0, rough_u8, 0), name, key=key)
        return layer, None

    def register_embedded_gltf(self, glb, mat_idx, name=''):
        """Fallback PBR a partir de materiais e texturas embutidas no próprio GLB."""
        materials = glb.data.get('materials') or ()
        mat = materials[mat_idx] if mat_idx is not None and 0 <= mat_idx < len(materials) else {}
        pbr = mat.get('pbrMetallicRoughness') or {}
        base_color = tuple(float(c) for c in pbr.get('baseColorFactor', (1.0, 1.0, 1.0, 1.0)))
        metallic = float(pbr.get('metallicFactor', 1.0))
        roughness = float(pbr.get('roughnessFactor', 1.0))
        alpha_mode = mat.get('alphaMode', 'OPAQUE')
        cutoff = float(mat.get('alphaCutoff', 0.5)) if alpha_mode == 'MASK' else 0.0
        shadow_cutoff = cutoff if cutoff > 0.0 else 0.0
        normal_scale = float((mat.get('normalTexture') or {}).get('scale', 1.0))
        key = ('gltf_embedded', str(glb.path), mat_idx)
        if key in self.by_key:
            return self.by_key[key], None

        def read_image(tex_info, mode='RGB'):
            if not tex_info:
                return None
            tex_idx = tex_info.get('index')
            textures = glb.data.get('textures') or ()
            if tex_idx is None or not (0 <= tex_idx < len(textures)):
                return None
            img_idx = textures[tex_idx].get('source')
            images = glb.data.get('images') or ()
            if img_idx is None or not (0 <= img_idx < len(images)):
                return None
            img_spec = images[img_idx]
            if 'bufferView' not in img_spec:
                return None
            raw = bytes(glb.buffer_view(img_spec['bufferView']))
            with Image.open(io.BytesIO(raw)) as img:
                return np.asarray(img.convert(mode), dtype=np.float32) / 255.0

        tint = np.asarray(base_color[:3], dtype=np.float32)
        color_tile = np.empty((TILE, TILE, 4), dtype=np.uint8)
        normal_tile = np.empty((TILE, TILE, 4), dtype=np.uint8)
        is_cutout = cutoff > 0.0

        mr_img = read_image(pbr.get('metallicRoughnessTexture'), 'RGB')
        if mr_img is not None:
            mr_small = _resize_rgb_f32(mr_img, (TILE, TILE))
            rough_map = np.clip(mr_small[..., 1] * roughness, 0.0, 1.0)
            metal_map = np.clip(mr_small[..., 2] * metallic, 0.0, 1.0)
            rough_const = float(rough_map.mean())
        else:
            rough_const = float(np.clip(roughness, 0.0, 1.0))
            rough_map = np.full((TILE, TILE), rough_const, dtype=np.float32)
            metal_map = np.full((TILE, TILE), np.clip(metallic, 0.0, 1.0), dtype=np.float32)

        base_img = read_image(pbr.get('baseColorTexture'), 'RGBA' if is_cutout else 'RGB')
        if base_img is not None:
            if is_cutout:
                alpha_raw = base_img[..., 3] * float(base_color[3])
                rgb_dilated, _ = _dilate_masked_rgb(base_img[..., :3], alpha_raw > 0.1, iterations=6)
                srgb = _resize_rgb_f32(rgb_dilated, (TILE, TILE))
                alpha_small = _preserve_alpha_coverage(alpha_raw, _resize_channel_box(alpha_raw, (TILE, TILE)), cutoff)
                lin = bake.srgb_to_linear(srgb) * bake.srgb_to_linear(tint)
                color_tile[..., :3] = bake.unorm8(bake.linear_to_srgb(lin))
                color_tile[..., 3] = bake.unorm8(alpha_small)
            else:
                srgb = _resize_rgb_f32(base_img, (TILE, TILE))
                lin = bake.srgb_to_linear(srgb) * bake.srgb_to_linear(tint)
                color_tile[..., :3] = bake.unorm8(bake.linear_to_srgb(lin))
                color_tile[..., 3] = bake.unorm8(rough_map)
        else:
            color_tile[..., :3] = bake.unorm8(tint)
            color_tile[..., 3] = bake.unorm8(np.float32(base_color[3] if is_cutout else rough_const))

        nrm_img = read_image(mat.get('normalTexture'), 'RGB')
        if nrm_img is not None:
            n_rgb = _resize_rgb_f32(sanitize_tangent_normal(nrm_img), (TILE, TILE))
            vec = n_rgb * 2.0 - 1.0
            vec[..., :2] *= normal_scale
            vec[..., 2] = np.maximum(vec[..., 2], 1e-4)
            vec = bake.unit_vectors(vec, (0.0, 0.0, 1.0))
            normal_tile[..., :3] = bake.unorm8(vec * 0.5 + 0.5)
        else:
            normal_tile[..., :3] = (128, 128, 255)
        normal_tile[..., 3] = bake.unorm8(metal_map)

        cutoff_u8 = max(1, int(round(np.clip(cutoff, 0.0, 1.0) * 255.0))) if is_cutout else 0
        shadow_u8 = max(1, int(round(np.clip(shadow_cutoff, 0.0, 1.0) * 255.0))) if shadow_cutoff > 0.0 else 0
        rough_u8 = int(round(np.clip(rough_const, 0.0, 1.0) * 255.0))
        layer = self._store_tile(color_tile, normal_tile, (cutoff_u8, shadow_u8, rough_u8, 0),
                                 name or mat.get('name', 'gltf_mat'), key=key)
        return layer, None

    def register_raw(self, color_tile, normal_tile, key, name='raw'):
        if key in self.by_key:
            return self.by_key[key]
        rough_u8 = int(color_tile[..., 3].mean())
        return self._store_tile(color_tile, normal_tile, (0, 0, rough_u8, 0), name, key=key)


def hierarchy(glb):
    result = {}
    nodes = glb.data['nodes']

    def visit(index, parent, world):
        world = world @ bake.node_transform(nodes[index])
        result[index] = parent, world
        for child in nodes[index].get('children', ()):
            visit(child, index, world)

    for root in glb.data['scenes'][glb.data.get('scene', 0)]['nodes']:
        visit(root, -1, np.eye(4, dtype=np.float64))
    return result


def build_character_guid_map(unity_assets):
    """Indexa GUID -> Path em unity/Assets/Characters para resolver materiais .mat."""
    guid_map = {}
    root = unity_assets / 'Characters'
    pat = re.compile(r'^guid:\s*([0-9a-f]{32})\s*$', re.MULTILINE)
    if root.exists():
        for meta in root.rglob('*.meta'):
            m = pat.search(meta.read_text(encoding='utf-8', errors='replace'))
            if m:
                asset = meta.with_suffix('')
                if asset.is_file():
                    guid_map[m.group(1)] = asset.resolve()
    return guid_map


def parse_mat_file(mat_path, guid_map, deps):
    """Lê propriedades HDRP/Lit e HDRP/Hair diretamente de um arquivo .mat da Unity."""
    mat_path = Path(mat_path).resolve()
    deps.add(mat_path)
    text = mat_path.read_text(encoding='utf-8', errors='replace')

    def tex_path(prop):
        m = re.search(rf'- {re.escape(prop)}:\s*\n\s+m_Texture:\s*\{{[^}}]*guid:\s*([0-9a-f]{{32}})', text)
        if not m:
            return ''
        found = guid_map.get(m.group(1))
        if found is None:
            return ''
        deps.add(found)
        return str(found)

    def scalar(prop, default):
        m = re.search(rf'- {re.escape(prop)}:\s*([-+0-9.eE]+)', text)
        return float(m.group(1)) if m else float(default)

    def color(prop, default):
        m = re.search(rf'- {re.escape(prop)}:\s*\{{r:\s*([-+0-9.eE]+),\s*g:\s*([-+0-9.eE]+),\s*b:\s*([-+0-9.eE]+),\s*a:\s*([-+0-9.eE]+)\}}', text)
        if not m:
            return default
        return tuple(float(m.group(i)) for i in range(1, 5))

    cut_enable = scalar('_AlphaCutoffEnable', 0.0) > 0.5
    is_hair_shader = '_AlphaClipThreshold' in text
    if cut_enable:
        if is_hair_shader:
            cutoff = scalar('_AlphaClipThreshold', 0.48)
            shadow_cutoff = scalar('_AlphaThresholdShadow', cutoff)
        else:
            cutoff = scalar('_AlphaCutoff', 0.5)
            shadow_cutoff = 0.0 if 'eyelash' in mat_path.stem.lower() else cutoff
    else:
        cutoff = 0.0
        shadow_cutoff = 0.0
    smoothness = scalar('_SmoothnessMax', scalar('_Smoothness', 0.5)) if is_hair_shader else scalar('_Smoothness', 0.5)
    return {
        'albedo_path': tex_path('_BaseColorMap'),
        'normal_path': tex_path('_NormalMap'),
        'mask_path': tex_path('_MaskMap'),
        'base_color': color('_BaseColor', (1.0, 1.0, 1.0, 1.0)),
        'normal_scale': scalar('_NormalScale', 1.0),
        'metallic': scalar('_Metallic', 0.0),
        'smoothness': smoothness,
        'metallic_remap': (scalar('_MetallicRemapMin', 0.0), scalar('_MetallicRemapMax', 1.0)),
        'smoothness_remap': (scalar('_SmoothnessRemapMin', 0.0), scalar('_SmoothnessRemapMax', 1.0)),
        'cutoff': cutoff,
        'shadow_cutoff': shadow_cutoff,
    }


def _find_char_dir(chars_dir, hint):
    if not hint or not chars_dir.is_dir():
        return None
    direct = chars_dir / hint
    if direct.is_dir():
        return direct
    low = hint.lower()
    for child in sorted(chars_dir.iterdir()):
        if child.is_dir() and child.name.lower() == low:
            return child
    return None


def _find_shared_mat(chars_dir, filename):
    if not chars_dir.is_dir():
        return None
    matches = sorted(chars_dir.rglob(filename))
    return matches[0] if matches else None


def resolve_character_material(char_id, glb, mat_idx, mat_name, source_dir, unity_assets, guid_map,
                               bank, deps, *, materials_hint='', file_stem=''):
    """Resolve material de um personagem sem nomes fixos, com fallback PBR embutido no GLB."""
    prefix, sep, part = mat_name.partition('_')
    if not sep:
        prefix, part = '', mat_name
    chars_dir = unity_assets / 'Characters'
    res_dir = (_find_char_dir(chars_dir, materials_hint)
               or _find_char_dir(chars_dir, file_stem)
               or _find_char_dir(chars_dir, char_id)
               or _find_char_dir(chars_dir, prefix))

    def from_mat(mat_file, part_kind, albedo_override='', metallic_override=None):
        spec = parse_mat_file(mat_file, guid_map, deps)
        if albedo_override:
            spec['albedo_path'] = str(albedo_override)
        layer, ao = bank.register_textures(
            albedo_path=spec['albedo_path'],
            normal_path=spec['normal_path'],
            mask_path=spec['mask_path'],
            base_color=spec['base_color'],
            normal_scale=spec['normal_scale'],
            metallic=spec['metallic'],
            smoothness=spec['smoothness'],
            metallic_remap=spec['metallic_remap'],
            smoothness_remap=spec['smoothness_remap'],
            cutoff=spec['cutoff'],
            shadow_cutoff=spec['shadow_cutoff'],
            metallic_override=metallic_override,
            name=mat_name,
        )
        return layer, ao, part_kind

    if res_dir is not None:
        if part.startswith('Iris') and (res_dir / 'Eyes.mat').is_file():
            return from_mat(res_dir / 'Eyes.mat', 'protected')
        if part == 'Lashes' and (res_dir / 'Eyelashes.mat').is_file():
            return from_mat(res_dir / 'Eyelashes.mat', 'cutout_lashes')
        if part.startswith('Strands'):
            bun_mat = _find_shared_mat(res_dir, 'Bun.mat') or _find_shared_mat(chars_dir, 'Bun.mat')
            if bun_mat is not None:
                return from_mat(bun_mat, 'cutout_hair')
        if part.endswith('_Hair'):
            own_bun = _find_shared_mat(res_dir, 'Bun.mat')
            if own_bun is not None:
                return from_mat(own_bun, 'cutout_hair')
            if (res_dir / 'Hair.mat').is_file():
                return from_mat(res_dir / 'Hair.mat', 'cutout_hair')
        if part.endswith('_Face'):
            base = source_dir / f'{mat_name}_base.png'
            if base.is_file() and (res_dir / 'Skin.mat').is_file():
                return from_mat(res_dir / 'Skin.mat', 'protected', albedo_override=base, metallic_override=0.0)
    if part in SOLID_FINISHES:
        rgb, rough, metal = SOLID_FINISHES[part]
        layer, ao = bank.register_solid(rgb, rough, metal, name=mat_name)
        return layer, ao, 'opaque_body'

    base = source_dir / f'{mat_name}_base.png'
    normal = source_dir / f'{mat_name}_normal.png'
    mask = source_dir / f'{mat_name}_mask.png'
    if base.is_file():
        metallic_override = 0.0 if part in NON_METALLIC_GARMENTS else None
        layer, ao = bank.register_textures(
            albedo_path=base,
            normal_path=normal if normal.is_file() else '',
            mask_path=mask if mask.is_file() else '',
            metallic_override=metallic_override,
            smoothness=0.28,
            name=mat_name,
        )
        return layer, ao, 'opaque_body'

    layer, ao = bank.register_embedded_gltf(glb, mat_idx, name=mat_name)
    mat_spec = (glb.data.get('materials') or ())[mat_idx] if mat_idx is not None else {}
    kind = 'cutout_hair' if mat_spec.get('alphaMode') == 'MASK' else 'opaque_body'
    return layer, ao, kind


def compute_soles(vertices, legs, bind):
    floor = float(vertices['position'][:, 1].min())
    soles = []
    for _, _, foot in legs:
        select = (vertices['joint'][:, 0] == foot) & (vertices['position'][:, 1] < floor + 0.04)
        shoe = vertices['position'][select]
        if len(shoe) < 2:
            select = vertices['joint'][:, 0] == foot
            shoe = vertices['position'][select]
        if len(shoe) < 2:
            raise ValueError(f'sola sem influência do pé {foot}')
        mid = 0.5 * (shoe[:, 2].min() + shoe[:, 2].max())
        heel, toe = shoe[shoe[:, 2] < mid], shoe[shoe[:, 2] >= mid]
        if len(heel) == 0 or len(toe) == 0:
            points = np.asarray([shoe[np.argmin(shoe[:, 1])], shoe[np.argmax(shoe[:, 2])]])
        else:
            points = np.asarray([half[np.argmin(half[:, 1])] for half in (heel, toe)])
        soles.append(points @ bind[foot, :3, :3].T + bind[foot, :3, 3])
    return floor, soles


def _has_all_resident_clips(directory, prefix):
    return bool(prefix) and all((directory / f'{prefix}_{clip}.anim').is_file()
                                for clip in actor_motion.RESIDENT_CLIPS)


def discover_animation_prefix(directory, candidates):
    """Descobre um prefixo .anim com o conjunto completo de clipes de personagem."""
    for prefix in candidates:
        if _has_all_resident_clips(directory, prefix):
            return prefix
    first_clip = actor_motion.RESIDENT_CLIPS[0]
    suffix = f'_{first_clip}.anim'
    if directory.is_dir():
        for path in sorted(directory.glob(f'*{suffix}')):
            prefix = path.name[:-len(suffix)]
            if _has_all_resident_clips(directory, prefix):
                return prefix
    return ''


def sample_resident_clips(char_id, glb_path, anim_prefix, generated_dir, motion_bin,
                          joint_names, parents, rest_unscaled, legs, rig_scale, rig_trans,
                          rescale_clips, deps):
    """Amostra clipes do personagem e converte traduções para o espaço rígido em metros."""
    directory = Path(generated_dir).resolve()
    if not anim_prefix or not _has_all_resident_clips(directory, anim_prefix):
        raise ValueError(
            f"Modelo incompatível para '{char_id}' ({glb_path}): não foram encontrados "
            f"todos os clipes de animação obrigatórios em {directory}."
        )
    deps.update((directory / f'{anim_prefix}_{clip}.anim').resolve() for clip in actor_motion.RESIDENT_CLIPS)

    if rescale_clips and 0.2 < rig_scale < 5.0:
        raw_clips = actor_motion.clips(anim_prefix, directory, motion_bin, joint_names, parents, rest_unscaled, legs)
        out = []
        for idx, (duration, stride, frames, contact, loop) in enumerate(raw_clips):
            scaled = frames.copy()
            scaled[:, :, :3] *= rig_scale
            for j, p in enumerate(parents):
                if p == -1:
                    scaled[:, j, :3] += rig_trans
            if idx == 1:
                stride, contact = actor_motion._contact_and_stride(
                    scaled, parents, legs, duration, f'{anim_prefix}_walk.anim')
            out.append((duration, stride, np.ascontiguousarray(scaled, dtype='<f4'), contact, loop))
        return out

    # Personagens em centímetros ou fora da lista interna de actor_motion.clips.
    names, parent_list, rest_array, joint_index = actor_motion._prepare_rig(joint_names, parents, rest_unscaled)
    out = []
    for clip_name in actor_motion.RESIDENT_CLIPS:
        anim_path = directory / f'{anim_prefix}_{clip_name}.anim'
        animation = actor_motion._parse_animation(anim_path, names, parent_list, joint_index)
        duration = animation.duration
        rate = max(actor_motion._OUTPUT_RATE, animation.rate)
        count = max(2, int(round(duration * rate)) + 1)
        timeline = np.linspace(animation.start, animation.stop, count)
        frames = actor_motion._base_frames(rest_array, count)
        actor_motion._apply_animation(frames, animation, timeline, str(anim_path))
        frames = actor_motion._finish_frames(frames, parent_list, str(anim_path))
        frames = frames.copy()
        frames[:, :, :3] *= rig_scale
        for j, p in enumerate(parent_list):
            if p == -1:
                frames[:, j, :3] += rig_trans
        stride = 0.0
        contact = None
        if clip_name == 'walk':
            stride, contact = actor_motion._contact_and_stride(
                frames, parent_list, legs, duration, str(anim_path))
        out.append((float(duration), float(stride), np.ascontiguousarray(frames, dtype='<f4'),
                    contact, bool(animation.loop)))
    return out


def extract_gltf_morphs(glb, mesh_spec, prim, vertex_count):
    """Combina morph targets glTF (extras.targetNames) nos 3 canais VACT (talk, blink, wound)."""
    deltas = np.zeros((vertex_count, 3, 2, 3), dtype='<f4')
    target_names = mesh_spec.get('extras', {}).get('targetNames')
    targets = prim.get('targets')
    if not target_names or not targets:
        return deltas
    by_name = dict(zip(target_names, targets, strict=True))
    for ch, names in enumerate(MORPH_CHANNELS):
        for tname in names:
            tg = by_name.get(tname)
            if tg is None:
                continue
            if 'POSITION' in tg:
                deltas[:, ch, 0] += glb.accessor(tg['POSITION']).astype('<f4')
            if 'NORMAL' in tg:
                deltas[:, ch, 1] += glb.accessor(tg['NORMAL']).astype('<f4')
    return deltas


def build_character_lods(parts_by_kind, joint_count, lod0_body_target=130000, lod1_body_target=3500,
                         lod1_hair_fraction=0.15):
    """Constrói LOD0 e LOD1 preservando rosto/cabelo/corpos limpos no LOD0 e enxugando o LOD1."""
    lod0_parts = []
    lod1_parts = []
    for label, kind, mesh in parts_by_kind:
        if kind == 'opaque_body':
            if len(mesh.vertices) > lod0_body_target:
                before_v, before_t = len(mesh.vertices), len(mesh.faces)
                m0 = reduce_opaque_to_target(mesh, lod0_body_target, joint_count)
                print(f'  {label}: LOD0 corpo reduzido {before_v}v/{before_t}t -> {len(m0.vertices)}v/{len(m0.faces)}t')
            else:
                m0 = mesh
            lod0_parts.append(m0)
            m1 = reduce_opaque_to_target(
                m0, min(lod1_body_target, max(500, int(len(m0.vertices) * 0.18))), joint_count,
                (0.008, 0.012, 0.018, 0.026, 0.036, 0.048, 0.064, 0.085),
            )
            lod1_parts.append(strip_morphs(m1))
        elif kind == 'protected':
            lod0_parts.append(mesh)
            if len(mesh.vertices) > 5000:
                m1 = reduce_opaque_to_target(
                    strip_morphs(mesh), 2200, joint_count,
                    (0.008, 0.012, 0.017, 0.024, 0.034),
                )
                lod1_parts.append(m1)
            else:
                lod1_parts.append(strip_morphs(mesh))
        elif kind == 'cutout_hair':
            lod0_parts.append(mesh)
            lod1_parts.append(decimate_cutout_by_area(mesh, lod1_hair_fraction))
        elif kind == 'cutout_lashes':
            lod0_parts.append(mesh)
            # Cílios omitidos no LOD1 (distância >= 6.5 m).
        else:
            lod0_parts.append(mesh)
            lod1_parts.append(strip_morphs(mesh))

    near = weld_exact(join_meshes(lod0_parts))
    if len(near.vertices) > MAX_LOD_VERTS or near.faces.size > MAX_LOD_INDICES:
        raise ValueError(f'LOD0 excedeu limite: v={len(near.vertices)} i={near.faces.size}')
    far = weld_exact(join_meshes(lod1_parts))
    if len(far.vertices) > len(near.vertices) or len(far.faces) > len(near.faces):
        far = strip_morphs(near)
    return near, far


def compute_default_dimensions(vertices, floor):
    pos = vertices['position']
    height = float(max(0.2, float(pos[:, 1].max()) - float(floor)))
    radii = np.hypot(pos[:, 0], pos[:, 2])
    radius = float(np.clip(np.percentile(radii, 95) if len(radii) else 0.25, 0.10, 1.50))
    return height, radius


def _resolve_model_path(raw_file, source_dir, catalog_dir):
    path = Path(raw_file)
    if path.is_absolute():
        return path.resolve()
    if '/' not in raw_file and '\\' not in raw_file:
        return (source_dir / raw_file).resolve()
    for base in (REPO_ROOT, catalog_dir, source_dir):
        candidate = (base / path).resolve()
        if candidate.is_file():
            return candidate
    return (REPO_ROOT / path).resolve()


def _validate_catalog_entry(entry, where, source_dir, catalog_dir, seen_ids, *, require_kind=False):
    if not isinstance(entry, dict):
        raise ValueError(f'{where}: entrada inválida no catálogo de personagens (esperado objeto JSON).')
    char_id = entry.get('id')
    if (not isinstance(char_id, str) or not char_id.strip() or '/' in char_id or
            any(ch.isspace() for ch in char_id)):
        raise ValueError(f"{where}: identificador de personagem inválido: {char_id!r} "
                         f"(não pode ser vazio nem conter '/' ou espaços).")
    if char_id in seen_ids:
        raise ValueError(f"{where}: identificador de personagem duplicado: '{char_id}'.")
    seen_ids.add(char_id)
    name = entry.get('name')
    if not isinstance(name, str) or not name.strip():
        raise ValueError(f"Personagem '{char_id}': nome inválido no catálogo.")
    raw_file = entry.get('file')
    if not isinstance(raw_file, str) or not raw_file.strip():
        raise ValueError(f"Personagem '{char_id}': caminho de arquivo ausente no catálogo.")
    glb_path = _resolve_model_path(raw_file, source_dir, catalog_dir)
    if not glb_path.is_file():
        raise ValueError(f"Personagem '{char_id}': arquivo de modelo não encontrado: {glb_path}")
    kind = KIND_CHARACTER
    if require_kind:
        raw_kind = entry.get('kind')
        if raw_kind not in EXTRA_KINDS:
            raise ValueError(f"Modelo extra '{char_id}': campo 'kind' inválido ({raw_kind!r}; "
                             f"use 'creature' ou 'player').")
        kind = EXTRA_KINDS[raw_kind]
    height = entry.get('height')
    if height is not None and (type(height) not in (int, float) or not math.isfinite(height) or height <= 0):
        raise ValueError(f"Personagem '{char_id}': altura padrão inválida ({height!r}).")
    radius = entry.get('radius')
    if radius is not None and (type(radius) not in (int, float) or not math.isfinite(radius) or radius <= 0):
        raise ValueError(f"Personagem '{char_id}': raio padrão inválido ({radius!r}).")
    materials_hint = entry.get('materials', '')
    if not isinstance(materials_hint, str):
        raise ValueError(f"Personagem '{char_id}': campo opcional 'materials' deve ser texto.")
    animations_hint = entry.get('animations', '')
    if not isinstance(animations_hint, str):
        raise ValueError(f"Personagem '{char_id}': campo opcional 'animations' deve ser texto.")
    core_material = entry.get('core_material', '')
    if not isinstance(core_material, str):
        raise ValueError(f"Personagem '{char_id}': campo opcional 'core_material' deve ser texto.")
    rescale_clips = entry.get('rescale_clips', False)
    if not isinstance(rescale_clips, bool):
        raise ValueError(f"Personagem '{char_id}': campo opcional 'rescale_clips' deve ser booleano.")
    return {
        'id': char_id,
        'name': name.strip(),
        'file': glb_path,
        'kind': kind,
        'materials': materials_hint.strip(),
        'animations': animations_hint.strip(),
        'core_material': core_material.strip(),
        'rescale_clips': rescale_clips,
        'height': float(height) if height is not None else None,
        'radius': float(radius) if radius is not None else None,
    }


def load_catalog(catalog_path, source_dir):
    catalog_path = Path(catalog_path).resolve()
    if not catalog_path.is_file():
        raise ValueError(f'Catálogo de personagens não encontrado: {catalog_path}')
    try:
        data = json.loads(catalog_path.read_text(encoding='utf-8'))
    except json.JSONDecodeError as error:
        raise ValueError(f'Catálogo de personagens inválido ({catalog_path}): {error}') from error
    if not isinstance(data, dict):
        raise ValueError(f'Catálogo de personagens inválido ({catalog_path}): esperado objeto JSON.')
    raw_chars = data.get('characters')
    if not isinstance(raw_chars, list) or not raw_chars:
        raise ValueError(f'Catálogo de personagens ({catalog_path}): lista "characters" ausente ou vazia.')
    raw_extras = data.get('extras', [])
    if not isinstance(raw_extras, list):
        raise ValueError(f'Catálogo de personagens ({catalog_path}): campo "extras" deve ser uma lista.')
    seen_ids = set()
    characters = [
        _validate_catalog_entry(item, f'characters[{i}]', source_dir, catalog_path.parent, seen_ids)
        for i, item in enumerate(raw_chars)
    ]
    extras = [
        _validate_catalog_entry(item, f'extras[{i}]', source_dir, catalog_path.parent, seen_ids, require_kind=True)
        for i, item in enumerate(raw_extras)
    ]
    return catalog_path, characters, extras


def resident(entry, source_dir, unity_assets, guid_map, generated_dir, motion_bin, bank, deps):
    char_id = entry['id']
    char_name = entry['name']
    glb_path = entry['file']
    deps.add(glb_path.resolve())
    glb = SourceGlb(glb_path)
    nodes, tree = glb.data.get('nodes', ()), hierarchy(glb)
    skins = glb.data.get('skins') or ()
    skin_nodes = [idx for idx in tree if 'skin' in nodes[idx]]
    if not skins or not skin_nodes:
        raise ValueError(
            f"Modelo incompatível para '{char_id}' ({glb_path}): o modelo não possui esqueleto (skin)."
        )
    skin_idx = nodes[skin_nodes[0]]['skin']
    if not isinstance(skin_idx, int) or not (0 <= skin_idx < len(skins)):
        raise ValueError(
            f"Modelo incompatível para '{char_id}' ({glb_path}): referência de esqueleto (skin) inválida."
        )
    skin = skins[skin_idx]
    source = skin.get('joints') or []
    if not source:
        raise ValueError(
            f"Modelo incompatível para '{char_id}' ({glb_path}): o esqueleto (skin) não lista ossos."
        )
    if 'inverseBindMatrices' not in skin:
        raise ValueError(
            f"Modelo incompatível para '{char_id}' ({glb_path}): matrizes de vinculação inversa "
            f"(inverseBindMatrices) ausentes ou incompatíveis com o número de ossos."
        )
    binds_raw = glb.inverse_binds(skin).astype(np.float64)
    if len(binds_raw) != len(source):
        raise ValueError(
            f"Modelo incompatível para '{char_id}' ({glb_path}): matrizes de vinculação inversa "
            f"(inverseBindMatrices) ausentes ou incompatíveis com o número de ossos "
            f"({len(binds_raw)} matrizes para {len(source)} ossos)."
        )
    joints = [idx for idx in tree if idx in source]
    remap = {nid: i for i, nid in enumerate(joints)}
    by_name = {nodes[nid].get('name', ''): i for nid, i in remap.items()}
    missing_bones = [bone for bone in REQUIRED_BONES if bone not in by_name]
    if missing_bones:
        raise ValueError(
            f"Modelo incompatível para '{char_id}' ({glb_path}): esqueleto humanoide incompleto; "
            f"faltam os ossos obrigatórios: {', '.join(missing_bones)}."
        )
    roles = [by_name[k] for k in ('Hips', 'Spine', 'Chest', 'Head')]
    legs = [[by_name[f'{j}.{side}'] for j in ('Thigh', 'Shin', 'Foot')] for side in ('L', 'R')]

    # Valida atributos JOINTS_0 / WEIGHTS_0 antes de processar geometria.
    for node_id in skin_nodes:
        mesh_spec = glb.data['meshes'][nodes[node_id]['mesh']]
        for prim in mesh_spec['primitives']:
            attrs = prim.get('attributes', {})
            if 'JOINTS_0' not in attrs or 'WEIGHTS_0' not in attrs:
                raise ValueError(
                    f"Modelo incompatível para '{char_id}' ({glb_path}): a malha não possui "
                    f"pesos de esqueleto (JOINTS_0/WEIGHTS_0)."
                )

    # Extrai escala uniforme e translação do nó raiz do rig (ex.: escala ~0.01 em cm).
    root_joint_node = next(nid for nid in joints if tree[nid][0] not in remap)
    rig_parent = tree[root_joint_node][0]
    rig_world = tree[rig_parent][1] if rig_parent != -1 else np.eye(4, dtype=np.float64)
    rig_scales = np.linalg.norm(rig_world[:3, :3], axis=0)
    if not np.allclose(rig_scales, rig_scales[0], rtol=1e-3, atol=1e-4):
        raise ValueError(
            f"Modelo incompatível para '{char_id}' ({glb_path}): escala não uniforme no nó raiz "
            f"do rig: [{rig_scales[0]:.5g}, {rig_scales[1]:.5g}, {rig_scales[2]:.5g}]."
        )
    rig_scale = float(rig_scales[0])
    rig_trans = rig_world[:3, 3].copy()
    if rig_scale <= 1e-6 or not np.allclose(rig_world[:3, :3] / rig_scale, np.eye(3), atol=1e-3):
        raise ValueError(
            f"Modelo incompatível para '{char_id}' ({glb_path}): rotação ou escala inválida no nó raiz do rig."
        )

    parents = []
    bind = np.empty((len(joints), 4, 4), dtype=np.float64)
    rest_unscaled = np.empty((len(joints), 7), dtype=np.float64)
    for i, nid in enumerate(joints):
        par, world = tree[nid]
        parents.append(remap.get(par, -1))
        node = nodes[nid]
        rest_unscaled[i, :3] = node.get('translation', (0.0, 0.0, 0.0))
        q = np.asarray(node.get('rotation', (0.0, 0.0, 0.0, 1.0)), dtype=np.float64)
        rest_unscaled[i, 3:7] = q / np.linalg.norm(q)
        w_norm = np.eye(4, dtype=np.float64)
        w_norm[:3, :3] = world[:3, :3] / rig_scale
        w_norm[:3, 3] = world[:3, 3]
        bind[i] = np.linalg.inv(w_norm)
        raw_inv = binds_raw[source.index(nid)]
        err = np.max(np.abs(world @ raw_inv - np.eye(4)))
        if err > 2e-3:
            raise ValueError(
                f"Modelo incompatível para '{char_id}' ({glb_path}): matriz de vinculação inversa "
                f"incompatível no osso '{node.get('name', i)}' (erro={err:.5f})."
            )

    parts_by_kind = []
    mat_prefixes = []
    for node_id in skin_nodes:
        mesh_spec = glb.data['meshes'][nodes[node_id]['mesh']]
        for prim in mesh_spec['primitives']:
            mat_idx = prim.get('material')
            mat_name = glb.data['materials'][mat_idx].get('name', '') if mat_idx is not None else ''
            if '_' in mat_name:
                pref = mat_name.split('_', 1)[0]
                if pref and pref not in mat_prefixes:
                    mat_prefixes.append(pref)
            layer, ao_img, part_kind = resolve_character_material(
                char_id, glb, mat_idx, mat_name, source_dir, unity_assets, guid_map, bank, deps,
                materials_hint=entry['materials'], file_stem=glb_path.stem)
            pos = glb.accessor(prim['attributes']['POSITION']).astype(np.float32)
            faces = primitive_faces(glb, prim)
            attrs = prim['attributes']
            v = np.zeros(len(pos), dtype=VERTEX)
            v['position'] = pos
            v['normal'] = bake.unit_vectors(glb.accessor(attrs['NORMAL']).astype(np.float64)).astype(np.float32)
            v['uv'] = glb.accessor(attrs['TEXCOORD_0']).astype(np.float32) if 'TEXCOORD_0' in attrs else 0.0
            v['layer'] = layer
            v['ao'] = 1.0 if ao_img is None else bake.sample_occlusion(ao_img, v['uv'])
            remapped = np.asarray([remap[j] for j in source], dtype=np.int32)[glb.accessor(attrs['JOINTS_0'])]
            v['joint'], v['weight'] = quantize_weights_batch(remapped, glb.accessor(attrs['WEIGHTS_0']), len(joints))
            deltas = extract_gltf_morphs(glb, mesh_spec, prim, len(v))
            mesh_part = compact(Mesh(v, faces, deltas), faces)
            parts_by_kind.append((f'{char_id}:{mesh_spec.get("name", "")}:{mat_name}', part_kind, mesh_part))

    print(f'=== {char_name} ({char_id}): {len(parts_by_kind)} submalhas carregadas ===')
    near, far = build_character_lods(
        parts_by_kind, len(joints),
        lod0_body_target=130000,
        lod1_body_target=3500,
        lod1_hair_fraction=0.15,
    )

    floor, soles = compute_soles(near.vertices, legs, bind)
    auto_height, auto_radius = compute_default_dimensions(near.vertices, floor)
    default_height = entry['height'] if entry['height'] is not None else auto_height
    default_radius = entry['radius'] if entry['radius'] is not None else auto_radius
    joint_names = [nodes[nid]['name'] for nid in joints]
    anim_candidates = [entry['animations'], glb_path.stem, *mat_prefixes]
    anim_prefix = discover_animation_prefix(Path(generated_dir).resolve(), anim_candidates)
    clips = sample_resident_clips(
        char_id, glb_path, anim_prefix, generated_dir, motion_bin,
        joint_names, parents, rest_unscaled, legs, rig_scale, rig_trans, entry['rescale_clips'], deps)
    return (KIND_CHARACTER, char_id, char_name, default_height, default_radius,
            floor, (roles, legs, soles, parents, bind, clips), (near, far))


def palette(glb, material, colors, core_marker):
    mat = glb.data['materials'][material]
    spec = mat.get('pbrMetallicRoughness')
    if spec is None:
        # unity/Assets/Source/parasite.glb omite pbrMetallicRoughness;
        # seguir VennRoom.cs:484-487 para não cair no padrão metálico 1.0 do glTF.
        core = bool(core_marker) and core_marker in mat.get('name', '')
        spec = {'roughnessFactor': 0.34 if core else 0.76, 'metallicFactor': 0.0}
    rgb = colors * np.asarray(spec.get('baseColorFactor', (1, 1, 1, 1)))[:3]
    center = rgb.mean(axis=0)
    offset = rgb - center
    _, axes = np.linalg.eigh(offset.T @ offset)
    axes = axes[:, (2, 1)]
    projection = offset @ axes
    low, high = projection.min(axis=0), projection.max(axis=0)
    extent = np.maximum(high - low, 1e-6)
    grid = np.linspace(0, 1, TILE)
    coordinates = np.stack(np.meshgrid(grid, grid), axis=-1) * extent + low
    reconstructed = coordinates @ axes.T + center
    base = np.empty((TILE, TILE, 4), dtype=np.uint8)
    normal = np.empty_like(base)
    base[..., :3] = bake.unorm8(bake.linear_to_srgb(reconstructed))
    base[..., 3] = bake.unorm8(spec.get('roughnessFactor', 1.))
    normal[..., :3] = 128, 128, 255
    normal[..., 3] = bake.unorm8(spec.get('metallicFactor', 1.))
    uv = (.5 + (TILE - 1) * (projection - low) / extent) / TILE
    return uv, (base, normal)


def parasite(entry, bank, deps):
    glb_path = entry['file']
    deps.add(glb_path.resolve())
    glb = SourceGlb(glb_path)
    tree = hierarchy(glb)
    parts = {n['name']: n['mesh'] for n in glb.data['nodes'] if 'mesh' in n}
    color_sets = {}
    raw = []
    axis = np.array(((1, 0, 0), (0, 0, 1), (0, -1, 0)))
    for node, n in enumerate(glb.data['nodes']):
        if 'mesh' in n and not np.allclose(tree[node][1], np.eye(4), atol=1e-5):
            raise ValueError(f'{glb.filename}: transformação inesperada de {n["name"]}')
    for name in PARTS:
        m = glb.data['meshes'][parts[name]]
        [p] = m['primitives']
        a = p['attributes']
        material = p['material']
        rgb = glb.accessor(a['COLOR_0'])[:, :3]
        color_sets.setdefault(material, []).append(rgb)
        v = np.zeros(len(rgb), dtype=VERTEX)
        v['position'] = glb.accessor(a['POSITION']) @ axis.T
        v['normal'] = glb.accessor(a['NORMAL']) @ axis.T
        v['ao'] = 1.
        deltas = np.zeros((len(v), 3, 2, 3), dtype='<f4')
        if name in ('Mantle', 'Filaments'):
            targets = dict(zip(m['extras']['targetNames'], p['targets'], strict=True))
            for j, target in enumerate(('Reach', 'Pull')):
                for k, field in enumerate(('POSITION', 'NORMAL')):
                    deltas[:, j, k] = glb.accessor(targets[target][field]) @ axis.T
        raw.append((material, Mesh(v, primitive_faces(glb, p), deltas)))
    slots, data = {}, {}
    for material, colors in color_sets.items():
        uv, tiles = palette(glb, material, np.concatenate(colors), entry['core_material'])
        slots[material] = bank.register_raw(tiles[0], tiles[1], ('parasite', material))
        data[material] = iter(np.split(uv, np.cumsum([len(c) for c in colors[:-1]])))
    near, far = [], []
    for material, mesh in raw:
        mesh.vertices['uv'] = next(data[material])
        mesh.vertices['layer'] = slots[material]
        part = compact(mesh, mesh.faces)
        near.append(part)
        far.append(reduce_mesh(part, .48, np.zeros(len(part.vertices), dtype=bool), False))
    original, reduced = join_meshes(near), join_meshes(far)
    floor = float(original.vertices['position'][:, 1].min())
    auto_height, auto_radius = compute_default_dimensions(original.vertices, floor)
    default_height = entry['height'] if entry['height'] is not None else auto_height
    default_radius = entry['radius'] if entry['radius'] is not None else auto_radius
    return (KIND_CREATURE, entry['id'], entry['name'], default_height, default_radius,
            floor, None, (original, reduced))


def bane_duster(entry, duster_npz, source_dir, generated_dir, motion_bin, bank, deps):
    """Monta o personagem jogador vestido (duster.npz) + arma (GLB) + junta PumpSlide."""
    duster_path = Path(duster_npz).resolve()
    glb_path = entry['file']
    deps.add(duster_path)
    deps.add(glb_path.resolve())
    deps.add(Path(motion_bin).resolve())
    for clip in actor_motion.BANE_CLIPS:
        fname = f'{clip}.anim'
        deps.add((Path(generated_dir) / fname).resolve())

    glb = SourceGlb(glb_path)
    nodes, tree = glb.data['nodes'], hierarchy(glb)
    skin = glb.data['skins'][0]
    source = skin['joints']
    if len(source) != 66:
        raise ValueError(f'{glb.filename}: esperadas 66 juntas, encontradas {len(source)}')
    binds_glb = glb.inverse_binds(skin).astype(np.float64)

    remap = {nid: i for i, nid in enumerate(source)}
    by_name = {nodes[nid]['name']: i for nid, i in remap.items()}
    gun_idx = by_name['Gun']
    sling_idx = by_name['Sling']
    parents = [remap.get(tree[nid][0], -1) for nid in source]
    joint_names = [nodes[nid]['name'] for nid in source]
    bind = np.empty((len(source) + 1, 4, 4), dtype=np.float64)
    rest = np.empty((len(source) + 1, 7), dtype=np.float64)
    for i, nid in enumerate(source):
        bind[i] = binds_glb[i]
        n = nodes[nid]
        rest[i, :3] = n.get('translation', (0.0, 0.0, 0.0))
        q = np.asarray(n.get('rotation', (0.0, 0.0, 0.0, 1.0)), dtype=np.float64)
        rest[i, 3:7] = q / np.linalg.norm(q)

    # Caso 1B (VennMotion.cs:35-89): junta PumpSlide (66) filha de Gun (22) para a telha.
    slide_idx = len(source)
    joint_names.append('PumpSlide')
    parents.append(gun_idx)
    bind[slide_idx] = bind[gun_idx]
    rest[slide_idx] = (0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0)
    total_joints = len(joint_names)

    roles = [by_name[k] for k in ('Hips', 'Spine', 'Chest', 'Head')]
    legs = [[by_name[f'{j}{side}'] for j in ('Thigh', 'Shin', 'Foot')] for side in ('L', 'R')]

    # 1. Carrega duster.npz (todos os vértices com joint < 66).
    with np.load(duster_path, allow_pickle=False) as duster:
        if int(duster['format_version'].item()) != 2:
            raise ValueError(f'{duster_path}: format_version inválido (esperado 2)')
        for src in duster['source_files']:
            deps.add(Path(str(src)).resolve())

        d_pos = duster['position'].astype(np.float32)
        d_nrm = duster['normal'].astype(np.float32)
        d_uv = duster['uv'].astype(np.float32)
        d_mat = duster['material'].astype(np.uint32)
        d_jnt = duster['joint'].astype(np.uint8)
        d_wgt = duster['weight'].astype(np.uint8)
        d_morph = duster['morph'].astype('<f4').copy()
        # drawBane utiliza apenas o canal blink (índice 1); zerar talk/wound economiza ~2.7 MiB.
        d_morph[:, 0] = 0.0
        d_morph[:, 2] = 0.0
        d_idx = duster['indices'].astype(np.int32).reshape(-1, 3)

        if np.any(d_jnt[d_wgt > 0] >= 66):
            raise ValueError(f'{duster_path}: junta >= 66 encontrada no Duster')
        if np.any(d_wgt.sum(axis=1) != 255) or np.any(d_wgt[:, :-1] < d_wgt[:, 1:]):
            raise ValueError(f'{duster_path}: pesos inválidos no Duster')

        mat_layers = []
        mat_ao = []
        for i in range(len(duster['mat_names'])):
            layer, ao_img = bank.register_textures(
                albedo_path=str(duster['mat_albedo_paths'][i]),
                normal_path=str(duster['mat_normal_paths'][i]),
                mask_path=str(duster['mat_mask_paths'][i]),
                base_color=duster['mat_base_color'][i],
                normal_scale=float(duster['mat_normal_scale'][i]),
                metallic=float(duster['mat_metallic'][i]),
                smoothness=float(duster['mat_smoothness'][i]),
                metallic_remap=duster['mat_metallic_remap'][i],
                smoothness_remap=duster['mat_smoothness_remap'][i],
                cutoff=float(duster['mat_cutoff'][i]),
                shadow_cutoff=float(duster['mat_shadow_cutoff'][i]),
                name=f'Bane_{duster["mat_names"][i]}',
            )
            mat_layers.append(layer)
            mat_ao.append(ao_img)

        d_verts = np.zeros(len(d_pos), dtype=VERTEX)
        d_verts['position'] = d_pos
        d_verts['normal'] = d_nrm
        d_verts['uv'] = d_uv
        d_verts['layer'] = np.asarray(mat_layers, dtype=np.uint32)[d_mat]
        d_verts['ao'] = 1.0
        for mi, ao_img in enumerate(mat_ao):
            if ao_img is not None:
                sel = d_mat == mi
                if np.any(sel):
                    d_verts['ao'][sel] = bake.sample_occlusion(ao_img, d_uv[sel])
        d_verts['joint'] = d_jnt
        d_verts['weight'] = d_wgt

        bane_parts = []
        v_cursor = 0
        t_cursor = 0
        for p_name, p_kind, p_nv, p_nt in zip(
            duster['part_names'], duster['part_kinds'], duster['part_verts'], duster['part_tris']
        ):
            nv_i, nt_i = int(p_nv), int(p_nt)
            local_idx = d_idx[t_cursor:t_cursor + nt_i] - v_cursor
            sub_mesh = Mesh(
                d_verts[v_cursor:v_cursor + nv_i],
                local_idx,
                d_morph[v_cursor:v_cursor + nv_i],
            )
            bane_parts.append((f'Bane:{p_name}', str(p_kind), sub_mesh))
            v_cursor += nv_i
            t_cursor += nt_i

        duster_floor_verts = d_verts
        print('=== Bane/Duster: peças excluídas (relatadas de duster.npz) ===')
        for nm, nv, nt, reason in zip(
            duster['excluded_names'], duster['excluded_verts'],
            duster['excluded_tris'], duster['excluded_reasons']
        ):
            print(f'  {str(nm):18s} v={int(nv):6d} tri={int(nt):6d} motivo={reason}')

    # 2. Shotgun de Bane.glb (Shotgun_normal.png não existe -> normal neutra).
    shotgun_node = next(n for n in glb.data['nodes'] if n.get('name') == 'Shotgun')
    gun_prim = glb.data['meshes'][shotgun_node['mesh']]['primitives'][0]
    g_attrs = gun_prim['attributes']
    g_pos = glb.accessor(g_attrs['POSITION']).astype(np.float64)
    g_nrm = glb.accessor(g_attrs['NORMAL']).astype(np.float64)
    g_uv = glb.accessor(g_attrs['TEXCOORD_0']).astype(np.float32)
    g_jnt_raw = glb.accessor(g_attrs['JOINTS_0']).astype(np.int32)
    g_wgt_raw = glb.accessor(g_attrs['WEIGHTS_0']).astype(np.float64)
    g_faces = primitive_faces(glb, gun_prim)

    # Particionamento da telha (PumpSlide) exatamente como VennMotion.cs:63-81.
    gun_world_u = tree[source[gun_idx]][1][:3, 3].copy()
    gun_world_u[0] *= -1.0
    pos_u = g_pos.copy()
    pos_u[:, 0] *= -1.0
    ang = math.radians(25.0)
    ca, sa = math.cos(ang), math.sin(ang)
    r_stock = np.array(((ca, -sa, 0.0), (sa, ca, 0.0), (0.0, 0.0, 1.0)), dtype=np.float64)
    p_stock = (pos_u - gun_world_u) @ r_stock
    u_coord = g_uv[:, 0]
    v_unity = 1.0 - g_uv[:, 1]
    wood = (u_coord > 0.25) & (u_coord < 0.75) & (v_unity > 0.5)
    trim = (u_coord > 0.375) & (u_coord < 0.625) & (v_unity > 0.25) & (v_unity < 0.5)
    sliding_geo = (
        (p_stock[:, 0] <= -0.134)
        & (p_stock[:, 0] >= -0.349)
        & (((p_stock[:, 1] + 0.032) ** 2 + p_stock[:, 2] ** 2) <= 0.035 ** 2)
    )
    rigid_gun = (g_jnt_raw[:, 0] == gun_idx) & (g_wgt_raw[:, 0] == 1.0)
    sliding_mask = (wood | trim) & sliding_geo & rigid_gun
    if not np.any(sliding_mask):
        raise ValueError('telha da Shotgun (PumpSlide) não encontrada em Bane.glb')
    g_jnt_raw = g_jnt_raw.copy()
    g_jnt_raw[sliding_mask, 0] = slide_idx
    print(f'  Shotgun: {int(sliding_mask.sum())} vértices atribuídos a PumpSlide (junta {slide_idx})')

    # Aplica escala da madeira (VennMotion.cs:54-60) nos vértices para manter bind ortonormal.
    scale_stock = np.diag((1.0, 0.73, 0.71))
    resize_lin = r_stock @ scale_stock @ r_stock.T
    resize_nrm = np.linalg.inv(resize_lin).T
    g_pos_u = (pos_u - gun_world_u) @ resize_lin.T + gun_world_u
    g_pos_u[:, 0] *= -1.0
    g_nrm_u = g_nrm.copy()
    g_nrm_u[:, 0] *= -1.0
    g_nrm_u = g_nrm_u @ resize_nrm.T
    g_nrm_u[:, 0] *= -1.0
    g_nrm_u = bake.unit_vectors(g_nrm_u)

    gun_base = source_dir / 'Shotgun_base.png'
    gun_mask = source_dir / 'Shotgun_mask.png'
    gun_normal = source_dir / 'Shotgun_normal.png'
    if not gun_normal.is_file():
        print('  Shotgun: Shotgun_normal.png ausente; usando normal neutra (128,128,255)')
    gun_layer, gun_ao = bank.register_textures(
        albedo_path=gun_base,
        normal_path=gun_normal if gun_normal.is_file() else '',
        mask_path=gun_mask,
        metallic_remap=(0.0, 1.0),
        smoothness_remap=(0.0, 1.0),
        name='Bane_Shotgun',
    )

    g_verts = np.zeros(len(g_pos_u), dtype=VERTEX)
    g_verts['position'] = g_pos_u.astype(np.float32)
    g_verts['normal'] = g_nrm_u.astype(np.float32)
    g_verts['uv'] = g_uv
    g_verts['layer'] = gun_layer
    g_verts['ao'] = 1.0 if gun_ao is None else bake.sample_occlusion(gun_ao, g_uv)
    g_verts['joint'], g_verts['weight'] = quantize_weights_batch(g_jnt_raw, g_wgt_raw, total_joints)
    gun_mesh = compact(Mesh(g_verts, g_faces, np.zeros((len(g_verts), 3, 2, 3), dtype='<f4')), g_faces)
    bane_parts.append(('Bane:Shotgun', 'opaque_body', gun_mesh))

    near, far = build_character_lods(
        bane_parts, total_joints,
        lod0_body_target=130000,
        lod1_body_target=3500,
        lod1_hair_fraction=0.15,
    )

    floor, soles = compute_soles(duster_floor_verts, legs, bind)
    auto_height, auto_radius = compute_default_dimensions(near.vertices, floor)
    default_height = entry['height'] if entry['height'] is not None else auto_height
    default_radius = entry['radius'] if entry['radius'] is not None else auto_radius
    clips = actor_motion.clips(entry['animations'], generated_dir, motion_bin, joint_names, parents, rest, legs)
    return (KIND_PLAYER, entry['id'], entry['name'], default_height, default_radius,
            floor, (roles, legs, soles, parents, bind, clips), (near, far))


def write_package(output, models, tiles, layer_info):
    output = Path(output).resolve()
    with bake.staged(output) as file:
        def put(fmt, *values):
            file.write(struct.pack('<' + fmt, *values))

        put('4s3I', b'VACT', 4, len(models), len(tiles))
        for info in layer_info:
            put('4B', *info)
        for model_idx, (kind, char_id, char_name, default_height, default_radius,
                        floor, rig, (near, far)) in enumerate(models):
            id_bytes = char_id.encode('utf-8')
            name_bytes = char_name.encode('utf-8')
            if len(id_bytes) > 0xFFFF or len(name_bytes) > 0xFFFF:
                raise ValueError(f"Identificador ou nome longo demais para '{char_id}'.")
            put('BH', kind, len(id_bytes))
            file.write(id_bytes)
            put('H', len(name_bytes))
            file.write(name_bytes)
            put('2f', float(default_height), float(default_radius))
            put('If', len(rig[3]) if rig else 0, floor)
            if kind == KIND_CREATURE and rig is not None:
                raise ValueError(f"Criatura '{char_id}' não deve possuir rig.")
            if kind == KIND_CHARACTER:
                if rig is None or len(rig[5]) != len(actor_motion.RESIDENT_CLIPS):
                    raise ValueError(f"Personagem '{char_id}' sem os {len(actor_motion.RESIDENT_CLIPS)} clipes esperados.")
                if rig[5][1][1] <= 0.0:
                    raise ValueError(f"Personagem '{char_id}' sem passada válida no clipe de caminhada.")
            if kind == KIND_PLAYER and (rig is None or len(rig[5]) != len(actor_motion.BANE_CLIPS)):
                raise ValueError(f"Jogador '{char_id}' sem os {len(actor_motion.BANE_CLIPS)} clipes esperados.")
            if rig:
                roles, legs, soles, parents, bind, clips = rig
                put('4I', *roles)
                for leg, points in zip(legs, soles, strict=True):
                    put('3I6f', *leg, *points.ravel())
                for parent, matrix in zip(parents, bind, strict=True):
                    put('i12f', parent, *matrix[:3].T.ravel())
                put('I', len(clips))
                for duration, stride, frames, contact, loop in clips:
                    flags = 1 if loop else 0
                    put('2I2f', len(frames), flags, duration, stride)
                    file.write(np.ascontiguousarray(frames, dtype='<f4'))
                    if stride > 0.0:
                        file.write(np.ascontiguousarray(contact, dtype='<f4'))
            if len(far.vertices) > len(near.vertices) or len(far.faces) > len(near.faces):
                raise ValueError(f'LOD1 maior que LOD0 no modelo {model_idx}')
            for mesh in (near, far):
                rows = np.flatnonzero(np.any(np.abs(mesh.morph) > MORPH_EPSILON, axis=(1, 2, 3)))
                morph = np.empty(len(rows), dtype=MORPH)
                morph['index'], morph['delta'] = rows, mesh.morph[rows]
                put('3I', len(mesh.vertices), mesh.faces.size, len(rows))
                file.write(np.ascontiguousarray(mesh.vertices, dtype=VERTEX))
                file.write(np.ascontiguousarray(mesh.faces, dtype='<u4'))
                file.write(morph)
        for attribute in (0, 1):
            for pair in tiles:
                file.write(pair[attribute])
        size = file.tell()
        if size > MAX_PACKAGE_BYTES:
            raise ValueError(f'Pacote excede {MAX_PACKAGE_BYTES // (1024 * 1024)} MiB: {size} bytes')
        bake.replace(file, output)
    return size


def write_depfile(depfile_path, output_path, deps):
    def esc(path):
        return str(Path(path).resolve()).replace(' ', '\\ ')

    depfile_path = Path(depfile_path).resolve()
    depfile_path.parent.mkdir(parents=True, exist_ok=True)
    line = f'{esc(output_path)}: ' + ' '.join(esc(p) for p in sorted(deps)) + '\n'
    depfile_path.write_text(line, encoding='utf-8')


def main():
    parser = argparse.ArgumentParser(description='Empacota o elenco do catálogo em VACT v4.')
    parser.add_argument('output_pos', nargs='?', type=Path)
    parser.add_argument('--output', dest='output_opt', type=Path)
    parser.add_argument('--catalog', type=Path, default=DEFAULT_CATALOG)
    parser.add_argument('--duster', type=Path, required=True)
    parser.add_argument('--generated-dir', type=Path, required=True)
    parser.add_argument('--motion-bin', type=Path, required=True)
    parser.add_argument('--depfile', type=Path)
    args = parser.parse_args()

    output = args.output_opt or args.output_pos
    if output is None:
        parser.error('Informe o caminho de saída (posicional ou --output).')

    try:
        generated_dir = args.generated_dir.resolve()
        unity_assets = generated_dir.parent
        source_dir = unity_assets / 'Source'
        deps = set()
        catalog_path, characters, extras = load_catalog(args.catalog, source_dir)
        deps.add(catalog_path)
        bank = MaterialBank(deps)
        guid_map = build_character_guid_map(unity_assets)

        models = [
            resident(entry, source_dir, unity_assets, guid_map, generated_dir, args.motion_bin, bank, deps)
            for entry in characters
        ]
        for entry in extras:
            if entry['kind'] == KIND_CREATURE:
                models.append(parasite(entry, bank, deps))
            elif entry['kind'] == KIND_PLAYER:
                models.append(bane_duster(entry, args.duster, source_dir, generated_dir,
                                          args.motion_bin, bank, deps))

        size = write_package(output, models, bank.tiles, bank.layer_info)
        if args.depfile:
            write_depfile(args.depfile, output, deps)
        print(f'Gravado {output}: {size} bytes, {len(models)} modelos, {len(bank.tiles)} camadas')
        print('=== Camadas (LayerInfo) ===')
        for idx, (lname, info, pair) in enumerate(zip(bank.layer_names, bank.layer_info, bank.tiles)):
            c_tile, n_tile = pair
            print(f'  [{idx:2d}] {lname:28s} cut={info[0]:3d} shd={info[1]:3d} rough={info[2]:3d} '
                  f'met={n_tile[...,3].mean()/255:.3f} nrm={n_tile[...,:3].mean((0,1)).round(1).tolist()}')
    except (OSError, ValueError, KeyError, IndexError) as error:
        parser.exit(1, f'preparação do elenco: {error}\n')


if __name__ == '__main__':
    main()
