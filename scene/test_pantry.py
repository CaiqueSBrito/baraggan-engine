"""Pacotes guardados entre sessões do editor: reuso, validade e limite."""
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest import mock

import bake
import pantry
import project


class PantryTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.assets = self.root / 'modelos'
        self.assets.mkdir()
        self.model = self.assets / 'cadeira.glb'
        self.model.write_bytes(b'modelo')
        self.library = self.root / 'luz.so'
        self.library.write_bytes(b'luz')
        patch = mock.patch.object(project, 'MODELS', self.assets)
        patch.start()
        self.addCleanup(patch.stop)
        self.pantry = pantry.Pantry(self.root / 'pacotes', self.library)

    def store(self, key):
        package = self.root / f'{key}.vig'
        package.write_text(key)
        package.with_suffix('.edit.json').write_text('{}')
        name = self.pantry.name(key)
        self.pantry.store(name, package)
        package.unlink()  # A sessão apaga o dela ao fechar.
        return name

    def test_package_outlives_the_session_that_made_it(self):
        name = self.store('vila')
        again = pantry.Pantry(self.root / 'pacotes', self.library)
        self.assertEqual(again.name('vila'), name)
        self.assertEqual(again.find(name).read_text(), 'vila')
        self.assertIsNone(again.find(again.name('outra')))
        self.store('vila')  # Guardar de novo não falha nem deixa sobras.
        self.assertEqual([path.name for path in (self.root / 'pacotes').iterdir()], [name])

    def test_changed_model_or_solver_asks_for_a_new_package(self):
        for file in (self.model, self.library):
            before = self.pantry.name('vila')
            file.write_bytes(b'mudou de tamanho')
            self.assertNotEqual(self.pantry.name('vila'), before)

    def test_gameplay_in_a_plan_keeps_the_area(self):
        plan = self.root / 'casa.json'
        doc = SimpleNamespace(path=self.root / 'bairro.json', data=dict(buildings=[dict(plan='casa.json')]))
        plan.write_text(json.dumps(dict(rooms={'sala': 1}, studio=dict(rules=1))))
        before = pantry.plan_signatures(doc)
        plan.write_text(json.dumps(dict(rooms={'sala': 1}, studio=dict(rules=2))))
        self.assertEqual(pantry.plan_signatures(doc), before)
        plan.write_text(json.dumps(dict(rooms={'sala': 2}, studio=dict(rules=2))))
        self.assertNotEqual(pantry.plan_signatures(doc), before)

    def test_only_the_last_used_stay(self):
        names = [self.store(str(n)) for n in range(pantry.KEEP)]
        for age, name in enumerate(names):
            os.utime(self.root / 'pacotes' / name, (age, age))
        self.pantry.find(names[0])
        last = self.store('nova')
        self.assertTrue(self.pantry.find(names[0]) and self.pantry.find(last))
        self.assertIsNone(self.pantry.find(names[1]))


if __name__ == '__main__':
    unittest.main()
