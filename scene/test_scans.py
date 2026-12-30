"""Escaneamentos CC0 das ruas carregam do scene.json e geram cor, rugosidade e normal unitária."""
import json
import unittest
from pathlib import Path

import numpy as np

import bake
import grounds
import scans
import streets

SCENE = Path(__file__).with_name('scene.json')
NEW = ('paralelepipedo', 'asfalto-gasto', 'asfalto-grao-fino', 'terra-batida', 'reboco-rustico', 'massa-pintada',
       'terra-quintal', 'areia', 'cascalho')


class ScanSurfaceTest(unittest.TestCase):
    def test_detail_follows_material_not_house_or_color(self):
        scene = json.loads(SCENE.read_text(encoding='utf-8'))
        wall = dict(scene['materials']['paint_moss'], peeling=False)
        materials = scans.resolve({'cal': wall, 'reserva': wall, **grounds.MATERIALS}, scene['scans'])
        used = {'cal', 'grounds_earth'}
        self.assertEqual(dict(bake._detail_groups(materials, used)), {
            'cal': ('cal',), 'grounds_earth': ('grounds_earth', 'grounds_sand', 'grounds_gravel')})
        del materials['grounds_sand']
        with self.assertRaisesRegex(ValueError, 'grounds_sand'):
            list(bake._detail_groups(materials, used))

    def test_new_scans_load(self):
        table = json.loads(SCENE.read_text(encoding='utf-8'))['scans']
        materials = {name: {'scan': name, 'color': [200, 200, 200], 'roughness': .6} for name in NEW}
        resolved = scans.resolve(materials, table)
        for name in NEW:
            rgb, rough, normal = scans.surface(resolved[name], 64)
            self.assertEqual(rgb.shape, (64, 64, 3))
            self.assertEqual(rough.shape[:2], (64, 64))
            self.assertTrue(np.allclose(np.linalg.norm(normal, axis=-1), 1, atol=1e-3))

    def test_road_uses_the_fine_scan_without_polishing_the_dry_surface(self):
        table = json.loads(SCENE.read_text(encoding='utf-8'))['scans']
        road = streets.MATERIALS[streets.WORN]
        mats = scans.resolve(dict(road=road), table)
        _, rough, normal = scans.surface(mats['road'], 256)
        self.assertGreater(np.std(normal[..., :2]), .01)
        self.assertEqual(streets.METERS[streets.WORN], mats['road']['scan']['meters'])
        self.assertGreater(np.quantile(rough, .1), .67)

    def test_soil_splat_adds_olive_growth_and_keeps_the_terrain_matte(self):
        table = json.loads(SCENE.read_text(encoding='utf-8'))['scans']
        ground = scans.resolve(grounds.MATERIALS, table)['grounds_earth']
        rgb, rough, normal = scans.surface(ground, bake.LAYER_SIZE)
        col, rough, vectors = bake.terrain_splat(rgb, rough, normal)
        before = (rgb[...,1] > rgb[...,0]).mean()
        after = (col[...,1] > col[...,0]).mean()
        self.assertGreater(after - before, .10)
        self.assertLess(after, .55)
        self.assertGreater(np.quantile(rough,.05), .82)
        self.assertTrue(np.allclose(np.linalg.norm(vectors,axis=-1),1,atol=1e-5))

    def test_concrete_recesses_are_darker_without_polishing_the_slab(self):
        slab = bake.procedural_layer(streets.MATERIALS[streets.SLAB])
        depth = slab.normal[..., 3]
        shallow = depth < np.percentile(depth, 35)
        deep = depth > np.percentile(depth, 95)
        self.assertGreater(depth[deep].mean() - depth[shallow].mean(), 30)
        self.assertLess(slab.base[..., :3][deep].mean(), .86 * slab.base[..., :3][shallow].mean())
        self.assertGreater(slab.base[..., 3][deep].mean(), .86 * 255)

    def test_iron_oxide_is_rougher_and_less_metallic_than_bare_iron(self):
        iron = bake.procedural_layer(grounds.MATERIALS['grounds_iron'])
        metal = iron.normal[..., 3]
        rusted, bare = metal < 48, metal > 155
        self.assertGreater(rusted.mean(), .06)
        self.assertGreater(bare.mean(), .20)
        self.assertGreater(iron.base[..., 3][rusted].mean() - iron.base[..., 3][bare].mean(), 45)
        self.assertGreater(iron.base[..., 0][rusted].mean() - iron.base[..., 1][rusted].mean(), 18)


if __name__ == '__main__':
    unittest.main()
