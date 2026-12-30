"""Registros por casa: a reconciliação reproduz a ordem do bairro inteiro e troca só o que mudou."""
from copy import deepcopy
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import numpy as np

import bake
import construction
import editing
import house
import house_index
import neighborhood
import project
import stage

ROOT = Path(__file__).resolve().parents[1]


class HouseIndex(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        source = Path(temp.name) / 'district.json'
        source.write_bytes((ROOT / 'tests' / 'district.json').read_bytes())
        source.with_name('plan.json').write_bytes(project.PLAN.read_bytes())
        cls.doc = editing.Document(source, neighborhood=True)
        cls.materials = bake.material_catalog()
        cls.layers = ['vidro', 'linho', *(f'procedural: {name}' for name in cls.materials if name != 'linen')]
        cls.order = neighborhood._playable(cls.doc, None)
        cls.plans, cls.houses = {}, {}
        for key in cls.order:
            plan = construction.plan(cls.doc, key, [])
            layout = house.layout(plan.building)
            neighborhood._world(plan, plan.building.entities[key].components['position'], 0)
            cls.plans[key] = plan
            cls.houses[key] = house_index.record(
                plan, key=key, layers=cls.layers, layout=layout,
                slots=house_index.door_slots(cls.houses, key, stage.doors(plan.building)),
                structure=bake.structure_data({key: plan}, cls.layers, cls.materials),
                families={'{},{}'.format(*house_index.family_key(key)): 'casa'})
        cls.index = dict(layers=cls.layers, objects=[], residential=1, sound=dict(bodies=[0, -7, -8]))

    def assemble(self, houses=None):
        return house_index.assemble(self.doc, self.index, houses or self.houses, None)

    def test_structure_and_colliders_match_the_whole_neighbourhood(self):
        self.assertGreater(len(self.order), 1)
        merged = house_index.structure(self.houses, self.order, 10, 'resumo')
        whole = bake.structure_data(self.plans, self.layers, self.materials, 10, 'resumo')
        self.assertEqual(json.loads(json.dumps(merged)), json.loads(json.dumps(whole)))
        index, housing = self.assemble()
        for number, box, _, body in merged['static']:
            if body >= 0:
                shape = merged['houses'][number]['boxes'][box]
                x, z, half_x, half_z, *_, low, high = housing['bodies'][body]
                np.testing.assert_allclose([x, z, 2*half_x, 2*half_z, (low+high)/2],
                                           [shape['c'][0], shape['c'][2], shape['s'][0], shape['s'][2], shape['c'][1]])
        # O exterior segue no fim e o índice recebido não muda.
        self.assertEqual(index['sound']['bodies'][index['residential']:], [-7, -8])
        self.assertEqual((len(index['sound']['bodies']), housing['tail']), (len(housing['bodies'])+2, 2))
        self.assertEqual(self.index['sound']['bodies'], [0, -7, -8])

    def test_doors_keep_their_slots_when_another_house_leaves(self):
        first, second = self.order[:2]
        kept = [door['slot'] for door in self.houses[second]['doors']]
        rest = {second: self.houses[second]}
        ids = [door['id'] for door in self.houses[second]['doors']]
        self.assertEqual(house_index.door_slots(rest, second, ids), kept)
        freed = {door['slot'] for door in self.houses[first]['doors']}
        newcomer = house_index.door_slots(rest, 'Z', [f'Z/{n}' for n in range(len(freed))])
        self.assertFalse(set(newcomer) & set(kept))
        _, housing = self.assemble()
        self.assertEqual(len(set(housing['motion'])), housing['doors']+2)
        self.assertEqual(housing['motion'][-2:], [121, 122])

    def test_primary_objects_take_the_reserved_bodies(self):
        houses = deepcopy(self.houses)
        first = self.order[0]
        houses[first]['objects'] = [
            dict(path=f'{first}/{role}', family=None, shape=role, pose=[0, 0, 0, 0, 1], lamp=False, slot=slot,
                 bodies=[[slot, 0, 1, 1, 1, 0, 0, 1]], sounds=[slot])
            for slot, role in enumerate(('table', 'chair', 'rug', 'radiogram'))]
        index, housing = house_index.assemble(self.doc, self.index, houses, first)
        table = housing['doors']
        self.assertEqual([body[0] for body in housing['bodies'][table:table+4]], [0, 1, 2, 3])
        self.assertEqual([item['body'] for item in index['objects']], [table, table+1, table+2, table+3])
        self.assertNotIn('absent', index)
        del houses[first]['objects'][0]
        with self.assertRaisesRegex(ValueError, 'table, chair'):
            house_index.assemble(self.doc, self.index, houses, first)

    def test_only_the_changed_families_are_swapped(self):
        first = self.order[0]
        old = deepcopy(self.houses)
        x, z = house_index.family_key(f'{first}/sofa')
        old[first]['families'][f'{x},{z}'] = 'antes'
        old[first]['objects'] = [dict(family=[x, z], path=f'{first}/sofa', shape='sofa', pose=[1, 0, 1, 0, 1])]
        new = deepcopy(old)
        new[first]['families'][f'{x},{z}'] = 'depois'
        new[first]['objects'][0]['pose'] = [2, 0, 1, 90, 1]
        found = house_index.changes(old, new)
        self.assertEqual((found['upsert'], found['removed']), ([(x, z)], []))
        matrix = found['moved'][x, z]
        # Um ponto a 1 m no +X do móvel passa a ficar a 1 m no -Z da nova posição.
        for row, expected in zip(matrix, (2, 0, 0)):
            self.assertAlmostEqual(sum(a*b for a, b in zip(row, (2, 0, 1, 1))), expected)
        del new[self.order[1]]
        self.assertEqual(house_index.changes(old, new)['removed'], [house_index.family_key(self.order[1])])


if __name__ == '__main__':
    unittest.main()
