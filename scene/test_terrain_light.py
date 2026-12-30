"""Luz assada do terreno com níveis: a malha simplificada não escurece o relevo, e a sombra de verdade continua."""
import ctypes
from pathlib import Path
import struct
import unittest

import numpy as np

import bake
import sectors
import terrain_mesh

LIBRARY = Path(__file__).resolve().parents[1] / 'build' / 'libdaylight.so'
SIDE = 33


def ground():
    """Baixada em X com 1 m entre amostras: a malha distante passa alguns milímetros acima do fundo."""
    x, z = np.meshgrid(np.arange(SIDE) - 16., np.arange(SIDE) - 16.)
    normals = np.stack([-.004*x, np.ones_like(x), np.zeros_like(x)], axis=-1).reshape(-1, 3)
    normals /= np.linalg.norm(normals, axis=1, keepdims=True)
    at = np.arange(SIDE*SIDE).reshape(SIDE, SIDE)
    a, b, c, d = at[:-1, :-1], at[:-1, 1:], at[1:, :-1], at[1:, 1:]
    faces = np.stack([a, c, b, d, b, c], axis=-1).reshape(-1, 3)
    return bake.make_mesh(np.stack([x, .002*x*x, z], axis=-1).reshape(-1, 3), normals, np.zeros((SIDE*SIDE, 2)), 0, 1., faces)


def wall():
    """Muro de 3 m, dos dois lados, que cruza a baixada em z = 8,5."""
    sides = []
    for z, normal, faces in ((8.4, -1., [[0, 1, 2], [2, 1, 3]]), (8.6, 1., [[0, 2, 1], [2, 3, 1]])):
        points = [[-16, 0, z], [-16, 3, z], [16, 0, z], [16, 3, z]]
        sides.append(bake.make_mesh(np.array(points, float), np.tile([0., 0., normal], (4, 1)), np.zeros((4, 2)), 0, 1.,
                                    np.array(faces)))
    return bake.join_meshes(sides)


class TerrainLightTests(unittest.TestCase):
    def setUp(self):
        if not LIBRARY.is_file():
            self.skipTest('sem engine/build/libdaylight.so')
        levels = terrain_mesh.levels(ground())
        self.assertEqual(len(levels), 3)
        chunks, lit = sectors.prepare([(0., 0., 0, wall())], bake.join_meshes, [sectors.terrain_family((0, 0), levels)])
        meshes = [mesh for chunk in chunks for _, mesh in chunk.parts]
        starts = np.cumsum([0, *(len(mesh.vertices) for mesh in meshes)])
        self.solved = int(starts[lit])
        self.cast = sum(mesh.indices.size for mesh in meshes[:lit])
        self.rows = {chunk.kind: slice(starts[i], starts[i+1]) for i, chunk in enumerate(chunks)
                     if chunk.domain == sectors.TERRAIN}
        self.scene = bake.join_meshes(meshes)

    def solve(self, solver):
        mesh, count, n = self.scene.vertices.copy(), len(self.scene.vertices), ctypes.c_uint32
        faces = np.ascontiguousarray(self.scene.indices[:self.cast], dtype='<u4')
        group = np.zeros(count, dtype=np.uint8)
        group[self.solved:] = 255
        volumes = (900., 900., 901., 901., 1., 0, 4, 4),  # A casa fica longe: tudo aqui está ao ar livre.
        arrays = dict(sun=np.array([(1, 1, 0), (1, .5, 0), (1, .8, 0)], dtype='<f4'),
                      lamps=np.array([(900, .5, 900, 0, .2)], dtype='<f4'), panes=np.zeros((1, 9), dtype='<f4'),
                      reflectance=np.full((count, 3), .5, dtype='<f4'), grid=np.array((4, 4, 4), dtype='<u4'))
        field = np.zeros((4, 6, 4, 4, 4), dtype='<u4')
        at = lambda array: array.ctypes.data_as(ctypes.c_void_p)
        report = ctypes.CFUNCTYPE(None, ctypes.c_float)(lambda share: None)
        status = getattr(ctypes.CDLL(str(LIBRARY)), solver)(
            at(mesh), n(count), n(0), at(group), n(1), at(faces), n(len(faces)//3), at(arrays['panes']), n(0),
            at(arrays['sun']), at(arrays['lamps']), n(1), n(0), at(arrays['reflectance']), at(arrays['grid']), at(field),
            struct.pack('<5f3I', *volumes[0]), n(1), None, None, report)
        if solver == 'trace_daylight' and status:
            self.skipTest('esta placa não calcula raios')
        self.assertEqual(status, 0)
        return mesh

    def check(self, solver):
        mesh = self.solve(solver)
        for kind, rows in self.rows.items():
            x, z, sky, occlusion = mesh[rows][:, [0, 2, 10, 9]].T
            inner = (abs(x) < 13) & (z > -13)
            opened, beside = inner & (z < -4), inner & (abs(z - 8.5) < 1)
            self.assertGreater(opened.sum(), 8)
            self.assertGreater(beside.sum(), 0)
            with self.subTest(solver=solver, kind=kind):
                self.assertGreater(sky[opened].min(), .8)
                self.assertGreater(occlusion[opened].min(), .95)
                # O muro tapa quase metade do céu de quem está ao lado dele.
                self.assertLess(sky[beside].max(), .62)
        # Um vértice mantido na simplificação recebe a mesma luz em qualquer nível.
        fine = {tuple(row[:3]): row for row in mesh[self.rows[1]]}
        for kind in (2, 3):
            for row in mesh[self.rows[kind]]:
                np.testing.assert_allclose(row[9:11], fine[tuple(row[:3])][9:11], atol=1e-6)

    def test_processor(self):
        self.check('bake_daylight')

    def test_card(self):
        self.check('trace_daylight')


if __name__ == '__main__':
    unittest.main()
