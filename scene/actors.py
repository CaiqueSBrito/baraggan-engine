"""Empacota personagens e criaturas em VACT v8: python actors.py OUTPUT ...

Os personagens vêm do catálogo data-driven (elenco.json do projeto por padrão, ou
--catalog): uma lista de personagens selecionáveis (kind=0) seguida dos
modelos extras da ocorrência (kind=1 criatura, kind=2 jogador) e dos aparelhos
que se levam na mão (kind=3, lista opcional "held"). A criatura do
catálogo aponta para uma ficha de criaturas/; `pack_species` grava o pacote de
uma ficha só.

Os GLBs são lidos do caminho indicado no catálogo, as texturas externas seguem
os mapas HDRP -> (sRGB+roughness/alpha, normal+metallic) em 1024x1024 BC7 (com
fallback para texturas PBR embutidas no GLB) e as animações vêm de
actor_motion.py.

Formato VACT v8 little-endian (texto: tamanho u16 e UTF-8):
    Header: 'VACT', version=8, model_count, layer_count.
    LayerInfo[layer_count]: cutoff (u8), shadow_cutoff (u8), roughness (u8),
                            superfície (u8: 0 comum, 1 pele, 2 olho, 3 cabelo).
    Por modelo: kind (u8), id (texto), name (texto),
                default_height (f32), default_radius (f32),
                joints (u32), floor (f32), rig (se joints > 0), LOD0, LOD1.
                Só uma criatura sem modelo tem joints = 0, com os dois LODs vazios.
    Rig: ossos[joints] (pai i32, inverse bind 12*f32), humanoid (u8) e então
         humanoid = 1 (todo personagem e jogador; criatura de esqueleto reconhecido):
                   marcos (4*u32: quadril, coluna, peito, cabeça),
                   pernas (2 * (3*u32 coxa, canela, pé + 6*f32 sola)), a esquerda (+X) primeiro,
                   mapa[23] (junta u32 ou 0xFFFFFFFF, correção xyzw 4*f32), na ordem de
                   actor_motion.JOINTS: giro_junta = giro_base * correção, no espaço do corpo;
         criatura: passada (f32), quantidade de partes (u32) e, por parte, id (texto),
                   quantidade (u32) e juntas (junta u8, âncora u8);
         aparelho: mão (u8: 0 esquerda, 1 direita), lugar diante dos olhos (3*f32: esquerda, cima, frente) e
                   duas pegas (10*f32: ponto, palma, dedos, quanto a mão fecha; -1 sem a segunda), sem clipes;
         vista: antes dos clipes, o campo vertical (f32) e, por palma, a esquerda primeiro, a junta do punho
                (u32) e o meio dela (3*f32), no referencial da malha;
         quantidade de clipes (u32) e os clipes. O primeiro, repouso ou idle, dá a pose
         das juntas que o mapa não move.
    Cada clipe: nome (texto), frames (u32), flags (u32), duration (f32), stride (f32),
                samples[frames*joints] (7*f32) e, conforme as flags (bit 0 = loop),
                stretch[frames*joints] (6*f32, bit 2), expression[frames] (CHANNELS*f32, bit 3).
                stride só é maior que zero no andar de uma criatura.
    Fim do arquivo: todas as camadas de cor em BC7 com mipmaps, seguidas das normais.

Peças com recorte por alpha (cabelo, barba, cílios, sobrancelhas) são incluídas
com alpha linear em color.a e rugosidade constante em LayerInfo. A textura de um olho traz a
íris no centro, com raio de .22 da largura; a de um cabelo, os fios na direção V. Camadas transparentes
(EyeOcclusion, Tearline) continuam excluídas com relato explícito.
"""

import argparse
from dataclasses import dataclass
from contextlib import contextmanager, nullcontext
from contextvars import ContextVar
import functools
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
import cast
import face_relief
import mouth_inside
import project
from host import DAYLIGHT
import species_schema
from stage_store import StageStore
from structure import Invalid


SCENE = Path(__file__).resolve().parent
KIND_CHARACTER = 0
KIND_CREATURE = 1
KIND_PLAYER = 2
KIND_HELD = 3
KIND_VIEW = 4       # modelo de vista: o que o jogador vê de si em primeira pessoa
VIEW_CLIPS = ('idle', 'raise', 'fire', 'pump', 'reload', 'empty', 'rescue', 'carry')
VIEW_SUFFIX = '.vista'
EXTRA_KINDS = {'creature': KIND_CREATURE, 'player': KIND_PLAYER}
# Nomes de osso de Unity, Mixamo, Blender e Unreal, sem lado, número nem prefixo. Vale o primeiro que
# houver: "shoulder" só é o braço onde nada mais é, e "spine" só é o quadril no esqueleto do Rigify.
BONES = {
    'hips': ('hips', 'pelvis', 'hip', 'spine'),
    'head': ('head',),
    'thigh': ('thigh', 'upleg', 'upperleg', 'hip'),
    'shin': ('shin', 'calf', 'lowerleg', 'leg', 'knee'),
    'foot': ('foot', 'ankle'),
    'toe': ('toebase', 'toes', 'toe', 'ball'),
    'upper_arm': ('upperarm', 'arm', 'shoulder'),
    'forearm': ('forearm', 'lowerarm', 'elbow'),
    'hand': ('hand', 'wrist'),
}
BONE_PREFIXES = ('mixamorig', 'def', 'org', 'bip')
BONE_SIDES = {'l': 'l', 'left': 'l', 'r': 'r', 'right': 'r'}
UNMAPPED = 0xFFFFFFFF
MAX_JOINTS = 255
REST = 'repouso'
LOOPING = ('parado', 'andar', 'alerta', 'fuga', 'recolhido')
CLIP_RATE = 60
CLIP_SECONDS = 600
NEAR_TRIANGLES = 60000
# A prévia com esqueleto e o LOD próximo usam a mesma superfície.
CREATURE_NEAR_TRIANGLES = 125000
FAR_TRIANGLES = 8000
FINE_TRIANGLES = 16000  # Até aqui, a malha distante sai do colapso de arestas, que é lento e fiel.
BARE_ROUGHNESS = .76
TILE = 1024
MAX_LAYERS = 128
LIBRARY = SCENE.parent / 'build' / DAYLIGHT
MAX_LOD_VERTS = 260000
MAX_LOD_INDICES = 1500000
MAX_PACKAGE_BYTES = 512 * 1024 * 1024
# Lido junto com o módulo: um processo aberto não assina com o código novo o que o antigo calculou.
STAGE_CODE = bake.digest(*((SCENE / name).read_bytes() for name in (
    'actors.py', 'actor_motion.py', 'bake.py', 'face_relief.py', 'species_mesh.py')))

VERTEX = np.dtype([
    ('position', '<f4', 3), ('normal', '<f4', 3), ('uv', '<f4', 2),
    ('layer', '<u4'), ('ao', '<f4'), ('joint', 'u1', 4), ('weight', 'u1', 4),
    ('thin', '<f4'),  # Na pele, quanto a luz de trás atravessa; negativo, ruga: -(zona + força). No cabelo, quanto o fio balança.
])

# Canais de expressão do rosto, na ordem do enum Shape em actors.hpp, com o peso de cada forma ARKit.
MORPH_CHANNELS = (
    {'jawOpen': 1},                                                                      # fala
    {'eyeBlinkLeft': 1, 'eyeBlinkRight': 1},                                             # piscada
    {'browDownLeft': 1, 'browDownRight': 1, 'mouthFrownLeft': 1, 'mouthFrownRight': 1},  # dor
    {'browInnerUp': 1, 'browOuterUpLeft': .5, 'browOuterUpRight': .5, 'eyeWideLeft': 1, 'eyeWideRight': 1,
     'mouthStretchLeft': .7, 'mouthStretchRight': .7, 'jawOpen': .16},                   # medo
    {'browDownLeft': 1, 'browDownRight': 1, 'eyeSquintLeft': .6, 'eyeSquintRight': .6, 'noseSneerLeft': .8,
     'noseSneerRight': .8, 'mouthPressLeft': .7, 'mouthPressRight': .7},                 # raiva
    {'mouthSmileLeft': .8, 'mouthSmileRight': .8, 'cheekSquintLeft': .7, 'cheekSquintRight': .7,
     'eyeSquintLeft': .35, 'eyeSquintRight': .35},                                       # alegria
    {'mouthPucker': .8, 'mouthFunnel': .6},                                              # boca redonda da fala
    {'eyeLookUpLeft': 1, 'eyeLookUpRight': 1},                                           # pálpebras para cima
    {'eyeLookDownLeft': 1, 'eyeLookDownRight': 1},                                       # pálpebras para baixo
    {'mouthPressLeft': .55, 'mouthPressRight': .55, 'mouthRollLower': .45, 'mouthRollUpper': .35},  # lábios fechados
    {'mouthStretchLeft': .55, 'mouthStretchRight': .55, 'mouthSmileLeft': .30, 'mouthSmileRight': .30,
     'mouthLowerDownLeft': .35, 'mouthLowerDownRight': .35},                             # boca esticada
    {'browInnerUp': .9, 'browOuterUpLeft': .9, 'browOuterUpRight': .9},                  # sobrancelhas
)
CHANNELS = len(MORPH_CHANNELS)
MORPH = np.dtype([('index', '<u4'), ('delta', '<f4', (CHANNELS, 2, 3))])
MORPH_EPSILON = 3.0e-4

# Como a superfície responde à luz. A ordem é a de `matte`, `skin`, `eyeball` e `hair` em flesh.slang.
MATTE, SKIN, EYE, HAIR = range(4)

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


@dataclass
class Clip:
    name: str
    duration: float
    frames: np.ndarray
    loop: bool
    stride: float = 0.0
    stretch: np.ndarray | None = None     # por quadro e junta: xx, yy, zz, xy, xz, yz
    expression: np.ndarray | None = None  # por quadro: os canais de forma, de 0 a 1


@dataclass
class Rig:
    parents: list
    bind: np.ndarray
    clips: list
    humanoid: tuple | None = None  # marcos, pernas, solas e mapa
    stride: float = 0.0
    parts: tuple = ()              # (id, [(junta, âncora)])
    held: tuple | None = None      # aparelho: mão, lugar diante dos olhos e as duas pegas
    view_fov: float = 0.0          # modelo de vista: campo vertical do enquadramento, em radianos
    view_hands: tuple = ()         # modelo de vista: (junta, meio da palma), a esquerda primeiro


_stages = ContextVar('etapas', default=None)


@contextmanager
def stage_cache(directory):
    """Reaproveita em `directory` as etapas caras já feitas: LODs, clipes, relevo do rosto e texturas.

    Vale só na linha de execução que abriu o contexto; várias podem usar a mesma pasta ao mesmo tempo.
    """
    store = StageStore(directory, STAGE_CODE)
    try:
        with _use_stages(store):
            yield
    finally:
        store.trim()


@contextmanager
def _use_stages(store):
    token = _stages.set(store)
    try:
        yield
    finally:
        _stages.reset(token)


def _kept(stage, inputs, create):
    """Matrizes de `create()`, lidas do cache quando a etapa já rodou com as mesmas entradas."""
    store = _stages.get()
    if store is None:
        return create()
    key = store.key(stage, *inputs)
    arrays = store.load(key)
    if arrays is None:
        arrays = create()
        if store.key(stage, *inputs) == key:  # Um arquivo trocado no meio do cálculo não vale para nenhuma das versões.
            store.save(key, arrays)
    return arrays


def _kept_meshes(stage, meshes, settings, create):
    """Malhas de `create(meshes)` pelo cache, com `settings` como as outras entradas.

    A camada entra pela ordem entre as usadas, e não pelo número: outra textura no elenco não refaz a malha.
    """
    if _stages.get() is None:
        return create(meshes)
    used = np.unique(np.concatenate([mesh.vertices['layer'] for mesh in meshes]))

    def numbered(mesh, layers):
        vertices = mesh.vertices.copy()
        vertices['layer'] = layers
        return Mesh(vertices, mesh.faces, mesh.morph)

    local = [numbered(mesh, np.searchsorted(used, mesh.vertices['layer'])) for mesh in meshes]

    def flat():
        arrays = []
        for mesh in create(local):
            rows = np.flatnonzero(np.any(mesh.morph, axis=(1, 2, 3)))
            arrays += np.ascontiguousarray(mesh.vertices).view(np.uint8), mesh.faces, rows, mesh.morph[rows]
        return arrays

    arrays = _kept(stage, (settings, [(mesh.vertices, mesh.faces, mesh.morph) for mesh in local]), flat)
    result = []
    for vertices, faces, rows, deltas in zip(*(arrays[k::4] for k in range(4)), strict=True):
        vertices = vertices.view(VERTEX)
        morph = still(len(vertices))
        morph[rows] = deltas
        result.append(numbered(Mesh(vertices, faces, morph), used[vertices['layer']]))
    return result


class SourceGlb:
    """Leitor mínimo de GLB 2 a partir de um caminho absoluto."""

    def __init__(self, path):
        self.path = Path(path).resolve()
        self.filename = self.path.name
        with self.path.open('rb') as handle:
            stat = os.fstat(handle.fileno())
            if stat.st_size < 12:
                raise ValueError(f'{self.path}: cabeçalho GLB 2 inválido')
            # No Windows, o mmap impede outro programa de salvar o arquivo.
            raw = handle.read() if os.name == 'nt' else mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ)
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
        np.rint(mesh.morph[:, :, 0].reshape(n, -1).astype(np.float64) * 1e5).astype(np.int64),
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


def _cluster_groups(mesh, pos, attributes, cell_size):
    cell = np.floor(pos / cell_size).astype(np.int64)
    out_key = np.column_stack((cell, attributes))
    _, keep, inverse, counts = np.unique(out_key, axis=0, return_index=True, return_inverse=True, return_counts=True)
    faces = inverse[mesh.faces]
    valid = (faces[:, 0] != faces[:, 1]) & (faces[:, 1] != faces[:, 2]) & (faces[:, 2] != faces[:, 0])
    return cell, keep, inverse, counts, faces[valid]


def _finish_clusters(mesh, pos, groups, joint_count):
    v = mesh.vertices
    cell, keep, inverse, group_counts, faces = groups
    num_out = len(keep)
    primary_joint = v['joint'][:, 0]

    # Posição 3D média por célula espacial + junta dominante fecha costuras entre ilhas.
    seam_key = np.column_stack((cell, primary_joint))
    _, seam_inv, seam_counts = np.unique(seam_key, axis=0, return_inverse=True, return_counts=True)
    seam_pos = np.zeros((len(seam_counts), 3), dtype=np.float64)
    np.add.at(seam_pos, seam_inv, pos)
    seam_pos /= seam_counts[:, None]

    out_v = v[keep]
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

    if np.any(mesh.morph):
        morph_sum = np.zeros((num_out, CHANNELS, 2, 3), dtype=np.float64)
        np.add.at(morph_sum, inverse, mesh.morph)
        morph_sum /= group_counts[:, None, None, None]
        out_morph = morph_sum.astype('<f4')
    else:
        out_morph = still(num_out)
    return compact(Mesh(out_v, faces, out_morph), faces)


def decimate_cutout_by_area(mesh, fraction):
    """Reduz cartões de cabelo/barba no LOD1 selecionando os triângulos de maior área sem soldar UVs.

    Malha leve (até 1000 vértices) volta inteira: tirar triângulos de um cabelo pequeno deixa a cabeça careca de longe.
    """
    if len(mesh.vertices) <= 1000 or fraction >= 0.99:
        return mesh
    pos = mesh.vertices['position'].astype(np.float64)
    area = np.linalg.norm(face_vectors(pos[mesh.faces]), axis=1)
    keep_count = max(16, int(round(len(mesh.faces) * fraction)))
    if keep_count >= len(mesh.faces):
        return mesh
    selected = np.argpartition(-area, keep_count)[:keep_count]
    selected.sort()
    faces = mesh.faces[selected]
    return compact(Mesh(mesh.vertices, faces, still(len(mesh.vertices))), faces)


def reduce_opaque_to_target(mesh, target_verts, joint_count=0, cells=(0.002, 0.003, 0.004, 0.0055, 0.007, 0.009, 0.012, 0.016, 0.022, 0.03, 0.04)):
    """Escolhe a célula pela topologia antes de calcular pesos, normais e expressões."""
    v = mesh.vertices
    if len(v) <= target_verts or not len(mesh.faces):
        return mesh
    pos = v['position'].astype(np.float64)
    islands = _uv_island_ids(len(v), mesh.faces)
    # Sub-balde de 1/32 para não misturar regiões vizinhas do atlas.
    uv = np.floor(v['uv'].astype(np.float64) * 32).astype(np.int64)
    attributes = np.column_stack((v['joint'][:, 0], v['layer'], islands, uv))
    best, best_count = None, len(v)
    for cell in cells:
        groups = _cluster_groups(mesh, pos, attributes, cell)
        faces = groups[-1]
        if not len(faces):
            continue
        # compact só conserva os grupos que ainda pertencem a triângulos válidos.
        count = np.count_nonzero(np.bincount(faces.ravel()))
        if count < best_count:
            best, best_count = groups, count
            if count <= target_verts:
                break
    return mesh if best is None else _finish_clusters(mesh, pos, best, joint_count)


def still(count):
    """Deltas de vértices que nenhuma expressão move."""
    return np.zeros((count, CHANNELS, 2, 3), dtype='<f4')


def strip_morphs(mesh):
    # A malha distante perde as rugas: `thin` negativo é ruga, e só a pele próxima a mostra.
    vertices = mesh.vertices.copy()
    vertices['thin'] = np.maximum(vertices['thin'], 0)
    return Mesh(vertices, mesh.faces, still(len(mesh.vertices)))


def thinness(position, normal, reach=.014, side=.006):
    """Quanto a luz atravessa a carne em cada vértice, pela distância até a face oposta da mesma malha."""
    order = np.argsort(position[:, 0])
    p, n = position[order].astype(np.float32), normal[order].astype(np.float32)
    depth = np.full(len(p), np.inf, dtype=np.float32)
    for start in range(0, len(p), 512):
        a, b = p[start:start + 512], n[start:start + 512]
        low = np.searchsorted(p[:, 0], a[0, 0] - reach - side)
        high = np.searchsorted(p[:, 0], a[-1, 0] + reach + side)
        q, m = p[low:high], n[low:high]
        away = a[:, None] - q[None]
        along = np.einsum('ijk,ik->ij', away, b)
        across = np.einsum('ijk,ijk->ij', away, away) - along * along
        facing = (along > 4e-4) & (across < side * side) & (b @ m.T < -.3)
        depth[start:start + 512] = np.where(facing, along, np.inf).min(axis=1)
    result = np.empty(len(p), dtype=np.float32)
    result[order] = np.clip(1. - (depth - .002) / (reach - .002), 0., 1.)
    return result


def thin_ears(meshes, bank):
    """Mede a espessura das orelhas, achadas ao lado dos olhos; a gola e a boca da malha não contam como carne fina."""
    kind = np.array([info[3] for info in bank.layer_info])
    eyes = [m.vertices['position'][kind[m.vertices['layer']] == EYE] for m in meshes]
    eyes = np.concatenate(eyes or [np.empty((0, 3))])
    if not len(eyes):
        return
    middle = (eyes.min(axis=0) + eyes.max(axis=0)) / 2
    for mesh in meshes:
        v = mesh.vertices
        away = np.abs(v['position'] - middle)
        beside = np.flatnonzero((kind[v['layer']] == SKIN) & (away[:, 0] > .055) & (away[:, 0] < .13) & (away[:, 1] < .09))
        if len(beside):
            v['thin'][beside] = thinness(v['position'][beside], v['normal'][beside])


def loosen(meshes, bank):
    """Fio de cabelo longe do rosto fica solto: `thin` vai de 0, preso, a 1, solto, pela distância ao ponto de pele mais próximo."""
    kind = np.array([info[3] for info in bank.layer_info])
    face = [m.vertices['position'][kind[m.vertices['layer']] == SKIN] for m in meshes if np.any(m.morph)]
    face = np.concatenate(face or [np.empty((0, 3))]).astype(np.float32)
    if not len(face):
        return
    # Amostra de no máximo ~6000 pontos de pele, para a distância sair barata.
    face = face[::max(1, len(face) // 6000)]
    for mesh in meshes:
        v = mesh.vertices
        hair = np.flatnonzero(kind[v['layer']] == HAIR)
        for start in range(0, len(hair), 256):
            block = hair[start:start + 256]
            points = v['position'][block].astype(np.float32)
            gap = np.sqrt(((points[:, None] - face[None]) ** 2).sum(axis=2).min(axis=1))
            t = np.clip((gap - .012) / .028, 0, 1)
            v['thin'][block] = t * t * (3 - 2 * t)


def mark_flesh(meshes, bank, frame=None, wrinkles=0.):
    """Preenche `thin`: orelhas, fios soltos e, com as medidas do rosto em `frame`, as rugas."""
    kind = np.array([info[3] for info in bank.layer_info])

    def create():
        thin_ears(meshes, bank)
        loosen(meshes, bank)
        if frame is not None:
            mark_wrinkles(meshes, bank, frame, wrinkles)
        return [mesh.vertices['thin'] for mesh in meshes]

    inputs = [(mesh.vertices['position'], mesh.vertices['normal'], kind[mesh.vertices['layer']], bool(np.any(mesh.morph)))
              for mesh in meshes]
    for mesh, thin in zip(meshes, _kept('carne', (inputs, frame, wrinkles), create), strict=True):
        mesh.vertices['thin'] = thin


def tuck_eye(mesh, reach=.0032, depth=.0045):
    """Prolonga a borda de um olho por trás das pálpebras: sem isso, olho arregalado deixa ver através da cabeça."""
    v = mesh.vertices
    _, first, welded = np.unique(np.rint(v['position'] * 1e6).astype(np.int64), axis=0, return_index=True, return_inverse=True)
    directed = welded.reshape(-1)[mesh.faces][:, ((0, 1), (1, 2), (2, 0))].reshape(-1, 2)
    _, place, uses = np.unique(np.sort(directed, axis=1), axis=0, return_index=True, return_counts=True)
    rim = directed[place[uses == 1]]
    around = np.unique(rim)
    if not len(around):
        return mesh
    source = first[around]
    away = v['position'][source] - v['position'].mean(axis=0)
    away[:, 2] = 0
    away /= np.maximum(np.linalg.norm(away, axis=1, keepdims=True), 1e-9)
    flap = v[source].copy()
    flap['position'] += reach * away - (0, 0, depth)
    outward = flap['uv'] - .5
    flap['uv'] = np.clip(.5 + outward * (1 + .12 / np.maximum(np.linalg.norm(outward, axis=1, keepdims=True), .1)), .06, .94)
    number = np.zeros(len(first), dtype=np.int64)
    number[around] = len(v) + np.arange(len(around))
    a, b = rim.T
    faces = np.concatenate((mesh.faces, np.stack((first[b], first[a], number[a]), axis=1),
                            np.stack((first[b], number[a], number[b]), axis=1)))
    return Mesh(np.concatenate((v, flap)), faces, np.concatenate((mesh.morph, mesh.morph[source])))


def surface_of(name, cutout=False):
    """Tipo de superfície de um material pelo nome, em português ou inglês."""
    words = re.sub(r'(?<=[a-z])(?=[A-Z])', ' ', name).lower()
    if re.search(r'lash|cilio|cílio|occlusion|tearline', words):
        return MATTE
    if re.search(r'\b(iris|íris|eyes?|olhos?)\b', re.sub(r'[_.\d]+', ' ', words)):
        return EYE
    if cutout and re.search(r'hair|strand|bun|beard|brow|cabelo|barba|sobrancelha', words):
        return HAIR
    body = r'skin|face|pele|rosto|membrana|carne|\b(?:mat[ _])?(?:neck|torso|arms?|legs?|nails|hands?|pescoço|mãos?)\b'
    return SKIN if re.search(body, words.replace('_', ' ')) else MATTE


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
NYQUIST_KNEE = int(.485 * TILE)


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
    """Ajusta o ganho do alpha reduzido para preservar a fração >= cutoff da origem."""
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


def _embedded_image(glb, tex_info):
    """Bytes da imagem embutida que uma textura do GLB cita; None quando não há."""
    textures, images = glb.data.get('textures') or (), glb.data.get('images') or ()
    tex_idx = (tex_info or {}).get('index')
    if tex_idx is None or not (0 <= tex_idx < len(textures)):
        return None
    img_idx = textures[tex_idx].get('source')
    if img_idx is None or not (0 <= img_idx < len(images)) or 'bufferView' not in images[img_idx]:
        return None
    return glb.buffer_view(images[img_idx]['bufferView'])


class MaterialBank:
    """Converte texturas HDRP ou cores sólidas em camadas BC7 deduplicadas."""

    def __init__(self, deps, library=LIBRARY):
        self.deps = deps
        self.library = Path(library)
        self.cache = bake.Cache()
        self.tiles = []       # (cor, normal), já comprimidas
        self.layer_info = []  # (cutoff_u8, shadow_cutoff_u8, roughness_u8, superfície_u8)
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

    def _compressed(self, color_tile, normal_tile, info, relief=None):
        """Camada pronta: LayerInfo, assinatura do conteúdo e as texturas de cor e normal em BC7."""
        if info[3] == SKIN:
            # Pele não é metal: o alfa da normal é a altura das rugas, 128 na pele lisa.
            normal_tile = normal_tile.copy()
            normal_tile[..., 3] = int(face_relief.FLAT * 255 + .5)
            if relief is not None:
                # Rugas: a normal segue a inclinação da altura, n.xy/n.z - slope, e o alfa leva a altura.
                folds, slope = relief
                vec = normal_tile[..., :3].astype(np.float32) / 127.5 - 1.
                xy = vec[..., :2] / np.maximum(vec[..., 2:3], 1e-4) - slope
                vec = bake.unit_vectors(np.concatenate((xy, np.ones_like(xy[..., :1])), axis=-1), (0.0, 0.0, 1.0))
                normal_tile[..., :3] = bake.unorm8(vec * 0.5 + 0.5)
                normal_tile[..., 3] = bake.unorm8(folds)
        h = hashlib.blake2b(digest_size=16)
        h.update(color_tile.tobytes())
        h.update(normal_tile.tobytes())
        h.update(struct.pack('<4B', *info))
        digest = h.digest()
        return (np.array(info, dtype=np.uint8), np.frombuffer(digest, dtype=np.uint8),
                *(bake.compress(self.cache, self.library, f'elenco/{digest.hex()}', attribute, tile)
                  for attribute, tile in (('base', color_tile), ('normal', normal_tile))))

    def _painted(self, stage, inputs, paint, name, key, relief):
        """Camada do que `paint()` devolve (cor, normal e LayerInfo), sem repintar o que está no cache."""
        encoder = SCENE / 'blocks.cpp'
        return self._add_layer(_kept(stage, (inputs, relief, encoder),
                                     lambda: self._compressed(*paint(), relief)), name, key)

    def _add_layer(self, ready, name, key):
        info, digest, *pair = ready
        info, digest = tuple(info.tolist()), digest.tobytes()
        if digest in self.by_hash:
            layer = self.by_hash[digest]
            if key is not None:
                self.by_key[key] = layer
            return layer
        if len(self.tiles) >= MAX_LAYERS:
            raise ValueError(f'limite de {MAX_LAYERS} camadas de textura excedido')
        layer = len(self.tiles)
        self.tiles.append(tuple(pair))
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
        surface=None,
        relief=None,
    ):
        surface = surface_of(name, cutoff > 0) if surface is None else surface
        key = (
            'tex', surface,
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
            None if relief is None else hashlib.blake2b(relief[0].tobytes() + relief[1].tobytes(), digest_size=8).digest(),
        )
        if key in self.by_key:
            return self.by_key[key], (self._load_ao(mask_path) if mask_path else None)

        files = [Path(path).resolve() if path else None for path in (albedo_path, normal_path, mask_path)]
        self.deps.update(path for path in files if path)
        settings = (base_color, normal_scale, metallic, smoothness, metallic_remap, smoothness_remap, cutoff,
                    shadow_cutoff, metallic_override, surface)
        layer = self._painted('textura', (files, settings), lambda: self._paint_textures(*files, *settings),
                              name or (Path(albedo_path).stem if albedo_path else 'solid_tex'), key, relief)
        return layer, (self._load_ao(mask_path) if mask_path else None)

    def _paint_textures(self, albedo_path, normal_path, mask_path, base_color, normal_scale, metallic, smoothness,
                        metallic_remap, smoothness_remap, cutoff, shadow_cutoff, metallic_override, surface):
        """Cor, normal e LayerInfo de uma camada feita de arquivos soltos."""
        color_tile = np.empty((TILE, TILE, 4), dtype=np.uint8)
        normal_tile = np.empty((TILE, TILE, 4), dtype=np.uint8)
        tint = np.asarray(base_color[:3], dtype=np.float32)
        is_cutout = float(cutoff) > 0.0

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
        return color_tile, normal_tile, (cutoff_u8, shadow_u8, rough_u8, surface)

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
        layer = self._add_layer(self._compressed(color_tile, normal_tile, (0, 0, rough_u8, 0)), name, key)
        return layer, None

    def register_embedded_gltf(self, glb, mat_idx, name='', *, pbr=None, tint=None, relief=None):
        """Fallback PBR a partir de materiais e texturas embutidas no próprio GLB.

        `pbr` substitui os fatores do material; `tint` é a cor linear que multiplica a textura.
        `relief` são as rugas (altura e inclinação) da pele, como em `register_textures`.
        """
        materials = glb.data.get('materials') or ()
        mat = materials[mat_idx] if mat_idx is not None and 0 <= mat_idx < len(materials) else {}
        pbr = pbr or mat.get('pbrMetallicRoughness') or {}
        base_color = tuple(float(c) for c in pbr.get('baseColorFactor', (1.0, 1.0, 1.0, 1.0)))
        metallic = float(pbr.get('metallicFactor', 1.0))
        roughness = float(pbr.get('roughnessFactor', 1.0))
        alpha_mode = mat.get('alphaMode', 'OPAQUE')
        cutoff = float(mat.get('alphaCutoff', 0.5)) if alpha_mode == 'MASK' else 0.0
        normal_scale = float((mat.get('normalTexture') or {}).get('scale', 1.0))
        key = ('gltf_embedded', str(glb.path), mat_idx, None if tint is None else tuple(tint),
               None if relief is None else hashlib.blake2b(relief[0].tobytes() + relief[1].tobytes(), digest_size=8).digest())
        if key in self.by_key:
            return self.by_key[key], None

        images = [_embedded_image(glb, info) for info in (
            pbr.get('metallicRoughnessTexture'), pbr.get('baseColorTexture'), mat.get('normalTexture'))]
        name = name or mat.get('name', 'gltf_mat')
        settings = (base_color, metallic, roughness, cutoff, normal_scale, None if tint is None else tuple(tint),
                    surface_of(name, cutoff > 0.0))
        layer = self._painted('material do GLB', (images, settings), lambda: self._paint_embedded(*images, *settings),
                              name, key, relief)
        return layer, None

    def _paint_embedded(self, rough_image, color_image, normal_image, base_color, metallic, roughness, cutoff,
                        normal_scale, tint, surface):
        """Cor, normal e LayerInfo de um material do GLB, com os bytes das imagens dele."""
        def read_image(raw, mode='RGB'):
            if raw is None:
                return None
            with Image.open(io.BytesIO(raw)) as img:
                return np.asarray(img.convert(mode), dtype=np.float32) / 255.0

        srgb_tint = (np.asarray(base_color[:3], dtype=np.float32) if tint is None
                     else bake.linear_to_srgb(np.asarray(tint, dtype=np.float32)))
        color_tile = np.empty((TILE, TILE, 4), dtype=np.uint8)
        normal_tile = np.empty((TILE, TILE, 4), dtype=np.uint8)
        is_cutout = cutoff > 0.0

        mr_img = read_image(rough_image)
        if mr_img is not None:
            mr_small = _resize_rgb_f32(mr_img, (TILE, TILE))
            rough_map = np.clip(mr_small[..., 1] * roughness, 0.0, 1.0)
            metal_map = np.clip(mr_small[..., 2] * metallic, 0.0, 1.0)
            rough_const = float(rough_map.mean())
        else:
            rough_const = float(np.clip(roughness, 0.0, 1.0))
            rough_map = np.full((TILE, TILE), rough_const, dtype=np.float32)
            metal_map = np.full((TILE, TILE), np.clip(metallic, 0.0, 1.0), dtype=np.float32)

        base_img = read_image(color_image, 'RGBA' if is_cutout else 'RGB')
        if base_img is not None:
            if is_cutout:
                alpha_raw = base_img[..., 3] * float(base_color[3])
                rgb_dilated, _ = _dilate_masked_rgb(base_img[..., :3], alpha_raw > 0.1, iterations=6)
                srgb = _resize_rgb_f32(rgb_dilated, (TILE, TILE))
                alpha_small = _preserve_alpha_coverage(alpha_raw, _resize_channel_box(alpha_raw, (TILE, TILE)), cutoff)
                lin = bake.srgb_to_linear(srgb) * bake.srgb_to_linear(srgb_tint)
                color_tile[..., :3] = bake.unorm8(bake.linear_to_srgb(lin))
                color_tile[..., 3] = bake.unorm8(alpha_small)
            else:
                srgb = _resize_rgb_f32(base_img, (TILE, TILE))
                lin = bake.srgb_to_linear(srgb) * bake.srgb_to_linear(srgb_tint)
                color_tile[..., :3] = bake.unorm8(bake.linear_to_srgb(lin))
                color_tile[..., 3] = bake.unorm8(rough_map)
        else:
            color_tile[..., :3] = bake.unorm8(srgb_tint)
            color_tile[..., 3] = bake.unorm8(np.float32(base_color[3] if is_cutout else rough_const))

        nrm_img = read_image(normal_image)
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
        rough_u8 = int(round(np.clip(rough_const, 0.0, 1.0) * 255.0))
        return color_tile, normal_tile, (cutoff_u8, cutoff_u8, rough_u8, surface)

    def register_raw(self, color_tile, normal_tile, key, name='raw'):
        if key in self.by_key:
            return self.by_key[key]
        rough_u8 = int(color_tile[..., 3].mean())
        return self._add_layer(self._compressed(color_tile, normal_tile, (0, 0, rough_u8, surface_of(name))), name, key)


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


@functools.cache
def build_character_guid_map(chars_dir):
    """Indexa GUID -> Path na pasta de materiais do personagem, para resolver os .mat."""
    guid_map = {}
    pat = re.compile(r'^guid:\s*([0-9a-f]{32})\s*$', re.MULTILINE)
    if chars_dir.exists():
        for meta in chars_dir.rglob('*.meta'):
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


def resolve_character_material(char_id, glb, mat_idx, mat_name, folder, bank, deps, *,
                               materials_hint='', file_stem='', relief=None):
    """Resolve material de um personagem sem nomes fixos, com fallback PBR embutido no GLB.
    `folder` é a pasta do GLB: os .mat ficam em `materiais/` e as texturas ao lado dele."""
    prefix, sep, part = mat_name.partition('_')
    if not sep:
        prefix, part = '', mat_name
    chars_dir = folder / 'materiais'
    if hasattr(deps, 'watch'):
        for suffix in ('base', 'normal', 'mask'):
            deps.watch(folder / f'{mat_name}_{suffix}.png')
    guid_map = build_character_guid_map(chars_dir)
    res_dir = (_find_char_dir(chars_dir, materials_hint)
               or _find_char_dir(chars_dir, file_stem)
               or _find_char_dir(chars_dir, char_id)
               or _find_char_dir(chars_dir, prefix))

    def from_mat(mat_file, part_kind, surface, albedo_override='', metallic_override=None, relief=None):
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
            surface=surface,
            relief=relief,
        )
        return layer, ao, part_kind

    if res_dir is not None:
        if part.startswith('Iris') and (res_dir / 'Eyes.mat').is_file():
            return from_mat(res_dir / 'Eyes.mat', 'protected', EYE)
        if part == 'Lashes' and (res_dir / 'Eyelashes.mat').is_file():
            return from_mat(res_dir / 'Eyelashes.mat', 'cutout_lashes', MATTE)
        if part.startswith('Strands'):
            bun_mat = _find_shared_mat(res_dir, 'Bun.mat') or _find_shared_mat(chars_dir, 'Bun.mat')
            if bun_mat is not None:
                return from_mat(bun_mat, 'cutout_hair', HAIR)
        if part.endswith('_Hair'):
            own_bun = _find_shared_mat(res_dir, 'Bun.mat')
            if own_bun is not None:
                return from_mat(own_bun, 'cutout_hair', HAIR)
            if (res_dir / 'Hair.mat').is_file():
                return from_mat(res_dir / 'Hair.mat', 'cutout_hair', HAIR)
        if part.endswith('_Face'):
            base = folder / f'{mat_name}_base.png'
            if base.is_file() and (res_dir / 'Skin.mat').is_file():
                return from_mat(res_dir / 'Skin.mat', 'protected', SKIN, albedo_override=base, metallic_override=0.0,
                                relief=relief)
    if part in SOLID_FINISHES:
        rgb, rough, metal = SOLID_FINISHES[part]
        layer, ao = bank.register_solid(rgb, rough, metal, name=mat_name)
        return layer, ao, 'opaque_body'

    base = folder / f'{mat_name}_base.png'
    normal = folder / f'{mat_name}_normal.png'
    mask = folder / f'{mat_name}_mask.png'
    mat_spec = (glb.data.get('materials') or ())[mat_idx] if mat_idx is not None else {}
    # Recorte declarado no GLB (MASK) fica com a textura embutida, mesmo com PNG solto ao lado.
    masked = mat_spec.get('alphaMode') == 'MASK'
    if base.is_file() and not masked:
        metallic_override = 0.0 if part in NON_METALLIC_GARMENTS else None
        layer, ao = bank.register_textures(
            albedo_path=base,
            normal_path=normal if normal.is_file() else '',
            mask_path=mask if mask.is_file() else '',
            metallic_override=metallic_override,
            smoothness=0.28,
            name=mat_name,
            relief=relief,
        )
        return layer, ao, 'opaque_body'

    layer, ao = bank.register_embedded_gltf(glb, mat_idx, name=mat_name, relief=relief)
    return layer, ao, 'cutout_hair' if masked else 'opaque_body'


def compute_soles(vertices, legs, parents, bind):
    floor = float(vertices['position'][:, 1].min())
    skin, position = vertices['joint'][:, 0], vertices['position']
    low = position[:, 1] < floor + 0.04
    soles = []
    for _, shin, foot in legs:
        shoe = position[low & (skin == foot)]
        # Há calçado em que o osso do pé só leva o peito do pé: o salto vai com a canela e a sola, com os dedos.
        heel = position[low & (skin == shin)]
        toe = position[low & np.isin(skin, [joint for joint, parent in enumerate(parents) if parent == foot])]
        if len(shoe) >= 2 or len(heel) == 0 or len(toe) == 0:
            if len(shoe) < 2:
                shoe = position[skin == foot]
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


def _bone_key(name):
    """Parte e lado de um osso: 'mixamorig:LeftUpLeg', 'DEF-upleg.L.001' e 'upleg_l' dão ('upleg', 'l')."""
    words = [word.lower() for word in re.findall(r'[A-Z]+(?![a-z])|[A-Z]?[a-z]+', name.rsplit(':', 1)[-1])]
    side = next((BONE_SIDES[word] for word in words if word in BONE_SIDES), '')
    return ''.join(word for word in words if word not in BONE_SIDES and word not in BONE_PREFIXES), side


def _swing(a, b):
    """Menor giro que leva a direção `a` ao vetor unitário `b`."""
    size = np.linalg.norm(a)
    if size < 1e-6:
        return np.eye(3)
    a = a / size
    x, y, z = np.cross(a, b)
    skew = np.array(((0, -z, y), (z, 0, -x), (-y, x, 0)))
    return np.eye(3) + skew + skew @ skew / (1 + a @ b)


_REQUIRED_BONE_LABELS = (
    ('hips', '', 'quadril', 'o'),
    ('head', '', 'cabeça', 'a'),
    ('thigh', 'l', 'coxa esquerda', 'a'),
    ('shin', 'l', 'canela esquerda', 'a'),
    ('foot', 'l', 'pé esquerdo', 'o'),
    ('upper_arm', 'l', 'braço esquerdo', 'o'),
    ('forearm', 'l', 'antebraço esquerdo', 'o'),
    ('hand', 'l', 'mão esquerda', 'a'),
    ('thigh', 'r', 'coxa direita', 'a'),
    ('shin', 'r', 'canela direita', 'a'),
    ('foot', 'r', 'pé direito', 'o'),
    ('upper_arm', 'r', 'braço direito', 'o'),
    ('forearm', 'r', 'antebraço direito', 'o'),
    ('hand', 'r', 'mão direita', 'a'),
)


def diagnose_skeleton(names, parents, bind):
    """Diagnostica ossos e hierarquia de um esqueleto humanoide com mensagens em português."""
    found, last = {}, {}
    for joint, name in enumerate(names):
        key = _bone_key(name)
        found.setdefault(key, joint)
        last[key] = joint

    def bone(part, side=''):
        return next((found[name, side] for name in BONES[part] if (name, side) in found), None)

    def chain(top, bottom):
        """Juntas abaixo de `top` até `bottom`; vazia se uma não leva à outra."""
        path = []
        while bottom not in (top, -1):
            path.append(bottom)
            bottom = parents[bottom]
        return path[::-1] if bottom == top else []

    hips, head = bone('hips'), bone('head')
    if head is None:
        head = last.get(('spine', ''))  # No Rigify, a coluna numerada vai do quadril à cabeça.
    limbs = {side: [bone(part, side) for part in ('thigh', 'shin', 'foot', 'upper_arm', 'forearm', 'hand')]
             for side in 'lr'}

    resolved = {('hips', ''): hips, ('head', ''): head}
    for side in 'lr':
        for part, joint in zip(('thigh', 'shin', 'foot', 'upper_arm', 'forearm', 'hand'), limbs[side]):
            resolved[(part, side)] = joint

    found_list, missing_list, problems = [], [], []
    for part, side, label, art in _REQUIRED_BONE_LABELS:
        joint = resolved[(part, side)]
        if joint is None:
            missing_list.append(label)
            problems.append(f'falta {art} {label}')
        else:
            found_list.append({'papel': label, 'osso': names[joint]})

    if missing_list:
        return {'valid': False, 'found': found_list, 'missing': missing_list, 'problems': problems, 'skeleton': None}

    trunk = [a for a, b in zip(chain(hips, limbs['l'][3]), chain(hips, limbs['r'][3])) if a == b]
    if trunk:
        found_list.append({'papel': 'coluna', 'osso': names[trunk[-1]]})
    else:
        problems.append('falta a coluna ligando o quadril aos braços')

    neck = chain(trunk[-1], head) if trunk else []
    if trunk and not neck:
        problems.append('a cabeça não está ligada à coluna')
    elif len(neck) > 1:
        found_list.append({'papel': 'pescoço', 'osso': names[neck[-2]]})

    for side, masc, fem in (('l', 'esquerdo', 'esquerda'), ('r', 'direito', 'direita')):
        thigh, shin, foot, upper, fore, hand = limbs[side]
        if not chain(hips, thigh):
            problems.append(f'a coxa {fem} não está ligada ao quadril')
        if parents[shin] != thigh:
            problems.append(f'a canela {fem} não é filha da coxa {fem}')
        if parents[foot] != shin:
            problems.append(f'o pé {masc} não é filho da canela {fem}')
        if not chain(upper, fore):
            problems.append(f'o antebraço {masc} não está ligado ao braço {masc}')
        if not chain(fore, hand):
            problems.append(f'a mão {fem} não está ligada ao antebraço {masc}')
        if trunk and len(shoulder := chain(trunk[-1], upper)) > 1:
            found_list.append({'papel': f'clavícula {fem}', 'osso': names[shoulder[-2]]})
        toe = bone('toe', side)
        if toe is not None and chain(foot, toe):
            found_list.append({'papel': f'ponta do pé {masc}', 'osso': names[toe]})

    if problems:
        return {'valid': False, 'found': found_list, 'missing': missing_list, 'problems': problems, 'skeleton': None}

    rest = np.linalg.inv(bind)
    at = rest[:, :3, 3]
    used, turns = {'Hips': hips, 'Head': head}, {}
    if len(neck) > 1:
        used['Neck'] = neck[-2]
    # A coluna da base tem quatro juntas; a última é sempre o peito.
    count = min(len(trunk), 4)
    for k in range(1, count + 1):
        used[('Chest', 'Chest2', 'Chest3', 'Chest4')[round(4 * k / count) - 1]] = trunk[round(len(trunk) * k / count) - 1]
    order = 'lr' if at[limbs['l'][0], 0] > at[limbs['r'][0], 0] else 'rl'
    for side, label, out in zip(order, ('Left', 'Right'), (1., -1.)):
        thigh, shin, foot, upper, fore, hand = limbs[side]
        used |= {f'{label}Hip': thigh, f'{label}Knee': shin, f'{label}Ankle': foot,
                 f'{label}Shoulder': upper, f'{label}Elbow': fore, f'{label}Wrist': hand}
        if len(shoulder := chain(trunk[-1], upper)) > 1:
            used[f'{label}Collar'] = shoulder[-2]
        for (first, second, third), way in (((upper, fore, hand), (out, 0, 0)), ((thigh, shin, foot), (0, -1, 0))):
            turns[first] = _swing(at[second] - at[first], np.array(way))
            turns[second] = _swing(turns[first] @ (at[third] - at[second]), np.array(way)) @ turns[first]
        turns[hand] = turns[fore]
        toe = bone('toe', side)
        if toe is not None and chain(foot, toe):
            used[f'{label}Toe'] = toe
            turns[foot] = turns[toe] = _swing((at[toe] - at[foot]) * (1, 0, 1), np.array((0, 0, 1)))
    table = []
    for name in actor_motion.JOINTS:
        joint = used.get(name)
        table.append((UNMAPPED, (0., 0., 0., 1.)) if joint is None else
                     (joint, actor_motion._matrix_quats(turns.get(joint, np.eye(3)) @ rest[joint, :3, :3])))
    skeleton = ([hips, trunk[0], trunk[-1], head], [limbs[side][:3] for side in order], table)
    return {'valid': True, 'found': found_list, 'missing': missing_list, 'problems': [], 'skeleton': skeleton}


def map_skeleton(names, parents, bind):
    """Marcos, pernas e mapa de movimento de um esqueleto humanoide; None se faltar alguma parte.

    O mapa tem, para cada junta de actor_motion.JOINTS, a junta do modelo e a correção que, com a base
    em pose de T, deixa o modelo em pose de T. O lado sai da posição, e não do nome: esquerda é +X, e há
    modelos com os lados trocados.
    """
    return diagnose_skeleton(names, parents, bind)['skeleton']


def _animation_span(glb, anim):
    starts, stops, bad_interp = [], [], set()
    for sampler in anim.get('samplers', ()):
        method = sampler.get('interpolation', 'LINEAR')
        if method not in ('LINEAR', 'STEP'):
            bad_interp.add(method)
        times = glb.accessor(sampler['input'])[:, 0]
        if len(times):
            starts.append(float(times.min()))
            stops.append(float(times.max()))
    if not starts:
        return None, None, bad_interp
    return min(starts), max(stops), bad_interp


def _inspect_animations(glb, model_node_names=None, warn=None):
    import species_mesh

    items = []
    for idx, anim in enumerate(glb.data.get('animations', ())):
        name = (anim.get('name') or '').strip()
        if not name:
            continue
        start, stop, bad_interp = _animation_span(glb, anim)
        if start is None:
            continue
        duration = max(0.0, stop - start)
        if bad_interp and warn is not None:
            methods = ', '.join(sorted(bad_interp))
            warn.append(f"O clipe '{name}' usa interpolação {methods}; exporte com LINEAR ou STEP.")
        entry = {
            'nome': name,
            'duracao': round(duration, 3),
            'papel_sugerido': actor_motion.auto_match_clip(name),
        }
        if model_node_names is not None:
            nodes = glb.data.get('nodes', ())
            compatible = False
            for channel in anim.get('channels', ()):
                target = channel.get('target', {}).get('node')
                kind = channel.get('target', {}).get('path')
                if target is None or kind not in species_mesh.CHANNELS or not (0 <= target < len(nodes)):
                    continue
                if nodes[target].get('name', '') in model_node_names:
                    compatible = True
                    break
            entry['compativel'] = compatible
        items.append(entry)
    return items


def inspect_glb_character(glb_path, clips_path=None):
    """Inspeciona um GLB de personagem sem gravar nada e relata ossos, medidas, materiais e clipes."""
    glb_path = Path(glb_path).resolve()
    result = {
        'valido': False,
        'ossos_achados': [],
        'ossos_faltando': [],
        'problemas': [],
        'altura': 0.0,
        'raio': 0.0,
        'triangulos': 0,
        'materiais_sem_textura': [],
        'clipes': [],
        'clipes_externos': [],
        'papeis_automaticos': actor_motion.auto_role_names(),
        'avisos': [],
    }
    try:
        glb = SourceGlb(glb_path)
    except (OSError, ValueError, KeyError, IndexError) as error:
        result['problemas'].append(str(error))
        return result

    used_ext = glb.data.get('extensionsUsed') or ()
    if used_ext:
        result['avisos'].append(f"Extensões opcionais declaradas: {', '.join(used_ext)}.")

    nodes, tree = glb.data.get('nodes', ()), hierarchy(glb)
    skins = glb.data.get('skins') or ()
    skin_nodes = [idx for idx in tree if 'skin' in nodes[idx]]
    mesh_nodes = skin_nodes if skin_nodes else [idx for idx in tree if 'mesh' in nodes[idx]]

    # Medidas e materiais a partir das malhas, mesmo que o esqueleto esteja incompleto.
    all_pos, tri_count, missing_tex = [], 0, []
    seen_mats = set()
    materials = glb.data.get('materials') or ()
    for node_id in mesh_nodes:
        mesh_spec = glb.data['meshes'][nodes[node_id]['mesh']]
        for prim in mesh_spec.get('primitives', ()):
            attrs = prim.get('attributes', {})
            if 'POSITION' in attrs:
                try:
                    pos = glb.accessor(attrs['POSITION']).astype(np.float32)
                    if len(pos):
                        all_pos.append(pos)
                    tri_count += len(primitive_faces(glb, prim))
                except (ValueError, KeyError, IndexError):
                    pass
            mat_idx = prim.get('material')
            if mat_idx is not None and 0 <= mat_idx < len(materials) and mat_idx not in seen_mats:
                seen_mats.add(mat_idx)
                mat_spec = materials[mat_idx]
                mat_name = mat_spec.get('name', f'material-{mat_idx}')
                pbr = mat_spec.get('pbrMetallicRoughness', {})
                has_glb_tex = 'baseColorTexture' in pbr
                has_side_tex = (glb_path.parent / f'{mat_name}_base.png').is_file() or (
                    glb_path.parent / f'{mat_name}.mat').is_file()
                if not has_glb_tex and not has_side_tex:
                    missing_tex.append(mat_name)
    result['triangulos'] = int(tri_count)
    result['materiais_sem_textura'] = missing_tex
    floor_est = 0.0
    if all_pos:
        joined_pos = np.concatenate(all_pos, axis=0)
        floor_est = float(joined_pos[:, 1].min())
        result['altura'] = round(float(max(0.0, float(joined_pos[:, 1].max()) - floor_est)), 3)
        radii = np.hypot(joined_pos[:, 0], joined_pos[:, 2])
        result['raio'] = round(float(np.clip(np.percentile(radii, 95) if len(radii) else 0.25, 0.10, 1.50)), 3)

    problems = result['problemas']
    skel_valid = False
    model_node_names = {nodes[idx].get('name', '') for idx in tree if nodes[idx].get('name')}
    if not skins or not skin_nodes:
        problems.append('o modelo não possui esqueleto (skin)')
    else:
        skin_idx = nodes[skin_nodes[0]]['skin']
        if not isinstance(skin_idx, int) or not (0 <= skin_idx < len(skins)):
            problems.append('referência de esqueleto (skin) inválida')
        else:
            skin = skins[skin_idx]
            source = skin.get('joints') or []
            if not source:
                problems.append('o esqueleto (skin) não lista ossos')
            elif len(source) > MAX_JOINTS:
                problems.append(f'o esqueleto tem {len(source)} ossos; o limite é {MAX_JOINTS}')
            elif 'inverseBindMatrices' not in skin:
                problems.append('matrizes de vinculação inversa (inverseBindMatrices) ausentes')
            else:
                binds_raw = glb.inverse_binds(skin).astype(np.float64)
                if len(binds_raw) != len(source):
                    problems.append(
                        f'matrizes de vinculação inversa incompatíveis ({len(binds_raw)} matrizes para {len(source)} ossos)'
                    )
                else:
                    missing_weights = False
                    for node_id in skin_nodes:
                        mesh_spec = glb.data['meshes'][nodes[node_id]['mesh']]
                        for prim in mesh_spec.get('primitives', ()):
                            attrs = prim.get('attributes', {})
                            if 'JOINTS_0' not in attrs or 'WEIGHTS_0' not in attrs:
                                missing_weights = True
                                break
                    if missing_weights:
                        problems.append('a malha não possui pesos de esqueleto (JOINTS_0/WEIGHTS_0)')

                    joints = [idx for idx in tree if idx in source]
                    remap = {nid: i for i, nid in enumerate(joints)}
                    joint_names = [nodes[nid].get('name', '') for nid in joints]
                    if joints:
                        root_joint_node = next(nid for nid in joints if tree[nid][0] not in remap)
                        rig_parent = tree[root_joint_node][0]
                        rig_world = tree[rig_parent][1] if rig_parent != -1 else np.eye(4, dtype=np.float64)
                        rig_scales = np.linalg.norm(rig_world[:3, :3], axis=0)
                        if not np.allclose(rig_scales, rig_scales[0], rtol=1e-3, atol=1e-4):
                            problems.append(
                                f'escala não uniforme no nó raiz do rig: [{rig_scales[0]:.5g}, {rig_scales[1]:.5g}, {rig_scales[2]:.5g}]'
                            )
                        rig_scale = float(rig_scales[0])
                        if rig_scale <= 1e-6 or not np.allclose(rig_world[:3, :3] / rig_scale, np.eye(3), atol=1e-3):
                            problems.append('rotação ou escala inválida no nó raiz do rig')
                        parents = []
                        bind = np.empty((len(joints), 4, 4), dtype=np.float64)
                        for i, nid in enumerate(joints):
                            par, world = tree[nid]
                            parents.append(remap.get(par, -1))
                            w_norm = np.eye(4, dtype=np.float64)
                            w_norm[:3, :3] = world[:3, :3] / (rig_scale if rig_scale > 1e-6 else 1.0)
                            w_norm[:3, 3] = world[:3, 3]
                            try:
                                bind[i] = np.linalg.inv(w_norm)
                            except np.linalg.LinAlgError:
                                bind[i] = np.eye(4, dtype=np.float64)
                                problems.append(f"matriz inválida no osso '{nodes[nid].get('name', i)}'")
                            raw_inv = binds_raw[source.index(nid)]
                            err = float(np.max(np.abs(world @ raw_inv - np.eye(4))))
                            if err > 2e-3:
                                problems.append(
                                    f"matriz de vinculação inversa incompatível no osso '{nodes[nid].get('name', i)}' (erro={err:.5f})"
                                )
                        diag = diagnose_skeleton(joint_names, parents, bind)
                        result['ossos_achados'] = diag['found']
                        result['ossos_faltando'] = diag['missing']
                        problems.extend(diag['problems'])
                        if diag['valid'] and not problems:
                            skel_valid = True
                            # Refina altura e raio usando o piso real da sola dos pés quando disponível.
                            if all_pos and not missing_weights:
                                try:
                                    v_list = []
                                    for node_id in skin_nodes:
                                        mesh_spec = glb.data['meshes'][nodes[node_id]['mesh']]
                                        for prim in mesh_spec.get('primitives', ()):
                                            attrs = prim.get('attributes', {})
                                            pos = glb.accessor(attrs['POSITION']).astype(np.float32)
                                            v = np.zeros(len(pos), dtype=VERTEX)
                                            v['position'] = pos
                                            remapped = np.asarray([remap[j] for j in source], dtype=np.int32)[glb.accessor(attrs['JOINTS_0'])]
                                            v['joint'], v['weight'] = quantize_weights_batch(remapped, glb.accessor(attrs['WEIGHTS_0']), len(joints))
                                            v_list.append(v)
                                    all_v = np.concatenate(v_list, axis=0)
                                    floor, _ = compute_soles(all_v, diag['skeleton'][1], parents, bind)
                                    h, r = compute_default_dimensions(all_v, floor)
                                    result['altura'] = round(h, 3)
                                    result['raio'] = round(r, 3)
                                except (ValueError, KeyError, IndexError) as error:
                                    result['avisos'].append(f'Não foi possível medir a sola dos pés: {error}.')

    result['clipes'] = _inspect_animations(glb, warn=result['avisos'])
    if clips_path is not None:
        try:
            clip_glb = SourceGlb(Path(clips_path).resolve())
            result['clipes_externos'] = _inspect_animations(clip_glb, model_node_names=model_node_names, warn=result['avisos'])
        except (OSError, ValueError, KeyError, IndexError) as error:
            result['avisos'].append(f'Falha ao ler arquivo de clipes: {error}')

    if missing_tex:
        result['avisos'].append(f"Materiais sem textura de cor: {', '.join(missing_tex)}.")
    if tri_count > NEAR_TRIANGLES:
        result['avisos'].append(f'Malha pesada: {tri_count} triângulos (recomendado até {NEAR_TRIANGLES}).')
    if result['altura'] > 0 and (result['altura'] < 0.5 or result['altura'] > 3.0):
        result['avisos'].append(f"Altura incomum: {result['altura']:.2f} m (esperado entre 0,5 m e 3,0 m).")

    result['valido'] = skel_valid and not problems
    return result


def animation_prefix(directory, candidates):
    """Primeiro candidato não vazio com ao menos um clipe residente em `directory`; sem ele, ''."""
    for prefix in candidates:
        if prefix and any((directory / f'{prefix}_{clip}{actor_motion.SUFFIX}').is_file()
                          for clip in actor_motion.RESIDENT_CLIPS):
            return prefix
    return ''


def _sampled_clips(files, directory, joint_names, parents, rest, motion_bin=None):
    """actor_motion.clips pelo cache, clipe a clipe: trocar um arquivo refaz só o clipe dele."""
    result = []
    for clip, name in files:
        def create():
            [(duration, frames, loop)] = actor_motion.clips(
                [(clip, name)], directory, joint_names, parents, rest, motion_bin=motion_bin)
            return frames, np.array((duration, loop), dtype='<f8')

        frames, (duration, loop) = _kept(
            'clipe', (clip, Path(directory) / name, joint_names, parents, rest, motion_bin), create)
        result.append((float(duration), frames, bool(loop)))
    return result


def sample_resident_clips(anim_prefix, motion_dir, joint_names, parents, rest_unscaled, rig_scale, rig_trans, deps):
    """Amostra os clipes residentes que existem, na ordem de RESIDENT_CLIPS, já em metros.
    Sem `idle`, o primeiro da lista é `repouso`: a pose de repouso, parada."""
    directory = Path(motion_dir).resolve()
    present = [clip for clip in actor_motion.RESIDENT_CLIPS
               if anim_prefix and (directory / f'{anim_prefix}_{clip}{actor_motion.SUFFIX}').is_file()]
    files = [(clip, f'{anim_prefix}_{clip}{actor_motion.SUFFIX}') for clip in present]
    deps.update((directory / name).resolve() for _, name in files)

    sampled = _sampled_clips(files, directory, joint_names, parents, rest_unscaled)
    result = [(clip, duration, frames, loop)
              for (clip, _), (duration, frames, loop) in zip(files, sampled, strict=True)]
    if 'idle' not in present:
        result.insert(0, ('repouso', *actor_motion.rest_clip(joint_names, parents, rest_unscaled)))
    for _, _, frames, _ in result:
        frames[:, :, :3] *= rig_scale
        frames[:, np.asarray(parents) == -1, :3] += rig_trans
    return result


def extract_gltf_morphs(glb, mesh_spec, prim, vertex_count):
    """Combina morph targets glTF (extras.targetNames) nos canais de MORPH_CHANNELS."""
    deltas = still(vertex_count)
    target_names = mesh_spec.get('extras', {}).get('targetNames')
    targets = prim.get('targets')
    if not target_names or not targets:
        return deltas
    by_name = dict(zip(target_names, targets, strict=True))
    for ch, shapes in enumerate(MORPH_CHANNELS):
        for tname, amount in shapes.items():
            tg = by_name.get(tname)
            if tg is None:
                continue
            if 'POSITION' in tg:
                deltas[:, ch, 0] += amount * glb.accessor(tg['POSITION']).astype('<f4')
            if 'NORMAL' in tg:
                deltas[:, ch, 1] += amount * glb.accessor(tg['NORMAL']).astype('<f4')
    return deltas


def _reduced(mesh, target_verts, joint_count, *cells):
    """reduce_opaque_to_target de uma peça só, pelo cache."""
    if len(mesh.vertices) <= target_verts:
        return mesh
    [result] = _kept_meshes('redução', [mesh], (target_verts, joint_count, cells), lambda meshes: [
        reduce_opaque_to_target(meshes[0], target_verts, joint_count, *cells)])
    return result


def build_character_lods(parts_by_kind, joint_count, lod0_body_target=130000, lod1_body_target=3500,
                         lod1_hair_fraction=0.15):
    """Constrói LOD0 e LOD1 preservando rosto/cabelo/corpos limpos no LOD0 e enxugando o LOD1."""
    settings = joint_count, lod0_body_target, lod1_body_target, lod1_hair_fraction
    labels, kinds, meshes = zip(*parts_by_kind)
    near, far = _kept_meshes('lods', meshes, (kinds, settings), lambda local: _character_lods(
        list(zip(labels, kinds, local, strict=True)), *settings))
    return near, far


def _character_lods(parts_by_kind, joint_count, lod0_body_target, lod1_body_target, lod1_hair_fraction):
    lod0_parts = []
    lod1_parts = []
    for label, kind, mesh in parts_by_kind:
        if kind == 'opaque_body':
            if len(mesh.vertices) > lod0_body_target:
                before_v, before_t = len(mesh.vertices), len(mesh.faces)
                m0 = _reduced(mesh, lod0_body_target, joint_count)
                print(f'  {label}: LOD0 corpo reduzido {before_v}v/{before_t}t -> {len(m0.vertices)}v/{len(m0.faces)}t')
            else:
                m0 = mesh
            lod0_parts.append(m0)
            m1 = _reduced(
                m0, min(lod1_body_target, max(500, int(len(m0.vertices) * 0.18))), joint_count,
                (0.008, 0.012, 0.018, 0.026, 0.036, 0.048, 0.064, 0.085),
            )
            lod1_parts.append(strip_morphs(m1))
        elif kind == 'protected':
            lod0_parts.append(mesh)
            if len(mesh.vertices) > 5000:
                m1 = _reduced(
                    strip_morphs(mesh), 2200, joint_count,
                    (0.008, 0.012, 0.017, 0.024, 0.034),
                )
                lod1_parts.append(m1)
            else:
                lod1_parts.append(strip_morphs(mesh))
        elif kind == 'cutout_hair':
            lod0_parts.append(mesh)
            lod1_parts.append(decimate_cutout_by_area(mesh, lod1_hair_fraction))
        elif kind in ('cutout_lashes', 'mouth'):
            lod0_parts.append(mesh)
            # Cílios e dentes omitidos no LOD1 (distância >= 6.5 m).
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


def _catalog_species(entry, where, seen_ids):
    ident = entry.get('species')
    if not isinstance(ident, str) or not species_schema.ID_RE.fullmatch(ident):
        raise ValueError(f"{where}: a criatura precisa citar uma espécie em 'species' ({ident!r}).")
    try:
        creatures = project.CREATURES
    except Invalid:
        return None
    path = creatures / f'{ident}.json'
    if not path.is_file():
        return None
    if ident in seen_ids:
        raise ValueError(f"{where}: identificador de personagem duplicado: '{ident}'.")
    seen_ids.add(ident)
    species = species_schema.validate(json.loads(path.read_text(encoding='utf-8')))
    if species['id'] != ident:
        raise ValueError(f"{path}: o id {species['id']!r} não confere com o nome do arquivo.")
    return {'id': ident, 'name': species['nome'], 'kind': KIND_CREATURE, 'file': path, 'species': species}


def _validate_catalog_entry(entry, where, catalog_path, seen_ids, *, require_kind=False):
    if not isinstance(entry, dict):
        raise ValueError(f'{where}: entrada inválida no catálogo de personagens (esperado objeto JSON).')
    if require_kind and entry.get('kind') == 'creature':
        return _catalog_species(entry, where, seen_ids)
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
    glb_path = cast.locate(raw_file, catalog_path).resolve()
    if not glb_path.is_file():
        raise ValueError(f"Personagem '{char_id}': arquivo de modelo não encontrado: {glb_path}")
    kind = KIND_CHARACTER
    outfit = None
    if require_kind:
        raw_kind = entry.get('kind')
        if raw_kind not in EXTRA_KINDS:
            raise ValueError(f"Modelo extra '{char_id}': campo 'kind' inválido ({raw_kind!r}; "
                             f"use 'creature' ou 'player').")
        kind = EXTRA_KINDS[raw_kind]
        if kind == KIND_PLAYER:
            raw_outfit = entry.get('outfit')
            if not isinstance(raw_outfit, str) or not raw_outfit.strip():
                raise ValueError(f"Modelo extra '{char_id}': jogador precisa de 'outfit' (roupa .npz ao lado do catálogo).")
            outfit = (catalog_path.parent / raw_outfit.strip()).resolve()
            if not outfit.is_file():
                raise ValueError(f"Modelo extra '{char_id}': roupa não encontrada: {outfit}")
    outfit_mask_smoothness = entry.get('outfit_mask_smoothness', {})
    if ('outfit_mask_smoothness' in entry and kind != KIND_PLAYER or
            not isinstance(outfit_mask_smoothness, dict) or
            not all(isinstance(mask, str) and mask.strip() and type(scale) in (int, float) and 0 <= scale <= 1
                    for mask, scale in outfit_mask_smoothness.items())):
        raise ValueError(f"Personagem '{char_id}': 'outfit_mask_smoothness' só vale para o jogador e liga caminhos de máscara da roupa a fatores de 0 a 1.")
    height = entry.get('height')
    if height is not None and (type(height) not in (int, float) or not math.isfinite(height) or height <= 0):
        raise ValueError(f"Personagem '{char_id}': altura padrão inválida ({height!r}).")
    radius = entry.get('radius')
    if radius is not None and (type(radius) not in (int, float) or not math.isfinite(radius) or radius <= 0):
        raise ValueError(f"Personagem '{char_id}': raio padrão inválido ({radius!r}).")
    view = entry.get('view')
    if view is not None:
        if kind != KIND_PLAYER or not isinstance(view, str) or not view.strip():
            raise ValueError(f"Personagem '{char_id}': 'view' é do jogador e aponta um modelo de vista (.npz).")
        view = cast.locate(view.strip(), catalog_path).resolve()
        if not view.is_file():
            raise ValueError(f"Modelo extra '{char_id}': modelo de vista não encontrado: {view}")
    materials_hint = entry.get('materials', '')
    if not isinstance(materials_hint, str):
        raise ValueError(f"Personagem '{char_id}': campo opcional 'materials' deve ser texto.")
    animations_hint = entry.get('animations', '')
    if not isinstance(animations_hint, str):
        raise ValueError(f"Personagem '{char_id}': campo opcional 'animations' deve ser texto.")
    # Quanto as expressões enrugam o rosto; criança enruga pouco.
    wrinkles = entry.get('wrinkles', 1)
    if type(wrinkles) not in (int, float) or not 0 <= wrinkles <= 1:
        raise ValueError(f"Personagem '{char_id}': campo opcional 'wrinkles' deve ser número de 0 a 1.")
    moves_like = entry.get('moves_like')
    if moves_like is not None and (not isinstance(moves_like, str) or not moves_like.strip()):
        raise ValueError(f"Personagem '{char_id}': campo opcional 'moves_like' deve ser o id de outro personagem.")
    parsed_clips = {}
    if 'clips' in entry:
        if require_kind:
            raise ValueError(f"Modelo extra '{char_id}': campo 'clips' só vale para personagens.")
        raw_clips = entry['clips']
        if not isinstance(raw_clips, dict):
            raise ValueError(f"Personagem '{char_id}': campo opcional 'clips' deve ser um objeto.")
        valid_roles = ', '.join(actor_motion.role_label(k) for k, *_ in actor_motion.CLIP_ROLES)
        for raw_role, spec in raw_clips.items():
            role = actor_motion.resolve_role(raw_role)
            if role is None:
                raise ValueError(f"Personagem '{char_id}': papel de clipe desconhecido ({raw_role!r}). "
                                 f"Use um de: {valid_roles}.")
            if isinstance(spec, str):
                if not spec.strip():
                    raise ValueError(f"Personagem '{char_id}': nome de clipe vazio para '{raw_role}'.")
                parsed_clips[role] = spec.strip()
            elif isinstance(spec, dict):
                raw_clip_file = spec.get('file')
                raw_clip_name = spec.get('clip')
                if (set(spec) != {'file', 'clip'} or not isinstance(raw_clip_file, str) or not raw_clip_file.strip()
                        or not isinstance(raw_clip_name, str) or not raw_clip_name.strip()):
                    raise ValueError(f"Personagem '{char_id}': clipe externo de '{raw_role}' deve ter 'file' e 'clip'.")
                clip_path = cast.locate(raw_clip_file.strip(), catalog_path).resolve()
                if not clip_path.is_file():
                    raise ValueError(f"Personagem '{char_id}': arquivo de clipe não encontrado: {clip_path}")
                parsed_clips[role] = {'file': clip_path, 'clip': raw_clip_name.strip()}
            else:
                raise ValueError(f"Personagem '{char_id}': valor inválido para clipe '{raw_role}'.")
    return {
        'id': char_id,
        'name': name.strip(),
        'file': glb_path,
        'kind': kind,
        'materials': materials_hint.strip(),
        'animations': animations_hint.strip(),
        'height': float(height) if height is not None else None,
        'radius': float(radius) if radius is not None else None,
        'wrinkles': float(wrinkles),
        'moves_like': moves_like.strip() if moves_like is not None else None,
        'outfit': outfit,
        **({'outfit_mask_smoothness': outfit_mask_smoothness} if outfit_mask_smoothness else {}),
        'view': view,
        'clips': parsed_clips,
    }


def load_finishes(catalog_path=None):
    """Rugosidade dos materiais que o GLB deixa sem PBR, pelo nome do material."""
    finishes = cast.read(catalog_path)['finishes']
    if not all(type(value) in (int, float) and 0 <= value <= 1 for value in finishes.values()):
        path = project.CAST if catalog_path is None else catalog_path
        raise ValueError(f'{path}: "finishes" deve levar nomes de material a números de 0 a 1.')
    return finishes


def _held_entry(item, where, catalog_path, seen_ids):
    """Confere um aparelho de mão do catálogo."""
    if not isinstance(item, dict) or not all(isinstance(item.get(key), str) and item[key].strip()
                                             for key in ('id', 'name', 'file', 'node')):
        raise ValueError(f'{where}: aparelho precisa de id, name, file e node em texto.')
    ident = item['id']
    if ident in seen_ids:
        raise ValueError(f"{where}: identificador duplicado: '{ident}'.")
    seen_ids.add(ident)
    path = cast.locate(item['file'], catalog_path).resolve()
    if not path.is_file():
        raise ValueError(f"Aparelho '{ident}': arquivo de modelo não encontrado: {path}")
    if not any(node.get('name') == item['node'] for node in SourceGlb(path).data['nodes']):
        raise ValueError(f"Aparelho '{ident}': o nó '{item['node']}' não está em {path}.")
    if item.get('hand') not in ('left', 'right'):
        raise ValueError(f"Aparelho '{ident}': 'hand' deve ser 'left' ou 'right'.")

    def vector(source, key):
        value = source.get(key)
        if not isinstance(value, list) or len(value) != 3 or not all(
                type(v) in (int, float) and math.isfinite(v) for v in value):
            raise ValueError(f"Aparelho '{ident}': '{key}' deve ter três números.")
        if key in ('palm', 'fingers') and not any(value):
            raise ValueError(f"Aparelho '{ident}': '{key}' não pode ser nulo.")
        return value

    def clasp(source):
        close = source.get('close')
        if type(close) not in (int, float) or not 0 <= close <= 1:
            raise ValueError(f"Aparelho '{ident}': 'close' deve ser número de 0 a 1.")
        return {**{key: vector(source, key) for key in ('grip', 'palm', 'fingers')}, 'close': close}

    return {'id': ident, 'name': item['name'], 'file': path, 'node': item['node'], 'hand': item['hand'],
            'at': vector(item, 'at'), **clasp(item), 'other': clasp(item['other']) if 'other' in item else None}


def load_held(catalog_path, seen_ids):
    """Aparelhos que um personagem jogado leva na mão, da lista "held" do catálogo."""
    seen_ids = set(seen_ids)
    return [_held_entry(item, f'held[{i}]', catalog_path, seen_ids)
            for i, item in enumerate(cast.read(catalog_path)['held'])]


def load_catalog(catalog_path=None):
    """Personagens e extras do catálogo (o do projeto por padrão), com os arquivos resolvidos."""
    catalog_path = Path(project.CAST if catalog_path is None else catalog_path).resolve()
    data = cast.read(catalog_path)
    raw_chars, raw_extras = data['characters'], data['extras']
    if not raw_chars:
        raise ValueError(f'Catálogo de personagens ({catalog_path}): lista "characters" vazia.')
    seen_ids = set()
    characters = [
        _validate_catalog_entry(item, f'characters[{i}]', catalog_path, seen_ids)
        for i, item in enumerate(raw_chars)
    ]
    extras = [
        entry
        for i, item in enumerate(raw_extras)
        if (entry := _validate_catalog_entry(item, f'extras[{i}]', catalog_path, seen_ids, require_kind=True)) is not None
    ]
    for i, item in enumerate(raw_extras):
        if isinstance(item, dict) and 'moves_like' in item:
            raise ValueError(f"extras[{i}]: 'moves_like' só vale para personagens.")
    by_id = {entry['id']: entry for entry in characters}
    for entry in characters:
        donor_id = entry['moves_like']
        if donor_id is None:
            continue
        where = f"Personagem '{entry['id']}'"
        if donor_id == entry['id']:
            raise ValueError(f"{where}: 'moves_like' não pode apontar para ele mesmo.")
        if donor_id not in by_id:
            raise ValueError(f"{where}: 'moves_like' aponta para '{donor_id}', que não está em 'characters'.")
        if by_id[donor_id]['moves_like'] is not None:
            raise ValueError(f"{where}: 'moves_like' aponta para '{donor_id}', que também usa 'moves_like'.")
        entry['moves_like'] = by_id[donor_id]
    return catalog_path, characters, extras


def eye_frame(glb, skin_nodes, nodes):
    """Meio dos olhos e meia distância entre as bordas deles, em metros: mede o rosto para o relevo."""
    centers = []
    for node_id in skin_nodes:
        for prim in glb.data['meshes'][nodes[node_id]['mesh']]['primitives']:
            mat_idx = prim.get('material')
            name = glb.data['materials'][mat_idx].get('name', '') if mat_idx is not None else ''
            if surface_of(name) == EYE:
                centers.append(glb.accessor(prim['attributes']['POSITION']).astype(np.float64).mean(axis=0))
    if len(centers) < 2:
        return None
    eyes = np.asarray(centers)
    return eyes.mean(axis=0), (eyes[:, 0].max() - eyes[:, 0].min()) / 2


def open_mouth(glb, mesh_spec, prim, mesh, middle, bank):
    """Abre os lábios, que uma tira de pele emenda, e devolve também o que o rosto não tem: dentes, gengiva e língua."""
    targets = dict(zip(mesh_spec.get('extras', {}).get('targetNames') or (), prim.get('targets') or ()))
    if not {'jawOpen', 'mouthSmileLeft'} <= targets.keys():
        return mesh, None
    drop, smile = (glb.accessor(targets[name]['POSITION']).astype(np.float64) for name in ('jawOpen', 'mouthSmileLeft'))
    aside = np.array((middle, 0., 0.))
    position = mesh.vertices['position'].astype(np.float64) - aside
    travel = np.linalg.norm(drop, axis=1)
    chin = int(travel.argmax())
    lip, corner = position[chin], position[np.linalg.norm(smile, axis=1).argmax()].copy()
    corner[0] = abs(corner[0])
    faces, rim = mouth_inside.open_lips(position, mesh.faces, drop, lip, 1.5 * corner[0])
    if not len(rim):
        return mesh, None

    # A pele dá duas voltas para dentro, da borda de cada lábio, para o corte não aparecer.
    upper = travel[rim].mean(axis=1) < .3 * travel[chin]
    ends, count = rim.reshape(-1), len(position)
    normal = np.where(np.repeat(upper, 2)[:, None], (0., -1., 0.), (0., 1., 0.))
    rings, strips = [mesh.vertices], [faces]
    for fold, shade in zip(mouth_inside.flaps(position, rim, upper, corner[0] / mouth_inside.HALF_MOUTH), (.30, .08)):
        ring = mesh.vertices[ends]
        ring['position'], ring['normal'], ring['ao'] = fold.reshape(-1, 3) + aside, normal, shade
        rings.append(ring)
    start = np.arange(0, len(ends), 2)
    turns = (ends[start], ends[start + 1]), (count + start, count + start + 1), (count + len(ends) + start, count + len(ends) + start + 1)
    for (a, b), (c, d) in zip(turns, turns[1:]):
        strips += [np.stack((b, a, c), axis=1), np.stack((b, c, d), axis=1)]
    folded = Mesh(np.concatenate(rings), np.concatenate(strips).astype(np.int32),
                  np.concatenate((mesh.morph, mesh.morph[ends], mesh.morph[ends])))

    # Uma camada só serve a todos os rostos.
    color, rough = mouth_inside.paint(TILE)
    color = np.concatenate((bake.unorm8(bake.linear_to_srgb(color)), bake.unorm8(rough)[..., None]), axis=-1)
    layer = bank.register_raw(color, np.full((TILE, TILE, 4), (128, 128, 255, 0), dtype=np.uint8), ('dentes',), name='Dentes')
    pieces = []
    for place, uv, tris, shade, lower in mouth_inside.build(lip, corner):
        v = np.zeros(len(place), dtype=VERTEX)
        side = np.cross(place[tris[:, 1]] - place[tris[:, 0]], place[tris[:, 2]] - place[tris[:, 0]])
        normal = np.zeros_like(place)
        for k in range(3):
            np.add.at(normal, tris[:, k], side)
        v['position'], v['normal'], v['uv'], v['layer'], v['ao'] = place + aside, bake.unit_vectors(normal), uv, layer, shade
        v['joint'], v['weight'] = mesh.vertices['joint'][chin], mesh.vertices['weight'][chin]
        deltas = still(len(place))
        if lower:
            moved = mouth_inside.jaw(place, lip, drop[chin])
            for ch, shapes in enumerate(MORPH_CHANNELS):
                deltas[:, ch, 0] = shapes.get('jawOpen', 0) * moved
        pieces.append(Mesh(v, tris.astype(np.int32), deltas))
    return folded, join_meshes(pieces)


def mark_wrinkles(meshes, bank, frame, wrinkles):
    """Rugas de expressão: `thin` negativo na pele perto dos traços, -(zona + força), só onde `thin` ainda é 0."""
    kind = np.array([info[3] for info in bank.layer_info])
    middle, unit = frame
    for mesh in meshes:
        v = mesh.vertices
        skin = np.flatnonzero((kind[v['layer']] == SKIN) & (v['thin'] == 0))
        if not len(skin):
            continue
        place = ((v['position'][skin] - middle) / unit).astype(np.float32)
        w = face_relief.weights(place)
        zone = w.argmax(axis=1)
        force = np.minimum(.996, w.max(axis=1) * wrinkles)
        marked = force > .01
        v['thin'][skin[marked]] = -(zone[marked] + force[marked])


@dataclass
class Skeleton:
    """Esqueleto de um GLB de personagem: ossos, pais, repouso e marcos humanoides."""
    nodes: list
    tree: dict
    skin_nodes: list
    source: list
    joints: list
    remap: dict
    names: list
    parents: list
    bind: np.ndarray
    rest: np.ndarray # por junta, sem escala: translação e quaternion
    scale: float
    trans: np.ndarray
    roles: list
    legs: list
    table: list


def read_skeleton(glb, char_id, glb_path):
    """Lê o esqueleto do personagem e recusa o que não serve de corpo humanoide."""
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
    joint_names = [nodes[nid].get('name', '') for nid in joints]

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
    skeleton = map_skeleton(joint_names, parents, bind)
    if skeleton is None:
        raise ValueError(
            f"Modelo incompatível para '{char_id}' ({glb_path}): esqueleto humanoide incompleto; são precisos "
            f"quadril, coluna, cabeça, braços e pernas com os nomes de Unity, Mixamo, Blender ou Unreal."
        )
    roles, legs, table = skeleton
    return Skeleton(
        nodes=nodes, tree=tree, skin_nodes=skin_nodes, source=source, joints=joints, remap=remap,
        names=joint_names, parents=parents, bind=bind, rest=rest_unscaled, scale=rig_scale,
        trans=rig_trans, roles=roles, legs=legs, table=table)


def _rotations(quats):
    """Rotações 3x3 de quaternions (x, y, z, w)."""
    x, y, z, w = np.moveaxis(np.asarray(quats, dtype=np.float64), -1, 0)
    rows = (1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w),
            2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
            2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y))
    return np.stack(rows, axis=-1).reshape(*x.shape, 3, 3)


def borrow_clips(clips, donor, own):
    """Clipes feitos para o esqueleto `donor` no corpo `own`: cada junta dá o mesmo giro a partir da pose em T."""
    def upright(body):  # Giro de cada junta na pose em T; quem não está no mapa acompanha o pai.
        rest = np.linalg.inv(body.bind)[:, :3, :3]
        mapped = {joint: _rotations(turn) for joint, turn in body.table if joint != UNMAPPED}
        carried = {-1: np.eye(3)}
        for j, parent in enumerate(body.parents):
            carried[j] = mapped[j] @ rest[j].T if j in mapped else carried[parent]
        return np.stack([carried[j] @ rest[j] for j in range(len(rest))])
    given, wanted = upright(donor), upright(own)
    # O par de cada junta sai do mapa de movimento; o que ele não cita, como os dedos, sai do nome.
    names = {name: j for j, name in enumerate(donor.names)}
    twin = {k: names.get(name) for k, name in enumerate(own.names)}
    twin |= {k: j for (k, _), (j, _) in zip(own.table, donor.table, strict=True) if UNMAPPED not in (j, k)}
    place = own.rest[:, :3] * own.scale
    still = donor.rest[:, :3] * donor.scale
    for body, offsets in ((own, place), (donor, still)):
        offsets[np.asarray(body.parents) == -1] += body.trans
    ratio = np.linalg.inv(own.bind)[own.roles[0], 1, 3] / np.linalg.inv(donor.bind)[donor.roles[0], 1, 3]
    result = []
    for duration, frames, loop in clips:
        local, world = _rotations(frames[:, :, 3:7]), {}
        for j, parent in enumerate(donor.parents):
            world[j] = local[:, j] if parent < 0 else world[parent] @ local[:, j]
        moved, turned = np.empty((len(frames), len(own.names), 7)), {}
        for k, parent in enumerate(own.parents):
            j = twin[k]
            above = turned[parent] if parent >= 0 else np.broadcast_to(np.eye(3), (len(frames), 3, 3))
            turned[k] = above @ _rotations(own.rest[k, 3:7]) if j is None else world[j] @ given[j].T @ wanted[k]
            moved[:, k, 3:7] = actor_motion._matrix_quats(np.swapaxes(above, 1, 2) @ turned[k])
            moved[:, k, :3] = place[k]
            if j is not None and (parent < 0 or k == own.roles[0]):
                moved[:, k, :3] += (frames[:, j, :3] - still[j]) * ratio
        quats = moved[:, :, 3:7]
        flips = np.where(np.sum(quats[1:] * quats[:-1], axis=2) < 0, -1., 1.)
        quats[1:] *= np.cumprod(flips, axis=0)[:, :, None]
        result.append((duration, np.ascontiguousarray(moved, dtype='<f4'), loop))
    return result


def _borrowed(clips, donor, own):
    """borrow_clips pelo cache, clipe a clipe."""
    bodies = [(body.names, body.parents, body.bind, body.rest, body.scale, body.trans, body.roles, body.table)
              for body in (donor, own)]
    result = []
    for duration, frames, loop in clips:
        [moved] = _kept('emprestado', (frames, bodies), lambda: [
            borrow_clips([(duration, frames, loop)], donor, own)[0][1]])
        result.append((duration, moved, loop))
    return result


def held(entry, bank, deps):
    """Aparelho que se leva na mão: as malhas do nó e do que ele carrega, no espaço dele, numa junta só."""
    deps.add(entry['file'])
    glb = SourceGlb(entry['file'])
    nodes, tree = glb.data['nodes'], hierarchy(glb)
    root = next(i for i in tree if nodes[i].get('name') == entry['node'])
    pieces = []
    for index in tree:
        above = index
        while above not in (root, -1):
            above = tree[above][0]
        if above == -1 or 'mesh' not in nodes[index]:
            continue
        frame = np.linalg.inv(tree[root][1]) @ tree[index][1]
        for prim in glb.data['meshes'][nodes[index]['mesh']]['primitives']:
            attrs, mat_idx = prim['attributes'], prim['material']
            layer, ao, _ = resolve_character_material(
                entry['id'], glb, mat_idx, glb.data['materials'][mat_idx]['name'], entry['file'].parent, bank, deps)
            position = glb.accessor(attrs['POSITION']).astype(np.float64)
            v = np.zeros(len(position), dtype=VERTEX)
            v['position'] = position @ frame[:3, :3].T + frame[:3, 3]
            v['normal'] = bake.unit_vectors(glb.accessor(attrs['NORMAL']).astype(np.float64) @ np.linalg.inv(frame[:3, :3]))
            v['uv'] = glb.accessor(attrs['TEXCOORD_0'])
            v['layer'] = layer
            v['ao'] = 1.0 if ao is None else bake.sample_occlusion(ao, v['uv'])
            v['weight'][:, 0] = 255
            pieces.append(Mesh(v, primitive_faces(glb, prim), still(len(v))))
    mesh = join_meshes(pieces)
    height, radius = compute_default_dimensions(mesh.vertices, float(mesh.vertices['position'][:, 1].min()))
    grips = [[*clasp['grip'], *clasp['palm'], *clasp['fingers'], clasp['close']]
             for clasp in (entry, entry['other'] or dict(grip=(0, 0, 0), palm=(0, 0, 0), fingers=(0, 0, 0), close=-1))]
    rig = Rig([-1], np.eye(4)[None], [], held=(entry['hand'] == 'right', entry['at'], *grips))
    print(f"=== {entry['name']} ({entry['id']}): {len(mesh.faces)} triângulos na mão ===")
    return KIND_HELD, entry['id'], entry['name'], height, radius, 0., rig, (mesh, mesh)


def view_entries(extras):
    """As entradas dos modelos de vista: um por jogador que declara `view`."""
    return [dict(id=entry['id'] + VIEW_SUFFIX, name=entry['name'], kind=KIND_VIEW, file=entry['view'])
            for entry in extras if entry['kind'] == KIND_PLAYER and entry['view']]


def view_hands(path, names, positions, dominant, pose):
    """As duas palmas do modelo de vista: junta do punho e meio da palma no referencial da malha. A esquerda
    primeiro, pelo lado em que cada punho aparece em `pose`."""
    prefixes = [name[:-len('Wrist')] for name in names if name.endswith('Wrist')]
    hands = []
    for prefix in prefixes:
        centres = {}
        for part in ('Wrist', 'Middle0'):
            joint = names.index(prefix + part) if prefix + part in names else -1
            mine = positions[dominant == joint]
            if not len(mine):
                raise ValueError(f'{path}: a junta {prefix + part} falta ou não move vértice nenhum')
            centres[part] = mine.mean(0).astype(np.float64)
        wrist = names.index(prefix + 'Wrist')
        origin, turn = pose[wrist, :3].astype(np.float64), pose[wrist, 3:].astype(np.float64)
        axis, point = turn[:3], centres['Wrist']
        seen = origin + point + 2 * np.cross(axis, np.cross(axis, point) + turn[3] * point)
        hands.append((seen[0], wrist, centres))
    if len(hands) != 2:
        raise ValueError(f'{path}: o modelo de vista precisa de duas juntas *Wrist, e há {len(hands)}')
    return tuple((wrist, (centres['Wrist'] + centres['Middle0']) / 2)
                 for _, wrist, centres in sorted(hands, key=lambda hand: hand[0]))


def viewmodel(entry, bank, deps):
    """Modelo de vista (.npz): malha pesada em juntas soltas e clipes já no referencial da câmera,
    x à direita, y para cima, z para trás. Desenhado preso à câmera de quem joga em primeira pessoa."""
    path = entry['file']
    deps.add(path)
    with np.load(path, allow_pickle=False) as view:
        if int(view['format_version'].item()) != 1:
            raise ValueError(f'{path}: format_version inválido (esperado 1)')
        joints = len(view['joint_names'])
        names = [str(name) for name in view['clip_names']]
        if not 0 < joints <= MAX_JOINTS:
            raise ValueError(f'{path}: quantidade de juntas inválida: {joints}')
        if missing := [name for name in VIEW_CLIPS if name not in names]:
            raise ValueError(f'{path}: faltam os clipes {", ".join(missing)} no modelo de vista; '
                             f'os pedidos são {", ".join(VIEW_CLIPS)}')
        layers, occlusion = [], []
        for i, name in enumerate(view['mat_names']):
            layer, ao = bank.register_textures(
                albedo_path=_beside(path.parent, view['mat_albedo_paths'][i]),
                normal_path=_beside(path.parent, view['mat_normal_paths'][i]),
                mask_path=_beside(path.parent, view['mat_mask_paths'][i]),
                base_color=view['mat_base_color'][i], metallic=float(view['mat_metallic'][i]),
                smoothness=float(view['mat_smoothness'][i]), name=f'Vista_{name}')
            layers.append(layer)
            occlusion.append(ao)
        material = view['material']
        verts = np.zeros(len(material), dtype=VERTEX)
        verts['position'] = view['position']
        verts['normal'] = view['normal']
        verts['uv'] = view['uv']
        verts['layer'] = np.asarray(layers, dtype=np.uint32)[material]
        verts['ao'] = 1.0
        for i, ao in enumerate(occlusion):
            if ao is not None:
                verts['ao'][material == i] = bake.sample_occlusion(ao, verts['uv'][material == i])
        verts['joint'], verts['weight'] = quantize_weights_batch(view['joint'], view['weight'], joints)
        mesh = Mesh(verts, view['indices'].astype(np.int32).reshape(-1, 3), still(len(verts)))
        fps, poses, start, clips = float(view['clip_fps']), view['poses'], 0, []
        for name, frames, loop in zip(names, view['clip_frames'], view['clip_loops']):
            frames = int(frames)
            if name in ('walk', 'run') and not loop:
                raise ValueError(f'{path}: o clipe {name} deve repetir em ciclo')
            clips.append(Clip(name, (frames - 1) / fps, np.ascontiguousarray(poses[start:start + frames], '<f4'), bool(loop)))
            start += frames
        fov = math.radians(float(view['fov']))
        empty = poses[int(np.sum(view['clip_frames'][:names.index('empty')]))]
        dominant = view['joint'][np.arange(len(material)), view['weight'].argmax(1)]
        hands = view_hands(path, [str(name) for name in view['joint_names']], view['position'], dominant, empty)
    height, radius = compute_default_dimensions(mesh.vertices, float(mesh.vertices['position'][:, 1].min()))
    rig = Rig([-1] * joints, np.repeat(np.eye(4)[None], joints, axis=0), clips, view_fov=fov, view_hands=hands)
    print(f"=== Vista de {entry['name']}: {len(mesh.faces)} triângulos, {joints} juntas ===")
    return KIND_VIEW, entry['id'], entry['name'], height, radius, 0., rig, (mesh, mesh)


def _pose_inputs(nodes, tree, tracks, count):
    """Tudo o que decide as matrizes de mundo de um clipe: quadros, repouso dos nós e canais amostrados."""
    rest = [(index, parent, world, [nodes[index].get(name) for name in ('matrix', 'translation', 'rotation', 'scale')])
            for index, (parent, world) in tree.items()]
    moved = [(index, kind, tracks[index][kind]) for index in sorted(tracks) for kind in sorted(tracks[index])]
    return count, rest, moved


def sample_glb_clip(model_glb, skel, clip_glb, clip_name, own, role):
    """Amostra um clipe de GLB no espaço local das juntas de `skel` (inverso exato de solveWorld)."""
    import species_mesh

    animation = next((a for a in clip_glb.data.get('animations', ())
                      if (a.get('name') or '').strip() == clip_name), None)
    if animation is None:
        raise ValueError(f'O clipe "{clip_name}" não existe no arquivo {clip_glb.filename}.')
    start, stop, bad_interp = _animation_span(clip_glb, animation)
    if start is None:
        raise ValueError(f'O clipe "{clip_name}" não tem quadros em {clip_glb.filename}.')
    if bad_interp:
        raise ValueError(f'O clipe "{clip_name}" usa interpolação {", ".join(sorted(bad_interp))}. Exporte com LINEAR ou STEP.')
    raw_duration = stop - start
    if raw_duration > CLIP_SECONDS:
        raise ValueError(f'O clipe "{clip_name}" dura {raw_duration:.1f} s; o limite é {CLIP_SECONDS} s.')
    duration = max(raw_duration, 1.0 / CLIP_RATE)
    count = max(2, math.ceil(duration * CLIP_RATE) + 1)
    times = np.linspace(start, stop, count)

    named = {skel.nodes[idx].get('name', ''): idx for idx in reversed(skel.tree)}
    clip_nodes = clip_glb.data.get('nodes', ())
    tracks = {}
    for channel in animation.get('channels', ()):
        target = channel.get('target', {}).get('node')
        kind = channel.get('target', {}).get('path')
        if target is None or kind not in species_mesh.CHANNELS or not (0 <= target < len(clip_nodes)):
            continue
        index = target if own else named.get(clip_nodes[target].get('name', ''))
        if index not in skel.tree:
            continue
        sampler = animation['samplers'][channel['sampler']]
        method = sampler.get('interpolation', 'LINEAR')
        tracks.setdefault(index, {})[kind] = species_mesh._sample(
            times, clip_glb.accessor(sampler['input'])[:, 0],
            clip_glb.accessor(sampler['output']).astype(np.float64),
            kind == 'rotation', method == 'STEP')
    if not tracks:
        raise ValueError(f'O clipe "{clip_name}" não move nenhum osso deste modelo.')

    inputs = _pose_inputs(skel.nodes, skel.tree, tracks, count), skel.joints, skel.parents
    [frames] = _kept('poses', inputs, lambda: [_glb_poses(skel, tracks, count, clip_name)])
    return float(duration), frames, bool(actor_motion.clip_loops(role))


def _glb_poses(skel, tracks, count, clip_name):
    """Quadros de um clipe no espaço local das juntas, a partir dos canais já amostrados."""
    import species_mesh

    worlds = species_mesh._worlds(species_mesh.Model(skel.nodes, skel.tree, [], []), tracks, count)
    num_joints = len(skel.joints)
    matrices = np.empty((count, num_joints, 4, 4), dtype=np.float64)
    for j, nid in enumerate(skel.joints):
        matrices[:, j] = worlds[nid]
    origin = matrices[:, :, :3, 3]
    u, _, vh = np.linalg.svd(matrices[:, :, :3, :3])
    rot = u @ vh
    neg = np.linalg.det(rot) < 0
    if np.any(neg):
        u_neg = u[neg].copy()
        u_neg[:, :, -1] *= -1.0
        rot[neg] = u_neg @ vh[neg]

    local_origin = np.empty((count, num_joints, 3), dtype=np.float64)
    local_rot = np.empty((count, num_joints, 3, 3), dtype=np.float64)
    for j, parent in enumerate(skel.parents):
        if parent == -1:
            local_origin[:, j] = origin[:, j]
            local_rot[:, j] = rot[:, j]
        else:
            back = np.swapaxes(rot[:, parent], 1, 2)
            local_origin[:, j] = np.einsum('fij,fj->fi', back, origin[:, j] - origin[:, parent])
            local_rot[:, j] = back @ rot[:, j]

    quats = actor_motion._matrix_quats(local_rot)
    if not np.all(np.isfinite(local_origin)) or not np.all(np.isfinite(quats)):
        raise ValueError(f'O clipe "{clip_name}" gerou valores não finitos.')
    flips = np.where(np.sum(quats[1:] * quats[:-1], axis=2) < 0, -1.0, 1.0)
    quats[1:] *= np.cumprod(flips, axis=0)[:, :, None]

    frames = np.empty((count, num_joints, 7), dtype=np.float64)
    frames[:, :, :3] = local_origin
    frames[:, :, 3:7] = quats
    return np.ascontiguousarray(frames, dtype='<f4')


def resident(entry, motion_dir, bank, deps):
    char_id = entry['id']
    char_name = entry['name']
    glb_path = entry['file']
    deps.add(glb_path.resolve())
    glb = SourceGlb(glb_path)
    skel = read_skeleton(glb, char_id, glb_path)
    nodes, skin_nodes, source, joints, remap = skel.nodes, skel.skin_nodes, skel.source, skel.joints, skel.remap
    joint_names, parents, bind, rest_unscaled = skel.names, skel.parents, skel.bind, skel.rest
    rig_scale, rig_trans, roles, legs, table = skel.scale, skel.trans, skel.roles, skel.legs, skel.table
    # Com moves_like, os clipes são amostrados no esqueleto do doador e passados para este corpo.
    donor = entry['moves_like']
    mover = skel
    if donor is not None:
        deps.add(donor['file'].resolve())
        mover = read_skeleton(SourceGlb(donor['file']), donor['id'], donor['file'])

    frame = eye_frame(glb, skin_nodes, nodes)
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
            pos = glb.accessor(prim['attributes']['POSITION']).astype(np.float32)
            faces = primitive_faces(glb, prim)
            attrs = prim['attributes']
            relief = None
            # Malha de pele com as formas ARKit do rosto: o relevo das rugas sai da UV dela.
            if frame is not None and surface_of(mat_name) == SKIN \
                    and 'browInnerUp' in (mesh_spec.get('extras', {}).get('targetNames') or ()) \
                    and 'TEXCOORD_0' in attrs:
                shape = pos, glb.accessor(attrs['TEXCOORD_0']).astype(np.float32), faces, *frame, TILE
                relief = tuple(_kept('relevo', shape, lambda: face_relief.relief(*shape)))
            layer, ao_img, part_kind = resolve_character_material(
                char_id, glb, mat_idx, mat_name, glb_path.parent, bank, deps,
                materials_hint=entry['materials'], file_stem=glb_path.stem, relief=relief)
            v = np.zeros(len(pos), dtype=VERTEX)
            v['position'] = pos
            v['normal'] = bake.unit_vectors(glb.accessor(attrs['NORMAL']).astype(np.float64)).astype(np.float32)
            v['uv'] = glb.accessor(attrs['TEXCOORD_0']).astype(np.float32) if 'TEXCOORD_0' in attrs else 0.0
            v['layer'] = layer
            v['ao'] = 1.0 if ao_img is None else bake.sample_occlusion(ao_img, v['uv'])
            remapped = np.asarray([remap[j] for j in source], dtype=np.int32)[glb.accessor(attrs['JOINTS_0'])]
            v['joint'], v['weight'] = quantize_weights_batch(remapped, glb.accessor(attrs['WEIGHTS_0']), len(joints))
            deltas = extract_gltf_morphs(glb, mesh_spec, prim, len(v))
            whole = Mesh(v, faces, deltas)
            if relief is not None:
                whole, inside = open_mouth(glb, mesh_spec, prim, whole, frame[0][0], bank)
                if inside is not None:
                    parts_by_kind.append((f'{char_id}:boca', 'mouth', inside))
            mesh_part = compact(whole, whole.faces)
            if bank.layer_info[layer][3] == EYE:
                mesh_part = tuck_eye(mesh_part)
            parts_by_kind.append((f'{char_id}:{mesh_spec.get("name", "")}:{mat_name}', part_kind, mesh_part))

    part_meshes = [mesh for _, _, mesh in parts_by_kind]
    mark_flesh(part_meshes, bank, frame, entry['wrinkles'])
    print(f'=== {char_name} ({char_id}): {len(parts_by_kind)} submalhas carregadas ===')
    near, far = build_character_lods(
        parts_by_kind, len(joints),
        lod0_body_target=130000,
        lod1_body_target=3500,
        lod1_hair_fraction=0.15,
    )

    floor, soles = compute_soles(near.vertices, legs, parents, bind)
    auto_height, auto_radius = compute_default_dimensions(near.vertices, floor)
    default_height = entry['height'] if entry['height'] is not None else auto_height
    default_radius = entry['radius'] if entry['radius'] is not None else auto_radius
    if donor is None:
        anim_candidates = [entry['animations'], glb_path.stem, *mat_prefixes]
    else:
        anim_candidates = [donor['animations'], donor['file'].stem]
    if hasattr(deps, 'watch'):
        for candidate in filter(None, anim_candidates):
            for clip in actor_motion.RESIDENT_CLIPS:
                deps.watch(motion_dir / f'{candidate}_{clip}{actor_motion.SUFFIX}')
    anim_prefix = animation_prefix(Path(motion_dir).resolve(), anim_candidates)
    clips = sample_resident_clips(
        anim_prefix, motion_dir,
        mover.names, mover.parents, mover.rest, mover.scale, mover.trans, deps)
    names = [clip[0] for clip in clips]
    timed = [clip[1:] for clip in clips]
    if donor is not None:
        timed = _borrowed(timed, mover, skel)
    clip_map = dict(zip(names, timed))
    explicit_clips = entry.get('clips') or {}
    glb_changed = False
    added_idle_from_glb = False
    if donor is None:
        for anim in glb.data.get('animations', ()):
            anim_name = (anim.get('name') or '').strip()
            role = actor_motion.auto_match_clip(anim_name)
            if role is None or role in clip_map or role in explicit_clips:
                continue
            clip_map[role] = sample_glb_clip(glb, skel, glb, anim_name, own=True, role=role)
            glb_changed = True
            if role == 'idle':
                added_idle_from_glb = True
    for role, spec in explicit_clips.items():
        if isinstance(spec, dict):
            clip_path = spec['file'].resolve()
            deps.add(clip_path)
            clip_glb = SourceGlb(clip_path)
            clip_map[role] = sample_glb_clip(glb, skel, clip_glb, spec['clip'], own=False, role=role)
        else:
            clip_map[role] = sample_glb_clip(glb, skel, glb, spec, own=True, role=role)
        glb_changed = True
        if role == 'idle':
            added_idle_from_glb = True
    if not glb_changed:
        return (KIND_CHARACTER, char_id, char_name, default_height, default_radius, floor,
                Rig(parents, bind, named_clips(names, timed), (roles, legs, soles, table)), (near, far))
    if added_idle_from_glb:
        clip_map.pop('repouso', None)
    ordered = []
    if 'idle' in clip_map:
        ordered.append('idle')
    elif 'repouso' in clip_map:
        ordered.append('repouso')
    for role in actor_motion.RESIDENT_CLIPS:
        if role != 'idle' and role in clip_map:
            ordered.append(role)
    return (KIND_CHARACTER, char_id, char_name, default_height, default_radius, floor,
            Rig(parents, bind, named_clips(ordered, [clip_map[k] for k in ordered]), (roles, legs, soles, table)), (near, far))


def named_clips(names, clips):
    return [Clip(name, *clip) for name, clip in zip(names, clips, strict=True)]


def palette(spec, colors):
    """Textura que contém as cores dos vértices, no plano em que elas mais variam, e a UV de cada uma."""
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


@dataclass
class Joint:
    """Junta de uma criatura. `offset` leva a malha ao espaço do nó; `group` são as partes que têm malha própria."""
    node: int
    group: frozenset
    offset: np.ndarray


@dataclass
class Shell:
    """Malha de um nó. `frame` a põe no espaço do corpo; `joints` são as juntas que a movem, uma por influência."""
    node: int
    primitives: list
    targets: list
    frame: np.ndarray
    joints: np.ndarray


def _target_names(mesh):
    count = max(len(primitive.get('targets', ())) for primitive in mesh['primitives'])
    names = mesh.get('extras', {}).get('targetNames', ())
    return list(names) if len(names) == count else [str(i) for i in range(count)]


def _influences(glb, attributes):
    sets = range(sum(key.startswith('JOINTS_') for key in attributes))
    return (np.hstack([glb.accessor(attributes[f'JOINTS_{i}']) for i in sets]).astype(np.int32),
            np.hstack([glb.accessor(attributes[f'WEIGHTS_{i}']) for i in sets]))


def _creature_shells(glb, tree, space, parts):
    """Malhas da cena e as juntas que as movem, sempre do pai para o filho.

    Malha rígida é movida pelo próprio nó. Uma parte marcada por malha recebe juntas só dela, para sumir
    sem levar a vizinha que usa os mesmos ossos.
    """
    nodes, skins = glb.data['nodes'], glb.data.get('skins', ())
    joints, shells = [], []

    def joint(node, group, offset):
        for number, other in enumerate(joints):
            if (other.node, other.group) == (node, group) and np.allclose(
                    other.offset, offset, rtol=1e-4, atol=1e-4 * np.abs(offset).max()):
                return number
        joints.append(Joint(node, group, offset))
        return len(joints) - 1

    bare = {}
    for index in tree:
        node = nodes[index]
        primitives = [p for p in glb.data['meshes'][node['mesh']]['primitives']
                      if p.get('mode', 4) in (4, 5, 6)] if 'mesh' in node else ()
        if not primitives:
            continue
        if 'skin' in node:
            skin = skins[node['skin']]
            movers = skin['joints']
            binds = (glb.inverse_binds(skin).astype(np.float64) if 'inverseBindMatrices' in skin
                     else np.tile(np.eye(4), (len(movers), 1, 1)))
            used = set()
            for primitive in primitives:
                numbers, weights = _influences(glb, primitive['attributes'])
                used.update(np.unique(numbers[weights > 0]).tolist())
        else:
            movers, binds, used = [index], np.eye(4)[None], {0}
        frame = space @ tree[movers[0]][1] @ binds[0]
        if np.linalg.cond(frame[:3, :3]) > 1e6:
            frame = space  # O repouso esconde a malha com escala zero.
        offsets = binds @ np.linalg.inv(frame)
        group = frozenset(part['id'] for part in parts if node.get('name', '') in part['malhas'])
        shells.append(Shell(index, primitives, _target_names(glb.data['meshes'][node['mesh']]), frame, np.array(
            [joint(mover, group, offsets[i]) if i in used else -1 for i, mover in enumerate(movers)])))
        for mover, offset in zip(movers, offsets):
            bare.setdefault(mover, offset)
    if not shells:
        raise ValueError(f'{glb.filename}: o modelo não tem malha')
    if len(joints) > MAX_JOINTS:
        raise ValueError(f'{glb.filename}: o modelo precisa de {len(joints)} juntas e o motor aceita {MAX_JOINTS}. '
                         'Una ossos ou marque partes por osso em vez de por malha.')
    # Osso que só leva outros suaviza a troca de clipes, mas não faz falta quando não cabe.
    idle = [node for node in bare if all(node != other.node for other in joints)]
    if len(joints) + len(idle) <= MAX_JOINTS:
        joints += [Joint(node, frozenset(), bare[node]) for node in idle]

    rank = {node: place for place, node in enumerate(tree)}
    order = sorted(range(len(joints)), key=lambda number: rank[joints[number].node])
    place = np.append(np.argsort(order), -1)
    for shell in shells:
        shell.joints = place[shell.joints]
    return [joints[number] for number in order], shells


def _creature_parents(joints, tree):
    first = {}
    for number, joint in enumerate(joints):
        first.setdefault(joint.node, number)
    parents = []
    for number, joint in enumerate(joints):
        if first[joint.node] != number:
            parents.append(first[joint.node])  # Cópia do osso para uma parte: acompanha o original.
            continue
        node = tree[joint.node][0]
        while node != -1 and node not in first:
            node = tree[node][0]
        parents.append(-1 if node == -1 else first[node])
    return parents


def _creature_parts(glb, tree, joints, shells, parts):
    """Juntas de cada parte. A âncora é a mais alta da mesma malha ou do mesmo osso: tudo recolhe a um ponto."""
    nodes = glb.data['nodes']
    bones = {joint for skin in glb.data.get('skins', ()) for joint in skin['joints']}
    result = []
    for part in parts:
        label = part['nome'] or part['id']
        found = {}

        def claim(numbers):
            anchor = min(numbers)
            for number in numbers:
                found[number] = min(found.get(number, anchor), anchor)

        for name in part['malhas']:
            meshes = [shell for shell in shells if nodes[shell.node].get('name', '') == name]
            if not meshes:
                raise ValueError(f'A parte "{label}" cita a malha "{name}", que o modelo não tem.')
            for shell in meshes:
                claim({int(number) for number in shell.joints if number >= 0})
        for name in part['ossos']:
            roots = {bone for bone in bones if nodes[bone].get('name', '') == name}
            carried = set()
            for number, joint in enumerate(joints):
                node = joint.node
                while node != -1 and node not in roots:
                    node = tree[node][0]
                if node != -1:
                    carried.add(number)
            if not carried:
                raise ValueError(f'A parte "{label}" cita o osso "{name}", que não move nenhuma malha do modelo.')
            claim(carried)
        if not found:
            raise ValueError(f'A parte "{label}" não tem malha nem osso no modelo.')
        result.append((part['id'], sorted(found.items())))
    return result


def _creature_poses(worlds, joints, parents, space):
    """Quadros rígidos de cada junta em relação ao pai e a deformação que sobra, se houver.

    No repouso toda junta fica sem giro; a deformação é a escala e o cisalhamento, aplicados antes do giro.
    """
    count = max(len(worlds[joint.node]) for joint in joints)
    origins = np.empty((count, len(joints), 3))
    turns, stretch = np.empty((2, count, len(joints), 3, 3))
    for number, joint in enumerate(joints):
        matrix = space @ worlds[joint.node] @ joint.offset
        anchor = np.linalg.inv(joint.offset)[:, 3]
        origins[:, number] = (matrix @ anchor)[:, :3]
        u, size, v = np.linalg.svd(matrix[:, :3, :3])
        mirrored = np.linalg.det(u @ v) < 0
        u[mirrored, :, 2] *= -1
        size[mirrored, 2] *= -1
        turns[:, number] = u @ v
        stretch[:, number] = (v.transpose(0, 2, 1) * size[:, None]) @ v
    frames = np.empty((count, len(joints), 7))
    for number, parent in enumerate(parents):
        origin, turn = origins[:, number], turns[:, number]
        if parent != -1:
            back = turns[:, parent].transpose(0, 2, 1)
            origin = np.einsum('fij,fj->fi', back, origin - origins[:, parent])
            turn = back @ turn
        frames[:, number, :3] = origin
        frames[:, number, 3:] = actor_motion._matrix_quats(turn)
    if not np.all(np.isfinite(frames)) or not np.all(np.isfinite(stretch)):
        raise ValueError('a animação tem valores inválidos')
    if np.abs(stretch - np.eye(3)).max() < 1e-4:
        return frames.astype('<f4'), None
    rows, columns = (0, 1, 2, 0, 0, 1), (0, 1, 2, 1, 2, 2)
    return frames.astype('<f4'), stretch[:, :, rows, columns].astype('<f4')


def _creature_track(glb, nodes, tree, own, name, times):
    """Movimento dos nós e das formas num clipe. Entre arquivos diferentes, os nós casam pelo nome."""
    import species_mesh  # Ele importa este módulo.
    animation = next(a for a in glb.data['animations'] if a.get('name') == name)
    named = {nodes[index].get('name', ''): index for index in reversed(tree)}
    tracks, shapes = {}, {}
    for channel in animation['channels']:
        target, kind = channel['target'].get('node'), channel['target']['path']
        if target is None or kind not in (*species_mesh.CHANNELS, 'weights'):
            continue
        source = glb.data['nodes'][target]
        index = target if own else named.get(source.get('name', ''))
        if index not in tree:
            continue
        sampler = animation['samplers'][channel['sampler']]
        method = sampler.get('interpolation', 'LINEAR')
        if method not in ('LINEAR', 'STEP'):
            raise ValueError(f'O clipe "{name}" usa interpolação {method}. Exporte com LINEAR ou STEP.')
        keys = glb.accessor(sampler['input'])[:, 0]
        values = glb.accessor(sampler['output']).astype(np.float64)
        if kind == 'weights':
            values = values.reshape(len(keys), -1)
        sampled = species_mesh._sample(times, keys, values, kind == 'rotation', method == 'STEP')
        if kind == 'weights':
            # Malhas com a mesma forma se movem juntas.
            shapes.update(zip(_target_names(glb.data['meshes'][source['mesh']]), sampled.T))
        else:
            tracks.setdefault(index, {})[kind] = sampled
    if not tracks and not shapes:
        raise ValueError(f'O clipe "{name}" não move nada neste modelo.')
    return tracks, shapes


def _creature_clips(glb, path, tree, joints, parents, space, movement, deps, scenes):
    """Repouso e um clipe por ação ligada na ficha, cada um com as formas que move."""
    import species_mesh
    nodes = glb.data['nodes']
    source = (scenes / movement['animacoes']).resolve() if movement['animacoes'] else path
    wanted = {action: name for action, name in movement['clipes'].items() if name}
    spans = {}
    if wanted:
        deps.add(source)
        spans = {name: (start, stop) for name, start, stop in species_mesh.clips(source)}
    loaded = species_mesh.Model(nodes, tree, [], [])
    clips, shapes = [], []

    def add(action, duration, tracks, count, moved):
        def create():
            frames, stretch = _creature_poses(species_mesh._worlds(loaded, tracks, count), joints, parents, space)
            return [frames] if stretch is None else [frames, stretch]

        places = [(joint.node, joint.offset) for joint in joints]
        frames, *extra = _kept('poses de criatura', (_pose_inputs(nodes, tree, tracks, count), places, parents, space), create)
        stretch = extra[0] if extra else None
        if len(frames) == 1:  # Nenhuma junta se move: repouso ou clipe só de formas.
            frames = np.repeat(frames, count, axis=0)
            stretch = None if stretch is None else np.repeat(stretch, count, axis=0)
        stride = movement['passada'] if action in ('andar', 'fuga') else 0.0
        clips.append(Clip(action, duration, frames, action in (REST, *LOOPING), stride, stretch))
        shapes.append(moved)

    add(REST, 1.0, {}, 2, {})
    for action, name in wanted.items():
        if name not in spans:
            raise ValueError(f'O clipe "{name}" não existe no arquivo de animações.')
        start, stop = spans[name]
        if stop - start > CLIP_SECONDS:
            raise ValueError(f'O clipe "{name}" passa de {CLIP_SECONDS} segundos.')
        count = max(2, math.ceil((stop - start) * CLIP_RATE) + 1)
        tracks, moved = _creature_track(species_mesh.source(source), nodes, tree, source == path, name,
                                        np.linspace(start, stop, count))
        add(action, max(stop - start, 1 / CLIP_RATE), tracks, count, moved)
    return clips, shapes


def _creature_channels(shells, clips, shapes):
    """Escolhe as formas que ocupam os canais e devolve {nome: (canal, mínimo, tamanho)}.

    O peso inicial gravado no GLB não conta: o repouso é a malha sem formas, como no editor.
    """
    names = list(dict.fromkeys(name for shell in shells for name in shell.targets))
    moved = [name for name in names if any(np.any(shape.get(name, 0)) for shape in shapes)]
    if len(moved) > CHANNELS:
        raise ValueError(f'Os clipes movem {len(moved)} formas ({", ".join(moved)}); '
                         f'o motor aceita {CHANNELS} por modelo.')
    chosen = set((moved + [name for name in names if name not in moved])[:CHANNELS])
    channels = {}
    for channel, name in enumerate(name for name in names if name in chosen):
        values = [shape[name] for shape in shapes if name in shape]
        low = min([0.0, *(float(v.min()) for v in values)])
        channels[name] = channel, low, max([1.0, *(float(v.max()) for v in values)]) - low
    for clip, shape in zip(clips, shapes):
        expression = np.zeros((len(clip.frames), CHANNELS))
        for name, (channel, low, size) in channels.items():
            expression[:, channel] = (shape.get(name, 0.0) - low) / size
        if np.any(expression):
            clip.expression = np.clip(expression, 0, 1).astype('<f4')
    return channels


def _creature_mesh(glb, shell, primitive, channels, joints):
    """Malha de uma primitiva no espaço do corpo, ainda sem material."""
    attributes, linear = primitive['attributes'], shell.frame[:3, :3]
    faces = primitive_faces(glb, primitive)
    if np.linalg.det(linear) < 0:
        faces = faces[:, ::-1]  # Reflexão troca a frente do triângulo.
    position = glb.accessor(attributes['POSITION']).astype(np.float64)
    v = np.zeros(len(position), dtype=VERTEX)
    v['ao'] = 1.0
    deltas = np.zeros((len(v), CHANNELS, 2, 3))
    turn = np.linalg.inv(linear).T
    normal = glb.accessor(attributes['NORMAL']) @ turn.T if 'NORMAL' in attributes else np.zeros((len(v), 3))
    size = np.linalg.norm(normal, axis=1, keepdims=True)
    for name, target in zip(shell.targets, primitive.get('targets', ())):
        if name not in channels:
            continue
        channel, low, scale = channels[name]
        if 'POSITION' in target:
            shape = glb.accessor(target['POSITION'])
            position = position + low * shape
            deltas[:, channel, 0] = scale * shape @ linear.T
        if 'NORMAL' in target and 'NORMAL' in attributes:
            deltas[:, channel, 1] = np.divide(scale * glb.accessor(target['NORMAL']) @ turn.T, size,
                                              out=np.zeros((len(v), 3)), where=size > 0)
    v['position'] = position @ linear.T + shell.frame[:3, 3]
    v['normal'] = bake.unit_vectors(normal)
    if 'skin' in glb.data['nodes'][shell.node]:
        numbers, weights = _influences(glb, attributes)
        v['joint'], v['weight'] = quantize_weights_batch(np.where(weights > 0, shell.joints[numbers], 0), weights, joints)
    else:
        v['joint'][:, 0], v['weight'][:, 0] = shell.joints[0], 255
    if 'NORMAL' not in attributes:
        # Malha sem normais fica facetada, como pede o glTF.
        corners = faces.ravel()
        v, deltas, faces = v[corners], deltas[corners], np.arange(len(corners), dtype=np.int32).reshape(-1, 3)
        v['normal'] = np.repeat(bake.unit_vectors(face_vectors(v['position'].astype(np.float64)[faces])), 3, axis=0)
        return Mesh(v, faces, deltas.astype('<f4')), corners
    return Mesh(v, faces, deltas.astype('<f4')), np.arange(len(v))


def _creature_paint(glb, meshes, bank, finishes):
    """Dá camada e UV a cada malha. `meshes` traz (primitiva, malha, vértice de origem)."""
    materials = glb.data.get('materials') or ()
    colored = {}
    for primitive, mesh, origin in meshes:
        attributes, index = primitive['attributes'], primitive.get('material')
        material = {} if index is None else materials[index]
        name = material.get('name', '')
        # Sem PBR, o padrão do glTF seria metal áspero; aqui é matéria comum.
        pbr = material.get('pbrMetallicRoughness') or dict(
            metallicFactor=0.0, roughnessFactor=finishes.get(name, BARE_ROUGHNESS))
        colors = glb.accessor(attributes['COLOR_0'])[origin, :3] if 'COLOR_0' in attributes else np.ones((1, 3))
        textures = [info for info in (pbr.get('baseColorTexture'), pbr.get('metallicRoughnessTexture'),
                                      material.get('normalTexture')) if info]
        if not textures and np.ptp(colors, axis=0).max() > 1e-4:
            colored.setdefault(index, (pbr, name, []))[2].append((mesh, colors))
            continue
        # A cor por vértice vira a média dela: com textura, o motor não tem onde guardar as duas.
        tint = np.asarray(pbr.get('baseColorFactor', (1, 1, 1, 1))[:3]) * colors.mean(axis=0)
        mesh.vertices['layer'], _ = bank.register_embedded_gltf(glb, index, name, pbr=pbr, tint=tint.tolist())
        uv = textures and attributes.get(f'TEXCOORD_{textures[0].get("texCoord", 0)}')
        if textures and uv is not None:
            mesh.vertices['uv'] = glb.accessor(uv)[origin]
    for index, (pbr, name, painted) in colored.items():
        uv, tiles = palette(pbr, np.concatenate([colors for _, colors in painted]))
        layer = bank.register_raw(*tiles, ('cores', str(glb.path), index), name)
        for mesh, part in zip((mesh for mesh, _ in painted),
                              np.split(uv, np.cumsum([len(colors) for _, colors in painted[:-1]]))):
            mesh.vertices['uv'] = part
            mesh.vertices['layer'] = layer
    for _, mesh, _ in meshes:
        if bank.layer_info[mesh.vertices['layer'][0]][3] == SKIN:
            place = mesh.vertices['position'], mesh.vertices['normal']
            [mesh.vertices['thin']] = _kept('espessura', place, lambda: [thinness(*place)])


def _creature_lods(meshes, joints):
    import species_mesh

    def share(limit):
        # As malhas pequenas ficam inteiras; as grandes dividem o que sobra.
        result, left = list(meshes), limit
        for place, number in enumerate(sorted(range(len(meshes)), key=lambda i: len(meshes[i].faces))):
            most = left // (len(meshes) - place)
            if len(meshes[number].faces) > most:
                [result[number]] = _kept_meshes('redução de criatura', [meshes[number]], (most, joints), lambda local: [
                    species_mesh._reduce(local[0], most, joints)])
            left -= len(result[number].faces)
        return result

    meshes = share(CREATURE_NEAR_TRIANGLES)
    if sum(len(mesh.faces) for mesh in meshes) <= FINE_TRIANGLES:
        far = [_kept_meshes('colapso', [mesh], joints, lambda local: [
            reduce_mesh(local[0], .48, np.zeros(len(local[0].vertices), dtype=bool), False, joints)])[0] for mesh in meshes]
    else:
        far = share(FAR_TRIANGLES)
    near, far = join_meshes(meshes), join_meshes(far)
    if len(near.vertices) > MAX_LOD_VERTS:
        raise ValueError(f'o modelo tem {len(near.vertices)} vértices e o motor aceita {MAX_LOD_VERTS}')
    return near, far if len(far.vertices) <= len(near.vertices) else near


def _creature_floor(vertices, worlds, joints, space):
    """Altura do ponto mais baixo no repouso, que pode não ser a pose em que a malha foi presa aos ossos."""
    rest = np.stack([space @ worlds[joint.node][0] @ joint.offset for joint in joints])[:, 1]
    position = np.column_stack((vertices['position'], np.ones(len(vertices))))
    height = np.einsum('vki,vi->vk', rest[vertices['joint']], position)
    return float((height * (vertices['weight'] / 255.)).sum(axis=1).min())


def _creature_humanoid(glb, joints, parents, bind, vertices):
    """Marcos, pernas, solas e mapa, se o esqueleto for de gente; senão, a criatura só tem os clipes dela."""
    first = {}
    owner = np.array([first.setdefault(joint.node, number) for number, joint in enumerate(joints)])
    # As cópias de um osso seguem o original e não entram no mapa.
    names = [glb.data['nodes'][joint.node].get('name', '') if owner[number] == number else ''
             for number, joint in enumerate(joints)]
    skeleton = map_skeleton(names, parents, bind)
    if skeleton is None:
        return None
    roles, legs, table = skeleton
    skin = vertices.copy()
    skin['joint'] = owner[skin['joint']]
    if any(np.count_nonzero(skin['joint'][:, 0] == leg[2]) < 2 for leg in legs):
        return None  # Pé sem malha não tem sola.
    return roles, legs, compute_soles(skin, legs, parents, bind)[1], table


def flesh_tile():
    """Carne exposta de um corte, do osso no centro à pele na borda: o par (cor, normal) de uma camada."""
    grid = (np.arange(TILE) + .5) / TILE * 2 - 1
    x, y = np.meshgrid(grid, grid)
    radius, angle = np.hypot(x, y), np.arctan2(y, x)
    random = np.random.default_rng(7)

    def rough(cells):
        # Ruído suave: uma grade sorteada, ampliada com curvas.
        coarse = random.random((cells + 1, cells + 1))
        at = np.linspace(0, cells, TILE, endpoint=False)
        low = at.astype(int)
        part = at - low
        part = part * part * (3 - 2 * part)
        rows = coarse[low] * (1 - part)[:, None] + coarse[low + 1] * part[:, None]
        return rows[:, low] * (1 - part) + rows[:, low + 1] * part

    lumps, grain = rough(9), rough(70)
    edge = radius + .05 * (lumps - .5) + .02 * np.sin(5 * angle)
    fiber = .5 + .5 * np.sin(34 * angle + 9 * lumps + 14 * radius)
    height = .55 * lumps + .35 * grain + .1 * fiber
    color = np.array([.030, .003, .0025]) + height[..., None] * np.array([.075, .006, .005])

    def layer(color, tone, inside):
        return color + (np.asarray(tone) * (.7 + .5 * grain[..., None]) - color) * inside[..., None]

    color = layer(color, (.09, .045, .025), np.clip((edge - .84) / .03, 0, 1) * np.clip((.93 - edge) / .03, 0, 1) * .4 * lumps)
    color = layer(color, (.015, .004, .003), np.clip((edge - .92) / .04, 0, 1))
    color = layer(color, (.17, .115, .07), np.clip((.21 - edge) / .015, 0, 1))
    color = layer(color, (.04, .006, .005), np.clip((.10 - edge) / .02, 0, 1))
    slope = np.stack(np.gradient(height * 26), axis=-1)
    normal = np.dstack((-slope[..., 1], -slope[..., 0], np.ones_like(height)))
    normal /= np.linalg.norm(normal, axis=2, keepdims=True)
    base = np.empty((TILE, TILE, 4), dtype=np.uint8)
    base[..., :3] = bake.unorm8(bake.linear_to_srgb(color))
    base[..., 3] = bake.unorm8(.34 + .2 * grain)
    bump = np.empty_like(base)
    bump[..., :3] = bake.unorm8(normal * .5 + .5)
    bump[..., 3] = 0
    return base, bump


# Um vértice de criatura diz, nos 8 bits altos da camada, a parte que ele acompanha quando ela é arrancada:
# zero é o corpo; daí em diante, a posição dela na lista de partes mais um.
CUT_SHIFT = 24
CUT_RINGS = (1., .72, .4)


def _mixed_influences(mesh, ends, share):
    """Pesos de pontos entre dois vértices: as quatro maiores influências, somando 255."""
    joints = mesh['joint'][ends].reshape(len(ends), -1)
    weights = (mesh['weight'][ends] * np.stack((1 - share, share), axis=1)[..., None]).reshape(len(ends), -1)
    return _strongest(joints, weights)


def _strongest(joints, weights):
    count = int(joints.max(initial=0)) + 1
    total = np.zeros((len(joints), count))
    np.add.at(total, (np.arange(len(joints))[:, None], joints), weights)
    if count < 4:
        total = np.pad(total, ((0, 0), (0, 4 - count)))
    most = np.argsort(-total, axis=1, kind='stable')[:, :4]
    kept = np.take_along_axis(total, most, axis=1)
    kept *= 255 / kept.sum(axis=1, keepdims=True)
    whole = np.floor(kept).astype(int)
    whole[:, 0] += 255 - whole.sum(axis=1)
    return np.where(whole > 0, most, 0).astype('u1'), whole.astype('u1')


def _cut_loops(links):
    """Contornos fechados: `links` leva cada ponto ao seguinte. Um contorno aberto é fechado pelas pontas."""
    left, loops = dict(links), []
    reached = set(left.values())
    while left:
        at = next((a for a in left if a not in reached), next(iter(left)))
        loop = []
        while at in left:
            loop.append(at)
            at = left.pop(at)
        if at != loop[0]:
            loop.append(at)
        if len(loop) >= 3:
            loops.append(loop)
    return loops


def _cut(mesh, tags, joints, tag, layer):
    """Corta `mesh` no contorno em que as juntas da parte passam a mover mais que o resto e fecha os dois lados.

    Devolve a malha e a parte de cada vértice. A tampa fica por dentro: com o corpo inteiro, ninguém a vê.
    """
    v, faces = mesh.vertices, mesh.faces
    _, place = np.unique(v['position'], axis=0, return_inverse=True)
    place = place.reshape(-1)
    own = np.where(np.isin(v['joint'], list(joints)), v['weight'], 0).sum(axis=1) / 255.
    own = (np.bincount(place, own) / np.bincount(place))[place]  # Costuras da textura partem juntas.
    own = np.where(np.abs(own - .5) < 1e-4, .5001, own)
    inside = own > .5
    count = inside[faces].sum(axis=1)
    if not inside.any() or inside.all():
        return mesh, tags
    whole = faces[(count == 0) | (count == 3)]
    split = faces[(count == 1) | (count == 2)]
    # O vértice sozinho no lado dele vai primeiro, sem mudar o sentido do triângulo.
    odd = np.where(inside[split].sum(axis=1) == 1, inside[split].argmax(axis=1), (~inside[split]).argmax(axis=1))
    split = np.take_along_axis(split, (odd[:, None] + np.arange(3)) % 3, axis=1)
    edges = np.concatenate((split[:, (0, 1)], split[:, (0, 2)]))
    edges = np.sort(edges, axis=1)
    edges, which = np.unique(edges, axis=0, return_inverse=True)
    which = which.reshape(-1)
    a, b = edges.T
    share = (.5 - own[a]) / (own[b] - own[a])
    mix = lambda name: v[name][a] + (v[name][b] - v[name][a]) * (share if v[name].ndim == 1 else share[:, None])
    rim = v[a].copy()
    for name in ('position', 'normal', 'uv', 'ao', 'thin'):
        rim[name] = mix(name)
    rim['normal'] /= np.maximum(np.linalg.norm(rim['normal'], axis=1, keepdims=True), 1e-9)
    rim['joint'], rim['weight'] = _mixed_influences(v, edges, share)
    # O mesmo ponto do contorno, visto dos dois lados de uma costura, é um só.
    welded = np.sort(place[edges], axis=1)
    _, first, knot = np.unique(welded, axis=0, return_index=True, return_inverse=True)
    knot = knot.reshape(-1)
    rim['position'] = rim['position'][first][knot]
    rim['joint'], rim['weight'] = rim['joint'][first][knot], rim['weight'][first][knot]
    outer = np.where(inside[a], tags[b], tags[a])  # O contorno do lado do corpo segue quem já era dono dali.
    n, r = len(v), len(rim)
    one, two = which[:len(split)], which[len(split):]
    lone = inside[split[:, 0]]
    near = lambda edge, limb: n + edge + np.where(limb, r, 0)
    pieces = [whole,
              np.stack((split[:, 0], near(one, lone), near(two, lone)), axis=1),
              np.stack((near(one, ~lone), split[:, 1], split[:, 2]), axis=1),
              np.stack((near(one, ~lone), split[:, 2], near(two, ~lone)), axis=1)]
    shape = mesh.morph.shape[1:]
    moved = mesh.morph[a] + (mesh.morph[b] - mesh.morph[a]) * share.reshape(-1, *[1] * len(shape))
    vertices, morph = [v, rim, rim], [mesh.morph, moved, moved]
    owner = [np.where(inside, tag, tags), outer, np.full(r, tag)]
    total = n + 2 * r
    # Visto do corpo, o contorno corre no sentido em que a tampa aponta para fora dele.
    start, stop = np.where(lone, one, two), np.where(lone, two, one)
    links = {int(p): int(q) for p, q in zip(knot[start], knot[stop]) if p != q}
    for loop in _cut_loops(links):
        ring = rim[first[loop]]
        points = ring['position'].astype(float)
        center = points.mean(axis=0)
        after = np.roll(points, -1, axis=0)
        axis = np.cross(points - center, after - center).sum(axis=0)
        size = np.linalg.norm(axis)
        if size < 1e-12:
            continue
        axis /= size
        spread = np.linalg.norm(points - center, axis=1)
        radius = float(spread.mean())
        flat = points - center - ((points - center) @ axis)[:, None] * axis
        side = np.linalg.svd(flat, full_matrices=False)[2][0]
        turn = np.arctan2(flat @ np.cross(axis, side), flat @ side)
        k = len(loop)
        joint, weight = _strongest(ring['joint'].reshape(1, -1), ring['weight'].reshape(1, -1).astype(float))
        for sign, holder in ((1, None), (-1, tag)):
            cap = np.zeros(k * len(CUT_RINGS) + 1, dtype=VERTEX)
            for number, reach in enumerate(CUT_RINGS):
                row = slice(number * k, (number + 1) * k)
                dent = .10 * radius * (1 - reach * reach) * (1 + .5 * np.sin(3 * turn + number))
                cap['position'][row] = center + reach * (points - center) + sign * dent[:, None] * axis
                cap['uv'][row] = .5 + .485 * reach * np.stack((np.cos(turn), np.sin(turn)), axis=1)
                cap['joint'][row], cap['weight'][row] = ring['joint'], ring['weight']
            cap['position'][-1] = center + sign * .10 * radius * axis
            cap['uv'][-1], cap['joint'][-1], cap['weight'][-1] = .5, joint[0], weight[0]
            cap['ao'], cap['layer'] = 1., layer
            here, following = np.arange(k), np.roll(np.arange(k), -1)
            fan = [np.stack((here + (len(CUT_RINGS) - 1) * k, following + (len(CUT_RINGS) - 1) * k, np.full(k, len(cap) - 1)), axis=1)]
            for number in range(len(CUT_RINGS) - 1):
                low, high = number * k, (number + 1) * k
                fan += [np.stack((here + low, following + low, following + high), axis=1),
                        np.stack((here + low, following + high, here + high), axis=1)]
            fan = np.concatenate(fan)
            if sign < 0:
                fan = fan[:, ::-1]
            p = cap['position']
            face = np.cross(p[fan[:, 1]] - p[fan[:, 0]], p[fan[:, 2]] - p[fan[:, 0]])
            normal = np.zeros((len(cap), 3))
            for corner in range(3):
                np.add.at(normal, fan[:, corner], face)
            length = np.linalg.norm(normal, axis=1, keepdims=True)
            cap['normal'] = np.where(length > 1e-12, normal / np.maximum(length, 1e-12), sign * axis)
            vertices.append(cap)
            morph.append(np.zeros((len(cap), *shape), dtype=mesh.morph.dtype))
            owner.append(np.full(len(cap), tag) if holder else np.full(len(cap), np.bincount(outer[first[loop]]).argmax()))
            pieces.append(fan + total)
            total += len(cap)
    faces = np.concatenate(pieces).astype(mesh.faces.dtype)
    return Mesh(np.concatenate(vertices), faces, np.concatenate(morph)), np.concatenate(owner)


def _creature_cut(mesh, parts, claimed, bank):
    """Separa do corpo, já fechadas, as partes com osso que podem ser arrancadas."""
    loose = [(number + 1, {joint for joint, _ in joints})
             for number, (part, (_, joints)) in enumerate(zip(parts, claimed)) if part['arranca'] and part['ossos']]
    if not loose:
        return mesh
    layer = bank.register_raw(*flesh_tile(), ('corte',), 'Corte')
    tags = np.zeros(len(mesh.vertices), dtype=np.uint32)
    # De fora para dentro: a mão sai do braço, e não do tronco.
    for tag, joints in sorted(loose, key=lambda item: -len(item[1])):
        mesh, tags = _cut(mesh, tags, joints, tag, layer)
    if len(mesh.vertices) > MAX_LOD_VERTS:
        raise ValueError(f'com os cortes, o modelo tem {len(mesh.vertices)} vértices e o motor aceita {MAX_LOD_VERTS}')
    order = np.argsort(tags, kind='stable')
    place = np.empty(len(order), dtype=np.int64)
    place[order] = np.arange(len(order))
    vertices = mesh.vertices[order]
    vertices['layer'] |= tags[order].astype('<u4') << CUT_SHIFT
    return compact(Mesh(vertices, place[mesh.faces].astype(mesh.faces.dtype), mesh.morph[order]),
                   place[mesh.faces].astype(mesh.faces.dtype))


def creature(species, bank, deps, finishes, scenes=None):
    """Modelo de uma ficha de espécie. Recursos são relativos a cenas/."""
    import species_mesh
    scenes = project.SCENES if scenes is None else Path(scenes)
    spec, movement = species['corpo']['modelo'], species['movimento']
    head = (KIND_CREATURE, species['id'], species['nome'] or species['id'], spec['altura'], spec['raio'])
    if not spec['recurso']:
        return (*head, 0.0, None, None)
    if not spec['escala'] > 0:
        raise ValueError('A escala precisa ser maior que zero.')
    if not movement['passada'] > 0:
        raise ValueError('A passada precisa ser maior que zero.')
    path = (scenes / spec['recurso']).resolve()
    deps.add(path)
    glb = species_mesh.source(path)
    tree = hierarchy(glb)
    space = (species_mesh.Z_UP if spec['eixo_z_para_cima'] else np.eye(4)) * (*[spec['escala']] * 3, 1)
    parts = species['corpo']['partes']
    joints, shells = _creature_shells(glb, tree, space, parts)
    parents = _creature_parents(joints, tree)
    claimed = _creature_parts(glb, tree, joints, shells, parts)
    clips, shapes = _creature_clips(glb, path, tree, joints, parents, space, movement, deps, scenes)
    channels = _creature_channels(shells, clips, shapes)
    meshes = [(primitive, *_creature_mesh(glb, shell, primitive, channels, len(joints)))
              for shell in shells for primitive in shell.primitives]
    _creature_paint(glb, meshes, bank, finishes)
    near, far = _kept_meshes('lods de criatura', [compact(mesh, mesh.faces) for _, mesh, _ in meshes], len(joints),
                             lambda local: _creature_lods(local, len(joints)))
    near, far = (_creature_cut(mesh, parts, claimed, bank) for mesh in (near, far))
    bind = np.tile(np.eye(4), (len(joints), 1, 1))
    for matrix, joint in zip(bind, joints):
        matrix[:3, 3] = -np.linalg.inv(joint.offset)[:3, 3]
    floor = _creature_floor(near.vertices, {node: world[None] for node, (_, world) in tree.items()}, joints, space)
    humanoid = _creature_humanoid(glb, joints, parents, bind, near.vertices)
    return (*head, floor, Rig(parents, bind, clips, humanoid, movement['passada'], claimed), (near, far))


def pack_species(species, output, *, scenes=None):
    """Grava em `output` um pacote só com a criatura da ficha `species`."""
    bank = MaterialBank(set())
    model = creature(species, bank, bank.deps, load_finishes(), scenes=scenes)
    write_package(output, [model], bank.tiles, bank.layer_info)


def _beside(folder, text):
    """Caminho de um arquivo do npz, relativo à pasta dele; texto vazio continua vazio."""
    text = str(text)
    return str((folder / text).resolve()) if text else ''


def _resized(mesh, scale):
    """Cópia da malha, com as deformações do rosto, `scale` vezes o tamanho."""
    vertices, morph = mesh.vertices.copy(), mesh.morph.copy()
    vertices['position'] *= scale
    morph[:, :, 0] *= scale
    return Mesh(vertices, mesh.faces, morph)


def armed_player(entry, motion_dir, bank, deps):
    """Monta o jogador vestido (roupa .npz ao lado do catálogo) + arma (GLB) + junta PumpSlide.
    Com `height` no catálogo, corpo, esqueleto e clipes são redimensionados até essa altura, com o que ele veste."""
    outfit_path = entry['outfit']
    outfit_dir = outfit_path.parent
    glb_path = entry['file']
    motion_bin = Path(motion_dir) / 'motion.bin'
    deps.add(outfit_path)
    deps.add(glb_path.resolve())
    deps.add(motion_bin.resolve())
    for clip in actor_motion.BANE_CLIPS:
        fname = f'{clip}{actor_motion.SUFFIX}'
        deps.add((Path(motion_dir) / fname).resolve())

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

    skeleton = map_skeleton(joint_names, parents, bind)
    if skeleton is None:
        raise ValueError(f'{glb.filename}: esqueleto humanoide incompleto')
    roles, legs, table = skeleton

    # 1. Carrega o npz da roupa (todos os vértices com joint < 66).
    with np.load(outfit_path, allow_pickle=False) as outfit:
        if int(outfit['format_version'].item()) != 2:
            raise ValueError(f'{outfit_path}: format_version inválido (esperado 2)')
        for src in outfit['source_files']:
            if str(src):
                deps.add(Path(_beside(outfit_dir, src)))

        d_pos = outfit['position'].astype(np.float32)
        d_nrm = outfit['normal'].astype(np.float32)
        d_uv = outfit['uv'].astype(np.float32)
        d_mat = outfit['material'].astype(np.uint32)
        d_jnt = outfit['joint'].astype(np.uint8)
        d_wgt = outfit['weight'].astype(np.uint8)
        # O jogador só pisca: os outros canais da roupa não entram no pacote.
        d_morph = still(len(d_pos))
        d_morph[:, 1] = outfit['morph'][:, 1]
        d_idx = outfit['indices'].astype(np.int32).reshape(-1, 3)

        if np.any(d_jnt[d_wgt > 0] >= 66):
            raise ValueError(f'{outfit_path}: junta >= 66 encontrada na roupa')
        if np.any(d_wgt.sum(axis=1) != 255) or np.any(d_wgt[:, :-1] < d_wgt[:, 1:]):
            raise ValueError(f'{outfit_path}: pesos inválidos na roupa')

        mat_layers = []
        mat_ao = []
        scales = entry.get('outfit_mask_smoothness', {})
        mask_paths = outfit['mat_mask_paths']
        if missing := scales.keys() - set(mask_paths):
            raise ValueError(f'{outfit_path}: máscaras da roupa desconhecidas: {", ".join(sorted(missing))}')
        for i in range(len(outfit['mat_names'])):
            smoothness_remap = outfit['mat_smoothness_remap'][i]
            mask = str(mask_paths[i])
            if mask in scales:
                smoothness_remap = smoothness_remap * scales[mask]
            layer, ao_img = bank.register_textures(
                albedo_path=_beside(outfit_dir, outfit['mat_albedo_paths'][i]),
                normal_path=_beside(outfit_dir, outfit['mat_normal_paths'][i]),
                mask_path=_beside(outfit_dir, mask),
                base_color=outfit['mat_base_color'][i],
                normal_scale=float(outfit['mat_normal_scale'][i]),
                metallic=float(outfit['mat_metallic'][i]),
                smoothness=float(outfit['mat_smoothness'][i]),
                metallic_remap=outfit['mat_metallic_remap'][i],
                smoothness_remap=smoothness_remap,
                cutoff=float(outfit['mat_cutoff'][i]),
                shadow_cutoff=float(outfit['mat_shadow_cutoff'][i]),
                name=f'Bane_{outfit["mat_names"][i]}',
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

        player_parts = []
        v_cursor = 0
        t_cursor = 0
        for p_name, p_kind, p_nv, p_nt in zip(
            outfit['part_names'], outfit['part_kinds'], outfit['part_verts'], outfit['part_tris']
        ):
            nv_i, nt_i = int(p_nv), int(p_nt)
            local_idx = d_idx[t_cursor:t_cursor + nt_i] - v_cursor
            sub_mesh = Mesh(
                d_verts[v_cursor:v_cursor + nv_i],
                local_idx,
                d_morph[v_cursor:v_cursor + nv_i],
            )
            player_parts.append((f'Jogador:{p_name}', str(p_kind), sub_mesh))
            v_cursor += nv_i
            t_cursor += nt_i

        mark_flesh([mesh for _, _, mesh in player_parts], bank)
        outfit_floor_verts = d_verts
        print('=== Jogador: peças excluídas (relatadas da roupa) ===')
        for nm, nv, nt, reason in zip(
            outfit['excluded_names'], outfit['excluded_verts'],
            outfit['excluded_tris'], outfit['excluded_reasons']
        ):
            print(f'  {str(nm):18s} v={int(nv):6d} tri={int(nt):6d} motivo={reason}')

    # 2. Shotgun do jogador (Shotgun_normal.png não existe -> normal neutra).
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
        raise ValueError('telha da Shotgun (PumpSlide) não encontrada no modelo do jogador')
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

    gun_base = glb_path.parent / 'Shotgun_base.png'
    gun_mask = glb_path.parent / 'Shotgun_mask.png'
    gun_normal = glb_path.parent / 'Shotgun_normal.png'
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
    gun_mesh = compact(Mesh(g_verts, g_faces, still(len(g_verts))), g_faces)
    player_parts.append(('Jogador:Shotgun', 'opaque_body', gun_mesh))

    near, far = build_character_lods(
        player_parts, total_joints,
        lod0_body_target=130000,
        lod1_body_target=3500,
        lod1_hair_fraction=0.15,
    )

    files = [(clip, f'{clip}{actor_motion.SUFFIX}') for clip in actor_motion.BANE_CLIPS]
    clips = _sampled_clips(files, motion_dir, joint_names, parents, rest, motion_bin=motion_bin)
    if entry['height'] is not None:
        full, _ = compute_default_dimensions(near.vertices, compute_soles(outfit_floor_verts, legs, parents, bind)[0])
        scale = entry['height'] / full
        near, far = _resized(near, scale), _resized(far, scale)
        outfit_floor_verts = outfit_floor_verts.copy()
        outfit_floor_verts['position'] *= scale
        bind[:, :3, 3] *= scale
        resized = []
        for duration, frames, loop in clips:
            frames = frames.copy()  # O que está no cache não muda.
            frames[:, :, :3] *= scale
            resized.append((duration, frames, loop))
        clips = resized
    floor, soles = compute_soles(outfit_floor_verts, legs, parents, bind)
    auto_height, auto_radius = compute_default_dimensions(near.vertices, floor)
    default_height = entry['height'] if entry['height'] is not None else auto_height
    default_radius = entry['radius'] if entry['radius'] is not None else auto_radius
    return (KIND_PLAYER, entry['id'], entry['name'], default_height, default_radius, floor,
            Rig(parents, bind, named_clips(actor_motion.BANE_CLIPS, clips), (roles, legs, soles, table)), (near, far))


def write_package(output, models, tiles, layer_info):
    return _write_vact(Path(output).resolve(), models, tiles, layer_info)


def _write_vact(output, models, tiles, layer_info, *, chunks=None):
    with (bake.staged(output) if chunks is None else nullcontext(chunks)) as file:
        def put(fmt, *values):
            file.write(struct.pack('<' + fmt, *values))

        def put_text(value):
            raw = value.encode('utf-8')
            if len(raw) > 0xFFFF:
                raise ValueError(f'Texto longo demais para o pacote: {value[:40]}…')
            put('H', len(raw))
            file.write(raw)

        put('4s3I', b'VACT', 8, len(models), len(tiles))
        for info in layer_info:
            put('4B', *info)
        for model_idx, (kind, char_id, char_name, default_height, default_radius,
                        floor, rig, meshes) in enumerate(models):
            put('B', kind)
            put_text(char_id)
            put_text(char_name)
            put('2f', float(default_height), float(default_radius))
            put('If', len(rig.parents) if rig else 0, floor)
            if rig is None:
                put('6I', *(0,) * 6)  # Dois LODs vazios.
                continue
            if chunks is not None:
                chunks.finish()
            for parent, matrix in zip(rig.parents, rig.bind, strict=True):
                put('i12f', parent, *matrix[:3].T.ravel())
            put('B', rig.humanoid is not None)
            if rig.humanoid:
                roles, legs, soles, table = rig.humanoid
                put('4I', *roles)
                for leg, points in zip(legs, soles, strict=True):
                    put('3I6f', *leg, *points.ravel())
                for joint, turn in table:
                    put('I4f', joint, *turn)
            if kind == KIND_CREATURE:
                put('fI', rig.stride, len(rig.parts))
                for ident, joints in rig.parts:
                    put_text(ident)
                    put('I', len(joints))
                    file.write(np.asarray(joints, dtype=np.uint8).tobytes())
            if kind == KIND_HELD:
                right, at, *grips = rig.held
                put('B3f10f10f', right, *at, *grips[0], *grips[1])
            else:
                if kind == KIND_VIEW:
                    put('f', rig.view_fov)
                    for joint, middle in rig.view_hands:
                        put('I3f', joint, *middle)
                put('I', len(rig.clips))
            for clip in rig.clips:
                if chunks is not None:
                    chunks.finish()
                extras = clip.stretch, clip.expression
                flags = clip.loop | sum(4 << bit for bit, rows in enumerate(extras) if rows is not None)
                put_text(clip.name)
                put('2I2f', len(clip.frames), flags, clip.duration, clip.stride)
                for rows in (clip.frames, *extras):
                    if rows is not None:
                        file.write(np.ascontiguousarray(rows, dtype='<f4'))
            near, far = meshes
            if len(far.vertices) > len(near.vertices) or len(far.faces) > len(near.faces):
                raise ValueError(f'LOD1 maior que LOD0 no modelo {model_idx}')
            for mesh in (near, far):
                if chunks is not None:
                    chunks.finish()
                rows = np.flatnonzero(np.any(np.abs(mesh.morph) > MORPH_EPSILON, axis=(1, 2, 3)))
                morph = np.empty(len(rows), dtype=MORPH)
                morph['index'], morph['delta'] = rows, mesh.morph[rows]
                put('3I', len(mesh.vertices), mesh.faces.size, len(rows))
                file.write(np.ascontiguousarray(mesh.vertices, dtype=VERTEX))
                file.write(np.ascontiguousarray(mesh.faces, dtype='<u4'))
                file.write(morph)
        if chunks is not None:
            chunks.finish()
            for pair, info in zip(tiles, layer_info, strict=True):
                chunks.layer(pair, info)
        else:
            for attribute in (0, 1):
                for pair in tiles:
                    file.write(pair[attribute])
        size = file.tell()
        if size > MAX_PACKAGE_BYTES:
            raise ValueError(f'Pacote excede {MAX_PACKAGE_BYTES // (1024 * 1024)} MiB: {size} bytes')
        if chunks is None:
            bake.replace(file, output)
    return size


def write_depfile(depfile_path, output_path, deps):
    def esc(path):
        return str(Path(path).resolve()).replace(' ', '\\ ')

    depfile_path = Path(depfile_path).resolve()
    depfile_path.parent.mkdir(parents=True, exist_ok=True)
    line = f'{esc(output_path)}: ' + ' '.join(esc(p) for p in sorted(deps)) + '\n'
    depfile_path.write_text(line, encoding='utf-8')


def build(output, *, catalog=None, library=LIBRARY, depfile=None, progress=None):
    """Grava o elenco do catálogo (o do projeto por padrão) em `output`, com depfile e créditos ao lado."""
    catalog_path, characters, extras = load_catalog(catalog)
    motion_dir = catalog_path.parent / 'movimento'
    deps = {catalog_path}
    bank = MaterialBank(deps, library)

    seen = {entry['id'] for entry in (*characters, *extras)}
    held_entries = load_held(catalog_path, seen)
    models = []
    total = len(characters) + len(extras) + len(held_entries)

    def report(entry):
        if progress:
            progress(f"Preparando modelo {len(models) + 1}/{total}: {entry['name']}", len(models) / (total + 1))

    for entry in characters:
        report(entry)
        models.append(resident(entry, motion_dir, bank, deps))
    for entry in extras:
        report(entry)
        if entry['kind'] == KIND_CREATURE:
            deps.add(entry['file'])
            models.append(creature(entry['species'], bank, deps, load_finishes(catalog_path)))
        elif entry['kind'] == KIND_PLAYER:
            models.append(armed_player(entry, motion_dir, bank, deps))

    views = view_entries(extras)
    for entry in views:
        models.append(viewmodel(entry, bank, deps))

    for entry in held_entries:
        report(entry)
        models.append(held(entry, bank, deps))

    if progress:
        progress('Gravando personagens', total / (total + 1))

    output = Path(output).resolve()
    folders = [catalog_path.parent, *(entry['file'].parent for entry in (*characters, *extras, *views, *held_entries))]
    texts = []
    for folder in dict.fromkeys(folders):
        note = folder / 'Creditos.txt'
        if note.is_file():
            texts.append(note.read_text(encoding='utf-8').strip())
            deps.add(note.resolve())
    output.with_name(f'{output.stem}_creditos.txt').write_text('\n\n'.join(texts), encoding='utf-8')

    size = write_package(output, models, bank.tiles, bank.layer_info)
    if depfile is not None:
        write_depfile(depfile, output, deps)
    print(f'Gravado {output}: {size} bytes, {len(models)} modelos, {len(bank.tiles)} camadas')
    print('=== Camadas (LayerInfo) ===')
    for idx, (lname, info) in enumerate(zip(bank.layer_names, bank.layer_info)):
        print(f'  [{idx:2d}] {lname:28s} cut={info[0]:3d} shd={info[1]:3d} rough={info[2]:3d} '
              f'{("comum", "pele", "olho", "cabelo")[info[3]]}')


def main():
    parser = argparse.ArgumentParser(description='Empacota o elenco do catálogo em VACT v8.')
    parser.add_argument('output', type=Path)
    parser.add_argument('--catalog', type=Path, help='elenco.json (padrão: o do projeto)')
    parser.add_argument('--library', type=Path, default=LIBRARY, help='libdaylight, que comprime as texturas')
    parser.add_argument('--depfile', type=Path)
    args = parser.parse_args()

    try:
        build(args.output, catalog=args.catalog, library=args.library, depfile=args.depfile)
    except (OSError, ValueError, KeyError, IndexError) as error:
        parser.exit(1, f'preparação do elenco: {error}\n')


if __name__ == '__main__':
    main()
