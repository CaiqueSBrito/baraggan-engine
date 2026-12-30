"""Bairro inteiro: ruas que se cruzam, mobiliário fora do caminho, fachadas viradas para a rua e setores."""
import io
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import numpy as np

import bake
import district
import editing
import furniture
import neighborhood
import paving
import scenery
import sectors
import streets
import studio
import terrain_grid


def road(identifier, x, z, w, d, **fields):
    return dict(id=identifier, classification='street', position=[x, 0, z], size=[w, 0, d], **fields)


def lot(identifier, x, z, w=8, h=3, d=8, **fields):
    return dict(id=identifier, classification='scenery', position=[x, 0, z], size=[w, h, d], **fields)


CROSS = road('R1', 0, 0, 100, 6), road('R2', 10, 0, 6, 80)


def build(*pairs):
    """Plano de ruas com os pares (identificador, campos), como o bairro os monta."""
    return streets.layout([streets.street(identifier, fields) for identifier, fields in pairs])


def crossings():
    """Cruzamento em X, em T e a 35 graus, cada um como plano de ruas."""
    return dict(
        X=build(('R1', dict(position=[0, 0, 0], size=[100, 0, 6])), ('R2', dict(position=[0, 0, 0], size=[6, 0, 80]))),
        T=build(('R1', dict(position=[0, 0, 0], size=[100, 0, 6])), ('R2', dict(position=[10, 0, -20], size=[6, 0, 40]))),
        diagonal=build(('R1', dict(position=[0, 0, 0], size=[100, 0, 6])),
                       ('R2', dict(position=[0, 0, 0], path=[[-40, -28], [40, 28]]))))


def grid(plan, step=.7):
    """Pontos numa grade sobre as pistas do plano, deslocada para não cair nas arestas."""
    corners = np.array([p for polys in plan.roads.values() for poly in polys for p in poly], float)
    (x0, z0), (x1, z1) = corners.min(0), corners.max(0)
    x, z = np.meshgrid(np.arange(x0, x1, step)+step/3, np.arange(z0, z1, step)+step/3)
    return np.column_stack([x.ravel(), z.ravel()])


def furnish(plan):
    return {road.id: streets.furniture(road, plan) for road in plan.streets}


def gap(point, line):
    """Distância do ponto à linha poligonal."""
    a, b = line[:-1], line[1:]
    d = b-a
    t = np.clip(((point-a)*d).sum(1)/(d*d).sum(1), 0, 1)
    return np.hypot(*(a+t[:, None]*d-point).T).min()


def inside_triangle(points, tri):
    (ax, az), (bx, bz), (cx, cz) = tri
    det = (bz-cz)*(ax-cx)+(cx-bx)*(az-cz)
    u = ((bz-cz)*(points[:, 0]-cx)+(cx-bx)*(points[:, 1]-cz))/det
    v = ((cz-az)*(points[:, 0]-cx)+(ax-cx)*(points[:, 1]-cz))/det
    return (u > 0) & (v > 0) & (u+v < 1)


def inside_convex(points, poly):
    """Amostras dentro de um polígono convexo, de qualquer lado da volta."""
    sides = [(b[0]-a[0])*(points[:, 1]-a[1])-(b[1]-a[1])*(points[:, 0]-a[0]) for a, b in zip(poly, poly[1:]+poly[:1])]
    return np.all([s >= 0 for s in sides], axis=0) | np.all([s <= 0 for s in sides], axis=0)


def cover(sectors, levels, points):
    """Quantas faces planas nos níveis da pista cobrem cada ponto."""
    count = np.zeros(len(points), int)
    for model in sectors.values():
        for surface in model.surfaces.values():
            xyz = np.array(surface.positions, float)
            for face in surface.faces:
                tri = xyz[list(face)]
                if np.ptp(tri[:, 1]) < 1e-9 and any(abs(tri[0, 1]-level) < 1e-9 for level in levels):
                    count += inside_triangle(points, tri[:, [0, 2]])
    return count


def box_corners(solid):
    """Cantos, no chão, da caixa de um colisor (centro, medidas e eixo X)."""
    (cx, _, cz), (sx, _, sz), (ax, az) = solid['center'], solid['size'], solid['axis']
    return [(cx+u*sx/2*ax-v*sz/2*az, cz+u*sx/2*az+v*sz/2*ax) for u, v in ((-1, -1), (1, -1), (1, 1), (-1, 1))]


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
        # Sem buracos, que são sorteados por rua: aqui a pista, a pintura e os remendos ficam sozinhos.
        for name, plan in crossings().items():
            with self.subTest(name), mock.patch.object(paving, '_holes', return_value=[]):
                sectors_ = paving.build(plan, furnish(plan), sectors.SIZE)
                points = grid(plan)
                counts = cover(sectors_, [-road.curb for road in plan.streets], points)
                asphalt, medians = np.zeros(len(points), bool), np.zeros(len(points), bool)
                for road in plan.streets:
                    asphalt |= np.any([inside_convex(points, poly) for poly in plan.roads[road.id]], axis=0)
                    medians |= np.any([inside_convex(points, poly) for poly in plan.medians[road.id]], axis=0)
                inside = asphalt & ~medians
                self.assertGreater(inside.sum(), 500)
                self.assertTrue(np.all(counts[inside] == 1), (name, points[inside & (counts != 1)][:5]))

    def test_furniture_leaves_the_other_streets_free(self):
        for name, plan in crossings().items():
            for road in plan.streets:
                with self.subTest(name, road=road.id):
                    items = streets.furniture(road, plan)
                    self.assertTrue(items.poles)
                    others = [poly for other in plan.streets if other is not road for poly in plan.roads[other.id]]
                    for solid in streets.solids(road, items):
                        for corner in box_corners(solid):
                            point = np.array([corner])
                            self.assertFalse(any(inside_convex(point, poly)[0] for poly in others), (name, road.id, corner))
        plan = crossings()['X']
        blocked = streets.furniture(plan.streets[0], plan, [(-60, -20, 60, 20)])
        self.assertEqual((blocked.poles, blocked.trees, blocked.cars), ([], [], []))

    def test_wires_hang_from_the_insulators_when_the_street_turns(self):
        posts, model = ((0., 0., 0.), (18., 7., .5)), scenery.Model()
        furniture.wires(model, *posts, furniture.Random(1))
        points = np.array([p for surface in model.surfaces.values() for p in surface.positions])
        for x, z, turn in posts:
            pole = scenery.Model()
            furniture.pole(pole, furniture.Random(1))
            placed = scenery.Model()
            scenery.place(placed, pole, x, z, turn)
            tops = np.array([p for p in placed.surfaces[0, 'electrical_ivory'].positions if p[1] > 8.9])
            self.assertTrue(len(tops))
            for top in tops:
                self.assertLess(np.linalg.norm(points-top, axis=1).min(), .06)
        middle = points[np.hypot(points[:, 0]-9, points[:, 2]-3.5) < 1.5]
        self.assertLess(middle[:, 1].max(), 8.93-.15)

    def test_curves_keep_wires_off_the_lots_and_cars_on_the_road(self):
        for bend in (1, -1):
            plan = build(('C', dict(position=[0, 0, 0], kind='residencial', width=8, spacing=40, crossings=False,
                                    path=[[-60, 0], [-15, 0], [0, 6*bend], [6, 20*bend], [6, 70*bend]])))
            road, items = plan.streets[0], furnish(plan)['C']
            self.assertTrue(items.cars)
            posts = streets.posts(road, items)
            for (x, z, _), (u, v, _) in zip(posts, posts[1:]):
                if np.hypot(u-x, v-z) > 10:
                    self.assertLess(road.line.nearest(((x+u)/2, (z+v)/2))[0], road.edge+1.7)
            for solid in streets.solids(road, items):
                if solid['sound'] == 'metal' and solid['size'][0] > 4:
                    for corner in box_corners(solid):
                        self.assertLess(road.line.nearest(corner)[0], road.edge)

    def test_drops_reach_the_front_without_crossing_another_building(self):
        rows = lot('N', -20, -12), lot('S', -20, 12, w=40), lot('T', -20, 24, h=6), road('R1', 0, 0, 100, 6)
        outdoors = self.outdoors(*rows)
        self.assertEqual(set(outdoors.drops), {'N', 'S'})  # T fica atrás de S.
        for key, drop in outdoors.drops.items():
            points = np.array([p for surface in furniture.drop(drop).surfaces.values() for p in surface.positions])
            # Nenhum cabo entra na própria casa.
            x, _, z = outdoors.fields[key]['position']
            wide = outdoors.fields[key]['size'][0]/2
            inside = (np.abs(points[:, 0]-x) < wide-.01) & (np.abs(points[:, 2]-z) < 3.99)
            self.assertFalse(inside.any(), key)

    def test_street_furniture_leaves_the_doors_free(self):
        plan = build(('R', dict(position=[0, 0, 0], path=[[-50, 0], [50, 0]], kind='residencial', bins=6)))
        street = plan.streets[0]
        doors = [(float(x), side*street.reach) for x in range(-48, 49, 6) for side in (-1, 1)]
        placed = [item for item in streets.furniture(street, plan, (), doors).items if item[0] in ('lixeira', 'saco', 'proibido')]
        self.assertTrue(placed)
        for kind, x, z, *_ in placed:
            self.assertGreater(min(abs(x-u) for u, v in doors if (v > 0) == (z > 0)), furniture.SIZE[kind][0]+.7)

    def test_hole_bottoms_sit_between_the_curb_levels(self):
        plan = build(('R1', dict(position=[0, 0, 0], path=[[-50, 0], [50, 0]], kind='beco', width=12, holes=12)))
        sectors_ = paving.build(plan, furnish(plan), sectors.SIZE)
        depths = [y for model in sectors_.values() for (flags, _), surface in model.surfaces.items() if not flags
                  for _, y, _ in surface.positions if y < -.0505]  # Sem a brita solta, que é detalhe.
        self.assertTrue(depths)
        self.assertTrue(all(-.088 <= y <= -.056 for y in depths), (min(depths), max(depths)))

    def test_curve_passes_through_its_points(self):
        road = streets.street('C', dict(position=[100, 0, 50], path=[[0, 0], [20, 0], [30, 10], [30, 30]], width=6))
        self.assertFalse(road.straight)
        line = np.array(road.line.points, float)
        for point in np.array(road.path, float):
            self.assertLess(gap(point, line), .01, point)

    def test_network_has_one_node_per_crossing(self):
        centers = dict(X=(0, 0), T=(10, 0), diagonal=(0, 0))
        for name, plan in crossings().items():
            with self.subTest(name):
                net = streets.network(plan)
                self.assertEqual(len(net['nodes']), 1)
                node = net['nodes'][0]
                self.assertEqual(sorted(node['ways']), ['R1', 'R2'])
                self.assertLess(np.hypot(node['x']-centers[name][0], node['z']-centers[name][1]), 3.)
                self.assertEqual(len(net['ways']), 2)
                self.assertEqual(len(net['crossings']), sum(len(spans) for spans in plan.crosswalks.values()))
                for crossing in net['crossings']:
                    road = plan.by_id[crossing['way']]
                    self.assertLess(gap(np.array([crossing['x'], crossing['z']]), np.array(road.line.points, float)), .01)

    def test_props_and_their_spacing_come_from_the_street(self):
        def items(**fields):
            outdoors = self.outdoors(road('R1', 0, 0, 100, 6, **fields))
            return outdoors.furniture['R1'], outdoors.lamps()

        dense, lamps = items(spacing=10, power=40, color=[.2, .4, 1])
        self.assertEqual((len(dense.poles), len(lamps)), (10, 10))
        self.assertTrue(all(lamp['power'] == 40 and lamp['color'] == [.2, .4, 1] for lamp in lamps.values()))
        bare, lamps = items(lamps=False, trees=False, cars=False)
        self.assertEqual((bare.poles, bare.trees, bare.cars, lamps), ([], [], [], {}))

    def test_canopy_changes_only_the_near_leaves(self):
        def meshes(canopy):
            plan = build(('R', dict(position=[0, 0, 0], path=[[-40, 0], [40, 0]], kind='residencial', planting=8, canopy=canopy)))
            yield from paving.build(plan, furnish(plan), sectors.SIZE).items()
            yield 'praca', scenery.build('P', 'praca', None, 24, 1, 24, canopy=canopy)

        def split(canopy):
            leaves, rest = {}, {}
            for place, model in meshes(canopy):
                for key, s in model.surfaces.items():
                    if key == (scenery.DETAIL, scenery.TREE_LEAF):
                        leaves[place] = len(s.faces)
                    else:
                        rest[place, key] = s.positions, s.normals, s.uv, s.ao, s.faces
            return leaves, rest

        sparse, plain, dense = split(.25), split(1), split(2)
        self.assertEqual(sparse[1], plain[1])
        self.assertEqual(dense[1], plain[1])
        self.assertGreater(len(plain[0]), 1)
        for place, count in plain[0].items():
            self.assertLess(sparse[0][place], count)
            self.assertEqual(dense[0][place], 2*count)

    def test_painted_ground_stays_whole_in_the_sectors_without_houses(self):
        document = self.document()
        document.data['world'] = dict(
            format=1, id='mundo', enabled=True, grid=dict(origin=[-32, -32], size=[64, 64], spacing=1, region=32),
            material='grounds_earth', spawn=[0, 20], base=dict(kind='flat', height=3), layers=[])
        place = neighborhood._Neighborhood(document, [], None)
        with TemporaryDirectory() as folder, mock.patch.object(bake, 'CACHE_DIR', Path(folder)):
            chunks, _ = place.chunks(bake.Cache(), lambda material: 5, reduce_hlod=None)
        ground = {chunk.sector for chunk in chunks if chunk.domain == sectors.TERRAIN}
        grid = document.data['world']['grid']
        self.assertEqual(ground, {terrain_grid.region_key(grid, rx, rz) for rx in (0, 1) for rz in (0, 1)})
        anchor = place.anchor(bake.make_mesh, 5)
        self.assertEqual(anchor.indices.size, 3)
        self.assertLess(anchor.vertices[:, 1].max(), 3)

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

    def test_each_window_light_faces_a_lit_pane_set_back_in_the_wall(self):
        seen = 0
        for kind, shape in dict(casa=(13, 6, 12), predio=(14, 12, 12), comercio=(14, 7, 13), galpao=(16, 6, 20),
                                igreja=(14, 8, 22), praca=(14, 1, 14)).items():
            for identifier in 'ABC':
                with self.subTest(kind=kind, identifier=identifier):
                    model = scenery.build(identifier, kind, None, *shape, lamp=False)
                    glow = model.surfaces.get((0, 'window_glow'))
                    points = np.array(glow.positions if glow else []).reshape(-1, 3)
                    lights = dict(scenery.window_lights(identifier, kind, *shape, 0., 0., 0))
                    for light in lights.values():
                        x, y, z = light['position']
                        out = np.sign(light['direction'])*(1, 0, 1)
                        # Do bulbo para dentro: 30 cm até a parede e mais a profundidade do vão.
                        gap = ((x, y, z)-points) @ out
                        near = points[(gap > .42) & (gap < .6) & (np.abs(points[:, 1]-y) < 3.5)]
                        near = near[np.abs((near-(x, y, z)) @ (abs(out[2]), 0, abs(out[0]))) < 1.8]
                        self.assertGreaterEqual(len(near), 4)
                        seen += 1
                    if kind != 'igreja':  # A rosácea também acende.
                        self.assertEqual(bool(lights), bool(len(points)))
        self.assertGreater(seen, 20)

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
        rows, _ = district.edit(rows, content, dict(op='street', path=[[-30, 60], [30, 60]], width=6))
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

    def test_plate_takes_any_street_name(self):
        def vertices(name):
            model = scenery.Model()
            furniture.build('placa', model, [(name, 0)])
            return sum(len(surface.positions) for surface in model.surfaces.values())

        self.assertGreater(vertices("Rua da Caixa d'Água Ñ Ü 🚦"), 0)
        self.assertEqual(vertices('Ñ'), vertices('N'))
        self.assertEqual(vertices('Ü'), vertices('U'))


if __name__ == '__main__':
    unittest.main()
