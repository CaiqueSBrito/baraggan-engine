"""Névoa, eco, desfoque e luz das janelas por cômodo: publicação, limites, padrão, planta e chegada aos pacotes."""
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import change
import construction
import district
import editing
import house
import neighborhood
import occurrence
import stage
import studio
from structure import Invalid
import test_session
import works


ROOM = 'B/sala'
THICK = dict(fog=2.5, low=.8, reverb=.5, blur=1.5, window=3)


class AmbientTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / 'district.json'
        self.path.write_bytes(district.DEFAULT_PLAN.with_name('district.json').read_bytes())
        self.path.with_name('plan.json').write_bytes(district.DEFAULT_PLAN.read_bytes())
        self.path.with_name('imports').symlink_to(district.DEFAULT_PLAN.with_name('imports'), target_is_directory=True)
        self.doc = editing.Document(self.path, neighborhood=True)
        self.draft = studio.contents(self.doc.data)

    def publish(self, table, path=None, neighborhood=True):
        path = path or self.path
        doc = editing.Document(path, neighborhood)
        draft = dict(studio.contents(doc.data), ambients=table)
        proposal = studio.preview(path, neighborhood, draft, studio.revision(doc))
        studio.apply(path, neighborhood, proposal)
        return proposal

    def index(self, output, **fields):
        output.with_suffix('.edit.json').write_text(json.dumps(dict(
            layers=[], lamps=[], objects=[], sound=dict(bodies=[], floors=[], panes=[]), **fields)))

    def package(self, path):
        raw = path.read_bytes()
        size, = struct.unpack_from('<I', raw)
        return json.loads(raw[4:4+size])

    def test_ambient_is_published_undone_and_redone(self):
        before = self.path.read_bytes()
        proposal = self.publish({ROOM: dict(THICK)})
        self.assertIn(ROOM, proposal['affected'])
        after = self.path.read_bytes()
        self.assertEqual(studio.load(self.path, neighborhood=True)[0]['ambients'], {ROOM: THICK})
        studio.history(self.path, True, False)
        self.assertEqual(self.path.read_bytes(), before)
        studio.history(self.path, True, True)
        self.assertEqual(self.path.read_bytes(), after)

    def test_defaults_are_not_written(self):
        self.publish({ROOM: dict(fog=1, low=0.0, reverb=1.5, window=1), 'A/cozinha': dict(fog=1.0, low=0, reverb=1, blur=1, window=1)})
        self.assertEqual(house.read_json(self.path)['studio']['ambients'], {ROOM: dict(reverb=1.5)})
        self.publish({ROOM: dict(reverb=1, window=1)})
        self.assertNotIn('ambients', house.read_json(self.path).get('studio', {}))

    def test_limits_are_inclusive(self):
        for item in (dict(fog=0, reverb=0, blur=0, window=0), dict(fog=4, low=1, reverb=2, blur=2, window=4)):
            self.draft['ambients'] = {ROOM: item}
            studio.validate(self.doc, self.draft)

    def test_bad_values_and_keys_are_refused(self):
        items = [dict(fog=4.01), dict(fog=-.1), dict(low=1.1), dict(reverb=2.1), dict(blur=2.1), dict(window=4.1),
                 dict(fog=float('nan')),
                 dict(fog='1'), dict(fog=True), dict(brilho=1), 2]
        # A casa C é cenário: não tem cômodos.
        keys = ['sala', 'B/room/sala', 'B/porao', 'C/sala', 'Z/sala', 'B/Sala', '']
        for table in [{ROOM: item} for item in items] + [{key: dict(THICK)} for key in keys]:
            with self.subTest(table=table):
                self.draft['ambients'] = table
                with self.assertRaises(Invalid) as refused:
                    studio.validate(self.doc, self.draft)
                self.assertEqual(refused.exception.detail['entity'], next(iter(table)))
                self.assertTrue(refused.exception.detail['field'].startswith('ambients'))

    def test_room_removed_by_command_takes_its_ambient(self):
        add = dict(op='room', name='Depósito', floor=0, rect=[8, 0, 10, 2])
        layout = construction.edit(construction.design(construction.source(self.doc, 'B')[0]), self.doc.buildings['B'], add)
        self.draft['ambients'] = {ROOM: dict(THICK), 'B/comodo-1': dict(THICK)}
        self.doc.publish('apply', self.doc.preview([], studio=self.draft, token=studio.revision(self.doc),
                                                   layout=dict(house='B', design=layout)))
        action = dict(op='remove', id='B/room/comodo-1')
        file = self.path.with_name('acao.json')
        file.write_text(json.dumps(action))
        command = ['preview', '--district', str(self.path), '--house', 'B', '--action', str(file)]
        proposals = dict(
            works=lambda doc: works.execute(works._parser().parse_args(command)),
            change=lambda doc: change._preview(doc, dict(construction=dict(house='B', actions=[action])), None))
        for name, propose in proposals.items():
            with self.subTest(command=name):
                doc = editing.Document(self.path, neighborhood=True)
                doc.publish('apply', propose(doc))
                self.assertEqual(studio.load(self.path, neighborhood=True)[0]['ambients'], {ROOM: THICK})
                studio.history(self.path, True, False)
                self.assertIn('B/comodo-1', studio.load(self.path, neighborhood=True)[0]['ambients'])

    def test_copied_house_takes_the_ambients_and_a_removed_one_leaves_none(self):
        self.draft['ambients'] = {ROOM: dict(THICK)}
        rows, copied = district.edit(self.doc.data['buildings'], self.draft, dict(op='duplicate', id='B', position=[60, 0]))
        clone = rows[-1]['id']
        self.assertEqual(copied['ambients'], {ROOM: THICK, f'{clone}/sala': THICK})
        _, left = district.edit(rows, copied, dict(op='remove', id=clone))
        self.assertEqual(left['ambients'], {ROOM: THICK})

    def test_single_house_package_names_the_room_as_its_zone(self):
        plan, output = self.path.with_name('casa.json'), self.path.with_name('casa.studio')
        # Sem os modelos importados, que a planta do projeto procura na própria pasta.
        plan.write_text(json.dumps({k: v for k, v in house.read_json(district.DEFAULT_PLAN).items() if k != 'studio'}))
        self.publish({'A/entrada': dict(THICK)}, plan, False)
        self.index(output)
        stage.build(plan, output)
        zones = {zone[0] for zone in construction.plan(editing.Document(plan, False), 'A', []).zones}
        ambients = self.package(output)['ambients']
        self.assertEqual(ambients, {'Entrada e jantar': THICK})
        self.assertLessEqual(ambients.keys(), zones)

    def publish_players(self, path, table):
        doc = editing.Document(path, False)
        draft = dict(studio.contents(doc.data), players=table)
        studio.apply(path, False, studio.preview(path, False, draft, studio.revision(doc)))

    def test_single_house_package_carries_the_chosen_player_only_when_there_is_one(self):
        plan, output = self.path.with_name('casa.json'), self.path.with_name('casa.studio')
        plan.write_text(json.dumps({k: v for k, v in house.read_json(district.DEFAULT_PLAN).items() if k != 'studio'}))
        self.index(output)
        self.publish_players(plan, {'ana': dict(name='Ana', plays=True)})
        stage.build(plan, output)
        self.assertEqual(self.package(output)['studio']['players'], house.read_json(plan)['studio']['players'])
        self.assertTrue(self.package(output)['studio']['players']['ana']['plays'])
        self.publish_players(plan, {})
        stage.build(plan, output)
        self.assertNotIn('players', self.package(output)['studio'])

    def test_open_house_of_a_district_only_takes_its_own_rooms(self):
        self.draft['ambients'] = {ROOM: dict(fog=2), 'A/sala': dict(fog=3)}
        items = studio.validate(self.doc, self.draft)
        index = dict(layers=[], lamps=[], objects=[], sound=dict(bodies=[], floors=[], panes=[]))
        data, *_ = stage.prepare(self.doc, self.draft, 'B', items, index)
        self.assertEqual(data['ambients'], {'Sala': dict(fog=2)})

    def test_district_package_keeps_the_key_of_every_house(self):
        table = {ROOM: dict(THICK), 'A/cozinha': dict(fog=0)}
        self.publish(table)
        output = self.path.with_name('area.studio')
        self.index(output, absent=[0, 4])
        area = neighborhood._Neighborhood(self.path, [], None)
        area.write_studio(output, house.read_json(output.with_suffix('.edit.json')))
        ambients = self.package(output)['ambients']
        self.assertEqual(ambients, table)
        zones = area.compose([], lambda name: 0).zones
        self.assertLessEqual(ambients.keys(), {zone[0] for zone in zones})


class EditorTests(test_session.Case):
    def test_draft_saves_without_defaults_and_loses_the_ambient_of_a_removed_room(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name).resolve()
        path = root / 'district.json'
        path.write_bytes(district.DEFAULT_PLAN.with_name('district.json').read_bytes())
        plan = house.read_json(district.DEFAULT_PLAN)
        plan.pop('studio')
        (root / 'plan.json').write_text(json.dumps(plan))
        patch = mock.patch.object(occurrence, 'SCENE_DIR', root)
        patch.start()
        self.addCleanup(patch.stop)
        window = self.start(root, dict(source='district.json', casa='B'))
        self.assertEqual(window.request('construct', dict(op='room', name='Depósito', floor=0, rect=[8, 0, 10, 2])), '')
        window.draft['ambients'] = {ROOM: dict(fog=2.5, low=0), 'B/comodo-1': dict(low=1)}
        self.assertEqual(window.request('show'), '')
        self.assertEqual(window.draft['ambients'], {ROOM: dict(fog=2.5), 'B/comodo-1': dict(low=1)})
        self.assertEqual(window.request('construct', dict(op='remove', id='B/room/comodo-1')), '')
        self.assertEqual(window.draft['ambients'], {ROOM: dict(fog=2.5)})
        self.assertEqual(window.request('apply'), '')
        self.assertEqual(house.read_json(path)['studio']['ambients'], {ROOM: dict(fog=2.5)})
        window.draft['ambients'] = {ROOM: dict(fog=1)}
        self.assertEqual(window.request('apply'), '')
        self.assertNotIn('ambients', house.read_json(path).get('studio', {}))


if __name__ == '__main__':
    unittest.main()
