"""Ponto em que um objeto vazio nasce fora de casa (src/world/outdoors.hpp), numa casa sintética.

Compila `outdoors_probe.cpp` com a build existente. Rodar: `python3 -m unittest test_outdoors`.
"""
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

from test_creature import ENGINE, compile_probe

ROOM = [-5, 0, 5, 6, 0]  # A casa ocupa Z de 0 a 6; a rua fica em Z negativo.
FACADE = [-5, 0, -.2, 5, 3, 0]
ROOF = [-5, 3, -.2, 5, 3.2, 6.2]


class OutdoorsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.probe = compile_probe(Path(temp.name) / 'sonda', ('src/gameplay/exploration.cpp', 'tests/native/outdoors_probe.cpp'),
                                  ('-iquote', ENGINE / 'src'))

    def point(self, eye, forward, rooms=(ROOM,), boxes=(FACADE, ROOF)):
        plan = dict(olho=eye, frente=forward, comodos=rooms, caixas=boxes)
        done = subprocess.run([self.probe], input=json.dumps(plan), capture_output=True, text=True, check=True)
        return json.loads(done.stdout)

    def assertPoint(self, found, expected):
        self.assertIsNotNone(found)
        for value, wanted in zip(found, expected, strict=True):
            self.assertAlmostEqual(value, wanted, 4)

    def test_open_ground_without_floor_takes_the_aimed_point(self):
        self.assertPoint(self.point([0, 1.6, -6], [0, -.4, -1]), [0, 0, -10])
        # Casa ainda sem cômodo nem malha.
        self.assertPoint(self.point([0, 1.6, 3], [0, -.4, -1], rooms=(), boxes=()), [0, 0, -1])

    def test_open_door_reaches_the_yard(self):
        self.assertPoint(self.point([0, 1.6, 1], [0, -.5, -1], boxes=(ROOF,)), [0, 0, -2.2])

    def test_facade_keeps_the_point_outside(self):
        x, y, z = self.point([0, 1.6, -6], [0, -.2, 1])
        self.assertEqual((x, y), (0, 0))
        self.assertTrue(-.25 < z < -.2, z)

    def test_never_inside_or_behind_the_house(self):
        # Pela abertura, sobre o telhado e de frente para a parede: quem decide é a regra dos cômodos.
        self.assertIsNone(self.point([0, 1.6, -6], [0, -.2, 1], boxes=()))
        self.assertIsNone(self.point([0, 12, 3], [0, -1, .01]))
        self.assertIsNone(self.point([0, 1.6, -1.2], [0, 0, 1]))
        # Uma casa rasa: o chão atrás dela está a menos de 6 m, mas a fachada o esconde.
        self.assertIsNone(self.point([0, 1.6, -1.2], [0, 0, 1], rooms=([-5, 0, 5, 1, 0],), boxes=(FACADE,)))

    def test_upper_floor_over_open_ground_is_still_the_house(self):
        self.assertIsNone(self.point([0, 4.6, 2], [0, -1, .5], rooms=([-5, 0, 5, 6, 3],), boxes=([-5, 2.8, 0, 5, 3, 6],)))

    def test_level_view_takes_the_ground_ahead_and_the_sky_none(self):
        self.assertPoint(self.point([0, 1.6, -6], [0, 0, -1]), [0, 0, -8.2])
        self.assertIsNone(self.point([0, 1.6, -6], [0, 1, -.1]))


if __name__ == '__main__':
    unittest.main()
