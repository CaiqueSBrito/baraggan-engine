"""Prévia regional da abertura: recorte, chão plano, ruas e caixas reaproveitadas dão o mesmo que o preparo inteiro."""
import json
import os
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import numpy as np

import bake
import editing
import house
import joinery
import neighborhood
import project
import regional_city
import sectors
import terrain_mesh

ENGINE = Path(__file__).resolve().parents[1]
LIBRARY = ENGINE / 'build' / 'libdaylight.so'
REGION = [-40., -40., 96.]


def flat_world(side):
    return dict(format=1, id='mundo', enabled=True,
                grid=dict(origin=[-side//2, -side//2], size=[side, side], spacing=1, region=32),
                material='grounds_earth', spawn=[-40, -40], base=dict(kind='flat', height=0), layers=[])


def write_world(folder):
    """Duas casas da mesma planta, uma dentro e outra fora do recorte, cada uma com a sua rua."""
    shutil.copytree(ENGINE / 'templates' / 'casa' / 'cenas', folder, dirs_exist_ok=True)
    plan = json.loads((folder / 'plan.json').read_text(encoding='utf-8'))
    plan['rooms']['Frente']['assets'] = [dict(id='banco', file='Furniture/LivingRoom/hallbench.glb',
                                              position=[0, 0, 2], yaw=90)]
    (folder / 'plan.json').write_text(json.dumps(plan), encoding='utf-8')
    homes = [dict(id=key, classification='playable', position=[x, 0, 0], plan='plan.json')
             for key, x in (('A', 0), ('B', 200))]
    roads = [dict(id=key, classification='street', position=[0, 0, z], path=[[-200, 0], [240, 0]], width=6,
                  sidewalk=2, kind='residencial') for key, z in (('R1', -30), ('R2', 210))]
    path = folder / 'mundo.json'
    path.write_text(json.dumps(dict(format=1, buildings=homes + roads, world=flat_world(512))), encoding='utf-8')
    return path


class Scratch(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.folder = Path(temporary.name)
        patch = mock.patch.object(bake, 'CACHE_DIR', self.folder / 'cache')
        patch.start()
        self.addCleanup(patch.stop)


class RegionTest(Scratch):
    def test_environment_selects_the_region_and_refuses_garbage(self):
        with mock.patch.dict(os.environ):
            os.environ.pop('BARAGGAN_PREVIEW_REGION', None)
            self.assertIsNone(neighborhood.preview_region())
            os.environ['BARAGGAN_PREVIEW_REGION'] = '[1, 2, 96]'
            self.assertEqual(neighborhood.preview_region(), sectors.Region(1., 2., 96.))
            for bad in ('[1, 2]', '[1, 2, 0]', '[1, 2, "3"]', '{}'):
                os.environ['BARAGGAN_PREVIEW_REGION'] = bad
                with self.assertRaises(ValueError):
                    neighborhood.preview_region()

    def test_four_kilometre_map_only_builds_the_regions_in_reach_and_never_touches_the_cache(self):
        world, cache, used = flat_world(4096), bake.Cache(), {}
        region = sectors.Region(10., -20., 96.)
        out = list(terrain_mesh.pieces(world, bake.make_mesh, 3, cache, within=region, used=used))
        expected = [(rx, rz) for rx in range(128) for rz in range(128)
                    if region.touches(-2048+rx*32, -2048+rz*32, -2016+rx*32, -2016+rz*32)]
        self.assertEqual(list(used), expected)
        self.assertEqual(len(out), len(expected))
        self.assertLess(len(out), 64)
        self.assertFalse((self.folder / 'cache').exists())

    def test_regional_terrain_is_the_same_as_the_full_one(self):
        world, cache = flat_world(256), bake.Cache()
        full = {(x, z): mesh for x, z, _, mesh in terrain_mesh.pieces(world, bake.make_mesh, 3, cache)}
        part = list(terrain_mesh.pieces(world, bake.make_mesh, 3, cache, within=sectors.Region(0., 0., 40.)))
        self.assertTrue(0 < len(part) < len(full))
        for x, z, _, mesh in part:
            np.testing.assert_array_equal(mesh.vertices, full[x, z].vertices)
            np.testing.assert_array_equal(mesh.indices, full[x, z].indices)

    def test_flat_shortcut_matches_the_general_grid(self):
        world = flat_world(64)
        area = terrain_mesh.sample(world, 0, 0, raw=None, cover=None)
        mesh = terrain_mesh.mesh(bake.make_mesh, world['grid'], 3, area)
        np.testing.assert_array_equal(mesh.vertices[:, 3:6], np.tile((0., 1., 0.), (33*33, 1)))
        np.testing.assert_array_equal(mesh.vertices[:33, 0], np.arange(-32, 1))
        bumped = bake.Mesh(mesh.vertices.copy(), mesh.indices.copy())
        bumped.vertices[5*33+5, 1] += 1e-4  # Deixa de ser plano: segue a conta geral.
        flat, general = terrain_mesh.levels(mesh), terrain_mesh.levels(bumped)
        self.assertEqual(len(flat), 3)
        self.assertEqual(len(general), 3)
        for a, b in zip(flat, general):
            np.testing.assert_array_equal(a.indices, b.indices)
            np.testing.assert_array_equal(a.vertices[:, (0, 2)], b.vertices[:, (0, 2)])


class SharedBoxesTest(Scratch):
    def test_repeated_plan_reuses_its_local_shape_at_another_lot(self):
        boxes = house.load(project.PLAN).boxes
        materials, cache, shapes = bake.material_catalog(), bake.Cache(), {}
        for number, origin in enumerate(((0., 0., 0.), (512., 0., -256.))):
            moved = [dict(box, center=[c+o for c, o in zip(box['center'], origin)]) for box in boxes]
            if number:
                # A segunda casa não pode voltar a montar forma nenhuma.
                with mock.patch.object(joinery, 'shape', side_effect=AssertionError('forma refeita')):
                    meshes = bake.house_box_meshes(cache, f'casa{number}', moved, materials, origin, shapes)
            else:
                meshes = bake.house_box_meshes(cache, f'casa{number}', moved, materials, origin, shapes)
            for box, mesh in zip(moved, meshes, strict=True):
                direct = bake.box_mesh(box, 0, materials[box['material']])
                np.testing.assert_array_equal(mesh.indices, direct.indices)
                np.testing.assert_allclose(mesh.vertices[:, :8], direct.vertices[:, :8], rtol=0, atol=3e-4)
                np.testing.assert_array_equal(mesh.vertices.view(np.uint8)[:, 32:],
                                              direct.vertices.view(np.uint8)[:, 32:])
        self.assertEqual(len(shapes), 1)


class StreetViewTest(Scratch):
    def test_roads_cut_to_the_region_draw_the_same_sectors(self):
        outdoors = editing.Document(write_world(self.folder), neighborhood=True).outdoors
        cells = list(sectors.Region(*REGION).cells(sectors.SIZE, outdoors.urban_bounds))
        view = regional_city.street_view(outdoors.plan, cells)
        self.assertEqual([road.id for road in view.streets], ['R1'])
        full = neighborhood.street_meshes(outdoors, outdoors.plan, {}, [])
        part = neighborhood.street_meshes(outdoors, view, {}, [])
        drawn = 0
        for cell in cells:
            a, b = full.get(cell), part.get(cell)
            a, b = (a.surfaces if a else {}), (b.surfaces if b else {})
            self.assertEqual([k for k, s in a.items() if s.faces], [k for k, s in b.items() if s.faces])
            for key, surface in a.items():
                if surface.faces:
                    drawn += 1
                    np.testing.assert_array_equal(np.asarray(surface.positions), np.asarray(b[key].positions))
        self.assertGreater(drawn, 0)


@unittest.skipUnless(LIBRARY.is_file(), 'sem a biblioteca de luz compilada')
class PreviewPackageTest(Scratch):
    def build(self, path, name, region):
        output = self.folder / name / 'mundo.vig'
        with mock.patch.dict(os.environ):
            os.environ.pop('BARAGGAN_PREVIEW_REGION', None)
            if region:
                os.environ['BARAGGAN_PREVIEW_REGION'] = json.dumps(region)
            report = neighborhood.build(path, [], output, LIBRARY, primary=None, for_editor=True)
        return output, report, house.read_json(output.with_suffix('.edit.json'))

    def test_preview_is_partial_provisional_and_the_full_package_stays_complete(self):
        path = write_world(self.folder / 'cenas')
        full, full_report, complete = self.build(path, 'completo', None)
        partial, report, preview = self.build(path, 'previa', REGION)
        self.assertEqual(preview.pop('preview'), dict(region=REGION))
        self.assertNotIn('preview', complete)
        self.assertEqual(set(preview), set(complete))
        self.assertEqual(report['lighting'], 'provisional')
        self.assertNotEqual(full_report['lighting'], 'provisional')
        homes = lambda index: {item['path'].partition('/')[0] for item in index['objects']}
        self.assertEqual(homes(complete), {'A', 'B'})
        self.assertEqual(homes(preview), {'A'})
        self.assertEqual(preview['rooms'], complete['rooms'])
        self.assertLess(len(preview['sound']['bodies']), len(complete['sound']['bodies']))
        self.assertFalse([name for name in preview['layers'] if name.startswith(('2K: ', 'Unity: '))])
        self.assertTrue([name for name in complete['layers'] if name.startswith('2K: ')])
        self.assertFalse(partial.with_suffix('.texhi').exists())
        self.assertLess(partial.with_suffix('.sectors').stat().st_size, full.with_suffix('.sectors').stat().st_size)


if __name__ == '__main__':
    unittest.main()
