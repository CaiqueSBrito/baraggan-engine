"""Comparação integrada de medições BAR; coletas nativas são opt-in."""
import copy
import json
import os
from pathlib import Path
import shutil
import unittest

import project
from test_bar_regions import ROOT, WorldFixture, evidence


class BarBenchCompareTests(unittest.TestCase):
    def setUp(self):
        self.fixture = WorldFixture(self)
        self.counter = 0

    def command(self, engine, *args, project_path=None, status=0, json_output=True, timeout=600):
        entry = (str(ROOT / 'engine' / 'run'), 'bar') if engine else (str(ROOT / 'bar'),)
        options = (*args, *(() if project_path is None else ('--project', str(project_path))),
                   *(('--json',) if json_output else ()))
        result = self.fixture.run(*entry, *options, timeout=timeout)
        self.assertEqual(result.returncode, status, self.fixture.diagnostic(result))
        if not json_output:
            return result.stdout
        try:
            return json.loads(result.stdout)
        except ValueError:
            self.fail(self.fixture.diagnostic(result))

    def file(self, data):
        self.counter += 1
        path = self.fixture.root / f'sample-{self.counter}.json'
        path.write_text(json.dumps(data), encoding='utf-8')
        return path

    def compare(self, left, right, *, engine=False, status=0):
        result = self.command(engine, 'bench', 'compare', '--baseline', str(self.file(left)),
                              '--candidate', str(self.file(right)), status=status)
        self.assertEqual(result['code'], {0: 'comparable', 1: 'incompatible_samples', 2: 'regression'}[status])
        return result

    def test_argument_refusals(self):
        missing = self.fixture.root / 'missing.json'
        incomplete = self.file({'schema_version': 1, 'type': 'startup'})
        for engine in (False, True):
            with self.subTest(engine=engine, case='help'):
                self.assertTrue(self.command(engine, 'bench', 'animation', '--help', json_output=False))
                self.assertTrue(self.command(engine, 'bench', 'compare', '--help', json_output=False))
            for flag, value in (('population', 'true'), ('population', 'NaN'), ('population', '1'),
                                ('population', '65'), ('frames', '0'), ('frames', 'Infinity'),
                                ('warmup', '-1'), ('warmup', 'false')):
                with self.subTest(engine=engine, flag=flag, value=value):
                    result = self.fixture.run(*((str(ROOT / 'engine' / 'run'), 'bar') if engine else
                                                (str(ROOT / 'bar'),)), 'bench', 'animation',
                                              '--' + flag, value, '--json')
                    self.assertEqual(result.returncode, 1, self.fixture.diagnostic(result))
                    try:
                        refusal = json.loads(result.stdout)
                    except ValueError:
                        self.fail(self.fixture.diagnostic(result))
                    self.assertIs(refusal['ok'], False)
                    self.assertIn(flag, refusal['error'])
            for path in (missing, incomplete):
                with self.subTest(engine=engine, path=path):
                    result = self.command(engine, 'bench', 'compare', '--baseline', str(path),
                                          '--candidate', str(path), status=1)
                    self.assertEqual(result['code'], 'incompatible_samples')

    def private_project(self):
        fixture = self.fixture
        source = project.read_manifest(project._DEFAULT_ROOT, require_files=True)
        profile = source['VEHICLE']
        self.assertIsNotNone(profile, 'o projeto não declara perfil veicular')
        definition = json.loads(profile.read_text(encoding='utf-8'))
        model = (profile.parent / definition['modelo']).resolve()
        self.assertTrue(model.is_relative_to(source['MODELS'].resolve()))
        for path in (profile, model):
            target = fixture.project / path.relative_to(source['ROOT'])
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, target)
        manifest_path = fixture.project / 'projeto.json'
        manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
        manifest['veiculo'] = profile.relative_to(source['ROOT']).as_posix()
        manifest_path.write_text(json.dumps(manifest), encoding='utf-8')
        for name in ('elenco.vig', 'elenco', 'movimento.vig'):
            src = source['BUILD'] / name
            dst = fixture.build_dir / name
            if name == 'movimento.vig' and not src.exists():
                continue
            self.assertTrue(src.exists(), f'pacote preparado ausente: {src}')
            dst.parent.mkdir(parents=True, exist_ok=True)
            if src.is_dir():
                shutil.copytree(src, dst)
            else:
                shutil.copy2(src, dst)
        return fixture.project

    @unittest.skipUnless(os.environ.get('BAR_TEST_BENCH') == '1', 'BAR_TEST_BENCH=1 exige produtores nativos preparados')
    def test_observed_producers_compare(self):
        private = self.private_project()
        captures = {}
        for kind, options in (('startup', ()), ('world', ()), ('streaming', ('--steps', '3')),
                              ('driving', ()), ('animation', ('--population', '4', '--frames', '8', '--warmup', '4'))):
            with self.subTest(producer=kind):
                captures[kind] = self.command(False, 'bench', kind, *options,
                                              project_path=private if kind in ('driving', 'animation') else None)
                self.assertIs(captures[kind]['ok'], True)
                for engine in (False, True):
                    result = self.compare(captures[kind], captures[kind], engine=engine)
                    self.assertEqual(result['regressions'], 0)

        driving = captures['driving']['samples']['observed']['metrics']
        routes = {route['id']: route for route in driving['routes']}
        self.assertGreater(driving['cpu_ms'], 0)
        for route in routes.values():
            self.assertGreater(route['cpu_ms'], 0)
        straight = routes['straight-brake']
        self.assertGreater(straight['peak_speed_mps'], straight['final_speed_mps'])
        dry = routes['turn']['stages'][0]['position']
        wet = routes['wet-turn-brake']['stages'][0]['position']
        self.assertLess(dry[2] * wet[2], 0, (dry, wet))
        runs = captures['animation']['samples']['observed']['metrics']['runs']
        self.assertEqual(len(runs), 12)
        self.assertEqual({row['distance'] for row in runs}, {'near', 'far', 'hidden'})
        self.assertEqual(len({(row['distance'], row['reduce'], row['parallel']) for row in runs}), 12)
        self.assertGreater(sum(row['evaluations'] for row in runs), 0)
        self.assertTrue(all(row['cpu_total_ms'] > 0 for row in runs))
        evidence('bar-bench-compare',
                 startup_ms={key: captures['startup']['samples'][key]['metrics']['full_scene_ms']
                             for key in ('cold', 'warm')},
                 world_index_ms=captures['world']['samples']['observed']['metrics']['index_ms'],
                 world_totals=captures['world']['samples']['observed']['metrics']['totals'],
                 streaming_index_ms=captures['streaming']['samples']['observed']['metrics']['index_ms'],
                 streaming_totals=captures['streaming']['samples']['observed']['metrics']['totals'],
                 driving_cpu_ms=driving['cpu_ms'],
                 route_cpu_ms={key: row['cpu_ms'] for key, row in routes.items()},
                 straight_peak_mps=straight['peak_speed_mps'], straight_final_mps=straight['final_speed_mps'],
                 turn_positions=[dry, wet], animation_runs=len(runs),
                 animation_evaluations=sum(row['evaluations'] for row in runs),
                 animation_cpu_ms=[row['cpu_total_ms'] for row in runs])

        reordered = copy.deepcopy(captures['animation'])
        reordered['samples']['observed']['metrics']['runs'].reverse()
        self.compare(captures['animation'], reordered, engine=True)

        reordered = copy.deepcopy(captures['streaming'])
        reordered['samples']['observed']['metrics']['steps'].reverse()
        self.compare(captures['streaming'], reordered, engine=True)

        sparse = copy.deepcopy(captures['world'])
        world = sparse['samples']['observed']['metrics']
        removed = world['regions'].pop()
        world['totals']['families'] -= 1
        for key in ('levels', 'vertices', 'indices', 'file_bytes', 'delta_memory_bytes'):
            world['totals'][key] -= removed[key]
        self.compare(sparse, sparse)

        reordered = copy.deepcopy(captures['driving'])
        reordered['scenario']['routes'].reverse()
        reordered['samples']['observed']['metrics']['routes'].reverse()
        self.compare(captures['driving'], reordered)

        numeric = copy.deepcopy(captures['startup'])
        numeric['scenario']['extra'] = {'nested': [1, True]}
        equivalent = copy.deepcopy(numeric)
        equivalent['scenario']['extra']['nested'][0] = 1.0
        self.compare(numeric, equivalent)
        equivalent['scenario']['extra']['nested'][1] = 1
        self.compare(numeric, equivalent, status=1)

        overflow = self.file(captures['startup'])
        overflow.write_text(overflow.read_text(encoding='utf-8')[:-1] + ', "extra": 1e9999}',
                            encoding='utf-8')
        result = self.command(False, 'bench', 'compare', '--baseline', str(overflow),
                              '--candidate', str(overflow), status=1)
        self.assertEqual(result['code'], 'incompatible_samples')

        slower = copy.deepcopy(captures['driving'])
        slow_metrics = slower['samples']['observed']['metrics']
        for route in slow_metrics['routes']:
            route['cpu_ms'] *= 2
        slow_metrics['cpu_ms'] *= 2
        result = self.compare(captures['driving'], slower, status=2)
        total = next(row for row in result['comparisons'] if row['metric'] == 'observed.cpu_ms')
        self.assertEqual(total['status'], 'regression')
        slow_metrics['cpu_ms'] *= 2
        self.compare(captures['driving'], slower, status=1)

        cases = []
        def changed(kind, mutate):
            candidate = copy.deepcopy(captures[kind])
            mutate(candidate)
            cases.append((kind, candidate))
        changed('world', lambda d: d.update(pages={}))
        changed('world', lambda d: d.update(mode='gpu'))
        changed('world', lambda d: d['units'].update(duration='s'))
        changed('world', lambda d: d.update(schema_version=2))
        changed('streaming', lambda d: d['scenario']['route'].update(interval_ms=1))
        changed('driving', lambda d: d['scenario']['routes'][0].update(id='different-route'))
        changed('driving', lambda d: d['scenario'].update(source_digest='0' * 64))
        changed('animation', lambda d: d['scenario'].update(population=5))
        changed('startup', lambda d: d['samples']['warm']['metrics'].update(verify_ms=True))
        changed('startup', lambda d: d['samples']['warm']['metrics'].update(verify_ms=float('nan')))
        changed('startup', lambda d: d.update(extra=float('inf')))
        changed('streaming', lambda d: d['scenario']['route'].update(interval_ms=10001))
        changed('streaming', lambda d: d['scenario']['route']['points'].__setitem__(
            -1, copy.deepcopy(d['scenario']['route']['points'][0])))
        changed('driving', lambda d: d['scenario'].update(step_hz=1.5))
        changed('driving', lambda d: d['scenario']['routes'][0].update(wetness=1.1))
        for key, value in (('throttle', -0.1), ('brake', 1.1), ('steer', -1.1),
                           ('direction', 0), ('gear', 0)):
            changed('driving', lambda d, key=key, value=value:
                    d['scenario']['routes'][0]['stages'][0]['controls'].update({key: value}))
        changed('animation', lambda d: d['samples']['observed']['metrics']['runs'].__setitem__(
            1, copy.deepcopy(d['samples']['observed']['metrics']['runs'][0])))
        for index, (kind, candidate) in enumerate(cases):
            with self.subTest(incompatible=index, kind=kind):
                self.compare(captures[kind], candidate, engine=bool(index % 2), status=1)
        missing = copy.deepcopy(captures['startup'])
        del missing['samples']['warm']['metrics']['verify_ms']
        self.compare(missing, missing, status=1)

        baseline = copy.deepcopy(captures['startup'])
        metric = baseline['samples']['warm']['metrics']
        metric['verify_ms'] = max(metric['verify_ms'], 1.0)
        candidate = copy.deepcopy(baseline)
        candidate['samples']['warm']['metrics']['verify_ms'] *= 2
        self.compare(baseline, candidate, status=2)
        baseline['samples']['warm']['metrics']['after_first_ms'] = 0
        candidate = copy.deepcopy(baseline)
        result = self.compare(baseline, candidate, engine=True)
        row = next(item for item in result['comparisons'] if item['metric'] == 'warm.after_first_ms')
        self.assertEqual(row['delta_pct'], 0)
        candidate['samples']['warm']['metrics']['after_first_ms'] = 1
        result = self.compare(baseline, candidate, status=2)
        row = next(item for item in result['comparisons'] if item['metric'] == 'warm.after_first_ms')
        self.assertIsNone(row['delta_pct'])


if __name__ == '__main__':
    unittest.main()
