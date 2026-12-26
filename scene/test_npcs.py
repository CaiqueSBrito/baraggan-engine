"""Personagens postos no editor: pose inicial, velocidade, voz, cópia, limites e histórico."""
import copy
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import district
import editing
import house
import studio
from structure import Invalid


MARK = dict(kind='Ferida', part='Tronco', side='Frente', along=.5, radius=.06, amount=1, age=0)
BANDAGE = dict(kind='Curativo', part='Braço esquerdo', side='Frente', along=.5, radius=.06, amount=1, age=0)
SETTINGS = dict(model='mara', pose='Sentado', speed=.8, voice_actor=4, mood='Raiva', mood_amount=.5, gesture='Acenar',
                gaze='jogador',
                skin=1.5, eyes=.5, hair=0, life=1.5, marks=[dict(MARK), dict(BANDAGE)])


def mark(**changes):
    return dict(MARK, **changes)


def without(field):
    return {key: value for key, value in MARK.items() if key != field}


class NpcTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / 'district.json'
        self.path.write_bytes(district.DEFAULT_PLAN.with_name('district.json').read_bytes())
        self.path.with_name('plan.json').write_bytes(district.DEFAULT_PLAN.read_bytes())
        self.path.with_name('imports').symlink_to(district.DEFAULT_PLAN.with_name('imports'), target_is_directory=True)
        self.doc = editing.Document(self.path, neighborhood=True)
        self.draft = studio.contents(self.doc.data)

    def create(self, **fields):
        name = 'B/npc/visita'
        self.draft.setdefault('npcs', {})[name] = dict(
            name='Visita', position=[1, 0, 3], yaw=90, height=1.7, radius=.25, categories=[], **copy.deepcopy(fields))
        return name

    def test_settings_are_published_undone_and_redone(self):
        before = house.read_json(self.path)
        token = studio.revision(self.doc)
        name = self.create(**SETTINGS)
        proposal = studio.preview(self.path, True, self.draft, token)
        studio.apply(self.path, True, proposal)
        after = house.read_json(self.path)
        saved = after['studio']['npcs'][name]
        self.assertEqual({key: saved[key] for key in SETTINGS}, SETTINGS)
        studio.history(self.path, True, False)
        self.assertEqual(house.read_json(self.path), before)
        studio.history(self.path, True, True)
        self.assertEqual(house.read_json(self.path), after)

    def test_copy_keeps_model_pose_speed_and_voice(self):
        name = self.create(**SETTINGS)
        clone, = studio.arrange(self.doc, self.draft, 'B', dict(op='duplicate', id=name, offset=[.5, 0, 0]))
        copied = self.draft['npcs'][clone]
        self.assertEqual({key: copied[key] for key in SETTINGS}, SETTINGS)
        original = self.draft['npcs'][name]['marks']
        self.assertIsNot(copied['marks'], original)
        for mine, theirs in zip(copied['marks'], original):
            self.assertIsNot(mine, theirs)
        studio.validate(self.doc, self.draft)

    def test_unknown_gesture_is_refused_with_the_table(self):
        name = self.create(gesture='Dançar')
        with self.assertRaisesRegex(Invalid, 'gesto desconhecido'):
            studio.validate(self.doc, self.draft)
        self.draft['npcs'][name]['gesture'] = 'Acenar'
        studio.validate(self.doc, self.draft)

    def test_copy_of_a_plain_npc_gains_no_settings(self):
        name = self.create()
        clone, = studio.arrange(self.doc, self.draft, 'B', dict(op='duplicate', id=name, offset=[.5, 0, 0]))
        self.assertFalse(set(SETTINGS) & set(self.draft['npcs'][clone]))

    def test_fall_settings_are_published_undone_and_redone(self):
        before = house.read_json(self.path)
        token = studio.revision(self.doc)
        name = self.create(pose='Caindo', push_yaw=-30, push_force=120)
        proposal = studio.preview(self.path, True, self.draft, token)
        studio.apply(self.path, True, proposal)
        after = house.read_json(self.path)
        saved = after['studio']['npcs'][name]
        self.assertEqual((saved['pose'], saved['push_yaw'], saved['push_force']), ('Caindo', -30, 120))
        studio.history(self.path, True, False)
        self.assertEqual(house.read_json(self.path), before)
        studio.history(self.path, True, True)
        self.assertEqual(house.read_json(self.path), after)

    def test_copy_keeps_fall_settings(self):
        name = self.create(pose='Caindo', push_yaw=-30, push_force=120)
        clone, = studio.arrange(self.doc, self.draft, 'B', dict(op='duplicate', id=name, offset=[.5, 0, 0]))
        copied = self.draft['npcs'][clone]
        self.assertEqual((copied['pose'], copied['push_yaw'], copied['push_force']), ('Caindo', -30, 120))
        studio.validate(self.doc, self.draft)

    def test_fall_settings_outside_range_are_refused(self):
        name = self.create(pose='Caindo')
        npc = self.draft['npcs'][name]
        cases = [('push_yaw', 180.5), ('push_yaw', -181), ('push_yaw', True), ('push_yaw', float('nan')),
                 ('push_force', -.5), ('push_force', 300.5), ('push_force', True), ('push_force', float('nan'))]
        for field, value in cases:
            with self.subTest(field=field, value=value):
                npc[field] = value
                with self.assertRaises(Invalid):
                    studio.validate(self.doc, self.draft)
                del npc[field]
        for field, value in (('push_yaw', -180), ('push_yaw', 180), ('push_force', 0), ('push_force', 300)):
            npc[field] = value
            studio.validate(self.doc, self.draft)

    def test_bad_values_are_refused(self):
        name = self.create()
        npc = self.draft['npcs'][name]
        cases = [('pose', 'Voando'), ('pose', ''), ('pose', ['Sentado']), ('speed', .39), ('speed', 2.51),
                 ('speed', float('nan')), ('speed', True), ('voice_actor', -1), ('voice_actor', 255),
                 ('voice_actor', 1.0), ('mood', 'Fúria'), ('mood', ['Raiva']), ('gesture', 'Dançar'),
                 ('gesture', ['Acenar']), ('mood_amount', 1.01), ('gaze', 'lado'),
                 ('skin', 2.01), ('eyes', -.01), ('hair', float('nan')), ('hair', True),
                 ('life', 2.01), ('life', float('nan')), ('life', True),
                 ('marks', [dict(MARK) for _ in range(9)]), ('marks', [mark(kind='Pus')]),
                 ('marks', [mark(part='Asa')]), ('marks', [mark(side='Cima')]), ('marks', [mark(radius=.5)]),
                 ('marks', [mark(radius=.005)]), ('marks', [mark(amount=float('nan'))]), ('marks', [mark(along=True)]),
                 ('marks', [without('age')]), ('marks', [mark(species='Cabeça')]), ('marks', MARK)]
        for field, value in cases:
            with self.subTest(field=field, value=value):
                npc[field] = value
                with self.assertRaises((Invalid, ValueError)):
                    studio.validate(self.doc, self.draft)
                del npc[field]
        for field, value in (('speed', .4), ('speed', 2.5), ('voice_actor', 0), ('voice_actor', 254),
                             ('marks', [dict(MARK) for _ in range(8)]), ('marks', [mark(radius=.01)]),
                             ('marks', [mark(radius=.4)])):
            npc[field] = value
            studio.validate(self.doc, self.draft)


if __name__ == '__main__':
    unittest.main()
