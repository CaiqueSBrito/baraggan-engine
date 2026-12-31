"""Escombros (src/physics/rubble.cpp) sobre peças que uma regra move ou esconde, com o Jolt de verdade e sem GPU.

Rodar: `python3 -m unittest test_rubble`. Compila com a build existente (ver test_ragdoll.compile_probe).
"""
import json
import struct
import subprocess
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

import test_ragdoll

PHYSICS = ('src/physics/rubble.cpp', 'src/physics/solids.cpp')
SOURCES = (*PHYSICS, 'src/world/navigation.cpp', 'src/gameplay/exploration.cpp', 'tests/native/rubble_probe.cpp')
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

    def test_room_near_the_collider_limit_breaks_again_and_again(self):
        stones = self.play(('encher', 8000), ('romper', 0), ('romper', 0), ('romper', 0), ('cair', [0]), ('passar', 3), ('pedras', 0))[-1]
        self.heights(stones, ON_TOP)

    def test_cache_de_alturas_descarta_e_rele(self):
        # Um valor por página de 128 x 128: 100 páginas não cabem nas 64 do cache, e a primeira volta do disco.
        side, page = 2048, 128
        raw = bytearray(side * side * 4)
        for pz in range(10):
            for px in range(10):
                struct.pack_into('<f', raw, (pz * page * side + px * page) * 4, pz * 10 + px + 1)
        with TemporaryDirectory() as folder:
            path = Path(folder).resolve() / 'alturas.bin'
            path.write_bytes(raw)
            answer, = self.play(('paginar', str(path)))
            ahead, = self.play(('antecipar', str(path)))
        self.assertEqual(answer, dict(valores=[*range(1, 101), 1], paginas=64, cargas=101, descartes=37))
        print({key: value for key, value in ahead.items() if key != 'valores'})
        self.assertEqual(ahead['valores'], answer['valores'])
        self.assertEqual(ahead['paginas'], 64)
        self.assertGreater(ahead['descartes'], 0)
        self.assertEqual(ahead['descartes'], ahead['cargas'] - 64)
        self.assertEqual(ahead['misses'], 2)
        self.assertEqual(ahead['precargas'], ahead['cargas'] - 2)
        self.assertGreater(ahead['pior_ns'], 0)

    def test_escombros_usam_alturas_do_arquivo(self):
        # O arquivo diz 2 m e a cópia em RAM, -2 m: só quem lê o disco para as pedras em 2,1 m.
        with TemporaryDirectory() as folder:
            path = Path(folder).resolve() / 'alturas.bin'
            path.write_bytes(bytes(16) + struct.pack('<771f', *[2.0] * (257 * 3)))
            settled, stones = self.play(('grade-arquivo', str(path)), ('cair-grade', [-1, 1]),
                                        ('estabilizar-grade', 0), ('pedras', 0))
        self.assertTrue(settled, stones)
        self.heights(stones, 2.1, 2.1)

    def test_grade_assincrona_nas_duas_margens(self):
        # Troca a grade depois de solicitar a primeira forma, sem presumir o estado do worker.
        settled, stones = self.play(('grade', 2), ('cair-grade', [-1, 1]), ('passar', .02), ('grade', 1),
                                    ('estabilizar-grade', 0), ('pedras', 0))
        self.assertTrue(settled, stones)
        self.heights(stones, 1.1, 1.1)

    def test_new_rupture_keeps_what_a_rule_did(self):
        out = self.play(('mover', [TABLE, 3]), ('esconder', [SHELF, True]), ('romper', 0), ('cair', [0, 3, 6]), ('passar', 3),
                        ('pedras', 0))[0]
        self.heights(out, ON_FLOOR, ON_TOP, ON_FLOOR)


if __name__ == '__main__':
    unittest.main()
