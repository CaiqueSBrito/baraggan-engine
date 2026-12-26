"""Vida do bairro: validação, aparagem, tabela da vila-alta, determinismo e ligação ao Studio."""
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import editing
import life
import neighborhood
import studio
from structure import Invalid

VILA = Path(__file__).resolve().parent / 'vila-alta.json'


class ValidateTests(unittest.TestCase):
    def test_bad_values_are_refused(self):
        bad = [dict(people=61), dict(people=1.5), dict(cars=-1), dict(open=25), dict(close=-.5), dict(seed=10000),
               dict(people_hours=[0.] * 23), dict(people_hours=[1.2] + [0.] * 23), dict(cars_hours=[0.] * 24 + [0.]),
               dict(nope=1), dict(streets=[]), dict(streets={'R1': dict(people=11)}), dict(streets={'R1': dict(flow='x')}),
               dict(streets={'R1': dict(sidewalk=1)})]
        for item in bad:
            with self.subTest(item=item):
                with self.assertRaises(Invalid):
                    life.validate(item)

    def test_limits_are_inclusive(self):
        life.validate(dict(seed=9999, people=60, cars=24, open=0, close=24, people_hours=[1.] * 24,
                           streets={'R1': dict(people=10, cars=0, flow='volta')}))


class TrimTests(unittest.TestCase):
    def test_defaults_and_removed_streets_are_not_written(self):
        d = dict(life=dict(seed=0, people=12, cars=0, open=8.0,
                           streets={'R1': dict(people=1.0, flow='dupla'), 'R9': dict(cars=2)}))
        life.trim(d, ['R1'])
        self.assertEqual(d['life'], dict(people=12, streets={'R1': dict(flow='dupla')}))

    def test_all_default_block_is_removed(self):
        d = dict(life=dict(people=0, streets={'R9': dict(cars=2)}))
        life.trim(d, [])
        self.assertNotIn('life', d)


class TableTests(unittest.TestCase):
    def setUp(self):
        self.doc = editing.Document(VILA, neighborhood=True)
        self.outdoors = neighborhood.Outdoors(self.doc)
        self.spec = dict(people=45, cars=12)

    def names(self, spec):
        return {name: i for i, name in enumerate(dict.fromkeys(life.resources(spec)))}

    def test_vila_alta_network_and_slots(self):
        names = self.names(self.spec)
        table = life.table(self.spec, self.outdoors, names)
        self.assertEqual(len(table['ways']), len(self.outdoors.streets))
        self.assertTrue(table['nodes'] and table['crossings'])
        ways = len(table['ways'])
        for node in table['nodes']:
            self.assertTrue(all(0 <= way < ways for way in node['ways']))
        for item in table['crossings']:
            self.assertTrue(0 <= item['way'] < ways)
            self.assertGreater(item['length'], 0)
        for way in table['ways']:
            self.assertGreaterEqual(len(way['line']), 2)
        self.assertEqual(table['umbrellas'], [84, 24])
        self.assertTrue(all(0 <= slot < len(names) for slot in table['slots']))
        self.assertEqual(len(table['slots']), 108)

    def test_table_is_deterministic(self):
        names = self.names(self.spec)
        self.assertEqual(life.table(self.spec, self.outdoors, names), life.table(self.spec, self.outdoors, names))


class StudioTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / 'vila-alta.json'
        self.path.write_bytes(VILA.read_bytes())
        self.path.with_name('plan.json').write_bytes(VILA.with_name('plan.json').read_bytes())
        self.path.with_name('plantas').symlink_to(VILA.with_name('plantas'), target_is_directory=True)
        self.path.with_name('imports').symlink_to(VILA.with_name('imports'), target_is_directory=True)
        self.doc = editing.Document(self.path, neighborhood=True)
        self.streets = [row['id'] for row in self.doc.data['buildings'] if row['classification'] == 'street']
        self.draft = studio.contents(self.doc.data)

    def publish(self, table):
        doc = editing.Document(self.path, neighborhood=True)
        draft = dict(studio.contents(doc.data), life=table)
        proposal = studio.preview(self.path, True, draft, studio.revision(doc))
        studio.apply(self.path, True, proposal)
        return proposal

    def test_validation_refuses_bad_life_in_the_studio(self):
        self.draft['life'] = dict(people=99)
        with self.assertRaises(Invalid):
            studio.validate(self.doc, self.draft)

    def test_life_is_published_undone_and_redone(self):
        before = self.path.read_bytes()
        table = dict(people=45, cars=12, streets={self.streets[0]: dict(flow='dupla')})
        proposal = self.publish(table)
        self.assertIn('life', proposal['affected'])
        after = self.path.read_bytes()
        self.assertEqual(studio.load(self.path, neighborhood=True)[0]['life'], table)
        studio.history(self.path, True, False)
        self.assertEqual(self.path.read_bytes(), before)
        studio.history(self.path, True, True)
        self.assertEqual(self.path.read_bytes(), after)

    def test_default_values_and_removed_streets_leave_the_file(self):
        self.publish(dict(people=45, streets={self.streets[0]: dict(flow='dupla'), 'R-apagada': dict(cars=2)}))
        self.assertEqual(house_studio(self.path)['life'], dict(people=45, streets={self.streets[0]: dict(flow='dupla')}))
        self.publish(dict(people=0, seed=0, streets={self.streets[0]: dict(flow='auto', people=1.),
                                                     'R-apagada': dict(cars=0)}))
        self.assertNotIn('life', house_studio(self.path))

    def test_seed_only_table_equals_table_without_life(self):
        index = dict(layers=[], lamps=[], objects=[], sound=dict(bodies=[], floors=[], panes=[]))
        content = studio.contents(self.doc.data)
        content.pop('life', None)
        entities = studio.validate(self.doc, content)
        plain = neighborhood.table(self.doc, content, entities, index, ready=False)[0]
        content['life'] = dict(seed=3)
        seeded = neighborhood.table(self.doc, content, entities, index, ready=False)[0]
        self.assertEqual(seeded, plain)

    def test_city_table_is_built_when_life_is_active(self):
        index = dict(layers=[], lamps=[], objects=[], sound=dict(bodies=[], floors=[], panes=[]))
        content = studio.contents(self.doc.data)
        content['life'] = dict(people=45, cars=12)
        entities = studio.validate(self.doc, content)
        data = neighborhood.table(self.doc, content, entities, index, ready=False)[0]
        self.assertEqual(len(data['city']['ways']), len(self.streets))
        self.assertEqual(data['city']['people'], 45)
        self.assertTrue(all(0 <= slot < len(data['names']) for slot in data['city']['slots']))


def house_studio(path):
    return json.loads(path.read_text(encoding='utf-8'))['studio']


if __name__ == '__main__':
    unittest.main()
