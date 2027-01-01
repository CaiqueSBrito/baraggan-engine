#!/usr/bin/env python3
import argparse
import ctypes
from host import lock_file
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
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager, ExitStack
from dataclasses import asdict, dataclass
from functools import cached_property, lru_cache, wraps
from pathlib import Path
from tempfile import NamedTemporaryFile

import numpy as np
import PIL
from PIL import Image

import acoustics
import artifact_cache
import architecture
import bar_cmd_space
import case_pickup
import drapery
import evidence
import grounds
import house
import joinery
import material_bank
import project
import scans
import scenery
import sectors
import sky_pages
import streets
import unity_finishes
import upholstery
import vehicle
import vehicle_visual
from structure import bounds as box_bounds
from engraving import engraving
from grain import grain


SCENE_DIR = Path(__file__).resolve().parent
# Numa engine instalada, a pasta dela pode ser só de leitura.
BUILD_DIR = Path(os.environ.get('UMBRA_CACHE') or SCENE_DIR.parent / 'build' / 'dev')
CACHE_DIR = None
REPORT = BUILD_DIR / 'bake-report.json'
LAYER_SIZE = 1024
MAX_LAYERS = unity_finishes.ATLAS_LAYER_LIMIT
MAX_BODIES = 8192
HEADER = struct.Struct('<4s5I19f9I2f')
# Assinatura do pacote; mudar o sentido de uma camada pede nova assinatura.
MAGIC = b'VG10'
VERTEX_SIZE = 60
PANORAMA_SIZE = (4096, 1536)
STRUCTURE_HEAD_BYTES = 262144
_STRUCTURE_KINDS = frozenset((
    'foundation', 'wall', 'floor', 'ceiling', 'stairs', 'rail', 'window',
    'door', 'pillar', 'beam', 'boundary', 'post', 'gate', 'switch', 'outlet',
))
_PROFILE_IDS = {'rodape': 0, 'cimalha': 1, 'rodameio': 2, 'guarnicao': 3}
_PANEL_IDS = {'lambri': 0, 'porta': 1}
_CORE_IDS = {'wood': 0, 'concrete': 1, 'metal': 2}


def structure_digest(size, head):
    return hashlib.sha512(struct.pack('<Q', size) + head).hexdigest()


def structure_data(plans, layers, materials, package_bytes=0, package_digest=''):
    """Serializa apenas o que a demolição usa depois de construída (EST1 v1)."""
    layer_map = {label.removeprefix('procedural: '): i for i, label in enumerate(layers)
                 if label.startswith('procedural: ')}
    if len(layers) > 1 and layers[1] in ('linho', 'linen'):
        layer_map['linen'] = 1
    mat_id = {}
    mat_list = []
    for plan in plans.values():
        for box in plan.boxes:
            name = box['material']
            if name not in mat_id:
                spec = materials[name]
                mat_id[name] = len(mat_list)
                pattern = spec.get('pattern')
                mat_list.append({
                    'name': name,
                    'layer': layer_map.get(name, -1),
                    'meters': float(spec['scan']['meters']) if 'scan' in spec else 1.0,
                    'family': int(grain_family(spec)),
                    'pattern': 1 if pattern == 'wood' else 2 if pattern == 'engraving' else 0,
                })
    houses = []
    for plan in plans.values():
        box_idx = {id(box): i for i, box in enumerate(plan.boxes)}
        boxes = []
        for box in plan.boxes:
            entry = {
                'c': [float(v) for v in box['center']],
                's': [float(v) for v in box['size']],
                'm': mat_id[box['material']],
            }
            if box.get('solid'):
                entry['solid'] = True
            if box.get('wallCore'):
                entry['core'] = True
            if 'motion' in box:
                entry['motion'] = True
            if 'grain' in box:
                entry['grain'] = int(box['grain'])
            if box.get('bevel'):
                entry['bevel'] = float(box['bevel'])
            if 'profile' in box:
                p = box['profile']
                entry['profile'] = {
                    'name': _PROFILE_IDS[p['name']],
                    'out': [int(p['out'][0]), int(p['out'][1])],
                    'up': [int(p['up'][0]), int(p['up'][1])],
                    'ends': [[float(v) for v in e] for e in p['ends']],
                    'of': [float(v) for v in p['of']],
                }
            if 'panel' in box:
                p = box['panel']
                entry['panel'] = {
                    'name': _PANEL_IDS[p['name']],
                    'out': [int(p['out'][0]), int(p['out'][1])],
                    'of': [float(v) for v in p['of']],
                }
            boxes.append(entry)
        kept = [e for e in plan.building.entities.values() if e.kind in _STRUCTURE_KINDS]
        ent_idx = {e.id: i for i, e in enumerate(kept)}
        entities = []
        for e in kept:
            c = e.components
            item = {
                'id': e.id,
                'kind': e.kind,
                'boxes': [box_idx[id(b)] for b in e.boxes],
            }
            if c.get('supports'):
                item['supports'] = [ent_idx[p] for p in c['supports']]
            if c.get('mount') in ent_idx:
                item['mount'] = ent_idx[c['mount']]
            if 'damage' in c:
                item['core'] = _CORE_IDS[c['damage']['core']]
            if 'floor' in c:
                item['floor'] = int(c['floor'])
            if 'thickness' in c:
                item['thickness'] = float(c['thickness'])
            if e.kind == 'wall':
                item['a'] = [float(c['a'][0]), float(c['a'][1])]
                item['b'] = [float(c['b'][0]), float(c['b'][1])]
            if e.kind == 'window':
                o = c['opening']
                item['opening'] = {'c': [float(v) for v in o['center']], 's': [float(v) for v in o['size']]}
            if e.kind == 'stairs':
                item['rect'] = [float(v) for v in c['rect']]
                item['feet'] = float(c.get('feet', 3 * c['floor']))
            entities.append(item)
        houses.append({
            'id': plan.building.id,
            'foundation': ent_idx.get(f'{plan.building.id}/foundation', -1),
            'boxes': boxes,
            'entities': entities,
            'panes': [[[float(v) for v in center], [float(v) for v in h], [float(v) for v in v_vec]]
                      for center, h, v_vec in plan.panes],
        })
    batch = 0
    body = sum(len(p.doors) for p in plans.values()) + 4
    static = []
    for h_idx, p in enumerate(plans.values()):
        for b_idx, box in enumerate(p.boxes):
            solid = bool(box.get('solid'))
            if 'motion' not in box:
                static.append([h_idx, b_idx, batch, body if solid else -1])
                batch += 1
            if solid:
                body += 1
    return {
        'magic': 'EST1',
        'version': 1,
        'package_bytes': int(package_bytes),
        'package_digest': str(package_digest),
        'materials': mat_list,
        'houses': houses,
        'static': static,
    }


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


def file_stamp(path):
    info = path.stat()
    return _file_stamp(path, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns)


@lru_cache(maxsize=256)
def _file_stamp(path, *_):
    return digest(path.read_bytes())


def scan_stamp(spec):
    paths = scans.files(spec)
    identity = tuple((s.st_ino, s.st_size, s.st_mtime_ns, s.st_ctime_ns) for s in map(Path.stat, paths))
    return _scan_stamp(scans.ROOT, encode(spec['scan']), identity)


@lru_cache(maxsize=64)
def _scan_stamp(root, scan, identity):
    return scans.digest(json.loads(scan))


@contextmanager
def staged(path):
    with NamedTemporaryFile(mode='w+b', dir=path.parent, prefix=f'.{path.name}.', delete=False) as file:
        try:
            yield file
        finally:
            file.close()
            Path(file.name).unlink(missing_ok=True)


def replace(file, destination):
    file.flush()
    file.close()
    os.replace(file.name, destination)


def cache_directory():
    if CACHE_DIR is not None:
        return Path(CACHE_DIR)
    if os.environ.get('UMBRA_CACHE'):
        return Path(os.environ['UMBRA_CACHE']) / 'bake-cache'
    return project.BUILD / 'dev' / 'bake-cache'


def managed_cache():
    from structure import Invalid
    expected = project.BUILD / 'dev' / 'bake-cache'
    directory = cache_directory()
    if os.path.abspath(directory) != os.path.abspath(expected):
        raise Invalid('cache', 'diretório', 'cache externo', 'Use o cache do projeto.', code='external_cache')
    return directory


def array_key(runtime, dependencies):
    return digest(2, runtime, dependencies)


def source_signature(path):
    return stat_signature(path.stat())


def stat_signature(stat):
    return [stat.st_dev, stat.st_ino, stat.st_size, stat.st_mtime_ns, stat.st_ctime_ns]


_CACHE_HEADER_LIMIT = 8 * 1024 * 1024


def _cache_json(file, *, line):
    data = file.readline(_CACHE_HEADER_LIMIT + 1) if line else file.read(_CACHE_HEADER_LIMIT + 1)
    if len(data) > _CACHE_HEADER_LIMIT or (line and not data.endswith(b'\n')):
        raise ValueError('cabeçalho excede o limite ou está incompleto')
    return json.loads(data)


def array_header(file):
    header = _cache_json(file, line=True)
    if not isinstance(header, dict) or not isinstance(header.get('key'), str):
        raise ValueError('cabeçalho inválido')
    size, arrays = header.get('bytes'), header.get('arrays')
    if type(size) is not int or size < 0 or not isinstance(arrays, list):
        raise ValueError('índices inválidos')
    for row in arrays:
        if not isinstance(row, list) or len(row) != 3:
            raise ValueError('índice inválido')
        dtype, shape, offset = row
        if not isinstance(dtype, str) or not isinstance(shape, list) or type(offset) is not int or offset < 0:
            raise ValueError('índice inválido')
        if any(type(n) is not int or n < 0 for n in shape):
            raise ValueError('dimensão inválida')
        dtype = np.dtype(dtype)
        if dtype.hasobject or not dtype.itemsize or offset + math.prod(shape) * dtype.itemsize > size:
            raise ValueError('matriz fora do arquivo')
    if os.fstat(file.fileno()).st_size < file.tell() + size:
        raise ValueError('arquivo incompleto')
    return header


def views_header(file):
    entry = _cache_json(file, line=False)
    if (not isinstance(entry, dict) or not isinstance(entry.get('signature'), list)
            or len(entry['signature']) != 5 or any(type(n) is not int for n in entry['signature'])
            or not isinstance(entry.get('views'), dict)
            or any(not isinstance(k, str) or not isinstance(v, str) for k, v in entry['views'].items())):
        raise ValueError('views inválidas')
    return entry


class Cache:
    def __init__(self):
        self.directory = cache_directory()
        self.stats = defaultdict(Counter)
        self.rebuilt = defaultdict(set)
        self.runtime = (np.__version__, PIL.__version__, LAYER_SIZE)

    @cached_property
    def bank(self):
        try:
            return material_bank.Bank(material_bank.PATH)
        except FileNotFoundError:
            return None

    def material_key(self, kind, resource, dependencies):
        return digest(2, self.runtime, kind, resource, dependencies)

    def _path(self, kind, resource, suffix):
        directory = self.directory / kind
        return directory / (digest(resource) + suffix)

    def _miss(self, kind, label):
        self.stats[kind]['misses'] += 1
        self.rebuilt[kind].add(label)

    def arrays(self, kind, resource, dependencies, create, *, label=None):
        with artifact_cache.activity(self.directory):
            return self._arrays(kind, resource, dependencies, create, label=label)

    def _arrays(self, kind, resource, dependencies, create, *, label=None):
        if kind in ('procedural', 'materials', 'sky') and self.bank is not None:
            found = self.bank.arrays(self.material_key(kind, resource, dependencies))
            if found is not None:
                self.stats[kind]['hits'] += 1
                return found
        path = self._path(kind, resource, '.bin')
        key = array_key(self.runtime, dependencies)
        previous = None
        try:
            with path.open('rb') as file:
                header = array_header(file)
                previous = header
                if header['key'] == key:
                    size = header['bytes']
                    if os.name == 'posix' and size >= 1024 * 1024 and kind != 'geometry':
                        # O SO pode descartar páginas limpas do atlas durante a iluminação.
                        # Escritas são privadas; substituir a entrada não altera quem já a lê.
                        start = file.tell()
                        if os.fstat(file.fileno()).st_size < start + size:
                            raise ValueError('arquivo incompleto')
                        data = memoryview(mmap.mmap(file.fileno(), start + size, access=mmap.ACCESS_COPY))[start:]
                    else:
                        data = bytearray(size)
                        if file.readinto(data) != size:
                            raise ValueError('arquivo incompleto')
                    self.stats[kind]['hits'] += 1
                    return tuple(np.frombuffer(data, dtype, math.prod(shape), offset).reshape(shape)
                                 for dtype, shape, offset in header['arrays'])
        except FileNotFoundError:
            pass
        except (ValueError, KeyError, TypeError, OverflowError) as error:
            raise ValueError(f'cache inválido em {path}; remova a entrada e repita a preparação') from error
        self._miss(kind, resource if label is None else label)
        arrays = tuple(map(np.asarray, create()))
        entries, end = [], 0
        for array in arrays:
            entries.append((array.dtype.str, array.shape, end))
            end += -(-array.nbytes // 64) * 64  # Cada matriz começa alinhada.
        path.parent.mkdir(parents=True, exist_ok=True)
        reason = ('missing' if previous is None else
                  'runtime_changed' if 'runtime' in previous and previous['runtime'] != list(self.runtime) else
                  'key_changed')
        last_build = dict(reason=reason, previous_key=previous['key'] if previous is not None else None)
        with staged(path) as file:
            file.write(encode(dict(key=key, bytes=end, arrays=entries, owner='bake-v1', resource=resource,
                                   label=label, runtime=self.runtime, dependency_key=digest(dependencies),
                                   last_build=last_build)) + b'\n')
            for array in arrays:
                if array.nbytes:
                    file.write(np.ascontiguousarray(array))
                file.write(bytes(-array.nbytes % 64))
            # Luz é cara: a versão anterior deve sobreviver até a troca atômica.
            if kind != 'lighting':
                path.unlink(missing_ok=True)
            replace(file, path)
        return arrays

    def views(self, resource, signature):
        with artifact_cache.activity(self.directory):
            path = self._path('glb', resource, '.json')
            try:
                with path.open('rb') as file:
                    entry = views_header(file)
                return path, entry['views'] if entry['signature'] == signature else {}
            except FileNotFoundError:
                return path, {}

    def save_views(self, resource, signature, views):
        with artifact_cache.activity(self.directory):
            path = self._path('glb', resource, '.json')
            path.parent.mkdir(parents=True, exist_ok=True)
            with staged(path) as file:
                file.write(encode(dict(signature=signature, views=views, owner='bake-v1', resource=resource)))
                replace(file, path)

    @staticmethod
    def catalog_parts():
        return {**{kind: '.bin' for kind in ('geometry', 'lighting', 'blocks', 'panorama', 'sky',
                                              'procedural', 'materials', 'exterior')}, 'glb': '.json'}

    def inspect_entry(self, file, part, filename, expected_key=None):
        if part == 'glb' and expected_key is not None:
            from structure import Invalid
            raise Invalid('cache', 'chave', 'chave esperada não se aplica a views GLB',
                          'Consulte a assinatura da fonte sem informar uma chave.', code='invalid_value')
        corrupt = False
        try:
            header = views_header(file) if part == 'glb' else array_header(file)
        except (ValueError, TypeError, KeyError, OverflowError, UnicodeError):
            corrupt = True
            try:
                file.seek(0)
                header = _cache_json(file, line=part != 'glb')
                if not isinstance(header, dict):
                    header = {}
            except (ValueError, TypeError, UnicodeError):
                header = {}
        resource = header.get('resource')
        try:
            owned = (header.get('owner') == 'bake-v1' and 'resource' in header
                     and filename == digest(resource) + self.catalog_parts()[part])
        except (ValueError, TypeError, OverflowError):
            owned = False
        if part == 'glb' and (not isinstance(resource, str) or Path(resource).is_absolute()
                              or '..' in Path(resource).parts):
            owned = False

        def valid_hash(value):
            return isinstance(value, str) and len(value) == 64 and all(c in '0123456789abcdefABCDEF' for c in value)

        legacy = (not corrupt and not owned and 'owner' not in header
                  and (all(valid_hash(value) for value in header['views'].values()) if part == 'glb'
                       else valid_hash(header['key'])))
        result = dict(state='corrupt' if corrupt else 'valid' if owned else 'legacy' if legacy else 'foreign',
                      reason='invalid_format' if corrupt else None if owned else 'unowned', owned=owned)
        if corrupt:
            return result
        for field in ('resource', 'label', 'dependency_key'):
            if field in header:
                result[field] = header[field]
        if (owned or legacy) and 'last_build' in header:
            result['last_build'] = header['last_build']
        if part != 'glb':
            result['stored_key'] = header['key']
            if owned and header.get('runtime') != list(self.runtime):
                result.update(state='miss', reason='runtime_changed')
            elif owned and expected_key is not None:
                result.update(state='hit' if header['key'] == expected_key else 'miss',
                              reason=None if header['key'] == expected_key else 'key_changed')
        elif owned:
            try:
                signature = source_signature(project.MODELS / resource)
            except FileNotFoundError:
                result.update(state='miss', reason='source_missing')
            else:
                if signature != header['signature']:
                    result.update(state='miss', reason='source_changed')
        return result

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


def empty_layer(side=LAYER_SIZE):
    shape = (side, side, 4)
    return Layer(np.empty(shape, dtype=np.uint8), np.empty(shape, dtype=np.uint8))


def resize_linear_channel(channel, side=LAYER_SIZE):
    # Pillow recebe um plano de floats, sem conversão de gama durante o filtro.
    if channel.shape == (side, side):
        return channel
    return np.asarray(Image.fromarray(channel).resize((side, side), Image.Resampling.LANCZOS))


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
        with (project.MODELS / filename).open('rb') as file:
            stat = os.fstat(file.fileno())
            if stat.st_size < 12:
                raise ValueError(f'{filename}: cabeçalho GLB 2 inválido')
            # No Windows, o mmap impede outro programa de salvar o arquivo.
            raw = file.read() if os.name == 'nt' else mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ)
        self.signature = stat_signature(stat)
        self.cache, self.resource = cache, filename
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
        if self.views_changed and self.cache is not None:
            self.cache.save_views(self.resource, self.signature, self.view_keys)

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

    def data_image(self, texture, side=LAYER_SIZE):
        # ORM e normais são dados lineares, não cores sRGB.
        image = self.image(texture)
        if image.size != (side, side):
            image = image.resize((side, side), Image.Resampling.LANCZOS)
        return np.asarray(image)

    def high_material_side(self, index):
        if index is None or TEXTILE_REGIONS.get(Path(self.filename).stem):
            return 0
        material = self.data['materials'][index]
        if (material.get('alphaMode', 'OPAQUE') != 'OPAQUE'
                or material.get('emissiveTexture') is not None
                or any(material.get('emissiveFactor', (0, 0, 0)))):
            return 0
        pbr = material.get('pbrMetallicRoughness', {})
        textures = (pbr.get('baseColorTexture'), pbr.get('metallicRoughnessTexture'),
                    material.get('normalTexture'), material.get('occlusionTexture'))
        views = {self.image_view(texture) for texture in textures if texture is not None}
        if not views:
            return 0
        largest = float('inf')
        for view in views:
            with Image.open(io.BytesIO(self.buffer_view(view))) as image:
                largest = min(largest, *image.size)
        return next((side for side in (4096, 2048) if side <= largest), 0)

    def material(self, index, side=LAYER_SIZE):
        if side != LAYER_SIZE and (side not in (2048, 4096) or side > self.high_material_side(index)):
            raise ValueError(f'{self.filename}: resolução {side} indisponível para o material {index}')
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

        layer = empty_layer(side)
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
                layer.base[..., channel] = unorm8(linear_to_srgb(resize_linear_channel(linear, side) * factor[channel]))

        orm_rgb = None if orm is None else self.data_image(orm, side)
        roughness = 1 if orm_rgb is None else orm_rgb[..., 1].astype(np.float32) / 255
        metalness = 1 if orm_rgb is None else orm_rgb[..., 2].astype(np.float32) / 255
        layer.base[..., 3] = unorm8(roughness * pbr.get('roughnessFactor', 1.0))
        layer.normal[..., 3] = unorm8(metalness * pbr.get('metallicFactor', 1.0))

        if normal is None:
            layer.normal[..., :3] = (128, 128, 255)
        else:
            vectors = self.data_image(normal, side).astype(np.float32) * (2 / 255) - 1
            vectors[..., :2] *= normal.get('scale', 1.0)
            if self.filename not in ('sofa.glb', 'armchair.glb'):
                apply_textile_detail(self.filename, material.get('name'), vectors, layer.base[..., 3])
            layer.normal[..., :3] = unorm8(unit_vectors(vectors, (0, 0, 1)) * 0.5 + 0.5)

        if occlusion is not None:
            same_image = orm is not None and self.data['textures'][orm['index']]['source'] == self.data['textures'][occlusion['index']]['source']
            red = orm_rgb[..., 0] if same_image else self.data_image(occlusion, side)[..., 0]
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
                            resize_linear_channel(linear * emissive_factor[channel], side)))
            alpha = albedo_alpha * base_factor[3]
            if isinstance(alpha, np.ndarray):
                aux[..., 3] = unorm8(resize_linear_channel(alpha, side))
            else:
                aux[..., 3] = unorm8(np.float32(alpha))
            layer.aux = aux
        if self.filename in ('sofa.glb', 'armchair.glb'):
            upholstery.finish(self.filename, layer.base, layer.normal, TEXTILE_REGIONS[Path(self.filename).stem])
        return layer

    def primitives(self, instance):
        for _, primitive, world in self.root_primitives(instance):
            yield primitive, world

    def root_primitives(self, instance):
        """(nome do nó de raiz, primitiva, matriz no mundo) de toda a cena."""
        scene = self.data['scenes'][self.data.get('scene', 0)]
        nodes = self.data['nodes']

        def visit(name, index, parent):
            node = nodes[index]
            world = parent @ node_transform(node)
            if 'mesh' in node:
                for primitive in self.data['meshes'][node['mesh']]['primitives']:
                    yield name, primitive, world
            for child in node.get('children', ()):
                yield from visit(name, child, world)

        for root in scene.get('nodes', ()):
            yield from visit(nodes[root].get('name'), root, instance)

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


def wood_surface():
    rng = np.random.default_rng(479)
    t = (np.arange(LAYER_SIZE, dtype=np.float32) + .5) / LAYER_SIZE
    u, v = t[None, :], t[:, None]
    bend = .28 * periodic_field(rng, 4, 11) + .11 * np.sin(math.tau * (2 * u - v))
    rings = np.cos(math.tau * (76 * v + bend))
    fibers = periodic_field(rng, 16, 188)
    pores = smoothstep(.32, 1.65, periodic_field(rng, 42, 208) - .36 * rings)
    # Verniz fosco em ilhas de atrito, com riscos alongados abertos só nessas ilhas.
    wear = .6 * smoothstep(.16, 1.38, periodic_field(rng, 7, 13))
    scratches = wear * smoothstep(.55, 1.8, -fibers)
    grain = .031 * rings + .037 * np.tanh(fibers) - .12 * pores
    variation = 1 + grain + .066 * wear + .065 * scratches
    roughness = .065 * wear + .069 * scratches + .032 * pores - .026
    height = .000095 * rings + .000085 * np.tanh(fibers) - .00023 * pores - .00018 * scratches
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


def _finish(layer, material, roughness):
    # Rugosidade e metalidade vão no A dos dois atlas; a transparência só existe com `alpha`.
    layer.base[..., 3] = unorm8(roughness)
    layer.normal[..., 3] = unorm8(material['metalness'])
    if 'alpha' in material:
        layer.aux = np.zeros_like(layer.base)
        layer.aux[..., 3] = unorm8(material['alpha'])
        layer.blend = True
    return layer


def metal_surface():
    rng = np.random.default_rng(937)
    # Oxidação em manchas largas: mais opaca e mais rugosa.
    oxide = smoothstep(.2, 1.5, periodic_field(rng, 6, 7) + .35 * periodic_field(rng, 21, 25))
    # Riscos de polimento, finos e longos, em relevo leve.
    lines = periodic_field(rng, 4, 260)
    variation = 1 - .35 * oxide
    roughness = -.10 + .35 * oxide
    height = .00012 * np.tanh(lines)
    return variation, roughness, height, oxide


def street_surface(material):
    """Pigmento, rugosidade e altura periódicos de pavimentos, sem depender de fotografia."""
    concrete = material['pattern'] == 'street_concrete'
    rng = np.random.default_rng(177 if concrete else 214)
    base = periodic_field(rng, 6, 7)
    wear = smoothstep(-.6, 1.25, base + .44 * periodic_field(rng, 17, 19))
    grain = periodic_field(rng, 128 if concrete else 412, 152 if concrete else 379)
    chips = smoothstep(.38, 1.57, grain)
    pits = smoothstep(.64, 1.95, periodic_field(rng, 255 if concrete else 503, 237 if concrete else 457) - .2 * grain)
    ridge = periodic_field(rng, 5, 5) + .27 * periodic_field(rng, 23, 26)
    crack = (1 - smoothstep(.009, .074, np.abs(ridge))) * smoothstep(-.1, 1.04, periodic_field(rng, 9, 8))
    crack *= .7 + .3 * wear
    if concrete:
        damp = smoothstep(.25,1.32,base+.48*periodic_field(rng,15,11))
        variation = 1.04 - .23 * wear - .24 * damp + .12 * chips - .29 * pits - .56 * crack
        roughness = .08 * wear - .05 * chips + .06 * pits
        height = .00008 * base + .00031 * chips - .00065 * pits - .0024 * crack
    else:
        # Tinta sem face sobreposta: nas falhas reaparece o asfalto escuro.
        flake = smoothstep(.36, 1.08, periodic_field(rng, 220, 198) + .54 * wear)
        variation = (1. + .11 * chips - .12 * pits) * (1. - .83 * np.maximum(flake, crack))
        roughness = .055 * wear + .039 * pits - .052 * chips + .05 * crack
        height = .00016 * chips - .00011 * pits - .00043 * crack
    return variation, roughness, height


def leaf_card(material):
    """Um ramo bifacial: folhas e pecíolos recortados, com nervuras e tons na própria textura."""
    t = (np.arange(LAYER_SIZE, dtype=np.float32) + .5) / LAYER_SIZE
    x, y = t[None, :], t[:, None]
    rgba = empty_layer()
    color = srgb_to_linear(np.asarray(material['color'], dtype=np.float32) / 255)
    mottling = np.tanh(periodic_field(np.random.default_rng(871), 21, 23))
    alpha = np.zeros((LAYER_SIZE, LAYER_SIZE), dtype=np.float32)
    height = np.zeros_like(alpha)
    shade = np.full_like(alpha, .47)
    twig = .49 + .10 * (x - .5)
    alpha[:] = (1 - smoothstep(.004, .009, np.abs(y - twig))) * smoothstep(.035, .065, x) * (1 - smoothstep(.88, .91, x))
    leaves = ((.22, .35, -.96, .172, .065), (.31, .66, .93, .18, .067),
              (.44, .31, -1.05, .195, .070), (.54, .72, .98, .207, .078),
              (.66, .34, -.83, .192, .072), (.78, .65, .62, .178, .064),
              (.83, .48, -.12, .142, .056))
    for i, (cx, cy, angle, length, width) in enumerate(leaves):
        a, b = math.cos(angle), math.sin(angle)
        u, v = (x-cx)*a+(y-cy)*b, (y-cy)*a-(x-cx)*b
        mid = np.clip(1 - (u/length)**2, 0, 1)
        rim = width * mid**.68 * (1 + .042*np.cos(510*u))
        mask = (1 - smoothstep(rim-.001, rim+.002, np.abs(v))) * (np.abs(u) < length)
        vein = (1 - smoothstep(.0006, .0038, np.abs(v))) * mid
        shade = np.where(mask > alpha, .71 + .087*i + .12*mottling + .24*vein, shade)
        height = np.maximum(height, mask * (.0014*mid + .00055*vein))
        alpha = np.maximum(alpha, mask)
    rgba.base[..., :3] = unorm8(linear_to_srgb(shade[..., None] * color))
    slopes = height_slopes(height, 1 / LAYER_SIZE)
    rgba.normal[..., :3] = unorm8(.5 + .5*unit_vectors(np.stack((*slopes, np.ones_like(height)), axis=-1)))
    _finish(rgba, material, material['roughness'])
    rgba.normal[..., 3] = unorm8(alpha)  # No material recortado, A é cobertura, não metal.
    return rgba


def terrain_splat(rgb, roughness, normal):
    """Splat assado no atlas: terra fotografada, brita e crescimento rasteiro."""
    size = rgb.shape[0]
    rng = np.random.default_rng(586)
    bands = periodic_field(rng, 7, 9)
    grit = periodic_field(rng, 173, 159)
    stone = smoothstep(.49, 1.28, grit) * smoothstep(-.27, .98, bands)
    moss = smoothstep(.21, .92, -bands + .48 * periodic_field(rng, 43, 39)) * (1 - stone)
    moss *= .76 + .24 * smoothstep(-.82, .94, grit)
    bare = 1 - stone - moss
    gravel = np.array([.185, .155, .116], dtype=np.float32)
    growth = np.array([.083, .106, .061], dtype=np.float32)
    growth_value = .82 + .16 * np.tanh(grit)
    rgb = rgb * bare[..., None] + gravel * stone[..., None] + growth * (growth_value * moss)[..., None]
    roughness = roughness * bare + .85 * stone + .96 * moss
    bump = .00065 * stone + .00016 * moss
    slope = height_slopes(bump, 1 / size)
    normal[..., :2] += np.stack(slope, axis=-1) * normal[..., 2:]
    return rgb, roughness, unit_vectors(normal)


def _detail_groups(materials, used):
    """Seleciona só superfícies usadas; a ordem dos canais acompanha room.frag."""
    for name, spec in materials.items():
        if name not in used or 'detail2k' not in spec:
            continue
        detail = spec['detail2k']
        family = grain_family(spec)
        if family in (4, 6, 13, 14, 15) and (detail is True or isinstance(detail, str)):
            sources = (name if detail is True else detail,)
        elif family == 12 and isinstance(detail, list) and len(detail) == 2:
            sources = (name, *detail)
        else:
            raise ValueError(f'{name}: detail2k requer true ou uma fonte no reboco/piso, ou duas camadas no terreno')
        for i, key in enumerate(sources):
            source = materials.get(key) if isinstance(key, str) else None
            if not source or 'scan' not in source or source.get('metalness') != 0 or 'alpha' in source:
                raise ValueError(f'{name}: camada 2K {key!r} precisa de scan opaco não metálico')
            if family == 12 and source['scan']['meters'] != (.75, .94, 1.12)[i]:
                raise ValueError(f'{name}: escala incompatível com o canal de terreno {i} ({key})')
        yield name, sources


def _detail_tiles(spec):
    """Quatro páginas por captura 2K. A camada original permanece para os mips distantes."""
    rgb, rough, normal = scans.surface(spec, 2 * LAYER_SIZE)
    with Image.open(scans.ROOT / f"{spec['scan']['file']}_altura.png") as image:
        height = np.asarray(image if image.mode.startswith('I') else image.convert('L'))
        height = height.astype(np.float32) / (65535 if image.mode.startswith('I') else 255)
    for y in (0, LAYER_SIZE):
        for x in (0, LAYER_SIZE):
            area = np.s_[y:y+LAYER_SIZE, x:x+LAYER_SIZE]
            tile = empty_layer()
            tile.base[..., :3] = unorm8(linear_to_srgb(rgb[area]))
            tile.normal[..., :3] = unorm8(.5 + .5 * normal[area])
            _finish(tile, spec, rough[area])
            tile.normal[..., 3] = unorm8(height[area])
            yield tile.base
            yield tile.normal


_STREET_PATTERNS = ('street_concrete', 'street_paint')


def procedural_layer(material):
    if material.get('pattern') == 'leaf_card':
        return leaf_card(material)
    if 'scan' in material:
        # Escaneamento: cor, rugosidade e normal vêm das fotos, sem gerador.
        layer = empty_layer()
        rgb, roughness, normal = scans.surface(material, LAYER_SIZE)
        if material.get('pattern') == 'terrain_splat':
            rgb, roughness, normal = terrain_splat(rgb, roughness, normal)
        layer.base[..., :3] = unorm8(linear_to_srgb(rgb))
        layer.normal[..., :3] = unorm8(.5 + .5 * normal)
        return _finish(layer, material, roughness)
    layer = empty_layer()
    color = srgb_to_linear(np.asarray(material['color'], dtype=np.float32) / 255)
    pattern = material.get('pattern')
    variation = 1.0
    roughness = material['roughness']
    oxide = None
    if pattern in ('wood', 'plaster', 'tile', 'metal', *_STREET_PATTERNS):
        if pattern == 'metal':
            variation, rough_delta, height, oxide = metal_surface()
        else:
            variation, rough_delta, height = (street_surface(material) if pattern in _STREET_PATTERNS
                                              else plaster_surface() if pattern == 'plaster'
                                              else tile_surface(material) if pattern == 'tile'
                                              else wood_surface())
        roughness += rough_delta
        slopes = height_slopes(height, 1 / LAYER_SIZE)
        normal = unit_vectors(np.stack((*slopes, np.ones_like(height)), axis=-1))
        layer.normal[..., :3] = unorm8(.5 + .5 * normal)
    elif pattern in (None, 'engraving', 'window_glass'):
        layer.normal[..., :3] = (128, 128, 255)
    else:
        raise ValueError(f'padrão procedural desconhecido: {pattern}')
    if pattern == 'engraving':
        layer.base[..., :3] = engraving(LAYER_SIZE)
    elif pattern == 'tile':
        layer.base[..., :3] = unorm8(linear_to_srgb(variation))
    else:
        rgb = np.asarray(variation)[..., None] * color
        if oxide is not None:
            covered = oxide[..., None] * .64
            rgb = rgb * (1 - covered) + np.asarray([.128, .047, .021], dtype=np.float32) * covered
        layer.base[..., :3] = unorm8(linear_to_srgb(rgb))
    _finish(layer, material, roughness)
    if pattern == 'street_concrete':
        # O concreto é dielétrico. Alfa zero é reservado a pacotes sem altura.
        layer.normal[..., 3] = unorm8(.12 + .84 * np.clip((.00065 - height) / .0034, 0, 1))
    elif oxide is not None:
        layer.normal[..., 3] = unorm8(material['metalness'] * (1 - .93 * oxide))
    return layer


FACADE_FAMILY = 22  # 6 + 16: tinta que só descasca onde o byte 51 ou a altura marcam desgaste.


def grain_family(material):
    """Microdetalhe do shader: 3 madeira, 4 cal, 5 tecido, 6 cal com tinta descascada, 7 superfície acesa, 8 assoalho, 9 madeira pintada."""
    if material.get('painted'):
        return 9
    if material.get('facade'):
        return FACADE_FAMILY
    if material.get('peeling'):
        return 6
    if material.get('emission'):
        return 7
    # 13–15: calçada, asfalto e asfalto que pode acumular água (runoff.slang).
    return {'wood': 3, 'boards': 3, 'parquet': 8, 'plaster': 4, 'linen': 5,
            'leaf_card': 10, 'window_glass': 11, 'terrain_splat': 12, 'street_concrete': 13, 'street_asphalt': 14,
            'street_gutter': 15, 'street_paint': 14}.get(material.get('pattern'), 0)


def mark_detail(vertices, family):
    """Byte 47: família do microdetalhe; a aresta gasta (16) só vale nas famílias de madeira."""
    detail = vertices.view(np.uint8)[:, 47]
    wooden = np.isin(family, (3, 8, 9))
    detail[:] = family + (detail & 16) * wooden


def box_mesh(spec, layer, material, anchors=None):
    pattern = material.get('pattern')
    # Escaneamentos medem a trama em metros; as UVs saem nessa unidade.
    meters = material['scan']['meters'] if 'scan' in material else 1
    shaped = joinery.shape(spec, pattern, anchors)
    if shaped is not None:
        positions, normals, uv, worn, faces = shaped
        mesh = make_mesh(positions, normals, uv / meters, layer, 1, faces)
        mesh.vertices.view('u1')[:, 47] = 16 * worn
        return mesh
    center = [float(c) for c in spec['center']]
    size = [float(s) for s in spec['size']]
    # U × V aponta para fora. As UVs em metros também alinham peças coplanares.
    frames = ((0, 1, 2, 1, 1, -1), (0, -1, 2, -1, 1, -1),
              (1, 1, 0, 1, 2, -1), (1, -1, 0, 1, 2, 1),
              (2, 1, 0, -1, 1, -1), (2, -1, 0, 1, 1, -1))
    grids = []
    hidden = tuple(spec.get('hidden', ()))
    frames = tuple(frame for frame in frames if frame[:2] != hidden)
    for _, _, u_axis, _, v_axis, _ in frames:
        spacing = joinery.spacing(size[u_axis], size[v_axis])
        grids.append(joinery.grid(*(max(1, math.ceil(size[a] / spacing)) for a in (u_axis, v_axis))))
    vertices = np.zeros((sum(u.size for u, _, _ in grids), 15), dtype='<f4')
    vertices[:, 8] = layer
    vertices[:, 9] = 1
    indices = np.empty(sum(faces.size for _, _, faces in grids), dtype='<u4')
    codes = None
    if anchors is not None:
        codes = np.zeros((len(vertices), 2), dtype=np.int8)
        anchors.append(codes)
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
            swap = pattern == 'wood' and joinery.along(size, axis, spec.get('grain'))
            part[:, 7 if swap else 6] = along_u * u_sign / meters
            part[:, 6 if swap else 7] = along_v * v_sign / meters
            if codes is not None:
                codes[first:first + u.size, int(swap)] = u_sign * (u_axis + 1)
                codes[first:first + u.size, int(not swap)] = v_sign * (v_axis + 1)
        np.add(faces, first, out=indices[index:index + faces.size])
        first += u.size
        index += faces.size
    return Mesh(vertices, indices)


_SHAPE_FIELDS = ('size', 'grain', 'profile', 'panel', 'bevel', 'hidden')  # Com o centro, o que dá forma a uma caixa.


def house_box_meshes(cache, key, boxes, materials, origin=(0., 0., 0.), shapes=None):
    """Malhas das caixas de uma casa, na ordem delas e sem camada. Fica no cache por casa: só a alterada é
    montada de novo.

    A forma é montada em torno de `origin`, o lote da casa, e só então levada até ele: mudar a casa de lugar não
    a refaz, e plantas iguais em lotes diferentes a dividem em `shapes`, um dicionário do preparo."""
    looks = {}
    for box in boxes:
        material = materials[box['material']]
        looks[box['material']] = material.get('pattern'), material['scan']['meters'] if 'scan' in material else 1
    local = [dict({field: box[field] for field in _SHAPE_FIELDS if field in box}, material=box['material'],
                  center=[round(c-o, 9) for c, o in zip(box['center'], origin)]) for box in boxes]
    shape = digest(source(box_mesh, make_mesh, joinery), local, looks)
    shapes = {} if shapes is None else shapes

    def build():
        if shape in shapes:
            yield from shapes[shape]
            return
        anchors = []
        meshes = [box_mesh(box, 0, materials[box['material']], anchors) for box in local]
        yield np.array([(len(m.vertices), m.indices.size) for m in meshes], dtype='<u4').reshape(-1, 2)
        yield np.concatenate([np.zeros((0, 15), '<f4'), *(m.vertices for m in meshes)])
        yield np.concatenate([np.zeros(0, '<u4'), *(m.indices for m in meshes)])
        yield np.concatenate([np.zeros((0, 2), np.int8), *anchors])

    shapes[shape] = counts, vertices, indices, anchors = tuple(
        cache.arrays('geometry', ('caixas', key), shape, build, label=f'caixas de {key}'))
    # Cada casa escreve camada, luz e acabamento nas suas malhas: a forma guardada não muda.
    vertices, indices = np.array(vertices), np.array(indices)
    if any(origin):
        vertices[:, :3] += np.asarray(origin, dtype='<f4')
        # As UVs em metros são do mundo: andam com a casa no eixo que cada uma mede.
        moved = np.array((-origin[2], -origin[1], -origin[0], 0, *origin), dtype='<f4')[anchors + 3]
        per_meter = np.array([1/looks[box['material']][1] for box in boxes], dtype='<f4')
        vertices[:, 6:8] += moved * np.repeat(per_meter, counts[:, 0].astype(np.int64))[:, None]
    ends = np.cumsum(counts, axis=0, dtype=np.int64)
    return [Mesh(vertices[v-n:v], indices[i-m:i]) for (n, m), (v, i) in zip(counts.tolist(), ends.tolist())]


def hlod_reducer(library):
    native = None

    def reduce(mesh):
        nonlocal native
        if mesh.indices.size < 96:
            return mesh
        if native is None:
            native = ctypes.CDLL(str(library.resolve())).simplify_hlod
            native.argtypes = (ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
                               ctypes.c_size_t, ctypes.POINTER(ctypes.c_float), ctypes.c_size_t)
            native.restype = ctypes.c_size_t
        indices = np.ascontiguousarray(mesh.indices, dtype='<u4')
        vertices = np.ascontiguousarray(mesh.vertices, dtype='<f4')
        out = np.empty_like(indices)
        n = native(out.ctypes.data_as(ctypes.POINTER(ctypes.c_uint32)),
                   indices.ctypes.data_as(ctypes.POINTER(ctypes.c_uint32)), indices.size,
                   vertices.ctypes.data_as(ctypes.POINTER(ctypes.c_float)), len(vertices))
        if n == mesh.indices.size:
            return mesh
        if not 0 < n <= mesh.indices.size or n % 3:
            raise ValueError(f'contagem de índices HLOD inválida: {n}')
        used, inverse = np.unique(out[:n], return_inverse=True)
        return Mesh(mesh.vertices[used], inverse.astype('<u4', copy=False))

    return reduce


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


def diffuse_reflectance(library, mesh, layers):
    """Refletância linear difusa de cada vértice para o transporte entre superfícies."""
    measure = ctypes.CDLL(str(library.resolve())).surface_reflectance
    maps = [np.ascontiguousarray(getattr(layer, attr)) for attr in ('base', 'normal') for layer in layers]
    pointers = (ctypes.c_void_p * len(maps))(*(pixels.ctypes.data for pixels in maps))
    measure.argtypes = (ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p)
    measure.restype = None
    reflectance = np.empty((len(mesh.vertices), 3), dtype='<f4')
    measure(mesh.vertices.ctypes.data, len(mesh.vertices), pointers, len(layers), LAYER_SIZE, reflectance.ctypes.data)
    return reflectance


def solve_light(library, mesh, yard, solved, shadow_indices, panes, lighting, lamps, posts, reflectance, grid, volumes,
                vertex_mask, cell_mask, progress, *, groups=None):
    """Calcula a luz na placa de vídeo ou, se ela não puder, na CPU.

    Com `groups` (um por vértice, ver light_groups) o cálculo vai direto à CPU, com uma rodada comum."""
    library = ctypes.CDLL(str(library.resolve()))
    floats = np.ctypeslib.ndpointer(dtype='<f4', flags='C_CONTIGUOUS')
    indices = np.ctypeslib.ndpointer(dtype='<u4', flags='C_CONTIGUOUS')
    report = ctypes.CFUNCTYPE(None, ctypes.c_float)
    field = np.empty((4, 6, *grid[::-1]), dtype='<u4')
    # Móveis e folhas recebem luz, mas não deixam sombras permanentes no piso.
    shadow_indices = np.ascontiguousarray(shadow_indices, dtype='<u4')

    def run(solver, group):
        solver.argtypes = (floats, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32, indices,
                           ctypes.c_uint32, floats, ctypes.c_uint32, floats, floats, ctypes.c_uint32, ctypes.c_uint32,
                           floats, indices, indices, ctypes.c_char_p, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_void_p, report)
        solver.restype = ctypes.c_int
        # O último grupo reúne quem só recebe luz.
        return solver(mesh.vertices, len(mesh.vertices), yard, group.ctypes.data if group is not None else None,
                      len(volumes) + 1 if groups is None else 1, shadow_indices, shadow_indices.size // 3, panes, len(panes), lighting, lamps,
                      len(lamps) - posts, posts, reflectance, grid, field,
                      b''.join(struct.pack('<5f3I', *volume) for volume in volumes), len(volumes),
                      vertex_mask.ctypes.data if vertex_mask is not None else None,
                      cell_mask.ctypes.data if cell_mask is not None else None, report(progress))

    if groups is not None or os.environ.get('BARAGGAN_BAKE_CPU') == '1' or run(library.trace_daylight, None):
        if result := run(library.bake_daylight, light_groups(mesh, yard, solved, volumes) if groups is None else groups):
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


def light_groups(mesh, yard, solved, volumes):
    """Rodada do solver da CPU para cada vértice: 0 o comum, uma por casa do bairro e, por fim, quem só recebe luz.

    Uma casa sozinha é resolvida junto do que a cerca."""
    group = np.zeros(len(mesh.vertices), dtype=np.uint8)
    group[solved:] = 255
    if len(volumes) > 1:
        x, y, z = mesh.vertices[:yard, :3].T
        for turn, (x0, z0, x1, z1, top, *_) in enumerate(volumes, 1):
            group[:yard][(x0 <= x) & (x <= x1) & (z0 <= z) & (z <= z1) & (y <= top)] = turn
    return group


def baked_lamps(lamp, plan, removed):
    """Fontes do pré-cálculo: posição, potência e raio, a principal primeiro."""
    return [[*lamp['position'], 0 if lamp.get('mount') in removed else lamp['power'], lamp['radius']],
            *[[*l['position'], l.get('power', .78), l.get('radius', .22)] for l in plan.lights
              if l.get('mount') not in removed]]


# Raiz de 0,06 em cada canal: um rebote neutro, o bastante para ler a cena antes da luz definitiva.
_PROVISIONAL = 62


def provisional_light(mesh, yard, grid, zones):
    """Luz da prévia temporária, sem traçar raios: céu pela normal, menor nos ambientes, e um rebote neutro.

    Grava os mesmos campos do cálculo definitivo, preserva os bytes de detalhe e nunca entra no cache."""
    vertices = mesh.vertices
    sky = np.clip(.45 + .4*vertices[:, 4], .05, .85)
    x, y, z = vertices[:yard, :3].T
    for _, x0, z0, x1, z1, floor in zones:
        sky[:yard][(x >= x0) & (x <= x1) & (z >= z0) & (z <= z1) & (y >= floor-.05) & (y <= floor+3.)] = .2
    vertices[:, 10] = sky
    vertices.view(np.uint8)[:, (44, 45, 46, 48, 49, 50, 52, 53, 54)] = _PROVISIONAL
    field = np.zeros((4, 6, *grid[::-1]), dtype='<u4')
    field[:3] = _PROVISIONAL * 0x010101
    field[0] |= 115 << 24  # Céu visível das peças móveis.
    return field


def prepare_light(cache, library, place, mesh, yard, solved, shadow_indices, panes, lighting, lamps, posts, layers, grid,
                  volumes, vertex_mask, cell_mask, progress):
    """Grava a luz indireta nos vértices e devolve a grade. As `posts` últimas lâmpadas são da rua."""
    reflectance = diffuse_reflectance(library, mesh, layers)
    lamps = np.array(lamps, dtype='<f4')
    vertices = mesh.vertices.view(np.uint8)

    def calculate():
        metadata = vertices[:, [47, 51, 55, 59]].copy()
        field = solve_light(library, mesh, yard, solved, shadow_indices, panes, lighting, lamps, posts, reflectance,
                            grid, volumes, vertex_mask, cell_mask, progress)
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
                 panes, lighting, lamps, posts, reflectance, grid, volumes, yard, solved)
    if os.environ.get('BARAGGAN_BAKE_CPU') == '1':
        key = digest(key, 'cpu')
    data, field = cache.arrays('lighting', place, key, build, label='luz global')
    for columns in LIGHT_BYTES:
        vertices[:, columns] = data[:, columns.start - 36:columns.stop - 36]
    return field


def collapsed(indices):
    """Triângulos sem área: a peça conserva vértices, lotes e colisão, e não é desenhada."""
    return np.repeat(indices.reshape(-1)[::3], 3).reshape(indices.shape)


def vehicle_parts(truck, glb, origin, model_mesh):
    """(nó, fatia do rig, malha, camada) das primitivas do veículo em repouso; a camada é None no vidro."""
    instance = transform(np.add(origin, truck.position), np.array((0., 0., 0., 1.)), 1.)
    codes = truck.codes()
    # O chassi do veículo que anda também é uma fatia do rig.
    body_code = vehicle.RIG + vehicle.MAX_PARTS if vehicle_visual.drivable(truck) else 0
    for i, (node, primitive, matrix) in enumerate(glb.root_primitives(instance)):
        material = primitive.get('material')
        index = None
        if material is not None and glb.data['materials'][material].get('name') in truck.glass:
            part, _ = glb.mesh(primitive, matrix, 0)
            vehicle.glaze(part.vertices)
        else:
            part, index = model_mesh(('vehicle', truck.resource, i), truck.resource, glb, primitive, matrix)
        if part.indices.size:
            code = codes.get(node, body_code)
            part.vertices.view(np.uint8)[:, 55] = code
            yield node, code, part, index


def draw_batches(meshes, moving, boxes, extra_flags=None, unseen=frozenset()):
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
            rig = int(part.vertices.view(np.uint8)[0, 55]) if slot == 0 and len(part.vertices) else 0
            rig = rig if rig >= vehicle.RIG else 0
            occluder = (slot == 0 and i < boxes and not rig and id(part) not in unseen
                        and np.count_nonzero(half > .38) >= 2)
            layer = int(part.vertices[:, 8].max())
            flags = int(occluder) | (extra_flags.get(id(part), 0) if extra_flags else 0)
            batches.extend(struct.pack('<6f4I', *((lo + hi) * .5), *half, end,
                                       len(moving)+1 if wind else rig or slot, layer, flags))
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


def finished_layer(origin, settings, unity):
    """Camada com o acabamento de uma casa gravado nos texels, com a conta que o shader faz na primária."""
    base, normal = origin.base.copy(), origin.normal.copy()
    vectors = normal[..., :3].astype(np.float32) / 255 * 2 - 1
    occlusion = 1.
    if unity:  # Nas fontes Unity o azul guarda a oclusão; o Z da normal sai de X e Y.
        occlusion = normal[..., 2:3].astype(np.float32) / 255
        vectors[..., 2] = np.sqrt(np.clip(1 - np.square(vectors[..., :2]).sum(axis=-1), 0, 1))
    relief = settings.get('relief', 1)
    if unity or relief != 1:
        vectors[..., :2] *= relief
        normal[..., :3] = unorm8(.5 + .5 * unit_vectors(vectors))
    tint = np.asarray(settings.get('color', (1, 1, 1)), dtype=np.float32)
    rgb = srgb_to_linear(base[..., :3].astype(np.float32) / 255) * tint * occlusion
    base[..., :3] = unorm8(linear_to_srgb(rgb))
    if 'roughness' in settings:
        base[..., 3] = round(settings['roughness'] * 255)
    if 'metallic' in settings:
        normal[..., 3] = round(settings['metallic'] * 255)
    return Layer(base, normal, origin.occlusion, origin.uv_set)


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


def mounted_box(box, material, instance, scale):
    part = box_mesh(box, 0, material)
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
        if not isinstance(index, dict) or len(raw) != HEADER.size or raw[:4] != MAGIC:
            raise ValueError('cabeçalho VG10 ou índice inválido')
        return index
    except (OSError, ValueError) as error:
        raise ValueError(f'base VG10 ausente ou inválida ({error}); execute a preparação completa, sem --room') from error


def validate_base(data, prefix, solid, windows, index, objects, layer_names, rooms, expected_size):
    def incompatible(reason):
        raise ValueError(f'base VG10 incompatível ({reason}); execute a preparação completa, sem --room')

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


@lru_cache(maxsize=1)
def encoder_key():
    return digest((SCENE_DIR / 'blocks.cpp').read_bytes())


def _encode_blocks(library, attr, pixels):
    height, width = pixels.shape[:2]
    blocks = np.empty(texture_bytes(width, height), dtype=np.uint8)
    encode_texture = ctypes.CDLL(str(library.resolve())).compress_texture
    encode_texture.argtypes = (ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p)
    encode_texture.restype = None
    encode_texture(pixels.ctypes.data, width, height, attr == 'base', blocks.ctypes.data)
    return blocks


def compress(cache, library, label, attr, pixels):
    pixels = np.ascontiguousarray(pixels)
    if cache.bank is not None and cache.bank.encoder == encoder_key():
        page = cache.bank.compressed(pixels, attr)
        if page is not None:
            cache.stats['blocks']['hits'] += 1
            return page
    key = digest(pixels, (SCENE_DIR / 'blocks.cpp').read_bytes())
    return cache.arrays('blocks', (label, attr), key, lambda: (_encode_blocks(library, attr, pixels),), label=label)[0]


HIGH_PAGES_HEADER = struct.Struct('<4sIQ128s')
HIGH_PAGES_ROW = struct.Struct('<IIQQ')  # camada, lado, primeiro byte, bytes do par BC7


def write_high_pages(out, pages, size, digest_, cache, library):
    """Páginas opcionais do pacote, em ordem de camada; não ampliar atlas VG10 nem reter pixels altos em lote."""
    ordered = sorted(pages.items())
    out.write(HIGH_PAGES_HEADER.pack(b'TXH1',len(ordered),size,digest_.encode('ascii')))
    pos = HIGH_PAGES_HEADER.size + len(ordered)*HIGH_PAGES_ROW.size
    for index, (side, *_) in ordered:
        both = 2*texture_bytes(side,side)
        out.write(HIGH_PAGES_ROW.pack(index,side,pos,both))
        pos += both
    for _, (side, glb, material, label) in ordered:
        # Consulte o par BC7 antes de decodificar e filtrar as imagens 2K/4K do GLB.
        def create():
            high = glb.material(material, side)
            return tuple(_encode_blocks(library, attr, np.ascontiguousarray(getattr(high, attr)))
                         for attr in ('base', 'normal'))

        key = (side, model_dependencies(glb, material), encoder_key())
        for page in cache.arrays('blocks', (label, side), key, create, label=label):
            out.write(page)
    if out.tell() != pos:
        raise ValueError('tamanho inesperado ao gravar páginas BC7 de alta resolução')


def write_package(out, prefix, solid, windows, layers, layer_names, resident, field, cache, library):
    out.write(prefix)
    for mesh in (solid, windows):
        out.write(mesh.vertices)
    for mesh in (solid, windows):
        out.write(mesh.indices)

    def blocks(page):
        attr, layer, label = page
        return compress(cache, library, label, attr, getattr(layer, attr))

    # As reservas compartilham o mesmo par imutável; cada ID conserva sua posição no VG10.
    unique, indices, requests = {}, [], []
    for layer, label in zip(layers, layer_names, strict=True):
        if id(layer) not in unique:
            unique[id(layer)] = len(unique)
            requests.extend((attr, layer, label) for attr in ('base', 'normal'))
        indices.append(unique[id(layer)])
    with ThreadPoolExecutor(max_workers=4) as pool:
        pages = list(pool.map(blocks, requests))
    sky = sky_pages.pages(cache, library)
    if (not 0 <= resident <= len(layers) or any(page.nbytes != LAYER_BYTES for page in pages)
            or len(sky) != 3 or any(page.nbytes != texture_bytes(*PANORAMA_SIZE) for page in sky)):
        raise ValueError('dimensões inválidas no atlas BC7')
    field = np.ascontiguousarray(field)
    # Os ponteiros continuam válidos até o fim da chamada; a escrita direta não usa o buffer Python.
    addresses = (ctypes.c_void_p * (2 * len(layers)))(*(pages[2*i+j].ctypes.data for i in indices for j in (0, 1)))
    write = ctypes.CDLL(str(library.resolve()), use_errno=True).write_atlas
    write.argtypes = (ctypes.c_ssize_t, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_size_t,
                      ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t)
    write.restype = ctypes.c_int
    out.flush()
    handle = out.fileno()
    if os.name == 'nt':
        import msvcrt
        handle = msvcrt.get_osfhandle(handle)
    if write(handle, addresses, len(layers), resident, LAYER_BYTES, THUMBNAIL_BYTES,
             field.ctypes.data, field.nbytes, (ctypes.c_void_p * 3)(*(page.ctypes.data for page in sky)), sky[0].nbytes):
        raise OSError(ctypes.get_errno(), 'falha ao gravar o atlas de materiais')


BUILTIN_LAYERS = ('vidro', 'linho', 'atlas de evidências',
                  'microdetalhe de madeira', 'microdetalhe de cal', 'microdetalhe de tecido')


def builtin_dependencies():
    """De que depende cada camada de `BUILTIN_LAYERS`."""
    grains = (source(inspect.getmodule(grain), scans), scan_stamp(inspect.getmodule(grain)._TRAMA_MATERIAL))
    return (source(glass, empty_layer, periodic_field, smoothstep, height_slopes, unit_vectors, unorm8),
            source(drapery.linen, drapery._branch, drapery._unit),
            (source(evidence), file_stamp(evidence.SERIF), file_stamp(evidence.SANS)),
            grains, grains, grains)


def builtin_layers(cache):
    """As camadas fixas do começo do atlas, na ordem de `BUILTIN_LAYERS`."""
    glazed, linen, clues, grains, *_ = builtin_dependencies()
    layers = [cached_layer(cache, 'procedural', 'glass', glazed, glass),
              cached_layer(cache, 'procedural', 'linen', linen, lambda: Layer(*drapery.linen(LAYER_SIZE))),
              cached_layer(cache, 'procedural', 'evidence', clues, lambda: Layer(*evidence.atlas()))]
    arrays = cache.arrays('procedural', 'grain', grains,
                          lambda: (array for pair in grain(LAYER_SIZE) for array in pair))
    layers.extend(Layer(*pair) for pair in zip(arrays[::2], arrays[1::2], strict=True))
    return layers


def reserve_layer(cache):
    return Layer(*cache.arrays('procedural', 'reserva nativa', source(unity_finishes.neutral),
                               unity_finishes.neutral))


def unity_layers(cache):
    """Fontes de parede e piso já recortadas e tingidas: (cor, normal) de cada uma."""
    files = unity_finishes.source_files()
    arrays = cache.arrays('materials', 'fontes Unity', (source(unity_finishes), [file_stamp(f) for f in files]),
                          lambda: (a for pair in unity_finishes.build_layers() for a in pair), label='fontes Unity')
    return list(zip(arrays[::2], arrays[1::2], strict=True))


def detail_dependencies(spec):
    """De que dependem as quatro páginas 2K de um escaneamento."""
    height = scans.ROOT / f"{spec['scan']['file']}_altura.png"
    return (spec, scan_stamp(spec), file_stamp(height),
            source(scans, _detail_tiles, _finish, unorm8, linear_to_srgb))


def detail_tiles(cache, spec, name):
    """(cor, normal) das quatro páginas 2K do material, em sequência."""
    return cache.arrays('procedural', f'2k:{name}', detail_dependencies(spec), lambda: _detail_tiles(spec))


def model_label(name, glb, material):
    """Rótulo da camada do material `material` do modelo `name`."""
    definition = {} if material is None else glb.data['materials'][material]
    label = f'{name} — {definition.get("name") or "material sem nome"}'
    return label if material is None else f'{label} (índice {material})'


def model_dependencies(glb, material):
    """(código, conteúdo, acabamento, regiões de tecido) da camada de um material de modelo."""
    definition = {} if material is None else glb.data['materials'][material]
    stem = Path(glb.filename).stem
    code = source(Glb.material, Glb.image, Glb.image_view, Glb.data_image, empty_layer,
                  srgb_to_linear, linear_to_srgb, resize_linear_channel, unorm8, unit_vectors)
    regions = TEXTILE_REGIONS.get(stem)
    if glb.filename in ('sofa.glb', 'armchair.glb'):
        finish = source(upholstery)
    elif definition.get('name') == stem and regions:
        finish = source(apply_textile_detail, smoothstep, height_slopes)
    else:
        finish = None
    return code, glb.material_key(definition), finish, regions


def model_layer(cache, glb, name, material, label):
    return cached_layer(cache, 'materials', (name, material), model_dependencies(glb, material),
                        lambda: glb.material(material), label=label)


def material_code(spec):
    """Resumo do código e das fotos que geram a camada de um material do catálogo."""
    code = [source(procedural_layer, _finish, empty_layer, unorm8, srgb_to_linear, linear_to_srgb)]
    pattern = spec.get('pattern')
    if 'scan' in spec:
        code += [source(scans), scan_stamp(spec)]
        if pattern == 'terrain_splat':
            code.append(source(terrain_splat, periodic_field, smoothstep, height_slopes, unit_vectors))
    elif pattern in ('wood', 'plaster', 'tile', 'metal'):
        generator = {'metal': metal_surface, 'plaster': plaster_surface, 'tile': tile_surface}.get(pattern, wood_surface)
        code.append(source(generator, periodic_field, smoothstep, height_slopes, unit_vectors))
    elif pattern in _STREET_PATTERNS:
        code.append(source(street_surface, periodic_field, smoothstep, height_slopes, unit_vectors))
    elif pattern == 'leaf_card':
        code.append(source(leaf_card, periodic_field, smoothstep, height_slopes, unit_vectors))
    elif pattern == 'engraving':
        code.append(source(inspect.getmodule(engraving)))
    return code


def material_layer(cache, materials, material):
    """Camada do atlas de um material do catálogo, lida do cache quando nada dela mudou."""
    spec = materials[material]
    return cached_layer(cache, 'procedural', ('material', material), (spec, material_code(spec)),
                        lambda: procedural_layer(spec), label=material)


_FACADE_TONES = {'paint_ochre': [166, 153, 126]}  # Ocre lavado de sol e chuva; os demais seguem a tinta.


def facade_wear(vertices, panes, plans):
    """Desgaste da pintura externa por vértice, de 0 a 255: sob janelas, nas quinas e sob o beiral.

    A base da parede fica com o shader, que a mede pela altura."""
    def fade(distance, near, far):
        t = np.clip((far - distance) / (far - near), 0, 1)
        return t * t * (3 - 2*t)

    x, y, z = vertices[:, :3].T
    wear = np.zeros(len(vertices), dtype=np.float32)
    for center, horizontal, vertical in panes:
        across = 0 if abs(horizontal[0]) > abs(horizontal[2]) else 2
        half = abs(horizontal[across])
        near = np.flatnonzero(np.abs(vertices[:, 2-across] - center[2-across]) < .3)
        side = fade(np.abs(vertices[near, across] - center[across]), half - .1, half + .25)
        below = center[1] - abs(vertical[1]) - y[near]
        wear[near] = np.maximum(wear[near], .85 * side * fade(below, .1, .95) * (below > -.1))
    for plan in plans:
        px, _, pz = plan.building.entities[plan.building.id].components['position']
        for level, rects in enumerate(plan.outlines):
            floor = 3*level
            storey = np.flatnonzero((y > floor - .1) & (y < floor + 3.1))
            points = {(round(a, 3), round(b, 3)) for x0, z0, x1, z1 in rects for a in (x0, x1) for b in (z0, z1)}
            for a, b in points:
                filled = sum(any(x0 < a+dx < x1 and z0 < b+dz < z1 for x0, z0, x1, z1 in rects)
                             for dx in (-.02, .02) for dz in (-.02, .02))
                if filled == 1:  # Só a quina que avança para fora.
                    wear[storey] = np.maximum(wear[storey], .7 * fade(
                        np.hypot(x[storey] - a - px, z[storey] - b - pz), .1, .65))
            if level + 1 == len(plan.outlines):
                inside = np.zeros(len(storey), dtype=bool)
                for x0, z0, x1, z1 in rects:
                    inside |= ((x[storey] > x0+px-.3) & (x[storey] < x1+px+.3)
                               & (z[storey] > z0+pz-.3) & (z[storey] < z1+pz+.3))
                wear[storey] = np.maximum(wear[storey], .6 * inside * fade(floor + 3 - y[storey], .05, .45))
    return np.rint(255*wear).astype(np.uint8)


def material_catalog(scene=None):
    """Catálogo efetivo de materiais da cena: os da cena somados aos das peças do bairro. Sem `scene`, lê o scene.json."""
    if scene is None:
        scene = house.read_json(SCENE_DIR / 'scene.json')
    facades = {architecture.FACADE + color: dict(
        color=_FACADE_TONES.get(color, scene['materials'][color]['color']), roughness=.92, metalness=0,
        pattern='plaster', scan='tinta-fina', facade=True) for color in scenery.COLORS}
    return scans.resolve(scene['materials'] | facades | architecture.MATERIALS | grounds.MATERIALS |
                         case_pickup.MATERIALS | scenery.MATERIALS | streets.MATERIALS, scene['scans'])


def cache_activity(function):
    @wraps(function)
    def run(*args, **kwargs):
        with artifact_cache.activity(cache_directory()):
            return function(*args, **kwargs)
    return run


@cache_activity
def bake(scene, plan, library, output, room=None, removed=(), *, concealed=frozenset(), report_path=None,
         progress=lambda stage, share: None, loaded=None, textures=None):
    """Grava o pacote. `progress(etapa, parcela)` acompanha o preparo, de 0 a 1.

    `concealed` traz as camadas ocultas de uma casa isolada; no bairro valem as dele.
    Com `loaded`, o índice de um pacote já preparado, monta só as casas de `plan` com as camadas dele e nada grava:
    devolve (registros, blocos, texels de luz ou None). É o caminho de `house_mesh.build`. Camadas novas ou
    trocadas ficam em `textures`, um `atlas.Atlas` do pacote; sem ele, pedem o preparo completo."""
    import atlas  # Local: atlas importa este módulo.
    if report_path is None:
        report_path = project.BUILD / 'dev' / 'bake-report.json'
    progress('Montando casas e ruas' if hasattr(plan, 'compose') else 'Montando a casa', 0.)
    cache = Cache()
    neighborhood = plan if hasattr(plan, 'compose') else None
    if neighborhood is not None and room is not None:
        raise ValueError('prepare o bairro completo, sem restringir a iluminação a um ambiente')
    rooms = room_names(plan) if neighborhood is None else None
    zone = find_zone(plan, rooms, room) if room is not None else None
    index_path = None if output is None else output.with_suffix('.edit.json')
    base_index = require_base(output, index_path) if zone is not None else None
    layers = builtin_layers(cache)
    layer_names = list(BUILTIN_LAYERS)
    layer_by_key = {'linen': 1}
    materials = material_catalog(scene)
    # Modelos que dividem a camada de outro: rótulo e conteúdo levam a ela quando só uma casa é montada.
    aliases, contents = {}, {}
    frozen = loaded is not None and textures is None
    if loaded is None:
        catalog = atlas.Catalog(materials, cache)
    else:
        # As camadas do pacote carregado, pelo nome; só as que a casa usa são lidas.
        if frozen:
            textures = atlas.Atlas(loaded, cache=cache)
        textures.catalog.reload()
        catalog, layer_names, aliases, contents = textures.catalog, textures.names, textures.aliases, textures.contents
        layers += [None] * (len(layer_names)-len(layers))

    def outside_atlas(label):
        from regional import NeedsRebuild  # Local: regional importa este módulo.
        return NeedsRebuild(f'material fora do atlas: {label}')

    sources_appended = loaded is not None

    def append_sources():
        nonlocal sources_appended
        if not sources_appended:
            unity_finishes.append_layers(layers, layer_names, Layer, lambda: unity_layers(cache),
                                         lambda: reserve_layer(cache))
            sources_appended = True

    if neighborhood is not None:
        concealed = neighborhood.concealed
    meshes = []
    removed_meshes = []
    unseen = []  # Malhas fora do desenho por camada oculta.

    def built(parts):
        """Partes da construção, que saem do desenho quando a camada dela está oculta."""
        if 'buildings' in concealed:
            unseen.extend(parts)
        return parts

    def cover():
        """Acompanha em `layers` o que o atlas carregado acrescentou."""
        layers.extend([None] * (len(layer_names)-len(layers)))

    def layer_index(key, label, create, locate=None):
        """Camada de `key`; num pacote carregado, `locate` dá o ID dela (o do rótulo, se não houver)."""
        if key not in layer_by_key:
            if loaded is None:
                # A faixa editável é fixa, não o número de materiais da cena.
                # Reserve as fontes antes de alocar o primeiro ID excedente.
                if len(layers) == unity_finishes.NATIVE_LAYER_LIMIT:
                    append_sources()
                if len(layers) == MAX_LAYERS:
                    raise ValueError(f'mais de {MAX_LAYERS} materiais em uso; próximo material: {key}')
                at = len(layers)
                layers.append(create())
                layer_names.append(label)
            else:
                at = locate() if locate else textures.add(label)
                cover()
                if layers[at] is None:
                    layers[at] = create()
            layer_by_key[key] = at
        return layer_by_key[key]

    def procedural_index(material):
        return layer_index(material, f'procedural: {material}', lambda: material_layer(cache, materials, material),
                           lambda: textures.material(material))

    def source_layer(label):
        """Camada de um rótulo já no atlas, lida agora se ainda não foi."""
        at = layer_names.index(label) if loaded is None else textures.add(label)
        cover()
        if layers[at] is None:
            layers[at] = catalog.layer(label)
        return layers[at]

    world = neighborhood.doc.data.get('world') if neighborhood is not None else None
    relief = bool(world and world['enabled'])
    # Num mundo ativo, cada casa e cada móvel saem do VG10 para famílias SEC2 próprias.
    homes = None
    if neighborhood is not None:
        import house_mesh  # Local: house_mesh importa este módulo.
        plan = neighborhood.compose(layer_names, procedural_index)
        if house_mesh.streamed(neighborhood, world):
            homes = house_mesh.Homes(neighborhood)
        structure_plans = neighborhood.plans
        rooms = {zone[0]: zone[0] for zone in plan.zones}
        # Casa que pode ter abajur e objetos interativos, e tem a picape; None na área do bairro.
        home = neighborhood.primary if neighborhood.primary in neighborhood.plans else None
        primary = (0., 0., 0.) if home is None else neighborhood.positions[home]
    else:
        structure_plans = {plan.building.id: plan}
        home, primary = plan.building.id, (0., 0., 0.)
    if loaded is not None and homes is None:
        from regional import NeedsRebuild
        raise NeedsRebuild('o pacote não tem as casas em setores')
    # A prévia temporária limita móveis e lotes ao recorte, sem 2K nem luz traçada; a planta, as portas e a
    # colisão de todas as casas ficam.
    preview = None if neighborhood is None or loaded is not None else neighborhood.preview
    far, unity = set(), False
    if preview is not None:
        targets = {name for item in neighborhood.studio.get('finishes', {}).values()
                   for label, settings in item.get('materials', {}).items()
                   for name in (label, settings.get('texture', label))}
        unity = any(name.startswith(unity_finishes.UNITY_PREFIX) for name in targets)
        # Acabamento sobre textura de modelo exige que o modelo dela continue no atlas.
        if all(name.startswith(('procedural: ', unity_finishes.UNITY_PREFIX)) for name in targets):
            far = {key for key in structure_plans if not neighborhood.shows(key)}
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
    excluded_boxes = set()
    for entity in entities.values() if zone is not None else ():
        for box in entity.boxes:
            if (entity.kind in ('floor', 'ceiling') and
                    entities[entity.rooms[0]].components['name'] != zone[1][0] or
                    entity.id.removeprefix(plan.building.id + '/').split('/')[0]
                    in ('grounds', 'boundary', 'gate', 'post')):
                excluded_boxes.add(id(box))
    slab_boxes = {id(box) for entity in entities.values() if entity.kind in ('floor', 'ceiling')
                  for box in entity.boxes} if zone is not None else set()
    skipped = set()
    slabs = set()
    finished = []  # (malha, chave) das peças com o acabamento da própria casa.

    def prism(box, index, *, transform_box=None):
        material = materials[box['material']]
        # Montar uma caixa é dez vezes mais rápido que ler a malha dela do cache.
        part = box_mesh(box, 0, material) if transform_box is None else mounted_box(box, material, *transform_box)
        part.vertices[:, 8] = index
        return part

    # As caixas do bairro vêm casa a casa, na ordem em que `compose` as juntou.
    shapes = {}
    box_parts = [part for key, house_plan in structure_plans.items()
                 for part in house_box_meshes(cache, key, house_plan.boxes, materials,
                                              (0., 0., 0.) if neighborhood is None else neighborhood.positions[key],
                                              shapes)]
    for number, (box, part) in enumerate(zip(plan.boxes, box_parts, strict=True)):
        index = procedural_index(box['material'])
        part.vertices[:, 8] = index
        if homes is not None:
            homes.boxes[homes.box_owner[number]].append((part, box))
        if id(box) in excluded_boxes:
            skipped.add(id(part))
        elif id(box) in slab_boxes:
            slabs.add(id(part))
        built((part,))
        if 'finish' in box:
            finished.append((part, box['finish']))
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
    if relief and world['material'] not in materials:
        raise ValueError(f'material do terreno desconhecido: {world["material"]}; '
                         'use um material de materials/ ou de grounds.MATERIALS no mundo')
    if relief:
        if loaded is None:
            import terrain_ops
            terrain_ops.check(neighborhood.doc, world)
        procedural_index(world['material'])
        # A primeira casa, parede, porta ou cômodo não pede atlas novo, seja ela a primária ou não.
        for material in (*house_mesh.RESERVED, *case_pickup.LAYERS):
            procedural_index(material)
    ground_layers = {key: procedural_index(key) for key in grounds.MESH_MATERIALS}
    lots = ([((0., 0., 0.), plan.outlines, plan.entrances, plan.facade, None)] if neighborhood is None
            else neighborhood.lots())
    for number, (position, outlines, entrances, facade, variant) in enumerate(lots):
        if far and list(structure_plans)[number] in far:
            continue
        key = 'grounds' if neighborhood is None else ('lote', outlines, tuple(map(tuple, entrances)), facade)
        lot_layers = ground_layers | {grounds._PLASTER: procedural_index(facade)}
        meters = materials[facade]['scan']['meters'] if 'scan' in materials[facade] else 1.
        if relief:
            key = 'terrain-lot', key
            build = lambda: grounds.meshes(make_mesh, lot_layers, outlines, entrances, terrain=True, meters=meters)
        else:
            build = lambda: grounds.meshes(make_mesh, lot_layers, outlines, entrances, meters=meters)
        outside = cached_meshes(cache, key, (source(grounds, make_mesh), lot_layers, meters, outlines, entrances),
                                build, label='terreno')
        if any(position):
            for part in outside:
                part.vertices[:, :3] += position
        if variant is not None:
            finished.extend((part, variant) for part in outside
                            if len(part.vertices) and part.vertices[0, 8] == lot_layers[grounds._PLASTER])
        meshes.extend(built(outside))
        skipped.update(map(id, outside))
        if homes is not None:
            homes.yard[list(structure_plans)[number]].extend((part, None) for part in outside)
    outside = []
    if neighborhood is not None:
        if not relief:
            meshes.append(neighborhood.plain(make_mesh, procedural_index))
            if 'terrain' in concealed:
                unseen.append(meshes[-1])
        for material in neighborhood.PALETTE:
            procedural_index(material)
    truck = vehicle.load() if home is not None else None
    # O veículo que anda fica na parte residente, sem colisor nem sombra assados; o parado segue com a casa.
    drivable = vehicle_visual.drivable(truck)
    if truck is not None and homes is not None and not drivable:
        homes.vehicle = (truck.resource, catalog.glb(truck.resource).signature, truck.position, vehicle.body(truck),
                         sorted(truck.glass), truck.parts)
    if home is not None:
        if truck is None:
            pickup_layers = {key: procedural_index(key) for key in case_pickup.LAYERS}
            pickup = cached_meshes(cache, 'pickup', (source(case_pickup, grounds, make_mesh), pickup_layers),
                                   lambda: case_pickup.meshes(make_mesh, pickup_layers), label='picape')
            if any(primary):
                for part in pickup:
                    part.vertices[:, :3] += primary
            meshes.extend(pickup)
            skipped.update(map(id, pickup))
            if homes is not None:
                homes.yard[home].extend((part, None) for part in pickup)
        if not drivable:
            px, py, pz = primary
            x, z, half_x, half_z, bottom, top = vehicle.body(truck)
            bodies.append((px+x, pz+z, half_x, half_z, 1, 0, py+bottom, py+top))
            sounds.append(acoustics.body('metal'))
            if homes is not None:
                homes.fixed[home].append(dict(body=list(bodies[-1]), sound=sounds[-1]))
    for i, (group, door) in enumerate(zip(moving, plan.doors)):
        brass = layer_by_key['brass']
        group.extend(built(cached_meshes(cache, ('door', i), (source(architecture, make_mesh), asdict(door), brass),
                                         lambda: architecture.meshes(make_mesh, {'brass': brass}, (door,)),
                                         label='ferragens das portas')))
    curtain_layers = {key: layer_by_key[key] for key in (
        'linen', 'frame_walnut', 'brass', 'frame_fillet', 'frame_recess')} if plan.curtains else {}
    curtain_code = digest(
        source(drapery.meshes, drapery._emit, drapery._curtain, drapery._panel,
               drapery._silhouette, drapery._ease, drapery._turned, drapery._sweep,
               drapery._faces, drapery._unit, architecture._Wall.point, make_mesh),
        (drapery._ROD_Y, drapery._ROD_Z, drapery._COLUMNS, drapery._ROWS, drapery._GATHER),
        drapery._SUPPORTS, drapery._SILHOUETTE_V, drapery._SILHOUETTE_X)
    for i, (wall, center) in enumerate(plan.curtains):
        hung = built(cached_meshes(cache, ('curtain', i), (curtain_code, asdict(wall), center, curtain_layers),
                                   lambda: drapery.meshes(make_mesh, curtain_layers, ((wall, center),)),
                                   label='cortinas e varões'))
        meshes.extend(hung)
        if homes is not None:
            homes.curtain(i, wall, hung)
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
    pending_parts = []
    records = {}
    shared_materials = {}
    high_pages, checked_high = {}, set()
    # Modelos de acabamento fixo ficam depois das fontes Unity e não gastam a faixa editável.
    fixed_finish = tuple(scene.get('fixed_finish_models', ()))
    posts = neighborhood.posts() if neighborhood is not None else []
    reusable = {}
    if loaded is not None:
        house_key, = structure_plans
        previous = loaded['houses'].get(house_key)
        if previous and previous['shell'] == homes.shell(house_key, posts, removed):
            reusable = {item['path']: item for item in previous['objects']}
            if previous['clues'] is not None:
                clues[:] = previous['clues']

    def model_mesh(identity, name, glb, primitive, matrix, forced=None):
        """(malha, camada) de uma primitiva de modelo; `forced` é o material da cena que troca o dela."""
        material = primitive.get('material')
        label = model_label(name, glb, material)
        dependencies = model_dependencies(glb, material)
        _, content, finish, regions = dependencies
        layer_key = ('glb', name, material)
        if finish is None and not regions:
            # Modelos com o mesmo material dividem a camada do primeiro que o usa.
            layer_key = shared_materials.setdefault(content, layer_key)
        shared = None if finish is not None or regions else digest(content)
        index = (procedural_index(forced) if forced is not None
                 else layer_index(layer_key, label,
                                  lambda: model_layer(cache, glb, name, material, label),
                                  lambda: textures.model(label, shared, digest(dependencies))))
        if forced is None:
            aliases[label] = index
            if shared:
                contents[shared] = index
        layer = layers[index]
        if loaded is None and preview is None and index not in checked_high and forced is None:
            checked_high.add(index)
            high_side = glb.high_material_side(material)
            if high_side:
                high_pages[index] = (high_side, glb, material, label)
        mesh_key = digest(glb.mesh_key(primitive, matrix, layer.uv_set),
                          source(Glb.mesh, Glb.accessor, Glb.read_elements, make_mesh,
                                 unit_vectors, triangle_indices), COMPONENT_TYPES, ELEMENT_WIDTHS)

        def geometry():
            part, uv = glb.mesh(primitive, matrix, layer.uv_set)
            if uv.dtype == np.dtype('<f4'):
                return part.vertices, part.indices
            return part.vertices, part.indices, uv

        vertices, indices, *original_uv = cache.arrays('geometry', identity, mesh_key, geometry, label=name)
        part = Mesh(vertices, indices)
        vertices[:, 8] = index
        if layer.occlusion is not None:
            # A oclusão do atlas não participa da malha nem de sua invalidação.
            uv = original_uv[0] if original_uv else vertices[:, 6:8]
            vertices[:, 9] = sample_occlusion(layer.occlusion, uv)
        return part, index

    for spec in sorted(plan.assets, key=lambda spec: spec['file'].startswith(fixed_finish)):
        if far and spec['id'].partition('/')[0] in far:
            continue
        if preview is None and spec['file'].startswith(fixed_finish):
            append_sources()
        authored_role = spec.get('role')
        secondary = neighborhood is not None and (home is None or not spec['id'].startswith(home + '/'))
        role = None if secondary else authored_role
        name = spec['file']
        glb = catalog.glb(name)
        solids = spec.get('solid', True)
        if secondary and authored_role in ('table', 'chair', 'rug', 'radiogram'):
            solids = authored_role != 'rug'
        slot = {'table': table, 'chair': table+1, 'rug': table+2, 'radiogram': table+3}.get(role)
        pose = [*spec['position'], spec.get('yaw', 0), spec.get('scale', 1)]
        if homes is not None:
            attached = plan.attachments.get(spec['id'], ())
            shape = digest(name, glb.signature, authored_role, solids,
                           scene.get('model_materials', {}).get(name, {}),
                           [(box['local'], box.get('finish')) for box in attached])
            signature = digest(shape, pose, spec['id'] in removed, slot-table if slot is not None else None)
            old = reusable.get(spec['id'])
            if old is not None and previous['signatures'][spec['id']] == signature:
                # Sem sombra permanente: nem os vértices nem as texturas deste móvel entram no cálculo.
                homes.objects[house_key].append(dict(path=spec['id'], signature=signature, saved=old))
                if slot is not None:
                    bodies[slot], sounds[slot] = old['bodies'][0], old['sounds'][0]
                continue
        half_yaw = math.radians(spec.get('yaw', 0)) * 0.5
        instance = transform(spec['position'], np.array((0, math.sin(half_yaw), 0, math.cos(half_yaw))),
                             spec.get('scale', 1.0))
        parts = []
        # Peças do modelo que trocam o próprio material por um da cena (vidro, por exemplo).
        replaced = {id(primitive): key for node, key in scene.get('model_materials', {}).get(name, {}).items()
                    for primitive in glb.node_primitives(node)}
        for i, (primitive, matrix) in enumerate(glb.primitives(instance)):
            forced = replaced.get(id(primitive))
            part, index = model_mesh((spec['id'], name, i), name, glb, primitive, matrix, forced)
            if part.indices.size:
                if role in ('table', 'radiogram'):
                    evidence.remap(glb.filename, part.vertices, spec['position'][1], spec.get('scale', 1))
                pending_parts.append((part, index))
                parts.append(part)
        if parts:
            first_body = len(bodies)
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
            for box in plan.attachments.get(spec['id'], ()):
                material = box['material']
                part = prism(box['local'], layer_by_key[material],
                             transform_box=(instance, spec.get('scale', 1)))
                parts.append(part)
                if 'finish' in box:
                    finished.append((part, box['finish']))
                if box.get('solid'):
                    if slot is None:
                        slot = len(bodies)
                    bodies.append(box['footprint'])
                    sounds.append(layer_by_key[material])
                    body_count += 1
            if 'objects' in concealed:
                unseen.extend(parts)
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
                                         pose=pose,
                                         count=len(parts), vertices=sum(len(p.vertices) for p in parts))
            if homes is not None:
                interactive = slot is not None and table <= slot < table+4
                own = [*([slot] if interactive else ()), *range(first_body, len(bodies))]
                homes.furnish(spec['id'].partition('/')[0], parts=parts, path=path, shape=shape,
                              signature=signature,
                              pose=pose, bodies=[bodies[i] for i in own], sounds=[sounds[i] for i in own],
                              lamp=records[id(parts[0])]['lamp'], slot=slot-table if interactive else None)
            # Pontos em coordenadas glTF dos objetos de coffee.py e radiogram.py.
            if role == 'table':
                clues[0] = instance[:3] @ (-.186, .505, -.032, 1)
                clues[1] = instance[:3] @ (.267, .55, -.062, 1)
            elif role == 'radiogram':
                clues[2] = instance[:3] @ (-.266, .896, 0, 1)
    truck_glass = []
    # Num mundo ativo sem a casa primária o veículo só reserva as camadas: a primeira casa não pede atlas novo.
    stock = truck if truck is not None else vehicle.load() if relief and loaded is None and preview is None else None
    # O que anda já está residente no pacote carregado: a casa não ganha outra cópia.
    if drivable and homes is not None and loaded is not None:
        stock = None
    resident_vehicle = []  # Malhas do veículo que anda nos lotes residentes de um mundo com casas em setores.
    driven, lenses = set(), set()  # Malhas do veículo que anda e, entre elas, as lentes que acendem.
    if stock is not None:
        lamp_nodes = {part.node for part in stock.parts if part.kind in vehicle_visual.LAMPS}
        parts = []
        for node, code, part, index in vehicle_parts(stock, catalog.glb(stock.resource), primary, model_mesh):
            if code and truck is not None and homes is not None and not drivable:
                homes.rig[id(part)] = code
            if node in lamp_nodes:
                lenses.add(id(part))
            if index is None:
                truck_glass.append(part)
            else:
                pending_parts.append((part, index))
                parts.append(part)
        if truck is not None:
            meshes.extend(parts)
            skipped.update(map(id, parts))
        if drivable:
            driven.update(map(id, parts))
            if homes is not None:
                resident_vehicle = parts
        elif truck is not None and homes is not None:
            homes.yard[home].extend((part, None) for part in parts)
    if preview is None or unity:
        append_sources()
    # Depois das fontes Unity, fora da faixa que o acabamento da casa primária altera.
    for part, variant in finished:
        material, settings = neighborhood.variants[variant]
        if variant not in materials:
            spec = materials[material]
            # Sem ajuste, as páginas de aproximação do original servem; com ajuste, elas o desfariam.
            materials[variant] = {key: value for key, value in spec.items() if key != 'detail2k'}
            if not settings and 'detail2k' in spec:
                materials[variant]['detail2k'] = material if spec['detail2k'] is True else spec['detail2k']
        origin = settings.get('texture', f'procedural: {material}')
        catalog.recipes[f'acabamento: {variant}'] = [origin, settings]
        index = layer_index(variant, f'acabamento: {variant}', lambda: finished_layer(
            source_layer(origin), settings, origin.startswith(unity_finishes.UNITY_PREFIX)))
        part.vertices[:, 8] = index
        part.vertices[:, 6:8] *= settings.get('scale', 1)
    anchor = None
    if neighborhood is not None and loaded is None:
        # Os materiais só da rua ficam depois da faixa editável, que os cômodos já ocupam.
        outside, lit_chunks = neighborhood.chunks(cache, procedural_index, reduce_hlod=hlod_reducer(library))
        if homes is not None or relief and not meshes:
            anchor = neighborhood.anchor(make_mesh, procedural_index(world['material']))
            meshes.append(anchor)
            skipped.add(id(anchor))
    aux_layers = {}
    for index in sorted({index for _, index in pending_parts}):
        layer = layers[index]
        if layer.aux is None:
            continue
        label = f'auxiliar: {layer_names[index]}'
        if loaded is None:
            if len(layers) >= MAX_LAYERS:
                raise ValueError(f'mais de {MAX_LAYERS} materiais em uso; próximo auxiliar: {layer_names[index]}')
            aux_layers[index] = len(layers)
            layers.append(Layer(layer.aux, np.zeros_like(layer.normal)))
            layer_names.append(label)
        else:
            aux_layers[index] = textures.add_aux(index)
            cover()
            layers[aux_layers[index]] = Layer(layer.aux, np.zeros_like(layer.normal))
    for part, index in pending_parts:
        layer = layers[index]
        aux_index = aux_layers.get(index)
        # Além de 254 o ID não cabe no byte: o motor o lê da tabela do bloco de texturas.
        code = aux_index + 1 if aux_index is not None and aux_index < 255 else 0
        vertices = part.vertices.view(np.uint8)
        vertices[:, 59] = code
        flags = extra_flags.get(id(part), 0) | code << 8
        if layer.blend:
            flags |= 8
        if flags:
            extra_flags[id(part)] = flags
    for file in catalog.glbs.values():
        file.save_views()
    del pending_parts, finished
    # Páginas de aproximação fora da faixa editável. O byte auxiliar aponta para
    # a primeira; os dois bytes altos do lote pedem o grupo inteiro ao streaming.
    close_pages = {}
    pages_by_source = {}
    def add_detail(base, sources):
        if len(sources) == 1 and sources[0] in pages_by_source:
            close_pages[layer_by_key[base]] = (pages_by_source[sources[0]], 4)
            return
        count = 4 * len(sources)
        if len(layers) + count > MAX_LAYERS:
            raise ValueError(f'Atlas sem espaço para as {count} páginas 2K de {base}')
        close_pages[layer_by_key[base]] = (len(layers), count)
        for name in sources:
            pages_by_source[name] = len(layers)
            tiles = detail_tiles(cache, materials[name], name)
            for i in range(4):
                layers.append(Layer(*tiles[2*i:2*i+2]))
                layer_names.append(f'2K: {name} {i}')

    if loaded is None:
        # Na prévia, as páginas 2K esperam o preparo completo.
        for base, sources in _detail_groups(materials, layer_by_key) if preview is None else ():
            add_detail(base, sources)
    else:
        close_pages = textures.pages()
        cover()
        if frozen and textures.fresh:
            raise outside_atlas(layer_names[min(textures.fresh)])
    for part in meshes:
        group = close_pages.get(int(part.vertices[0, 8]))
        if group is not None:
            extra_flags[id(part)] = extra_flags.get(id(part), 0) | atlas.page_flags(group)
    absent = bodies[table:table+4] == [None] * 4
    if absent:
        # Os índices dos quatro objetos são fixos no motor: corpos sem volume, que o Studio marca como retirados.
        x, _, z = lamp['position']
        bodies[table:table+4] = [(x, z, 0, 0, 1, 0, -100, -100)] * 4
        sounds[table:table+4] = [acoustics.body('madeira')] * 4
    if None in bodies:
        raise ValueError('a planta precisa ter table, chair, rug e radiogram, ou nenhum deles')
    lamps = baked_lamps(lamp, plan, removed)
    if homes is not None:
        import house_index
        if home is not None:
            homes.clues = clues.tolist()
        slots = homes.slots((loaded or {}).get('houses', {}))
        houses = homes.records(layers=layer_names, materials=materials, slots=slots, removed=removed, posts=posts)
        if loaded is None:
            # Os colisores das casas seguem a ordem em que a troca de uma casa os remonta.
            ordered, housing = house_index.assemble(neighborhood.doc, dict(residential=0, sound=dict(bodies=[])),
                                                    houses, home)
            bodies, sounds = housing['bodies'], ordered['sound']['bodies']
    residential = len(bodies)
    if neighborhood is not None and loaded is None:
        # No fim da lista, para que o cenário não mude o número de nenhum corpo das casas.
        for box in neighborhood.volumes():
            (x, y, z), (w, h, d) = box['center'], box['size']
            bodies.append((x, z, w/2, d/2, *box.get('axis', (1, 0)), y-h/2, y+h/2))
            sounds.append(acoustics.body(box['sound']))
    if len(bodies) > MAX_BODIES or len(plan.zones) > 1024:
        raise ValueError(f'O lugar passa do limite de {MAX_BODIES} colisores ou de 1024 ambientes do pacote')

    panes = np.asarray(plan.panes, dtype='<f4').reshape(-1, 3, 3)
    # Conservar as malhas para desfazer e alternar casas, sem projetar
    # sombra permanente de objetos retirados na iluminação pré-calculada.
    for part in unseen:
        part.indices = collapsed(part.indices)
    static_indices = sum(part.indices.size for part in meshes)
    # Vidro não faz sombra; móvel de casa em setores também não, e por isso muda sem refazer a luz dela.
    blend_ranges = []
    offset = 0
    for part in meshes:
        size = part.indices.size
        if (extra_flags.get(id(part), 0) & 8 or id(part) in driven
                or homes is not None and id(part) in homes.furniture):
            blend_ranges.append((offset, offset + size))
        offset += size
    meshes.extend(removed_meshes)
    del removed_meshes
    batches = (draw_batches(meshes, moving, box_count, extra_flags, set(map(id, unseen))) if homes is None
               else draw_batches([*([anchor] if anchor else []), *resident_vehicle], [()]*len(moving), 0, extra_flags))
    had_unseen = bool(unseen)
    del unseen
    moving_vertices = sum(len(part.vertices) for part in meshes)
    for group in moving:
        meshes.extend(group)
    vertex = 0
    for batch, part in enumerate(meshes):
        if record := records.get(id(part)):
            record.update(batch=batch, vertex=vertex)
        vertex += len(part.vertices)
    vertex_mask = zone_vertices(meshes, zone[1], skipped, slabs) if zone is not None else None
    changed = None
    if loaded is not None:
        changed = homes.changed(house_key, previous, houses[house_key]['shell'])
        if changed is not None:
            vertex_mask = homes.mask(meshes, house_key, changed)
    inside = len(meshes)
    meshes.extend(mesh for chunk in outside for _, mesh in chunk.parts)
    ends = [vertices := 0] + [vertices := vertices + len(mesh.vertices) for mesh in meshes]
    glowing = [(ends[i], ends[i+1]) for i, part in enumerate(meshes) if id(part) in lenses]
    index_ends = [indices := 0] + [indices := indices + mesh.indices.size for mesh in meshes]
    # Uma malha só para o cálculo da luz: o pacote, o exterior que faz sombra e, por fim, o detalhe dele.
    everything = join_meshes(meshes)
    shading = inside + sum(len(chunk.parts) for chunk in outside[:lit_chunks]) if outside else inside
    yard, solved = ends[inside], ends[shading]
    solid = Mesh(everything.vertices[:ends[inside]], everything.indices[:index_ends[inside]])
    # O pré-cálculo não amostra cobertura nem transmissão: cartões de folhas e vidro não são paredes.
    # A folhagem continua recebendo a luz assada e projetando sombras no passe Vulkan.
    leaf_layer = layer_by_key.get(scenery.TREE_LEAF)
    exterior_shadows = []
    start = index_ends[inside]
    part = inside
    for i, chunk in enumerate(outside):
        placed = []
        for flags, mesh in chunk.parts:
            # Vistas da malha conjunta: recebem a luz calculada sem outra cópia.
            group = close_pages.get(int(mesh.vertices[0, 8]))
            if group:
                first, count = group
                flags |= (first << 16) | (count << 24)
            placed.append((flags, Mesh(everything.vertices[ends[part]:ends[part+1]], mesh.indices)))
            if part < shading and (flags & scenery.BACKED_GLASS or mesh.vertices[0,8] == leaf_layer):
                if start < index_ends[part]:
                    exterior_shadows.append(everything.indices[start:index_ends[part]])
                start = index_ends[part+1]
            part += 1
        outside[i] = chunk._replace(parts=placed)
    lit, leaves = {}, {}
    if homes is not None:
        # Vistas da malha conjunta, que recebe a luz: as famílias das casas saem delas.
        lit = {id(part): Mesh(everything.vertices[ends[i]:ends[i+1]], part.indices)
               for i, part in enumerate(meshes[:inside])}
        door = 0
        for key, own in structure_plans.items():
            leaves[key] = moving[door:door+len(own.doors)]
            door += len(own.doors)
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
    if start < index_ends[shading]:
        exterior_shadows.append(everything.indices[start:index_ends[shading]])
    if exterior_shadows:
        shadow_indices = np.concatenate((shadow_indices, *exterior_shadows))
    if had_unseen:
        corners = shadow_indices.reshape(-1, 3)
        shadow_indices = corners[corners[:, 0] != corners[:, 1]].ravel()  # O que não se desenha não faz sombra.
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
    indices = everything.vertices[:, 8].astype(np.intp)
    painted = None
    if relief and 'surface' in world:
        painted = np.flatnonzero(everything.vertices[yard:].view(np.uint8)[:, 47] == 240) + yard
    mark_detail(everything.vertices, family[indices])
    for first, last in glowing:
        everything.vertices[first:last].view(np.uint8)[:, 47] = vehicle_visual.LENS
    codes = np.zeros(len(layers), dtype=np.uint8)
    for index, (first, _) in close_pages.items():
        codes[index] = first + 1 if first < 255 else 0
    aux = everything.vertices.view(np.uint8)[:, 59]
    np.maximum(aux, codes[indices], out=aux)
    if painted is not None:
        marks = everything.vertices.view(np.uint8)
        marks[painted, 47] = 240
        marks[painted, 59] = 0
    del indices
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
    walls = np.flatnonzero(detail == FACADE_FAMILY)
    damp[walls] = facade_wear(vertices[walls], panes, structure_plans.values())
    windows = Mesh(np.empty((0, solid.vertices.shape[1]), dtype='<f4'), np.empty(0, dtype='<u4'))
    if len(panes) and homes is None:
        windows, = cached_meshes(cache, 'glazing', digest(panes, source(glazing, make_mesh, unit_vectors, join_meshes)),
                                 lambda: (join_meshes(list(glazing(panes))),), label='vidraças')
    if 'buildings' in concealed:
        windows = Mesh(windows.vertices, collapsed(windows.indices))
    if home is not None:
        if truck is None:
            truck_glass = [case_pickup.glazing(make_mesh)]
            if any(primary):
                truck_glass[0].vertices[:, :3] += primary
        if homes is None or drivable:
            windows = join_meshes([windows, *truck_glass])
        else:
            homes.glass[home].extend(truck_glass)
    # Parte residente do pacote: tudo, ou só a âncora quando as casas vão em setores.
    packed = (solid if homes is None or loaded is not None
              else join_meshes([lit[id(part)] for part in (anchor, *resident_vehicle)]))
    windows.indices += len(packed.vertices)
    vertex_count = len(packed.vertices) + len(windows.vertices)
    index_count = packed.indices.size + windows.indices.size
    grid, volumes = light_grid(plan)
    origin = volumes[0][:2]
    cell_mask = zone_cells(zone[1], grid, origin) if zone is not None else None
    if loaded is not None:
        field = None
        if vertex_mask is None or vertex_mask.any():
            progress('Calculando a luz', .2)
            # A refletância lê por camada de vértice: as que a casa não usa nunca são amostradas.
            unused = Layer(*(np.zeros((LAYER_SIZE, LAYER_SIZE, 4), dtype=np.uint8) for _ in range(2)))
            if vertex_mask is not None:
                cell_mask = np.zeros(tuple(grid[::-1]), dtype=bool)
            field = prepare_light(cache, library, f'{neighborhood.doc.path}#{house_key}', everything, yard, solved,
                                  shadow_indices, panes, directions, lamps+posts, len(posts), [layer or unused for layer in layers],
                                  grid, volumes, vertex_mask, cell_mask,
                                  lambda share: progress('Calculando a luz', .2+.7*share))
        chunks = homes.chunks(house_key, houses[house_key], lit=lit, leaves=leaves[house_key], flags=extra_flags,
                              pages=close_pages, changed=changed, old=previous)
        return houses, chunks, None if changed is not None else field
    # VG10 exige ao menos uma camada em streaming. Sem modelos nem páginas 2K,
    # a última textura procedural ocupa essa faixa, sem criar uma página vazia.
    resident = min(resident, len(layers) - 1)
    prefix = bytearray(HEADER.pack(MAGIC, vertex_count, index_count, packed.indices.size, len(layers), LAYER_SIZE,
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
                raise ValueError('tamanho da base VG10 incompatível; execute a preparação completa, sem --room')
            with mmap.mmap(base.fileno(), 0, access=mmap.ACCESS_READ) as data:
                validate_base(data, prefix, solid, windows, base_index, objects, layer_names, rooms, size)
        place = str(plan.building.id if neighborhood is None else neighborhood.doc.path)
        if preview is None:
            field = prepare_light(cache, library, place, everything, yard, solved, shadow_indices, panes, directions,
                                  lamps + posts, len(posts), layers, grid, volumes, vertex_mask, cell_mask,
                                  lambda share: progress('Calculando a luz', .2+.7*share))
        else:
            field = provisional_light(everything, yard, grid, plan.zones)
        if homes is not None:
            for key, row in houses.items():
                outside.extend(homes.chunks(key, row, lit=lit, leaves=leaves[key], flags=extra_flags, pages=close_pages))
        progress('Gravando a cena', .9)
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
            write_package(out, prefix, packed, windows, layers, layer_names, resident, field, cache, library)
            index = dict(objects=objects, bytes=size, sun=directions.tolist())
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
        index.update(stamps=[catalog.stamp(name) for name in layer_names], recipes=catalog.recipes)
        if drivable:
            # O veículo está na parte residente: outra malha pede a troca dela (vehicle_swap) ou o preparo completo.
            index['driven'] = vehicle_visual.shape(truck, primary)
        if baked := concealed - bar_cmd_space.TABLE_ONLY:
            index['concealed'] = sorted(baked)
        if absent:
            index['absent'] = [table, 4]  # Primeiro corpo e quantidade dos objetos interativos que não existem.
        if preview is not None:
            index['preview'] = dict(region=list(preview))
        if homes is not None:
            index.update(aliases=aliases, contents=contents, residential=residential)
            index, _ = house_index.assemble(neighborhood.doc, index, houses, home)
            import world_sources  # Local: só o preparo completo de um mundo com casas o usa.
            index['chunk_layers'] = world_sources.chunk_layers(outside, atlas.Atlas(index, materials, cache))
        if out.tell() != size:
            raise ValueError('tamanho inesperado ao gravar o pacote VG10')
        out.flush()
        out.seek(0)
        head = out.read(min(size, STRUCTURE_HEAD_BYTES))
        pkg_digest = structure_digest(size, head)
        structure_path = output.with_suffix('.estrutura')
        structure_file = stack.enter_context(staged(structure_path))
        structure_file.write(json.dumps(
            structure_data(structure_plans, layer_names, materials, size, pkg_digest) if homes is None else
            house_index.structure(houses, index['housing']['order'], size, pkg_digest),
            ensure_ascii=False, separators=(',', ':'), allow_nan=False,
        ).encode('utf-8'))
        report = dict(mode='room' if zone is not None else 'full', room=zone[0] if zone is not None else None,
                      output=str(output), index=str(index_path), report=str(report_path), bytes=size,
                      affected=affected, cache=cache.report(),
                      lighting='provisional' if preview is not None else
                               'cached' if cache.stats.get('lighting', {}).get('hits') else 'computed')
        index_file = stack.enter_context(staged(index_path))
        index_file.write(encode(index))
        report_file = stack.enter_context(staged(report_path))
        report_file.write(encode(report) + b'\n')
        files = [(out, output), (structure_file, structure_path), (index_file, index_path), (report_file, report_path)]
        high_path = output.with_suffix('.texhi')
        if high_pages:
            high_file = stack.enter_context(staged(high_path))
            write_high_pages(high_file,high_pages,size,pkg_digest,cache,library)
            files.insert(0,(high_file,high_path))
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
        if not high_pages:
            high_path.unlink(missing_ok=True)
    return report


def main():
    import oven
    oven.limit_workers()
    parser = argparse.ArgumentParser(description='Grava a residência em formato VG10.')
    parser.add_argument('library', type=Path, metavar='DAYLIGHT')
    parser.add_argument('output', type=Path, metavar='OUTPUT')
    parser.add_argument('--plan', type=Path, default=None)
    parser.add_argument('--room', metavar='AMBIENTE', help='recalcula e publica só a luz do ambiente indicado')
    args = parser.parse_args()
    try:
        scene = house.read_json(SCENE_DIR / 'scene.json')
        plan_path = args.plan or project.PLAN
        data = house.read_json(plan_path)
        plan = house.load(plan_path, scene=scene, data=data)
        output = args.output.resolve()
        BUILD_DIR.mkdir(parents=True, exist_ok=True)
        with (BUILD_DIR / ('.bake-' + digest(str(output)) + '.lock')).open('a') as lock:
            lock_file(lock)
            edited = data.get('studio', {})
            result = bake(scene, plan, args.library.resolve(), output, args.room, edited.get('removed', {}),
                          concealed=bar_cmd_space.concealed(edited))
        print(encode(result).decode('utf-8'))
    except (OSError, ValueError, KeyError, IndexError, AttributeError, struct.error, np.linalg.LinAlgError) as error:
        parser.exit(1, f'preparação da casa: {error}\n')


if __name__ == '__main__':
    main()
