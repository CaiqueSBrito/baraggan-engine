"""Leitura do modelo de uma espécie: nomes de malhas, ossos e clipes, e a malha pronta para o editor."""
from dataclasses import dataclass
from functools import lru_cache
import io
import os
from pathlib import Path
import struct

import numpy as np
from PIL import Image

import actors
import bake

MAX_TRIANGLES = 24000
MAX_FRAMES = 48
RATE = 24
KEPT_FILES = 4
VERTEX = np.dtype([('position', '<f4', 3), ('normal', '<f4', 3), ('color', 'u1', 4)])
Z_UP = np.array(((1., 0, 0, 0), (0, 0, 1., 0), (0, -1., 0, 0), (0, 0, 0, 1.)))
CHANNELS = ('translation', 'rotation', 'scale')
UNREADABLE = (OSError, ValueError, KeyError, IndexError, TypeError, AttributeError, struct.error)


@dataclass
class Piece:
    """Um nó de malha: vértices no espaço da malha e os nós que os movem."""
    name: str
    mesh: actors.Mesh
    color: np.ndarray
    movers: list   # nó que move cada junta; malha sem pele tem um só, o próprio nó
    binds: np.ndarray
    bones: list    # osso citado por cada junta e os ossos acima dele, do pai à raiz


@dataclass
class Model:
    nodes: list
    tree: dict
    pieces: list
    bones: list


def _stamped(read):
    """Guarda a leitura de poucos arquivos; o arquivo trocado no disco é relido."""
    cached = lru_cache(maxsize=4)(lambda path, _stamp: read(path))

    def get(path):
        info = os.stat(path)
        return cached(Path(path), (info.st_ino, info.st_size, info.st_mtime_ns))
    return get


@_stamped
def source(path):
    return actors.SourceGlb(path)


def _name(item):
    return item.get('name', '')


def mesh_names(path):
    return list(dict.fromkeys(_name(node) for node in source(path).data.get('nodes', ())
                              if 'mesh' in node and _name(node)))


def bone_names(path):
    data = source(path).data
    return list(dict.fromkeys(_name(data['nodes'][joint]) for skin in data.get('skins', ())
                              for joint in skin['joints'] if _name(data['nodes'][joint])))


@_stamped
def clips(path):
    """Clipes com nome, na ordem do arquivo: (nome, início, fim)."""
    glb = source(path)
    result = []
    for animation in glb.data.get('animations', ()):
        times = [glb.accessor(sampler['input']) for sampler in animation['samplers']]
        if _name(animation) and times:
            result.append((_name(animation), float(min(t.min() for t in times)), float(max(t.max() for t in times))))
    return result


def _texture(glb, info):
    """Textura base reduzida, em sRGB; None quando a imagem não está dentro do GLB."""
    index = glb.data['textures'][info['index']].get('source')
    image = {} if index is None else glb.data['images'][index]
    if 'bufferView' not in image:
        return None
    with Image.open(io.BytesIO(glb.buffer_view(image['bufferView']))) as picture:
        picture = picture.convert('RGB')
        # Uma amostra por vértice pega ruído na imagem inteira.
        picture.thumbnail((256, 256), Image.Resampling.BOX)
        return np.asarray(picture, dtype=np.float32) / 255


def _colors(glb, primitive, count):
    """Cor linear por vértice: fator do material, textura base e COLOR_0."""
    attributes = primitive['attributes']
    material = glb.data['materials'][primitive['material']] if 'material' in primitive else {}
    pbr = material.get('pbrMetallicRoughness', {})
    color = np.tile(np.asarray(pbr.get('baseColorFactor', (1, 1, 1, 1))[:3], dtype=np.float32), (count, 1))
    info = pbr.get('baseColorTexture')
    uv = info and attributes.get(f'TEXCOORD_{info.get("texCoord", 0)}')
    if uv is not None:
        image = _texture(glb, info)
        if image is not None:
            size = np.array((image.shape[1], image.shape[0]))
            x, y = np.minimum((glb.accessor(uv) % 1 * size).astype(int), size - 1).T
            color *= bake.srgb_to_linear(image[y, x])
    if 'COLOR_0' in attributes:
        color *= glb.accessor(attributes['COLOR_0'])[:, :3]
    return color


def _lineage(nodes, tree, joints, bone):
    """Nome do osso e dos ossos acima dele, do pai à raiz; quem marca um osso leva os filhos."""
    names = []
    while bone != -1:
        if bone in joints:
            names.append(_name(nodes[bone]))
        bone = tree[bone][0]
    return names[0] if names else '', [name for name in names[1:] if name]


def _primitive(glb, primitive, joints):
    attributes = primitive['attributes']
    faces = actors.primitive_faces(glb, primitive)
    positions = glb.accessor(attributes['POSITION'])
    vertices = np.zeros(len(positions), dtype=actors.VERTEX)
    vertices['position'] = positions
    if 'NORMAL' in attributes:
        vertices['normal'] = glb.accessor(attributes['NORMAL'])
    if joints:
        sets = range(sum(key.startswith('JOINTS_') for key in attributes))
        vertices['joint'], vertices['weight'] = actors.quantize_weights_batch(
            np.hstack([glb.accessor(attributes[f'JOINTS_{i}']) for i in sets]),
            np.hstack([glb.accessor(attributes[f'WEIGHTS_{i}']) for i in sets]), joints)
    else:
        vertices['weight'][:, 0] = 255
    # A cor viaja num canal de deformação sem uso aqui: a redução já faz a média dele por grupo.
    morph = actors.still(len(positions))
    morph[:, 0, 1] = _colors(glb, primitive, len(positions))
    return actors.Mesh(vertices, faces, morph)


def _reduce(mesh, limit, joints):
    """Reduz a malha até `limit` triângulos, com o grão ajustado à área da própria malha."""
    if len(mesh.faces) <= limit:
        return mesh
    vertices = mesh.vertices.copy()
    extent = float(np.ptp(vertices['position'], axis=0).max())
    vertices['position'] /= extent
    vertices['normal'] = 0  # Solda pela posição: costura de UV e aresta viva não separam a superfície.
    mesh = actors.weld_exact(actors.Mesh(vertices, mesh.faces, mesh.morph))
    if len(mesh.faces) > limit:
        area = np.linalg.norm(actors.face_vectors(mesh.vertices['position'][mesh.faces]), axis=1).sum() / 2
        grain = (1.5 * area / limit) ** .5
        mesh = actors.reduce_opaque_to_target(mesh, limit // 2, joints, [grain * k for k in (1, 1.5, 2.2, 4, 8)])
    vectors = actors.face_vectors(mesh.vertices['position'][mesh.faces])
    if len(mesh.faces) > limit:
        # Peças soltas, como pelos e folhas, não se fundem: ficam os triângulos maiores.
        kept = np.sort(np.argpartition(-np.linalg.norm(vectors, axis=1), limit)[:limit])
        mesh = actors.compact(mesh, mesh.faces[kept])
        vectors = vectors[kept]
    normals = np.zeros((len(mesh.vertices), 3))
    for corner in mesh.faces.T:
        np.add.at(normals, corner, vectors)
    mesh.vertices['normal'] = bake.unit_vectors(normals)
    mesh.vertices['position'] *= extent
    return mesh


@_stamped
def model(path):
    """Malhas do GLB com a cor resolvida e dentro do limite de triângulos."""
    glb = source(path)
    nodes = glb.data['nodes']
    tree = actors.hierarchy(glb)
    skins = glb.data.get('skins', ())
    joints = {joint for skin in skins for joint in skin['joints']}
    pieces = []
    for index in tree:
        node = nodes[index]
        primitives = [p for p in glb.data['meshes'][node['mesh']]['primitives']
                      if p.get('mode', 4) in (4, 5, 6)] if 'mesh' in node else ()
        if not primitives:
            continue
        if 'skin' in node:
            skin = skins[node['skin']]
            movers = skin['joints']
            if len(movers) > 255:
                raise ValueError(f'{glb.filename}: esqueleto com mais de 255 ossos')
            binds = (glb.inverse_binds(skin) if 'inverseBindMatrices' in skin
                     else np.tile(np.eye(4), (len(movers), 1, 1)))
        else:
            movers, binds = [index], np.eye(4)[None]  # Peça rígida presa a um osso pertence a ele.
        bones = [_lineage(nodes, tree, joints, mover) for mover in movers]
        mesh = actors.join_meshes([_primitive(glb, p, len(movers) if 'skin' in node else 0) for p in primitives])
        if np.linalg.det((tree[movers[0]][1] @ binds[0])[:3, :3]) < 0:
            mesh.faces = mesh.faces[:, ::-1]  # Reflexão troca a frente do triângulo.
        pieces.append(Piece(_name(node), mesh, None, movers, binds, bones))
    if not pieces:
        raise ValueError(f'{glb.filename}: o modelo não tem malha')

    # As malhas pequenas ficam inteiras; as grandes dividem o que sobra.
    left = actors.CREATURE_NEAR_TRIANGLES if joints else MAX_TRIANGLES
    for rank, piece in enumerate(sorted(pieces, key=lambda p: len(p.mesh.faces))):
        joints = len(piece.movers) if len(piece.movers) > 1 else 0
        piece.mesh = _reduce(piece.mesh, left // (len(pieces) - rank), joints)
        left -= len(piece.mesh.faces)
        color = bake.unorm8(bake.linear_to_srgb(piece.mesh.morph[:, 0, 1]))
        piece.color = np.column_stack((color, np.full(len(color), 255, dtype=np.uint8)))
    return Model(nodes, tree, pieces, bone_names(path))


def _sample(times, keys, values, rotation, step):
    low = np.clip(np.searchsorted(keys, times, side='right') - 1, 0, len(keys) - 1)
    high = np.minimum(low + 1, len(keys) - 1)
    a, b = values[low], values[high]
    if step:
        return a
    span = keys[high] - keys[low]
    at = np.clip(np.divide(times - keys[low], span, out=np.zeros(len(times)), where=span > 0), 0, 1)[:, None]
    if not rotation:
        return a + (b - a) * at
    dot = np.einsum('ij,ij->i', a, b)[:, None]
    b, dot = np.where(dot < 0, -b, b), np.minimum(abs(dot), 1)
    angle = np.arccos(dot)
    sine = np.sin(angle)
    far = sine > 1e-4
    near_a = np.divide(np.sin((1 - at) * angle), sine, out=1 - at, where=far)
    near_b = np.divide(np.sin(at * angle), sine, out=at.copy(), where=far)
    return a * near_a + b * near_b


def _worlds(loaded, tracks, frames):
    """Matriz de mundo de cada nó da cena em cada quadro."""
    worlds, moved = {}, set()
    for index, (parent, rest) in loaded.tree.items():
        track = tracks.get(index)
        if not track and parent not in moved:
            worlds[index] = rest[None]
            continue
        moved.add(index)
        if track:
            node = loaded.nodes[index]
            fixed = [np.asarray(node.get(channel, default), dtype=np.float64)
                     for channel, default in zip(CHANNELS, ((0, 0, 0), (0, 0, 0, 1), (1, 1, 1)))]
            local = np.stack([bake.transform(*(track[channel][frame] if channel in track else value
                                              for channel, value in zip(CHANNELS, fixed)))
                              for frame in range(frames)])
        else:
            local = bake.node_transform(loaded.nodes[index])
        worlds[index] = local if parent == -1 else worlds[parent] @ local
    return worlds


def _tracks(loaded, path, own, name):
    """Amostras do clipe por nó do modelo. Entre arquivos diferentes, os nós casam pelo nome."""
    glb = source(path)
    row = next((row for row in clips(path) if row[0] == name), None)
    if row is None:
        raise ValueError(f'O clipe "{name}" não existe no arquivo de animações.')
    animation = next(a for a in glb.data['animations'] if _name(a) == name)
    start, stop = row[1:]
    frames = min(MAX_FRAMES, max(2, round((stop - start) * RATE) + 1)) if stop > start else 1
    times = np.linspace(start, stop, frames)
    named = {_name(loaded.nodes[index]): index for index in reversed(loaded.tree)}
    tracks = {}
    for channel in animation['channels']:
        target, kind = channel['target'].get('node'), channel['target']['path']
        if target is None or kind not in CHANNELS:
            continue
        index = target if own else named.get(_name(glb.data['nodes'][target]))
        if index not in loaded.tree:
            continue
        sampler = animation['samplers'][channel['sampler']]
        method = sampler.get('interpolation', 'LINEAR')
        if method not in ('LINEAR', 'STEP'):
            raise ValueError(f'O clipe "{name}" usa interpolação {method}. Exporte com LINEAR ou STEP.')
        tracks.setdefault(index, {})[kind] = _sample(
            times, glb.accessor(sampler['input'])[:, 0], glb.accessor(sampler['output']).astype(np.float64),
            kind == 'rotation', method == 'STEP')
    if not tracks:
        raise ValueError(f'O clipe "{name}" não move nenhum osso deste modelo.')
    return tracks, frames, stop - start


def _posed(piece, worlds, frame, space):
    """Posição e normal por canto de triângulo num quadro."""
    palette = np.stack([worlds[mover][frame if len(worlds[mover]) > 1 else 0] for mover in piece.movers])
    palette = space @ palette @ piece.binds
    linear = palette[:, :3, :3]
    # A cofatora serve de inversa transposta mesmo para osso com escala zero.
    turn = np.stack((np.cross(linear[:, 1], linear[:, 2]), np.cross(linear[:, 2], linear[:, 0]),
                     np.cross(linear[:, 0], linear[:, 1])), axis=1)
    turn *= np.sign(np.linalg.det(linear))[:, None, None]
    vertices = piece.mesh.vertices
    weight = vertices['weight'] / 255.
    used = 4 if len(piece.movers) > 1 else 1
    position, normal = np.zeros((2, len(vertices), 3))
    for slot in range(used):
        joint, share = vertices['joint'][:, slot], weight[:, slot, None]
        position += share * (np.einsum('nij,nj->ni', linear[joint], vertices['position']) + palette[joint, :3, 3])
        normal += share * np.einsum('nij,nj->ni', turn[joint], vertices['normal'])
    corners = position[piece.mesh.faces]
    flat = np.repeat(actors.face_vectors(corners)[:, None], 3, axis=1)
    normal = normal[piece.mesh.faces]
    # Malha sem normais fica facetada, como pede o glTF.
    normal = np.where(np.any(normal, axis=-1, keepdims=True), normal, flat)
    return corners, bake.unit_vectors(normal, (0., 1., 0.))


def _ranges(piece):
    """Ordena os triângulos pelo osso dominante e devolve (osso, quantidade)."""
    corners = piece.mesh.vertices[piece.mesh.faces]
    joint = corners['joint'].reshape(-1, 12)
    weight = corners['weight'].reshape(-1, 12).astype(np.int32)
    total = np.einsum('tij,tj->ti', joint[:, :, None] == joint[:, None, :], weight)
    owner = joint[np.arange(len(joint)), np.argmax(total * (weight > 0), axis=1)]
    order = np.argsort(owner, kind='stable')
    found, counts = np.unique(owner, return_counts=True)
    return order, [(piece.bones[bone], int(count)) for bone, count in zip(found, counts)]


def build(path, animations, work, *, z_up, scale, clip):
    """Grava em `work` a malha do modelo e devolve a descrição usada pela janela.

    O arquivo tem um bloco de triângulos soltos por quadro; os quadros dividem o clipe em partes iguais,
    com o primeiro e o último nas pontas. A cor sai em sRGB. O chão (y=0) é o da pose de repouso.
    """
    if scale <= 0:
        raise ValueError('A escala precisa ser maior que zero.')
    loaded = model(path)
    tracks, frames, seconds = _tracks(loaded, animations, animations == path, clip) if clip else ({}, 1, 0.)
    space = (Z_UP if z_up else np.eye(4)) * (scale, scale, scale, 1)
    rest = _worlds(loaded, {}, 1)
    floor = min(_posed(piece, rest, 0, space)[0][..., 1].min() for piece in loaded.pieces)
    space = space.copy()
    space[1, 3] = -floor
    worlds = _worlds(loaded, tracks, frames)

    parts, blocks, first = [], [], 0
    for piece in loaded.pieces:
        order, owners = _ranges(piece)
        for (bone, above), count in owners:
            parts.append(dict(malha=piece.name, osso=bone, acima=above, primeiro=first, quantos=count))
            first += count
        block = np.empty((len(order), 3), dtype=VERTEX)
        block['color'] = piece.color[piece.mesh.faces[order]]
        blocks.append((piece, order, block))

    low, high = np.full(3, np.inf), np.full(3, -np.inf)
    work.mkdir(parents=True, exist_ok=True)
    key = bake.digest([str(path), str(animations), bool(z_up), float(scale), clip, path.stat().st_mtime_ns,
                       animations.stat().st_mtime_ns, first, frames])
    output = work / f'especie-{key[:16]}.malha'
    with bake.staged(output) as file:
        for frame in range(frames):
            for piece, order, block in blocks:
                position, normal = _posed(piece, worlds, frame, space)
                block['position'], block['normal'] = position[order], normal[order]
                low = np.minimum(low, position.min(axis=(0, 1)))
                high = np.maximum(high, position.max(axis=(0, 1)))
                file.write(block.tobytes())
        if not np.all(np.isfinite((low, high))):
            raise ValueError('O modelo tem posições inválidas.')
        bake.replace(file, output)
    old = sorted(work.glob('especie-*.malha'), key=lambda item: item.stat().st_mtime_ns, reverse=True)
    for item in old[KEPT_FILES:]:
        item.unlink()
    return dict(arquivo=str(output), triangulos=first, quadros=frames, segundos=seconds, partes=parts,
                ossos=loaded.bones,
                clipes=[dict(nome=name, segundos=stop - start) for name, start, stop in clips(animations)],
                baixo=low.tolist(), alto=high.tolist())
