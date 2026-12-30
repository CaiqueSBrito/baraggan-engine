"""Quem abre portas (src/world/navigation.cpp) na Navigator de verdade, numa sala com uma porta na parede x = 0.
Compila `door_probe.cpp` com a build existente. Rodar: `python3 -m unittest test_door`.
"""
import json
import math
import subprocess
import unittest
from collections import namedtuple
from pathlib import Path
from tempfile import TemporaryDirectory

from test_creature import BLUEPRINT, ENGINE, compile_probe

SOURCES = ('src/world/navigation.cpp', 'src/gameplay/exploration.cpp', 'src/gameplay/playable.cpp', 'src/gameplay/footing.cpp', 'src/audio/acoustics.cpp',
           *BLUEPRINT, 'src/case/dialogue.cpp', 'src/gameplay/mark.cpp', 'tests/native/door_probe.cpp')
START = [-2., 0., 1.45]  # Do lado de cá da porta, de frente para ela.
BEYOND = [2., 0., 1.45]  # Do outro lado.
RADIUS = .25  # Raio do viajante em probe.
TURN_RATE = 3.6  # rad/s: taxa de guinada de Navigator (turnRate).
DT = 1 / 60  # Passo do probe.
halfPi = math.pi / 2
Row = namedtuple('Row', 'feet yaw walked door arrived points angle gap')


def run(probe, **plan):
    """Uma linha por passo: posição dos pés, yaw, deslocamento, folha sendo aberta, chegou, pontos da rota, ângulo da folha,
    distância dos pés ao retângulo da folha."""
    shown = subprocess.run([probe, json.dumps(plan)], capture_output=True, text=True, check=True)
    rows = []
    for line in shown.stdout.splitlines():
        x, y, z, yaw, walked, door, arrived, points, angle, gap = line.split()
        rows.append(Row([float.fromhex(v) for v in (x, y, z)], float.fromhex(yaw), float.fromhex(walked),
                        int(door), bool(int(arrived)), int(points), float.fromhex(angle), float.fromhex(gap)))
    return rows


class Door(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = TemporaryDirectory()
        cls.probe = compile_probe(Path(cls.tmp.name) / 'agora', SOURCES, ('-iquote', ENGINE / 'src'))

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_opener_crosses_a_closed_unlocked_door(self):
        rows = run(self.probe, inicio=START, destino=BEYOND, abre=True, segundos=20)
        self.assertTrue(rows[-1].arrived)
        self.assertGreater(rows[-1].feet[0], 0.)
        self.assertIn(0, [r.door for r in rows])

    def test_opener_turns_before_walking_to_the_door(self):
        rows = run(self.probe, inicio=START, destino=BEYOND, abre=True, olhar=math.pi, segundos=20)
        self.assertEqual(rows[0].walked, 0.)
        self.assertLess(abs(rows[0].yaw - halfPi), math.pi - halfPi)

    def test_leaf_never_sweeps_closer_than_half_the_radius(self):
        rows = run(self.probe, inicio=START, destino=BEYOND, abre=True, olhar=math.pi, segundos=20)
        self.assertGreaterEqual(min(r.gap for r in rows), RADIUS * .5)

    def test_stationary_turn_is_capped_by_the_turn_rate(self):
        rows = run(self.probe, inicio=START, destino=BEYOND, abre=True, olhar=math.pi, segundos=20)
        previous = math.pi
        for row in rows:
            if row.walked == 0.:
                turned = (row.yaw - previous + math.pi) % (2*math.pi) - math.pi
                self.assertLessEqual(abs(turned), TURN_RATE * DT + 1e-4)
            previous = row.yaw

    def test_locked_door_stops_the_opener_on_this_side(self):
        rows = run(self.probe, inicio=START, destino=BEYOND, abre=True, trancada=True, segundos=20)
        self.assertFalse(rows[-1].arrived)
        self.assertLess(max(r.feet[0] for r in rows), 0.)
        self.assertNotIn(0, [r.door for r in rows])

    def test_closed_door_blocks_a_traveler_that_does_not_open(self):
        rows = run(self.probe, inicio=START, destino=BEYOND, abre=False, segundos=20)
        self.assertFalse(rows[-1].arrived)
        self.assertLess(max(r.feet[0] for r in rows), 0.)
        self.assertNotIn(0, [r.door for r in rows])


if __name__ == '__main__':
    unittest.main()
