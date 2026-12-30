"""Base espacial (src/world/origin_frame.hpp) com a pedra e o apoio do Jolt, em processo novo a cada passo.

Rodar: `python3 -m unittest test_origin_frame`. Prova do codec espacial e do Jolt, não save da partida.
"""
import json
import subprocess
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

import test_ragdoll
import test_rubble

PLAYER = [100000000.125, 0, -100000000.375]
OFFSETS = (0, 512, 0)  # Cada passo recria a base do zero: a revisão volta a 1 no fim.
EXPECTED_REVISIONS = (1, 2, 1)
SOURCES = (*test_rubble.SOURCES[:-1], 'tests/native/origin_probe.cpp')


class OriginFrame(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.probe = test_ragdoll.compile_probe(Path(folder.name), SOURCES, test_rubble.PHYSICS)

    def step(self, offset, stone):
        done = subprocess.run([str(self.probe)],
                              input=json.dumps({'player': PLAYER, 'stone': stone, 'offset': offset}),
                              capture_output=True, text=True, timeout=30)
        self.assertEqual(done.returncode, 0, done.stderr)
        return json.loads(done.stdout)

    def test_apoio_repousa_nas_tres_bases(self):
        stone = None
        for offset, revision in zip(OFFSETS, EXPECTED_REVISIONS, strict=True):
            with self.subTest(offset=offset):
                answer = self.step(offset, stone)
                stone = answer['stone']
                self.assertAlmostEqual(answer['support'][0], PLAYER[0], delta=.02)
                self.assertAlmostEqual(answer['support'][1], PLAYER[2], delta=.02)
                self.assertAlmostEqual(answer['stone'][0], PLAYER[0], delta=.02)
                self.assertAlmostEqual(answer['stone'][2], PLAYER[2], delta=.02)
                self.assertAlmostEqual(answer['stone'][1], 1.1, delta=.02)
                self.assertFalse(answer['active'])
                self.assertAlmostEqual(answer['local_x'], -offset, delta=.02)
                self.assertEqual(answer['revision'], revision)
                self.assertEqual(answer['exact'], answer['revision'])
                self.assertEqual(answer['back'], answer['revision'] + 1)


if __name__ == '__main__':
    unittest.main()
