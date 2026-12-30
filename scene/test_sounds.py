"""Sons e materiais acústicos do editor: criação, cópia, remoção, limites, histórico e resolução."""
from copy import deepcopy
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import acoustics
import district
import editing
import house
import project
import stage
import studio


LAMP = 'B/room/sala/asset/lamp'


class SoundTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / 'district.json'
        self.path.write_text(json.dumps(dict(
            format=district.FORMAT,
            buildings=[dict(id='B', classification='playable', position=[24, 0, 0], plan='plan.json')],
        )), encoding='utf-8')
        self.path.with_name('plan.json').write_bytes(project.PLAN.read_bytes())
        self.doc = editing.Document(self.path, neighborhood=True)
        self.draft = studio.contents(self.doc.data)

    def arrange(self, **action):
        return studio.arrange(self.doc, self.draft, 'B', action)

    def validate(self):
        return studio.validate(self.doc, self.draft)

    def create(self, **fields):
        name, = self.arrange(op='create_sound', position=[1, 1, 3])
        self.draft['sounds'][name].update(fields)
        return name

    def test_sound_is_published_undone_and_redone(self):
        before = house.read_json(self.path)
        token = studio.revision(self.doc)
        name = self.create(clip='pipe_drip', volume=.4, range=6.0)
        studio.apply(self.path, True, studio.preview(self.path, True, self.draft, token))
        after = house.read_json(self.path)
        _, items, _ = studio.load(self.path, neighborhood=True)
        self.assertEqual(items[name], dict(kind='sound', name='Som 1', clip='pipe_drip', position=[1, 1, 3],
                                           volume=.4, range=6.0))
        studio.history(self.path, True, False)
        self.assertEqual(house.read_json(self.path), before)
        studio.history(self.path, True, True)
        self.assertEqual(house.read_json(self.path), after)

    def test_occasional_sound_is_born_with_silence_between(self):
        name, = self.arrange(op='create_sound', position=[1, 1, 3], clip='door_open_creak')
        self.assertGreater(self.draft['sounds'][name]['pause'], 0)
        self.assertEqual(self.validate()[name]['pause'], self.draft['sounds'][name]['pause'])

    def test_outdoor_echo_reaches_the_package_and_has_limits(self):
        index = dict(layers=[], lamps=[], objects=[], sound=dict(bodies=[], floors=[], panes=[]))
        self.assertNotIn('exterior', stage.prepare(self.doc, self.draft, 'B', self.validate(), index)[0])
        self.draft['exterior'] = dict(view=200., echo=.5)
        self.assertEqual(stage.prepare(self.doc, self.draft, 'B', self.validate(), index)[0]['exterior'], dict(echo=.5))
        self.draft['exterior'] = dict(echo=2.1)
        with self.assertRaises(ValueError):
            self.validate()

    def test_copy_keeps_the_settings_and_removal_leaves_no_trace(self):
        original = deepcopy(self.draft)
        name = self.create(volume=.7)
        clone, = self.arrange(op='duplicate', id=name, offset=[.5, 0, 0])
        self.assertEqual(self.draft['sounds'][clone],
                         self.draft['sounds'][name] | dict(name='Som 1 (cópia)', position=[1.5, 1, 3]))
        self.validate()
        self.arrange(op='remove', id=clone)
        self.arrange(op='remove', id=name)
        self.assertEqual(self.draft, original)

    def test_bad_sounds_are_refused(self):
        name = self.create()
        clean = deepcopy(self.draft)
        for case in (dict(clip='ausente'), dict(clip='ui_open'), dict(volume=1.5), dict(range=0), dict(range=64),
                     dict(position=[0, float('nan'), 0]), dict(name=' '), dict(eco=1), dict(pause=-1), dict(pause=121)):
            with self.subTest(case=case):
                self.draft = deepcopy(clean)
                self.draft['sounds'][name].update(case)
                with self.assertRaises(ValueError):
                    self.validate()

    def test_house_accepts_thirty_two_sounds_and_no_more(self):
        for _ in range(32):
            self.create()
        self.validate()
        self.create()
        with self.assertRaisesRegex(ValueError, '32'):
            self.validate()

    def test_object_material_follows_copy_prefab_and_removal(self):
        self.draft['acoustics'] = {LAMP: 'metal'}
        first, = self.arrange(op='duplicate', id=LAMP, offset=[1, 0, 0])
        self.assertEqual(self.draft['acoustics'][first], 'metal')
        self.arrange(op='prefab', name='conjunto', selection=[first])
        placed, = self.arrange(op='instantiate', name='conjunto', position=[0, 0, 0])
        self.assertEqual(self.draft['acoustics'][placed], 'metal')
        self.validate()
        for owner in (first, placed, LAMP):
            self.arrange(op='remove', id=owner)
        self.assertNotIn('acoustics', self.draft)
        self.validate()

    def test_material_needs_an_object_and_a_known_name(self):
        for chosen in ({LAMP: 'gelatina'}, {'B/instance/ausente': 'metal'}, {self.create(): 'metal'}):
            with self.subTest(chosen=chosen):
                self.draft['acoustics'] = chosen
                with self.assertRaises(ValueError):
                    self.validate()
        del self.draft['acoustics']
        self.draft.setdefault('finishes', {}).setdefault('B', {})['materials'] = {
            'procedural: parquet': {'sound': 'gelatina'}}
        with self.assertRaises(ValueError):
            self.validate()

    def test_object_choice_wins_over_surface_and_surface_over_default(self):
        ids = acoustics.MATERIALS.index
        index = dict(layers=['vidro', 'procedural: parquet'],
                     objects=[dict(path='B/x', body=1, bodies=1)],
                     sound=dict(bodies=[1, 1, acoustics.body('metal')], floors=[1], panes=[]))
        plain = acoustics.resolve({}, index, 'B')
        self.assertEqual(plain['bodies'], [ids('madeira'), ids('madeira'), ids('metal')])
        chosen = acoustics.resolve(dict(
            finishes={'B': {'materials': {'procedural: parquet': {'sound': 'tecido'}}}},
            acoustics={'B/x': 'vidro'}), index, 'B')
        self.assertEqual(chosen['bodies'], [ids('tecido'), ids('vidro'), ids('metal')])
        self.assertEqual(chosen['floors'], [ids('tecido')])

    def test_floor_slip_reaches_the_package_by_room_and_vanishes_without_one(self):
        layers = ['vidro', 'linho', 'atlas de evidências', 'microdetalhe de madeira', 'microdetalhe de cal',
                  'microdetalhe de tecido', 'procedural: parquet']  # Alvos editáveis começam no índice 6.
        index = dict(layers=layers, lamps=[], objects=[], sound=dict(bodies=[], floors=[6, 0], panes=[]))
        data, *_ = stage.prepare(self.doc, self.draft, 'B', self.validate(), index)
        self.assertNotIn('slips', data)
        self.draft.setdefault('finishes', {})['B'] = dict(materials={'procedural: parquet': dict(slip=.55)})
        data, *_ = stage.prepare(self.doc, self.draft, 'B', self.validate(), index)
        self.assertEqual(data['slips'], [.55, 0.])


if __name__ == '__main__':
    unittest.main()
