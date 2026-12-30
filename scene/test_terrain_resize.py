"""Troca de grade que conserva o conteúdo: mesmo ponto do mundo, só as regiões novas ou de borda, ida e volta."""
import base64
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
from shutil import copytree
from tempfile import TemporaryDirectory
import unittest

import numpy as np

import bar_cli
import bar_tx
import district
import editing
import regional_changes
import regional_city
import terrain
import terrain_grid
import terrain_resize
from structure import Invalid

DISPATCH = bar_cli._dispatch(bar_cli._registry())
TEMPLATE = Path(__file__).resolve().parent.parent / 'templates' / 'bairro' / 'cenas'


def grid(origin, size, spacing=1, region=32):
    return dict(origin=list(origin), size=list(size), spacing=spacing, region=region)


def at_world(values, grid_):
    """{(x, z): valor} das amostras 'i,j' de um canal."""
    ox, oz = grid_['origin']
    s = grid_['spacing']
    return {(ox + int(i)*s, oz + int(j)*s): value for (i, j), value in
            ((cell.split(','), value) for cell, value in values.items())}


class ResizeGeometryTests(unittest.TestCase):
    def test_only_new_regions_and_grown_borders_are_fresh(self):
        # 48 células: a região 1 é parcial e cresce; a região 0 já tinha a vizinha e fica.
        step = terrain_resize.resize(grid((0, 0), (48, 32)), grid((0, 0), (96, 32)))
        self.assertEqual(step.fresh, {(1, 0), (2, 0)})
        self.assertEqual(step.gone, set())
        self.assertEqual(step.previous((0, 0)), (0, 0))
        self.assertIsNone(step.previous((2, 0)))

    def test_growth_to_the_west_renumbers_the_region_but_not_its_family_key(self):
        old, new = grid((-64, -32), (128, 64)), grid((-96, -32), (160, 64))
        step = terrain_resize.resize(old, new)
        self.assertEqual((step.di, step.dj), (32, 0))
        self.assertEqual(step.previous((2, 0)), (1, 0))
        self.assertEqual(terrain_grid.region_key(old, 1, 0), terrain_grid.region_key(new, 2, 0))
        # A antiga primeira coluna ganhou vizinha e muda de normal; a seguinte não.
        self.assertEqual(step.fresh, {(0, 0), (0, 1), (1, 0), (1, 1)})
        back = terrain_resize.resize(new, old)
        self.assertEqual(back.gone, {(0, 0), (0, 1)})
        self.assertEqual(back.fresh, {(0, 0), (0, 1)})

    def test_off_region_or_disjoint_changes_are_not_incremental(self):
        old = grid((0, 0), (64, 64))
        for new in (grid((-1, 0), (65, 64)), grid((0, 0), (64, 64), spacing=2),
                    grid((0, 0), (64, 64), region=16), grid((640, 0), (64, 64))):
            self.assertIsNone(terrain_resize.resize(old, new), new)

    def test_imported_map_keeps_every_sample_and_repeats_the_edge(self):
        heights = np.arange(12, dtype='<f4').reshape(3, 4)
        world = dict(grid=grid((0, 0), (3, 2)), layers=[], base=dict(
            kind='import', bytes=base64.b64encode(heights.tobytes()).decode(),
            spec=dict(width=4, height=3, orientation='-z', format='f32le', scale=1, range=[0, 11])))
        grown, _ = terrain_resize.reindex(world, grid((-1, 0), (5, 3)))
        before, after = terrain.imported(world), terrain.imported(grown)
        np.testing.assert_array_equal(after[:3, 1:5], before)
        np.testing.assert_array_equal(after[:3, 0], before[:, 0])
        np.testing.assert_array_equal(after[3, 1:5], before[2])
        self.assertTrue(terrain_resize.same_base(world, grown))

    def test_published_block_moves_heights_and_weights_together(self):
        width, depth = 3, 2
        heights = np.arange(6, dtype='<f4')
        weights = np.arange(6*12, dtype=np.uint8)
        samples = np.concatenate([heights.view(np.uint8), weights])
        meta = dict(format=3, origin=[0, 0], spacing=1, region=32, nx=width - 1, nz=depth - 1)
        info, block = terrain_resize.block(samples, meta, grid((-1, 0), (3, 1)))
        self.assertEqual((info['nx'], info['nz'], info['origin']), (3, 1, [-1, 0]))
        np.testing.assert_array_equal(block[:32].view('<f4').reshape(2, 4), [[0, 0, 1, 2], [0, 3, 4, 5]])
        moved = block[32:].reshape(2, 4, 12)
        np.testing.assert_array_equal(moved[:, 1:], weights.reshape(2, 3, 12))
        self.assertFalse(moved[:, 0].any())
        with self.assertRaises(Invalid):
            terrain_resize.block(samples[:-1], meta, grid((0, 0), (2, 1)))


class ResizeCommandTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / 'district.json'
        district.start(self.path, empty=True)
        self.bar('world create', size='128x128', spawn=[0, 0])
        self.bar('terrain raise', at=[48, 48], radius=6, amount=2)
        bar_tx.run(self.doc(), [dict(world=dict(op='mask-paint', layer='acabamento', value=0, gesture=dict(
            path=[[-40, -40]], radius=4, strength=1, softness=0)))], {}, DISPATCH)

    def doc(self):
        return editing.Document(self.path, neighborhood=True)

    def bar(self, command, /, **params):
        return DISPATCH(self.doc(), command, params)

    def channels(self):
        world = self.doc().world
        layers = {layer['id']: layer for layer in world['layers']}
        return (at_world(layers['escultura']['delta'], world['grid']),
                at_world(layers['acabamento']['mask'], world['grid']))

    def test_centered_growth_keeps_content_in_place_and_returns_exactly(self):
        before, source, channels = self.doc(), self.path.read_bytes(), self.channels()
        self.bar('world resize', size='256x256', origin=[-128, -128])
        after = self.doc()
        self.assertEqual(self.channels(), channels)
        np.testing.assert_array_equal(terrain.compose(after.world, bounds=(64, 64, 192, 192)),
                                      terrain.compose(before.world))
        # Só o miolo antigo fica; as da borda antiga ganharam vizinhas nas normais.
        self.assertEqual(regional_changes.regions(before, after),
                         {(rx, rz) for rx in range(8) for rz in range(8)} - {(3, 3), (3, 4), (4, 3), (4, 4)})
        self.bar('world resize', size='384x256', origin=[-128, -128])
        wider = self.doc()
        self.assertEqual(regional_changes.regions(after, wider),
                         {(rx, rz) for rx in range(7, 12) for rz in range(8)})
        self.bar('undo')
        self.bar('undo')
        self.assertEqual(self.path.read_bytes(), source)
        self.bar('redo')
        self.assertEqual(self.doc().world, after.world)

    def test_refuses_to_move_indexed_content_off_its_samples(self):
        source = self.path.read_bytes()
        for options, pattern in ((dict(spacing=2), 'spacing'), (dict(origin=[-64.5, -64], size='256x256'), 'origin'),
                                 (dict(origin=[-32, -64]), 'confirm-loss')):
            with self.assertRaisesRegex(ValueError, pattern):
                self.bar('world resize', **options)
        self.assertEqual(self.path.read_bytes(), source)


class ResizePcgTests(unittest.TestCase):
    def test_placed_objects_keep_identity_and_position_across_a_western_growth(self):
        from test_regional_changes import scatter
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        folder = Path(temp.name) / 'cenas'
        copytree(TEMPLATE, folder)
        path = folder / 'district.json'
        with redirect_stdout(StringIO()):
            self.assertEqual(bar_cli.main(['world', 'create', '--size', '384x384', '--spawn', '0,-40', '--grid-region',
                                           '32', '--spacing', '2', '--district', str(path), '--json']), 0)
        doc = editing.Document(path, neighborhood=True)

        def apply(operation):
            proposal, _ = doc.world_preview(operation)
            return doc.commit('apply', proposal, 'teste')[1]

        doc = apply(dict(op='graph-set', id='encosta', graph=scatter([40., 40., 80., 80.])))
        planted = doc.world['pcg']['results']
        self.assertTrue(planted)
        old_grid = doc.world['grid']
        before = doc
        doc = apply(dict(op='resize', grid=grid((-256, -192), (448, 384), spacing=2)))
        self.assertIsNotNone(regional_city.diff(regional_city.City(before), regional_city.City(doc),
                                                regional_changes.rects(before, doc)))
        results = doc.world['pcg']['results']
        self.assertEqual(results.keys(), planted.keys())
        for ident, item in results.items():
            was = planted[ident]
            self.assertEqual(item['position'], was['position'])
            self.assertEqual(terrain_grid.region_key(doc.world['grid'], *item['region']),
                             terrain_grid.region_key(old_grid, *was['region']))
        DISPATCH(editing.Document(path, neighborhood=True), 'undo', {})
        self.assertEqual(editing.Document(path, neighborhood=True).world, before.world)


if __name__ == '__main__':
    unittest.main()
