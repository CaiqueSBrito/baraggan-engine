import unittest

import district
import house
import project
from structure import Invalid, bounds


def stacked(floors):
    return {'rooms': {f'Piso {floor}': {'id': f'p{floor}', 'floor': floor, 'rect': [0, 0, 6, 8]}
                      for floor in range(floors)}}


def occupies(entity, x, y, z):
    return any(all(low < p < high for (low, high), p in zip(bounds(box), (x, y, z)))
               for box in entity.boxes)


class FloorTests(unittest.TestCase):
    def test_legacy_ids_and_geometry(self):
        plan = house.build(house.read_json(project.PLAN), 'B')
        parts = plan.building.entities
        self.assertEqual(plan.stairs, [5.90, 7.44, 2.60, 7.80])
        self.assertEqual(parts['B/stairs'].components['rect'], plan.stairs)
        self.assertEqual(len(parts['B/stairs'].boxes), 54)
        for suffix in ('rail', 'top', 'side', 'back'):
            self.assertIn(f'B/stairs/{suffix}', parts)
        self.assertFalse(occupies(parts['B/room/hall/floor'], 6.5, 2.97, 5))
        self.assertTrue(occupies(parts['B/room/hall/floor'], 4, 2.97, 5))

    def test_optional_initial_and_additional_flight(self):
        data = stacked(3)
        data['stairs'] = None
        data['extraStairs'] = [{'floor': 1, 'rect': [2, 1, 3, 5]}]
        plan = house.build(data)
        parts = plan.building.entities
        self.assertIsNone(plan.stairs)
        self.assertNotIn('A/stairs', parts)
        stair = parts['A/stairs/1']
        self.assertEqual(stair.components['rect'], [2, 3, 1, 5])
        self.assertEqual(stair.components['floor'], 1)
        self.assertEqual(stair.components['supports'], ['A/room/p1/floor'])
        # O meio exato do lance (Z=3) é a emenda entre dois espelhos.
        self.assertTrue(occupies(stair, 2.5, 3.25, 3.1))
        self.assertTrue(occupies(parts['A/room/p0/ceiling'], 2.5, 2.9, 3))
        self.assertTrue(occupies(parts['A/room/p1/floor'], 2.5, 2.97, 3))
        self.assertFalse(occupies(parts['A/room/p1/ceiling'], 2.5, 5.9, 3))
        self.assertFalse(occupies(parts['A/room/p2/floor'], 2.5, 5.97, 3))
        self.assertTrue(occupies(parts['A/room/p2/ceiling'], 2.5, 8.9, 3))
        self.assertEqual(parts['A/room/p2/floor'].components['supports'], ['A/room/p1/ceiling'])

    def test_each_flight_cuts_only_its_own_pair_of_slabs(self):
        data = stacked(3)
        data['stairs'] = [2, 3, 1, 5]
        data['extraStairs'] = [{'floor': 1, 'rect': [4, 1, 5, 5]}]
        parts = house.build(data).building.entities
        middle_floor = parts['A/room/p1/floor']
        middle_ceiling = parts['A/room/p1/ceiling']
        self.assertFalse(occupies(middle_floor, 2.5, 2.97, 3))
        self.assertTrue(occupies(middle_floor, 4.5, 2.97, 3))
        self.assertTrue(occupies(middle_ceiling, 2.5, 5.9, 3))
        self.assertFalse(occupies(middle_ceiling, 4.5, 5.9, 3))

    def test_slab_materials_and_damage_use_the_same_geometry(self):
        data = stacked(2)
        data['rooms']['Piso 1'].update(floorCore='wood', ceilingCore='metal', flooring='frame_walnut', ceiling='sage')
        data['impacts'] = [dict(id='A/room/p1/floor', x=2, z=3, height=0, pd=3, radius=.8, side=1)]
        plan = house.build(data)
        parts = plan.building.entities
        floor, ceiling = parts['A/room/p1/floor'], parts['A/room/p1/ceiling']
        self.assertEqual(floor.components['damage']['core'], 'wood')
        self.assertEqual(ceiling.components['damage']['core'], 'metal')
        self.assertEqual({box['material'] for box in floor.boxes}, {'frame_walnut'})
        self.assertEqual({box['material'] for box in ceiling.boxes}, {'sage'})
        self.assertFalse(occupies(floor, 2, 2.97, 3))
        self.assertFalse(occupies(parts['A/room/p0/ceiling'], 2, 2.9, 3))
        self.assertTrue(occupies(floor, 4, 2.97, 3))
        self.assertLessEqual({id(box) for box in floor.boxes}, {id(box) for box in plan.boxes})

    def test_missing_floor_and_uncovered_flight_are_rejected(self):
        data = stacked(3)
        del data['rooms']['Piso 1']
        with self.assertRaisesRegex(Invalid, 'sequência de pavimentos incompleta'):
            house.build(data)
        data = stacked(2)
        data['stairs'] = [5, 7, 1, 5]
        with self.assertRaisesRegex(Invalid, 'escada fora da planta'):
            house.build(data)
