"""Luzes criadas e ajustadas no editor: criação, cópia, remoção, limites e histórico."""
from copy import deepcopy
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import district
import editing
import house
import studio


LAMP = 'B/room/sala/asset/lamp'
PLANTED = 'B/light/abajur'
SPOT = dict(color=[.2, .4, 1], range=5.0, radius=.1, angle=40.0, direction=[1.0, 0.0, 0.0])


class LightTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / 'district.json'
        self.path.write_bytes(district.DEFAULT_PLAN.with_name('district.json').read_bytes())
        self.path.with_name('plan.json').write_bytes(district.DEFAULT_PLAN.read_bytes())
        self.path.with_name('imports').symlink_to(district.DEFAULT_PLAN.with_name('imports'), target_is_directory=True)
        self.doc = editing.Document(self.path, neighborhood=True)
        self.draft = studio.contents(self.doc.data)

    def arrange(self, **action):
        return studio.arrange(self.doc, self.draft, 'B', action)

    def validate(self):
        return studio.validate(self.doc, self.draft)

    def create(self, **fields):
        name, = self.arrange(op='create_light', position=[1, 2.2, 3])
        self.draft['lights'][name].update(fields)
        return name

    def adjust(self, name, **fields):
        homes = self.draft.setdefault('finishes', {})
        homes.setdefault('B', {}).setdefault('lights', {}).setdefault(name, {}).update(fields)

    def near(self, a, b):
        self.assertEqual(len(a), len(b))
        for x, y in zip(a, b):
            self.assertAlmostEqual(x, y, places=6)

    def test_free_light_is_published_undone_and_redone(self):
        before = house.read_json(self.path)
        token = studio.revision(self.doc)
        name = self.create(**SPOT)
        proposal = studio.preview(self.path, True, self.draft, token)
        studio.apply(self.path, True, proposal)
        after = house.read_json(self.path)
        _, items, _ = studio.load(self.path, neighborhood=True)
        self.assertEqual(items[name], dict(SPOT, kind='light', name='Luz 1', position=[1, 2.2, 3], power=1.0))
        studio.history(self.path, True, False)
        self.assertEqual(house.read_json(self.path), before)
        studio.history(self.path, True, True)
        self.assertEqual(house.read_json(self.path), after)

    def test_copy_of_a_free_light_keeps_its_settings_and_adjustments(self):
        name = self.create(**SPOT)
        self.adjust(name, power=3.0, position=[2, 2, 2])
        clone, = self.arrange(op='duplicate', id=name, offset=[.5, 0, 0])
        self.assertNotEqual(clone, name)
        copied = self.draft['lights'][clone]
        self.assertEqual(copied, dict(SPOT, name='Luz 1 (cópia)', position=[2.5, 2, 2], power=3.0))
        self.validate()

    def test_copy_of_a_planted_light_is_free(self):
        self.adjust(PLANTED, color=[1, 0, 0])
        clone, = self.arrange(op='duplicate', id=PLANTED, offset=[0, .1, 0])
        original = studio.entities(self.doc, self.draft)[PLANTED]
        self.assertEqual(self.draft['lights'][clone]['color'], [1, 0, 0])
        self.assertEqual(self.draft['lights'][clone]['power'], original['power'])
        self.validate()
        self.arrange(op='remove', id=clone)
        self.assertNotIn('lights', self.draft)

    def test_copied_lamp_keeps_the_world_place_and_aim_of_its_light(self):
        self.adjust(PLANTED, power=2.0, direction=[1.0, 0.0, 0.0], angle=60.0)
        first, = self.arrange(op='duplicate', id=LAMP, offset=[0, 0, 0])
        source = self.validate()[PLANTED]
        mounted = self.validate()[first+'/light']
        self.near(mounted['position'], source['position'])
        self.near(mounted['direction'], [1, 0, 0])
        self.assertEqual((mounted['power'], mounted['angle']), (2.0, 60.0))
        # Girar o modelo gira o facho; copiar a cópia preserva o que se vê.
        self.draft['instances'][first]['yaw'] = 90
        self.adjust(first+'/light', position=[-1.0, 1.5, .5])
        turned = self.validate()[first+'/light']
        second, = self.arrange(op='duplicate', id=first, offset=[0, 0, 0])
        again = self.validate()[second+'/light']
        self.near(again['position'], [-1.0, 1.5, .5])
        self.near(again['direction'], turned['direction'])
        self.near(turned['direction'], [0, 0, -1])

    def test_mounted_light_leaves_without_its_lamp(self):
        lamp, = self.arrange(op='duplicate', id=LAMP, offset=[0, 0, 0])
        self.adjust(lamp+'/light', power=2.0)
        self.arrange(op='remove', id=lamp+'/light')
        self.assertIn(lamp, self.draft['instances'])
        self.assertNotIn('light', self.draft['instances'][lamp])
        self.assertNotIn(lamp+'/light', self.validate())

    def test_light_in_use_or_from_the_plan_is_not_removed(self):
        with self.assertRaisesRegex(ValueError, 'planta'):
            self.arrange(op='remove', id=PLANTED)
        name = self.create()
        self.draft['bindings'][LAMP] = dict(graph='acender', refs={'luz': name})
        before = deepcopy(self.draft)
        with self.assertRaisesRegex(ValueError, 'vínculo'):
            self.arrange(op='remove', id=name)
        self.assertEqual(self.draft, before)

    def test_bad_values_are_refused_in_every_place_a_light_can_be_stored(self):
        lamp, = self.arrange(op='duplicate', id=LAMP, offset=[0, 0, 0])
        name = self.create()
        clean = deepcopy(self.draft)
        cases = [dict(color=[1, 2, 0]), dict(range=0.0), dict(range=50.0), dict(radius=0.0), dict(angle=180.0), dict(bounce=5.0),
                 dict(direction=[0, 0, 0]), dict(power=-1), dict(power=float('nan')), dict(brilho=1)]
        places = [lambda f: self.draft['lights'][name].update(f),
                  lambda f: self.draft['instances'][lamp]['light'].update(f),
                  lambda f: self.adjust(PLANTED, **f)]
        for case in cases:
            for i, place in enumerate(places):
                with self.subTest(case=case, place=i):
                    self.draft = deepcopy(clean)
                    place(case)
                    with self.assertRaises(ValueError):
                        self.validate()

    def test_house_accepts_thirty_two_lights_and_no_more(self):
        count = sum(item['kind'] == 'light' and name.startswith('B/') for name, item in self.validate().items())
        for _ in range(32-count):
            self.create()
        self.validate()
        self.create()
        with self.assertRaisesRegex(ValueError, '32'):
            self.validate()


if __name__ == '__main__':
    unittest.main()
