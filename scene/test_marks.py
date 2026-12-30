"""Marcas do corpo (mark.cpp, clinic.cpp, consequences.cpp, creature.cpp) sem casa nem personagens do jogo.
Compila `marks_probe.cpp` em pasta temporária, como test_creature.py.
"""
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import project
import test_creature

SCENE = Path(__file__).resolve().parent
NATIVE = project.ROOT / 'nativo'
SOURCES = (*test_creature.SOURCES[:-1], 'src/gameplay/clinic.cpp', str(NATIVE / 'consequences.cpp'), 'src/gameplay/mark.cpp',
           'tests/native/marks_probe.cpp')
SPECIES = project.CREATURES / 'vig-001.json'

# Valores dos enums de src/gameplay/mark.hpp e src/gameplay/clinic.hpp.
WOUND, BLOOD, DRESSING, DIRT = 0, 1, 2, 3
LEFT = 2
INJURED = 1
LEFT_FOREARM = 4
REGION_LEFT_ARM = 0
LIA = 2
MANTO = 0


def kinds(marks):
    return {mark['tipo'] for mark in marks}


class MarksTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.probe = test_creature.compile_probe(Path(folder.name), SOURCES,
                                                ('-iquote', NATIVE, '-iquote', SCENE.parent / 'src'))

    def ask(self, **request):
        run = subprocess.run([self.probe], input=json.dumps(request), capture_output=True, text=True)
        if run.returncode:
            raise ValueError(run.stderr.strip())
        return json.loads(run.stdout)

    def test_bleeding_dirty_wound_shows_wound_and_blood_on_left_forearm(self):
        run = self.ask(pedido='clinica', ferimentos=[dict(regiao=REGION_LEFT_ARM, forte=True)])
        self.assertIn(WOUND, kinds(run['marcas']))
        self.assertIn(BLOOD, kinds(run['marcas']))
        for mark in run['marcas']:
            if mark['tipo'] in (WOUND, BLOOD):
                self.assertEqual((mark['parte'], mark['lado']), (LEFT_FOREARM, LEFT))
        self.assertEqual(run['recarregadas'], run['marcas'])

    def test_dressed_stopped_wound_becomes_dressing_alone(self):
        run = self.ask(pedido='clinica', ferimentos=[dict(regiao=REGION_LEFT_ARM, forte=True, curativo=True,
                                                          sangramento=0, sujo=False)])
        self.assertEqual([mark['tipo'] for mark in run['marcas']], [DRESSING])
        self.assertEqual(run['recarregadas'], run['marcas'])

    def test_healed_without_scar_leaves_no_mark(self):
        run = self.ask(pedido='clinica', ferimentos=[dict(regiao=REGION_LEFT_ARM, curado=True)])
        self.assertEqual(run['marcas'], [])
        self.assertEqual(run['recarregadas'], [])

    def test_nine_wounds_give_eight_marks_of_wound_or_dressing(self):
        feridas = [dict(regiao=i % 5, curativo=i % 2 == 0) for i in range(9)]
        run = self.ask(pedido='clinica', ferimentos=feridas)
        self.assertEqual(len(run['marcas']), 8)
        self.assertLessEqual(kinds(run['marcas']), {WOUND, DRESSING})
        self.assertEqual(run['recarregadas'], run['marcas'])

    def test_buried_resident_has_dust_and_wound_and_loads_the_same(self):
        run = self.ask(pedido='morador', morador=LIA)
        self.assertIn(DIRT, kinds(run['antes']))
        self.assertIn(WOUND, kinds(run['antes']))
        self.assertEqual(run['recarregadas'], run['antes'])

    def test_dust_stays_while_buried(self):
        run = self.ask(pedido='morador', morador=LIA, avancar=6 * 3600)
        self.assertIn(DIRT, kinds(run['depois']))

    def test_dust_leaves_after_six_hours_outside_rubble(self):
        # Sem o patch de vida o morador colapsado morre antes de 6 h, e corpo morto não perde poeira.
        alive = dict(soterrado=False, fisico=INJURED, restante=10 * 24 * 3600.)
        run = self.ask(pedido='morador', morador=LIA, alterar=alive, avancar=6 * 3600)
        self.assertNotIn(DIRT, kinds(run['depois']))

    def test_save_without_dust_loads_without_dust(self):
        run = self.ask(pedido='morador', morador=LIA, alterar=dict(poeira=None))
        self.assertIn(DIRT, kinds(run['antes']))
        self.assertNotIn(DIRT, kinds(run['recarregadas']))

    def test_hit_on_manto_makes_one_mark_named_by_the_part(self):
        run = self.ask(pedido='partes', ficha=str(SPECIES), golpes=[[MANTO, .2]])
        self.assertEqual(len(run), 1)
        self.assertEqual(run[0]['especie'], 'manto')
        self.assertEqual(run[0]['tipo'], WOUND)

    def test_more_damage_gives_larger_amount(self):
        small = self.ask(pedido='partes', ficha=str(SPECIES), golpes=[[MANTO, .2]])
        large = self.ask(pedido='partes', ficha=str(SPECIES), golpes=[[MANTO, .6]])
        self.assertGreater(large[0]['amount'], small[0]['amount'])

    def test_hit_without_part_marks_nothing(self):
        run = self.ask(pedido='partes', ficha=str(SPECIES), golpes=[[-1, 5.]])
        self.assertEqual(run, [])


if __name__ == '__main__':
    unittest.main()
