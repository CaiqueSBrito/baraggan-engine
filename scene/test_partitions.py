import unittest

import house
import partitions
from structure import Invalid, bounds, intersects


def plan(two=True):
    rooms = {'Oeste': dict(id='west', rect=[0, 0, 4, 6])}
    if two:
        rooms['Leste'] = dict(id='east', rect=[4, 0, 8, 6])
    return {'rooms': rooms}


def edit(data, op, **fields):
    building = house.build(data, 'B').building
    partitions.edit(data, building, dict(op=op, **fields))


class PartitionTests(unittest.TestCase):
    def test_aperture_survives_a_new_shared_room_and_stays_canonical(self):
        data = plan(two=False)
        edit(data, 'opening', id='B/wall/west/east', opening='window', center=3, width=1.35, reverse=False)
        data['rooms'].update({'Leste': dict(id='east', rect=[4, 0, 8, 6])})
        compiled = house.build(data, 'B')
        identifier = 'B/wall/west/east/east'
        wall = compiled.building.entities[identifier]
        self.assertNotIn('B/wall/west/east', compiled.building.entities)
        self.assertCountEqual(wall.rooms, ('B/room/west', 'B/room/east'))
        self.assertEqual((wall.components['gapCenter'], wall.components['gapWidth']), (3, 1.35))
        opening = compiled.building.entities[identifier+'/window'].components['opening']
        self.assertFalse(any(intersects(bounds(b), bounds(opening)) for b in wall.boxes if b.get('wallCore')))
        self.assertAlmostEqual(abs(compiled.panes[0][1][2]), 1.35/2)

    def test_moving_generated_wall_rotates_gap_and_recomputes_supports(self):
        data = plan()
        identifier = 'B/wall/west/west'
        edit(data, 'opening', id=identifier, opening='door', center=3, width=1, reverse=True)
        edit(data, 'move', id=identifier, a=[7.5, 2], b=[4.5, 2])
        building = house.build(data, 'B').building
        wall = building.entities[identifier]
        self.assertEqual((wall.components['a'], wall.components['b']), ([4.5, 2], [7.5, 2]))
        self.assertEqual(wall.components['gapCenter'], 6)
        self.assertEqual(wall.components['supports'], ['B/room/east/floor'])
        self.assertIn(identifier, building.entities['B/room/east/ceiling'].components['supports'])
        self.assertNotIn(identifier, building.entities['B/room/west/ceiling'].components['supports'])
        self.assertEqual(building.entities[identifier+'/door'].components['latch_side'], -1)

    def test_free_wall_properties_open_passage_and_removal_are_distinct(self):
        data = plan()
        edit(data, 'wall', floor=0, a=[1, 2], b=[3, 2], core='wood', bearing=False, thickness=.1, height=2.84)
        identifier = 'B/wall/free/1'
        edit(data, 'properties', id=identifier, core='metal', bearing=False, thickness=.3, height=2.5)
        edit(data, 'opening', id=identifier, opening='arch', center=2, width=1., reverse=False)
        building = house.build(data, 'B').building
        wall = building.entities[identifier]
        self.assertEqual(wall.components['damage']['core'], 'metal')
        opening = building.entities[identifier+'/arch'].components['opening']
        for box in (b for b in wall.boxes if b.get('wallCore')):
            self.assertAlmostEqual(box['size'][2], .3)
            self.assertFalse(intersects(bounds(box), bounds(opening)))
        edit(data, 'opening', id=identifier, opening='open', center=2, width=2., reverse=False)
        passage = house.build(data, 'B').building.entities[identifier]
        self.assertEqual(passage.kind, 'passage')
        self.assertFalse(passage.boxes)
        edit(data, 'remove', id=identifier)
        self.assertNotIn(identifier, house.build(data, 'B').building.entities)

    def test_beam_rejects_an_end_with_no_load_path(self):
        data = plan()
        for p in ([1, 1], [3, 1]):
            edit(data, 'pillar', floor=0, a=p, b=p, core='concrete')
        edit(data, 'beam', floor=0, a=[1, 1], b=[3, 1], core='wood')
        building = house.build(data, 'B').building
        identifier = 'B/member/3'
        self.assertEqual(building.entities[identifier].components['supports'], ['B/member/1', 'B/member/2'])
        self.assertIn(identifier, building.entities['B/room/west/ceiling'].components['supports'])
        edit(data, 'remove', id='B/member/1')
        with self.assertRaises(Invalid) as failure:
            house.build(data, 'B')
        self.assertEqual((failure.exception.detail['entity'], failure.exception.detail['field']), (identifier, 'supports'))

    def test_drawing_on_a_generated_wall_cannot_create_a_second_solid(self):
        data = plan()
        edit(data, 'wall', floor=0, a=[4, 2], b=[4, 5], core='wood', bearing=False, thickness=.1, height=2.84)
        with self.assertRaisesRegex(Invalid, 'trecho duplicado'):
            house.build(data, 'B')

    def test_thinner_facade_still_touches_the_perpendicular_wall(self):
        data = plan(two=False)
        north, west = 'B/wall/west/north', 'B/wall/west/west'
        edit(data, 'properties', id=north, core='concrete', bearing=True, thickness=.04, height=2.84)
        entities = house.build(data, 'B').building.entities
        north_box, west_box = (next(b for b in entities[i].boxes if b.get('wallCore')) for i in (north, west))
        self.assertAlmostEqual(bounds(north_box)[2][1], bounds(west_box)[2][0])

    def test_connected_support_cycle_is_also_invalid(self):
        building = house.build(plan(), 'B').building
        building.entities['B/room/west/floor'].components['supports'].append('B/room/west/ceiling')
        with self.assertRaisesRegex(Invalid, 'ciclo entre apoios'):
            building.validate()
