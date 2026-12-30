"""Troca de malha das criaturas (src/actors/lod.hpp). Compila `lod_probe.cpp` em pasta temporária."""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import test_creature


class LodTests(unittest.TestCase):
    def test_switch_follows_body_span_and_holds_inside_the_margin(self):
        with TemporaryDirectory() as folder:
            probe = test_creature.compile_probe(Path(folder), ('tests/native/lod_probe.cpp',))
            run = subprocess.run([probe], capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stdout)


if __name__ == '__main__':
    unittest.main()
