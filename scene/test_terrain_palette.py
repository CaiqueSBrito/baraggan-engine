"""Catálogo de solo acima de seis materiais: linha estável por região, amostras esparsas e recusa do sétimo."""
from copy import deepcopy
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import numpy as np

import bake
import editing
import project
import sectors
from structure import Invalid
import terrain
import terrain_block
import terrain_mesh
import terrain_ops
import terrain_weights

ROOT = Path(__file__).resolve().parents[1]
ENTRY = dict(source='engine', file='terra', meters=2, opengl=True, dry=1, wet=1, step='terra')
# Três regiões de 32 células (64 m) por eixo, a partir de (-96, -96).
WORLD = dict(format=1, id='mundo', enabled=True, grid=dict(origin=[-96, -96], size=[192, 192], spacing=2, region=32),
             material='grounds_earth', spawn=[0, 20], base=dict(kind='flat', height=0),
             layers=[dict(id='cor', stage='finish', enabled=True, delta={}, paint={})],
             surface=dict(palette=[ENTRY | dict(id=f'm{k}') for k in range(9)], base='m0', rules=[], water=[]))


def painted(samples):
    world = deepcopy(WORLD)
    world['layers'][0]['paint'] = {f'{i},{j}': {f'm{k}': 1.0} for (i, j), k in samples.items()}
    return world


# Base e cinco pintados: a região (0, 0) está cheia.
FULL = {(4, 4): 1, (6, 4): 2, (8, 4): 3, (10, 4): 4, (12, 4): 5}


class PaletteTest(unittest.TestCase):
    def test_indexed_composition_preserves_heights(self):
        world = deepcopy(WORLD)
        world['base']['height'] = 2.0
        world['layers'] = [
            dict(id='sculpt', stage='sculpt', enabled=True,
                 delta={'96,96': 4.0, '33,32': 1.25, '0,0': -0.5, '32,32': 0.75, '7,80': 3.0}),
            dict(id='finish', stage='finish', enabled=True,
                 delta={'32,32': 0.5, '0,0': 0.25, '33,32': -0.25}),
            dict(id='disabled', stage='finish', enabled=False, delta={'32,32': 100.0}),
        ]
        composer = terrain.Composer(world, imported=terrain.imported(world))
        for window in (None, (31, 31, 33, 33), (0, 0, 0, 0),
                       (95, 95, 96, 96), (6, 79, 8, 81), (40, 40, 45, 45)):
            with self.subTest(window=window):
                actual = composer.compose(window)
                expected = terrain.compose(world, bounds=window)
                self.assertEqual(actual.tobytes(), expected.tobytes())
        self.assertEqual(composer.compose((32, 32, 32, 32))[0, 0], 3.25)

    def area(self, world, rx, rz):
        return terrain_mesh.sample(world, rx, rz, raw=terrain.imported(world), cover=None)

    def test_region_below_the_seventh_channel_keeps_the_identity_packing(self):
        area = self.area(painted({(40, 40): 2}), 1, 1)
        self.assertEqual(area.materials, ('m0', 'm2'))
        np.testing.assert_array_equal(terrain_weights.region_slots(area.weights), range(6))
        mesh = terrain_mesh.mesh(bake.make_mesh, WORLD['grid'], 3, area)
        vertex = mesh.vertices[8*33 + 8]
        self.assertEqual((vertex[6], vertex[7]), (255 * 65536, 0))

    def test_later_materials_take_region_slots_and_the_row_follows_the_world(self):
        area = self.area(painted({(40, 40): 8, (42, 40): 6}), 1, 1)
        self.assertEqual(terrain_weights.region_slots(area.weights).tolist(), [0, 6, 8, 255, 255, 255])
        mesh = terrain_mesh.mesh(bake.make_mesh, WORLD['grid'], 3, area)
        # A região (1, 1) é a (-1, -1) do mundo: linha 63*64+63.
        self.assertEqual(mesh.vertices[0, 8], 3 + 4095 / 8192)
        self.assertEqual(mesh.vertices[8*33 + 8, 6], 255 * 65536)  # m8 no terceiro canal.
        self.assertEqual(terrain_weights.sparse(area.weights)[8, 8].tolist(), [8, 0, 0, 0, 0, 0, 255, 0, 0, 0, 0, 0])

    def test_catalog_has_no_limit_of_six_across_regions(self):
        world = painted(FULL | {(40, 40): 6, (72, 72): 7, (72, 40): 8})
        data = {}
        block = terrain_block.attach(data, world)
        self.assertEqual(data['height_grid']['format'], 3)
        self.assertEqual(len(data['height_grid']['palette']), 9)
        self.assertEqual(len(block), 4 + 16 * 97 * 97)
        samples = np.frombuffer(block, 'u1', offset=4 + 4 * 97 * 97).reshape(97, 97, 12)
        self.assertEqual(samples[40, 40].tolist(), [6, 0, 0, 0, 0, 0, 255, 0, 0, 0, 0, 0])

    def test_preview_keeps_global_heights_and_paint_with_spawn_outside(self):
        world = painted({(72, 72): 8, (64, 64): 7})
        world['layers'][0]['delta'] = {'72,72': 3.5}
        data = {}
        block = terrain_block.attach(data, world, within=sectors.Region(50., 50., 8.))
        meta = data['height_grid']
        self.assertEqual((meta['origin'], meta['nx'], meta['nz']), ([32, 32], 32, 32))
        self.assertEqual((meta['spawn'], world['spawn']), ([32, 32], [0, 20]))
        self.assertEqual(len(block), 4 + 16 * 33 * 33)
        heights = np.frombuffer(block, '<f4', count=33*33, offset=4).reshape(33, 33)
        samples = np.frombuffer(block, 'u1', offset=4 + 4*33*33).reshape(33, 33, 12)
        self.assertEqual(heights[8, 8], 3.5)
        self.assertEqual((samples[0, 0, 0], samples[8, 8, 0]), (7, 8))

    def test_seventh_material_in_a_region_is_refused_before_publishing(self):
        world = painted(FULL | {(20, 20): 6})
        for publish in (lambda: self.area(world, 0, 0), lambda: terrain_block.attach({}, world)):
            with self.assertRaisesRegex(Invalid, 'região 0,0'):
                publish()

    def test_seventh_material_shared_on_a_border_counts_for_both_regions(self):
        world = painted(FULL | {(32, 4): 6})
        terrain_weights.check_regions(world, [(1, 0)])
        with self.assertRaisesRegex(Invalid, 'região 0,0'):
            terrain_weights.check_regions(world, [(0, 0)])

    def test_paint_command_refuses_before_saving(self):
        with TemporaryDirectory() as folder:
            source = Path(folder) / 'district.json'
            source.write_bytes((ROOT / 'tests' / 'district.json').read_bytes())
            source.with_name('plan.json').write_bytes(project.PLAN.read_bytes())
            doc = editing.Document(source, neighborhood=True)
            doc.data['world'] = painted(FULL)

            def paint(x, z):
                return terrain_ops.propose(doc, dict(op='paint', layer='cor', material='m6', gesture=dict(
                    path=[[x, z]], radius=1.5, strength=1.0, softness=0.0)))

            with self.assertRaisesRegex(Invalid, 'região 0,0'):
                paint(-56, -56)
            candidate, _ = paint(40, 40)
            self.assertIn('m6', {m for cell in candidate['layers'][0]['paint'].values() for m in cell})


if __name__ == '__main__':
    unittest.main()
