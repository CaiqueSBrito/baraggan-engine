"""Pacote de uma espécie: o que o motor lê tem de mover e perder as mesmas peças que o editor mostra."""
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest

import numpy as np

import actors
import species_mesh
import species_schema as schema
from test_species import Glb, armed, part


class Package:
    """Leitura de um VACT v5 pelo formato descrito em actors.py."""

    def __init__(self, path):
        self.raw, self.at = path.read_bytes(), 0
        magic, version, count, layers = self.take('4s3I')
        assert (magic, version) == (b'VACT', 5)
        self.looks = [self.take('4B') for _ in range(layers)]
        self.models = [self.model() for _ in range(count)]
        self.tiles = self.block('u1', 2, layers, actors.TILE, actors.TILE, 4)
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
        m.parents, m.bind, m.humanoid, m.stride, m.parts, m.clips = [], [], None, 0, {}, {}
        for _ in range(m.joints):
            m.parents.append(self.take('i'))
            m.bind.append(self.block('<f4', 4, 3).T)
        if m.joints and m.kind != actors.KIND_CREATURE:
            m.humanoid = self.take('4I'), [self.take('3I6f') for _ in range(2)]
        elif m.joints:
            m.stride, count = self.take('fI')
            m.parts = {self.text(): self.block('u1', self.take('I'), 2).tolist() for _ in range(count)}
        for _ in range(self.take('I') if m.joints else 0):
            name = self.text()
            frames, flags, duration, stride = self.take('2I2f')
            m.clips[name] = SimpleNamespace(
                loop=bool(flags & 1), duration=duration, stride=stride,
                frames=self.block('<f4', frames, m.joints, 7),
                contact=self.block('<f4', frames, 2) if flags & 2 else None,
                stretch=self.block('<f4', frames, m.joints, 6) if flags & 4 else None,
                expression=self.block('<f4', frames, 3) if flags & 8 else None)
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

        output = glb.data['animations'][0]['samplers'][0]
        output['output'] = glb.add(np.ones((8, 1)))
        with self.assertRaisesRegex(ValueError, 'três por modelo'):
            self.pack(glb.save(self.root / 'demais.glb'), clips=dict(parado='Respirar'))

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
        _, _, extras = actors.load_catalog(actors.DEFAULT_CATALOG, actors.DEFAULT_CATALOG.parent)
        for entry in extras:
            if entry['kind'] == actors.KIND_CREATURE:
                output = self.root / 'catalogo.vig'
                actors.pack_species(entry['species'], output)
                [model] = Package(output).models
                self.assertEqual(model.id, entry['id'])
                self.assertEqual(list(model.parts), [item['id'] for item in entry['species']['corpo']['partes']])


if __name__ == '__main__':
    unittest.main()
