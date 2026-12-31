"""Publicação regional, leitura nativa sem janela e residência live opt-in pelo BAR."""
import hashlib
import json
import math
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import time
import unittest

import startup_bench

ROOT = Path(__file__).resolve().parents[2]
LOCAL = (-2, -2, 1)
HALO = (-1, -2, 1)
DISTANT = (1, 1, 1)
DISCONNECTED = dict(connection='disconnected', levels=None)


def read_json(path):
    return json.loads(path.read_bytes())


def fingerprint(path):
    with path.open('rb') as stream:
        stat = os.fstat(stream.fileno())
        return stat.st_ino, stat.st_size, hashlib.file_digest(stream, 'sha256').hexdigest()


def evidence(name, **fields):
    print(json.dumps(dict(proof=name, **fields), ensure_ascii=False, separators=(',', ':')), flush=True)


class WorldFixture:
    def __init__(self, test):
        self.test = test
        temp = TemporaryDirectory(prefix='bar-regions-')
        test.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.project = self.root / 'project'
        startup_bench.world_project(self.project, extent=128)
        self.world = self.project / 'cenas' / 'mundo.json'
        self.plan = self.world.with_name('plan.json')
        self.build_dir = self.project / '.umbra'
        self.snapshot = self.build_dir / 'dev' / 'mundo-base.json'
        self.log = self.build_dir / 'dev' / 'last-live.log'
        self.data = self.root / 'data'
        runtime = self.root / 'runtime'
        runtime.mkdir(mode=0o700)
        self.env = dict(os.environ, BARAGGAN_BAKE_CPU='1', OPENBLAS_NUM_THREADS='2', OMP_NUM_THREADS='2',
                        MKL_NUM_THREADS='2', PYTHONDONTWRITEBYTECODE='1', UMBRA_CACHE=str(self.root / 'cache'),
                        UMBRA_CONFIG_DIR=str(self.root / 'config'), XDG_CACHE_HOME=str(self.root / 'xdg-cache'),
                        XDG_CONFIG_HOME=str(self.root / 'xdg-config'), XDG_DATA_HOME=str(self.data),
                        XDG_RUNTIME_DIR=str(runtime), LOCALAPPDATA=str(runtime), TMPDIR=str(self.root))
        for name in ('UMBRA_PROJECT', 'BARAGGAN_PREVIEW_REGION'):
            self.env.pop(name, None)
        self.engine = (str(ROOT / 'engine' / 'run'), '--project', str(self.project))

    def run(self, *command, stdin=None, timeout=60):
        return subprocess.run(command, cwd=ROOT, env=self.env, input=stdin,
                              capture_output=True, text=True, timeout=timeout)

    def live_log(self):
        if not self.log.is_file():
            return ''
        with self.log.open('rb') as stream:
            stream.seek(max(0, os.fstat(stream.fileno()).st_size - 2000))
            return stream.read().decode(errors='replace')

    def diagnostic(self, result):
        return (f'{result.args}: exit {result.returncode}\n'
                f'{result.stderr[-2000:]}\n{result.stdout[-2000:]}\n{self.live_log()}')

    def response(self, result, *, ok=True):
        if result.returncode != (0 if ok else 1):
            self.test.fail(self.diagnostic(result))
        try:
            payload = json.loads(result.stdout)
        except ValueError:
            self.test.fail(self.diagnostic(result))
        self.test.assertIs(payload['ok'], ok, payload.get('error'))
        return payload

    def bar(self, *args, engine=False, ok=True, stdin=None, timeout=60):
        command = (*self.engine, 'bar', *args) if engine else (str(ROOT / 'bar'), *args, '--project', str(self.project))
        return self.response(self.run(*command, '--json', stdin=stdin, timeout=timeout), ok=ok)

    def build(self):
        return self.response(self.run(*self.engine, 'project', 'build', '--json', timeout=600))

    def chunk(self, command, key, *, engine=False):
        return self.bar('region', command, '--chunk', json.dumps(key), engine=engine)

    def publication(self):
        return {name: fingerprint(self.build_dir / name) for name in
                ('casa.vig', 'casa.sectors', 'casa.studio', 'casa.edit.json', 'pacotes.json', 'dev/mundo-base.json')}


class BarRegionTests(unittest.TestCase):
    def levels(self, details, origin, path):
        """Lê a faixa concreta de cada LOD, não só o número de bytes da resposta."""
        levels = details['levels']
        self.assertTrue(levels, details)
        hashes = {}
        with path.open('rb') as stream:
            size = os.fstat(stream.fileno()).st_size
            for level in levels:
                offset, length = level['file_offset'], level['bytes']
                self.assertEqual((level['origin'], Path(level['path'])), (origin, path))
                self.assertEqual(length, 60 * level['vertices'] + 4 * level['indices'])
                self.assertGreater(length, 0)
                self.assertGreater(offset, 0)
                self.assertLessEqual(offset + length, size)
                stream.seek(offset)
                payload = stream.read(length)
                self.assertEqual(len(payload), length)
                self.assertNotIn(level['lod'], hashes)
                hashes[level['lod']] = hashlib.sha256(payload).hexdigest()
        return hashes

    def test_selective_rebuild_preserves_pending_region(self):
        fixture = WorldFixture(self)
        base = fixture.build_dir / 'casa.sectors'
        overlay = fixture.build_dir / 'casa.studio'
        source = read_json(fixture.world)
        soil = dict(id='earth', source='engine', file='terra-batida', meters=2, opengl=True, dry=1, wet=1, step='terra')
        source['world']['surface'] = dict(palette=[soil], base='earth', rules=[], water=[])
        fixture.world.write_text(json.dumps(source), encoding='utf-8')

        missing = fixture.chunk('dependencies', LOCAL, engine=True)
        self.assertEqual((missing['state'], missing['disk']['publication']), ('absent', 'missing'))
        self.assertFalse(base.exists())
        fixture.build()
        initial = fixture.chunk('inspect', LOCAL)
        self.assertEqual((initial['state'], initial['disk']['publication']), ('present', 'current'))
        self.assertEqual(initial['live'], DISCONNECTED)
        self.levels(initial['disk']['details'], 'base', base)
        far_before = self.levels(fixture.chunk('dependencies', DISTANT)['disk']['details'], 'base', base)

        index_path = fixture.build_dir / 'casa.edit.json'
        index = read_json(index_path)
        house_keys = {name: (*index['houses'][name]['key'], 3) for name in ('A', 'B')}
        self.assertNotEqual(house_keys['A'], house_keys['B'])
        old_houses = {}
        diagnostics = []
        for name, key in house_keys.items():
            details = fixture.chunk('dependencies', key, engine=True)['disk']['details']
            self.assertEqual([row['id'] for row in details['houses']], [name])
            house, = details['houses']
            self.assertEqual(house['row']['plan'], 'plan.json')
            self.assertEqual(Path(house['plan_source']['path']), fixture.plan)
            self.assertEqual(house['plan_source']['stamp'][1:3], [fixture.plan.stat().st_ino, fixture.plan.stat().st_size])
            old_houses[name] = (house['plan_signature'], self.levels(details, 'base', base))
            diagnostics.extend(details['layers'])
        self.assertEqual(old_houses['A'][0], old_houses['B'][0])
        self.assertTrue(old_houses['A'][0])

        details = initial['disk']['details']
        self.assertEqual(details['terrain']['region'], [0, 0])
        self.assertEqual(details['terrain']['layers'], [])
        self.assertEqual(Path(details['terrain']['source']['path']), fixture.world)
        self.assertEqual(Path(details['terrain']['snapshot']), fixture.snapshot)
        key_text = ','.join(map(str, LOCAL))
        self.assertTrue(details['layers'])
        self.assertEqual([row['id'] for row in details['layers']], index['chunk_layers'][key_text])
        for layer in details['layers']:
            self.assertEqual(layer['label'], index['layers'][layer['id']])
            self.assertEqual(layer['published_stamp'], index['stamps'][layer['id']])
        self.assertEqual([row['id'] for row in details['soil']], index['chunk_soil'][key_text])
        entry, = details['soil']
        self.assertEqual(entry['entry'], soil)
        self.assertEqual({Path(row['path']).stem for row in entry['sources']},
                         {f'terra-batida_{channel}' for channel in ('cor', 'normal', 'rugosidade', 'oclusao')})
        atlas_sources = [row for layer in [*details['layers'], *diagnostics] for row in layer['sources']]
        self.assertTrue(atlas_sources)
        for row in [*entry['sources'], *atlas_sources]:
            self.assertEqual(row['state'], 'current', row)
            self.assertEqual(row['stamp'], row['published_stamp'])
            self.assertEqual(row['stamp'][2], Path(row['path']).stat().st_size)

        brush = ('terrain', 'raise', '--radius', '2', '--amount', '0.5', '--at')
        fixture.bar(*brush, '[-33,-48]')
        near_source = read_json(fixture.world)
        fixture.bar(*brush, '[52,50]', engine=True)
        full_source = read_json(fixture.world)
        samples = full_source['world']['layers'][0]['delta']
        self.assertEqual((samples['31,16'], samples['116,114']), (0.5, 0.5))
        unchanged = fixture.publication()
        disk_sources = tuple(map(fingerprint, (fixture.world, fixture.plan)))
        refused = fixture.bar(*brush, '[99,0]', ok=False)
        self.assertIn('fora da grade', refused['error'])
        region_error = fixture.bar('region', 'rebuild', '--region', '[99,0]', engine=True, ok=False)
        self.assertEqual(region_error['detail']['code'], 'region_out_of_scope')
        self.assertIn('domínio', fixture.bar('region', 'dependencies', '--chunk', '[-2,-2,4]', ok=False)['error'])
        self.assertIn('--chunk', fixture.bar('region', 'inspect', '--chunk', '[-2,-2,1]', '--filter', 'base',
                                            engine=True, ok=False)['error'])
        self.assertEqual(fixture.publication(), unchanged)
        self.assertEqual(tuple(map(fingerprint, (fixture.world, fixture.plan))), disk_sources)
        stale = fixture.chunk('inspect', LOCAL, engine=True)
        self.assertEqual(stale['disk']['publication'], 'stale')
        self.assertEqual(stale['disk']['details']['levels'], initial['disk']['details']['levels'])
        self.assertEqual(stale['live'], DISCONNECTED)

        result = fixture.bar('region', 'rebuild', '--region', '[0,0]', timeout=600)['region']
        self.assertEqual((result['requested'], result['mode'], result['pending']), ([0, 0], 'regional', True))
        delta = result['delta']
        self.assertGreater(delta['sector_bytes'], 0)
        changed = set(map(tuple, delta['changed_families']))
        self.assertTrue({LOCAL, HALO} <= changed, changed)
        self.assertNotIn(DISTANT, changed)
        self.assertIn([1, 0], delta['regions'])
        self.assertNotIn([3, 3], delta['regions'])
        self.assertEqual(read_json(fixture.snapshot), near_source)
        self.assertEqual(tuple(map(fingerprint, (fixture.world, fixture.plan))), disk_sources)
        self.assertEqual(fingerprint(base), unchanged['casa.sectors'])
        vg10 = fixture.build_dir / 'casa.vig'
        self.assertEqual(fingerprint(vg10), unchanged['casa.vig'])
        local = fixture.chunk('inspect', LOCAL, engine=True)
        self.assertEqual(local['disk']['publication'], 'stale')
        self.assertEqual(local['live'], DISCONNECTED)
        local_detail = local['disk']['details']
        self.assertEqual(local_detail['terrain']['layers'], [dict(id='escultura', stage='sculpt', channels=['delta'])])
        local_bytes = self.levels(local_detail, 'delta', overlay)
        self.levels(fixture.chunk('dependencies', HALO)['disk']['details'], 'delta', overlay)
        self.assertEqual(self.levels(fixture.chunk('dependencies', DISTANT)['disk']['details'], 'base', base), far_before)

        # O preparo canônico termina a autoria pendente sem descartar a sobreposição anterior.
        self.assertIn('casa', fixture.build()['reconstruidos'])
        self.assertEqual(read_json(fixture.snapshot), full_source)
        self.assertEqual(tuple(map(fingerprint, (fixture.world, fixture.plan))), disk_sources)
        self.assertEqual(fingerprint(base), unchanged['casa.sectors'])
        self.assertEqual(fingerprint(vg10), unchanged['casa.vig'])
        self.assertEqual(self.levels(fixture.chunk('dependencies', LOCAL)['disk']['details'], 'delta', overlay), local_bytes)
        far = fixture.chunk('inspect', DISTANT, engine=True)
        self.assertEqual(far['disk']['publication'], 'current')
        far_after = self.levels(far['disk']['details'], 'delta', overlay)
        self.assertNotEqual(far_after, far_before)

        plan = read_json(fixture.plan)
        door = plan['walls']['wall/frente/north']
        self.assertEqual(door['center'], 4.03)
        door['center'] = 3.9
        fixture.plan.write_text(json.dumps(plan), encoding='utf-8')
        before_plan_rebuild = fixture.publication()
        edited_plan = fingerprint(fixture.plan)
        rejected_plan = fixture.bar('region', 'rebuild', '--region', '[0,0]', engine=True,
                                    ok=False, timeout=600)['detail']
        self.assertEqual(rejected_plan['code'], 'region_out_of_scope')
        self.assertIn('planta', rejected_plan['cause'])
        self.assertEqual(fixture.publication(), before_plan_rebuild)
        self.assertEqual(fingerprint(fixture.plan), edited_plan)
        self.assertEqual(fingerprint(fixture.world), disk_sources[0])
        grid = full_source['world']['grid']
        x0, z0, x1, z1, _ = index['houses']['A']['volume']
        stride = grid['region'] * grid['spacing']
        consumer = [math.floor((center - origin) / stride)
                    for center, origin in zip(((x0+x1)/2, (z0+z1)/2), grid['origin'])]
        shared = fixture.bar('region', 'rebuild', '--region', json.dumps(consumer), engine=True, timeout=600)['region']
        self.assertEqual((shared['mode'], shared['pending']), ('regional', False))
        self.assertEqual(set(shared['delta']['houses']), {'A', 'B'})
        self.assertEqual(fingerprint(vg10), unchanged['casa.vig'])
        self.assertEqual(fingerprint(base), unchanged['casa.sectors'])
        signatures = set()
        for name, key in house_keys.items():
            updated = fixture.chunk('dependencies', key)['disk']
            self.assertEqual(updated['publication'], 'current')
            house, = updated['details']['houses']
            self.assertEqual((house['id'], Path(house['plan'])), (name, fixture.plan))
            self.assertNotEqual(house['plan_signature'], old_houses[name][0])
            self.assertNotEqual(self.levels(updated['details'], 'delta', overlay), old_houses[name][1])
            signatures.add(house['plan_signature'])
        self.assertEqual(len(signatures), 1)
        self.assertEqual(fingerprint(fixture.plan), edited_plan)

        fixture.bar('terrain', 'noise', '--seed', '2', '--frequency', '0.02', '--height', '-0.005', '--amplitude', '0.005')
        global_result = fixture.bar('region', 'rebuild', '--region', '[0,0]', timeout=600)['region']
        self.assertEqual((global_result['mode'], global_result['pending'], global_result['delta']), ('global', False, None))
        self.assertIn('base', global_result['reason'])
        self.assertNotEqual(base.stat().st_ino, unchanged['casa.sectors'][0])
        self.assertNotEqual(vg10.stat().st_ino, unchanged['casa.vig'][0])
        rebuilt = fixture.chunk('inspect', LOCAL)
        self.assertEqual(rebuilt['disk']['publication'], 'current')
        self.assertEqual(rebuilt['disk']['details']['terrain']['base'], 'noise')
        self.levels(rebuilt['disk']['details'], 'base', base)
        evidence('region-rebuild', base=unchanged['casa.sectors'], vg10=unchanged['casa.vig'][:2],
                 distant_before=far_before[min(far_before)], distant_after=far_after[min(far_after)],
                 delta_bytes=delta['sector_bytes'], pending=result['pending'],
                 refusal=rejected_plan['code'], cause=global_result['reason'])

    def test_benchmarks_use_real_route_and_region_artifacts(self):
        fixture = WorldFixture(self)
        fixture.build_dir.mkdir()
        sentinel = fixture.build_dir / 'foreign.dat'
        sentinel.write_bytes(b'fora do sandbox do benchmark')
        protected = (fixture.world, fixture.plan, fixture.project / 'projeto.json', sentinel)
        before = tuple(map(fingerprint, protected))
        streaming = fixture.bar('bench', 'streaming', '--from', '[-48,2,-48]', '--to', '[48,2,48]',
                                '--steps', '5', '--interval-ms', '500', timeout=900)
        world = fixture.bar('bench', 'world', engine=True, timeout=900)
        for kind, payload in (('streaming', streaming), ('world', world)):
            with self.subTest(kind=kind):
                self.assertEqual((payload['schema_version'], payload['mode'], payload['type']), (1, 'cpu_headless', kind))
                self.assertEqual(payload['units'], dict(duration='ms', size='bytes', position='m'))
                self.assertEqual(payload['scenario']['id'], 'project-copy-v1')
                self.assertEqual(payload['scenario']['regions'], 16)
                metrics = payload['samples']['observed']['metrics']
                self.assertGreater(metrics['package_bytes'], 0)
                self.assertGreater(metrics['base_sector_bytes'], 0)
                self.assertTrue(math.isfinite(metrics['index_ms']) and metrics['index_ms'] >= 0)
        self.assertEqual(streaming['scenario']['source_digest'], world['scenario']['source_digest'])
        route = [[n, 2, n] for n in (-48, -24, 0, 24, 48)]
        self.assertEqual(streaming['scenario']['route'], dict(points=route, interval_ms=500))
        stream_data = streaming['samples']['observed']['metrics']
        steps = stream_data['steps']
        self.assertEqual([row['eye'] for row in steps], route)
        self.assertGreater(steps[0]['file_bytes'], 0)
        self.assertGreater(steps[0]['admitted'], 0)
        self.assertEqual(steps[0]['departed'], 0)
        self.assertTrue(any(row['entered'] or row['departed'] for row in steps[1:]), steps)
        admitted = 0
        for number, row in enumerate(steps):
            with self.subTest(step=number):
                self.assertAlmostEqual(row['t_ms'], number * 500)
                for field in ('rank_ms', 'read_ms'):
                    self.assertTrue(math.isfinite(row[field]) and row[field] >= 0, row)
                self.assertLessEqual(row['departed'], admitted)
                admitted += row['entered'] - row['departed']
                self.assertEqual(row['admitted'], admitted)
                self.assertEqual(row['delta_memory_bytes'], 0)
                self.assertEqual(row['file_bytes'] > 0, row['entered'] > 0)
        self.assertEqual(stream_data['totals'], dict(steps=5, **{field: sum(row[field] for row in steps)
                         for field in ('admitted', 'entered', 'departed', 'file_bytes', 'delta_memory_bytes')}))

        world_data = world['samples']['observed']['metrics']
        regions = world_data['regions']
        self.assertEqual(len(regions), 16)
        self.assertEqual({tuple(row['region']) for row in regions}, {(x, z) for x in range(4) for z in range(4)})
        for row in regions:
            with self.subTest(region=row['region']):
                x, z = row['region']
                self.assertEqual(row['chunk'], [x-2, z-2, 1])
                for field in ('levels', 'vertices', 'indices', 'file_bytes'):
                    self.assertGreater(row[field], 0, row)
                self.assertEqual(row['file_bytes'], 60 * row['vertices'] + 4 * row['indices'])
                self.assertEqual(row['delta_memory_bytes'], 0)
                self.assertTrue(math.isfinite(row['read_ms']) and row['read_ms'] >= 0, row)
        self.assertEqual(world_data['totals'], dict(families=16, **{field: sum(row[field] for row in regions)
                         for field in ('levels', 'vertices', 'indices', 'file_bytes', 'delta_memory_bytes')}))
        self.assertLess(world_data['totals']['file_bytes'], world_data['base_sector_bytes'])

        invalid = fixture.bar('bench', 'streaming', '--from', '[-65,2,-48]', '--to', '[48,2,48]', ok=False)
        self.assertIn('fora da grade', invalid['error'])
        invalid = fixture.bar('bench', 'world', '--steps', '5', engine=True, ok=False)
        self.assertIn('steps', invalid['error'])
        self.assertEqual(tuple(map(fingerprint, protected)), before)
        self.assertEqual(list(fixture.build_dir.iterdir()), [sentinel])
        evidence('region-bench', streaming=stream_data['totals'], world=world_data['totals'],
                 steps=[[row[field] for field in ('t_ms', 'entered', 'departed', 'file_bytes')] for row in steps],
                 region_file_bytes=[regions[0]['file_bytes'], regions[-1]['file_bytes']],
                 index_ms=[round(data['index_ms'], 3) for data in (stream_data, world_data)],
                 rank_ms=round(sum(row['rank_ms'] for row in steps), 3),
                 read_ms=[round(sum(row['read_ms'] for row in rows), 3) for rows in (steps, regions)])


@unittest.skipUnless(os.environ.get('BAR_TEST_LIVE') == '1', 'BAR_TEST_LIVE=1 exige engine nativa e Vulkan disponíveis')
class BarRegionLiveTests(unittest.TestCase):
    def test_live_residency(self):
        fixture = WorldFixture(self)
        fixture.build()
        before = fixture.chunk('inspect', LOCAL)
        self.assertEqual(before['disk']['publication'], 'current')
        self.assertEqual(before['live'], DISCONNECTED)
        levels = before['disk']['details']['levels']
        self.assertTrue(levels)
        self.assertTrue(all(row['origin'] == 'base' for row in levels))
        try:
            fixture.response(fixture.run(*fixture.engine, 'live', 'connect', '--headless', '--size', '640x360',
                                         '--data', str(fixture.data), '--json', timeout=120))
            deadline = time.monotonic() + 20
            while True:
                opened = fixture.chunk('inspect', LOCAL)
                status = opened['live']
                if (status['connection'], status.get('supported')) != ('connected', True):
                    self.fail(f'Residência indisponível: {status}\n{fixture.live_log()}')
                resident = {row['kind'] for row in status['levels'] if row['state'] == 'resident'}
                if resident:
                    break
                if time.monotonic() >= deadline:
                    self.fail(f'Nenhum nível residente em {LOCAL}: {status}\n{fixture.live_log()}')
                time.sleep(0.15)
            self.assertEqual(opened['disk']['publication'], 'current')
            self.assertEqual({row['kind'] for row in status['levels']}, {row['lod'] for row in levels})
            missing = fixture.chunk('inspect', (99, 99, 1))
            self.assertEqual(missing['state'], 'absent')
            self.assertEqual(missing['live'], dict(connection='connected', supported=True, levels=[]))

            fixture.bar('terrain', 'raise', '--at', '[-33,-48]', '--radius', '2', '--amount', '0.5', engine=True)
            stale = fixture.chunk('inspect', LOCAL)
            self.assertEqual(stale['disk']['publication'], 'stale')
            self.assertEqual(stale['disk']['details']['levels'], levels)
            status = stale['live']
            self.assertEqual((status['connection'], status.get('supported')), ('connected', True), status)
            self.assertEqual({row['kind'] for row in status['levels']}, {row['lod'] for row in levels})
            self.assertTrue(resident & {row['kind'] for row in status['levels'] if row['state'] == 'resident'}, status)
        finally:
            # O endereço combina o projeto descartável com o runtime privado, nunca a sessão do usuário.
            stopped = fixture.run(*fixture.engine, 'live', 'stop', '--json')
        fixture.response(stopped)
        deadline = time.monotonic() + 10
        while True:
            after = fixture.chunk('inspect', LOCAL)
            if after['live'] == DISCONNECTED:
                break
            if time.monotonic() >= deadline:
                self.fail(f'Sessão ainda acessível após stop: {after["live"]}\n{fixture.live_log()}')
            time.sleep(0.15)
        self.assertEqual(after['disk']['publication'], 'stale')
        evidence('region-live', chunk=LOCAL, samples=[dict(disk=row['disk']['publication'], **row['live'])
                                                       for row in (before, stale, after)])


if __name__ == '__main__':
    unittest.main()
