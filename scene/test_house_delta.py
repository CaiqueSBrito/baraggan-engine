"""Uma mudança de lote não pode trocar a iluminação dos vizinhos, inclusive depois de reabrir."""
from pathlib import Path
from types import SimpleNamespace
import unittest

import numpy as np

import atlas
import regional
import world_delta


def volume(value, height):
    return np.full((4, 6, 2, height, 2), value, '<u4')


def packet(keys, height, fields):
    housing = dict(order=keys, grid=[2*len(keys), height, 2],
                   volumes=[[8*i, 0, 2*i, 2, 2] for i in range(len(keys))])
    meta = dict(housing=housing, terrain=[], removed=[], sectors=0)
    doc = SimpleNamespace(world={})
    index = dict(layers=[])
    return regional._encode(meta, [], index, (), {}, doc, doc, fields, {}, atlas.Atlas(index))[:2]


class HouseDeltaTests(unittest.TestCase):
    def test_removing_tallest_house_preserves_the_other_field_after_reopening(self):
        old, binary = packet(['A', 'B'], 8, {'A': volume(11, 8), 'B': volume(22, 8)})
        new, _ = packet(['B'], 4, {})
        saved = world_delta.light_fields(old, binary)
        fields = {}
        regional._lights(world_delta.Base(Path(), {}, saved), old['housing'], new['housing'], fields)
        new, data = packet(['B'], 4, fields)
        result, parts = world_delta.overlay(old, binary, new, data)
        reopened = world_delta.light_fields(result, b''.join(parts))
        self.assertEqual(set(reopened), {'B'})
        self.assertEqual(reopened['B'], volume(22, 4).tobytes())

    def test_successive_changes_replace_one_volume_and_keep_the_other(self):
        old, binary = packet(['A', 'B'], 6, {'A': volume(1, 6), 'B': volume(2, 4)})
        for value in (3, 4):
            new, data = packet(['A', 'B'], 6, {'A': volume(value, 6)})
            old, parts = world_delta.overlay(old, binary, new, data)
            binary = b''.join(parts)
        reopened = world_delta.light_fields(old, binary)
        self.assertEqual(reopened['A'], volume(4, 6).tobytes())
        self.assertEqual(reopened['B'], volume(2, 4).tobytes())
        self.assertEqual(len(binary), volume(0, 10).nbytes)
        with self.assertRaisesRegex(ValueError, 'truncado'):
            world_delta.light_fields(old, binary[:-1])
