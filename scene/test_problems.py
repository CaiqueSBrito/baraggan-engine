"""Peças fora do lugar: o que avisa, o que não avisa e o direito de salvar assim mesmo."""
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import construction
import district
import editing
import grounds
import problems
import studio


SCENES = district.DEFAULT_PLAN.parent


class ProblemTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / 'district.json'
        self.path.write_bytes((SCENES / 'district.json').read_bytes())
        self.path.with_name('plan.json').write_bytes(district.DEFAULT_PLAN.read_bytes())
        self.path.with_name('imports').symlink_to(SCENES / 'imports', target_is_directory=True)
        self.doc = editing.Document(self.path, neighborhood=True)
        self.draft = studio.contents(self.doc.data)

    def scene(self, doc, draft, root):
        # Só os lotes jogáveis de neighborhood.sheet, que depende do preparo da luz.
        lots = []
        for name, building in doc.buildings.items():
            c = building.entities[name].components
            if c['classification'] == 'playable':
                x, _, z = c['position']
                lots.append(dict(rect=[grounds._LOT_LEFT+x, grounds._STREET+z, grounds._LOT_RIGHT+x, grounds._BACK+z]))
        return problems.scene(construction.plan(doc, root, []), studio.entities(doc, draft), root,
                              dict(lots=lots) if doc.neighborhood else None)

    def place(self, position, op='create_object', root='B'):
        name, = studio.arrange(self.doc, self.draft, root, dict(op=op, position=position))
        return name

    def targets(self, root='B'):
        return [p['target'] for p in self.scene(self.doc, self.draft, root)]

    def test_current_houses_have_no_warning(self):
        for file, nearby in (('plan.json', False), ('district.json', True), ('vila-alta.json', True)):
            doc = editing.Document(SCENES / file, nearby)
            draft = studio.contents(doc.data)
            for root, building in doc.buildings.items():
                if building.entities[root].components['classification'] == 'playable':
                    with self.subTest(file=file, house=root):
                        self.assertEqual(self.scene(doc, draft, root), [])

    def test_far_high_and_buried_pieces_are_reported(self):
        for op in ('create_object', 'create_light', 'create_sound'):
            for position, said in (([80, 0, 3], 'terreno'), ([1, 25, 3], 'acima'), ([1, -4, 3], 'abaixo')):
                with self.subTest(op=op, position=position):
                    self.draft = studio.contents(self.doc.data)
                    name = self.place(position, op)
                    found, = self.scene(self.doc, self.draft, 'B')
                    self.assertEqual((found['level'], found['target']), ('notice', name))
                    self.assertIn(said, found['text'])
                    self.assertEqual(self.targets('A'), [])

    def test_shelf_wall_yard_street_and_other_lots_are_fine(self):
        # Na estante, no quadro do andar de cima, no quintal, no telhado, na rua e no lote ao lado (A, 24 m antes).
        for position in ([-2.1, 1.9, 4.5], [-2.43, 4.7, 10], [-6, 0, 18], [2, 8, 6], [1, 0, -10], [-22, 0, 3]):
            self.place(position)
        self.assertEqual(self.targets(), [])

    def test_warning_never_blocks_saving(self):
        name = self.place([80, 25, 3])
        self.assertEqual(self.targets(), [name])
        token = studio.revision(self.doc)
        studio.apply(self.path, True, studio.preview(self.path, True, self.draft, token))
        _, items, _ = studio.load(self.path, neighborhood=True)
        self.assertEqual(items[name]['position'], [80, 25, 3])


if __name__ == '__main__':
    unittest.main()
