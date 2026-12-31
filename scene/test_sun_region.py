"""Recorte sujo do mapa do sol (SunRegion). Compila `sun_region_probe.cpp` em pasta temporária."""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import test_creature


class SunRegionTests(unittest.TestCase):
    def test_boxes_outside_the_map_do_not_widen_the_redraw(self):
        with TemporaryDirectory() as folder:
            probe = test_creature.compile_probe(Path(folder), ('tests/native/sun_region_probe.cpp',))
            run = subprocess.run([probe], capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stdout)


if __name__ == '__main__':
    unittest.main()
