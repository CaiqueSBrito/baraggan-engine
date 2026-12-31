"""Confere a cobertura da percepção e do payload na CPU, sem Vulkan."""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import test_creature


class WeatherCoverTests(unittest.TestCase):
    def test_cover_edges_rebase_and_removal(self):
        with TemporaryDirectory() as folder:
            probe = test_creature.compile_probe(Path(folder), ('src/gameplay/exploration.cpp',
                                                              'tests/native/weather_cover_probe.cpp'))
            subprocess.run([probe], check=True)
