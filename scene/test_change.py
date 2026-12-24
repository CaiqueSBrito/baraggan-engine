from pathlib import Path
from tempfile import TemporaryDirectory
import json
import unittest

import change
import district
import editing
import studio
import works
from structure import Invalid

WALL = 'B/wall/cozinha/south'
WALL_PATH = 'wall/cozinha/south'
GRAPH = 'cozinha-teste-B'
TRIGGER = f'{WALL}/switch'
BINDING = dict(graph=GRAPH, refs={'luz': f'{WALL}/light'})
GRAPH_BODY = dict(formato=2, parameters={'luz': 'light'}, variables={},
                  nodes=[dict(id='pressed', type='interruptor.acionado', values={}),
                         dict(id='toggle', type='luz.alternar', values={'luz': 'luz'})],
                  edges=[['pressed.saida', 'toggle.entrada']])


def changes(binding=BINDING, clearance=0.24):
    return dict(
        construction=dict(house='B', actions=[
            dict(op='opening', id=WALL, opening='door', center=0.0, width=1.2, reverse=False),
            dict(op='switch', id=WALL, clearance=clearance),
        ]),
        blueprint=dict(graphs={GRAPH: GRAPH_BODY}, bindings={TRIGGER: binding}),
        content=[dict(op='add', house='B', name='Vizinha', position=[0.0, 0.0, 12.0], yaw=0, category='npc')],
    )


class ChangeTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / 'district.json'
        self.path.write_bytes(district.DEFAULT_PLAN.with_name('district.json').read_bytes())
        self.plan = self.path.with_name('plan.json')
        self.plan.write_bytes(district.DEFAULT_PLAN.read_bytes())
        (Path(temp.name) / 'imports').symlink_to(change.works.SCENE_DIR / 'imports')

    def document(self):
        return editing.Document(self.path, neighborhood=True)

    def snapshot(self):
        # Compara o conteúdo JSON: a regravação pode mudar a formatação, não os dados.
        return json.loads(self.path.read_text()), json.loads(self.plan.read_text())

    def test_one_proposal_applies_and_undo_redo_restores_json(self):
        before = self.snapshot()
        proposal = change._preview(self.document(), changes(), None)
        self.document().publish('apply', proposal)
        applied = self.snapshot()
        self.assertNotEqual(applied, before)
        doc = self.document()
        self.assertEqual(works._layout(doc, 'B')['walls'][WALL_PATH]['entrySwitchClearance'], 0.24)
        self.assertIn(GRAPH, doc.data.get('studio', {}).get('graphs', {}) or {})
        self.assertIn(TRIGGER, doc.data.get('studio', {}).get('bindings', {}) or {})
        self.document().publish('undo')
        self.assertEqual(self.snapshot(), before)
        self.document().publish('redo')
        self.assertEqual(self.snapshot(), applied)

    def test_category_content_applies_and_undo_restores(self):
        added = change._preview(self.document(), dict(content=[dict(op='add', house='B', name='Caixa', position=[0.0, 0.0, 12.0], yaw=0)]), None)
        self.document().publish('apply', added)
        obj, = added['created'][0]['created']
        before = self.snapshot()
        proposal = change._preview(self.document(), dict(content=[dict(op='category', entity=obj, category='tv')]), None)
        self.document().publish('apply', proposal)
        self.assertEqual(studio.contents(self.document().data)['devices'][obj], 'tv')
        self.document().publish('undo')
        self.assertEqual(self.snapshot(), before)

    def test_invalid_binding_refuses_everything_and_keeps_files(self):
        before = self.snapshot()
        with self.assertRaises(Invalid):
            change._preview(self.document(), changes(binding=dict(graph='nao-existe', refs={})), None)
        self.assertEqual(self.snapshot(), before)

    def test_stale_proposal_is_refused_without_partial_write(self):
        stale = change._preview(self.document(), changes(), None)
        self.document().publish('apply', change._preview(self.document(), changes(clearance=0.30), None))
        saved = self.snapshot()
        with self.assertRaises(Invalid):
            self.document().publish('apply', stale)
        self.assertEqual(self.snapshot(), saved)

    def test_invalid_plant_operation_points_to_its_index(self):
        before = self.snapshot()
        value = changes()
        value['construction']['actions'][1]['clearance'] = 'x'
        with self.assertRaises(Invalid) as blocked:
            change._preview(self.document(), value, None)
        self.assertEqual(blocked.exception.detail['field'], 'actions[1]')
        self.assertEqual(self.snapshot(), before)


if __name__ == '__main__':
    unittest.main()
