"""Empacota o elenco da Casa dos Venn: python actors.py OUTPUT.

Usa game/Characters/Venn/{Mara,Daren,Lia,Nilo}.glb: malha, atlas PBR,
rig de 18 juntas e clipes idle/walk. Os GLBs de unity/Characters têm
ARKit, mas também outra malha, bind e cabelo/cílios com alpha BLEND, sem
representação em Vertex. Não há transplante entre os rigs: os deltas de
mandíbula, pálpebras e dor são ajustados aos marcos medidos nos quatro GLBs
leves (em metros no bind, +Y para cima e +Z à frente).

game/Characters/Vig001/parasite.glb: Mantle, LeftMembrane, RightMembrane,
Filaments e Nodule/Sphere e seus materiais; Reach/Pull reais em Mantle e
Filaments. O eixo de relevo +Z do original vira +Y e -Y vira +Z, como na
orientação de chão de game/venn_parasite.gd. COLOR_0 linear vira uma paleta
UV por material, inclusive na Sphere (o material não usa seu UV original).
Os materiais são opacos: os canais A são roughness e metalness, não alpha.
Não reproduz o shader aditivo do nódulo nem camuflagem por transparência.

Formato VACT v1 little-endian: magic, versão e contagens; depois, na ordem
Mara/Daren/Lia/Nilo/VIG-001, piso, rig e clipes amostrados (quando há rig)
e dois LODs com deltas esparsos. Só o walk guarda pesos de apoio por quadro.
No fim estão todas as camadas RGBA8 256×256 de base e só então as normais.
Cada LOD distante colapsa arestas sem mover os vértices restantes e sem
contrair bordas, costuras ou a máscara facial dos residentes.
Dependências: bake.Glb e o mesmo Python com NumPy e Pillow usado pela casa.
"""

import argparse
from dataclasses import dataclass
from pathlib import Path
import struct

import numpy as np

import bake


RESIDENTS = ('Mara', 'Daren', 'Lia', 'Nilo')
# (centro da boca x/y, centro x de cada olho, altura dos olhos, metade da largura da boca).
LANDMARKS = {
    'Mara': ((.003, 1.426), (-.034, .035), 1.489, .029),
    'Daren': ((.000, 1.570), (-.034, .031), 1.647, .034),
    'Lia': ((-.001, 1.408), (-.031, .030), 1.483, .029),
    'Nilo': ((.000, 1.143), (-.030, .027), 1.218, .025),
}
PARTS = ('Mantle', 'LeftMembrane', 'RightMembrane', 'Filaments', 'Nodule')
TILE = 256
VERTEX = np.dtype([
    ('position', '<f4', 3), ('normal', '<f4', 3), ('uv', '<f4', 2),
    ('layer', '<u4'), ('ao', '<f4'), ('joint', 'u1', 4), ('weight', 'u1', 4),
])
MORPH = np.dtype([('index', '<u4'), ('delta', '<f4', (3, 2, 3))])


@dataclass
class Mesh:
    vertices: np.ndarray
    faces: np.ndarray
    morph: np.ndarray


def indices(glb, primitive):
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


def area2(triangles):
    a = triangles[:, 1] - triangles[:, 0]
    b = triangles[:, 2] - triangles[:, 0]
    return a[:, 0] * b[:, 1] - a[:, 1] * b[:, 0]


def face_vectors(triangles):
    return np.cross(triangles[:, 1] - triangles[:, 0], triangles[:, 2] - triangles[:, 0])


def reduce_mesh(mesh, fraction, protected, atlas, joint_count=0):
    """Colapsa arestas pelo erro quádrico, mantendo um extremo e seus atributos."""
    v, f = mesh.vertices, mesh.faces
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
        pinned[edges[count != 2].ravel()] = True  # Inclui bordas de ilhas e costuras UV.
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
            a, b = int(keep[candidate]), int(drop[candidate])
            if blocked[a] or blocked[b]:
                continue
            edge_faces = rings[a] & rings[b]
            if len(edge_faces) != 2:
                continue
            na = set(f[sorted(rings[a])].ravel())
            nb = set(f[sorted(rings[b])].ravel())
            if na & nb != set(f[sorted(edge_faces)].ravel()):
                continue  # Condição do link: não junta leques que só se tocam num vértice.
            old = f[sorted(rings[b] - edge_faces)]
            new = np.where(old == b, a, old)
            surviving = np.concatenate((f[sorted(rings[a] - edge_faces)], new))
            if len({tuple(sorted(tri)) for tri in surviving.tolist()}) != len(surviving):
                continue  # Proíbe a duplicação de face no link (caso do tetraedro).
            v0, v1 = face_vectors(pos[old]), face_vectors(pos[new])
            size0, size1 = np.linalg.norm(v0, axis=1), np.linalg.norm(v1, axis=1)
            if np.any(size1 < .07 * size0) or np.any(np.einsum('ij,ij->i', v0, v1) < .3 * size0 * size1):
                continue
            if atlas:
                t0, t1 = area2(uv[old]), area2(uv[new])
                if np.any((abs(t0) > 1e-10) & (t1 * np.sign(t0) < .05 * abs(t0))):
                    continue
            new_index[b] = a
            quadrics[a] += quadrics[b]
            blocked[list(na | nb)] = True  # As estrelas da rodada não se interceptam.
            removed += 2
            if len(f) - removed <= limit:
                break
        if not removed:
            break
        f = new_index[f]
        f = f[(f[:, 0] != f[:, 1]) & (f[:, 1] != f[:, 2]) & (f[:, 2] != f[:, 0])]
    return compact(mesh, f)


def facial_deltas(name, mesh):
    v = mesh.vertices
    x, y, z = v['position'].T
    (mx, my), eyes, ey, width = LANDMARKS[name]
    def blob(cx, cy, rx, ry):
        return np.maximum(0., 1. - ((x - cx) / rx) ** 2 - ((y - cy) / ry) ** 2) ** 2

    # Máscara anterior da cabeça: não desloca a nuca nem o cabelo atrás da face.
    front = bake.smoothstep(.042, .075, z)
    lips = blob(mx, my, .052, .028) * front
    jaw = blob(mx, my - .029, .062, .044) * front
    lower = bake.smoothstep(-.006, .008, my - y)
    talk, blink, pain = mesh.morph[:, :, 0].transpose(1, 0, 2)
    talk[:, 0] = -.10 * (x - mx) * lips
    talk[:, 1] = lips * (.004 - .017 * lower) - .012 * jaw
    talk[:, 2] = -.004 * jaw + .003 * lips * (1 - lower)

    frown = blob(mx, my, .058, .025) * front
    corners = sum(blob(mx + sign * width, my, .020, .019) for sign in (-1, 1)) * front
    pain[:, 0] = .15 * (x - mx) * frown
    pain[:, 1] = -.009 * corners + .004 * frown
    pain[:, 2] = -.004 * frown
    for ex in eyes:
        # Fechamento em direção à linha de encontro das pálpebras; fora dela
        # o campo desvanece até zero antes de chegar ao nariz e à testa.
        lid = blob(ex, ey + .001, .027, .020) * front
        upper = bake.smoothstep(-.004, .006, y - ey)
        blink[:, 1] += lid * (.004 - .015 * upper)
        blink[:, 2] += .003 * lid
        brow = blob(ex * .80, ey + .020, .029, .018) * front
        pain[:, 0] -= .004 * np.sign(ex) * brow
        pain[:, 1] -= .009 * brow
        pain[:, 2] += .002 * brow

    # Derivadas geométricas do delta, soldados só no mesmo ponto e normal.
    # Isso preserva o atlas duplicado na costura sem apagar arestas duras.
    key = np.column_stack((np.rint(v['position'] * 100000), np.rint(v['normal'] * 1000)))
    _, weld = np.unique(key, axis=0, return_inverse=True)
    def geometric_normals(position):
        n = np.zeros((weld.max() + 1, 3), dtype=np.float64)
        area = face_vectors(position[mesh.faces])
        for corner in mesh.faces.T:
            np.add.at(n, weld[corner], area)
        return bake.unit_vectors(n)[weld]

    base = geometric_normals(v['position'])
    for channel in range(3):
        delta = mesh.morph[:, channel]
        delta[:, 1] = geometric_normals(v['position'] + delta[:, 0]) - base
        if np.max(np.linalg.norm(delta[:, 0], axis=1)) < .002:
            raise ValueError(f'{name}: marco facial {channel} sem vértices suficientes')
    # O LOD não toca a face (inclusive o anel de normais deslocadas).
    return ((y >= ey - .115) & (z >= .030) & (abs(x - mx) <= .091)) | np.any(mesh.morph != 0, axis=(1, 2, 3))


def hierarchy(glb):
    result = {}
    nodes = glb.data['nodes']
    def visit(index, parent, world):
        world = world @ bake.node_transform(nodes[index])
        result[index] = parent, world
        for child in nodes[index].get('children', ()):
            visit(child, index, world)

    for root in glb.data['scenes'][glb.data.get('scene', 0)]['nodes']:
        visit(root, -1, np.eye(4))
    return result


def inverse_binds(glb, skin):
    # Glb.accessor cobre escalares/vetores; MAT4 float é quatro colunas no
    # mesmo leitor de bufferView, sem a regra de alinhamento de MATn inteiros.
    spec = glb.data['accessors'][skin['inverseBindMatrices']]
    if spec['type'] != 'MAT4' or spec['componentType'] != 5126 or 'sparse' in spec:
        raise ValueError(f'{glb.filename}: inverseBindMatrices não é MAT4 float denso')
    view = spec['bufferView']
    stride = glb.data['bufferViews'][view].get('byteStride', 64)
    return glb.read_elements(view, spec.get('byteOffset', 0), spec['count'],
                             16, np.dtype('<f4'), stride).reshape(-1, 4, 4).transpose(0, 2, 1)


def sampled_clip(glb, animation, joints, parents, legs):
    channels = {(c['target']['node'], c['target']['path']): animation['samplers'][c['sampler']]
                for c in animation['channels']}
    times = {key: glb.accessor(sampler['input'])[:, 0] for key, sampler in channels.items()}
    start = min(t[0] for t in times.values())
    duration = max(t[-1] for t in times.values()) - start
    timeline = np.linspace(start, start + duration, max(2, round(float(duration) * 24) + 1))
    frames = np.empty((len(timeline), len(joints), 7), dtype='<f4')
    world = np.empty((len(timeline), len(joints), 4, 4))
    for j, node in enumerate(joints):
        values = {}
        for field, default in (('translation', (0, 0, 0)), ('rotation', (0, 0, 0, 1)), ('scale', (1, 1, 1))):
            key = node, field
            sampler = channels.get(key)
            if sampler is None:
                values[field] = np.broadcast_to(glb.data['nodes'][node].get(field, default), (len(timeline), len(default)))
                continue
            t = times[key]
            if not len(t) or np.any(np.diff(t) <= 0):
                raise ValueError(f'{glb.filename}: canal temporal inválido')
            source = glb.accessor(sampler['output']).astype(np.float64)
            lower = np.clip(np.searchsorted(t, timeline, side='right') - 1, 0, len(t) - 1)
            mode = sampler.get('interpolation', 'LINEAR')
            if mode == 'STEP' or len(t) == 1:
                values[field] = source[lower]
                continue
            if mode != 'LINEAR':
                raise ValueError(f'{glb.filename}: interpolação não suportada: {mode}')
            upper = np.minimum(lower + 1, len(t) - 1)
            step = t[upper] - t[lower]
            amount = np.divide(timeline - t[lower], step, out=np.zeros(len(timeline)), where=step > 0)
            a, b = source[lower], source[upper]
            if field == 'rotation':
                b = np.where(np.sum(a * b, axis=1)[:, None] < 0, -b, b)
            values[field] = a + np.clip(amount, 0, 1)[:, None] * (b - a)
        t, r, s = (values[key] for key in ('translation', 'rotation', 'scale'))
        # O rig leve só tem variação numérica unitária, não escala animada.
        if not np.allclose(s, 1., rtol=0, atol=1e-4):
            raise ValueError(f'{glb.filename}: rig requer escala não rígida')
        r = r / np.linalg.norm(r, axis=1, keepdims=True)
        frames[:, j, :3], frames[:, j, 3:] = t, r
        local = np.asarray([bake.transform(position, rotation, (1, 1, 1)) for position, rotation in zip(t, r)])
        world[:, j] = local if parents[j] == -1 else world[:, parents[j]] @ local

    contact = None
    stride = 0.
    if animation['name'] == 'walk':
        contact = np.empty((len(frames), 2), dtype='<f4')
        travel, support = 0., 0.
        for side, (_, _, foot) in enumerate(legs):
            z = world[:-1, foot, 2, 3]
            # A fase de apoio é o percurso do tornozelo para trás no ciclo
            # em +Z; a faixa de velocidade amortece a troca para o balanço.
            backward = (np.roll(z, 1) - np.roll(z, -1)) * (len(z) / (2 * duration))
            weight = bake.smoothstep(-.04, .19, backward)
            contact[:-1, side] = weight
            travel += np.dot(np.maximum(backward, 0.), weight)
            support += weight.sum()
            contact[-1, side] = contact[0, side]
        # Distância por ciclo que anula o recuo médio do tornozelo no apoio.
        if support <= 0. or not .1 < (stride := float(duration) * travel / support) < 4.:
            raise ValueError(f'{glb.filename}: passada sem percurso de apoio')
    return duration, stride, frames, contact


def resident(name, layer, textures):
    glb = bake.Glb(f'Characters/Venn/{name}.glb')
    nodes, tree = glb.data['nodes'], hierarchy(glb)
    [node] = [node for node in tree if 'skin' in nodes[node]]
    skin = glb.data['skins'][nodes[node]['skin']]
    [primitive] = glb.data['meshes'][nodes[node]['mesh']]['primitives']
    if not np.allclose(tree[node][1], np.eye(4), rtol=0, atol=1e-5):
        raise ValueError(f'{glb.filename}: base do mesh skinned deixou de ser identidade')
    source = skin['joints']
    binds = inverse_binds(glb, skin)
    joints = [node for node in tree if node in source]
    remap = {node: i for i, node in enumerate(joints)}
    by_name = {nodes[node]['name']: index for node, index in remap.items()}
    roles = [by_name[key] for key in ('Hips', 'Spine', 'Chest', 'Head')]
    legs = [[by_name[f'{joint}.{side}'] for joint in ('Thigh', 'Shin', 'Foot')] for side in ('L', 'R')]
    parents = []
    for joint in joints:
        parent, world = tree[joint]
        if parent not in remap and not np.allclose(tree[parent][1] if parent != -1 else np.eye(4), np.eye(4), atol=1e-5):
            raise ValueError(f'{glb.filename}: transformação externa ao rig')
        parents.append(remap.get(parent, -1))
        if not np.allclose(world @ binds[source.index(joint)], np.eye(4), rtol=0, atol=1e-4):
            raise ValueError(f'{glb.filename}: bind incompatível com a hierarquia')
    bind = binds[[source.index(joint) for joint in joints]]

    mat = glb.material(primitive['material'])
    textures.append((bake.thumbnail(mat.base, 'base'), bake.thumbnail(mat.normal, 'normal')))
    a = primitive['attributes']
    position = glb.accessor(a['POSITION'])
    v = np.zeros(len(position), dtype=VERTEX)
    v['position'], v['normal'] = position, glb.accessor(a['NORMAL'])
    v['uv'], v['layer'] = glb.accessor(a[f'TEXCOORD_{mat.uv_set}']), layer
    v['ao'] = 1. if mat.occlusion is None else bake.sample_occlusion(mat.occlusion, v['uv'])
    weight = glb.accessor(a['WEIGHTS_0'])
    order = np.argsort(-weight, axis=1, kind='stable')
    weight = np.take_along_axis(weight, order, axis=1)
    remapped = np.asarray([remap[joint] for joint in source])[glb.accessor(a['JOINTS_0'])]
    v['joint'] = np.take_along_axis(remapped, order, axis=1)
    total = weight.sum(axis=1, keepdims=True)
    if np.any(total <= 0):
        raise ValueError(f'{glb.filename}: vértice sem influência de pele')
    weight = np.rint(weight * (255. / total)).astype(np.int32)
    weight[:, 0] += 255 - weight.sum(axis=1)
    v['weight'] = weight
    faces = indices(glb, primitive)
    near = compact(Mesh(v, faces, np.zeros((len(v), 3, 2, 3), dtype='<f4')), faces)
    keep = facial_deltas(name, near)
    far = reduce_mesh(near, .58, keep, True, len(joints))
    floor = float(near.vertices['position'][:, 1].min())

    soles = []
    for _, _, foot in legs:
        # Um ponto de calcanhar e um de ponta, no espaço local do osso do pé.
        # A IK mede a altura desses pontos antes de aplicar o yaw.
        select = (v['joint'][:, 0] == foot) & (position[:, 1] < floor + .027)
        shoe = position[select]
        if len(shoe) < 2:
            raise ValueError(f'{glb.filename}: sola sem influência do pé')
        mid = .5 * (shoe[:, 2].min() + shoe[:, 2].max())
        heel, toe = shoe[shoe[:, 2] < mid], shoe[shoe[:, 2] >= mid]
        points = np.asarray([half[np.argmin(half[:, 1])] for half in (heel, toe)])
        soles.append(points @ bind[foot, :3, :3].T + bind[foot, :3, 3])
    animations = {a['name']: a for a in glb.data['animations']}
    clips = [sampled_clip(glb, animations[key], joints, parents, legs) for key in ('idle', 'walk')]
    return floor, (roles, legs, soles, parents, bind, clips), (near, far)


def palette(glb, material, colors):
    # Os RGB lineares ocupam um plano (membranas) ou um eixo (nódulo). A
    # paleta bidimensional mantém a interpolação por triângulo de COLOR_0.
    spec = glb.data['materials'][material]['pbrMetallicRoughness']
    rgb = colors * np.asarray(spec.get('baseColorFactor', (1, 1, 1, 1)))[:3]
    center = rgb.mean(axis=0)
    # A covariância 3x3 evita materializar todos os vetores singulares à esquerda.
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


def parasite(layer, textures):
    glb = bake.Glb('Characters/Vig001/parasite.glb')
    tree = hierarchy(glb)
    parts = {n['name']: n['mesh'] for n in glb.data['nodes'] if 'mesh' in n}
    color_sets = {}
    raw = []
    # Rotação própria: preserva o winding e os deltas do ativo.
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
        raw.append((material, Mesh(v, indices(glb, p), deltas)))
    slots, data = {}, {}
    for material, colors in color_sets.items():
        uv, tiles = palette(glb, material, np.concatenate(colors))
        slots[material], data[material] = layer + len(slots), iter(np.split(uv, np.cumsum([len(c) for c in colors[:-1]])))
        textures.append(tiles)
    near, far = [], []
    for material, mesh in raw:
        mesh.vertices['uv'] = next(data[material])
        mesh.vertices['layer'] = slots[material]
        part = compact(mesh, mesh.faces)
        near.append(part)
        far.append(reduce_mesh(part, .48, np.zeros(len(part.vertices), dtype=bool), False))

    def join(meshes):
        offset = 0
        joined = []
        for mesh in meshes:
            joined.append(mesh.faces + offset)
            offset += len(mesh.vertices)
        return Mesh(np.concatenate([m.vertices for m in meshes]), np.concatenate(joined),
                    np.concatenate([m.morph for m in meshes]))

    original, reduced = join(near), join(far)
    return float(original.vertices['position'][:, 1].min()), None, (original, reduced)


def write_package(output, models, textures):
    with bake.staged(output) as file:
        def put(fmt, *values):
            file.write(struct.pack('<' + fmt, *values))

        put('4s3I', b'VACT', 1, len(models), len(textures))
        for floor, rig, (near, far) in models:
            put('If', len(rig[3]) if rig else 0, floor)
            if rig:
                roles, legs, soles, parents, bind, clips = rig
                put('4I', *roles)
                for leg, points in zip(legs, soles, strict=True):
                    put('3I6f', *leg, *points.ravel())
                for parent, matrix in zip(parents, bind, strict=True):
                    put('i12f', parent, *matrix[:3].T.ravel())
                for duration, stride, frames, contact in clips:
                    put('I2f', len(frames), duration, stride)
                    file.write(frames)
                    if contact is not None:
                        file.write(contact)
            if len(far.faces) >= len(near.faces):
                raise ValueError('LOD distante não encontrou contrações seguras')
            for mesh in (near, far):
                rows = np.flatnonzero(np.any(abs(mesh.morph) > 1e-6, axis=(1, 2, 3)))
                morph = np.empty(len(rows), dtype=MORPH)
                morph['index'], morph['delta'] = rows, mesh.morph[rows]
                put('3I', len(mesh.vertices), mesh.faces.size, len(rows))
                file.write(mesh.vertices)
                file.write(np.asarray(mesh.faces, dtype='<u4'))
                file.write(morph)
        for attribute in (0, 1):
            for pair in textures:
                file.write(pair[attribute])
        bake.replace(file, output)


def main():
    parser = argparse.ArgumentParser(description='Empacota os quatro Venn e o VIG-001 em VACT.')
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    try:
        textures = []
        models = [resident(name, i, textures) for i, name in enumerate(RESIDENTS)]
        models.append(parasite(len(textures), textures))
        write_package(args.output, models, textures)
    except (OSError, ValueError, KeyError, IndexError) as error:
        parser.exit(1, f'preparação do elenco: {error}\n')


if __name__ == '__main__':
    main()
