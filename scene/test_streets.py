"""Bairro inteiro: ruas que se cruzam, mobiliário fora do caminho, fachadas viradas para a rua e setores."""
from itertools import combinations
import io
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import numpy as np

import bake
import district
import editing
import neighborhood
import scenery
import sectors
import streets
import studio


def road(identifier, x, z, w, d, **fields):
    return dict(id=identifier, classification='street', position=[x, 0, z], size=[w, 0, d], **fields)


def lot(identifier, x, z, w=8, h=3, d=8, **fields):
    return dict(id=identifier, classification='scenery', position=[x, 0, z], size=[w, h, d], **fields)


CROSS = road('R1', 0, 0, 100, 6), road('R2', 10, 0, 6, 80)


def overlap(a, b):
    return min(a[2], b[2])-max(a[0], b[0]) > 1e-6 and min(a[3], b[3])-max(a[1], b[1]) > 1e-6


class StreetTests(unittest.TestCase):
    def document(self, *rows):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        path = Path(temp.name) / 'bairro.json'
        path.write_text(json.dumps(dict(format=1, buildings=rows)), encoding='utf-8')
        return editing.Document(path, neighborhood=True)

    def outdoors(self, *rows):
        return neighborhood.Outdoors(self.document(*rows))

    def test_crossing_paves_every_point_once(self):
        roads = self.outdoors(*CROSS).streets
        asphalt, stone = streets.paving(roads)
        pieces = [rect for _, rect in (*asphalt, *stone)]
        for a, b in combinations(pieces, 2):
            self.assertFalse(overlap(a, b), (a, b))
        area = sum((x1-x0)*(z1-z0) for _, (x0, z0, x1, z1) in asphalt)
        self.assertAlmostEqual(area, 100*6 + 80*6 - 36, 3)

    def test_furniture_leaves_crossings_and_gates_free(self):
        outdoors = self.outdoors(*CROSS)
        for street in outdoors.streets:
            items = outdoors.furniture[street.id]
            self.assertTrue(items.poles)
            others = [rect for other in outdoors.streets if other is not street
                      for rect in (outdoors.roads[other.id], *outdoors.walks[other.id])]
            for x0, x1, _, _, z0, z1, _ in streets.solids(street, items):
                self.assertFalse(any(overlap((x0, z0, x1, z1), rect) for rect in others))
        gate = (-60, -20, 60, 20)
        blocked = streets.furniture(outdoors.streets[0], outdoors.streets, [gate])
        self.assertEqual((blocked.poles, blocked.trees, blocked.cars), ([], [], []))

    def test_props_and_their_spacing_come_from_the_street(self):
        def items(**fields):
            outdoors = self.outdoors(road('R1', 0, 0, 100, 6, **fields))
            return outdoors.furniture['R1'], outdoors.lamps()

        dense, lamps = items(spacing=10, power=40, color=[.2, .4, 1])
        self.assertEqual((len(dense.poles), len(lamps)), (10, 10))
        self.assertTrue(all(lamp['power'] == 40 and lamp['color'] == [.2, .4, 1] for lamp in lamps.values()))
        bare, lamps = items(lamps=False, trees=False, cars=False)
        self.assertEqual((bare.poles, bare.trees, bare.cars, lamps), ([], [], [], {}))

    def test_building_faces_the_nearest_street_unless_told(self):
        rows = lot('N', -20, -12), lot('S', -20, 12), lot('W', 0, -25), lot('L', 20, -25), lot('F', -35, 12, turn=1)
        sites = self.outdoors(*rows, *CROSS).sites
        self.assertEqual({key: site.turn for key, site in sites.items()}, dict(N=2, S=0, W=1, L=3, F=1))

    def test_moving_a_building_keeps_the_look_of_the_others(self):
        before = self.outdoors(lot('A', -20, 12), lot('B', 30, 12), *CROSS)
        after = self.outdoors(lot('A', -24, 12), lot('B', 30, 12), *CROSS)
        self.assertEqual((before.sites['B'], before.shape('B')), (after.sites['B'], after.shape('B')))

    def test_every_kind_stands_on_the_ground_inside_its_lot(self):
        for kind in scenery.KINDS:
            side, height = scenery.LEAST[kind]
            for w, h, d in ((side, max(height, 1), side), (14, 9, 10), (side, 6, 30), (60, 60, 60)):
                with self.subTest(kind=kind, size=(w, h, d)):
                    model = scenery.build('X', kind, None, w, h, d)
                    points = np.array([p for surface in model.surfaces.values() for p in surface.positions])
                    self.assertGreater(points[:, 1].min(), -.2)
                    # Beirais, toldos e degraus passam um pouco do lote.
                    self.assertLess(np.abs(points[:, 0]).max(), w/2+1.5)
                    self.assertLess(np.abs(points[:, 2]).max(), d/2+2.5)
                    normals = np.array([n for surface in model.surfaces.values() for n in surface.normals])
                    np.testing.assert_allclose(np.linalg.norm(normals, axis=1), 1, atol=1e-3)

    def test_construction_over_a_street_and_overlapping_streets_are_refused(self):
        for rows in ((lot('A', 0, 5), *CROSS), (CROSS[0], road('R3', 20, 3, 60, 6))):
            with self.subTest(rows), self.assertRaisesRegex(ValueError, 'rua'):
                neighborhood.check(self.document(*rows), {})
        with self.assertRaisesRegex(ValueError, 'rua sem direção'):
            self.document(road('R1', 0, 0, 6, 6))
        with self.assertRaises(ValueError):
            self.document(road('R1', 0, 0, 60, 6, spacing=1))
        with self.assertRaises(ValueError):
            self.document(lot('A', 0, 0, kind='castelo'))
        with self.assertRaisesRegex(ValueError, 'igreja com menos espaço.*8 × 8 m e 4,5 m'):
            self.document(lot('A', 0, 0, kind='igreja'))

    def test_editor_fields_change_one_building_and_null_returns_to_automatic(self):
        document = self.document(lot('A', -20, 12), *CROSS)
        content = studio.contents(document.data)

        def change(rows, identifier, **fields):
            return district.edit(rows, content, dict(op='fields', id=identifier, fields=fields))[0]

        rows = change(document.data['buildings'], 'A', kind='predio', color='sage')
        self.assertEqual((rows[0]['kind'], rows[0]['color']), ('predio', 'sage'))
        self.assertEqual(rows[1:], document.data['buildings'][1:])
        self.assertNotIn('color', change(rows, 'A', color=None)[0])
        with self.assertRaisesRegex(ValueError, 'ajuste desconhecido'):
            change(rows, 'A', spacing=20)
        rows, _ = district.edit(rows, content, dict(op='street', position=[0, 60], size=[60, 0, 6]))
        self.assertEqual((rows[-1]['id'], rows[-1]['classification']), ('R3', 'street'))

    def test_sectors_split_by_place_and_distance_and_round_trip(self):
        vertices = np.zeros((3, 15), dtype='<f4')
        vertices[:, 0], vertices[:, 1] = [0, 1, 0], [0, 0, 1]
        pieces = []
        for x in (10., 60.):
            for flags in (scenery.OCCLUDER, 0, scenery.DETAIL, scenery.COARSE):
                mesh = bake.Mesh(vertices.copy(), np.array([0, 1, 2], dtype='<u4'))
                mesh.vertices[:, 0] += x
                pieces.append((x, 5., flags, mesh))
        chunks = sectors.group(pieces, bake.join_meshes)
        self.assertEqual({(chunk.sector, chunk.kind) for chunk in chunks},
                         {((i, 0), kind) for i in (0, 1) for kind in (sectors.BASE, sectors.NEAR, sectors.FAR)})
        out = io.BytesIO()
        sectors.write(out, chunks, 1234)
        data = out.getvalue()
        magic, count, batches, stride, _, size = sectors.HEADER.unpack_from(data)
        self.assertEqual((magic, count, batches, stride, size), (b'SEC1', 6, 8, sectors.VERTEX, 1234))
        end = 0
        for i in range(count):
            row = sectors.CHUNK.unpack_from(data, sectors.HEADER.size + i*sectors.CHUNK.size)
            vertex_count, indices, offset = row[-3:]
            stored = np.frombuffer(data, '<f4', vertex_count*15, offset).reshape(-1, 15)
            self.assertTrue((np.abs(stored[:, :3] - row[:3]) <= row[3:6]).all(), (row, stored[:, :3]))
            index = np.frombuffer(data, '<u4', indices, offset + vertex_count*sectors.VERTEX)
            self.assertLess(index.max(), vertex_count)
            end = offset + vertex_count*sectors.VERTEX + indices*4
        self.assertEqual(end, len(data))


if __name__ == '__main__':
    unittest.main()
