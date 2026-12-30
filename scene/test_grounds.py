"""Telhado e terreno seguem o contorno: sem buraco no chão, sem goteira e sem peça dentro dos cômodos."""
from random import Random
import unittest

import numpy as np

import grounds
import house
from structure import Invalid


def plan(*rects, **doors):
    """Cada retângulo é um cômodo: x0, z0, x1, z1 e, se não for o térreo, o pavimento."""
    rooms = [dict(id=f'c{i}', rect=list(rect[:4]), floor=rect[4] if len(rect) > 4 else 0) for i, rect in enumerate(rects)]
    for path, center in doors.items():
        room, side = path.split('_')
        rooms[int(room[1:])][side] = dict(door=center, width=1.)
    return dict(rooms={f"Cômodo {room['id']}": room for room in rooms})


SHAPES = dict(
    compacta=plan((-1, 2, 5, 8), c0_north=4.03),
    em_l=plan((-2.5, -.7, 7.5, 6), (2.5, 6, 7.5, 13), c0_north=-1, c0_south=0),
    em_t=plan((-5, 4, 9, 8), (0, 8, 4, 14), c0_north=8),
    recuo_na_frente=plan((-2.5, 2, 7.5, 8), (-2.5, -3, 1, 2), c0_north=4.03),
    patio=plan((-3, 0, 9, 3), (-3, 3, 0, 9), (6, 3, 9, 9), (-3, 9, 9, 12), c0_south=3),
    andar_na_frente=plan((-2.5, -.7, 7.5, 6), (-2.5, 6, 7.5, 13), (-2.5, -.7, 7.5, 6, 1)),
    andar_nos_fundos=plan((-2.5, -.7, 7.5, 6), (-2.5, 6, 7.5, 13), (-2.5, 6, 7.5, 13, 1)),
    andar_no_meio=plan((-3, 0, 9, 12), (1, 4, 5, 8, 1)),
    torre=plan((-3, 0, 9, 5), (-3, 0, 2, 5, 1), (-3, 0, 2, 5, 2)),
    separada=plan((-2.5, -.7, 6, 6), (6.4, 0, 9, 3)),
    cheia=plan((-6.2, 3, 9.6, 18.9), c0_north=0),
)


def triangles(outlines, entrances):
    names = grounds.MESH_MATERIALS
    result = {}
    for name, positions, faces in grounds.meshes(lambda p, n, uv, layer, ao, faces: (layer, p, faces),
                                                 {name: name for name in names}, outlines, entrances):
        if faces:
            result[name] = np.array(positions)[np.array(faces)]
    return result


def cross(a, b):
    return a[..., 0]*b[..., 1] - a[..., 1]*b[..., 0]


def covered(points, faces):
    """Quais pontos (x, z) têm alguma face na vertical deles."""
    a, b, c = (faces[:, i][:, [0, 2]] for i in range(3))
    result = np.zeros(len(points), bool)
    for u, v, w in zip(a, b, c):
        area = cross(v-u, w-u)
        if abs(area) > 1e-9:
            sides = [cross(q-p, points-p) / area for p, q in ((u, v), (v, w), (w, u))]
            result |= np.min(sides, axis=0) >= -1e-9
    return result


def grid(x0, z0, x1, z1, step=.31):
    return np.stack(np.meshgrid(np.arange(x0+.013, x1, step), np.arange(z0+.017, z1, step)), -1).reshape(-1, 2)


def within(points, rects, margin=0.):
    x, z = points.T
    return np.any([(a+margin < x) & (x < c-margin) & (b+margin < z) & (z < d-margin) for a, b, c, d in rects], axis=0)


class GroundsTests(unittest.TestCase):
    def shapes(self):
        for name, data in SHAPES.items():
            with self.subTest(name):
                built = house.build(data)
                yield built, triangles(built.outlines, built.entrances)

    def test_every_room_has_a_roof_above_it(self):
        for built, faces in self.shapes():
            # O tabuleiro fecha as frestas entre as telhas.
            tiles = np.concatenate([faces['grounds_clay'], faces[grounds._WOOD]])
            for level, rects in enumerate(built.outlines):
                above = built.outlines[level+1] if level+1 < len(built.outlines) else ()
                points = np.concatenate([grid(*rect) for rect in rects])
                points = points[~within(points, above, -.02)] if above else points
                roof = tiles[tiles[..., 1].min(axis=1) > 3*level+2.9]
                self.assertTrue(covered(points, roof).all())

    def test_nothing_from_outside_enters_a_room(self):
        for built, faces in self.shapes():
            points = np.concatenate([part.reshape(-1, 3) for part in faces.values()])
            for level, rects in enumerate(built.outlines):
                height = points[:, 1]-3*level
                inside = points[(.05 < height) & (height < 2.8)]
                self.assertFalse(within(inside[:, [0, 2]], rects, .11).any())

    def test_ground_fills_the_lot_around_the_house_and_stops_at_it(self):
        for built, faces in self.shapes():
            floor = np.concatenate([part[np.ptp(part[..., 1], axis=1) < 1e-6] for name, part in faces.items()
                                    if name in (grounds._EARTH, grounds._CONCRETE)])
            floor = floor[abs(floor[:, 0, 1]) < .04]
            points = grid(-7, -7, 12, 20, .23)
            house_, hit = within(points, built.outlines[0]), covered(points, floor)
            self.assertTrue(hit[~house_].all())
            self.assertFalse(hit[within(points, built.outlines[0], .02)].any())

    def test_garden_solids_leave_the_house_and_its_doors_free(self):
        for built, _ in self.shapes():
            boxes, _ = grounds.build(built.outlines, built.entrances)
            for box in boxes:
                if 'part' in box or not box['solid']:
                    continue
                (x, _, z), (w, _, d) = box['center'], box['size']
                corners = np.array([(x+i*w/2, z+j*d/2) for i in (-1, 0, 1) for j in (-1, 0, 1)])
                self.assertFalse(within(corners, built.outlines[0]).any())
                for u, v, sign in built.entrances:
                    self.assertFalse(within(corners, [(u-.6, min(v, v+sign), u+.6, max(v, v+sign))]).any())

    def test_broken_plaster_is_cut_out_of_the_wall_and_the_bricks_stay_inside_it(self):
        for seed in range(40):
            with self.subTest(seed=seed):
                rng, wall = Random(seed), grounds._Surface()
                wounds = [grounds._wound(rng, -1.6, -1.6+rng.uniform(.5, 1.25), 0., rng.uniform(.4, .8), grounded=True),
                          grounds._wound(rng, .2, .2+rng.uniform(.5, 1.25), .9, .9+rng.uniform(.4, .8), grounded=False)]
                grounds._sheet(wall, -2., 2., 0., 2.4, lambda x, y: 1., [(-.3, .1, 1., 2.)], wounds)
                a, b, c = np.moveaxis(np.array(wall.positions)[np.array(wall.faces)], 1, 0)
                areas = -cross((b-a)[:, :2], (c-a)[:, :2])/2
                self.assertGreater(areas.min(), 0.)  # Tudo virado para a rua.
                open_ = sum(abs(cross(q-p, r-p))/2 for wound in wounds for band in wound.bands()
                            for p, q, r in (np.array(band)[[0, 1, 2]], np.array(band)[[0, 2, 3]]))
                self.assertAlmostEqual(areas.sum(), 4.*2.4-.4-open_, places=6)
                near = {name: grounds._Surface() for name in (grounds._CONCRETE, grounds._CLAY)}
                far = {name: grounds._Surface() for name in near}
                for wound in wounds:
                    grounds._bare(far, near, rng, wound)
                bricks = np.array(near[grounds._CLAY].positions)
                self.assertGreater(bricks[:, 2].min(), 0.)
                self.assertGreater(np.array(near[grounds._CONCRETE].positions)[:, 2].min(), bricks[:, 2].min()+.01)

    def test_room_past_the_walls_of_the_lot_is_refused(self):
        with self.assertRaisesRegex(Invalid, 'fora do terreno'):
            house.build(plan((-2, 0, 11.5, 6)))


if __name__ == '__main__':
    unittest.main()
