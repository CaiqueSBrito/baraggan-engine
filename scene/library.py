"""Modelos estáticos da autoria: o GLB publicado não depende do export original."""
import base64
import binascii
from bisect import bisect_right
from functools import lru_cache
import hashlib
import io
import json
import os
from pathlib import Path
import struct
from urllib.parse import unquote, unquote_to_bytes, urlsplit

import numpy as np
from PIL import Image, ImageDraw

import bake
import project


_HEADER = struct.Struct('<4sII')
_CHUNK = struct.Struct('<I4s')
_JSON, _BIN = b'JSON', b'BIN\0'
_FORMATS = ('PNG', 'JPEG', 'WEBP')
_UNSIGNED = (5121, 5123, 5125)
_TEXTURE_SLOTS = ('baseColorTexture', 'metallicRoughnessTexture', 'normalTexture',
                  'occlusionTexture', 'emissiveTexture')
_CACHE = 'library-v1'
_MAX_TRIANGLES = 700


def _integer(value, field, minimum=0):
    if type(value) is not int or value < minimum:
        raise ValueError(f'{field}: inteiro inválido')
    return value


def _item(items, index, field):
    if _integer(index, field) >= len(items):
        raise ValueError(f'{field}: índice fora da faixa')
    return items[index]


def _inside(root, relative):
    relative = Path(relative)
    if relative.anchor or '..' in relative.parts:
        raise ValueError(f'caminho externo não permitido: {relative}')
    target = (root / relative).resolve()
    if not target.is_relative_to(root):
        raise ValueError(f'caminho externo não permitido: {relative}')
    return target


def _uri(root, value):
    if not isinstance(value, str) or not value or any(ord(c) < 32 for c in value):
        raise ValueError('URI glTF inválida')
    if value.startswith('data:'):
        header, comma, payload = value[5:].partition(',')
        if not comma:
            raise ValueError('data URI sem conteúdo')
        raw = unquote_to_bytes(payload)
        if header.lower().endswith(';base64'):
            try:
                raw = base64.b64decode(raw, validate=True)
            except binascii.Error as error:
                raise ValueError('data URI com base64 inválido') from error
        return raw
    uri = urlsplit(value)
    relative = unquote(uri.path, errors='strict')
    if (uri.scheme or uri.netloc or uri.query or uri.fragment or not relative or
            '\\' in relative or ':' in relative or any(ord(c) < 32 for c in relative)):
        raise ValueError(f'URI externa ou inválida: {value}')
    file = _inside(root, relative)
    if not file.is_file():
        raise ValueError(f'dependência glTF não é um arquivo local: {relative}')
    return file.read_bytes()


def _glb_chunks(raw):
    if len(raw) < _HEADER.size or _HEADER.unpack_from(raw) != (b'glTF', 2, len(raw)):
        raise ValueError('cabeçalho GLB 2 inválido')
    document, binary = None, None
    offset = _HEADER.size
    while offset < len(raw):
        if len(raw) - offset < _CHUNK.size:
            raise ValueError('cabeçalho de bloco GLB truncado')
        size, kind = _CHUNK.unpack_from(raw, offset)
        start = offset + _CHUNK.size
        if size % 4 or start + size > len(raw):
            raise ValueError('bloco GLB truncado ou desalinhado')
        if offset == _HEADER.size and kind == _JSON:
            document = json.loads(bytes(raw[start:start + size]))
        elif document is None or kind == _JSON:
            raise ValueError('o bloco JSON deve aparecer uma só vez, no início do GLB')
        elif kind == _BIN:
            if binary is not None:
                raise ValueError('bloco BIN duplicado')
            binary = raw[start:start + size]
        offset = start + size
    return document, binary


def _check_uris(value):
    if isinstance(value, dict):
        for key, child in value.items():
            if key == 'uri':
                raise ValueError('URI fora de buffers/imagens não suportada')
            if key != 'extras':
                _check_uris(child)
    elif isinstance(value, list):
        for child in value:
            _check_uris(child)


def _mime(data):
    head = bytes(data[:12])
    if head.startswith(b'\x89PNG\r\n\x1a\n'):
        return 'image/png'
    if head.startswith(b'\xff\xd8\xff'):
        return 'image/jpeg'
    if head[:4] == b'RIFF' and head[8:12] == b'WEBP':
        return 'image/webp'
    raise ValueError('imagem glTF inválida ou fora dos formatos PNG, JPEG e WebP')


def _pack(source):
    raw = source.read_bytes()
    root = source.resolve().parent
    if source.suffix.lower() == '.glb':
        document, binary = _glb_chunks(memoryview(raw))
    else:
        document, binary = json.loads(raw), None
    asset = document['asset']
    if asset['version'] != '2.0' or asset.get('minVersion', '2.0') != '2.0':
        raise ValueError('exporte como glTF 2.0')
    if document.get('extensionsRequired'):
        raise ValueError(f'extensões glTF obrigatórias não suportadas: {document["extensionsRequired"]}')

    payload, bases, buffers, size = [], [], [], 0

    def append(data):
        nonlocal size
        pad = -size % 4
        if pad:
            payload.append(bytes(pad))
            size += pad
        start = size
        payload.append(data)
        size += len(data)
        return start

    for index, spec in enumerate(document['buffers']):
        count = _integer(spec['byteLength'], 'buffer.byteLength', 1)
        if 'uri' in spec:
            data = _uri(root, spec.pop('uri'))
            if len(data) != count:
                raise ValueError('tamanho do buffer difere de byteLength')
        elif index == 0 and binary is not None and 0 <= len(binary) - count <= 3:
            data = binary[:count]
        else:
            raise ValueError('buffer glTF ausente ou tamanho BIN inválido')
        bases.append(append(data))
        buffers.append(data)
    if not buffers:
        raise ValueError('modelo sem buffers')

    views = document['bufferViews']
    for view in views:
        index = view['buffer']
        data = _item(buffers, index, 'bufferView.buffer')
        start = _integer(view.get('byteOffset', 0), 'bufferView.byteOffset')
        count = _integer(view['byteLength'], 'bufferView.byteLength', 1)
        if start + count > len(data):
            raise ValueError('bufferView fora do buffer declarado')
        view.update(buffer=0, byteOffset=bases[index] + start)

    embedded = binary is not None and len(buffers) == 1 and isinstance(buffers[0], memoryview)
    for image in document.get('images', ()):
        if 'uri' in image:
            if 'bufferView' in image:
                raise ValueError('imagem declara URI e bufferView ao mesmo tempo')
            data = _uri(root, image.pop('uri'))
            image['bufferView'] = len(views)
            views.append(dict(buffer=0, byteOffset=append(data), byteLength=len(data)))
            embedded = False
        else:
            view = _item(views, image['bufferView'], 'image.bufferView')
            # Neste ponto as vistas originais já foram deslocadas para o BIN final.
            start = view['byteOffset']
            index = bisect_right(bases, start) - 1
            relative = start - bases[index]
            data = memoryview(buffers[index])[relative:relative + view['byteLength']]
        mime = _mime(data)
        if image.get('mimeType', mime) != mime:
            raise ValueError('MIME da imagem não corresponde ao conteúdo')
        if 'mimeType' not in image:
            embedded = False
        image['mimeType'] = mime
    _check_uris(document)
    if embedded:
        # A cópia byte a byte mantém a identidade de um GLB já autocontido.
        return (raw,)

    document['buffers'] = [dict(byteLength=size)]
    packed = bake.encode(document)
    packed += b' ' * (-len(packed) % 4)
    padding = bytes(-size % 4)
    total = _HEADER.size + 2 * _CHUNK.size + len(packed) + size + len(padding)
    if total > 0xffffffff:
        raise ValueError('GLB excede o limite de 4 GiB do formato')
    return (_HEADER.pack(b'glTF', 2, total), _CHUNK.pack(len(packed), _JSON), packed,
            _CHUNK.pack(size + len(padding), _BIN), *payload, padding)


def _primitives(glb):
    data = glb.data
    scene = _item(data['scenes'], data.get('scene', 0), 'scene')
    pending = [(index, np.eye(4)) for index in reversed(scene.get('nodes', ()))]
    seen = set()
    while pending:
        index, parent = pending.pop()
        node = _item(data['nodes'], index, 'node')
        if index in seen:
            raise ValueError('hierarquia glTF com ciclo ou nó compartilhado na cena')
        seen.add(index)
        if 'matrix' in node:
            if any(field in node for field in ('translation', 'rotation', 'scale')):
                raise ValueError('nó glTF mistura matriz com translação/rotação/escala')
        else:
            for field, width in (('translation', 3), ('rotation', 4), ('scale', 3)):
                if field in node:
                    values = np.asarray(node[field], dtype=float)
                    if values.shape != (width,) or not np.isfinite(values).all():
                        raise ValueError(f'transformação de nó inválida: {field}')
                    if field == 'rotation' and not np.isclose(np.linalg.norm(values), 1, atol=1e-4):
                        raise ValueError('rotação glTF deve ser um quatérnio unitário (XYZW)')
        local = bake.node_transform(node)
        world = parent @ local
        if not np.array_equal(local[3], (0, 0, 0, 1)) or not np.isfinite(world).all():
            raise ValueError('transformação glTF não afim ou não finita')
        if 'mesh' in node:
            sign, log_det = np.linalg.slogdet(world[:3, :3])
            if not sign or not np.isfinite(log_det):
                raise ValueError('transformação singular em nó com malha')
            mesh = _item(data['meshes'], node['mesh'], 'node.mesh')
            for primitive in mesh['primitives']:
                yield primitive, world, sign
        pending.extend((child, world) for child in reversed(node.get('children', ())))


def _accessor(glb, index, element, components, *, count=None):
    data = glb.data
    spec = _item(data['accessors'], index, 'accessor')
    kind = spec['componentType']
    length = _integer(spec['count'], 'accessor.count', 1)
    normalized = kind != 5126 and element != 'SCALAR'
    if (spec['type'] != element or kind not in components or
            spec.get('normalized', False) is not normalized or count not in (None, length)):
        raise ValueError(f'accessor {index} incompatível com {element}')

    def view(entry):
        return _item(data['bufferViews'], entry['bufferView'], 'accessor.bufferView')

    if 'bufferView' in spec:
        layout = view(spec)
        offset = _integer(spec.get('byteOffset', 0), 'accessor.byteOffset')
        width = np.dtype(bake.COMPONENT_TYPES[kind]).itemsize
        packed = bake.ELEMENT_WIDTHS[element] * width
        stride = layout.get('byteStride', packed)
        if ('byteStride' in layout and
                (_integer(stride, 'bufferView.byteStride', 4) > 252 or stride % 4 or stride < packed)):
            raise ValueError(f'accessor {index} tem passo inválido')
        if offset % width or (layout.get('byteOffset', 0) + offset) % width:
            raise ValueError(f'accessor {index} está desalinhado')
    if 'sparse' in spec:
        sparse = spec['sparse']
        n = _integer(sparse['count'], 'sparse.count', 1)
        indices, values = sparse['indices'], sparse['values']
        if n > length or indices['componentType'] not in _UNSIGNED:
            raise ValueError('accessor esparso inválido')
        for entry in (indices, values):
            if 'byteStride' in view(entry):
                raise ValueError('accessor esparso não pode usar byteStride')
            _integer(entry.get('byteOffset', 0), 'sparse.byteOffset')
        dtype = np.dtype(bake.COMPONENT_TYPES[indices['componentType']])
        rows = glb.read_elements(indices['bufferView'], indices.get('byteOffset', 0), n,
                                 1, dtype, dtype.itemsize)[:, 0]
        if rows[-1] >= length or np.any(rows[1:] <= rows[:-1]):
            raise ValueError('índices esparsos fora da faixa ou não crescentes')
    values = glb.accessor(index)
    if not np.isfinite(values).all():
        raise ValueError(f'accessor {index} contém coordenadas não finitas')
    return values


def _geometry(glb, primitive, world, *, validate=False):
    attributes = primitive['attributes']
    if validate:
        points = _accessor(glb, attributes['POSITION'], 'VEC3', (5126,))
    else:
        points = glb.accessor(attributes['POSITION'])
    index = primitive.get('indices')
    if index is None:
        indices = np.arange(len(points), dtype=np.uint32)
    elif validate:
        indices = _accessor(glb, index, 'SCALAR', _UNSIGNED)[:, 0]
    else:
        indices = glb.accessor(index)[:, 0]
    mode = primitive.get('mode', 4)
    if validate and (len(indices) < 3 or (mode == 4 and len(indices) % 3) or
                     indices.max() >= len(points)):
        raise ValueError('primitiva triangular com contagem ou índices inválidos')
    faces = bake.triangle_indices(indices, mode)
    return points @ world[:3, :3].T + world[:3, 3], faces


def _range(value, field, minimum=0., maximum=1.):
    if type(value) not in (int, float) or not minimum <= value <= maximum or not np.isfinite(value):
        raise ValueError(f'material {field}: valor inválido')


def _material_uv(data, material):
    pbr = material.get('pbrMetallicRoughness', {})
    colors = ((pbr.get('baseColorFactor', (1, 1, 1, 1)), 4, 'baseColorFactor'),
              (material.get('emissiveFactor', (0, 0, 0)), 3, 'emissiveFactor'))
    for values, width, field in colors:
        if len(values) != width:
            raise ValueError(f'material {field}: esperado vetor de tamanho {width}')
        for value in values:
            _range(value, field)
    for field in ('metallicFactor', 'roughnessFactor'):
        _range(pbr.get(field, 1.), field)
    _range(material.get('alphaCutoff', .5), 'alphaCutoff', 0., np.inf)
    if material.get('alphaMode', 'OPAQUE') not in ('OPAQUE', 'MASK', 'BLEND'):
        raise ValueError('material alphaMode inválido')

    used = set()
    for slot in _TEXTURE_SLOTS:
        fields = pbr if slot in _TEXTURE_SLOTS[:2] else material
        if slot not in fields:
            continue
        entry = fields[slot]
        tex = _item(data.get('textures', ()), entry['index'], slot)
        _item(data.get('images', ()), tex['source'], f'{slot}.source')
        if 'sampler' in tex:
            _item(data.get('samplers', ()), tex['sampler'], f'{slot}.sampler')
        if slot == 'normalTexture':
            _range(entry.get('scale', 1.), 'normalTexture.scale', -np.inf, np.inf)
        if slot == 'occlusionTexture':
            _range(entry.get('strength', 1.), 'occlusionTexture.strength')
        uv = _integer(entry.get('texCoord', 0), f'{slot}.texCoord')
        used.add(uv)
    if len(used) > 1:
        raise ValueError('o bake exige um único conjunto UV por material')
    return next(iter(used), None)


def _inspect(glb):
    data = glb.data
    for image in data.get('images', ()):
        try:
            with Image.open(io.BytesIO(glb.buffer_view(image['bufferView'])), formats=_FORMATS) as pixels:
                pixels.load()
        except OSError as error:
            raise ValueError(f'imagem glTF corrompida: {error}') from error
    materials = data.get('materials', ())
    uv_sets = [_material_uv(data, material) for material in materials]
    warnings = []
    if data.get('extensionsUsed'):
        warnings.append('Extensões opcionais: o bake usa somente a representação glTF básica.')
    if data.get('skins') or data.get('animations'):
        warnings.append('O bake usa a malha estática, sem skin ou animação.')
    if any(m.get('alphaMode', 'OPAQUE') == 'MASK' for m in materials):
        warnings.append('O bake não aplica recorte de transparência MASK dos materiais importados.')
    low, high = np.full(3, np.inf), np.full(3, -np.inf)
    count = 0
    area = False
    vertex_effects = False
    for primitive, world, _ in _primitives(glb):
        points, faces = _geometry(glb, primitive, world, validate=True)
        if not np.isfinite(points).all() or np.abs(points).max() > np.finfo(np.float32).max:
            raise ValueError('geometria fora da faixa XYZ do bake')
        attributes = primitive['attributes']
        vertex_effects |= 'COLOR_0' in attributes or bool(primitive.get('targets'))
        if 'NORMAL' in attributes:
            _accessor(glb, attributes['NORMAL'], 'VEC3', (5126,), count=len(points))
        material = primitive.get('material')
        uv = None if material is None else _item(uv_sets, material, 'primitive.material')
        uv_name = f'TEXCOORD_{0 if uv is None else uv}'
        if uv_name in attributes:
            _accessor(glb, attributes[uv_name], 'VEC2', (5126, 5121, 5123), count=len(points))
        elif uv is not None:
            raise ValueError(f'material usa {uv_name}, ausente na malha')
        if not area:
            a, b, c = points[faces].transpose(1, 0, 2)
            area = bool(np.any(np.cross(b - a, c - a)))
        low = np.minimum(low, points.min(axis=0))
        high = np.maximum(high, points.max(axis=0))
        count += len(faces)
    if not area:
        raise ValueError('cena glTF sem triângulos com área')
    if vertex_effects:
        warnings.append('O bake não aplica cores de vértice nem alvos de deformação.')
    return dict(units='m', up='Y', bounds=[low.tolist(), high.tolist()], triangles=count, warnings=warnings)


def _sha256(path):
    digest = hashlib.sha256()
    with path.open('rb') as file:
        while chunk := file.read(1 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def import_model(path: Path, source: Path, category: str) -> dict:
    """Converte e valida o export; o chamador publica a metadata sob o ID desejado."""
    source = source.absolute()
    if source.suffix.lower() not in ('.glb', '.gltf'):
        raise ValueError(f'{source}: a origem precisa ser um arquivo .glb ou .gltf')
    if not isinstance(category, str) or not category.strip():
        raise ValueError('informe a categoria do modelo')
    try:
        if not source.is_file():
            raise OSError('arquivo de origem ausente ou não regular')
        root = path.resolve().parent
        destination = _inside(root, 'imports')
        chunks = _pack(source)
        key = hashlib.sha256()
        for chunk in chunks:
            key.update(chunk)
        digest = key.hexdigest()
        cache = destination / f'{digest}.glb'
        destination.mkdir(exist_ok=True)
        with bake.staged(cache) as file:
            for chunk in chunks:
                file.write(chunk)
            file.flush()
            inspection = _inspect(bake.Glb(Path(file.name)))
            if cache.is_symlink() or not cache.is_file() or _sha256(cache) != digest:
                bake.replace(file, cache)
    except OSError as error:
        raise ValueError(f'{source}: não foi possível acessar a origem, uma dependência glTF ou o cache: {error}') from error
    except (KeyError, IndexError, TypeError, AttributeError, OverflowError, RuntimeError,
            ValueError, struct.error, np.linalg.LinAlgError, Image.DecompressionBombError) as error:
        raise ValueError(f'{source.name}: GLB/glTF inválido: {error}') from error
    return dict(file=cache.relative_to(root).as_posix(), source=str(source), category=category.strip(),
                name=source.stem, digest=digest, **inspection)


def _surface_color(glb, index, images):
    material = {} if index is None else glb.data['materials'][index]
    pbr = material.get('pbrMetallicRoughness', {})
    color = np.array(pbr.get('baseColorFactor', (1., 1., 1., 1.))[:3])
    if texture := pbr.get('baseColorTexture'):
        view = glb.image_view(texture)
        if view not in images:
            image = glb.image(texture)
            image.thumbnail((32, 32), Image.Resampling.BOX)
            pixels = np.asarray(image, dtype=np.float32) / 255
            images[view] = bake.srgb_to_linear(pixels).mean(axis=(0, 1))
        color = color * images[view]
    return color


def _imgui(rgb):
    r, g, b = (int(channel) for channel in rgb)
    return r | (g << 8) | (b << 16) | 0xff000000


def _tiles(image):
    # O retrato denso usa uma máscara colorida real, não uma amostra de faces com buracos.
    for size in (52, 44, 36, 28, 22, 18):
        pixels = np.asarray(image.resize((size, size), Image.Resampling.NEAREST))
        rectangles, active = [], {}
        for y, row in enumerate(pixels):
            changes = np.flatnonzero(np.any(row[1:] != row[:-1], axis=1)) + 1
            bounds = (0, *changes, size)
            current = {}
            for a, b in zip(bounds, bounds[1:]):
                if row[a, 3]:
                    key = (a, b, _imgui(row[a, :3]))
                    current[key] = active.pop(key, y)
            rectangles.extend((key, start, y) for key, start in active.items())
            active = current
        rectangles.extend((key, start, size) for key, start in active.items())
        if len(rectangles) * 2 <= _MAX_TRIANGLES:
            triangles = []
            for (a, b, rgba), start, end in rectangles:
                x, right, y, bottom = a / size, b / size, start / size, end / size
                triangles.extend(([x, y, right, y, right, bottom, rgba],
                                  [x, y, right, bottom, x, bottom, rgba]))
            return triangles


def _project(glb, direction):
    view = np.asarray(direction, dtype=float)
    view = view / np.linalg.norm(view)
    right = np.cross((0., 1., 0.), view)
    right /= np.linalg.norm(right)
    basis = np.stack((right, -np.cross(view, right), view), axis=1)
    light = np.array((-.35, -.78, .53))
    images, colors, blocks, palettes = {}, {}, [], []
    for primitive, world, sign in _primitives(glb):
        points, faces = _geometry(glb, primitive, world)
        vertices = (points @ basis)[faces]
        a, b, c = vertices.transpose(1, 0, 2)
        normals = np.cross(b - a, c - a) * -sign
        # Superfícies de ambos os lados continuam visíveis (por exemplo, tecido plano).
        length = np.linalg.norm(normals, axis=1)
        visible = np.abs(normals[:, 2]) > length * 1e-8
        if not visible.any():
            continue
        normals = normals[visible]
        normals *= np.where(normals[:, 2:] < 0, -1., 1.)
        lighting = np.maximum(normals @ light / length[visible], 0.)
        lighting = .42 + .58 * np.rint(lighting * 8) / 8
        material = primitive.get('material')
        if material not in colors:
            colors[material] = _surface_color(glb, material, images)
        color = bake.linear_to_srgb(np.clip(colors[material] * lighting[:, None], 0., 1.))
        palettes.append(np.rint(color * 255).astype(np.uint8))
        blocks.append(vertices[visible])
    if not blocks:
        return None
    vertices = np.concatenate(blocks)
    palette = np.concatenate(palettes)
    xy = vertices[:, :, :2]
    low, high = xy.min(axis=(0, 1)), xy.max(axis=(0, 1))
    xy -= (low + high) * .5
    xy *= .9 / np.max(high - low)
    xy += .5
    order = np.argsort(vertices[:, :, 2].mean(axis=1), kind='stable')
    if len(order) <= _MAX_TRIANGLES:
        return [[*xy[i].ravel().tolist(), _imgui(palette[i])] for i in order]
    image = Image.new('RGBA', (52, 52))
    draw = ImageDraw.Draw(image)
    corners = np.rint(xy * (image.width - 1)).astype(np.int32)
    for i in order:
        draw.polygon(corners[i].ravel().tolist(), fill=(*map(int, palette[i]), 255))
    return _tiles(image)


def _thumbnail(file):
    glb = bake.Glb(file)
    # O segundo ângulo evita perder superfícies planas alinhadas à primeira vista.
    for direction in ((.62, .48, .62), (.76, .46, -.45), (-.27, .91, .31)):
        thumbnail = _project(glb, direction)
        if thumbnail:
            return thumbnail
    raise ValueError(f'{file.name}: modelo sem superfícies para a miniatura')


def _signature(path):
    # No Windows, stat e fstat podem reportar tempos de criação diferentes.
    # Compare o mesmo tipo de metadado usado pelo descritor de bake.Glb.
    if os.name == 'nt':
        with path.open('rb') as file:
            stat = os.fstat(file.fileno())
    else:
        stat = path.stat()
    return stat.st_dev, stat.st_ino, stat.st_size, stat.st_mtime_ns, stat.st_ctime_ns


def _read_cache(path):
    try:
        return json.loads(path.read_bytes())
    except (OSError, ValueError):
        return None


def _write_cache(path, value):
    path.parent.mkdir(exist_ok=True, parents=True)
    with bake.staged(path) as file:
        file.write(bake.encode(value))
        bake.replace(file, path)


@lru_cache(maxsize=128)
def _preview(directory, file, signature):
    index = directory / f'file-{bake.digest(str(file))}.json'
    previous = _read_cache(index)
    stamp = list(signature)
    digest = previous.get('digest') if isinstance(previous, dict) and previous.get('stat') == stamp else None
    if not isinstance(digest, str) or len(digest) != 64 or any(c not in '0123456789abcdef' for c in digest):
        digest = _sha256(file)
    location = directory / f'{digest}.json'
    thumbnail = _read_cache(location)
    if not isinstance(thumbnail, list) or not thumbnail or len(thumbnail) > _MAX_TRIANGLES:
        thumbnail = _thumbnail(file)
        if _signature(file) != signature:
            raise ValueError(f'{file.name}: arquivo mudou durante a leitura da miniatura')
        _write_cache(location, thumbnail)
    entry = dict(stat=stamp, digest=digest)
    if previous != entry:
        if _signature(file) != signature:
            raise ValueError(f'{file.name}: arquivo mudou durante a leitura do catálogo')
        _write_cache(index, entry)
    return digest, thumbnail


def title(imports, resource):
    """Nome que o usuário lê para um modelo: o do import ou, sem ele, o do arquivo."""
    metadata = imports.get(resource)
    if metadata is None:
        return Path(resource).stem
    return metadata.get('name') or Path(metadata.get('source') or metadata['file']).stem


def choices(imports, models):
    """(recurso, nome) dos modelos do projeto e dos importados, em ordem de nome."""
    rows = [(resource, title(imports, resource)) for resource in {*models, *imports}]
    return sorted(rows, key=lambda row: (row[1].casefold(), row[0]))


def thumbnail(resource):
    """Miniatura de um modelo da pasta do projeto, do mesmo cache do catálogo."""
    file = _inside(project.MODELS.resolve(), resource)
    return _preview(bake.BUILD_DIR / _CACHE, file, _signature(file))[1]


def catalog(path, d, entities) -> dict:
    """Reúne recursos originais distintos e os imports, sem confundir modelo e instância."""
    records, originals = {}, {}
    asset_dir, root = project.MODELS.resolve(), path.resolve().parent
    directory = bake.BUILD_DIR / _CACHE
    imports = d.get('imports', {})

    def add(identifier, file, category, name):
        digest, thumbnail = _preview(directory, file, _signature(file))
        records[identifier] = dict(file=str(file), category=category, name=name, digest=digest,
                                   duplicate=originals.setdefault(digest, identifier), thumbnail=thumbnail)
        if records[identifier]['duplicate'] == identifier:
            records[identifier]['duplicate'] = ''

    resources = set()
    for entity in entities.values():
        if isinstance(entity, dict):
            kind = entity.get('kind')
            resource = entity.get('resource', entity.get('components', {}).get('resource'))
        else:
            kind, resource = entity.kind, entity.components.get('resource')
        if kind == 'asset' and isinstance(resource, str) and resource and resource not in imports:
            if not Path(resource).is_absolute():
                resources.add(resource)
    for resource in sorted(resources):
        relative = Path(resource)
        add(resource, _inside(asset_dir, relative), relative.parent.name or 'Modelos', title(imports, resource))
    for identifier, metadata in imports.items():
        add(identifier, _inside(root, metadata['file']), metadata['category'], title(imports, identifier))
    return records
