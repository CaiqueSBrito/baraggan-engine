"""Histórico por ID das casas jogáveis: lotes, planta, móvel e fundação, pelo terminal e pela janela."""
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import bar_cli
import district
import editing
import house
import regional_changes
import studio

DISPATCH = bar_cli._dispatch(bar_cli._registry())


class HouseHistoryTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / 'district.json'
        district.start(self.path, empty=True)
        self.bar('world create', size='384x384', spawn=[0, -80])
        self.bar('district lot', at=[-60, 0], foundation=True)
        self.bar('district lot', at=[60, 0], foundation=True)

    def doc(self):
        return editing.Document(self.path, neighborhood=True)

    def bar(self, command, /, **params):
        return DISPATCH(self.doc(), command, params)

    def data(self):
        return house.read_json(self.path)

    def row(self, ident):
        return next(row for row in self.data()['buildings'] if row['id'] == ident)

    def foundations(self):
        return self.data()['world'].get('infrastructure', {})

    def window(self, **action):
        """O mesmo salvamento da janela: prévia com os lotes do rascunho e gravação."""
        doc = self.doc()
        rows, content = district.edit(doc.data['buildings'], studio.contents(doc.data), action,
                                      folder=self.path.parent)
        doc.commit('apply', doc.preview([], studio=content, token=studio.revision(doc), buildings=rows), 'janela')

    def travel(self, before, after):
        """Desfaz e refaz reabrindo a fonte a cada passo; os bytes e a validade voltam."""
        for _ in range(2):
            self.doc().publish('undo')
            self.assertEqual(self.path.read_bytes(), before)
            self.doc().publish('redo')
            self.assertEqual(self.path.read_bytes(), after)

    def test_move_takes_the_foundation_and_dirties_both_places(self):
        before, old = self.path.read_bytes(), self.doc()
        other, spec = self.row('B'), self.foundations()['A']
        self.window(op='place', id='A', position=[-60, 90])
        after, new = self.path.read_bytes(), self.doc()
        moved = self.foundations()['A']
        self.assertEqual((moved['rect'][1] - spec['rect'][1], moved['rect'][0], moved['mode']),
                         (90, spec['rect'][0], spec['mode']))
        self.assertEqual((self.row('B'), self.foundations()['B']['rect'][0] > 0), (other, True))
        rects = regional_changes.rects(old, new)
        for z in (0, 90):
            self.assertTrue(any(x0 <= -60 <= x1 and z0 <= z <= z1 for x0, z0, x1, z1 in rects), (z, rects))
        entry = new.stacks['undo'][-1]
        self.assertEqual(list(editing.entry_lots(entry)['set']), ['A'])
        self.assertFalse(editing.removes_home(entry, 'A'))
        self.travel(before, after)

    def test_terminal_and_window_write_the_same_source(self):
        before = self.path.read_bytes()
        self.bar('district move', id='A', at=[-60, 90])
        terminal = self.data()
        self.assertEqual(list(editing.entry_lots(self.doc().stacks['undo'][-1])['set']), ['A'])
        self.travel(before, self.path.read_bytes())
        self.doc().publish('undo')
        self.window(op='place', id='A', position=[-60, 90])
        self.assertEqual(self.data(), terminal)

    def test_remove_and_create_keep_only_their_own_row(self):
        before = self.path.read_bytes()
        self.window(op='remove', id='A')
        removed = self.path.read_bytes()
        self.assertEqual((list(self.foundations()), [row['id'] for row in self.data()['buildings']]), (['B'], ['B']))
        delta = editing.entry_lots(self.doc().stacks['undo'][-1])
        self.assertEqual((list(delta['set']), delta['after']), (['A'], {'A': None}))
        self.travel(before, removed)
        self.doc().publish('undo')
        self.window(op='house', position=[0, 90])
        created = self.doc().stacks['undo'][-1]
        self.assertTrue(editing.removes_home(created, 'C'))
        self.assertFalse(editing.removes_home(created, 'A'))
        self.travel(before, self.path.read_bytes())

    def test_plan_is_recorded_for_one_house(self):
        other, before = self.row('B'), self.path.read_bytes()
        self.bar('building interior', house='A', op='room', name='Anexo', floor=0, rect=[8, 0, 11, 4])
        built = self.path.read_bytes()
        self.assertIn('Anexo', self.row('A')['construction']['rooms'])
        self.assertEqual((self.row('B'), list(editing.entry_lots(self.doc().stacks['undo'][-1])['set'])),
                         (other, ['A']))
        self.travel(before, built)
        doc = self.doc()
        _, document = doc.commit('apply', doc.preview([], studio=studio.contents(doc.data), token=studio.revision(doc),
                                                      layout=dict(house='A', design=self.grown(doc))))
        self.assertEqual(document.stacks['undo'][-1]['construction']['house'], 'A')
        self.travel(built, self.path.read_bytes())

    def grown(self, doc):
        import construction
        layout = construction.design(construction.source(doc, 'A')[0])
        return construction.edit(layout, doc.buildings['A'], dict(op='room', name='Oficina', floor=0,
                                                                  rect=[8, 5, 11, 9]))

    def test_full_list_entries_from_before_still_undo(self):
        before, rows = self.path.read_bytes(), self.data()['buildings']
        self.window(op='place', id='A', position=[-60, 90])
        journal = self.doc().history
        saved = house.read_json(journal)
        entry = saved['undo'][-1]
        del entry['lots']
        entry['buildings'] = rows
        journal.write_text(__import__('json').dumps(saved), encoding='utf-8')
        self.doc().publish('undo')
        self.assertEqual(self.path.read_bytes(), before)

    def test_refusals_leave_source_and_history_alone(self):
        stale = self.doc()
        rows, content = district.edit(stale.data['buildings'], studio.contents(stale.data),
                                      dict(op='place', id='A', position=[-60, 90]))
        proposal = stale.preview([], studio=content, token=studio.revision(stale), buildings=rows)
        self.window(op='place', id='B', position=[60, 90])
        kept = self.path.read_bytes(), stale.history.read_bytes()
        with self.assertRaisesRegex(ValueError, 'revisão mudou'):
            self.doc().publish('apply', proposal)
        with self.assertRaisesRegex(ValueError, 'sobreposição|bloqueado'):
            self.bar('district move', id='A', at=[60, 90])
        with self.assertRaisesRegex(ValueError, 'grade'):
            self.bar('district move', id='A', at=[900, 0])
        self.assertEqual((self.path.read_bytes(), stale.history.read_bytes()), kept)


if __name__ == '__main__':
    unittest.main()
