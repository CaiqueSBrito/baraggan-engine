"""Pacote de uma espécie: o que o motor lê tem de mover e perder as mesmas peças que o editor mostra."""
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest import mock

import numpy as np
from PIL import Image

import actor_motion
import actors
import face_relief
import mouth_inside
import project
import species_mesh
import species_schema as schema
from test_species import Glb, armed, part


class Package:
    """Leitura de um VACT v8 pelo formato descrito em actors.py."""

    def __init__(self, path):
        self.raw, self.at = path.read_bytes(), 0
        magic, version, count, layers = self.take('4s3I')
        assert (magic, version) == (b'VACT', 8)
        self.looks = [self.take('4B') for _ in range(layers)]
        self.models = [self.model() for _ in range(count)]
        self.tiles = self.block('u1', 2, layers, actors.bake.texture_bytes(actors.TILE, actors.TILE))
        assert self.at == len(self.raw)

    def take(self, fmt):
        values = struct.unpack_from('<' + fmt, self.raw, self.at)
        self.at += struct.calcsize('<' + fmt)
        return values if len(values) > 1 else values[0]

    def block(self, dtype, *shape):
        values = np.frombuffer(self.raw, dtype=dtype, count=int(np.prod(shape)), offset=self.at).reshape(shape)
        self.at += values.nbytes
        return values

    def text(self):
        size = self.take('H')
        self.at += size
        return self.raw[self.at - size:self.at].decode('utf-8')

    def model(self):
        m = SimpleNamespace(kind=self.take('B'), id=self.text(), name=self.text(), size=self.take('2f'))
        m.joints, m.floor = self.take('If')
        m.parents, m.bind, m.humanoid, m.stride, m.parts, m.clips, m.held = [], [], None, 0, {}, {}, None
        for _ in range(m.joints):
            m.parents.append(self.take('i'))
            m.bind.append(self.block('<f4', 4, 3).T)
        if m.joints and self.take('B'):
            m.humanoid = SimpleNamespace(roles=self.take('4I'), legs=[self.take('3I6f') for _ in range(2)],
                                         map=[self.take('I4f') for _ in actors.actor_motion.JOINTS])
        if m.joints and m.kind == actors.KIND_CREATURE:
            m.stride, count = self.take('fI')
            m.parts = {self.text(): self.block('u1', self.take('I'), 2).tolist() for _ in range(count)}
        clip_count = 0
        if m.kind == actors.KIND_HELD:
            right, *values = self.take('B3f10f10f')
            m.held = SimpleNamespace(right=bool(right), at=values[:3], grips=(values[3:13], values[13:]))
        elif m.joints:
            clip_count = self.take('I')
        for _ in range(clip_count):
            name = self.text()
            frames, flags, duration, stride = self.take('2I2f')
            m.clips[name] = SimpleNamespace(
                loop=bool(flags & 1), duration=duration, stride=stride,
                frames=self.block('<f4', frames, m.joints, 7),
                stretch=self.block('<f4', frames, m.joints, 6) if flags & 4 else None,
                expression=self.block('<f4', frames, actors.CHANNELS) if flags & 8 else None)
        m.lods = []
        for _ in range(2):
            vertices, indices, morphs = self.take('3I')
            m.lods.append(SimpleNamespace(vertices=self.block(actors.VERTEX, vertices),
                                          faces=self.block('<u4', indices // 3, 3),
                                          morphs=self.block(actors.MORPH, morphs)))
        return m


def rotation(q):
    x, y, z, w = q
    return np.array(((1 - 2 * (y*y + z*z), 2 * (x*y - z*w), 2 * (x*z + y*w)),
                     (2 * (x*y + z*w), 1 - 2 * (x*x + z*z), 2 * (y*z - x*w)),
                     (2 * (x*z - y*w), 2 * (y*z + x*w), 1 - 2 * (x*x + y*y))))


def pose(model, clip, frame):
    """Posição de cada vértice da malha próxima num quadro, como o motor a calcula."""
    clip, mesh = model.clips[clip], model.lods[0]
    position = mesh.vertices['position'].astype(np.float64)
    if clip.expression is not None:
        np.add.at(position, mesh.morphs['index'],
                  np.einsum('vck,c->vk', mesh.morphs['delta'][:, :, 0], clip.expression[frame]))
    world, moved = [], []
    for joint, parent in enumerate(model.parents):
        origin, turn = clip.frames[frame, joint, :3].astype(np.float64), rotation(clip.frames[frame, joint, 3:])
        if parent != -1:
            origin, turn = world[parent][0] + world[parent][1] @ origin, world[parent][1] @ turn
        world.append((origin, turn))
        xx, yy, zz, xy, xz, yz = (1, 1, 1, 0, 0, 0) if clip.stretch is None else clip.stretch[frame, joint]
        local = position @ model.bind[joint][:, :3].T + model.bind[joint][:, 3]
        moved.append(local @ np.array(((xx, xy, xz), (xy, yy, yz), (xz, yz, zz))) @ turn.T + origin)
    moved = np.stack(moved)
    weight = mesh.vertices['weight'] / 255.
    result = sum(weight[:, k, None] * moved[mesh.vertices['joint'][:, k], np.arange(len(position))] for k in range(4))
    return result - (0, model.floor, 0)


def cloud(points):
    """Pontos sem ordem, para comparar malhas que listam os vértices de outro jeito."""
    points = np.round(np.asarray(points, dtype=np.float64), 3) + 0.
    return np.unique(points, axis=0)


def blocks(path, *names, scale=(1, 1, 1)):
    """Um triângulo por nome, cada um no seu nó, sem esqueleto."""
    glb = Glb()
    glb.data['scenes'] = [dict(nodes=list(range(len(names))))]
    for index, name in enumerate(names):
        glb.data['meshes'].append(dict(primitives=[dict(attributes=dict(
            POSITION=glb.add([(0, 0, 0), (1, 0, 0), (0, 1, 0)]), NORMAL=glb.add([(0, 0, 1)] * 3)))]))
        glb.data['nodes'].append(dict(name=name, mesh=index, translation=[2 * index, 0, 0], scale=list(scale)))
    return glb, path


def stretched(path):
    """Esqueleto em centímetros: a raiz estica só em X e o filho dela gira e muda de tamanho."""
    glb = Glb()
    points = [(0, 0, 0), (100, 0, 0), (0, 100, 0), (0, 100, 0), (100, 100, 0), (0, 200, 50)]
    binds = [np.eye(4), np.eye(4)]
    binds[1][3, 1] = -100
    glb.data['meshes'] = [dict(primitives=[dict(attributes=dict(
        POSITION=glb.add(points), JOINTS_0=glb.add([(0, 0, 0, 0)] * 3 + [(1, 0, 0, 0)] * 3, 'H'),
        WEIGHTS_0=glb.add([(1, 0, 0, 0)] * 6)))])]
    glb.data['nodes'] = [dict(name='Armadura', children=[1, 3], scale=[.01, .01, .01]),
                         dict(name='Tronco', children=[2]), dict(name='Cauda', translation=[0, 100, 0]),
                         dict(name='Pele', mesh=0, skin=0)]
    glb.data['skins'] = [dict(joints=[1, 2], inverseBindMatrices=glb.add(np.stack(binds)))]
    times, half = glb.add([0., .5]), 2 ** -.5
    glb.data['animations'] = [dict(name='Pulsar', samplers=[
        dict(input=times, output=glb.add([(1, 1, 1), (2, 1, 1)])),
        dict(input=times, output=glb.add([(0, 0, 0, 1), (0, 0, half, half)])),
        dict(input=times, output=glb.add([(1, 1, 1), (.5, .5, .5)]))], channels=[
        dict(sampler=0, target=dict(node=1, path='scale')),
        dict(sampler=1, target=dict(node=2, path='rotation')),
        dict(sampler=2, target=dict(node=2, path='scale'))])]
    return glb.save(path)


# Corpo de braços caídos: osso, pai, posição e os nomes que ele tem em cada programa.
BODY = (
    ('hips', None, (0, 1, 0), 'mixamorig:Hips', 'pelvis', 'Hips', 'spine'),
    ('spine', 'hips', (0, 1.1, 0), 'mixamorig:Spine', 'spine_01', 'Spine', 'spine.001'),
    ('chest', 'spine', (0, 1.3, 0), 'mixamorig:Spine1', 'spine_02', 'Chest', 'spine.002'),
    ('neck', 'chest', (0, 1.5, 0), 'mixamorig:Neck', 'neck_01', 'Neck', 'spine.003'),
    ('head', 'neck', (0, 1.6, 0), 'mixamorig:Head', 'head', 'Head', 'spine.004'),
    *((part + side, parent + side if parent in ('collar', 'upper', 'fore', 'thigh', 'shin', 'foot') else parent,
       (x * place[0], *place[1:]), f'mixamorig:{long}{mixamo}', f'{unreal}_{side}', f'{long}{unity}',
       f'{blender}.{side.upper()}')
      for side, long, x in (('l', 'Left', 1), ('r', 'Right', -1))
      for part, parent, place, mixamo, unreal, unity, blender in (
          ('collar', 'chest', (.05, 1.45, 0), 'Shoulder', 'clavicle', 'Shoulder', 'shoulder'),
          ('upper', 'collar', (.2, 1.45, 0), 'Arm', 'upperarm', 'UpperArm', 'upper_arm'),
          ('fore', 'upper', (.3, 1.2, 0), 'ForeArm', 'lowerarm', 'LowerArm', 'forearm'),
          ('hand', 'fore', (.35, 1, .1), 'Hand', 'hand', 'Hand', 'hand'),
          ('thigh', 'hips', (.1, .95, 0), 'UpLeg', 'thigh', 'UpperLeg', 'thigh'),
          ('shin', 'thigh', (.12, .5, .02), 'Leg', 'calf', 'LowerLeg', 'shin'),
          ('foot', 'shin', (.12, .1, 0), 'Foot', 'foot', 'Foot', 'foot'),
          ('toe', 'foot', (.15, .02, .15), 'ToeBase', 'ball', 'Toes', 'toe'))),
)


def person(path, naming=3, without=(), mirrored=False):
    """Um triângulo por osso, presos à pele, e uma capa que divide os ossos com o corpo."""
    glb = Glb()
    body = [row for row in BODY if row[0] not in without]
    keys = [row[0] for row in body]
    at = np.array([row[2] for row in body], dtype=float) * ((-1 if mirrored else 1), 1, 1)
    binds = np.tile(np.eye(4), (len(body), 1, 1))
    binds[:, 3, :3] = -at
    corners = at[:, None] + ((0, 0, -.05), (.02, 0, .1), (0, .03, 0))
    owner = np.repeat(np.arange(len(body)), 3)
    glb.data['meshes'] = [dict(primitives=[dict(attributes=dict(
        POSITION=glb.add(corners.reshape(-1, 3)), JOINTS_0=glb.add([(joint, 0, 0, 0) for joint in owner], 'H'),
        WEIGHTS_0=glb.add([(1, 0, 0, 0)] * len(owner))))])]
    parents = [None if row[1] is None else keys.index(row[1]) for row in body]
    for number, (row, parent) in enumerate(zip(body, parents)):
        children = [k for k, other in enumerate(parents) if other == number]
        glb.data['nodes'].append(dict(name=row[naming], translation=(at[number] - (0 if parent is None else at[parent])).tolist())
                                 | (dict(children=children) if children else {}))
    glb.data['nodes'] += [dict(name=name, mesh=0, skin=0) for name in ('Corpo', 'Capa')]
    glb.data['scenes'] = [dict(nodes=[0, len(body), len(body) + 1])]
    glb.data['skins'] = [dict(joints=list(range(len(body))), inverseBindMatrices=glb.add(binds))]
    return glb.save(path)


class ActorsCase(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def species(self, model, parts=(), clips=None):
        value = schema.SPECIES.default() | dict(formato=schema.FORMAT, id='bicho', nome='Bicho')
        value['corpo'] |= dict(tipo='corpo', partes=list(parts))
        value['corpo']['modelo']['recurso'] = str(model)
        value['movimento']['clipes'] |= clips or {}
        value['movimento']['passada'] = .7
        return schema.validate(value)

    def pack(self, *args, **fields):
        output = self.root / 'bicho.vig'
        actors.pack_species(self.species(*args, **fields), output)
        [model] = Package(output).models
        return model

    def assert_like_editor(self, model, source, action, clip):
        """Primeiro e último quadros iguais aos da janela."""
        shown = species_mesh.build(source, source, self.root / 'previa', z_up=False, scale=1.0, clip=clip)
        frames = np.fromfile(shown['arquivo'], dtype=species_mesh.VERTEX).reshape(shown['quadros'], -1)
        for frame in (0, -1):
            np.testing.assert_allclose(cloud(pose(model, action, frame)), cloud(frames[frame]['position']), atol=2e-3)

    def test_free_skeleton_moves_like_the_editor(self):
        source = armed(self.root / 'armado.glb')
        model = self.pack(source, [part('braco', 'Braço', bones=['Braço'])], dict(andar='Acenar', ataque='Acenar'))
        self.assertEqual(model.parents, [-1, 0])
        self.assertEqual(model.parts, {'braco': [[1, 1]]})
        self.assertEqual({name: (clip.loop, round(clip.stride, 3)) for name, clip in model.clips.items()},
                         {'repouso': (True, 0), 'andar': (True, .7), 'ataque': (False, 0)})
        self.assert_like_editor(model, source, 'ataque', 'Acenar')

    def test_free_body_hair_keeps_its_cutout_beside_a_loose_texture(self):
        glb = Glb()
        glb.data['materials'] = [dict(name='Corpo_Hair', alphaMode='MASK',
                                      pbrMetallicRoughness=dict(baseColorFactor=[.2, .1, .05, 1]))]
        Image.new('RGBA', (4, 4)).save(self.root / 'Corpo_Hair_base.png')
        source = actors.SourceGlb(glb.save(self.root / 'corpo.glb'))
        bank = actors.MaterialBank(set())
        layer, _, kind = actors.resolve_character_material('corpo', source, 0, 'Corpo_Hair', self.root, bank, set())
        self.assertEqual(kind, 'cutout_hair')
        self.assertGreater(bank.layer_info[layer][0], 0)

    def test_scaled_bones_keep_their_shape(self):
        source = stretched(self.root / 'pulso.glb')
        model = self.pack(source, clips=dict(alerta='Pulsar'))
        self.assertIsNone(model.clips['repouso'].stretch)
        self.assert_like_editor(model, source, 'alerta', 'Pulsar')

    def test_rigid_pieces_can_vanish_alone(self):
        glb, path = blocks(self.root / 'pecas.glb', 'Casco', 'Antena', 'Olho', scale=(1, 2, -1))
        model = self.pack(glb.save(path), [part('casco', 'Casco', ['Casco']), part('cabeca', 'Cabeça', ['Antena', 'Olho'])])
        self.assertEqual(model.parents, [-1, -1, -1])
        self.assertEqual(model.parts, {'casco': [[0, 0]], 'cabeca': [[1, 1], [2, 2]]})
        for lod in model.lods:
            self.assertEqual(set(lod.vertices['joint'][:, 0]), {0, 1, 2})
        np.testing.assert_allclose(cloud(pose(model, 'repouso', 0)),
                                   cloud([(2 * i + x, 2 * y, 0) for i in range(3) for x, y in ((0, 0), (1, 0), (0, 1))]))

    def test_piece_that_shares_bones_gets_its_own_joints(self):
        path = armed(self.root / 'armado.glb')
        raw = path.read_bytes()
        size = struct.unpack_from('<I', raw, 12)[0]
        data = json.loads(raw[20:20 + size])
        data['nodes'].append(dict(name='Capa', mesh=0, skin=0))
        data['nodes'][0]['children'].append(3)
        glb = Glb()
        glb.data, glb.binary = data, raw[28 + size:]
        model = self.pack(glb.save(path), [part('capa', 'Capa', ['Capa'])])
        cape = {joint for joint, _ in model.parts['capa']}
        joints = model.lods[0].vertices['joint'][:, 0]
        self.assertEqual(len(cape), 2)
        self.assertEqual(sum(np.isin(joints, list(cape))), 6)
        self.assertEqual(len({anchor for _, anchor in model.parts['capa']}), 1)

    def test_shapes_moved_by_a_clip_reach_the_package(self):
        glb, path = blocks(self.root / 'formas.glb', 'Corpo')
        mesh = glb.data['meshes'][0]
        mesh['extras'] = dict(targetNames=['Sobra', 'Abrir', 'Fechar', 'Inchar'])
        mesh['primitives'][0]['targets'] = [dict(POSITION=glb.add([(0, 0, z)] * 3)) for z in (9, 1, 5, 7)]
        weights = np.array([(0, 0, 0, 0), (0, 2, 0, -1)], dtype=float)
        glb.data['animations'] = [dict(name='Respirar', samplers=[
            dict(input=glb.add([0., 1.]), output=glb.add(weights.reshape(-1, 1)))],
            channels=[dict(sampler=0, target=dict(node=0, path='weights'))])]
        model = self.pack(glb.save(path), clips=dict(parado='Respirar'))
        rest = np.array([(0, 0, 0), (1, 0, 0), (0, 1, 0)])
        np.testing.assert_allclose(pose(model, 'repouso', 0), rest, atol=1e-5)
        np.testing.assert_allclose(pose(model, 'parado', -1), rest + (0, 0, 2 * 1 - 7), atol=1e-5)

        count = actors.CHANNELS + 1
        mesh['extras'] = dict(targetNames=[f'Forma {i}' for i in range(count)])
        mesh['primitives'][0]['targets'] = [dict(POSITION=glb.add([(0, 0, 1)] * 3))] * count
        glb.data['animations'][0]['samplers'][0]['output'] = glb.add(np.ones((2 * count, 1)))
        with self.assertRaisesRegex(ValueError, f'{actors.CHANNELS} por modelo'):
            self.pack(glb.save(self.root / 'demais.glb'), clips=dict(parado='Respirar'))

    def assert_t_pose(self, model):
        """Com a base em T, os braços do modelo abrem para o lado em que estão e as pernas descem."""
        names, table = actors.actor_motion.JOINTS, model.humanoid.map
        rest = np.linalg.inv([np.vstack((bind, (0, 0, 0, 1))) for bind in model.bind])
        for side, x in (('Left', 1), ('Right', -1)):
            for limb, way in ((('Shoulder', 'Elbow', 'Wrist'), (x, 0, 0)), (('Hip', 'Knee', 'Ankle'), (0, -1, 0))):
                chain = [table[names.index(side + part)] for part in limb]
                self.assertGreater(x * rest[chain[0][0], 0, 3], 0)
                for (joint, *turn), (child, *_) in zip(chain, chain[1:]):
                    bone = rest[joint, :3, :3].T @ (rest[child, :3, 3] - rest[joint, :3, 3])
                    np.testing.assert_allclose(rotation(turn) @ bone / np.linalg.norm(bone), way, atol=1e-3)

    def test_humanoid_creature_is_mapped_whatever_the_names(self):
        joints = actors.actor_motion.JOINTS
        for naming, mirrored in ((3, False), (4, False), (5, False), (6, False), (3, True)):
            with self.subTest(naming=naming, mirrored=mirrored):
                model = self.pack(person(self.root / 'gente.glb', naming, mirrored=mirrored))
                self.assertEqual({name for name, row in zip(joints, model.humanoid.map) if row[0] == actors.UNMAPPED},
                                 {'Chest', 'Chest3'})
                self.assert_t_pose(model)
                left = [model.humanoid.map[joints.index('Left' + part)][0] for part in ('Hip', 'Knee', 'Ankle')]
                self.assertEqual(list(model.humanoid.legs[0][:3]), left)
                self.assertEqual((round(model.stride, 3), list(model.clips)), (.7, ['repouso']))
                # A sola vai do calcanhar à ponta, no espaço do pé.
                np.testing.assert_allclose(model.humanoid.legs[0][3:], (0, 0, -.05, .02, 0, .1), atol=1e-6)

    def test_piece_of_a_humanoid_follows_the_body(self):
        model = self.pack(person(self.root / 'gente.glb'), [part('capa', 'Capa', ['Capa'])])
        copies = {joint for joint, _ in model.parts['capa']}
        used = {row[0] for row in model.humanoid.map} - {actors.UNMAPPED}
        self.assertFalse(copies & used)
        self.assertEqual({model.parents[joint] for joint in copies}, set(range(model.joints)) - copies)

    def test_sole_is_on_the_floor_when_the_foot_bone_only_moves_the_instep(self):
        """Lia e Nilo: medir a sola no peito do pé afundava os dois no chão."""
        rows = [(1, (.1, .02, -.05)), (1, (.1, 0, -.04)), (2, (.1, .05, 0)), (2, (.1, .06, .03)),
                (3, (.1, 0, .08)), (3, (.1, .01, .15))]
        vertices = np.zeros(len(rows), dtype=actors.VERTEX)
        vertices['joint'][:, 0], vertices['position'] = zip(*rows)
        bind = np.tile(np.eye(4), (4, 1, 1))
        bind[2, :3, 3] = -.1, -.08, 0
        floor, [sole] = actors.compute_soles(vertices, [(0, 1, 2)], [-1, 0, 1, 2], bind)
        self.assertEqual(floor, 0)
        np.testing.assert_allclose(sole, ((0, -.08, -.04), (0, -.08, .08)), atol=1e-6)

    def test_incomplete_body_is_not_humanoid(self):
        for missing in ('handl', 'toel', 'head'):
            model = self.pack(person(self.root / 'gente.glb', 4, {missing}))
            self.assertEqual(model.humanoid is None, missing in ('handl', 'head'), missing)

    def test_catalogue_people_open_their_arms(self):
        _, characters, extras = actors.load_catalog(project.CAST)
        for entry in (*characters, *(entry for entry in extras if entry['kind'] == actors.KIND_PLAYER)):
            with self.subTest(entry['id']):
                glb = actors.SourceGlb(entry['file'])
                nodes, tree, skin = glb.data['nodes'], actors.hierarchy(glb), glb.data['skins'][0]
                joints = [node for node in tree if node in skin['joints']]
                bind = []
                for node in joints:
                    world = tree[node][1].copy()
                    world[:3, :3] /= np.cbrt(np.linalg.det(world[:3, :3]))
                    bind.append(np.linalg.inv(world))
                skeleton = actors.map_skeleton([nodes[node]['name'] for node in joints],
                                               [joints.index(tree[node][0]) if tree[node][0] in joints else -1
                                                for node in joints], np.array(bind))
                self.assert_t_pose(SimpleNamespace(bind=np.array(bind)[:, :3], humanoid=SimpleNamespace(
                    map=[(joint, *turn) for joint, turn in skeleton[2]])))

    def write_catalog(self, characters):
        path = self.root / 'personagens.json'
        path.write_text(json.dumps({'characters': characters}), encoding='utf-8')
        return path

    def test_moves_like_takes_the_donor_entry(self):
        lia = {'id': 'lia', 'name': 'Lia', 'file': str(project.CAST.parent / 'Lia.glb')}
        nilo = {'id': 'nilo', 'name': 'Nilo', 'file': str(project.CAST.parent / 'Nilo.glb'),
                'moves_like': 'lia'}
        _, characters, _ = actors.load_catalog(self.write_catalog([lia, nilo]))
        self.assertIsNone(characters[0]['moves_like'])
        self.assertEqual(characters[1]['moves_like']['id'], 'lia')

    def test_moves_like_names_a_plain_character(self):
        lia = {'id': 'lia', 'name': 'Lia', 'file': str(project.CAST.parent / 'Lia.glb')}
        nilo = {'id': 'nilo', 'name': 'Nilo', 'file': str(project.CAST.parent / 'Nilo.glb')}
        cases = (
            ([lia, {**nilo, 'moves_like': 'nilo'}], 'ele mesmo'),
            ([lia, {**nilo, 'moves_like': 'mara'}], 'não está em'),
            ([{**lia, 'moves_like': 'nilo'}, {**nilo, 'moves_like': 'lia'}], 'também usa'),
        )
        for characters, reason in cases:
            with self.subTest(reason), self.assertRaisesRegex(ValueError, reason):
                actors.load_catalog(self.write_catalog(characters))

    def test_part_without_body_is_refused(self):
        path = armed(self.root / 'armado.glb')
        for broken, reason in ((part('asa', 'Asa'), 'não tem malha nem osso'),
                               (part('asa', 'Asa', ['Pena']), 'a malha "Pena"'),
                               (part('asa', 'Asa', bones=['Rádio']), 'o osso "Rádio"')):
            with self.subTest(reason), self.assertRaisesRegex(ValueError, reason):
                self.pack(path, [broken])

    def test_missing_clip_is_refused(self):
        with self.assertRaisesRegex(ValueError, '"Voar" não existe'):
            self.pack(armed(self.root / 'armado.glb'), clips=dict(andar='Voar'))

    def test_species_without_model_is_an_empty_body(self):
        model = self.pack('')
        self.assertEqual((model.id, model.joints, len(model.lods[0].vertices)), ('bicho', 0, 0))

    def test_catalogue_creature_is_the_published_species(self):
        _, _, extras = actors.load_catalog(project.CAST)
        for entry in extras:
            if entry['kind'] == actors.KIND_CREATURE:
                output = self.root / 'catalogo.vig'
                actors.pack_species(entry['species'], output)
                [model] = Package(output).models
                self.assertEqual((model.id, model.humanoid), (entry['id'], None))
                self.assertEqual(list(model.parts), [item['id'] for item in entry['species']['corpo']['partes']])


def sampled(skeleton, frames=4):
    """Quadros de um clipe no formato de sample_resident_clips: repouso com giros suaves e a raiz subindo."""
    parents = np.asarray(skeleton.parents)
    out = np.zeros((frames, len(parents), 7))
    for f in range(frames):
        angle = .3 * np.sin(f + np.arange(len(parents)))
        spin = np.zeros((len(parents), 4))
        spin[:, 2], spin[:, 3] = np.sin(angle / 2), np.cos(angle / 2)
        out[f, :, :3] = skeleton.rest[:, :3] * skeleton.scale
        out[f, parents == -1, :3] += skeleton.trans + (0, .02 * np.sin(f), 0)
        out[f, :, 3:] = actor_motion._quat_product(skeleton.rest[:, 3:7], spin)
    return out


def joints_world(parents, frames):
    """Posição de cada junta no mundo, quadro a quadro, pela cadeia de pais."""
    turns, local = actors._rotations(frames[:, :, 3:7]), frames[:, :, :3].astype(np.float64)
    origin, world = np.zeros(local.shape), np.zeros(turns.shape)
    for j, parent in enumerate(parents):
        if parent < 0:
            origin[:, j], world[:, j] = local[:, j], turns[:, j]
        else:
            origin[:, j] = origin[:, parent] + np.einsum('fab,fb->fa', world[:, parent], local[:, j])
            world[:, j] = world[:, parent] @ turns[:, j]
    return origin


def bone_directions(parents, origin):
    """Direção unitária de cada osso, do pai para o filho, quadro a quadro."""
    pairs = [(j, parent) for j, parent in enumerate(parents) if parent >= 0]
    bones = np.stack([origin[:, j] - origin[:, parent] for j, parent in pairs], axis=1)
    return bones / np.linalg.norm(bones, axis=2, keepdims=True)


class BorrowCase(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def skeleton(self, name, naming):
        path = person(self.root / name, naming)
        return actors.read_skeleton(actors.SourceGlb(path), name, path)

    def test_same_body_gives_back_the_donor_pose(self):
        donor, body = self.skeleton('doador.glb', 3), self.skeleton('igual.glb', 3)
        frames = sampled(donor)
        [(_, moved, _)] = actors.borrow_clips([(1., frames, True)], donor, body)
        np.testing.assert_allclose(joints_world(body.parents, moved), joints_world(donor.parents, frames), atol=1e-3)

    def test_other_names_with_the_same_proportions_bend_the_same_way(self):
        donor, body = self.skeleton('doador.glb', 3), self.skeleton('corpo.glb', 5)
        self.assertNotEqual(donor.names, body.names)
        frames = sampled(donor)
        [(_, moved, _)] = actors.borrow_clips([(1., frames, True)], donor, body)
        np.testing.assert_allclose(bone_directions(body.parents, joints_world(body.parents, moved)),
                                   bone_directions(donor.parents, joints_world(donor.parents, frames)), atol=1e-3)


def hand_glb(path):
    """Arma com o nó 'Arma' e, filho dele, o 'Gatilho'; os dois usam o mesmo material."""
    glb = Glb()
    glb.data['materials'] = [dict(name='Metal')]
    glb.data['meshes'] = [dict(primitives=[dict(material=0, attributes=dict(
        POSITION=glb.add([(0, 0, 0), (1, 0, 0), (0, 1, 0)]), NORMAL=glb.add([(0, 0, 1)] * 3),
        TEXCOORD_0=glb.add([(0, 0), (1, 0), (0, 1)])))])]
    glb.data['nodes'] = [dict(name='Arma', mesh=0, children=[1]),
                         dict(name='Gatilho', mesh=0, translation=[0, .1, 0])]
    return glb.save(path)


def held_item(path, **fields):
    item = dict(id='espada', name='Espada', file=str(path), node='Arma', hand='right', at=[.1, .2, .3],
                grip=[0, 0, .05], palm=[0, 0, 1], fingers=[0, 1, 0], close=.8)
    return item | fields


class HeldCase(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def write_held(self, *items):
        path = self.root / 'personagens.json'
        path.write_text(json.dumps({'held': list(items)}), encoding='utf-8')
        return path

    def test_hand_node_and_grip_are_checked(self):
        path = hand_glb(self.root / 'arma.glb')
        cases = (
            (held_item(path, hand='middle'), "'hand' deve ser"),
            (held_item(path, node='Mao'), 'não está em'),
            (held_item(path, close=1.5), "'close' deve ser número de 0 a 1"),
            (held_item(path, palm=[0, 0, 0]), "'palm' não pode ser nulo"),
        )
        for item, reason in cases:
            with self.subTest(reason), self.assertRaisesRegex(ValueError, reason):
                actors.load_held(self.write_held(item), set())

    def test_held_item_goes_into_the_package_and_back(self):
        path = hand_glb(self.root / 'arma.glb')
        other = dict(grip=[0, .02, 0], palm=[1, 0, 0], fingers=[0, 0, 1], close=.3)
        [entry] = actors.load_held(self.write_held(held_item(path, other=other)), set())
        with mock.patch.object(actors, 'resolve_character_material', return_value=(0, None, 'metal')):
            model = actors.held(entry, None, set())
        tile = np.zeros(actors.bake.texture_bytes(actors.TILE, actors.TILE), dtype=np.uint8)
        output = self.root / 'arma.vig'
        actors.write_package(output, [model], [(tile, tile)], [(0, 0, 0, 0)])
        [back] = Package(output).models
        self.assertEqual((back.kind, back.id, back.name, back.joints, back.humanoid, back.clips),
                         (actors.KIND_HELD, 'espada', 'Espada', 1, None, {}))
        self.assertTrue(back.held.right)
        np.testing.assert_allclose(back.held.at, (.1, .2, .3), atol=1e-6)
        np.testing.assert_allclose(back.held.grips, [[0, 0, .05, 0, 0, 1, 0, 1, 0, .8],
                                                     [0, .02, 0, 1, 0, 0, 0, 0, 1, .3]], atol=1e-6)


class SilentBodyCase(unittest.TestCase):
    def test_body_without_clips_stands_in_rest(self):
        rest = np.array([[0, 0, 0, 0, 0, 0, 1], [0, 1, 0, 0, 0, 0, 1]], dtype=np.float64)
        with TemporaryDirectory() as folder:
            clips = actors.sample_resident_clips('', Path(folder), ['Hips', 'Spine'], [-1, 0], rest,
                                                 1., np.zeros(3), set())
        [(name, duration, frames, loop)] = clips
        self.assertEqual((name, duration, loop, frames.shape), ('repouso', 1., True, (2, 2, 7)))
        np.testing.assert_allclose(frames[:, 1, :3], [[0, 1, 0], [0, 1, 0]])


class FaceReliefCase(unittest.TestCase):
    def test_each_zone_reaches_its_own_place(self):
        places = np.array([(0, 1.8, 0), (.27, .8, 0), (1.98, 0, 0), (1.1, -2, 0)], dtype=np.float32)
        self.assertEqual(list(face_relief.weights(places).argmax(axis=1)), [0, 1, 2, 3])

    def test_weights_are_symmetric_in_x(self):
        left = face_relief.weights(np.array([(-1.1, -2, 0)], dtype=np.float32))
        right = face_relief.weights(np.array([(1.1, -2, 0)], dtype=np.float32))
        np.testing.assert_allclose(left, right)

    def test_forehead_fold_is_deeper_on_its_line_than_away_from_it(self):
        size = 96
        xs, ys = np.meshgrid(np.linspace(-2.5, 2.5, 41), np.linspace(-2.5, 2.5, 41))
        position = np.stack((xs.ravel(), ys.ravel(), np.zeros(xs.size)), axis=1).astype(np.float32)
        uv = np.stack(((xs.ravel() + 2.5) / 5, (ys.ravel() + 2.5) / 5), axis=1).astype(np.float32)
        index = np.arange(41 * 41).reshape(41, 41)
        a, b = index[:-1, :-1].ravel(), index[:-1, 1:].ravel()
        c, d = index[1:, :-1].ravel(), index[1:, 1:].ravel()
        faces = np.concatenate((np.stack((a, b, d), axis=1), np.stack((a, d, c), axis=1)))
        folds, _ = face_relief.relief(position, uv, faces, np.zeros(3), 1.0, size)

        def at(x, y):
            col = int(round((x + 2.5) / 5 * size - .5))
            row = int(round((y + 2.5) / 5 * size - .5))
            return folds[row, col]

        self.assertLess(at(0, 1.8), at(0, -1.0) - .05)


class MouthCase(unittest.TestCase):
    def test_only_the_strip_between_the_lips_is_cut(self):
        # Três faixas de pele: lábio de cima, a tira que os emenda e lábio de baixo; só o de baixo desce.
        across = np.linspace(-.02, .02, 9)
        heights = (.02, .001, -.001, -.02)
        position = np.array([(x, y, 0.) for y in heights for x in across])
        dropped = np.where(position[:, 1:2] < 0, (0., -.04, 0.), (0., 0., 0.))
        faces = mouth_inside.grid(4, 9)
        neck = np.array([(0, -.09, 0.), (.01, -.09, 0.), (0, -.10, 0.)])
        position = np.concatenate((position, neck))
        dropped = np.concatenate((dropped, ((0, 0, 0), (0, 0, 0), (0, -.04, 0))))
        faces = np.concatenate((faces, [[36, 38, 37]]))
        kept, rim = mouth_inside.open_lips(position, faces, dropped, (0., -.001, 0.), .03)
        self.assertEqual(len(faces) - len(kept), 16)
        self.assertEqual(sorted(np.unique(position[rim][..., 1]).tolist()), [-.001, .001])
        self.assertEqual(len(rim), 16)

    def test_mouth_without_joined_lips_keeps_its_original_faces(self):
        # Os lábios já são duas malhas separadas. A de baixo move inteira com o queixo.
        position = np.array([(-.02, .001, 0.), (.02, .001, 0.), (0., .02, 0.),
                             (-.02, -.001, 0.), (.02, -.001, 0.), (0., -.02, 0.)])
        faces = np.array([[0, 1, 2], [3, 5, 4]], dtype=np.int32)
        dropped = np.where(position[:, 1:2] < 0, (0., -.04, 0.), 0.)
        kept, rim = mouth_inside.open_lips(position, faces, dropped, (0., -.001, 0.), .04)
        np.testing.assert_array_equal(kept, faces)
        self.assertEqual(rim.shape, (0, 2))

    def test_lower_teeth_follow_the_jaw_and_stay_below_the_upper(self):
        lip, corner = np.array((0., 1.5, .12)), np.array((mouth_inside.HALF_MOUTH, 1.5, .105))
        drop = np.array((0., -.04, -.018))
        parts = mouth_inside.build(lip, corner)
        self.assertEqual({part[4] for part in parts}, {True, False})
        for place, _, _, _, lower in parts:
            if lower:
                front = place[place[:, 2] > lip[2] - .02]
                self.assertTrue(np.all(mouth_inside.jaw(front, lip, drop)[:, 1] < -.02))
        np.testing.assert_allclose(mouth_inside.jaw(lip[None], lip, drop)[0], drop, atol=1e-9)


class SteadyHeadCase(unittest.TestCase):
    def test_head_sways_less_against_the_torso_and_torso_stays(self):
        t = np.arange(30) / 30 * 2 * np.pi
        frames = np.zeros((30, 3, 7), dtype=np.float32)
        frames[:, :, 6] = 1.0
        for joint, angle in ((1, np.deg2rad(15) * np.sin(t)), (2, np.deg2rad(40) * np.sin(2 * t + .9))):
            frames[:, joint, 3] = np.sin(angle / 2)
            frames[:, joint, 6] = np.cos(angle / 2)

        def swing(f):
            product = actor_motion._quat_product(f[:, 1, 3:7].astype(np.float64), f[:, 2, 3:7].astype(np.float64))
            angle = 2 * np.arctan2(product[:, 0], product[:, 3])
            return angle.max() - angle.min()

        before, torso = swing(frames), frames[:, 1].copy()
        actor_motion._steady_head(frames, [-1, 0, 1], 2)
        self.assertLess(swing(frames), .4 * before)
        np.testing.assert_array_equal(frames[:, 1], torso)


if __name__ == '__main__':
    unittest.main()
