#!/usr/bin/env python3
import argparse
import ctypes
import fcntl
import hashlib
import inspect
import io
import json
import math
import mmap
import os
import shutil
import struct
from collections import Counter, defaultdict
from contextlib import contextmanager, ExitStack
from dataclasses import asdict, dataclass
from functools import lru_cache
from pathlib import Path
from tempfile import NamedTemporaryFile
from zipfile import BadZipFile

import numpy as np
import PIL
from PIL import Image, ImageFont

import acoustics
import architecture
import case_pickup
import drapery
import evidence
import grounds
import house
import scenery
import sectors
import streets
import unity_finishes
import upholstery
from structure import bounds as box_bounds
from valley import valley
from engraving import engraving
from grain import grain


SCENE_DIR = Path(__file__).resolve().parent
ASSET_DIR = SCENE_DIR.parents[1] / 'game'
BUILD_DIR = SCENE_DIR.parent / 'build' / 'dev'
CACHE_DIR = BUILD_DIR / 'bake-cache'
REPORT = BUILD_DIR / 'bake-report.json'
LAYER_SIZE = 1024
MAX_LAYERS = 128
MAX_BODIES = 8192
HEADER = struct.Struct('<4s5I19f9I2f')
VERTEX_SIZE = 60
PANORAMA_SIZE = (4096, 1536)


def texture_bytes(width, height):
    # Cadeia completa em BC7: 16 bytes por bloco 4x4, até o nível de 1x1.
    return sum(16 * max((width >> i) + 3 >> 2, 1) * max((height >> i) + 3 >> 2, 1)
               for i in range(max(width, height).bit_length()))


LAYER_BYTES = texture_bytes(LAYER_SIZE, LAYER_SIZE)
THUMBNAIL_BYTES = texture_bytes(256, 256)
# Campos escritos pelo solver; os alfas de dia, entardecer e noite são metadados.
LIGHT_BYTES = (slice(36, 47), slice(48, 51), slice(52, 55), slice(56, 59))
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


def encode(value):
    return json.dumps(value, ensure_ascii=False, sort_keys=True, allow_nan=False).encode('utf-8')


def digest(*values):
    key = hashlib.sha256()
    for value in values:
        if isinstance(value, np.ndarray):
            key.update(encode((value.shape, value.dtype.str)))
            data = memoryview(np.ascontiguousarray(value)).cast('B') if value.size else b''
        elif isinstance(value, (bytes, bytearray, memoryview)):
            data = value
        else:
            data = encode(value)
        key.update(struct.pack('<Q', len(data)))
        key.update(data)
    return key.hexdigest()


@lru_cache(maxsize=None)
def source(*functions):
    return digest(*(inspect.getsource(function) for function in functions))


@contextmanager
def staged(path):
    with NamedTemporaryFile(mode='w+b', dir=path.parent, prefix=f'.{path.name}.', delete=False) as file:
        try:
            yield file
        finally:
            Path(file.name).unlink(missing_ok=True)


def replace(file, destination):
    file.flush()
    file.close()
    os.replace(file.name, destination)


class Cache:
    def __init__(self):
        self.stats = defaultdict(Counter)
        self.rebuilt = defaultdict(set)
        self.runtime = (np.__version__, PIL.__version__, LAYER_SIZE)

    def _path(self, kind, resource, suffix):
        directory = CACHE_DIR / kind
        directory.mkdir(parents=True, exist_ok=True)
        return directory / (digest(resource) + suffix)

    def _miss(self, kind, label):
        self.stats[kind]['misses'] += 1
        self.rebuilt[kind].add(label)

    def arrays(self, kind, resource, dependencies, create, *, label=None):
        path = self._path(kind, resource, '.npz')
        key = digest(1, self.runtime, dependencies)
        try:
            with path.open('rb') as file, np.load(file, allow_pickle=False) as data:
                if data['key'].item() == key:
                    self.stats[kind]['hits'] += 1
                    return tuple(data[f'arr_{i}'] for i in range(len(data.files) - 1))
        except FileNotFoundError:
            pass
        except (ValueError, KeyError, BadZipFile, EOFError) as error:
            raise ValueError(f'cache inválido em {path}; remova a entrada e repita a preparação') from error
        self._miss(kind, resource if label is None else label)
        arrays = tuple(create())
        with staged(path) as file:
            np.savez(file, *arrays, key=np.asarray(key))
            replace(file, path)
        return arrays

    def views(self, resource, signature):
        path = self._path('glb', resource, '.json')
        try:
            entry = house.read_json(path)
            return path, entry['views'] if entry['signature'] == signature else {}
        except FileNotFoundError:
            return path, {}

    def report(self):
        return {kind: dict(hits=counts['hits'], misses=counts['misses'],
                           rebuilt=sorted(self.rebuilt[kind]))
                for kind, counts in sorted(self.stats.items())}


@dataclass
class Layer:
    base: np.ndarray
    normal: np.ndarray
    occlusion: np.ndarray | None = None
    uv_set: int = 0
    aux: np.ndarray | None = None
    blend: bool = False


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
    def __init__(self, filename, cache=None):
        self.filename = Path(filename).name
        with (ASSET_DIR / filename).open('rb') as file:
            stat = os.fstat(file.fileno())
            if stat.st_size < 12:
                raise ValueError(f'{filename}: cabeçalho GLB 2 inválido')
            raw = mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ)
        self.signature = [stat.st_dev, stat.st_ino, stat.st_size, stat.st_mtime_ns, stat.st_ctime_ns]
        self.view_path, self.view_keys = cache.views(filename, self.signature) if cache else (None, {})
        self.views_changed = False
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

    def view_key(self, number):
        name = str(number)
        if name not in self.view_keys:
            self.view_keys[name] = digest(self.buffer_view(number))
            self.views_changed = True
        return self.view_keys[name]

    def save_views(self):
        if self.views_changed:
            with staged(self.view_path) as file:
                file.write(encode(dict(signature=self.signature, views=self.view_keys)))
                replace(file, self.view_path)

    def accessor_key(self, number):
        spec = self.data['accessors'][number].copy()
        if 'bufferView' in spec:
            view = spec.pop('bufferView')
            spec['data'] = self.view_key(view)
            spec['stride'] = self.data['bufferViews'][view].get('byteStride')
        if 'sparse' in spec:
            sparse = spec['sparse']
            spec['sparse'] = {'count': sparse['count']}
            for field in ('indices', 'values'):
                entry = sparse[field].copy()
                entry['data'] = self.view_key(entry.pop('bufferView'))
                spec['sparse'][field] = entry
        # Min/max declarados e nomes não participam da leitura.
        for field in ('min', 'max', 'name'):
            spec.pop(field, None)
        return spec

    def mesh_key(self, primitive, world, uv_set):
        keys = {field: self.accessor_key(index) for field, index in primitive['attributes'].items()
                if field in ('POSITION', 'NORMAL', f'TEXCOORD_{uv_set}')}
        indices = self.accessor_key(primitive['indices']) if 'indices' in primitive else None
        return digest(keys, indices, primitive.get('mode', 4), world)

    def material_key(self, material):
        pbr = material.get('pbrMetallicRoughness', {})
        textures = (pbr.get('baseColorTexture'), pbr.get('metallicRoughnessTexture'),
                    material.get('normalTexture'), material.get('occlusionTexture'),
                    material.get('emissiveTexture'))
        images = [self.view_key(self.image_view(texture)) if texture is not None else None
                  for texture in textures]
        return digest(material, images)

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

    def image_view(self, texture):
        number = self.data['textures'][texture['index']]['source']
        return self.data['images'][number]['bufferView']

    def image(self, texture, mode='RGB'):
        with Image.open(io.BytesIO(self.buffer_view(self.image_view(texture)))) as image:
            return image.convert(mode)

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
        emissive = material.get('emissiveTexture')
        uv_sets = {texture.get('texCoord', 0) for texture in (albedo, orm, normal, occlusion, emissive)
                   if texture is not None}
        if len(uv_sets) > 1:
            raise ValueError(f'{self.filename}: use o mesmo conjunto UV em todo o material {index}')

        layer = empty_layer()
        layer.uv_set = next(iter(uv_sets), 0)
        base_factor = np.asarray(pbr.get('baseColorFactor', (1, 1, 1, 1)), dtype=np.float32)
        factor = base_factor[:3]
        albedo_alpha = np.float32(1.0)
        if albedo is None:
            layer.base[..., :3] = unorm8(linear_to_srgb(factor))
        else:
            rg = np.asarray(self.image(albedo, 'RGBA'))
            rgb = rg[..., :3]
            albedo_alpha = rg[..., 3].astype(np.float32) / 255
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
        emissive_factor = np.asarray(material.get('emissiveFactor', (0, 0, 0)), dtype=np.float32)
        layer.blend = material.get('alphaMode', 'OPAQUE') == 'BLEND'
        if np.any(emissive_factor) or layer.blend:
            aux = np.zeros_like(layer.base)
            if np.any(emissive_factor):
                if emissive is None:
                    aux[..., :3] = unorm8(linear_to_srgb(np.clip(emissive_factor, 0, 1)))
                else:
                    emitted = np.asarray(self.image(emissive))
                    for channel in range(3):
                        linear = srgb_to_linear(emitted[..., channel].astype(np.float32) / 255)
                        aux[..., channel] = unorm8(linear_to_srgb(
                            resize_linear_channel(linear * emissive_factor[channel])))
            alpha = albedo_alpha * base_factor[3]
            if isinstance(alpha, np.ndarray):
                aux[..., 3] = unorm8(resize_linear_channel(alpha))
            else:
                aux[..., 3] = unorm8(np.float32(alpha))
            layer.aux = aux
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

    def node_primitives(self, name):
        """Primitivas das malhas dos nós chamados `name`."""
        found = [primitive for node in self.data['nodes'] if node.get('name') == name and 'mesh' in node
                 for primitive in self.data['meshes'][node['mesh']]['primitives']]
        if not found:
            raise ValueError(f'{self.filename}: nenhum nó com malha chamado {name}')
        return found

    def mesh(self, primitive, world, uv_set):
        attributes = primitive['attributes']
        positions = self.accessor(attributes['POSITION'])
        if 'indices' in primitive:
            indices = self.accessor(primitive['indices'])[:, 0]
        else:
            indices = np.arange(len(positions), dtype='<u4')
        faces = triangle_indices(indices, primitive.get('mode', 4))
        uv_name = f'TEXCOORD_{uv_set}'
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
        mesh = make_mesh(positions, normals, uv, 0, 1., faces)
        return mesh, uv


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
        board_tone = rng.uniform(-.25, .25, (8, 2)).astype(np.float32)[row, board]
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
    height = (.00085 * np.tanh(trowel) + .00034 * mottling - .00026 * scuff
              + .00017 * (1 - .65 * scuff) * grit - .00063 * pores)
    return variation, roughness, height


def tile_surface(material):
    """Ladrilho esmaltado com rejunte; `accents` desenha uma trama de losangos."""
    count = material['tiles']
    rng = np.random.default_rng(313 + count)
    t = (np.arange(LAYER_SIZE, dtype=np.float32) + .5) / LAYER_SIZE * count
    cell = np.floor(t).astype(np.intp)
    inner = t - cell - .5
    row, column = cell[:, None], cell[None, :]
    edge = (.5 - np.maximum(np.abs(inner)[:, None], np.abs(inner)[None, :])) / count
    face = smoothstep(.0006, .0024, edge)
    glaze = periodic_field(rng, 9, 11)
    grime = smoothstep(.3, 1.8, periodic_field(rng, 4, 5) + .3 * glaze)
    colors = [srgb_to_linear(np.asarray(c, dtype=np.float32) / 255)
              for c in (material['color'], material['grout'], *material.get('accents', ()))]
    enamel = np.broadcast_to(colors[0], (count, count, 3)).copy()
    i, j = np.indices((count, count))
    for lattice, color in zip((i + j, i - j), (colors[2:] * 2)[:2]):
        enamel[lattice % material.get('lattice', 5) == 0] = color
    enamel *= 1 + rng.uniform(-.22, .22, (count, count, 1)).astype(np.float32)
    shade = 1 + .035 * glaze - .16 * grime
    color = shade[..., None] * (colors[1] + face[..., None] * (enamel[row, column] - colors[1]))
    roughness = .55 * (1 - face) + face * (.022 * glaze + .17 * grime)
    # Cada peça assenta com uma inclinação própria e quebra o reflexo contínuo.
    tilt = rng.uniform(-.018, .018, (2, count, count)).astype(np.float32)[:, row, column] / count
    height = face * (.0011 + tilt[0] * inner[None, :] + tilt[1] * inner[:, None]) + .00005 * glaze
    return color, roughness, height


def procedural_layer(material):
    layer = empty_layer()
    color = srgb_to_linear(np.asarray(material['color'], dtype=np.float32) / 255)
    pattern = material.get('pattern')
    variation = 1.0
    roughness = material['roughness']
    if pattern in ('parquet', 'wood', 'plaster', 'tile'):
        variation, rough_delta, height = (plaster_surface() if pattern == 'plaster'
                                          else tile_surface(material) if pattern == 'tile'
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
    elif pattern == 'tile':
        layer.base[..., :3] = unorm8(linear_to_srgb(variation))
    else:
        layer.base[..., :3] = unorm8(linear_to_srgb(np.asarray(variation)[..., None] * color))
    layer.base[..., 3] = unorm8(roughness)
    layer.normal[..., 3] = unorm8(material['metalness'])
    if 'alpha' in material:
        layer.aux = np.zeros_like(layer.base)
        layer.aux[..., 3] = unorm8(material['alpha'])
        layer.blend = True
    return layer


@lru_cache(maxsize=1024)
def box_grid(nu, nv):
    # Caixas de mesma subdivisão compartilham a grade; só a escala e a posição mudam.
    u, v = np.meshgrid(np.linspace(-0.5, 0.5, nu + 1), np.linspace(-0.5, 0.5, nv + 1))
    start = (np.arange(nv, dtype='<u4')[:, None] * (nu + 1) + np.arange(nu, dtype='<u4')).ravel()
    faces = np.column_stack((start, start + 1, start + nu + 2, start, start + nu + 2, start + nu + 1)).ravel()
    grid = u.ravel(), v.ravel(), faces
    for values in grid:
        values.flags.writeable = False
    return grid


def grain_family(material):
    """Microdetalhe do shader: 3 madeira, 4 cal, 5 tecido, 6 cal com tinta descascada, 7 superfície acesa."""
    if material.get('peeling'):
        return 6
    if material.get('emission'):
        return 7
    return {'wood': 3, 'parquet': 3, 'plaster': 4, 'linen': 5}.get(material.get('pattern'), 0)


def box_mesh(spec, layer, pattern):
    center = [float(c) for c in spec['center']]
    size = [float(s) for s in spec['size']]
    # U × V aponta para fora. As UVs em metros também alinham peças coplanares.
    frames = ((0, 1, 2, 1, 1, -1), (0, -1, 2, -1, 1, -1),
              (1, 1, 0, 1, 2, -1), (1, -1, 0, 1, 2, 1),
              (2, 1, 0, -1, 1, -1), (2, -1, 0, 1, 1, -1))
    grids = []
    for _, _, u_axis, _, v_axis, _ in frames:
        # Amostras mais próximas nas faces largas que recebem luz e sombras de contato.
        spacing = .085 if min(size[u_axis], size[v_axis]) > .24 else .16
        grids.append(box_grid(*(max(1, math.ceil(size[a] / spacing)) for a in (u_axis, v_axis))))
    vertices = np.zeros((sum(u.size for u, _, _ in grids), 15), dtype='<f4')
    vertices[:, 8] = layer
    vertices[:, 9] = 1
    indices = np.empty(sum(faces.size for _, _, faces in grids), dtype='<u4')
    first = index = 0
    for (axis, side, u_axis, u_sign, v_axis, v_sign), (u, v, faces) in zip(frames, grids):
        part = vertices[first:first + u.size]
        along_u = center[u_axis] + u_sign * size[u_axis] * u
        along_v = center[v_axis] + v_sign * size[v_axis] * v
        part[:, axis] = center[axis] + side * 0.5 * size[axis]
        part[:, u_axis] = along_u
        part[:, v_axis] = along_v
        part[:, 3 + axis] = side
        if pattern == 'engraving':
            part[:, 6], part[:, 7] = .5 - u, .5 + v
        else:
            swap = pattern == 'wood' and size[v_axis] > size[u_axis]
            part[:, 7 if swap else 6] = along_u * u_sign
            part[:, 6 if swap else 7] = along_v * v_sign
        np.add(faces, first, out=indices[index:index + faces.size])
        first += u.size
        index += faces.size
    return Mesh(vertices, indices)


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


def diffuse_reflectance(mesh, layers):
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
    return reflectance


def solve_light(library, mesh, yard, order, shadow_indices, panes, lighting, lamps, posts, reflectance, grid, volumes,
                vertex_mask, cell_mask, tail_light=1):
    daylight = ctypes.CDLL(str(library.resolve())).bake_daylight
    floats = np.ctypeslib.ndpointer(dtype='<f4', flags='C_CONTIGUOUS')
    indices = np.ctypeslib.ndpointer(dtype='<u4', flags='C_CONTIGUOUS')
    daylight.argtypes = (floats, ctypes.c_uint32, ctypes.c_uint32, indices, ctypes.c_uint32, indices, ctypes.c_uint32, floats,
                         ctypes.c_uint32, floats, floats, ctypes.c_uint32, ctypes.c_uint32, floats, indices, indices, ctypes.c_char_p, ctypes.c_uint32,
                         ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32)
    daylight.restype = ctypes.c_int
    field = np.empty((4, 6, *grid[::-1]), dtype='<u4')
    # Móveis e folhas recebem luz, mas não deixam sombras permanentes no piso.
    shadow_indices = np.ascontiguousarray(shadow_indices, dtype='<u4')
    order = np.ascontiguousarray(order, dtype='<u4')
    result = daylight(mesh.vertices, len(mesh.vertices), yard, order, len(order), shadow_indices, shadow_indices.size // 3,
                      panes, len(panes), lighting, lamps, len(lamps) - posts, posts, reflectance, grid, field,
                      b''.join(struct.pack('<5f3I', *volume) for volume in volumes), len(volumes),
                      vertex_mask.ctypes.data if vertex_mask is not None else None,
                      cell_mask.ctypes.data if cell_mask is not None else None, tail_light)
    if result:
        raise ValueError(f'falha na preparação de luz com Embree: {result}')
    return field


# Células de 25 cm por casa (X, altura, Z): o terreno inteiro e cinco pavimentos.
VOLUME_CELLS = 72, 64, 104


def light_grid(plan):
    """Atlas da luz indireta: (células do atlas, volumes). Cada casa ocupa uma faixa dele em X.

    Um volume é (x0, z0, x1, z1, topo, célula inicial, largura, profundidade)."""
    volumes, at = [], 0
    height = 0
    for limits in plan.light_volumes():
        x0, z0, x1, z1, top = np.asarray(limits, dtype='<f4')
        cells = np.ceil(4 * np.array([x1-x0, top, z1-z0])).astype(int).tolist()
        if any(n > most for n, most in zip(cells, VOLUME_CELLS)):
            (width, tall, depth), (x, y, z) = (n / 4 for n in cells), (n // 4 for n in VOLUME_CELLS)
            raise ValueError(f'A casa ocupa {width:.0f} m de largura, {depth:.0f} m de profundidade e {tall:.0f} m de '
                             f'altura; o máximo é {x} × {z} × {y} m.')
        volumes.append((*map(float, (x0, z0, x1, z1, top)), at, cells[0], cells[2]))
        at += cells[0]
        height = max(height, cells[1])
    return np.array([at, height, max(volume[-1] for volume in volumes)], dtype='<u4'), volumes


def baked_lamps(lamp, plan, removed):
    """Fontes do pré-cálculo: posição, potência e raio, a principal primeiro."""
    return [[*lamp['position'], 0 if lamp.get('mount') in removed else lamp['power'], lamp['radius']],
            *[[*l['position'], l.get('power', .78), l.get('radius', .22)] for l in plan.lights
              if l.get('mount') not in removed]]


def prepare_light(cache, library, mesh, yard, order, shadow_indices, panes, lighting, lamps, posts, layers, grid,
                  volumes, vertex_mask, cell_mask, tail_light=1, reflectance=None):
    """Grava a luz indireta nos vértices e devolve a grade. As `posts` últimas lâmpadas são da rua."""
    if reflectance is None:
        reflectance = diffuse_reflectance(mesh, layers)
    lamps = np.array(lamps, dtype='<f4')
    vertices = mesh.vertices.view(np.uint8)

    def calculate():
        metadata = vertices[:, [47, 51, 55, 59]].copy()
        field = solve_light(library, mesh, yard, order, shadow_indices, panes, lighting, lamps, posts, reflectance,
                            grid, volumes, vertex_mask, cell_mask, tail_light)
        vertices[:, [47, 51, 55, 59]] = metadata
        return field

    # Nunca satisfazer um preparo localizado com o resultado salvo do solver.
    if vertex_mask is not None:
        return calculate()

    def build():
        field = calculate()
        return vertices[:, 36:].copy(), field

    key = digest(library.read_bytes(), source(solve_light),
                 mesh.vertices[:, :6], mesh.vertices[:, 8:10], shadow_indices,
                 panes, lighting, lamps, posts, reflectance, grid, volumes, yard, order, tail_light)
    data, field = cache.arrays('lighting', str(library.resolve()), key, build, label='luz global')
    for columns in LIGHT_BYTES:
        vertices[:, columns] = data[:, columns.start - 36:columns.stop - 36]
    return field


def draw_batches(meshes, moving, boxes, extra_flags=None):
    # Ordem idêntica a join_meshes: os índices de cada peça são contíguos.
    batches = bytearray()
    end = 0
    for slot, group in enumerate((meshes, *moving)):
        for i, part in enumerate(group):
            points = part.vertices[:, :3]
            lo, hi = points.min(axis=0), points.max(axis=0)
            wind = slot == 0 and np.any(part.vertices[:, 8] == 1)
            # A dobra mais solta em wind.slang desloca até 7,3 cm.
            half = (hi - lo) * .5 + (.08 if wind else .0001)
            end += part.indices.size
            # Só prismas maciços podem ocultar outros lotes. Nunca usar a
            # caixa envolvente de um móvel vazado como se fosse uma parede.
            occluder = slot == 0 and i < boxes and np.count_nonzero(half > .38) >= 2
            layer = int(part.vertices[:, 8].max())
            flags = int(occluder) | (extra_flags.get(id(part), 0) if extra_flags else 0)
            batches.extend(struct.pack('<6f4I', *((lo + hi) * .5), *half, end,
                                       len(moving)+1 if wind else slot, layer, flags))
    return batches


def navigation(plan):
    # As peças das lajes já foram cortadas pelo dano. Setores continuam servindo
    # para nomes e iluminação, não como superfícies transitáveis.
    slabs, flights = [], []
    for entity in plan.building.entities.values():
        if entity.kind in ('floor', 'ceiling'):
            for box in entity.boxes:
                (x0, x1), (bottom, top), (z0, z1) = box_bounds(box)
                slabs.append((x0, z0, x1, z1, bottom, top))
        elif entity.kind == 'stairs':
            fields = entity.components
            flights.append((*fields['rect'], fields.get('feet', 3 * fields['floor'])))
    data = bytearray(struct.pack('<4s2I', b'NAV1', len(slabs), len(flights)))
    data.extend(np.asarray(slabs, dtype='<f4').tobytes())
    data.extend(np.asarray(flights, dtype='<f4').tobytes())
    return data


def light_table(volumes, doors):
    """Seções VOL1 e DOR1: o lugar de cada casa no atlas de luz e o lado do trinco de cada folha."""
    data = bytearray(struct.pack('<4sI', b'VOL1', len(volumes)))
    for x0, z0, *_, at, width, depth in volumes:
        data.extend(struct.pack('<2f3I', x0, z0, at, width, depth))
    data.extend(struct.pack('<4sI', b'DOR1', len(doors)))
    data.extend(bytes(door.latch_side < 0 for door in doors))
    return data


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


def cached_layer(cache, kind, key, dependencies, create, *, label=None):
    def build():
        layer = create()
        tail = []
        if layer.occlusion is not None:
            tail.append(layer.occlusion)
        if layer.aux is not None:
            tail.append(layer.aux)
        return (layer.base, layer.normal, np.asarray(layer.uv_set),
                np.asarray(int(layer.blend), dtype=np.uint8),
                np.asarray(int(layer.occlusion is not None), dtype=np.uint8),
                np.asarray(int(layer.aux is not None), dtype=np.uint8), *tail)

    base, normal, uv, blend, has_occlusion, has_aux, *tail = cache.arrays(
        kind, key, (dependencies, 'aux-v1'), build, label=label)
    occlusion = None
    aux = None
    position = 0
    if int(has_occlusion.item()):
        occlusion = tail[position]
        position += 1
    if int(has_aux.item()):
        aux = tail[position]
    return Layer(base, normal, occlusion, int(uv.item()), aux, bool(int(blend.item())))


def cached_meshes(cache, key, dependencies, create, *, label=None):
    arrays = iter(cache.arrays('geometry', key, dependencies,
                               lambda: (a for mesh in create() for a in (mesh.vertices, mesh.indices)),
                               label=label))
    return [Mesh(vertices, indices) for vertices, indices in zip(arrays, arrays, strict=True)]


def mounted_box(box, pattern, instance, scale):
    part = box_mesh(box, 0, pattern)
    linear = instance[:3, :3]
    v = part.vertices
    v[:, :3] = v[:, :3] @ linear.T + instance[:3, 3]
    v[:, 3:6] = v[:, 3:6] @ (linear.T / scale)
    return part


def room_names(plan):
    return {entity.id.rsplit('/', 1)[-1]: entity.components['name']
            for entity in plan.building.entities.values() if entity.kind == 'room'}


def find_zone(plan, rooms, room):
    needle = room.strip().casefold()
    ids = [key for key in rooms if key.casefold() == needle]
    matches = ids or [key for key, name in rooms.items() if name.casefold() == needle]
    if len(matches) != 1:
        raise ValueError(f'ambiente inexistente ou ambíguo: {room!r}; use um ID: {", ".join(rooms)}')
    identifier = matches[0]
    return identifier, next(zone for zone in plan.zones if zone[0] == rooms[identifier])


def zone_vertices(meshes, zone, skipped, slabs):
    _, x0, z0, x1, z1, floor = zone
    mask = np.zeros(sum(len(mesh.vertices) for mesh in meshes), dtype=bool)
    start = 0
    for mesh in meshes:
        points = mesh.vertices[:, :3]
        end = start + len(points)
        if id(mesh) not in skipped:
            inside = (points[:, 1] >= floor) & (points[:, 1] < floor + 3)
            for axis, lo, hi in ((0, np.float32(x0), np.float32(x1)), (2, np.float32(z0), np.float32(z1))):
                positions = points[:, axis]
                # Na costura, uma face vertical pertence ao lado para o qual
                # ela conduz luz. Uma face tangente segue o interior da peça.
                # Lajes têm dono explícito; assim não pintamos o piso vizinho.
                direction = mesh.vertices[:, axis + 3]
                edge = (positions == lo) | (positions == hi)
                zero = edge if id(mesh) in slabs else edge & (np.abs(direction) < 1e-6)
                if np.any(zero):
                    direction = direction.copy()
                    center = (positions.min() + positions.max()) * .5
                    direction[zero] = center - positions[zero]
                inside &= ((positions > lo) | ((positions == lo) & (direction >= 0)))
                inside &= ((positions < hi) | ((positions == hi) & (direction < 0)))
            mask[start:end] = inside
        start = end
    return mask


def zone_cells(zone, grid, origin):
    x0, z0, x1, z1, floor = np.asarray(zone[1:], dtype='<f4')
    x, y, z = (base + np.float32(.125) + np.float32(.25) * np.arange(size, dtype='<f4')
               for base, size in zip((origin[0], np.float32(0), origin[1]), grid, strict=True))
    # Mesmos centros de volume() e intervalos semiabertos da navegação.
    return ((z >= z0) & (z < z1))[:, None, None] & ((y >= floor) & (y < floor + 3))[None, :, None] \
        & ((x >= x0) & (x < x1))[None, None, :]


def require_base(output, index_path):
    try:
        index = house.read_json(index_path)
        with output.open('rb') as package:
            raw = package.read(HEADER.size)
        if not isinstance(index, dict) or len(raw) != HEADER.size or raw[:4] != b'VIG9':
            raise ValueError('cabeçalho VIG9 ou índice inválido')
        return index
    except (OSError, ValueError) as error:
        raise ValueError(f'base VIG9 ausente ou inválida ({error}); execute a preparação completa, sem --room') from error


def validate_base(data, prefix, solid, windows, index, objects, layer_names, rooms, expected_size):
    def incompatible(reason):
        raise ValueError(f'base VIG9 incompatível ({reason}); execute a preparação completa, sem --room')

    # Pular apenas câmera, direções, abajur e FOV, que são globais e não
    # mudam no recorte. Layout aqui é o leiaute binário, não a revisão de
    # autoria: house.layout também muda quando se edita uma fonte de luz.
    grid_header = struct.calcsize('<4s5I19f')
    if len(data) != expected_size or data[:24] != prefix[:24] or data[grid_header:len(prefix)] != prefix[grid_header:]:
        incompatible('seções, setores ou grade diferentes')
    lighting_header = struct.unpack_from('<19f', data, 24)
    if not all(map(math.isfinite, lighting_header)) or not 0 < lighting_header[-1] < 180:
        incompatible('câmera ou iluminação global inválida no cabeçalho')
    layout = index.get('layout')
    if (index.get('bytes') != expected_size or not isinstance(layout, str) or len(layout) != 64
            or any(char not in '0123456789abcdef' for char in layout)):
        incompatible('índice não descreve este pacote')
    if 'layers' in index and index['layers'] != layer_names:
        incompatible('ordem ou identidade dos materiais diferente')
    if 'rooms' in index and index['rooms'] != rooms:
        incompatible('identidade dos ambientes diferente')
    previous = index.get('objects')
    if not isinstance(previous, list) or len(previous) != len(objects):
        incompatible('lista de objetos diferente')
    for old, current in zip(previous, objects, strict=True):
        if not isinstance(old, dict) or any(old.get(key) != value for key, value in current.items() if key != 'lamp'):
            incompatible('lotes ou poses dos objetos diferentes')

    vertices, indices = len(prefix), len(prefix) + VERTEX_SIZE * (len(solid.vertices) + len(windows.vertices))
    for i, mesh in enumerate((solid, windows)):
        count = len(mesh.vertices)
        old = np.ndarray((count, VERTEX_SIZE), dtype=np.uint8, buffer=data, offset=vertices)
        current = mesh.vertices.view(np.uint8)
        immutable = (slice(0, 36), 47, 51, 55, 59) if i == 0 else (slice(None),)
        if any(not np.array_equal(old[:, columns], current[:, columns]) for columns in immutable):
            incompatible('geometria ou atributos não luminosos dos vértices diferentes')
        old_indices = np.ndarray(mesh.indices.shape, dtype='<u4', buffer=data, offset=indices)
        if not np.array_equal(old_indices, mesh.indices):
            incompatible('ordem dos triângulos diferente')
        vertices += count * VERTEX_SIZE
        indices += mesh.indices.nbytes


def patch_light(data, vertex_offset, volume_offset, solid, field, vertex_mask, cell_mask):
    current = solid.vertices.view(np.uint8)
    vertices = np.ndarray(current.shape, dtype=np.uint8, buffer=data, offset=vertex_offset)
    for columns in LIGHT_BYTES:
        vertices[vertex_mask, columns] = current[vertex_mask, columns]
    volume = np.ndarray(field.shape, dtype='<u4', buffer=data, offset=volume_offset)
    volume[:, :, cell_mask] = field[:, :, cell_mask]


def thumbnail(pixels, attr):
    small = np.empty((256, 256, 4), dtype=np.uint8)
    for c in range(4):
        channel = pixels[..., c].astype(np.float32) / 255
        color = attr == 'base' and c < 3
        if color:
            channel = srgb_to_linear(channel)
        mean = channel.reshape(256, 4, 256, 4).mean(axis=(1, 3))
        small[..., c] = unorm8(linear_to_srgb(mean) if color else mean)
    return small


def compress(cache, library, label, attr, pixels):
    def create():
        height, width = pixels.shape[:2]
        blocks = np.empty(texture_bytes(width, height), dtype=np.uint8)
        encode_texture = ctypes.CDLL(str(library.resolve())).compress_texture
        encode_texture.argtypes = (ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p)
        encode_texture.restype = None
        encode_texture(pixels.ctypes.data, width, height, attr == 'base', blocks.ctypes.data)
        return blocks,

    pixels = np.ascontiguousarray(pixels)
    key = digest(pixels, (SCENE_DIR / 'blocks.cpp').read_bytes())
    return cache.arrays('blocks', (label, attr), key, create, label=label)[0]


def write_package(out, prefix, solid, windows, layers, layer_names, resident, field, cache, library):
    out.write(prefix)
    for mesh in (solid, windows):
        out.write(mesh.vertices)
    for mesh in (solid, windows):
        out.write(mesh.indices)
    for attr in ('base', 'normal'):
        for layer, label in zip(layers[:resident], layer_names):
            out.write(compress(cache, library, label, attr, getattr(layer, attr)))
    # Miniaturas permanentes: os níveis de 256 texels para baixo de cada mapa completo.
    pages = [[compress(cache, library, label, attr, getattr(layer, attr)) for attr in ('base', 'normal')]
             for layer, label in zip(layers[resident:], layer_names[resident:], strict=True)]
    for maps in zip(*pages, strict=True):
        for blocks in maps:
            out.write(blocks[-THUMBNAIL_BYTES:])
    out.write(field)
    panorama = cache.arrays('panorama', 'vale', (PANORAMA_SIZE, source(inspect.getmodule(valley))),
                            lambda: valley(*PANORAMA_SIZE))
    day, dusk, night, foliage = panorama
    rgba = np.empty((*foliage.shape, 4), dtype=np.uint8)
    rgba[..., 3] = foliage
    for name, image in (('dia', day), ('entardecer', dusk), ('noite', night)):
        rgba[..., :3] = image
        out.write(compress(cache, library, f'vale: {name}', 'base', rgba))
    for maps in pages:
        for blocks in maps:
            out.write(blocks)


def bake(scene, plan, library, output, room=None, removed=(), *, report_path=REPORT, houses=()):
    cache = Cache()
    neighborhood = plan if hasattr(plan, 'compose') else None
    if neighborhood is not None and room is not None:
        raise ValueError('prepare o bairro completo, sem restringir a iluminação a um ambiente')
    rooms = room_names(plan) if neighborhood is None else None
    zone = find_zone(plan, rooms, room) if room is not None else None
    index_path = output.with_suffix('.edit.json')
    base_index = require_base(output, index_path) if zone is not None else None
    layers = [cached_layer(cache, 'procedural', 'glass',
                           source(glass, empty_layer, periodic_field, smoothstep, height_slopes, unit_vectors, unorm8),
                           glass),
              cached_layer(cache, 'procedural', 'linen', source(drapery.linen, drapery._branch, drapery._unit),
                           lambda: Layer(*drapery.linen(LAYER_SIZE))),
              cached_layer(cache, 'procedural', 'evidence', (
                  source(evidence), *[digest(Path(ImageFont.truetype(name, 24).path).read_bytes())
                                      for name in ('DejaVuSerif-Bold.ttf', 'DejaVuSans.ttf')]),
                           lambda: Layer(*evidence.atlas()))]
    layer_names = ['vidro', 'linho', 'atlas de evidências',
                   'microdetalhe de madeira', 'microdetalhe de cal', 'microdetalhe de tecido']
    grains = cache.arrays('procedural', 'grain', source(inspect.getmodule(grain)),
                          lambda: (array for pair in grain(LAYER_SIZE) for array in pair))
    layers.extend(Layer(*pair) for pair in zip(grains[::2], grains[1::2], strict=True))
    layer_by_key = {'linen': 1}
    meshes = []
    removed_meshes = []

    def layer_index(key, label, create):
        if key not in layer_by_key:
            if len(layers) == MAX_LAYERS:
                raise ValueError(f'mais de {MAX_LAYERS} materiais em uso; próximo material: {key}')
            layer_by_key[key] = len(layers)
            layers.append(create())
            layer_names.append(label)
        return layer_by_key[key]

    materials = (scene['materials'] | architecture.MATERIALS | grounds.MATERIALS | case_pickup.MATERIALS |
                 scenery.MATERIALS | streets.MATERIALS)

    def procedural_index(material):
        def create():
            spec = materials[material]
            code = [source(procedural_layer, empty_layer, unorm8, srgb_to_linear, linear_to_srgb)]
            pattern = spec.get('pattern')
            if pattern in ('wood', 'parquet', 'plaster', 'tile'):
                generator = {'plaster': plaster_surface, 'tile': tile_surface}.get(pattern, wood_surface)
                code.append(source(generator, periodic_field, smoothstep, height_slopes, unit_vectors))
            elif pattern == 'engraving':
                code.append(source(inspect.getmodule(engraving)))
            return cached_layer(cache, 'procedural', ('material', material), (spec, code),
                                lambda: procedural_layer(spec), label=material)

        return layer_index(material, f'procedural: {material}', create)

    if neighborhood is not None:
        plan = neighborhood.compose(layer_names, procedural_index)
        rooms = {zone[0]: zone[0] for zone in plan.zones}
        # Casa que pode ter abajur e objetos interativos, e tem a picape; None na área do bairro.
        home = neighborhood.primary
        primary = (0., 0., 0.) if home is None else neighborhood.positions[home]
    else:
        home, primary = plan.building.id, (0., 0., 0.)
    # Folhas na ordem das plantas, depois os quatro objetos interativos da casa primária.
    bodies = list(architecture.leaves(plan.doors))
    table = len(bodies)
    moving = [[] for _ in range(table + 2)]
    bodies.extend([None] * 4)
    # Camada de cada corpo no atlas, ou o material do som de quem não tem uma só.
    sounds = [None] * len(bodies)
    clues = np.zeros((3, 3), dtype='<f4')
    extra_flags = {}

    entities = plan.building.entities
    box_resources = {}
    excluded_boxes = set()
    for entity in entities.values():
        for i, box in enumerate(entity.boxes):
            box_resources.setdefault(id(box), (entity.id, i))
            if zone is not None and (
                    entity.kind in ('floor', 'ceiling') and
                    entities[entity.rooms[0]].components['name'] != zone[1][0] or
                    entity.id.removeprefix(plan.building.id + '/').split('/')[0]
                    in ('grounds', 'boundary', 'gate', 'post')):
                excluded_boxes.add(id(box))
    slab_boxes = {id(box) for entity in entities.values() if entity.kind in ('floor', 'ceiling')
                  for box in entity.boxes} if zone is not None else set()
    skipped = set()
    slabs = set()
    prism_source = source(box_mesh, box_grid)


    def prism(identity, box, index, *, transform_box=None):
        pattern = materials[box['material']].get('pattern')
        pattern = pattern if pattern in ('wood', 'engraving') else None
        key = (box['center'], box['size'], pattern, prism_source)
        if transform_box is None:
            factory = lambda: (box_mesh(box, 0, pattern),)
        else:
            instance, scale = transform_box
            key = (*key, digest(instance), scale, source(mounted_box))
            factory = lambda: (mounted_box(box, pattern, instance, scale),)
        part, = cached_meshes(cache, ('box', identity), key, factory, label='prismas da planta')
        part.vertices[:, 8] = index
        return part
    for i, box in enumerate(plan.boxes):
        index = procedural_index(box['material'])
        part = prism(box_resources.get(id(box), ('planta', i)), box, index)
        if id(box) in excluded_boxes:
            skipped.add(id(part))
        elif id(box) in slab_boxes:
            slabs.add(id(part))
        if 'motion' in box:
            moving[box['motion'] - 1].append(part)
            if sounds[box['motion'] - 1] is None:
                sounds[box['motion'] - 1] = index
        else:
            meshes.append(part)
        if box.get('solid'):
            x, y, z = box['center']
            w, h, d = box['size']
            bodies.append((x, z, w/2, d/2, 1, 0, y-h/2, y+h/2))
            sounds.append(index)
    box_count = len(meshes)
    ground_layers = {key: procedural_index(key) for key in (
        *grounds.MATERIALS, grounds._WOOD, grounds._PLASTER, grounds._BARK, grounds._IVORY)}
    lots = [((0., 0., 0.), plan.outlines, plan.entrances)] if neighborhood is None else neighborhood.lots()
    for position, outlines, entrances in lots:
        key = 'grounds' if neighborhood is None else ('lote', outlines, tuple(map(tuple, entrances)))
        outside = cached_meshes(cache, key, (source(grounds, make_mesh), ground_layers, outlines, entrances),
                                lambda: grounds.meshes(make_mesh, ground_layers, outlines, entrances), label='terreno')
        if neighborhood is not None:
            neighborhood.place_lot(outside, position, ground_layers[grounds._IRON])
        meshes.extend(outside)
        skipped.update(map(id, outside))
    outside = []
    if neighborhood is not None:
        meshes.append(neighborhood.plain(make_mesh, procedural_index))
        for material in neighborhood.PALETTE:
            procedural_index(material)
    if home is not None:
        pickup_layers = {key: procedural_index(key) for key in case_pickup.LAYERS}
        pickup = cached_meshes(cache, 'pickup', (source(case_pickup, grounds, make_mesh), pickup_layers),
                               lambda: case_pickup.meshes(make_mesh, pickup_layers), label='picape')
        if any(primary):
            for part in pickup:
                part.vertices[:, :3] += primary
        meshes.extend(pickup)
        skipped.update(map(id, pickup))
        px, py, pz = primary
        x, z, half_x, half_z, bottom, top = case_pickup.BODY
        bodies.append((px+x, pz+z, half_x, half_z, 1, 0, py+bottom, py+top))
        sounds.append(acoustics.body('metal'))
    for i, (group, door) in enumerate(zip(moving, plan.doors)):
        brass = layer_by_key['brass']
        group.extend(cached_meshes(cache, ('door', i), (source(architecture, make_mesh), asdict(door), brass),
                                   lambda: architecture.meshes(make_mesh, {'brass': brass}, (door,)),
                                   label='ferragens das portas'))
    curtain_layers = {key: layer_by_key[key] for key in (
        'linen', 'frame_walnut', 'brass', 'frame_fillet', 'frame_recess')} if plan.curtains else {}
    curtain_code = digest(
        source(drapery.meshes, drapery._emit, drapery._curtain, drapery._panel,
               drapery._silhouette, drapery._ease, drapery._turned, drapery._sweep,
               drapery._faces, drapery._unit, architecture._Wall.point, make_mesh),
        (drapery._ROD_Y, drapery._ROD_Z, drapery._COLUMNS, drapery._ROWS, drapery._GATHER),
        drapery._SUPPORTS, drapery._SILHOUETTE_V, drapery._SILHOUETTE_X)
    for i, (wall, center) in enumerate(plan.curtains):
        meshes.extend(cached_meshes(cache, ('curtain', i),
                                    (curtain_code, asdict(wall), center, curtain_layers),
                                    lambda: drapery.meshes(make_mesh, curtain_layers, ((wall, center),)),
                                    label='cortinas e varões'))
    for boxes in plan.attachments.values():
        for box in boxes:
            material = box['material']
            procedural_index(material)
    lamp = None if home is None else plan.building.entities.get(home+'/light/abajur')
    if lamp is None:
        # O motor trata a primeira lâmpada como a principal: sem abajur, ela não emite nada.
        x0, z0, x1, z1, top = plan.light_limits()
        lamp = dict(position=((x0+x1)/2, top/2, (z0+z1)/2), power=0, radius=.22)
    else:
        lamp = lamp.components
    resident = len(layers)
    files = {}
    pending_parts = []
    records = {}
    shared_materials = {}
    # Modelos de acabamento fixo ficam depois das fontes Unity e não gastam a faixa editável.
    fixed_finish = tuple(scene.get('fixed_finish_models', ()))
    sources_appended = False
    for spec in sorted(plan.assets, key=lambda spec: spec['file'].startswith(fixed_finish)):
        if not sources_appended and spec['file'].startswith(fixed_finish):
            unity_finishes.append_layers(layers, layer_names, Layer)
            sources_appended = True
        authored_role = spec.get('role')
        secondary = neighborhood is not None and (home is None or not spec['id'].startswith(home + '/'))
        role = None if secondary else authored_role
        name = spec['file']
        if name not in files:
            files[name] = Glb(name, cache)
        glb = files[name]
        half_yaw = math.radians(spec.get('yaw', 0)) * 0.5
        instance = transform(spec['position'], np.array((0, math.sin(half_yaw), 0, math.cos(half_yaw))),
                             spec.get('scale', 1.0))
        parts = []
        # Peças do modelo que trocam o próprio material por um da cena (vidro, por exemplo).
        replaced = {id(primitive): key for node, key in scene.get('model_materials', {}).get(name, {}).items()
                    for primitive in glb.node_primitives(node)}
        for i, (primitive, world) in enumerate(glb.primitives(instance)):
            material = primitive.get('material')
            definition = {} if material is None else glb.data['materials'][material]
            label = f'{name} — {definition.get("name") or "material sem nome"}'
            if material is not None:
                label += f' (índice {material})'
            glb_code = source(Glb.material, Glb.image, Glb.image_view, Glb.data_image, empty_layer,
                              srgb_to_linear, linear_to_srgb, resize_linear_channel, unorm8, unit_vectors)

            regions = TEXTILE_REGIONS.get(Path(name).stem)
            if glb.filename in ('sofa.glb', 'armchair.glb'):
                finish = source(upholstery)
            elif definition.get('name') == Path(name).stem and regions:
                finish = source(apply_textile_detail, smoothstep, height_slopes)
            else:
                finish = None
            content = glb.material_key(definition)
            layer_key = ('glb', name, material)
            if finish is None and not regions:
                # Modelos com o mesmo material dividem a camada do primeiro que o usa.
                layer_key = shared_materials.setdefault(content, layer_key)

            def imported_layer():
                return cached_layer(cache, 'materials', (name, material), (glb_code, content, finish, regions),
                                    lambda: glb.material(material), label=label)

            index = (procedural_index(replaced[id(primitive)]) if id(primitive) in replaced
                     else layer_index(layer_key, label, imported_layer))
            layer = layers[index]
            mesh_key = digest(glb.mesh_key(primitive, world, layer.uv_set),
                              source(Glb.mesh, Glb.accessor, Glb.read_elements, make_mesh,
                                     unit_vectors, triangle_indices), COMPONENT_TYPES, ELEMENT_WIDTHS)

            def geometry():
                part, uv = glb.mesh(primitive, world, layer.uv_set)
                if uv.dtype == np.dtype('<f4'):
                    return part.vertices, part.indices
                return part.vertices, part.indices, uv

            identity = (spec['id'], name, i)
            vertices, indices, *original_uv = cache.arrays('geometry', identity, mesh_key, geometry, label=name)
            part = Mesh(vertices, indices)
            vertices[:, 8] = index
            if layer.occlusion is not None:
                # A oclusão do atlas não participa da malha nem de sua invalidação.
                uv = original_uv[0] if original_uv else vertices[:, 6:8]
                vertices[:, 9] = sample_occlusion(layer.occlusion, uv)
            if part.indices.size:
                if role in ('table', 'radiogram'):
                    evidence.remap(glb.filename, part.vertices, spec['position'][1], spec.get('scale', 1))
                pending_parts.append((part, index))
                parts.append(part)
        if parts:
            solids = spec.get('solid', True)
            if secondary and authored_role in ('table', 'chair', 'rug', 'radiogram'):
                solids = authored_role != 'rug'
            slot = {'table': table, 'chair': table+1, 'rug': table+2, 'radiogram': table+3}.get(role)
            if solids or slot is not None:
                bounds = footprint(parts, half_yaw * 2)
                if solids and authored_role != 'rug':
                    plan.building.check_footprint(spec['id'], bounds)
            if slot is not None:
                bodies[slot] = bounds
                sounds[slot] = acoustics.body(acoustics.model(name))
            elif solids:
                slot = len(bodies)
                bodies.append(bounds)
                sounds.append(acoustics.body(acoustics.model(name)))
            # Malhas de acabamento e colisores contíguos pertencem ao mesmo modelo.
            body_count = int(slot is not None)
            for i, box in enumerate(plan.attachments.get(spec['id'], ())):
                material = box['material']
                part = prism((spec['id'], 'acabamento', i), box['local'], layer_by_key[material],
                             transform_box=(instance, spec.get('scale', 1)))
                parts.append(part)
                if box.get('solid'):
                    if slot is None:
                        slot = len(bodies)
                    bodies.append(box['footprint'])
                    sounds.append(layer_by_key[material])
                    body_count += 1
            if role in ('table', 'chair'):
                moving[slot].extend(parts)
            elif spec['id'] in removed:
                removed_meshes.extend(parts)
            else:
                meshes.extend(parts)
            if zone is not None and not entities[spec['id']].rooms:
                skipped.update(map(id, parts))
            path = spec['id'] if neighborhood is not None else spec['id'].split('/', 1)[1]
            records[id(parts[0])] = dict(path=path, body=slot if slot is not None else 0,
                                         bodies=body_count, lamp=lamp.get('mount') == spec['id'],
                                         pose=[*spec['position'], spec.get('yaw', 0), spec.get('scale', 1)],
                                         count=len(parts), vertices=sum(len(p.vertices) for p in parts))
            # Pontos em coordenadas glTF dos objetos de coffee.py e radiogram.py.
            if role == 'table':
                clues[0] = instance[:3] @ (-.186, .505, -.032, 1)
                clues[1] = instance[:3] @ (.267, .55, -.062, 1)
            elif role == 'radiogram':
                clues[2] = instance[:3] @ (-.266, .896, 0, 1)
    if not sources_appended:
        unity_finishes.append_layers(layers, layer_names, Layer)
    if neighborhood is not None:
        # Os materiais só da rua ficam depois da faixa editável, que os cômodos já ocupam.
        outside = neighborhood.chunks(cache, procedural_index)
    aux_layers = {}
    for index in sorted({index for _, index in pending_parts}):
        layer = layers[index]
        if layer.aux is None:
            continue
        if len(layers) >= MAX_LAYERS:
            raise ValueError(f'mais de {MAX_LAYERS} materiais em uso; próximo auxiliar: {layer_names[index]}')
        aux_layers[index] = len(layers)
        layers.append(Layer(layer.aux, np.zeros_like(layer.normal)))
        layer_names.append(f'auxiliar: {layer_names[index]}')
    for part, index in pending_parts:
        layer = layers[index]
        aux_index = aux_layers.get(index)
        vertices = part.vertices.view(np.uint8)
        vertices[:, 59] = aux_index + 1 if aux_index is not None else 0
        flags = extra_flags.get(id(part), 0)
        if layer.blend:
            flags |= 8
        if aux_index is not None:
            flags |= (aux_index + 1) << 8
        if flags:
            extra_flags[id(part)] = flags
    for file in files.values():
        file.save_views()
    del files
    absent = bodies[table:table+4] == [None] * 4
    if absent:
        # Os índices dos quatro objetos são fixos no motor: corpos sem volume, que o Studio marca como retirados.
        x, _, z = lamp['position']
        bodies[table:table+4] = [(x, z, 0, 0, 1, 0, -100, -100)] * 4
        sounds[table:table+4] = [acoustics.body('madeira')] * 4
    if None in bodies:
        raise ValueError('a planta precisa ter table, chair, rug e radiogram, ou nenhum deles')
    if neighborhood is not None:
        # No fim da lista, para que o cenário não mude o número de nenhum corpo das casas.
        for box in neighborhood.volumes():
            (x, y, z), (w, h, d) = box['center'], box['size']
            bodies.append((x, z, w/2, d/2, 1, 0, y-h/2, y+h/2))
            sounds.append(acoustics.body(box['sound']))
    if len(bodies) > MAX_BODIES or len(plan.zones) > 1024:
        raise ValueError(f'O lugar passa do limite de {MAX_BODIES} colisores ou de 1024 ambientes do pacote')

    panes = np.asarray(plan.panes, dtype='<f4').reshape(-1, 3, 3)
    # Conservar as malhas para desfazer e alternar casas, sem projetar
    # sombra permanente de objetos retirados na iluminação pré-calculada.
    static_indices = sum(part.indices.size for part in meshes)
    blend_ranges = []
    offset = 0
    for part in meshes:
        size = part.indices.size
        if extra_flags.get(id(part), 0) & 8:
            blend_ranges.append((offset, offset + size))
        offset += size
    meshes.extend(removed_meshes)
    batches = draw_batches(meshes, moving, box_count, extra_flags)
    moving_vertices = sum(len(part.vertices) for part in meshes)
    for group in moving:
        meshes.extend(group)
    vertex = 0
    for batch, part in enumerate(meshes):
        if record := records.get(id(part)):
            record.update(batch=batch, vertex=vertex)
        vertex += len(part.vertices)
    vertex_mask = zone_vertices(meshes, zone[1], skipped, slabs) if zone is not None else None
    inside = len(meshes)
    meshes.extend(mesh for chunk in outside for _, mesh in chunk.parts)
    ends = [vertices := 0] + [vertices := vertices + len(mesh.vertices) for mesh in meshes]
    index_ends = [indices := 0] + [indices := indices + mesh.indices.size for mesh in meshes]
    # Uma malha só para o cálculo da luz: o pacote, o exterior que faz sombra e, por fim, o detalhe dele.
    everything = join_meshes(meshes)
    shading = inside + sum(len(chunk.parts) for chunk in outside if chunk.kind != sectors.NEAR)
    yard, solved = ends[inside], ends[shading]
    # Bairros com várias casas jogáveis resolvem cada uma em um processo
    # próprio: o solver cuida do que é compartilhado e as casas ficam na
    # Fase A, luz de base remendada depois, casa a casa, pelo house_light.
    points = everything.vertices[:, :3]
    house_masks = {}
    if houses and zone is None:
        shared = np.zeros(len(points), bool)
        shared[:solved] = True
        for key in houses:
            mask = np.zeros(len(points), bool)
            for name, x0, z0, x1, z1, floor in plan.zones:
                if not name.startswith(key + '/'):
                    continue
                mask |= ((points[:, 0] >= x0 - .5) & (points[:, 0] <= x1 + .5)
                         & (points[:, 2] >= z0 - .5) & (points[:, 2] <= z1 + .5)
                         & (points[:, 1] >= floor - 1) & (points[:, 1] <= floor + 3.05))
            mask[yard:] = False
            house_masks[key] = mask
        for mask in house_masks.values():
            shared &= ~mask
        order = np.flatnonzero(shared).astype('<u4')
    else:
        order = np.arange(solved, dtype='<u4')
    solid = Mesh(everything.vertices[:ends[inside]], everything.indices[:index_ends[inside]])
    outdoors = everything.indices[index_ends[inside]:index_ends[shading]]
    part = inside
    for i, chunk in enumerate(outside):
        placed = []
        for flags, mesh in chunk.parts:
            # Vistas da malha conjunta: recebem a luz calculada sem outra cópia.
            placed.append((flags, Mesh(everything.vertices[ends[part]:ends[part+1]], mesh.indices)))
            part += 1
        outside[i] = chunk._replace(parts=placed)
    del meshes
    if blend_ranges:
        chunks = []
        cursor = 0
        for start, end in blend_ranges:
            if cursor < start:
                chunks.append(solid.indices[cursor:start])
            cursor = end
        if cursor < static_indices:
            chunks.append(solid.indices[cursor:static_indices])
        shadow_indices = np.concatenate(chunks) if chunks else np.empty(0, dtype='<u4')
    else:
        shadow_indices = solid.indices[:static_indices]
    if outdoors.size:
        shadow_indices = np.concatenate((shadow_indices, outdoors))
    lighting = scene['lighting']
    directions = np.asarray(lighting['directional_toward_source'], dtype='<f4').reshape(3, 3)
    motion = solid.vertices.view(np.uint8)[:, 55]
    start = moving_vertices
    for slot, group in enumerate(moving, 1):
        end = start + sum(len(part.vertices) for part in group)
        motion[start:end] = slot
        start = end
    del moving
    # Os atlas mistos recebem tecido apenas nas células reservadas à tapeçaria.
    family = np.zeros(len(layers), dtype=np.uint8)
    for key, index in layer_by_key.items():
        if isinstance(key, str):
            family[index] = grain_family(materials[key] if key != 'linen' else {'pattern': 'linen'})
        elif Path(key[1]).stem not in ('pendant', 'kilim', 'lamp'):
            family[index] = 3
    everything.vertices.view(np.uint8)[:, 47] = family[everything.vertices[:, 8].astype(np.intp)]
    vertices = solid.vertices
    detail = vertices.view(np.uint8)[:, 47]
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
    frames = np.flatnonzero(vertices[:, 8] == layer_by_key['frame_walnut']) if len(panes) else ()
    for center, horizontal, vertical in panes:
        delta = vertices[frames, :3] - center
        half = np.abs(horizontal) + np.abs(vertical)
        inside = np.all(np.abs(delta) <= half + .101, axis=1)
        damp[frames[inside]] = 255
    if len(panes):
        windows, = cached_meshes(cache, 'glazing', digest(panes, source(glazing, make_mesh, unit_vectors, join_meshes)),
                                 lambda: (join_meshes(list(glazing(panes))),), label='vidraças')
    else:
        windows = Mesh(np.empty((0, solid.vertices.shape[1]), dtype='<f4'), np.empty(0, dtype='<u4'))
    if home is not None:
        pickup_windows = case_pickup.glazing(make_mesh)
        if any(primary):
            pickup_windows.vertices[:, :3] += primary
        windows = join_meshes([windows, pickup_windows])
    windows.indices += len(solid.vertices)
    vertex_count = len(solid.vertices) + len(windows.vertices)
    index_count = solid.indices.size + windows.indices.size
    grid, volumes = light_grid(plan)
    origin = volumes[0][:2]
    cell_mask = zone_cells(zone[1], grid, origin) if zone is not None else None
    prefix = bytearray(HEADER.pack(b'VIG9', vertex_count, index_count, solid.indices.size, len(layers), LAYER_SIZE,
                                   *scene['camera'], *scene['target'], *lamp['position'], *directions.flat,
                                   lighting['vertical_fov_degrees'], len(bodies), len(batches) // 40, *grid,
                                   resident, table, 0, len(plan.zones), *origin))
    prefix.extend(clues.tobytes())
    prefix.extend(struct.pack('<4f', *(plan.stairs if plan.stairs is not None else (0., 0., 0., 0.))))
    for name, *bounds in plan.zones:
        label = name.encode()
        if len(label) >= 48:
            raise ValueError(f'nome de ambiente muito longo: {name}')
        prefix.extend(struct.pack('<5f48s', *bounds, label))
    prefix.extend(np.asarray(bodies, dtype='<f4').tobytes())
    prefix.extend(batches)
    prefix.extend(navigation(plan))
    prefix.extend(light_table(volumes, plan.doors))

    streamed = len(layers) - resident
    volume_offset = len(prefix) + vertex_count * VERTEX_SIZE + index_count * 4
    volume_offset += 2 * (resident * LAYER_BYTES + streamed * THUMBNAIL_BYTES)
    cells = math.prod(grid.tolist())
    size = volume_offset + 24 * cells * 4 + 3 * texture_bytes(*PANORAMA_SIZE) + 2 * streamed * LAYER_BYTES
    objects = list(records.values())
    with ExitStack() as stack:
        base = None
        if zone is not None:
            base = stack.enter_context(output.open('rb'))
            if os.fstat(base.fileno()).st_size != size:
                raise ValueError('tamanho da base VIG9 incompatível; execute a preparação completa, sem --room')
            with mmap.mmap(base.fileno(), 0, access=mmap.ACCESS_READ) as data:
                validate_base(data, prefix, solid, windows, base_index, objects, layer_names, rooms, size)
        lamps = baked_lamps(lamp, plan, removed)
        posts = neighborhood.posts() if neighborhood is not None else []
        reflectance = diffuse_reflectance(everything, layers) if house_masks else None
        if house_masks:
            # Sidecar do solver: sem compose, cada casa é resolvida em um
            # processo mínimo que remenda os bytes de luz do pacote publicado.
            # Sai antes da resolução para o filho partir da luz inicial, sem
            # acumular a occlusão que o pacote base aplica às casas.
            sidecar = output.parent / (output.name + '.solve')
            sidecar.mkdir(exist_ok=True)
            np.save(sidecar / 'mesh.npy', everything.vertices)
            np.save(sidecar / 'shadow.npy', shadow_indices)
            np.save(sidecar / 'reflectance.npy', reflectance)
            np.savez(sidecar / 'inputs.npz', panes=np.asarray(panes, dtype='<f4').reshape(-1, 9),
                     lighting=directions)
            for key, mask in house_masks.items():
                house_cells = np.zeros(grid[::-1], bool)
                for name, x0, z0, x1, z1, floor in plan.zones:
                    if name.startswith(key + '/'):
                        house_cells |= zone_cells((None, x0, z0, x1, z1, floor), grid, origin)
                np.save(sidecar / f'{key}.write.npy', mask)
                np.save(sidecar / f'{key}.cells.npy', house_cells)
                np.save(sidecar / f'{key}.order.npy', np.flatnonzero(shared | mask).astype('<u4'))
            (sidecar / 'houses.json').write_bytes(encode(dict(
                prefix=len(prefix), volume_offset=volume_offset, yard=int(yard), vertex_size=VERTEX_SIZE,
                grid=grid.tolist(), volumes=[list(volume) for volume in volumes], vertices=vertex_count,
                cells=math.prod(grid.tolist()),
                lamps=lamps + posts, posts=len(posts), keys=list(house_masks))))
        field = prepare_light(cache, library, everything, yard, order, shadow_indices, panes, directions,
                              lamps + posts, len(posts), layers, grid, volumes, vertex_mask, cell_mask,
                              reflectance=reflectance)
        out = stack.enter_context(staged(output))
        if base is not None:
            shutil.copyfileobj(base, out, length=1024 * 1024)
            out.flush()
            with mmap.mmap(out.fileno(), 0, access=mmap.ACCESS_WRITE) as data:
                patch_light(data, len(prefix), volume_offset, solid, field, vertex_mask, cell_mask)
            index = base_index.copy()
            affected = dict(vertices=int(vertex_mask.sum()), cells=int(cell_mask.sum()),
                            sections=['luz dos vértices', 'grade de luz'])
        else:
            write_package(out, prefix, solid, windows, layers, layer_names, resident, field, cache, library)
            index = dict(objects=objects, bytes=size)
            affected = dict(vertices=len(solid.vertices), cells=cells,
                            sections=['geometria', 'materiais', 'luz dos vértices', 'grade de luz', 'panorama'])
        layout = house.layout(plan.building) if neighborhood is None else digest(list(neighborhood.layouts.items()))
        # No bairro cada setor leva a casa e o ID local do cômodo; na casa isolada, o nome.
        flooring = {entity.id.replace('/room/', '/') if neighborhood is not None else entity.components['name']:
                    procedural_index(entity.components['flooring'])
                    for entity in entities.values() if entity.kind == 'room'}
        index.update(layout=layout, layers=layer_names, rooms=rooms, lamps=lamps, sound=dict(
            bodies=sounds, floors=[flooring[zone[0]] for zone in plan.zones],
            panes=[acoustics.pane(*pane) for pane in plan.panes]))
        if absent:
            index['absent'] = [table, 4]  # Primeiro corpo e quantidade dos objetos interativos que não existem.
        if out.tell() != size:
            raise ValueError('tamanho inesperado ao gravar o pacote VIG9')
        report = dict(mode='room' if zone is not None else 'full', room=zone[0] if zone is not None else None,
                      houses=list(house_masks) if house_masks else None,
                      output=str(output), index=str(index_path), report=str(report_path), bytes=size,
                      affected=affected, cache=cache.report(),
                      lighting='cached' if cache.stats.get('lighting', {}).get('hits') else 'computed')
        index_file = stack.enter_context(staged(index_path))
        index_file.write(encode(index))
        report_file = stack.enter_context(staged(report_path))
        report_file.write(encode(report) + b'\n')
        files = [(out, output), (index_file, index_path), (report_file, report_path)]
        if outside:
            sector_file = stack.enter_context(staged(output.with_suffix('.sectors')))
            sectors.write(sector_file, outside, size)
            files.insert(0, (sector_file, output.with_suffix('.sectors')))
        # Um erro de escrita dos temporários não deve publicar só o pacote.
        for file, _ in files:
            file.close()
        for file, destination in files:
            os.replace(file.name, destination)
        if not outside:
            output.with_suffix('.sectors').unlink(missing_ok=True)
    return report


def main():
    parser = argparse.ArgumentParser(description='Grava a residência em formato VIG9.')
    parser.add_argument('library', type=Path, metavar='DAYLIGHT')
    parser.add_argument('output', type=Path, metavar='OUTPUT')
    parser.add_argument('--plan', type=Path, default=SCENE_DIR / 'plan.json')
    parser.add_argument('--room', metavar='AMBIENTE', help='recalcula e publica só a luz do ambiente indicado')
    args = parser.parse_args()
    try:
        scene = house.read_json(SCENE_DIR / 'scene.json')
        data = house.read_json(args.plan)
        plan = house.load(args.plan, scene=scene, data=data)
        output = args.output.resolve()
        BUILD_DIR.mkdir(parents=True, exist_ok=True)
        with (BUILD_DIR / ('.bake-' + digest(str(output)) + '.lock')).open('a') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            result = bake(scene, plan, args.library.resolve(), output, args.room, data.get('studio', {}).get('removed', {}))
        print(encode(result).decode('utf-8'))
    except (OSError, ValueError, KeyError, IndexError, AttributeError, struct.error, np.linalg.LinAlgError) as error:
        parser.exit(1, f'preparação da casa: {error}\n')


if __name__ == '__main__':
    main()
