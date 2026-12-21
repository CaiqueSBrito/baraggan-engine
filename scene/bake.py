#!/usr/bin/env python3
import argparse
import ctypes
import io
import json
import math
import struct
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image

import architecture
import drapery
import evidence
import grounds
import house
import upholstery
from valley import valley
from engraving import engraving
from grain import grain


SCENE_DIR = Path(__file__).resolve().parent
ASSET_DIR = SCENE_DIR.parents[1] / 'game'
LAYER_SIZE = 1024
MAX_LAYERS = 64
HEADER = struct.Struct('<4s5I19f9I2f')
COMPONENT_TYPES = {5120: 'i1', 5121: 'u1', 5122: '<i2', 5123: '<u2', 5125: '<u4', 5126: '<f4'}
ELEMENT_WIDTHS = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4}
# Células de tecido dos atlas conferidas em tools/venn, na ordem de linhas glTF.
# Cada entrada usa (x, y, lado) em oitavos do atlas, ciclos U/V e relevo em texels.
TEXTILE_REGIONS = {
    'sofa': (
        (0, 0, 4, 86, 76, .12),   # Encosto e tecido da estrutura.
        (4, 0, 4, 80, 78, .11),   # Assentos.
        (0, 4, 4, 86, 68, .10),   # Braços.
        (4, 4, 2, 44, 40, .14),   # Manta.
        (6, 4, 2, 42, 40, .12),   # Linho.
        (6, 7, 1, 22, 8, .09),    # Franjas.
        (7, 7, 1, 22, 18, .08),   # Vivo.
    ),
    'armchair': (
        (0, 0, 4, 106, 96, .13),  # Sarja.
        (4, 0, 4, 96, 90, .09),   # Brocado.
        (4, 6, 2, 44, 38, .10),   # Galão de linho.
    ),
    'lamp': ((0, 0, 4, 106, 80, .10),),  # Só o tecido; a armação compartilha a malha.
    'kilim': ((0, 0, 8, 192, 224, .14),),
}


@dataclass
class Layer:
    base: np.ndarray
    normal: np.ndarray
    occlusion: np.ndarray | None = None
    uv_set: int = 0


@dataclass
class Mesh:
    vertices: np.ndarray
    indices: np.ndarray


def srgb_to_linear(x):
    return np.where(x <= 0.04045, x / 12.92, ((x + 0.055) / 1.055) ** 2.4)


def linear_to_srgb(x):
    x = np.clip(x, 0, 1)
    return np.where(x <= 0.0031308, x * 12.92, 1.055 * x ** (1 / 2.4) - 0.055)


def unorm8(x):
    return np.rint(np.clip(x, 0, 1) * 255).astype(np.uint8)


def unit_vectors(vectors, fallback=(0, 1, 0)):
    length = np.linalg.norm(vectors, axis=-1, keepdims=True)
    valid = length > 0
    return np.divide(vectors, length, out=np.full_like(vectors, fallback), where=valid)


def empty_layer():
    shape = (LAYER_SIZE, LAYER_SIZE, 4)
    return Layer(np.empty(shape, dtype=np.uint8), np.empty(shape, dtype=np.uint8))


def resize_linear_channel(channel):
    # Pillow recebe um plano de floats, sem conversão de gama durante o filtro.
    if channel.shape == (LAYER_SIZE, LAYER_SIZE):
        return channel
    return np.asarray(Image.fromarray(channel).resize((LAYER_SIZE, LAYER_SIZE), Image.Resampling.LANCZOS))


def transform(translation, rotation, scale):
    x, y, z, w = rotation / np.linalg.norm(rotation)
    matrix = np.eye(4)
    matrix[:3, :3] = np.array([
        [1 - 2 * (y*y + z*z), 2 * (x*y - z*w), 2 * (x*z + y*w)],
        [2 * (x*y + z*w), 1 - 2 * (x*x + z*z), 2 * (y*z - x*w)],
        [2 * (x*z - y*w), 2 * (y*z + x*w), 1 - 2 * (x*x + y*y)],
    ]) * scale
    matrix[:3, 3] = translation
    return matrix


def node_transform(node):
    if 'matrix' in node:
        return np.asarray(node['matrix'], dtype=np.float64).reshape((4, 4), order='F')
    return transform(node.get('translation', (0, 0, 0)),
                     np.asarray(node.get('rotation', (0, 0, 0, 1)), dtype=np.float64),
                     node.get('scale', (1, 1, 1)))


def triangle_indices(indices, mode):
    if mode == 4:
        return indices.reshape((-1, 3))
    if mode == 5:
        triangles = np.column_stack((indices[:-2], indices[1:-1], indices[2:]))
        triangles[1::2] = triangles[1::2, [1, 0, 2]]
        return triangles
    if mode == 6:
        return np.column_stack((np.full_like(indices[1:-1], indices[0]), indices[1:-1], indices[2:]))
    raise ValueError(f'modo de primitiva glTF não triangular: {mode}')


class Glb:
    def __init__(self, filename):
        self.filename = Path(filename).name
        raw = (ASSET_DIR / filename).read_bytes()
        if len(raw) < 12 or struct.unpack_from('<4s2I', raw) != (b'glTF', 2, len(raw)):
            raise ValueError(f'{filename}: cabeçalho GLB 2 inválido')

        self.data = None
        self.binary = None
        offset = 12
        while offset < len(raw):
            size, kind = struct.unpack_from('<I4s', raw, offset)
            start = offset + 8
            offset = start + size
            if offset > len(raw):
                raise ValueError(f'{filename}: bloco GLB truncado')
            if kind == b'JSON':
                self.data = json.loads(raw[start:offset])
            elif kind == b'BIN\x00':
                self.binary = memoryview(raw)[start:offset]
        if self.data is None or self.binary is None:
            raise ValueError(f'{filename}: faltam blocos JSON ou BIN')
        if self.data.get('extensionsRequired'):
            raise ValueError(f'{filename}: extensões glTF obrigatórias não suportadas: '
                             f'{self.data["extensionsRequired"]}')

    def buffer_view(self, number):
        view = self.data['bufferViews'][number]
        if view['buffer'] != 0:
            raise ValueError(f'{self.filename}: somente o buffer BIN interno é suportado')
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
        width = ELEMENT_WIDTHS[spec['type']]
        dtype = np.dtype(COMPONENT_TYPES[spec['componentType']])
        count = spec['count']
        packed_stride = width * dtype.itemsize
        view = spec.get('bufferView')
        if view is None:
            values = np.zeros((count, width), dtype=dtype)
        else:
            stride = self.data['bufferViews'][view].get('byteStride', packed_stride)
            values = self.read_elements(view, spec.get('byteOffset', 0), count, width, dtype, stride)
        if 'sparse' in spec:
            sparse = spec['sparse']
            indices = sparse['indices']
            values_spec = sparse['values']
            index_dtype = np.dtype(COMPONENT_TYPES[indices['componentType']])
            rows = self.read_elements(indices['bufferView'], indices.get('byteOffset', 0),
                                      sparse['count'], 1, index_dtype, index_dtype.itemsize)[:, 0]
            if view is not None:
                values = values.copy()
            values[rows] = self.read_elements(values_spec['bufferView'], values_spec.get('byteOffset', 0),
                                              sparse['count'], width, dtype, packed_stride)
        if spec.get('normalized', False):
            return np.maximum(values.astype(np.float32) / np.iinfo(dtype).max, -1)
        return values

    def image(self, texture):
        number = self.data['textures'][texture['index']]['source']
        source = self.data['images'][number]
        with Image.open(io.BytesIO(self.buffer_view(source['bufferView']))) as image:
            return image.convert('RGB')

    def data_image(self, texture):
        # ORM e normais são dados lineares, não cores sRGB.
        image = self.image(texture)
        if image.size != (LAYER_SIZE, LAYER_SIZE):
            image = image.resize((LAYER_SIZE, LAYER_SIZE), Image.Resampling.LANCZOS)
        return np.asarray(image)

    def material(self, index):
        material = {} if index is None else self.data['materials'][index]
        pbr = material.get('pbrMetallicRoughness', {})
        albedo = pbr.get('baseColorTexture')
        orm = pbr.get('metallicRoughnessTexture')
        normal = material.get('normalTexture')
        occlusion = material.get('occlusionTexture')
        uv_sets = {texture.get('texCoord', 0) for texture in (albedo, orm, normal, occlusion)
                   if texture is not None}
        if len(uv_sets) > 1:
            raise ValueError(f'{self.filename}: use o mesmo conjunto UV em todo o material {index}')

        layer = empty_layer()
        layer.uv_set = next(iter(uv_sets), 0)
        factor = np.asarray(pbr.get('baseColorFactor', (1, 1, 1, 1)), dtype=np.float32)[:3]
        if albedo is None:
            layer.base[..., :3] = unorm8(linear_to_srgb(factor))
        else:
            rgb = np.asarray(self.image(albedo))
            for channel in range(3):
                linear = srgb_to_linear(rgb[..., channel].astype(np.float32) / 255)
                layer.base[..., channel] = unorm8(linear_to_srgb(resize_linear_channel(linear) * factor[channel]))

        orm_rgb = None if orm is None else self.data_image(orm)
        roughness = 1 if orm_rgb is None else orm_rgb[..., 1].astype(np.float32) / 255
        metalness = 1 if orm_rgb is None else orm_rgb[..., 2].astype(np.float32) / 255
        layer.base[..., 3] = unorm8(roughness * pbr.get('roughnessFactor', 1.0))
        layer.normal[..., 3] = unorm8(metalness * pbr.get('metallicFactor', 1.0))

        if normal is None:
            layer.normal[..., :3] = (128, 128, 255)
        else:
            vectors = self.data_image(normal).astype(np.float32) * (2 / 255) - 1
            vectors[..., :2] *= normal.get('scale', 1.0)
            if self.filename not in ('sofa.glb', 'armchair.glb'):
                apply_textile_detail(self.filename, material.get('name'), vectors, layer.base[..., 3])
            layer.normal[..., :3] = unorm8(unit_vectors(vectors, (0, 0, 1)) * 0.5 + 0.5)

        if occlusion is not None:
            same_image = orm is not None and self.data['textures'][orm['index']]['source'] == self.data['textures'][occlusion['index']]['source']
            red = orm_rgb[..., 0] if same_image else self.data_image(occlusion)[..., 0]
            strength = occlusion.get('strength', 1.0)
            layer.occlusion = 1 - strength * (1 - red.astype(np.float32) / 255)
        if self.filename in ('sofa.glb', 'armchair.glb'):
            upholstery.finish(self.filename, layer.base, layer.normal, TEXTILE_REGIONS[Path(self.filename).stem])
        return layer

    def primitives(self, instance):
        scene = self.data['scenes'][self.data.get('scene', 0)]
        nodes = self.data['nodes']

        def visit(index, parent):
            node = nodes[index]
            world = parent @ node_transform(node)
            if 'mesh' in node:
                for primitive in self.data['meshes'][node['mesh']]['primitives']:
                    yield primitive, world
            for child in node.get('children', ()):
                yield from visit(child, world)

        for root in scene.get('nodes', ()):
            yield from visit(root, instance)

    def mesh(self, primitive, world, layer_index, layer):
        attributes = primitive['attributes']
        positions = self.accessor(attributes['POSITION'])
        if 'indices' in primitive:
            indices = self.accessor(primitive['indices'])[:, 0]
        else:
            indices = np.arange(len(positions), dtype='<u4')
        faces = triangle_indices(indices, primitive.get('mode', 4))
        uv_name = f'TEXCOORD_{layer.uv_set}'
        uv = self.accessor(attributes[uv_name]) if uv_name in attributes else np.zeros((len(positions), 2))
        linear = world[:3, :3]
        positions = positions @ linear.T + world[:3, 3]
        if np.linalg.det(linear) < 0:
            faces = faces[:, [0, 2, 1]]  # Reflexão troca a frente do triângulo.
        if 'NORMAL' in attributes:
            normals = unit_vectors(self.accessor(attributes['NORMAL']) @ np.linalg.inv(linear))
        else:
            corners = faces.ravel()
            uv = uv[corners]
            positions = positions[corners]
            a, b, c = positions.reshape((-1, 3, 3)).transpose((1, 0, 2))
            normals = np.repeat(unit_vectors(np.cross(b - a, c - a)), 3, axis=0)
            faces = np.arange(len(corners), dtype='<u4').reshape((-1, 3))
        # Coordenadas e linhas das imagens ficam na ordem glTF, sem flip vertical.
        ao = 1.0 if layer.occlusion is None else sample_occlusion(layer.occlusion, uv)
        return make_mesh(positions, normals, uv, layer_index, ao, faces)


def sample_occlusion(image, uv):
    # Interpolação bilinear com repetição; os samplers dos ativos usam REPEAT.
    height, width = image.shape
    texel = (uv % 1) * (width, height) - 0.5
    base = np.floor(texel).astype(np.intp)
    fx, fy = (texel - base).T
    x, y = base.T
    x0, x1 = x % width, (x + 1) % width
    y0, y1 = y % height, (y + 1) % height
    top = image[y0, x0] * (1 - fx) + image[y0, x1] * fx
    bottom = image[y1, x0] * (1 - fx) + image[y1, x1] * fx
    return top * (1 - fy) + bottom * fy


def make_mesh(positions, normals, uv, layer, ao, faces):
    vertices = np.empty((len(positions), 15), dtype='<f4')
    vertices[:, :3] = positions
    vertices[:, 3:6] = normals
    vertices[:, 6:8] = uv
    vertices[:, 8] = layer
    vertices[:, 9] = ao
    vertices[:, 10:] = 0
    return Mesh(vertices, np.require(faces, dtype='<u4', requirements=('C', 'W')).ravel())


def smoothstep(lo, hi, x):
    t = np.clip((x - lo) / (hi - lo), 0, 1)
    return t * t * (3 - 2 * t)


def height_slopes(height, texel):
    # -dh/dUV: coluna e linha avançam respectivamente em +U e +V.
    scale = .5 / texel
    return tuple((np.roll(height, 1, axis) - np.roll(height, -1, axis)) * scale
                 for axis in (1, 0))


def apply_textile_detail(filename, material, vectors, roughness):
    if material is None or filename != f'{material}.glb':
        return
    cell = LAYER_SIZE // 8
    for x, y, size, warp, weft, relief in TEXTILE_REGIONS.get(material, ()):
        n = size * cell
        region = np.s_[y * cell:(y + size) * cell, x * cell:(x + size) * cell]
        t = (np.arange(n, dtype=np.float32) + .5) / n
        u, v = t[None, :], t[:, None]
        # Fios alternam por cima/baixo no cruzamento; a tensão varia sem trocar a tintura.
        pu = math.tau * (warp * u + .11 * np.sin(math.tau * (3 * v + 2 * u)))
        pv = math.tau * (weft * v + .09 * np.sin(math.tau * (2 * v - 4 * u)))
        crossing = np.cos(.5 * pu) * np.cos(.5 * pv)
        warp_ridge = (.5 + .5 * np.cos(pu)) ** 2
        weft_ridge = (.5 + .5 * np.cos(pv)) ** 2
        weave = warp_ridge * (.64 + .30 * crossing) + weft_ridge * (.64 - .30 * crossing)
        loft = .77 + .23 * np.sin(math.tau * (3 * u - v)) * np.cos(math.tau * (u + 2 * v))
        # A margem sem relevo evita contaminar células vizinhas na filtragem.
        edge = smoothstep(2, 7, np.minimum(t, 1 - t) * n)
        mask = edge[:, None] * edge[None, :]
        if material == 'kilim':
            # As franjas longitudinais ocupam a banda inferior; não são nós cruzados.
            fringe = smoothstep(.94, .95, v)
            weave = weave * (1 - fringe) + warp_ridge * fringe
        height = relief * (weave - .48) * loft * mask
        slopes = height_slopes(height, 1)
        patch = vectors[region]
        # Soma de derivadas: (x/z, y/z) + relevo, sem descartar a normal do atlas.
        z = patch[..., 2]
        for i, slope in enumerate(slopes):
            patch[..., i] += z * slope
        roughness[region] = unorm8(roughness[region].astype(np.float32) / 255
                                  + mask * (.038 * (.48 - weave) + .047 * (.77 - loft)))


def periodic_field(rng, u_cells, v_cells):
    # A vizinhança inteira do filtro cúbico cruza a borda, inclusive para as derivadas.
    grid = rng.standard_normal((v_cells, u_cells), dtype=np.float32)
    tile = Image.fromarray(np.pad(grid, 2, mode='wrap'))
    return np.asarray(tile.resize((LAYER_SIZE, LAYER_SIZE), Image.Resampling.BICUBIC,
                                  box=(2, 2, u_cells + 2, v_cells + 2)))


def wood_surface(parquet):
    rng = np.random.default_rng(417 if parquet else 479)
    t = (np.arange(LAYER_SIZE, dtype=np.float32) + .5) / LAYER_SIZE
    u, v = t[None, :], t[:, None]
    face = 1.
    board_tone = 0.
    phase = 0.
    if parquet:
        # Réguas de 50 × 12,5 cm, com juntas de topo desencontradas.
        row = np.floor(v * 8).astype(np.intp)
        along = u * 2 + (row % 2).astype(np.float32) * .5
        board = np.floor(along).astype(np.intp) % 2
        du = np.abs((along + .5) % 1 - .5) / 2
        dv = np.abs((v * 8 + .5) % 1 - .5) / 8
        # O miolo plano da junta esconde a descontinuidade entre as réguas.
        face = smoothstep(.0007, .004, du) * smoothstep(.0007, .0032, dv)
        board_tone = rng.uniform(-.11, .11, (8, 2)).astype(np.float32)[row, board]
        phase = rng.uniform(0, 1, (8, 2)).astype(np.float32)[row, board]

    bend = .28 * periodic_field(rng, 4, 11) + .11 * np.sin(math.tau * (2 * u - v))
    rings = np.cos(math.tau * (76 * v + bend + phase))
    fibers = periodic_field(rng, 16, 188)
    pores = smoothstep(.32, 1.65, periodic_field(rng, 42, 208) - .36 * rings)
    # Verniz fosco em ilhas de atrito, com riscos alongados abertos só nessas ilhas.
    wear = (1 if parquet else .6) * smoothstep(.16, 1.38, periodic_field(rng, 7, 13))
    scratches = wear * smoothstep(.55, 1.8, -fibers)
    grain = .031 * rings + .037 * np.tanh(fibers) - .12 * pores
    seam = 1 - face
    variation = 1 + face * (board_tone + grain + .066 * wear + .065 * scratches) - .27 * seam
    roughness = face * (.065 * wear + .069 * scratches + .032 * pores - .026) + .13 * seam
    height = face * (.000095 * rings + .000085 * np.tanh(fibers) - .00023 * pores
                     - .00018 * scratches) - .00078 * seam
    return variation, roughness, height


def plaster_surface():
    rng = np.random.default_rng(71)
    cloud = periodic_field(rng, 5, 6) + .34 * periodic_field(rng, 18, 21)
    mottling = smoothstep(.12, 1.55, cloud)
    trowel = periodic_field(rng, 22, 54)
    scuff = smoothstep(.47, 1.65, periodic_field(rng, 9, 26) + .24 * trowel)
    grit = np.tanh(periodic_field(rng, 127, 153))
    pores = smoothstep(.53, 1.85, periodic_field(rng, 272, 240) + .27 * cloud)
    pores *= 1 - .56 * scuff
    variation = 1.025 - .112 * mottling + .047 * scuff + .018 * grit - .11 * pores
    roughness = .018 * mottling - .054 * scuff + .043 * pores + .011 * grit
    height = (.00053 * np.tanh(trowel) + .00028 * mottling - .00022 * scuff
              + .00017 * (1 - .65 * scuff) * grit - .00063 * pores)
    return variation, roughness, height


def procedural_layer(material):
    layer = empty_layer()
    color = srgb_to_linear(np.asarray(material['color'], dtype=np.float32) / 255)
    pattern = material.get('pattern')
    variation = 1.0
    roughness = material['roughness']
    if pattern in ('parquet', 'wood', 'plaster'):
        variation, rough_delta, height = (plaster_surface() if pattern == 'plaster'
                                          else wood_surface(pattern == 'parquet'))
        roughness += rough_delta
        slopes = height_slopes(height, 1 / LAYER_SIZE)
        normal = unit_vectors(np.stack((*slopes, np.ones_like(height)), axis=-1))
        layer.normal[..., :3] = unorm8(.5 + .5 * normal)
    elif pattern in (None, 'engraving'):
        layer.normal[..., :3] = (128, 128, 255)
    else:
        raise ValueError(f'padrão procedural desconhecido: {pattern}')
    if pattern == 'engraving':
        layer.base[..., :3] = engraving(LAYER_SIZE)
    else:
        layer.base[..., :3] = unorm8(linear_to_srgb(np.asarray(variation)[..., None] * color))
    layer.base[..., 3] = unorm8(roughness)
    layer.normal[..., 3] = unorm8(material['metalness'])
    return layer


def box_mesh(spec, layer, pattern):
    center = np.asarray(spec['center'], dtype=np.float64)
    size = np.asarray(spec['size'], dtype=np.float64)
    # U × V aponta para fora. As UVs em metros também alinham peças coplanares.
    frames = ((0, 1, 2, 1, 1, -1), (0, -1, 2, -1, 1, -1),
              (1, 1, 0, 1, 2, -1), (1, -1, 0, 1, 2, 1),
              (2, 1, 0, -1, 1, -1), (2, -1, 0, 1, 1, -1))
    sides = []
    for axis, side, u_axis, u_sign, v_axis, v_sign in frames:
        # Amostras mais próximas nas faces largas que recebem luz e sombras de contato.
        spacing = .085 if min(size[u_axis], size[v_axis]) > .24 else .16
        nu, nv = (max(1, math.ceil(size[a] / spacing)) for a in (u_axis, v_axis))
        u, v = np.meshgrid(np.linspace(-0.5, 0.5, nu + 1), np.linspace(-0.5, 0.5, nv + 1))
        positions = np.empty((u.size, 3))
        positions[:, axis] = center[axis] + side * 0.5 * size[axis]
        positions[:, u_axis] = center[u_axis] + u_sign * size[u_axis] * u.ravel()
        positions[:, v_axis] = center[v_axis] + v_sign * size[v_axis] * v.ravel()
        normals = np.zeros(3)
        normals[axis] = side
        if pattern == 'engraving':
            uv = np.column_stack((.5 - u.ravel(), .5 + v.ravel()))
        else:
            uv = positions[:, [u_axis, v_axis]] * (u_sign, v_sign)
            if pattern == 'wood' and size[v_axis] > size[u_axis]:
                uv = uv[:, ::-1]
        start = (np.arange(nv, dtype='<u4')[:, None] * (nu + 1) + np.arange(nu, dtype='<u4')).ravel()
        faces = np.column_stack((start, start + 1, start + nu + 2, start, start + nu + 2, start + nu + 1))
        sides.append(make_mesh(positions, normals, uv, layer, 1.0, faces))
    return join_meshes(sides)


def join_meshes(meshes):
    if len(meshes) == 1:
        return meshes[0]
    vertices = np.concatenate([mesh.vertices for mesh in meshes])
    indices = np.empty(sum(mesh.indices.size for mesh in meshes), dtype='<u4')
    index_start = vertex_start = 0
    for mesh in meshes:
        end = index_start + mesh.indices.size
        np.add(mesh.indices, vertex_start, out=indices[index_start:end])
        index_start = end
        vertex_start += len(mesh.vertices)
    return Mesh(vertices, indices)


def glass():
    # A película presa ao vidro tem UVs independentes da vista panorâmica.
    layer = empty_layer()
    layer.base.fill(0)
    rng = np.random.default_rng(537)
    mist = periodic_field(rng, 13, 17) + .42 * periodic_field(rng, 75, 7)
    streaks = smoothstep(.72, 1.8, periodic_field(rng, 232, 9) + .26 * mist)
    beads = smoothstep(1.5, 2.65, periodic_field(rng, 340, 263))
    drops = smoothstep(1.72, 2.65, periodic_field(rng, 163, 89) + .42 * streaks)
    height = .0011 * drops + .00051 * beads + .00014 * streaks + .00013 * mist
    slopes = height_slopes(height, 1 / LAYER_SIZE)
    normal = unit_vectors(np.stack((*slopes, np.ones_like(height)), axis=-1))
    layer.normal[..., :3] = unorm8(.5 + .5 * normal)
    layer.normal[..., 3] = unorm8(.24 + .085 * mist + .19 * streaks - .18 * drops)
    return layer


def glazing(panes):
    uv = np.array(((0, 1), (1, 1), (1, 0), (0, 0)), dtype=np.float32)
    for i, (center, horizontal, vertical) in enumerate(panes):
        positions = center + (2 * uv[:, :1] - 1) * horizontal + (1 - 2 * uv[:, 1:]) * vertical
        normal = unit_vectors(np.cross(horizontal, vertical))
        yield make_mesh(positions, normal, uv * (1.6, 1) + i * .37, 0, 1., (0, 1, 2, 2, 3, 0))


def illuminate(library, mesh, static_indices, panes, lighting, lamp, layers, plan):
    # Refletância linear difusa de cada vértice para o transporte entre superfícies.
    reflectance = np.empty((len(mesh.vertices), 3), dtype='<f4')
    linear = srgb_to_linear(np.arange(256, dtype=np.float32) / 255)
    for i, layer in enumerate(layers):
        selected = np.flatnonzero(mesh.vertices[:, 8] == i)
        if not selected.size:
            continue
        uv = mesh.vertices[selected, 6:8]
        x, y = np.floor(uv * LAYER_SIZE).astype(np.int32).T % LAYER_SIZE
        base = linear[layer.base[y, x, :3]]
        metal = layer.normal[y, x, 3:4].astype(np.float32) / 255
        reflectance[selected] = base * (1 - metal)

    daylight = ctypes.CDLL(str(library.resolve())).bake_daylight
    floats = np.ctypeslib.ndpointer(dtype='<f4', flags='C_CONTIGUOUS')
    indices = np.ctypeslib.ndpointer(dtype='<u4', flags='C_CONTIGUOUS')
    daylight.argtypes = (floats, ctypes.c_uint32, indices, ctypes.c_uint32, floats, ctypes.c_uint32,
                         floats, floats, ctypes.c_uint32, floats, indices, indices, floats)
    daylight.restype = ctypes.c_int
    lamps = np.array([[*lamp, 1.21, .42],
                      *[(*l['position'], l.get('power', .78), l.get('radius', .22)) for l in plan.lights]],
                     dtype='<f4')
    rects = np.array([zone[1:] for zone in plan.zones])
    limits = np.array([*rects[:, :2].min(axis=0) - .04, *rects[:, 2:4].max(axis=0) + .04,
                       rects[:, 4].max()+2.93], dtype='<f4')
    grid = np.ceil(4 * np.array([limits[2]-limits[0], limits[4], limits[3]-limits[1]])).astype('<u4')
    if np.any(grid > 64):
        raise ValueError('grade de luz excede o volume de 16 m por eixo')
    field = np.empty((4, 6, *grid[::-1]), dtype='<u4')
    # Móveis e folhas recebem luz, mas não deixam sombras permanentes no piso.
    result = daylight(mesh.vertices, len(mesh.vertices), mesh.indices, static_indices // 3, panes, len(panes),
                      lighting, lamps, len(lamps), reflectance, grid, field, limits)
    if result:
        raise ValueError(f'falha na preparação de luz com Embree: {result}')
    return field, grid, limits[:2]


def draw_batches(meshes, moving, boxes):
    # Ordem idêntica a join_meshes: os índices de cada peça são contíguos.
    batches = bytearray()
    end = 0
    for slot, group in enumerate((meshes, *moving)):
        for i, part in enumerate(group):
            points = part.vertices[:, :3]
            lo, hi = points.min(axis=0), points.max(axis=0)
            wind = slot == 0 and np.any(part.vertices[:, 8] == 1)
            # A dobra mais solta em wind.glsl desloca até 7,3 cm.
            half = (hi - lo) * .5 + (.08 if wind else .0001)
            end += part.indices.size
            # Só prismas maciços podem ocultar outros lotes. Nunca usar a
            # caixa envolvente de um móvel vazado como se fosse uma parede.
            occluder = slot == 0 and i < boxes and np.count_nonzero(half > .38) >= 2
            layer = int(part.vertices[:, 8].max())
            batches.extend(struct.pack('<6f4I', *((lo + hi) * .5), *half, end,
                                       len(moving)+1 if wind else slot, layer, int(occluder)))
    return batches


def footprint(parts, yaw):
    axis = np.array([math.cos(yaw), -math.sin(yaw)])
    basis = np.array([axis, [-axis[1], axis[0]]])
    low, high = np.full(3, np.inf), np.full(3, -np.inf)
    for part in parts:
        p = part.vertices[:, :3]
        plan = p[:, (0, 2)] @ basis.T
        low = np.minimum(low, (*plan.min(axis=0), p[:, 1].min()))
        high = np.maximum(high, (*plan.max(axis=0), p[:, 1].max()))
    center = (low[:2] + high[:2]) * .5 @ basis
    return (*center, *((high[:2] - low[:2]) * .5), *axis, low[2], high[2])


def bake(scene, plan, library, output):
    layers = [glass(), Layer(*drapery.linen(LAYER_SIZE)), Layer(*evidence.atlas())]
    layers.extend(Layer(*pair) for pair in grain(LAYER_SIZE))
    layer_by_key = {'linen': 1}
    meshes = []
    # Folhas na ordem da planta, depois os quatro objetos interativos.
    bodies = list(architecture.leaves(plan.doors))
    table = len(bodies)
    moving = [[] for _ in range(table + 2)]
    bodies.extend([None] * 4)
    clues = np.empty((3, 3), dtype='<f4')

    def layer_index(key, create):
        if key not in layer_by_key:
            if len(layers) == MAX_LAYERS:
                raise ValueError(f'mais de {MAX_LAYERS} materiais em uso; próximo material: {key}')
            layer_by_key[key] = len(layers)
            layers.append(create())
        return layer_by_key[key]

    materials = scene['materials'] | architecture.MATERIALS | grounds.MATERIALS
    for box in plan.boxes:
        material = box['material']
        spec = materials[material]
        index = layer_index(material, lambda: procedural_layer(spec))
        part = box_mesh(box, index, spec.get('pattern'))
        if 'motion' in box:
            moving[box['motion'] - 1].append(part)
        else:
            meshes.append(part)
        if box.get('solid'):
            x, y, z = box['center']
            w, h, d = box['size']
            bodies.append((x, z, w/2, d/2, 1, 0, y-h/2, y+h/2))
    box_count = len(meshes)
    for material, spec in grounds.MATERIALS.items():
        layer_index(material, lambda: procedural_layer(spec))
    meshes.extend(grounds.meshes(make_mesh, layer_by_key, plan.entrances))
    for group, knob in zip(moving, architecture.meshes(make_mesh, layer_by_key, plan.doors)):
        group.append(knob)
    meshes.extend(drapery.meshes(make_mesh, layer_by_key, plan.curtains))
    for boxes in plan.attachments.values():
        for box in boxes:
            material = box['material']
            layer_index(material, lambda: procedural_layer(materials[material]))
    lamp = plan.building.entities[plan.building.id+'/light/abajur'].components
    resident = len(layers)
    files = {}
    records = {}
    for spec in plan.assets:
        role = spec.get('role')
        name = spec['file']
        if name not in files:
            files[name] = Glb(name)
        glb = files[name]
        half_yaw = math.radians(spec.get('yaw', 0)) * 0.5
        instance = transform(spec['position'], np.array((0, math.sin(half_yaw), 0, math.cos(half_yaw))),
                             spec.get('scale', 1.0))
        parts = []
        for primitive, world in glb.primitives(instance):
            material = primitive.get('material')
            index = layer_index(('glb', name, material), lambda: glb.material(material))
            part = glb.mesh(primitive, world, index, layers[index])
            if part.indices.size:
                if role in ('table', 'radiogram'):
                    evidence.remap(glb.filename, part.vertices, spec['position'][1], spec.get('scale', 1))
                parts.append(part)
        if parts:
            solids = spec.get('solid', True)
            slot = {'table': table, 'chair': table+1, 'rug': table+2, 'radiogram': table+3}.get(role)
            if solids or slot is not None:
                bounds = footprint(parts, half_yaw * 2)
                if solids and role != 'rug':
                    plan.building.check_footprint(spec['id'], bounds)
            if slot is not None:
                bodies[slot] = bounds
            elif solids:
                slot = len(bodies)
                bodies.append(bounds)
            # Malhas de acabamento e colisores contíguos pertencem ao mesmo modelo.
            body_count = int(slot is not None)
            for box in plan.attachments.get(spec['id'], ()):
                material = box['material']
                part = box_mesh(box['local'], layer_by_key[material], materials[material].get('pattern'))
                linear = instance[:3, :3]
                v = part.vertices
                v[:, :3] = v[:, :3] @ linear.T + instance[:3, 3]
                v[:, 3:6] = v[:, 3:6] @ (linear.T / spec.get('scale', 1))
                parts.append(part)
                if box.get('solid'):
                    if slot is None:
                        slot = len(bodies)
                    bodies.append(box['footprint'])
                    body_count += 1
            group = moving[slot] if role in ('table', 'chair') else meshes
            group.extend(parts)
            records[id(parts[0])] = dict(path=spec['id'].split('/', 1)[1], body=slot if slot is not None else 0,
                                         bodies=body_count, lamp=lamp.get('mount') == spec['id'],
                                         pose=[*spec['position'], spec.get('yaw', 0), spec.get('scale', 1)],
                                         count=len(parts), vertices=sum(len(p.vertices) for p in parts))
            # Pontos em coordenadas glTF dos objetos de coffee.py e radiogram.py.
            if role == 'table':
                clues[0] = instance[:3] @ (-.186, .505, -.032, 1)
                clues[1] = instance[:3] @ (.267, .55, -.062, 1)
            elif role == 'radiogram':
                clues[2] = instance[:3] @ (-.266, .896, 0, 1)
    del files
    if None in bodies:
        raise ValueError('a ocorrência requer table, chair, rug e radiogram')

    panes = np.asarray(plan.panes, dtype='<f4')
    batches = draw_batches(meshes, moving, box_count)
    static_indices = sum(part.indices.size for part in meshes)
    start = sum(len(part.vertices) for part in meshes)
    for group in moving:
        meshes.extend(group)
    vertex = 0
    for batch, part in enumerate(meshes):
        if record := records.get(id(part)):
            record.update(batch=batch, vertex=vertex)
        vertex += len(part.vertices)
    solid = join_meshes(meshes)
    del meshes
    lighting = scene['lighting']
    directions = np.asarray(lighting['directional_toward_source'], dtype='<f4').reshape(3, 3)
    field, grid, origin = illuminate(library, solid, static_indices, panes, directions, lamp['position'], layers, plan)
    motion = solid.vertices.view(np.uint8)[:, 55]
    for slot, group in enumerate(moving, 1):
        end = start + sum(len(part.vertices) for part in group)
        motion[start:end] = slot
        start = end
    del moving
    # Famílias de microdetalhe: 3 madeira, 4 cal, 5 tecido. Os atlas mistos
    # recebem tecido apenas nas células reservadas à tapeçaria.
    family = np.zeros(len(layers), dtype=np.uint8)
    for key, index in layer_by_key.items():
        if isinstance(key, str):
            pattern = materials[key].get('pattern') if key != 'linen' else 'linen'
            family[index] = {'wood': 3, 'parquet': 3, 'plaster': 4, 'linen': 5}.get(pattern, 0)
        elif Path(key[1]).stem not in ('pendant', 'kilim', 'lamp'):
            family[index] = 3
    vertices = solid.vertices
    detail = vertices.view(np.uint8)[:, 47]
    detail[:] = family[vertices[:, 8].astype(np.intp)]
    for key, index in layer_by_key.items():
        if isinstance(key, str) or not (regions := TEXTILE_REGIONS.get(Path(key[1]).stem)):
            continue
        rows = np.flatnonzero(vertices[:, 8] == index)
        u, v = (8 * vertices[rows, 6:8]).T
        for x, y, size, *_ in regions:
            inside = (u >= x) & (u <= x + size) & (v >= y) & (v <= y + size)
            detail[rows[inside]] = 5
    # A condensação alcança só a nogueira em contato com os vidros,
    # não as outras peças do mesmo material (por exemplo, a gravura).
    damp = vertices.view(np.uint8)[:, 51]
    damp[:] = 0
    frames = np.flatnonzero(vertices[:, 8] == layer_by_key['frame_walnut'])
    for center, horizontal, vertical in panes:
        delta = vertices[frames, :3] - center
        half = np.abs(horizontal) + np.abs(vertical)
        inside = np.all(np.abs(delta) <= half + .101, axis=1)
        damp[frames[inside]] = 255
    windows = join_meshes(list(glazing(panes)))
    windows.indices += len(solid.vertices)
    vertex_count = len(solid.vertices) + len(windows.vertices)
    index_count = solid.indices.size + windows.indices.size
    with output.open('wb') as out:
        out.write(HEADER.pack(b'VIG8', vertex_count, index_count, solid.indices.size, len(layers), LAYER_SIZE,
                              *scene['camera'], *scene['target'], *lamp['position'],
                              *directions.flat, lighting['vertical_fov_degrees'], len(bodies), len(batches)//40,
                              *grid, resident, table, sum(1 << i for i, d in enumerate(plan.doors)
                                                         if d.latch_side < 0), len(plan.zones), *origin))
        out.write(clues)
        out.write(np.asarray(plan.stairs, dtype='<f4'))
        for name, *bounds in plan.zones:
            label = name.encode()
            if len(label) >= 48:
                raise ValueError(f'nome de ambiente muito longo: {name}')
            out.write(struct.pack('<5f48s', *bounds, label))
        out.write(np.asarray(bodies, dtype='<f4'))
        out.write(batches)
        for mesh in (solid, windows):
            out.write(memoryview(mesh.vertices).cast('B'))
        for mesh in (solid, windows):
            out.write(memoryview(mesh.indices).cast('B'))
        for attr in ('base', 'normal'):
            for layer in layers[:resident]:
                out.write(memoryview(getattr(layer, attr)).cast('B'))
        # Miniaturas permanentes: uma virada brusca da câmera nunca precisa
        # esperar o disco. Cada par de mapas completos é lido em uma operação.
        for attr in ('base', 'normal'):
            for layer in layers[resident:]:
                pixels = getattr(layer, attr)
                small = np.empty((256, 256, 4), dtype=np.uint8)
                for c in range(4):
                    channel = pixels[..., c].astype(np.float32) / 255
                    color = attr == 'base' and c < 3
                    if color:
                        channel = srgb_to_linear(channel)
                    mean = channel.reshape(256, 4, 256, 4).mean(axis=(1, 3))
                    small[..., c] = unorm8(linear_to_srgb(mean) if color else mean)
                out.write(small)
        out.write(field)
        day, dusk, night, foliage = valley(4096, 1536)
        panorama = np.empty((*foliage.shape, 4), dtype=np.uint8)
        panorama[..., 3] = foliage
        for image in (day, dusk, night):
            panorama[..., :3] = image
            out.write(panorama)
        for layer in layers[resident:]:
            out.write(memoryview(layer.base).cast('B'))
            out.write(memoryview(layer.normal).cast('B'))
    index = dict(layout=house.layout(plan.building), objects=list(records.values()), bytes=output.stat().st_size)
    output.with_suffix('.edit.json').write_text(json.dumps(index), encoding='utf-8')


def main():
    parser = argparse.ArgumentParser(description='Grava a residência em formato VIG8.')
    parser.add_argument('library', type=Path, metavar='DAYLIGHT')
    parser.add_argument('output', type=Path, metavar='OUTPUT')
    parser.add_argument('--plan', type=Path, default=SCENE_DIR / 'plan.json')
    args = parser.parse_args()
    try:
        scene = house.read_json(SCENE_DIR / 'scene.json')
        bake(scene, house.load(args.plan, scene=scene), args.library, args.output)
    except (OSError, ValueError, KeyError, struct.error, np.linalg.LinAlgError) as error:
        parser.exit(1, f'bake: {error}\n')


if __name__ == '__main__':
    main()
