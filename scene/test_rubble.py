"""Escombros (venn/rubble.cpp) sobre peças que uma regra move ou esconde, com o Jolt de verdade e sem GPU.

Rodar: `python3 -m unittest test_rubble`. Compila com a build existente (ver test_ragdoll.compile_probe).
"""
import json
import subprocess
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

import test_ragdoll

PHYSICS = ('venn/rubble.cpp', 'venn/solids.cpp')
SOURCES = (*PHYSICS, 'venn/navigation.cpp', 'venn/exploration.cpp', 'scene/rubble_probe.cpp')
TABLE, SHELF = 4, 5
ON_TOP, ON_FLOOR = 1.1, .1  # Altura do centro de uma pedra de 20 cm parada na mesa e no chão.


class Rubble(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.probe = test_ragdoll.compile_probe(Path(folder.name), SOURCES, PHYSICS)

    def play(self, *steps):
        done = subprocess.run([str(self.probe)], input=json.dumps([dict([step]) for step in steps]),
                              capture_output=True, text=True, timeout=60)
        self.assertEqual(done.returncode, 0, done.stderr)
        return [answer for answer in json.loads(done.stdout) if answer is not None]

    def heights(self, stones, *wanted):
        self.assertTrue(all(stone['parada'] for stone in stones), stones)
        for stone, height in zip(stones, wanted, strict=True):
            self.assertAlmostEqual(stone['y'], height, delta=.02)

    def test_stone_falls_when_a_rule_takes_the_piece_away(self):
        for change in (('mover', [TABLE, 3]), ('esconder', [TABLE, True])):
            with self.subTest(change[0]):
                before, still, awake, after, resting = self.play(
                    ('cair', [0, 6]), ('passar', 3), ('pedras', 0), ('repouso', 0), change, ('seguir', 0), ('pedras', 0),
                    ('passar', 3), ('pedras', 0), ('repouso', 0))
                self.heights(before, ON_TOP, ON_TOP)
                # Só a pedra que estava na peça acorda: a outra continua a segurar quem pisa nela.
                self.assertEqual([stone['parada'] for stone in awake], [False, True])
                self.heights(after, ON_FLOOR, ON_TOP)
                self.assertEqual((still, resting), (2, 2))

    def test_piece_holds_stones_where_a_rule_put_it(self):
        moved = self.play(('mover', [TABLE, 3]), ('passar', .1), ('cair', [0, 3]), ('passar', 3), ('pedras', 0))[0]
        self.heights(moved, ON_FLOOR, ON_TOP)
        back = self.play(('esconder', [TABLE, True]), ('passar', .1), ('esconder', [TABLE, False]), ('passar', .1), ('cair', [0]),
                         ('passar', 3), ('pedras', 0))[0]
        self.heights(back, ON_TOP)

    def test_new_rupture_keeps_what_a_rule_did(self):
        out = self.play(('mover', [TABLE, 3]), ('esconder', [SHELF, True]), ('romper', 0), ('cair', [0, 3, 6]), ('passar', 3),
                        ('pedras', 0))[0]
        self.heights(out, ON_FLOOR, ON_TOP, ON_FLOOR)


if __name__ == '__main__':
    unittest.main()
