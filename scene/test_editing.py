from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import authoring
import construction
import district
import editing
import house
import project
import studio
from structure import Invalid


class EditingTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / 'district.json'
        self.path.write_bytes((Path(__file__).resolve().parents[1] / 'tests' / 'district.json').read_bytes())
        self.plan = self.path.with_name('plan.json')
        self.plan.write_bytes(project.PLAN.read_bytes())

    def scene(self, command, **options):
        return authoring.execute(command, district=self.path, **options)

    def fields(self, entity):
        return self.scene('query', entity=entity)['entities'][0]['components']

    def test_undo_batch_restores_inheritance_without_losing_an_independent_edit(self):
        lamp = 'B/room/sala/asset/lamp'
        desk = 'B/room/lia/asset/study'
        table = 'B/room/sala/asset/coffee'
        original = house.read_json(self.path)
        a_light = self.fields('A/light/abajur')
        batch = self.scene('preview', changes=[
            dict(id=lamp, after=dict(position=[-1.9, 0, .11], scale=1.1)),
            dict(id=desk, after=dict(position=[2, 3.15, 11.5], yaw=-85))])
        self.assertEqual(house.read_json(self.path), original)
        other = self.scene('preview', entity=table, yaw=23)
        self.scene('apply', proposal=other)
        independent = house.read_json(self.path)
        self.scene('apply', proposal=batch)
        self.assertEqual(self.fields(table)['yaw'], 23)
        self.assertEqual(self.fields('A/light/abajur'), a_light)
        x, y, z = self.fields('B/light/abajur')['position']
        self.assertEqual((x, z), (-1.9, .11))
        self.assertAlmostEqual(y, 1.65 * 1.1)
        self.assertEqual(self.fields(desk)['position'], [2, 3.15, 11.5])
        self.scene('undo')
        self.assertEqual(house.read_json(self.path), independent)
        self.scene('redo')
        self.assertEqual(self.fields(desk)['position'], [2, 3.15, 11.5])
        self.assertEqual(self.fields(lamp)['scale'], 1.1)
        self.assertEqual(self.plan.read_bytes(), project.PLAN.read_bytes())

    def test_conflict_on_last_target_leaves_first_target_and_history_untouched(self):
        table = 'B/room/sala/asset/coffee'
        original = house.read_json(self.path)
        stale = self.scene('preview', changes=[
            dict(id='B/room/entrada/asset/supper', after=dict(yaw=19)),
            dict(id=table, after=dict(yaw=32))])
        self.scene('apply', proposal=self.scene('preview', entity=table, yaw=23))
        saved = self.path.read_bytes()
        with self.assertRaises(Invalid) as conflict:
            self.scene('apply', proposal=stale)
        self.assertEqual(conflict.exception.detail['entity'], table)
        self.assertEqual(conflict.exception.detail['field'], 'revision')
        self.assertEqual(self.path.read_bytes(), saved)
        self.scene('undo')
        self.assertEqual(house.read_json(self.path), original)

    def test_removing_a_lamp_is_local_to_one_house_and_keeps_its_prefab(self):
        lamp = 'B/room/sala/asset/lamp'
        light = 'B/light/abajur'
        doc = editing.Document(self.path, neighborhood=True)
        draft, original, revision = studio.load(self.path, neighborhood=True)
        studio.arrange(doc, draft, 'B', dict(op='prefab', name='abajur', selection=[lamp]))
        studio.arrange(doc, draft, 'B', dict(op='remove', id=lamp))
        proposal = studio.preview(self.path, True, draft, revision)
        studio.apply(self.path, True, proposal)

        saved, items, _ = studio.load(self.path, neighborhood=True)
        self.assertNotIn(lamp, items)
        self.assertNotIn(light, items)
        self.assertEqual(items['A/light/abajur'], original['A/light/abajur'])
        self.assertEqual(self.plan.read_bytes(), project.PLAN.read_bytes())
        copy, = studio.arrange(doc, saved, 'B', dict(op='instantiate', name='abajur',
                                                    position=original[lamp]['position']))
        restored = studio.validate(doc, saved)
        self.assertEqual(restored[copy]['resource'], original[lamp]['resource'])
        self.assertEqual(restored[copy+'/light']['power'], original[light]['power'])

        self.scene('undo')
        self.assertEqual(studio.load(self.path, neighborhood=True)[1], original)
        self.scene('redo')
        self.assertEqual(studio.load(self.path, neighborhood=True)[1], items)

    def test_lots_pose_plan_and_content_publish_and_undo_as_one(self):
        doc = editing.Document(self.path, neighborhood=True)
        before = self.path.read_bytes()
        coffee, room = 'B/room/sala/asset/coffee', 'Depósito'
        content = studio.contents(doc.data)
        content['lights'] = {'B/light/luz-001': dict(name='Luz', position=[1, 2, 3], power=1.0)}
        rows, content = district.edit(doc.data['buildings'], content, dict(op='place', id='B', position=[25, 0]))
        layout = construction.design(construction.source(doc, 'B')[0])
        layout = construction.edit(layout, doc.buildings['B'], dict(op='room', name=room, floor=0, rect=[8, 0, 10, 2]))
        _, entity = doc.asset(coffee)
        change = dict(id=coffee, revision=editing.revision(doc.buildings['B'], entity), after=dict(yaw=23))
        proposal = doc.preview([change], studio=content, token=studio.revision(doc), buildings=rows,
                               layout=dict(house='B', design=layout))
        self.assertEqual(self.path.read_bytes(), before)
        doc.publish('apply', proposal)
        row = next(row for row in house.read_json(self.path)['buildings'] if row['id'] == 'B')
        self.assertEqual((row['position'], row['overrides']), ([25, 0, 0], {'room/sala/asset/coffee': dict(yaw=23)}))
        self.assertIn(room, row['construction']['rooms'])
        after = self.path.read_bytes()
        # O conteúdo novo muda a forma do arquivo; ainda assim os bytes voltam.
        for _ in range(2):
            self.scene('undo')
            self.assertEqual(self.path.read_bytes(), before)
            self.scene('redo')
            self.assertEqual(self.path.read_bytes(), after)

    def test_compound_collider_blocks_door_even_when_model_has_no_automatic_body(self):
        with self.assertRaises(Invalid) as blocked:
            self.scene('preview', entity='B/room/entrada/asset/supper', position=[2.6, 0, 3.25], yaw=90)
        self.assertEqual(blocked.exception.detail['entity'], 'B/wall/sala/east/entrada/door')
        self.assertEqual(blocked.exception.detail['field'], 'opening')
