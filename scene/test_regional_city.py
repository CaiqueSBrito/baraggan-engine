"""A reconstrução regional do exterior deve dar o mesmo que o preparo inteiro."""

from collections import Counter
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import acoustics
import bake
import editing
import neighborhood
import regional_city
import sectors


def road(identifier, x, z, path, **fields):
    return dict(id=identifier, classification='street', position=[x, 0, z], path=path, **fields)


def house(identifier, x, z, w=8, h=3, d=8, **fields):
    return dict(id=identifier, classification='scenery', position=[x, 0, z], size=[w, h, d], **fields)


ROWS = (road('R1', 0, 0, [[-110, 0], [110, 0]], width=6, sidewalk=2, kind='residencial'),
        road('R2', 60, 0, [[0, -100], [0, 100]], width=5, sidewalk=1.5),
        house('A', -80, 12), house('B', -68, 12), house('C', -30, -12), house('D', 30, 12), house('E', 90, -40))


def world(*layers, river=2.5):
    return dict(format=1, id='mundo', enabled=True,
                grid=dict(origin=[-128, -128], size=[256, 256], spacing=2, region=32),
                material='grounds_earth', spawn=[0, 20], base=dict(kind='flat', height=3), layers=list(layers),
                infrastructure=dict(
                    R1=dict(kind='road', mode='follow', path=[[-110, 0], [110, 0]], levels=[], width=8, blend=3,
                            maxSlope=20),
                    rio=dict(kind='river', path=[[-100, 80], [-40, 90]], levels=[2, 1.5], width=river, depth=1,
                             blend=2)))


def first_face(mesh):
    """Redução falsa que sempre compensa fundir o bloco."""
    return bake.Mesh(mesh.vertices, mesh.indices[:3])


def layers():
    """Atlas falso: cada material ganha a sua camada na primeira vez."""
    found = {}
    return lambda material: found.setdefault(material, len(found))


def faces(chunks):
    """Triângulos desenhados por (faixa, sinalizadores), sem depender da ordem em que foram juntados."""
    found = Counter()
    for chunk in chunks:
        for flags, mesh in chunk.parts:
            corners = mesh.vertices[mesh.indices].reshape(-1, 3, mesh.vertices.shape[1])
            found.update((chunk.kind, flags, corner.tobytes()) for corner in corners)
    return found


class RegionalCityTest(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        patch = mock.patch.object(bake, 'CACHE_DIR', self.folder / 'cache')
        patch.start()
        self.addCleanup(patch.stop)
        self.layer_of = layers()

    def document(self, rows=ROWS, ground=None, relief=True):
        path = self.folder / 'bairro.json'
        data = dict(format=1, buildings=list(rows))
        if relief:
            data['world'] = ground or world()
        path.write_text(json.dumps(data), encoding='utf-8')
        return editing.Document(path, neighborhood=True)

    def full(self, doc):
        chunks, _ = neighborhood._Neighborhood(doc, [], None).chunks(bake.Cache(), self.layer_of,
                                                                       reduce_hlod=first_face)
        found = {}
        for chunk in chunks:
            if chunk.domain != sectors.TERRAIN:
                found.setdefault((*chunk.sector, chunk.domain), []).append(chunk)
        return found

    def check(self, old_doc, new_doc, rects=()):
        before, after = regional_city.City(old_doc), regional_city.City(new_doc)
        dirty = regional_city.diff(before, after, list(rects))
        published, expected = self.full(old_doc), self.full(new_doc)
        for key, chunks in regional_city.families(after, dirty, self.layer_of, bake.Cache(), first_face).items():
            if chunks:
                published[key] = chunks
            else:
                published.pop(key, None)
        self.assertEqual(set(published), set(expected))
        for key in expected:
            self.assertEqual(faces(published[key]), faces(expected[key]), key)
        return dirty

    def test_moving_a_building_rebuilds_only_its_surroundings(self):
        rows = [house('A', -80, 14) if row['id'] == 'A' else row for row in ROWS]
        dirty = self.check(self.document(), self.document(rows))
        self.assertIn((-1, 0), dirty.blocks)
        self.assertNotIn((1, -1), dirty.sectors)

    def test_colliders_replace_the_exterior_tail_of_the_package(self):
        old, new = self.document(), self.document([row for row in ROWS if row['id'] != 'E'])
        before, after = regional_city.City(old), regional_city.City(new)
        published = len(before.exterior_boxes())
        change = regional_city.exterior(before, after, published + 7)
        self.assertEqual(change['first'], 7)
        self.assertLess(len(change['boxes']), published)
        self.assertTrue(all(0 <= box['sound'] < len(acoustics.MATERIALS) for box in change['boxes']))
        self.assertIsNone(regional_city.exterior(before, regional_city.City(old), published + 7))

    def test_removing_the_neighbour_dissolves_the_block(self):
        self.check(self.document(), self.document([row for row in ROWS if row['id'] != 'B']))

    def test_without_relief_the_flat_earth_follows_the_new_edge(self):
        rows = [house('E', 90, -90) if row['id'] == 'E' else row for row in ROWS]
        self.check(self.document(relief=False), self.document(rows, relief=False))

    def test_changing_a_road_and_a_river(self):
        rows = [road('R2', 60, 0, [[0, -100], [0, 40]], width=5, sidewalk=1.5) if row['id'] == 'R2' else row
                for row in ROWS]
        dirty = self.check(self.document(), self.document(rows, world(river=4)))
        self.assertTrue(dirty.profiles)
        self.assertTrue(dirty.terrain)

    def test_sculpting_under_a_following_road_redrapes_that_stretch(self):
        layer = dict(id='morro', stage='sculpt', enabled=True,
                     delta={f'{i},{j}': 1.5 for i in range(20, 24) for j in range(62, 67)})
        dirty = self.check(self.document(), self.document(ground=world(layer)),
                           [(-88., -4., -82., 4.)])
        self.assertTrue(dirty.sectors)
        self.assertFalse(dirty.blocks)
        self.assertTrue(all(i < 0 for i, _ in dirty.sectors), dirty.sectors)


if __name__ == '__main__':
    unittest.main()
