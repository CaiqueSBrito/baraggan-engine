import json
import math
import shutil
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

ROOT = Path(__file__).resolve().parents[2]
ENGINE = ROOT / 'engine'


class BarTerrainAuthoringTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory(prefix='bar-terrain-')
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        scenes = self.root / 'cenas'
        scenes.mkdir()
        self.scene = scenes / 'district.json'
        self.scene.write_text('{"format":1,"buildings":[]}', encoding='utf-8')
        shutil.copyfile(ENGINE / 'templates' / 'bairro' / 'cenas' / 'plan.json', scenes / 'plan.json')
        (self.root / 'projeto.json').write_text(
            '{"nome":"BAR","planta":"plan.json","mundo":"district.json"}', encoding='utf-8')

    def bar(self, *args, engine=False, ok=True, body=None):
        command = ([str(ENGINE / 'run'), '--project', str(self.root), 'bar', *args] if engine else
                   [str(ROOT / 'bar'), *args, '--project', str(self.root)])
        result = subprocess.run([*command, '--json'], cwd=ROOT, text=True, capture_output=True,
                                input=json.dumps(body) if body is not None else None, timeout=60)
        self.assertEqual(result.returncode, 0 if ok else 1, result.stdout or result.stderr)
        payload = json.loads(result.stdout)
        self.assertIs(payload['ok'], ok, payload)
        return payload

    def sample(self, at, *, engine=False):
        result = self.bar('terrain', 'sample', '--at', at, engine=engine)
        result.pop('revision', None)
        return result

    def state(self):
        history = self.scene.parent / '.vigilia-history' / self.scene.name
        return self.scene.read_bytes(), history.read_bytes() if history.is_file() else None

    def test_estimate_matches_creation_validation_without_mutation(self):
        before = self.state()
        estimate = self.bar('terrain', 'estimate', '--size', '64x64', '--spacing', '2', '--grid-region', '8')
        self.assertEqual(estimate['scope'], 'terrain_grid')
        self.assertEqual(estimate['grid'], dict(origin=[-32, -32], size=[64, 64], spacing=2, region=8))
        self.assertEqual(estimate['estimate']['samples'], 1089)
        self.assertEqual(estimate['estimate']['regions'], 16)
        print(json.dumps(dict(terrain_grid_estimate=estimate['estimate'])))
        self.assertEqual(self.state(), before)
        for options in (('--size', '63x64', '--spacing', '2'),
                        ('--size', '64x64', '--spacing', '0'),
                        ('--size', '64x64', '--grid-region', '0')):
            with self.subTest(options=options):
                baseline = self.state()
                a = self.bar('terrain', 'estimate', *options, ok=False)
                b = self.bar('world', 'create', *options, engine=True, ok=False)
                self.assertEqual(a['detail'], b['detail'])
                self.assertEqual(self.state(), baseline)
        self.assertEqual(self.state(), before)
        self.bar('world', 'create', '--size', '64x64', '--spacing', '2', '--grid-region', '8', engine=True)
        self.assertEqual(json.loads(self.scene.read_bytes())['world']['grid'], estimate['grid'])

    def test_local_brushes_samples_and_recovery(self):
        self.bar('world', 'create', '--size', '64x64', '--spacing', '2', '--grid-region', '8')
        world = json.loads(self.scene.read_bytes())['world']
        base = world['base']
        flat = self.sample('-12,-12', engine=True)
        self.assertEqual(flat['height'], 0)
        self.assertEqual(flat['gradient'], [0, 0])
        self.assertEqual(flat['weights'], {flat['material']: 1.0})
        remote = self.sample('24,24')
        self.bar('terrain', 'ramp', '--path', '[[-16,-12],[-8,-12]]', '--heights', '0,4',
                 '--radius', '3', '--softness', '0', engine=True)
        self.assertAlmostEqual(self.sample('-16,-12')['height'], 0)
        self.assertAlmostEqual(self.sample('-8,-12')['height'], 4)
        middle = self.sample('-12,-12', engine=True)
        self.assertAlmostEqual(middle['height'], 2)
        self.assertAlmostEqual(middle['gradient'][0], .5)
        self.assertAlmostEqual(middle['gradient'][1], 0)
        self.assertAlmostEqual(middle['slope'], math.degrees(math.atan(.5)))
        self.bar('terrain', 'raise', '--at', '12,-12', '--radius', '1', '--amount', '6')
        peak = self.sample('12,-12')['height']
        self.bar('terrain', 'smooth', '--at', '12,-12', '--radius', '1', engine=True)
        smoothed = self.sample('12,-12')['height']
        self.assertLess(smoothed, peak)
        before_noise = self.sample('12,12')
        gesture = ('terrain', 'noise-brush', '--at', '12,12', '--radius', '4', '--seed', '42',
                   '--frequency', '.13', '--amplitude', '3')
        self.bar(*gesture)
        first = self.sample('12,12', engine=True)
        first_world = json.loads(self.scene.read_bytes())['world']
        self.assertNotEqual(first['height'], before_noise['height'])
        self.assertEqual(first_world['base'], base)
        self.assertEqual(self.sample('24,24'), remote)
        self.bar('undo', engine=True)
        self.assertEqual(self.sample('12,12')['height'], before_noise['height'])
        self.bar(*gesture, engine=True)
        self.assertEqual(json.loads(self.scene.read_bytes())['world'], first_world)
        self.assertEqual(self.sample('12,12'), first)
        self.assertEqual(self.sample('24,24'), remote)
        from PIL import Image
        surfaces = self.root / 'superficies'
        surfaces.mkdir()
        for suffix, mode, color in (('cor.jpg', 'RGB', (100, 90, 70)),
                                    ('normal.png', 'RGB', (128, 128, 255)),
                                    ('rugosidade.jpg', 'L', 128),
                                    ('oclusao.jpg', 'L', 255)):
            Image.new(mode, (2, 2), color).save(surfaces / f'solo_{suffix}')
        entry = dict(source='project', file='solo', meters=2, opengl=True, dry=1, wet=1, step='terra')
        surface = dict(palette=[entry | dict(id='m0'), entry | dict(id='m1')],
                       base='m0', rules=[], water=[])
        self.bar('surface', 'biome', '--surface', json.dumps(surface), engine=True)
        self.bar('surface', 'paint', '--material', 'm1', '--at', '20,-20', '--radius', '1.5',
                 '--strength', '.75')
        painted = self.sample('20,-20', engine=True)
        import terrain_ops
        official = terrain_ops.sample(json.loads(self.scene.read_bytes())['world'], 20, -20)
        self.assertEqual(painted['material'], official.material)
        self.assertEqual(painted['material'], 'm1')
        self.assertEqual(painted['weights'], official.weights)
        self.assertGreater(painted['weights']['m0'], 0)
        self.assertGreater(painted['weights']['m1'], 0)
        self.assertAlmostEqual(sum(painted['weights'].values()), 1)
        print(json.dumps(dict(ramp_height=middle['height'], slope=middle['slope'], peak=peak,
                              smoothed=smoothed, noise=first['height'], weights=painted['weights'])))

    def test_refusals_do_not_mutate_source_or_history(self):
        self.bar('world', 'create', '--size', '64x64', '--spacing', '2', '--grid-region', '8')
        cases = [
            ('terrain', 'sample', '--at', '100,100'),
            ('terrain', 'sample'),
            ('terrain', 'ramp', '--path', '1,1;1,1', '--heights', '0,1', '--radius', '2'),
            ('terrain', 'ramp', '--path', '1,1;2,2;3,3', '--heights', '0,1', '--radius', '2'),
            ('terrain', 'ramp', '--path', '1,1;2,2', '--heights', '0', '--radius', '2'),
            ('terrain', 'ramp', '--path', '1,1;2,2', '--heights', '0,abc', '--radius', '2'),
            ('terrain', 'noise-brush', '--at', '1,1', '--radius', '2', '--seed', '-1', '--frequency', '.1', '--amplitude', '1'),
            ('terrain', 'noise-brush', '--at', '1,1', '--radius', '2', '--seed', '1', '--frequency', '0', '--amplitude', '1'),
            ('terrain', 'noise-brush', '--at', '1,1', '--radius', '2', '--seed', '1', '--frequency', '.1', '--amplitude', '-1'),
        ]
        for index, command in enumerate(cases):
            with self.subTest(command=command):
                before = self.state()
                self.bar(*command, engine=bool(index % 2), ok=False)
                self.assertEqual(self.state(), before)
        for command in (dict(cmd='terrain sample', at=[0, 0]),
                        dict(cmd='terrain estimate', size='64x64')):
            with self.subTest(recipe=command):
                before = self.state()
                self.bar('run', '-', body=[command], ok=False)
                self.assertEqual(self.state(), before)


if __name__ == '__main__':
    unittest.main()
