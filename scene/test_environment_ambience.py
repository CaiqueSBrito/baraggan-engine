"""Hora e clima autorados: persistência, precedência nas capturas analíticas e direção do sol."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

import studio

SCENE = Path(__file__).parent


class AmbienceTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.project = Path(temp.name)/'bairro'
        shutil.copytree(SCENE.parent/'templates/bairro', self.project)

    def bar(self, *args, fails=False):
        run = subprocess.run([sys.executable, str(SCENE/'bar_cli.py'), '--project', str(self.project), *args, '--json'],
                             capture_output=True, text=True, timeout=120)
        self.assertEqual(run.returncode != 0, fails, run.stdout[-2000:] + run.stderr[-2000:])
        return json.loads(run.stdout)

    def atmosphere(self):
        district = json.loads((self.project/'cenas/district.json').read_text())
        return district['studio']['exterior']['atmosphere']

    def aerial(self, *args):
        result = self.bar('capture', 'aerial', '--preview', '--resolution', '256', *args)
        return result.get('result', result)

    def test_time_replaces_old_multipliers(self):
        self.bar('environment', 'set', '--sun', '0', '--sky', '0.15', '--haze', '0.4')
        self.bar('environment', 'time', '--hour', '12')
        self.assertEqual(self.atmosphere(), dict(hour=12, haze=.4))

    def test_presets_separate_rain_from_fog(self):
        for preset, fall in (('rain', 'rain'), ('fog', 'dry'), ('clear', 'dry')):
            self.bar('environment', 'weather', '--preset', preset)
            self.assertEqual(self.atmosphere()['precipitation'], fall, preset)
        self.bar('environment', 'set', '--precipitation', 'snow', fails=True)
        self.assertEqual(self.atmosphere()['precipitation'], 'dry')

    def test_captures_follow_the_scene_unless_told(self):
        self.bar('environment', 'time', '--hour', '12')
        self.bar('environment', 'weather', '--preset', 'clear')
        dry = self.aerial()
        self.bar('environment', 'weather', '--preset', 'rain')
        wet = self.aerial()
        self.assertEqual(wet['parameters']['hour'], 12)
        self.assertEqual(wet['parameters']['atmosphere']['precipitation'], 'rain')
        self.assertNotEqual(wet['digest'], dry['digest'])
        told = self.aerial('--hour', '22', '--weather', 'clear')['parameters']
        self.assertEqual((told['hour'], told['atmosphere']['precipitation']), (22, 'dry'))

    def test_sun_follows_the_hour(self):
        self.assertEqual([studio.period_at(h) for h in (5.9, 6, 16.9, 17, 18.9, 19)], [2, 0, 0, 1, 1, 2])
        dawn, noon, dusk = (studio.sun_toward(h) for h in (6, 12, 18))
        self.assertGreater(dawn[0], .9)
        self.assertLess(dusk[0], -.9)
        self.assertLess(noon[2], 0)
        self.assertTrue(all(toward[1] > .05 for toward in (dawn, noon, dusk)))


if __name__ == '__main__':
    unittest.main()
