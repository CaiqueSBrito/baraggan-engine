"""Base de movimento: o que o motor lê tem de reproduzir a captura, e a tabela de perfis, recusar o que ele recusa."""
from copy import deepcopy
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest

import numpy as np

import motion_base as base

JOINTS, PARENTS = base.JOINTS, base.PARENTS


class Package:
    """Leitura de um movimento.vig pelo formato combinado com o motor."""

    def __init__(self, path):
        self.raw, self.at = Path(path).read_bytes(), 0
        magic, version, self.rate, joints, styles, clips, frames, features = self.take('4sIf5I')
        assert (magic, version, joints, features) == (b'VMOT', 2, len(JOINTS), 27)
        self.parents = self.block('<i4', joints)
        self.offsets = self.block('<f4', joints, 3)
        self.mean, self.deviation = self.block('<f4', 27), self.block('<f4', 27)
        self.ankle, = self.take('f')
        self.styles = [(self.text(), self.text(), self.text(), self.take('B')[0]) for _ in range(styles)]
        self.clips = self.block('<u4', clips, 3)
        self.features = self.block('<f4', frames, 27)
        self.rotations = self.block('<u2', frames, joints, 3)
        self.hips = self.block('<i2', frames, 3)
        self.root = self.block('<f4', frames, 3)
        self.contact = self.block('u1', frames, 2)
        self.gait = self.block('u1', frames)
        size, = self.take('I')
        self.profiles = json.loads(self.raw[self.at:])
        assert self.at + size == len(self.raw)

    def take(self, fmt):
        values = struct.unpack_from('<' + fmt, self.raw, self.at)
        self.at += struct.calcsize('<' + fmt)
        return values

    def block(self, dtype, *shape):
        values = np.frombuffer(self.raw, dtype=dtype, count=int(np.prod(shape)), offset=self.at).reshape(shape)
        self.at += values.nbytes
        return values

    def text(self):
        size, = self.take('H')
        self.at += size
        return self.raw[self.at - size:self.at].decode('utf-8')

    def body(self, first, count):
        """Giros e posições das juntas no espaço da raiz."""
        turns = matrices(base.decode_rot(self.rotations[first:first + count]))
        return base._forward(turns, self.hips[first:first + count] / 10000., self.offsets)

    def walked(self, first, count):
        """Giro e lugar da raiz no mundo, somando as velocidades gravadas."""
        root = self.root[first:first + count].astype(np.float64)
        middle = (root[1:] + root[:-1]) / 2 / self.rate
        yaw = np.concatenate(([0], np.cumsum(middle[:, 2])))
        half = (yaw[1:] + yaw[:-1]) / 2
        step = np.stack((middle[:, 0] * np.cos(half) + middle[:, 1] * np.sin(half),
                         middle[:, 1] * np.cos(half) - middle[:, 0] * np.sin(half)), axis=1)
        return yaw, np.concatenate((np.zeros((1, 2)), np.cumsum(step, axis=0)))


def matrices(q):
    x, y, z, w = np.moveaxis(np.asarray(q, dtype=np.float64), -1, 0)
    return np.stack((1 - 2 * (y*y + z*z), 2 * (x*y - z*w), 2 * (x*z + y*w),
                     2 * (x*y + z*w), 1 - 2 * (x*x + z*z), 2 * (y*z - x*w),
                     2 * (x*z - y*w), 2 * (y*z + x*w), 1 - 2 * (x*x + y*y)), axis=-1).reshape(*x.shape, 3, 3)


def slip(points, contact, rate):
    """Velocidade horizontal (m/s) do ponto mais baixo do pé enquanto ele está apoiado.
    `points`: quadros, pontos do pé e xyz, no mundo."""
    low = np.argmin(points[:-1, :, 1], axis=1)[:, None, None]
    moved = np.take_along_axis(np.diff(points, axis=0), low, axis=1)[:, 0, [0, 2]]
    return np.linalg.norm(moved, axis=1)[(contact[1:] > 0) & (contact[:-1] > 0)] * rate


class PackageCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with TemporaryDirectory() as folder:
            base.pack(Path(folder) / 'movimento.vig')
            cls.package = Package(Path(folder) / 'movimento.vig')

    def test_clips_cover_every_frame_once(self):
        package = self.package
        self.assertEqual([row[0] for row in package.styles], [style['id'] for style in base.styles()])
        self.assertEqual(package.clips[0, 1], 0)
        np.testing.assert_array_equal(package.clips[1:, 1], package.clips[:-1, 1] + package.clips[:-1, 2])
        self.assertEqual(package.clips[-1, 1] + package.clips[-1, 2], len(package.gait))
        self.assertEqual(package.profiles, base.catalog())

    def test_supported_foot_stays_where_it_stepped(self):
        """Errar um sinal do giro, da velocidade ou das juntas faria o pé apoiado correr com o corpo."""
        package = self.package
        for name in ('Neutral', 'Rushed', 'LimpLeft'):
            style = [row[0] for row in package.styles].index(name)
            slips = []
            for _, first, count in package.clips[package.clips[:, 0] == style][::4]:
                if not (package.gait[first:first + count] == 1).any():
                    continue
                _, at = package.body(first, count)
                yaw, place = package.walked(first, count)
                c, s = np.cos(yaw)[:, None], np.sin(yaw)[:, None]
                world = np.stack((at[..., 0] * c + at[..., 2] * s + place[:, :1], at[..., 1],
                                  at[..., 2] * c - at[..., 0] * s + place[:, 1:]), axis=-1)
                for foot, side in enumerate(('Left', 'Right')):
                    pair = [JOINTS.index(side + 'Ankle'), JOINTS.index(side + 'Toe')]
                    slips.append(slip(world[:, pair], package.contact[first:first + count, foot], package.rate))
            self.assertLess(np.median(np.concatenate(slips)), .1, name)

    def test_features_describe_the_pose(self):
        package = self.package
        _, first, count = package.clips[0]
        _, at = package.body(first, count)
        raw = package.features[first:first + count] * package.deviation + package.mean
        for start, joint in ((0, 'LeftAnkle'), (3, 'RightAnkle')):
            np.testing.assert_allclose(raw[:, start:start + 3], at[:, JOINTS.index(joint)], atol=.005)

    def test_walking_never_leaves_the_ground(self):
        """O motor escolhe por andar: trote rotulado como passo faria o corpo saltitar devagar."""
        package = self.package
        for style, first, count in package.clips:
            gait = package.gait[first:first + count]
            air = (package.contact[first:first + count] == 0).all(axis=1)
            longest = max((b - a for a, b in base._runs(air & (gait == 1))), default=0)
            self.assertLessEqual(longest, 2, (package.styles[style][0], int(first)))


class MathCase(unittest.TestCase):
    def test_packed_rotation_comes_back(self):
        q = np.random.default_rng(7).normal(size=(4000, 4))
        q[:4] = np.eye(4)
        q /= np.linalg.norm(q, axis=1, keepdims=True)
        dot = np.abs(np.sum(base.decode_rot(base.encode_rot(q)) * q, axis=1))
        self.assertLess(np.degrees(2 * np.arccos(np.clip(dot, 0, 1))).max(), .02)

    def test_mirrored_features_are_the_features_of_the_mirrored_motion(self):
        rng = np.random.default_rng(3)
        mate = [JOINTS.index(name.replace('Left', '#').replace('Right', 'Left').replace('#', 'Right')) for name in JOINTS]
        offsets = rng.normal(size=(len(JOINTS), 3)) * .2
        flip = np.diag((-1., 1., 1.))
        offsets = (offsets + offsets[mate] @ flip) / 2
        offsets[[JOINTS.index(name) for name in ('LeftHip', 'LeftShoulder')], 0] = .15
        offsets[[JOINTS.index(name) for name in ('RightHip', 'RightShoulder')], 0] = -.15
        t = np.arange(90)[:, None] / base.FPS
        swing = np.sin(t * rng.uniform(1, 4, len(JOINTS)) + rng.uniform(0, 6, len(JOINTS))) * .3
        turns = base._axis('X', swing) @ base._axis('Y', swing[:, ::-1] * .5)
        root = np.column_stack((.3 * t, 1 + 0 * t, t * t * .4))
        tilt = {base.NECK: .1, base.HEAD: 0.}
        one = base._piece(turns, root, offsets, 'FW', tilt)
        two = base._piece(flip @ turns[:, mate] @ flip, root @ flip, offsets, 'FW', tilt)
        np.testing.assert_allclose(two['feat'], base.mirror_features(one['feat']), atol=1e-9)
        np.testing.assert_array_equal(two['contact'], one['contact'][:, ::-1])
        np.testing.assert_allclose(two['root'], one['root'] * (-1, 1, -1), atol=1e-9)


class ProfileCase(unittest.TestCase):
    def setUp(self):
        self.table = base.catalog()

    def test_own_profile_only_replaces_what_it_says(self):
        standard = self.table['*']
        table = base.overlay(self.table, {'nilo': {'styles': {'walk': ['Old']}, 'weights': {'feet': 2}}})
        found = base.effective(table, 'npc_7', 'nilo')
        self.assertEqual(found['styles'], standard['styles'] | {'walk': ['Old']})
        self.assertEqual(found['weights'], standard['weights'] | {'feet': 2})
        self.assertEqual(found['depth'], standard['depth'])
        self.assertEqual(base.effective(table, 'npc_7', 'mara'), standard)

    def test_instance_inherits_from_its_model(self):
        table = base.overlay(self.table, {'nilo': {'styles': {'walk': ['Old'], 'run': ['Neutral']}, 'depth': .1},
                                          'npc_7': {'styles': {'walk': ['Depressed']}}})
        before = deepcopy(table)
        found = base.effective(table, 'npc_7', 'nilo')
        self.assertEqual(found['styles'], self.table['*']['styles'] | {'walk': ['Depressed'], 'run': ['Neutral']})
        self.assertEqual((found['depth'], found['rate']), (.1, self.table['*']['rate']))
        self.assertEqual(table, before)

    def test_change_leaves_the_original_and_can_be_undone(self):
        before = deepcopy(self.table)
        changed = base.change(self.table, 'mara', 'styles', {'walk': ['Depressed']})
        self.assertEqual(changed['mara'], {'styles': {'walk': ['Depressed']}})
        self.assertEqual(base.change(changed, 'mara', 'styles', {'walk': None}), before)
        self.assertEqual(base.change(changed, 'mara', 'styles', None), before)
        self.assertEqual(self.table, before)

    def test_draft_without_the_standard_profile_is_enough(self):
        base.validate({'mara': {'depth': .1}})
        base.validate({'*': {'rate': [1, 1]}, 'bane': None})
        base.validate({'bane': {'styles': {'limp': []}}})

    def test_refusal_names_the_profile_and_the_field(self):
        for field, value, place in (
                ('styles', {'walk': ['Zumbi']}, 'styles.walk'), ('styles', {'walk': []}, 'styles.walk'),
                ('styles', {'limp': 'Old'}, 'styles.limp'), ('styles', {'voar': ['Old']}, 'styles.voar'),
                ('speeds', {'walk': 3}, 'speeds'), ('speeds', {'run': 'x'}, 'speeds.run'),
                ('rate', [1.1, 1.2], 'rate'), ('rate', 1, 'rate'), ('depth', .6, 'depth'), ('depth', True, 'depth'),
                ('weights', {'feet': -1}, 'weights'), ('weights', {'nariz': 1}, 'weights'), ('altura', 1, 'altura')):
            with self.subTest(field=field, value=value), \
                    self.assertRaisesRegex(ValueError, f'"mara", campo "{place}"'):
                base.validate({'mara': {field: value}})
        with self.assertRaisesRegex(ValueError, 'padrão'):
            base.validate({'*': None})
        with self.assertRaisesRegex(ValueError, '"mara"'):
            base.validate({'mara': 5})


if __name__ == '__main__':
    unittest.main()
