"""Percepção e travessia em Population de verdade, sem Vulkan nem conteúdo da partida."""
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import probes
from test_traffic import town

SOURCES = (
    'tests/native/traffic_perception_probe.cpp', 'src/world/population.cpp',
    'src/world/traffic.cpp', 'src/world/passersby.cpp', 'src/world/city.cpp',
    'src/actors/creature.cpp', 'src/world/navigation.cpp', 'src/audio/acoustics.cpp',
    'src/gameplay/exploration.cpp',
)


class TrafficPerception(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = TemporaryDirectory(prefix='traffic-perception-')
        cls.addClassCleanup(temporary.cleanup)
        folder = Path(temporary.name)
        env = probes.environment()
        command = probes.template('CMakeFiles/vigilia-engine.dir/src/app/main.cpp.o', env)
        command += ['-O1', '-DVIGILIA_DEVELOPMENT', '-ffunction-sections', '-fdata-sections']
        objects = probes.compile_all(folder, [(command, source) for source in SOURCES], env)
        exe = folder / 'probe'
        subprocess.run([command[0], '-Wl,--gc-sections', *objects, '-o', exe], env=env, check=True)
        done = subprocess.run([exe], input=json.dumps(town()), capture_output=True, text=True, env=env, check=True)
        cls.result = json.loads(done.stdout)
        print(json.dumps(cls.result, separators=(',', ':')), flush=True)

    def test_vehicle_lamps_do_not_signal_through_walls_behind_or_when_off(self):
        near = self.result['clear']
        self.assertTrue(near['looks_at_source'], near)
        self.assertEqual((near['first']['beams'], near['held_light'], near['after_reentry']), (1, 1, 2), near)
        for name in ('wall', 'behind', 'off', 'far', 'ridge', 'cold'):
            with self.subTest(name=name):
                row = self.result[name]
                self.assertFalse(row['looks_at_source'], row)
                self.assertEqual((row['first']['beams'], row['held_light'], row['after_reentry']), (0, 0, 0), row)

    def test_headlight_on_cold_terrain_does_not_synchronously_fetch_a_page(self):
        row = self.result['cold']
        self.assertEqual((row['blocking_misses'], row['pages']), (0, 1), row)
        self.assertEqual(row['second_horn'], 2, row)  # O rosto está numa página já residente.

    def test_horn_is_a_localized_sound_not_a_continuous_alarm(self):
        for name in ('clear', 'behind'):
            row = self.result[name]
            self.assertEqual((row['first_horn'], row['held_horn'], row['second_horn']), (1, 1, 2), row)
        for name in ('wall', 'far'):
            row = self.result[name]
            self.assertEqual((row['first_horn'], row['held_horn'], row['second_horn']), (0, 0, 0), row)

    def test_crossing_respects_the_physical_pickups_immediate_path(self):
        self.assertEqual(self.result['crossing'], dict(waited=True, passed_blocked=False, passed_clear=True, passed_again=True))

    def test_approach_keeps_same_fleet_slot_and_one_solid(self):
        row = self.result['fleet']
        self.assertTrue(row['same'] and row['unique'], row)
        self.assertLess(row['jump'], 1.5, row)


if __name__ == '__main__':
    unittest.main()
