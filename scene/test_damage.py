import unittest

import damage
import district
import house
from structure import Building, Invalid, bounds, intersects


WALL = 'A/wall/main/north'
FLOOR = 'A/room/main/floor'
CEILING = 'A/room/main/ceiling'
KITCHEN_WALL = 'A/wall/cozinha/south'


def hit(identifier=WALL, **changes):
    return dict(dict(id=identifier, x=3, z=0, height=1, pd=2, radius=.35, side=1), **changes)


def fixture(core='concrete', *, narrow=False, alternative=False, vertical=False):
    building = Building('A', 'playable', (0, 0, 0))
    base = building.add('foundation', 'foundation')
    room = building.add('room/main', 'room', floor=0)
    plan = house.Plan(building)

    def box(x0, x1, y0, y1, z0, z1, material, **fields):
        ranges = ((z0, z1), (y0, y1), (x0, x1)) if vertical else ((x0, x1), (y0, y1), (z0, z1))
        spec = dict(center=[(a+b)/2 for a, b in ranges], size=[b-a for a, b in ranges], material=material, **fields)
        plan.boxes.append(spec)
        return spec

    floor = building.part('room/main/floor', 'floor', [room],
                          [box(0, 6, -.12, 0, -2, 2, 'parquet')], [base], 'concrete', thickness=.12, floor=0)

    def wall(path, lo, hi):
        parts = [box(lo, hi, 0, 2.8, -.05, .05, 'limewash', wallCore=True, solid=True),
                 box(lo, hi, 0, 2.8, -.075, -.05, 'sage'),
                 box(lo, hi, 0, 2.8, .05, .075, 'wainscot_petrol')]
        a, b = ((0, lo), (0, hi)) if vertical else ((lo, 0), (hi, 0))
        return building.part(path, 'wall', [room], parts, [floor], core,
                             floor=0, a=a, b=b, height=2.8, thickness=.10, bearing=True)

    supports = [wall('wall/main/north', 2.55, 3.45) if narrow else wall('wall/main/north', 0, 6)]
    if alternative:
        supports.append(wall('wall/main/alternate', 4.6, 5.4))
    building.part('room/main/ceiling', 'ceiling', [room],
                  [box(0, 6, 2.8, 2.94, -2, 2, 'limewash')], supports, 'concrete', thickness=.14, floor=0)
    building.validate()
    return plan


def occupies(boxes, x, y, z):
    return any(all(lo < p < hi for (lo, hi), p in zip(bounds(box), (x, y, z))) for box in boxes)


class DamageTests(unittest.TestCase):
    def assertShared(self, plan, entity):
        indices = {id(box) for box in plan.boxes}
        self.assertTrue(entity.boxes)
        for box in entity.boxes:
            self.assertIn(id(box), indices)
            self.assertGreater(min(box['size']), 0)

    def test_cavity_only_affects_the_entry_face_on_both_axes(self):
        for vertical in (False, True):
            for side in (-1, 1):
                with self.subTest(vertical=vertical, side=side):
                    plan = fixture(vertical=vertical)
                    wall = plan.building.entities[WALL]
                    x, z = (0, 3) if vertical else (3, 0)
                    damage.apply(plan, [hit(x=x, z=z, side=side)])
                    self.assertEqual(plan.damage['hits'][0]['result'], 'Rombo pequeno (não atravessou)')
                    for offset, covered in ((.047, False), (.062, False), (-.047, True), (-.062, True)):
                        delta = offset * side
                        self.assertEqual(occupies(wall.boxes, x+delta if vertical else x, 1,
                                                   z if vertical else z+delta), covered)
                    self.assertShared(plan, wall)

    def test_through_hit_clears_solid_passage_and_keeps_distant_wall(self):
        plan = fixture()
        wall = plan.building.entities[WALL]
        all_boxes, wall_boxes = plan.boxes, wall.boxes
        floor = plan.building.entities[FLOOR].boxes[0]
        damage.apply(plan, [hit(pd=4, radius=1.5)])
        clearance = ((2.74, 3.26), (0, 1.9), (-.076, .076))
        self.assertFalse(any(intersects(bounds(box), clearance) for box in wall.boxes))
        self.assertTrue(occupies(wall.boxes, .3, 1, 0))
        self.assertTrue(occupies(wall.boxes, .3, 1, .062))
        self.assertTrue(occupies(wall.boxes, .3, 1, -.062))
        self.assertIs(plan.boxes, all_boxes)
        self.assertIs(wall.boxes, wall_boxes)
        self.assertIs(plan.building.entities[FLOOR].boxes[0], floor)
        self.assertTrue(any(box.get('wallCore') for box in wall.boxes))
        self.assertTrue(all(box.get('solid') for box in wall.boxes if box.get('wallCore')))
        self.assertShared(plan, wall)
        self.assertEqual(plan.damage['unsupported'], [])
        self.assertEqual(plan.damage['hits'][0]['result'], 'Rombo grande (atravessou)')

    def test_same_pd_has_material_response_and_rupture_stays_local(self):
        for material, remains, result in (('wood', False, 'Rombo grande (atravessou)'),
                                          ('concrete', True, 'Rombo pequeno (não atravessou)')):
            with self.subTest(material=material):
                plan = fixture(material)
                wall = plan.building.entities[WALL]
                damage.apply(plan, [hit()])
                self.assertEqual(occupies(wall.boxes, 3, 1, 0), remains)
                self.assertEqual(wall.components['damage']['core'], material)
                self.assertEqual(wall.components['damage']['hits'], plan.damage['hits'])
                self.assertEqual(plan.damage['hits'][0]['result'], result)
        plan = fixture()
        wall = plan.building.entities[WALL]
        damage.apply(plan, [hit(pd=5, radius=.12)])
        self.assertEqual(plan.damage['hits'][0]['result'], 'Ruptura localizada')
        self.assertFalse(occupies(wall.boxes, 3, 1, 0))
        self.assertTrue(occupies(wall.boxes, 3, .7, 0))

    def test_wood_hits_accumulate_at_the_same_spot_without_changing_pd(self):
        plan = fixture('wood')
        wall = plan.building.entities[WALL]
        damage.apply(plan, [hit(x=1.5, pd=1), hit(x=4.5, pd=1), hit(x=1.5, pd=1), hit(x=1.5, pd=1)])
        self.assertEqual([(row['x'], row['pd'], row['result']) for row in plan.damage['hits']],
                         [(1.5, 1, 'Rombo pequeno (não atravessou)'), (4.5, 1, 'Rombo pequeno (não atravessou)'),
                          (1.5, 1, 'Rombo grande (atravessou)'), (1.5, 1, 'Sem dano adicional')])
        self.assertFalse(occupies(wall.boxes, 1.5, 1, -.04))
        self.assertTrue(occupies(wall.boxes, 4.5, 1, -.04))
        self.assertFalse(occupies(wall.boxes, 4.5, 1, .04))
        self.assertTrue(occupies(wall.boxes, 3, 1, .04))

    def test_upper_floor_cuts_only_the_ceiling_below_inside_its_footprint(self):
        for pd in (2, 4):
            with self.subTest(pd=pd):
                plan = house.build(house.read_json(district.DEFAULT_PLAN))
                entities = plan.building.entities
                floor = entities['A/room/lia/floor']
                below = entities['A/room/cozinha/ceiling']
                adjacent = entities['A/room/lavanderia/ceiling']
                roof = entities['A/room/lia/ceiling']
                intact = [adjacent.boxes[0], roof.boxes[0]]
                original_below = below.boxes[0]
                damage.apply(plan, [hit(floor.id, x=2.3, z=10.5, height=0, radius=.8, pd=pd)])
                self.assertFalse(occupies(floor.boxes, 2.3, 2.99, 10.5))
                self.assertEqual(occupies(floor.boxes, 2.3, 2.95, 10.5), pd == 2)
                self.assertEqual(occupies(below.boxes, 2.3, 2.88, 10.5), pd == 2)
                self.assertTrue(occupies(below.boxes, 1, 2.88, 10.5))
                self.assertTrue(occupies(adjacent.boxes, 2.65, 2.88, 10.5))
                self.assertIs(adjacent.boxes[0], intact[0])
                self.assertIs(roof.boxes[0], intact[1])
                if pd == 2:
                    self.assertIs(below.boxes[0], original_below)
                self.assertShared(plan, floor)
                self.assertShared(plan, below)

    def test_wall_height_is_local_to_its_own_floor(self):
        plan = house.build(house.read_json(district.DEFAULT_PLAN))
        entities = plan.building.entities
        upper = entities['A/wall/lia/south']
        lower = entities[KITCHEN_WALL]
        damage.apply(plan, [hit(upper.id, x=1.8, z=13.25, height=.7, pd=4)])
        self.assertFalse(occupies(upper.boxes, 1.8, 3.7, 13.25))
        self.assertTrue(occupies(upper.boxes, 1.8, 4.2, 13.25))
        self.assertTrue(occupies(lower.boxes, 1.8, .7, 13.25))
        self.assertEqual(plan.damage['hits'][0]['height'], .7)

    def test_only_severed_support_without_alternative_leaves_ceiling_unsupported(self):
        for pd, alternative, expected in ((2, False, []), (5, False, [CEILING]), (5, True, [])):
            with self.subTest(pd=pd, alternative=alternative):
                plan = fixture(narrow=True, alternative=alternative)
                ceiling = plan.building.entities[CEILING]
                intact = ceiling.boxes[0]
                damage.apply(plan, [hit(height=1.4, radius=.8, pd=pd)])
                self.assertEqual(plan.damage['unsupported'], expected)
                self.assertIs(ceiling.boxes[0], intact)

    def test_floor_damage_can_remove_a_walls_footing_without_collapsing_it(self):
        plan = fixture(narrow=True)
        wall = plan.building.entities[WALL]
        intact = wall.boxes[0]
        damage.apply(plan, [hit(FLOOR, height=0, pd=5, radius=1)])
        self.assertEqual(plan.damage['unsupported'], [CEILING, WALL])
        self.assertIs(wall.boxes[0], intact)

    def test_full_ids_and_local_coordinates_isolate_houses(self):
        data = house.read_json(district.DEFAULT_PLAN)
        a = house.build(data)
        b = house.build(data, 'B', (31, 6, 24))
        wall_a = a.building.entities[KITCHEN_WALL]
        wall_b = b.building.entities['B/wall/cozinha/south']
        before_a, before_b = tuple(wall_a.boxes), tuple(wall_b.boxes)
        strikes = [hit(wall_b.id, x=1.8, z=13.25, height=.7, pd=4),
                   hit(wall_a.id, x=-1.8, z=13.25, height=.7, pd=4, op='hit')]
        damage.apply(a, strikes)
        self.assertEqual([row['id'] for row in a.damage['hits']], [wall_a.id])
        self.assertNotEqual(tuple(wall_a.boxes), before_a)
        self.assertEqual(tuple(wall_b.boxes), before_b)
        self.assertFalse(wall_b.components['damage']['hits'])
        damage.apply(b, strikes)
        self.assertEqual(b.damage['hits'], [dict(id=wall_b.id, x=1.8, z=13.25, height=.7,
                                                pd=4, radius=.35, side=1, result='Rombo grande (atravessou)')])
        self.assertNotEqual(tuple(wall_b.boxes), before_b)
        self.assertEqual(len(wall_a.components['damage']['hits']), 1)

    def test_invalid_batch_never_leaves_a_partial_edit(self):
        plan = fixture()
        original = plan.boxes.copy()
        missing = hit()
        del missing['side']
        invalid = [(missing, 'impacts'), (hit(op='refresh'), 'impacts'), (hit(pd=True), 'pd'), (hit(pd=6), 'pd'),
                   (hit(pd=0), 'pd'), (hit(radius=.049), 'radius'), (hit(radius=1.51), 'radius'),
                   (hit(x=float('nan')), 'x'), (hit(z='0'), 'z'), (hit(side=0), 'side'),
                   (hit('north'), 'id'), (hit('wall/main/north'), 'id'), (hit('A/wall/absent'), 'id'),
                   (hit('A/room/main'), 'id'), (hit(height=3), 'point'), (hit(x=7), 'point'),
                   (hit(z=.4), 'point'), (hit(FLOOR, side=-1, height=0), 'side'), (hit(FLOOR), 'point')]
        for impact, field in invalid:
            with self.subTest(impact=impact):
                with self.assertRaises(Invalid) as error:
                    damage.apply(plan, [hit(pd=5), impact])
                self.assertEqual(error.exception.detail['field'], field)
                self.assertEqual(plan.boxes, original)
                self.assertFalse(plan.building.entities[WALL].components['damage']['hits'])
        with self.assertRaises(Invalid):
            damage.apply(plan, hit())

    def test_authored_window_and_stair_void_are_not_impact_surfaces(self):
        plan = house.build(house.read_json(district.DEFAULT_PLAN))
        for impact in (hit(KITCHEN_WALL, x=0, z=13.25, height=1.7),
                       hit('A/room/hall/floor', x=6.6, z=5, height=0)):
            with self.subTest(impact=impact):
                with self.assertRaises(Invalid) as error:
                    damage.apply(plan, [impact])
                self.assertEqual(error.exception.detail['field'], 'point')


if __name__ == '__main__':
    unittest.main()
