import json
from math import sqrt
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import authoring
import district
import house
from structure import Invalid


NEIGHBORHOOD = Path(__file__).with_name('district.json')


class AuthoringTests(unittest.TestCase):
    def test_same_plan_does_not_share_damage_or_supports(self):
        buildings = district.load(NEIGHBORHOOD)
        a = buildings['A'].entities['A/wall/cozinha/south'].components
        b = buildings['B'].entities['B/wall/cozinha/south'].components
        a['damage']['hits'].append({'pd': 2})
        self.assertEqual(b['damage']['hits'], [])
        b['damage']['hits'].append({'pd': 4})
        self.assertEqual(a['damage']['hits'], [{'pd': 2}])
        b['supports'] = a['supports']
        with self.assertRaises(Invalid) as error:
            buildings['B'].validate()
        self.assertEqual(error.exception.detail['entity'], 'B/wall/cozinha/south')
        self.assertEqual(error.exception.detail['field'], 'supports')

    def test_scenery_needs_a_plan_to_become_playable(self):
        data = house.read_json(NEIGHBORHOOD)
        shell = next(b for b in data['buildings'] if b['id'] == 'C')
        with TemporaryDirectory() as temp:
            path = Path(temp) / 'neighborhood.json'
            data['buildings'] = [shell]
            path.write_text(json.dumps(data))
            row = authoring.execute('validate', district=path)['buildings'][0]
            self.assertEqual((row['damage'], row['supports']), (0, 0))
            shell['classification'] = 'playable'
            path.write_text(json.dumps(data))
            with self.assertRaises(Invalid) as error:
                authoring.execute('validate', district=path)
            self.assertEqual(error.exception.detail['field'], 'plan')
            del shell['size']
            shell['plan'] = 'house.json'
            (path.parent / shell['plan']).write_bytes(district.DEFAULT_PLAN.read_bytes())
            path.write_text(json.dumps(data))
            wall = authoring.execute('query', district=path, entity='C/wall/cozinha/south')['entities'][0]
            self.assertIn('C/room/cozinha/floor', wall['components']['supports'])
            self.assertEqual(wall['components']['damage']['hits'], [])

    def test_reordering_renaming_and_replacing_a_model_preserve_identity(self):
        data = house.read_json(district.DEFAULT_PLAN)
        rooms = data['rooms']
        living = rooms.pop('Sala')
        rooms['Estar'] = living
        living['assets'].reverse()
        sofa = next(item for item in living['assets'] if item['id'] == 'sofa')
        sofa['file'] = 'Furniture/LivingRoom/armchair.glb'
        changed = house.build(data).building.entities
        self.assertEqual(changed.keys(), house.build(house.read_json(district.DEFAULT_PLAN)).building.entities.keys())
        self.assertEqual(changed['A/room/sala/asset/sofa'].components['resource'], sofa['file'])
        shared = changed['A/wall/sala/east/entrada']
        self.assertCountEqual(shared.rooms, ('A/room/entrada', 'A/room/sala'))
        self.assertNotIn(shared.id, changed['A/room/sala/ceiling'].components['supports'])

    def test_detached_cycle_is_not_a_foundation(self):
        building = house.load(district.DEFAULT_PLAN).building
        floor = building.entities['A/room/cozinha/floor']
        floor.components['supports'] = ['A/room/cozinha/ceiling']
        with self.assertRaises(Invalid) as error:
            building.validate()
        self.assertEqual(error.exception.detail['field'], 'supports')
        self.assertEqual(error.exception.detail['entity'], floor.id)

    def test_fixture_crossing_shared_door_is_rejected(self):
        data = house.read_json(district.DEFAULT_PLAN)
        data['rooms']['Entrada e jantar']['boxes'].append(
            dict(center=[2.49, 1, 3.25], size=[.1, 2, .9], solid=True, material='sage'))
        with self.assertRaises(Invalid) as error:
            house.build(data)
        self.assertEqual(error.exception.detail['entity'], 'A/wall/sala/east/entrada/door')
        self.assertIn('A/room/entrada/fixtures', error.exception.detail['cause'])

    def test_rotated_model_near_door_only_blocks_in_one_orientation(self):
        building = house.load(district.DEFAULT_PLAN).building
        door = 'A/wall/entrada/north/door'
        opening = building.entities[door].components['opening']
        x, _, z = opening['center']
        # As duas orientações têm a mesma caixa alinhada aos eixos da casa.
        shape = (x + opening['size'][0]/2 + .2, z - .25, .45, .04, sqrt(.5))
        building.check_footprint('bench', (*shape, sqrt(.5), 0, 1))
        with self.assertRaises(Invalid) as error:
            building.check_footprint('bench', (*shape, -sqrt(.5), 0, 1))
        self.assertEqual(error.exception.detail['entity'], door)
