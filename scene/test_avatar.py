"""Câmera sobre o ombro (venn/avatar.cpp) numa sala sintética: o corpo do jogador nunca some em terceira pessoa.

Compila `avatar_probe.cpp` com a build existente. Rodar: `python3 -m unittest test_avatar`.
"""
from collections import namedtuple
import json
import math
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

from test_creature import ENGINE, compile_probe

SOURCES = ('venn/avatar.cpp', 'venn/exploration.cpp', 'venn/footing.cpp', 'venn/navigation.cpp', 'venn/acoustics.cpp',
           'venn/blueprint.cpp', 'venn/dialogue.cpp', 'venn/mark.cpp', 'scene/avatar_probe.cpp')
# Corredor de 1,1 m ao longo de Z; em z = 5, abre numa sala; um cubículo de 0,9 m fica à parte.
WALLS = [[-.65, -5, -.55, 5], [.55, -5, .65, 5], [-6, 5, -.55, 5.1], [.55, 5, 6, 5.1], [-.65, -5.1, .65, -5],
         [9.45, -.55, 10.55, -.45], [9.45, .45, 10.55, .55], [9.45, -.55, 9.55, .55], [10.45, -.55, 10.55, .55]]
PLACES = dict(corredor=(0, 0), direita=(-.27, 0), esquerda=(.27, 0), fundo=(0, -4.7), cubiculo=(10, 0),
              canto=(5.7, 5.4), sala=(0, 10))
Frame = namedtuple('Frame', 'visible seen x y z clear')


def still(place, yaw, pitch, mode=0, frames=90):
    return [[*place, yaw, pitch, mode]] * frames


def looks():
    return [(place, yaw, pitch, mode) for place in PLACES for yaw in range(0, 360, 30)
            for pitch in (-80, -45, -15, 0, 30, 60) for mode in (0, 1)]


def run(probe, paths):
    text = subprocess.run([probe], input=json.dumps(dict(paredes=WALLS, percursos=paths)), capture_output=True,
                          text=True, check=True).stdout
    return [[Frame(*(float.fromhex(v) for v in line.split())) for line in part.splitlines()]
            for part in text.split('fim\n')[:-1]]


class AvatarTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.probe = compile_probe(Path(cls.tmp.name) / 'agora', SOURCES, ('-iquote', ENGINE / 'venn'))

    def test_body_shows_wherever_the_player_stands_and_looks(self):
        cases = looks()
        for case, frames in zip(cases, run(self.probe, [still(PLACES[p], *rest) for p, *rest in cases])):
            with self.subTest(case):
                self.assertTrue(all(f.visible for f in frames))
                self.assertGreater(min(f.clear for f in frames), -.01)  # A câmera não atravessa parede.

    def test_body_stays_in_the_picture_while_walking(self):
        # No cubículo de um metro a câmera não tem para onde ir.
        cases = [c for c in looks() if c[0] in ('corredor', 'direita', 'esquerda', 'canto', 'sala') and not c[3]]
        for case, frames in zip(cases, run(self.probe, [still(PLACES[p], *rest) for p, *rest in cases])):
            with self.subTest(case):
                self.assertGreater(frames[-1].seen, 0)

    def test_wall_on_one_shoulder_moves_the_camera_to_the_other(self):
        # Olhando para +Z, a direita do jogador é -X; a parede está encostada nela.
        blocked = run(self.probe, [still((-.27, 0), 0, 0)])[0][-1]
        self.assertGreater(blocked.x, -.27 + .3)

    def test_turning_and_walking_never_blinks_or_jumps(self):
        walk = [[.27 * math.sin(i / 40), -4 + i / 45, 8 * math.sin(i / 25), -10, 0] for i in range(600)]
        turn = [[0, 0, i, -20, 0] for i in range(720)]
        for name, frames in zip(('andar', 'girar'), run(self.probe, [walk, turn])):
            with self.subTest(name):
                self.assertTrue(all(f.visible for f in frames))
                jumps = [math.dist(a[2:5], b[2:5]) for a, b in zip(frames, frames[1:])]
                self.assertLess(max(jumps), .3)

    def test_conversation_still_uses_the_eye(self):
        path = still((0, 10), 0, 0) + still((0, 10), 0, 0, 2) + still((0, 10), 0, 0)
        frames = run(self.probe, [path])[0]
        self.assertFalse(frames[179].visible)
        self.assertTrue(frames[-1].visible)


if __name__ == '__main__':
    unittest.main()
