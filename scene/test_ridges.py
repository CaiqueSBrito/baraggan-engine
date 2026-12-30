"""Certificado sobre a geometria assada: não sobre a caixa da região."""
import io
import struct
import unittest

import numpy as np

import bake
import sectors


def hill():
    z, x = np.mgrid[0:33, 0:33]
    vertices = np.zeros((x.size, 15), dtype='<f4')
    vertices[:, 0] = x.ravel()
    vertices[:, 1] = np.maximum(0, 12-np.abs(x-16)).ravel()
    vertices[:, 2] = z.ravel()
    a = (z[:-1, :-1]*33+x[:-1, :-1]).ravel()
    triangles = np.column_stack((a, a+33, a+1, a+34, a+1, a+33))
    return bake.Mesh(vertices, triangles.astype('<u4').ravel())


class Ridges(unittest.TestCase):
    def test_sections_and_offsets(self):
        mesh = hill()
        out = io.BytesIO()
        sectors.write(out, sectors.terrain_family((0, 0), [mesh]), 7)
        data = out.getvalue()
        chunk = sectors.HEADER.size + sectors.FAMILY.size
        start = chunk + sectors.CHUNK.size + sectors.BATCH.size
        offset = sectors.CHUNK.unpack_from(data, chunk)[-1]
        magic, count = struct.unpack_from('<4sI', data, start)
        self.assertEqual(magic, b'RDG1')
        self.assertGreater(count, 0)
        self.assertEqual(start+8+count*sectors.RIDGE.size, offset)
        self.assertEqual(data[offset:], mesh.vertices.tobytes()+mesh.indices.tobytes())
        directions = set()
        for i, axis, front, back, left, right, ceiling, floor in sectors.RIDGE.iter_unpack(data[start+8:offset]):
            self.assertEqual((i, axis), (0, 0))
            directions.add(front < back)
            self.assertLessEqual(max(0, 12-abs(front-16)), ceiling)
            self.assertLess(ceiling, floor)
            self.assertLessEqual(floor, max(0, 12-abs(back-16)))
        self.assertEqual(directions, {True, False})

    def test_detail2k_preserves_opaque_ridges_only(self):
        mesh = hill()
        terrain, = sectors.terrain_family((0, 0), [mesh])
        pages = (148 << 16) | (12 << 24)
        chunk = sectors.HEADER.size + sectors.FAMILY.size
        batch = chunk + sectors.CHUNK.size
        start = batch + sectors.BATCH.size
        def pack(flags):
            out = io.BytesIO()
            sectors.write(out, [terrain._replace(parts=[(flags, mesh)])], 7)
            data = out.getvalue()
            self.assertEqual(sectors.BATCH.unpack_from(data, batch)[-1], flags)
            return data[start:sectors.CHUNK.unpack_from(data, chunk)[-1]]
        plain = pack(0)
        self.assertTrue(plain.startswith(b'RDG1'))
        self.assertEqual(pack(pages), plain)
        self.assertEqual(pack(pages | sectors.BACKED_GLASS), b'')
        self.assertEqual(pack(pages | sectors.SMALL), b'')

    def test_notch_and_hole(self):
        mesh = hill()
        mesh.vertices[mesh.vertices[:, 2] == 15, 1] = 0
        for record in sectors._ridges(0, mesh):
            _, axis, _, _, left, right, _, _ = sectors.RIDGE.unpack(record)
            self.assertFalse(axis == 0 and left <= 15 <= right)
        cracked = bake.Mesh(mesh.vertices, np.delete(mesh.indices, np.s_[300:303]))
        self.assertEqual(list(sectors._ridges(0, cracked)), [])
