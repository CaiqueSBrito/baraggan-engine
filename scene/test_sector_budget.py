"""Residência do exterior: alocador virtual sem dispositivo Vulkan."""
from pathlib import Path
import subprocess
import tempfile
import unittest

import probes


class SectorBudget(unittest.TestCase):
    def test_recovery(self):
        env = probes.environment()
        command = probes.template('CMakeFiles/vigilia-engine.dir/src/app/main.cpp.o', env)
        command += ['-O1', '-UNDEBUG', '-ffunction-sections', '-fdata-sections']
        with tempfile.TemporaryDirectory() as folder:
            target = Path(folder) / 'probe'
            objects = probes.compile_all(Path(folder), [
                (command, 'src/world/sectors.cpp'),
                (command + ['-fno-access-control'], 'tests/native/sector_budget_probe.cpp')], env)
            subprocess.run([command[0], '-pthread', '-Wl,--gc-sections', *objects,
                            probes.BUILD / 'libvenn_support.a', probes.SDK / 'usr/lib/x86_64-linux-gnu/libvulkan.so',
                            '-o', target], env=env, check=True)
            subprocess.run([target], env=env, check=True, timeout=5)
