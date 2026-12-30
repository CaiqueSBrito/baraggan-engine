from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from actors import SourceGlb
from animation_thumbnail import build
from test_species import Glb


class AnimationThumbnailTests(unittest.TestCase):
    def source(self, kind, interpolation, keys):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        path = Path(temp.name) / 'pose.glb'
        fixture = Glb()
        fixture.data['nodes'] = [
            dict(name='Mão', translation=[1, 0, 0]),
            dict(name='Braço', children=[0]),
        ]
        fixture.data['scenes'] = [dict(nodes=[1])]
        fixture.data['skins'] = [dict(joints=[1, 0])]
        fixture.data['animations'] = [dict(
            name='Gesto',
            samplers=[dict(input=fixture.add([(1,), (3,)]), output=fixture.add(keys),
                           interpolation=interpolation)],
            channels=[dict(sampler=0, target=dict(node=1, path=kind))],
        )]
        fixture.save(path)
        return SourceGlb(path)

    def test_reverse_and_trim_use_source_time_and_inherit_parent_rotation(self):
        source = self.source('rotation', 'LINEAR', [(0, 0, 0, 1), (0, 0, 1, 0)])
        preview = build(source, 'Gesto', start=2, stop=3, speed=2, reverse=True, loop=True)
        self.assertEqual(preview['parents'], [-1, 0])
        arm, hand = preview['frames'][0]
        self.assertEqual(arm, [0, 0, 0])
        self.assertEqual(hand, [-1, 0, 0])
        _, hand = preview['frames'][-1]
        self.assertAlmostEqual(hand[0], 0)
        self.assertAlmostEqual(hand[1], 1)
        self.assertEqual(preview['duration'], .5)
        self.assertTrue(preview['loop'])

    def test_cubic_tangent_respects_distance_between_keys(self):
        source = self.source('translation', 'CUBICSPLINE', [
            (0, 0, 0), (0, 0, 0), (2, 0, 0),
            (0, 0, 0), (0, 0, 0), (0, 0, 0),
        ])
        preview = build(source, 'Gesto', start=1, stop=3)
        arm, hand = preview['frames'][len(preview['frames']) // 2]
        self.assertEqual(arm, [.5, 0, 0])
        self.assertEqual(hand, [1.5, 0, 0])
