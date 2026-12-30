"""Delta regional: só as regiões que a mudança alcança, com bordas que coincidem e a luz das vizinhas."""
from copy import deepcopy
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import numpy as np

import bake
import editing
import project
import regional
import regional_changes
import regional_city
import sectors
import terrain_grid
import terrain

ROOT = Path(__file__).resolve().parents[1]
WORLD = dict(format=1, id='mundo', enabled=True, grid=dict(origin=[-96, -96], size=[192, 192], spacing=2, region=32),
             material='grounds_earth', spawn=[0, 20], base=dict(kind='flat', height=0), layers=[])
ENTRY = dict(source='engine', file='terra', meters=2, opengl=True, dry=1, wet=1, step='terra')
SURFACE = dict(palette=[ENTRY | dict(id='terra'), ENTRY | dict(id='barro')], base='terra', rules=[], water=[])
ALL = {(x, z) for x in range(3) for z in range(3)}


def package(folder, bodies, filename='pacote.vig'):
    """Pacote residente mínimo: um triângulo longe de tudo, sem texturas, e o atlas nomeado."""
    materials = bake.material_catalog()
    names = [f'procedural: {name}' for name in materials]
    for _, sources in bake._detail_groups(materials, set(materials)):
        names += [f'2K: {name} {i}' for name in sources for i in range(4)]
    mesh = bake.make_mesh(np.array([[900, 0, 900], [900, 0, 901], [901, 0, 900]], float), np.tile([0., 1., 0.], (3, 1)),
                          np.zeros((3, 2)), 0, 1., [[0, 1, 2]])
    head = bake.HEADER.pack(bake.MAGIC, 3, 3, 3, 0, bake.LAYER_SIZE, *(0,)*9, 1, 1, 0, 1, .5, 0, 1, .8, 0, 70,
                            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    path = folder / filename
    with path.open('wb') as out:
        out.write(head)
        out.write(mesh.vertices.tobytes())
        out.write(mesh.indices.tobytes())
        out.truncate(out.tell() + 3 * bake.texture_bytes(*bake.PANORAMA_SIZE))
    return type('Package', (), dict(path=path, index=dict(layers=names, sound=dict(bodies=[0]*bodies))))


def vertices(meta, payload):
    """{(rx, rz): vértices do nível fino} das famílias de terreno do delta de `WORLD`."""
    if not meta['sectors']:
        return {}
    magic, chunks, batches, stride, families, size = sectors.HEADER.unpack_from(payload)
    assert magic == b'SEC2' and size == 0 and stride == sectors.VERTEX
    keys = [sectors.FAMILY.unpack_from(payload, sectors.HEADER.size + i*sectors.FAMILY.size)[:3] for i in range(families)]
    table = sectors.HEADER.size + families*sectors.FAMILY.size
    ox, oz = terrain_grid.region_key(WORLD['grid'], 0, 0)  # A chave da família conta do mundo.
    found = {}
    for i in range(chunks):
        row = sectors.CHUNK.unpack_from(payload, table + i*sectors.CHUNK.size)
        x, z, domain = keys[row[8]]
        kind, count, offset = row[9], row[10], row[12]
        if domain == sectors.TERRAIN and kind in (sectors.BASE, sectors.NEAR):
            found[x - ox, z - oz] = np.frombuffer(payload, '<f4', count*15, offset).reshape(-1, 15)
    return found


class RegionalTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not regional.LIBRARY.is_file():
            raise unittest.SkipTest('sem a biblioteca de luz em engine/build')
        temp = TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        folder = Path(temp.name)
        patch = mock.patch.object(bake, 'CACHE_DIR', folder / 'cache')
        patch.start()
        cls.addClassCleanup(patch.stop)
        source = folder / 'district.json'
        source.write_bytes((ROOT / 'tests' / 'district.json').read_bytes())
        source.with_name('plan.json').write_bytes(project.PLAN.read_bytes())
        cls.before = editing.Document(source, neighborhood=True)
        cls.before.data['world'] = deepcopy(WORLD)
        cls.package = package(folder, len(regional_city.City(cls.before).exterior_boxes()))

    def changed(self, stage, field, samples):
        after = deepcopy(self.before)
        layer = dict(id='traco', stage=stage, enabled=True, delta={})
        layer[field] = samples
        after.data['world']['layers'] = [layer]
        return after

    def build(self, after, regions):
        meta, payload, _ = regional.build(self.before, after, self.package, regions, check_cancel=lambda: None)
        return meta, payload

    def hill(self, i, j, height):
        return self.changed('sculpt', 'delta', {f'{i+a},{j+b}': height for a in (-1, 0, 1) for b in (-1, 0, 1)})

    def test_interior_relief_stays_in_its_region(self):
        after = self.hill(16, 16, .25)
        meta, payload = self.build(after, {(0, 0)})
        self.assertEqual([tuple(row['region']) for row in meta['terrain']], [(0, 0)])
        self.assertEqual(set(vertices(meta, payload)), {(0, 0)})
        row, = meta['terrain']
        heights = np.frombuffer(payload, '<f4', 33*33, row['offset']).reshape(33, 33)
        self.assertEqual(row['bounds'], [0, 0, 32, 32])
        self.assertEqual(heights[16, 16], terrain.compose(after.world, bounds=(16, 16, 16, 16))[0, 0])
        self.assertEqual(heights[16, 16], .25)

    def test_reopen_reuses_light_and_interrupted_replacement_keeps_previous_relief(self):
        after = self.hill(16, 16, .4)
        regions = {(0, 0)}
        expected = self.build(after, regions)
        replace = bake.replace

        def interrupt(file, path):
            if path.parent.name == 'lighting':
                raise InterruptedError()
            replace(file, path)

        with mock.patch.object(bake, 'replace', interrupt), self.assertRaises(InterruptedError):
            self.build(self.hill(16, 16, .7), regions)
        with mock.patch.object(regional, '_atlas_layer', side_effect=AssertionError('luz recalculada')):
            self.assertEqual(self.build(after, regions), expected)

    def test_border_relief_reaches_the_neighbour_and_the_shared_edge_matches(self):
        meta, payload = self.build(self.hill(32, 16, 2.), {(0, 0)})
        fine = vertices(meta, payload)
        self.assertLessEqual({(0, 0), (1, 0)}, set(fine))
        self.assertNotIn((2, 2), fine)
        left = fine[0, 0].reshape(33, 33, 15)[:, -1]
        right = fine[1, 0].reshape(33, 33, 15)[:, 0]
        # Posição, normal, céu e as quatro luzes do mesmo ponto visto pelas duas regiões.
        np.testing.assert_array_equal(left[:, :6], right[:, :6])
        np.testing.assert_allclose(left[:, 10], right[:, 10], atol=.05)
        light = [side[:, 11:].astype('<f4').view(np.uint8).astype(int) for side in (left.copy(), right.copy())]
        self.assertLessEqual(np.abs(light[0] - light[1]).max(), 6)

    def test_light_of_a_region_matches_the_one_solved_with_every_neighbour(self):
        after = self.hill(48, 48, 2.)
        alone = vertices(*self.build(after, {(1, 1)}))[1, 1]
        together = vertices(*self.build(after, ALL))[1, 1]
        np.testing.assert_array_equal(alone[:, :9], together[:, :9])
        self.assertGreater(alone[:, 10].mean(), .5)  # O chão aberto recebe a luz do céu.
        np.testing.assert_allclose(alone[:, 10], together[:, 10], atol=.05)
        light = [np.ascontiguousarray(rows[:, 11:]).view(np.uint8).astype(int) for rows in (alone, together)]
        self.assertLessEqual(np.abs(light[0] - light[1]).max(), 8)

    def test_paint_inside_a_region_wakes_no_neighbour(self):
        self.before.data['world']['surface'] = SURFACE
        try:
            after = self.changed('finish', 'paint', {'16,16': {'barro': 1.0}})
            meta, payload = self.build(after, regional_changes.regions(self.before, after))
        finally:
            del self.before.data['world']['surface']
        self.assertEqual([tuple(row['region']) for row in meta['terrain']], [(0, 0)])
        row, = meta['terrain']
        samples = np.frombuffer(payload, 'u1', 33*33*12, row['weights']).reshape(33, 33, 12)
        self.assertEqual(samples[16, 16].tolist(), [1, 0, 0, 0, 0, 0, 255, 0, 0, 0, 0, 0])
        self.assertEqual(row['materials'], ['terra', 'barro'])


if __name__ == '__main__':
    unittest.main()
