"""Troca das tabelas das casas em `Room` (src/world/world_delta.hpp e Studio), sem dispositivo Vulkan.
Compila `housing_probe.cpp` com a build existente. Rodar: `python3 -m unittest test_housing_room`.
"""
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import probes
from test_creature import BLUEPRINT, compile_probe

SOURCES = ('src/world/studio.cpp', 'src/world/sectors.cpp', 'src/world/finishes.cpp', 'src/world/city.cpp',
           'src/gameplay/playable.cpp', 'src/gameplay/exploration.cpp', 'src/gameplay/devices.cpp', 'src/gameplay/mark.cpp',
           'src/actors/actors.cpp', 'src/animation/gesture.cpp', 'src/audio/acoustics.cpp', 'src/case/dialogue.cpp',
           *BLUEPRINT, 'tests/native/housing_probe.cpp')


class HousingRoom(unittest.TestCase):
    def test_create_remove_and_move_door(self):
        with TemporaryDirectory() as folder:
            folder = Path(folder)
            probe = compile_probe(folder / 'agora', SOURCES, ('-UNDEBUG',),
                                  ('-pthread', probes.BUILD / 'libvenn_support.a',
                                   probes.SDK / 'usr/lib/x86_64-linux-gnu/libvulkan.so'))
            subprocess.run([probe, folder], env=probes.environment(), check=True, timeout=10)


if __name__ == '__main__':
    unittest.main()
