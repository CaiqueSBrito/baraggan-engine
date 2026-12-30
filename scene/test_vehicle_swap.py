"""Troca da malha residente do veículo: o que a pede e como o VG10 é reescrito, sem GPU nem preparo."""
from pathlib import Path
import struct
import tempfile
import unittest
from unittest import mock

import numpy as np

import bake
import project
import vehicle
import vehicle_swap
import vehicle_visual

_SMALL = dict(LAYER_BYTES=8, THUMBNAIL_BYTES=4, texture_bytes=lambda width, height: 6)


def _triangle(x, motion=0, layer=0):
    mesh = bake.make_mesh(np.array([[x, 0, 0], [x, 0, 1], [x+1, 0, 0]], float), np.tile([0., 1., 0.], (3, 1)),
                          np.zeros((3, 2)), layer, 1., [[0, 1, 2]])
    mesh.vertices.view(np.uint8)[:, 55] = motion
    return mesh


class ShapeTest(unittest.TestCase):
    def test_only_what_reaches_the_mesh_changes_the_shape(self):
        door = vehicle.Part('porta', 'porta_motorista', (1, 1, 0), (0, 1, 0), 1.)
        truck = vehicle.Vehicle('v.glb', (2, 0, 0), (0, 0), (2, 1), 0, 2, frozenset(), (door,), dict(mass=1))
        with tempfile.TemporaryDirectory() as folder, mock.patch.object(project, 'MODELS', Path(folder)):
            model = Path(folder) / 'v.glb'
            model.write_bytes(b'um')
            before = vehicle_visual.shape(truck, (10, 0, 0))
            tuned = truck.__class__(**dict(vars(truck), top=3, driving=dict(mass=2), parts=(
                vehicle.Part('porta', 'porta_motorista', (0, 0, 0), (1, 0, 0), .5),)))
            self.assertEqual(vehicle_visual.shape(tuned, (10, 0, 0)), before)
            self.assertNotEqual(vehicle_visual.shape(truck, (11, 0, 0)), before)
            model.write_bytes(b'dois')
            self.assertNotEqual(vehicle_visual.shape(truck, (10, 0, 0)), before)


class SpliceTest(unittest.TestCase):
    def test_keeps_the_anchor_and_every_section_around_the_new_vehicle(self):
        anchor, truck, glass = _triangle(0), _triangle(10, vehicle.RIG), _triangle(20)
        solid = bake.join_meshes([anchor, truck])
        # Uma camada residente, uma sob demanda, sem corpos nem ambientes e grade de luz 2x2x2.
        header = bake.HEADER.pack(bake.MAGIC, 9, 9, 6, 2, 1024, *(0,)*19, 0, 2, 2, 2, 2, 1, 0, 0, 0, 0, 0)
        batches = bake.draw_batches([anchor, truck], (), 0)
        fixed = b'L' * 768 + b'P' * 18
        with mock.patch.multiple(bake, **_SMALL), tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / 'casa.vig'
            source.write_bytes(b''.join((
                header, b'c' * 52, batches, b'NAV!', solid.vertices.tobytes(), glass.vertices.tobytes(),
                solid.indices.tobytes(), (glass.indices + np.uint32(6)).astype('<u4').tobytes(),
                b'R' * 16, b'b' * 4, b'n' * 4, fixed, b'B' * 8 + b'N' * 8)))
            replacement = bake.join_meshes([_triangle(30, vehicle.RIG), _triangle(40, vehicle.RIG+1, 2)])
            parts = [bake.Mesh(replacement.vertices[:3], replacement.indices[:3]),
                     bake.Mesh(replacement.vertices[3:], replacement.indices[:3])]
            pages = {1: (b'1' * 8, b'2' * 8), 2: (b'3' * 8, b'4' * 8)}
            out = Path(folder) / 'novo.vig'
            with out.open('wb') as file:
                layers = vehicle_swap._splice(source, file, parts, [], {}, ['a', 'b', 'c'], {1}, pages.__getitem__)
            data = out.read_bytes()

        self.assertEqual(layers, 2)
        head = bake.HEADER.unpack_from(data)
        self.assertEqual(head[1:5], (9, 9, 9, 3))
        self.assertEqual(head[26], 3)
        at = bake.HEADER.size + 52
        self.assertEqual(data[at:at+40], batches[:40])
        rows = list(struct.iter_unpack('<6f4I', data[at:at+120]))
        self.assertEqual([row[6:9] for row in rows], [(3, 0, 0), (6, vehicle.RIG, 0), (9, vehicle.RIG+1, 2)])
        at += 120
        self.assertEqual(data[at:at+4], b'NAV!')
        at += 4
        self.assertEqual(data[at:at+180], anchor.vertices.tobytes())
        at += 9*60
        np.testing.assert_array_equal(np.frombuffer(data, '<u4', 9, at), np.arange(9))
        self.assertEqual(data[at+36:], b''.join((
            b'R' * 16, b'1' * 4, b'3' * 4, b'2' * 4, b'4' * 4, fixed, b'1' * 8 + b'2' * 8 + b'3' * 8 + b'4' * 8)))


if __name__ == '__main__':
    unittest.main()
