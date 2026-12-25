"""Luz indireta: a placa de vídeo e a CPU chegam ao mesmo resultado, com e sem recorte."""
import ctypes
from pathlib import Path
import struct
import unittest

import numpy as np

import bake

LIBRARY = Path(__file__).resolve().parents[1] / 'build' / 'libdaylight.so'
VOLUME = (-2., -2., 2., 2., 3., 0, 16, 16)


def room():
    """Sala de 4 × 3 × 4 m, com uma abertura de 2 m na parede leste."""
    vertices, faces = [], []

    def wall(origin, u, v, normal, hole=lambda p: False, cells=16):
        first = len(vertices)
        for i in range(cells + 1):
            for j in range(cells + 1):
                vertices.append((*(np.add(origin, np.multiply(u, i / cells)) + np.multiply(v, j / cells)), *normal))
        for i in range(cells):
            for j in range(cells):
                a = first + i * (cells + 1) + j
                if not hole(np.mean([vertices[k][:3] for k in (a, a + cells + 2)], axis=0)):
                    faces.extend(((a, a + 1, a + cells + 1), (a + 1, a + cells + 2, a + cells + 1)))
    wall((-2, 0, -2), (4, 0, 0), (0, 0, 4), (0, 1, 0))
    wall((-2, 3, -2), (4, 0, 0), (0, 0, 4), (0, -1, 0))
    wall((-2, 0, -2), (4, 0, 0), (0, 3, 0), (0, 0, 1))
    wall((-2, 0, 2), (4, 0, 0), (0, 3, 0), (0, 0, -1))
    wall((-2, 0, -2), (0, 0, 4), (0, 3, 0), (1, 0, 0))
    wall((2, 0, -2), (0, 0, 4), (0, 3, 0), (-1, 0, 0), lambda p: abs(p[2]) < 1 and .75 < p[1] < 2.25)
    mesh = np.zeros((len(vertices), 15), dtype='<f4')
    mesh[:, :6] = vertices
    mesh[:, 8:10] = 0, 1
    return mesh, np.array(faces, dtype='<u4')


class DaylightTests(unittest.TestCase):
    def setUp(self):
        if not LIBRARY.is_file():
            self.skipTest('sem engine/build/libdaylight.so')
        self.library = ctypes.CDLL(str(LIBRARY))

    def solve(self, solver, masked=False):
        mesh, faces = room()
        count = len(mesh)
        panes = np.array([[(2, 1.5, 0), (0, 0, 1), (0, .75, 0)]], dtype='<f4')
        sun = np.array([(1, .57, .083), (1, .21, .13), (1, .47, .19)], dtype='<f4')
        lamps = np.array([(0, 2.5, 0, 1, .2), (-1, 2, -1, .8, .1)], dtype='<f4')
        reflectance = np.full((count, 3), (.6, .5, .4), dtype='<f4')
        grid = np.array((16, 12, 16), dtype='<u4')
        field = np.zeros((4, 6, 16, 12, 16), dtype='<u4')
        group = np.zeros(count, dtype=np.uint8)
        vertex_mask = (mesh[:, 0] < 0).astype(np.uint8)
        cell_mask = (np.arange(field[0, 0].size) % 2).astype(np.uint8)
        where = [array.ctypes.data_as(ctypes.c_void_p) for array in
                 (mesh, group, faces, panes, sun, lamps, reflectance, grid, field, vertex_mask, cell_mask)]
        mesh_at, group_at, faces_at, panes_at, sun_at, lamps_at, reflectance_at, grid_at, field_at, vertices_at, cells_at = where
        steps = []
        report = ctypes.CFUNCTYPE(None, ctypes.c_float)(steps.append)
        n = ctypes.c_uint32
        status = getattr(self.library, solver)(
            mesh_at, n(count), n(count), group_at, n(1), faces_at, n(len(faces)), panes_at, n(1), sun_at,
            lamps_at, n(2), n(0), reflectance_at, grid_at, field_at, struct.pack('<5f3I', *VOLUME), n(1),
            vertices_at if masked else None, cells_at if masked else None, report)
        if solver == 'trace_daylight' and status:
            self.skipTest('esta placa não calcula raios')
        self.assertEqual(status, 0)
        self.assertEqual(steps, sorted(steps))
        light = mesh[:, 11:].copy().view(np.uint8).reshape(count, 4, 4)[..., :3].astype(int)
        cells = field.view(np.uint8).reshape(4, 6, -1, 4).astype(int)
        return mesh[:, 9:11], light, cells, vertex_mask.astype(bool), cell_mask.astype(bool)

    def test_card_matches_the_processor(self):
        open_cpu, cpu, cells_cpu, *_ = self.solve('bake_daylight')
        open_gpu, gpu, cells_gpu, *_ = self.solve('trace_daylight')
        for period in range(4):
            self.assertGreater(cpu[:, period].mean(), 3)
        # Um raio rente a uma quina pode cair de um lado ou do outro; o resto só arredonda diferente.
        self.assertLess(np.percentile(abs(cpu - gpu), 99), 4)
        self.assertLess(np.percentile(abs(cells_cpu - cells_gpu), 99), 4)
        np.testing.assert_allclose(open_cpu.mean(axis=0), open_gpu.mean(axis=0), atol=.01)

    def test_partial_light_leaves_the_rest_untouched(self):
        _, full, cells, inside, chosen = self.solve('trace_daylight')
        _, part, some, *_ = self.solve('trace_daylight', masked=True)
        self.assertFalse(part[~inside].any())
        self.assertFalse(some[:, :, ~chosen].any())
        self.assertLess(np.percentile(abs(full[inside] - part[inside]), 99), 4)
        np.testing.assert_array_equal(cells[:, :, chosen], some[:, :, chosen])

    def test_reflectance_reads_the_texel_under_the_vertex(self):
        size = bake.LAYER_SIZE
        base = np.zeros((size, size, 4), dtype=np.uint8)
        base[0, :size // 2, 0], base[0, size // 2:, 1] = 255, 188
        normal = np.zeros_like(base)
        normal[1, :, 3] = 255
        base[1] = 255
        vertices = np.zeros((4, 15), dtype='<f4')
        vertices[:, 6:8] = (.25, 0), (.75, 0), (-.25, 1), (.5, 1.5 / size)  # Repete fora de 0 a 1.
        result = bake.diffuse_reflectance(LIBRARY, bake.Mesh(vertices, None), [bake.Layer(base, normal)])
        green = float(bake.srgb_to_linear(np.float64(188 / 255)))
        np.testing.assert_allclose(result, [(1, 0, 0), (0, green, 0), (0, green, 0), (0, 0, 0)], atol=1e-6)


if __name__ == '__main__':
    unittest.main()
