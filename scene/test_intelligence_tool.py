"""Contraprovas opt-in do palco CPU pelo executável DEV, sem renderizador."""
from copy import deepcopy
import json
import math
import os
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory
import unittest

import bake
import host
import intelligence_compiler
import probes
import stage
from test_intelligence_perception import FIXTURE, HOST, NEIGHBOR, PLAYER, perception_scene
from test_targets import SWITCH


ZONE = (-8., -4., 420., 4.)
FORWARD = (-1, 0, 0)
HELP_TICK, MOVE_TICK, STOP_TICK = 24, 90, 118


@unittest.skipUnless(os.environ.get('VIGILIA_COGNITION_PROOF') == '1',
                     'Defina VIGILIA_COGNITION_PROOF=1 para provar o palco no build DEV.')
class IntelligenceToolTests(unittest.TestCase):
    def setUp(self):
        self.binary = probes.BUILD / host.ENGINE_EXE
        self.assertTrue(self.binary.is_file(), f'Executável DEV consolidado ausente: {self.binary}')
        self.env = probes.environment()
        for display in ('DISPLAY', 'WAYLAND_DISPLAY'):
            self.env.pop(display, None)
        self.root = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.package = self.root / '.umbra' / 'inteligencia.vig'
        self.package.parent.mkdir()
        self.casa = self.package.with_name('casa.vig')

        fixture = json.loads(FIXTURE.read_text(encoding='utf-8'))
        positions = fixture['cena']
        self.request_point = positions['pedido']
        x, y, z = self.request_point
        self.eye = [x, y + 1.6, z]
        scene = perception_scene(positions)
        studio = scene['studio']
        profiles = fixture['perfis']
        for name, x in (('medio', 12), ('distante', 100), ('fora', 400)):
            subject = f'A/npc/{name}'
            npc = dict(studio['npcs'][NEIGHBOR], name=name, position=[x, 0, 0])
            studio['npcs'][subject] = npc
            scene['entities'][subject] = dict(npc, kind='npc')
            profiles['individuos'][subject] = deepcopy(profiles['individuos'][NEIGHBOR])
        studio['instances'].clear()
        del studio['bindings'][SWITCH]
        # O palco não tem tela; observação e decisão são verificadas pela trilha nativa.
        del studio['bindings']['A/regra/privacy']
        self.notice = studio['bindings'].pop('A/regra/decision')
        studio['players'] = {PLAYER: {'plays': True, 'eye': 1.6}}
        scene['entities'] = {subject: entity for subject, entity in scene['entities'].items()
                             if entity['kind'] in ('object', 'npc', 'regra')}
        scene.update(doors=[], devices=[], names={})
        scene['sound']['bodies'] = [0] * 4
        self.scene = scene
        self.write_studio()

        snapshot = (json.dumps(profiles).encode(), json.dumps(fixture['autorizacoes']).encode())
        payload, bundle = intelligence_compiler.prepare_snapshot(snapshot)
        self.package.write_bytes(payload)
        self.revisions = {npc: intelligence_compiler.behavior_revision(bundle[0][npc][1])
                          for npc in (HOST, NEIGHBOR)}
        self.write_room(slab=True)

    def write_studio(self):
        self.casa.with_suffix('.studio').write_bytes(stage.block(self.scene) + struct.pack('<I', 0))

    def write_room(self, *, slab):
        x, y, z = self.eye
        target = (x + FORWARD[0], y + FORWARD[1], z + FORWARD[2])
        graphics_bytes = (3 * bake.VERTEX_SIZE + 3 * 4 + 2 * (7 * bake.LAYER_BYTES + bake.THUMBNAIL_BYTES)
                          + 2 * 2 * 2 * 24 * 4 + 3 * bake.texture_bytes(*bake.PANORAMA_SIZE)
                          + 2 * bake.LAYER_BYTES)
        with self.casa.open('wb') as file:
            file.write(bake.HEADER.pack(bake.MAGIC, 3, 3, 3, 8, bake.LAYER_SIZE,
                                        *self.eye, *target, 0., 0., 0., *((0., 1., 0.) * 3),
                                        60., 4, 1, 2, 2, 2, 7, 0, 0, 1, -8., -4.))
            file.write(struct.pack('<9f', *((0., -1., 0.) * 3)))
            file.write(struct.pack('<4f', 0., 0., 0., 0.))
            file.write(struct.pack('<5f48s', *ZONE, 0., b'Sala'))
            for x in (-7., -6., -5., -4.):
                file.write(struct.pack('<8f', x, -3., .1, .1, 1., 0., 0., .1))
            file.write(struct.pack('<6f4I', 206., 0., 0., 214., 3., 4., 3, 0, 0, 0))
            file.write(struct.pack('<4s2I', b'NAV1', int(slab), 0))
            if slab:
                file.write(struct.pack('<6f', *ZONE, -.12, 0.))
            file.write(bake.light_table([(-8., -4., 0, 2, 2)], []))
            # O leitor CPU só usa o prefixo; o restante ocupa espaço lógico, sem atlas gravado.
            file.truncate(file.tell() + graphics_bytes)

    def scenario(self):
        return {'format': 1, 'scene': {'package': str(self.casa), 'revision': 'fixture-cpu-v1'},
                'start': {'eye': self.eye, 'forward': FORWARD}, 'ticks': 140, 'seed': 17,
                'inputs': [{'tick': HELP_TICK, 'key': 'F1'}, {'tick': MOVE_TICK, 'move': [0, -1]},
                           {'tick': STOP_TICK, 'move': [0, 0]}]}

    def run_tool(self, op, *, ok=True, **fields):
        request = dict(format=1, op=op, **fields)
        process = subprocess.run([self.binary, '--intelligence-tool'], cwd=self.root, input=json.dumps(request),
                                 text=True, capture_output=True, env=self.env, timeout=10)
        self.assertEqual(process.returncode, 0 if ok else 1, f'{op}: {process.stderr}\n{process.stdout}')
        response = json.loads(process.stdout)
        self.assertEqual(response['format'], 1, response)
        self.assertIs(response['ok'], ok, response)
        return response

    def trial(self, op, scenario, individual=HOST, **fields):
        return self.run_tool(op, package=str(self.package), scenario=scenario, individual=individual,
                             revision=self.revisions[individual], **fields)

    def test_help_explanation_and_replay_use_one_native_trace(self):
        scenario = self.scenario()
        answer = self.trial('simulate', scenario)
        self.assertEqual(answer['notes'], [])
        trace = answer['trace']
        entries = trace['entries']
        self.assertIs(trace['complete'], True)
        self.assertEqual(set(trace['identity']['subjects']), {HOST})
        self.assertEqual({entry['individual'] for entry in entries}, {HOST})
        heard = [(index, entry) for index, entry in enumerate(entries)
                 if entry['kind'] == 'observation' and entry['data']['stimulus'] == 'help']
        self.assertTrue(heard, 'F1 não produziu observação de socorro para o NPC autorizado')
        index, observation = heard[0]
        sound = observation['data']
        self.assertEqual((sound['sense'], sound['source']), ('hearing', PLAYER), observation)
        self.assertGreater(sound['confidence'], 0, observation)
        self.assertGreaterEqual(observation['tick'], HELP_TICK, observation)
        self.assertLessEqual(math.dist(sound['point'][::2], self.request_point[::2]), .3, observation)

        controls = [entry for entry in entries if entry['kind'] == 'controller'
                    and entry['data']['rule'] == 'socorro' and entry['data']['controller'] == 'cognitive']
        self.assertTrue(controls, 'Nenhum controle cognitivo assumiu o pedido ouvido')
        first = controls[0]
        self.assertGreater((first['tick'], first['seq']), (observation['tick'], observation['seq']), first)
        self.assertLess(first['tick'], MOVE_TICK, first)
        self.assertGreaterEqual(entries[-1]['tick'], STOP_TICK, 'A trilha não chegou ao fim do deslocamento')
        # O comando de andar posterior não troca o ponto já ouvido por um alvo móvel.
        for control in controls:
            destination = control['data']['destination']
            self.assertIsNotNone(destination, control)
            self.assertLessEqual(math.dist(destination, sound['point']), .3, control)

        explained = self.run_tool('explain', individual=HOST, trace=trace)
        self.assertEqual(explained['individual'], HOST)
        self.assertIs(explained['complete'], True)
        self.assertEqual(explained['identity'], trace['identity'])
        self.assertEqual(explained['entries'], entries)
        self.assertEqual(self.trial('replay', scenario, trace=trace)['entries'], len(entries))

        changed_input = deepcopy(scenario)
        changed_input['inputs'][0]['key'] = 'F2'
        refused = self.trial('replay', changed_input, trace=trace, ok=False)
        self.assertEqual(refused['code'], 'identity_mismatch', refused)
        error = refused['error']
        self.assertEqual(error['code'], 'identity_mismatch', error)
        self.assertEqual(error['field'], 'identity.scene_content', error)
        self.assertEqual(error['expected'], trace['identity']['scene_content'], error)
        self.assertNotEqual(error['actual'], error['expected'], error)
        self.assertRegex(error['actual'], r'\A[0-9a-f]+\Z')
        self.assertRegex(error['expected'], r'\A[0-9a-f]+\Z')

        changed_trace = deepcopy(trace)
        confidence = 0.5 if sound['confidence'] != 0.5 else 0.75
        changed_trace['entries'][index]['data']['confidence'] = confidence
        diverged = self.trial('replay', scenario, trace=changed_trace, ok=False)
        self.assertEqual(diverged['code'], 'replay_divergence', diverged)
        self.assertEqual(diverged['error'], {'code': 'replay_divergence', 'tick': observation['tick'],
                                            'seq': observation['seq'], 'individual': HOST,
                                            'field': f'entries[{index}].data.confidence',
                                            'expected': confidence, 'actual': sound['confidence']})

        neighbor = self.trial('simulate', scenario, NEIGHBOR)['trace']
        self.assertIs(neighbor['complete'], True)
        self.assertEqual({entry['individual'] for entry in neighbor['entries']}, {NEIGHBOR})
        self.assertTrue(any(entry['kind'] == 'decision' for entry in neighbor['entries']))
        for entry in neighbor['entries']:
            if entry['kind'] == 'observation':
                self.assertNotEqual(entry['data']['stimulus'], 'help', entry)
                self.assertNotEqual(entry['data']['source'], PLAYER, entry)
                if entry['data']['stimulus'] == 'noise':
                    self.assertIsNone(entry['data']['source'], entry)

    def check_timing(self, stats, samples):
        self.assertEqual(stats['samples'], samples, stats)
        for metric in ('mean', 'median', 'p95', 'max'):
            self.assertGreaterEqual(stats[metric], 0, stats)

    def test_small_benchmark_compares_real_stage_and_kernel(self):
        scenario = self.scenario()
        # No A/B, o observador fica perto dos dois NPCs mesmo quando a rotina os leva ao refúgio.
        scenario['start']['eye'] = [0, self.eye[1], self.eye[2]]
        scenario['inputs'] = [row for row in scenario['inputs'] if 'move' not in row]
        result = self.run_tool('bench', package=str(self.package), scenario=scenario, population=5, warmup_ticks=8)
        self.assertEqual(result['scope'], 'native_intelligence')
        self.assertEqual(result['tick_hz'], 60)
        self.assertEqual(result['population_requested'], 5)
        self.assertEqual(result['notes'], [])
        self.assertIs(result['renderer_initialized'], False)
        self.assertEqual(result['lod4_coverage'], 'not_measured')
        self.assertIsNone(result['shared_heap_bytes'])
        self.assertEqual(result['package_file_bytes'], self.package.stat().st_size)

        baseline, profiled = result['baseline'], result['profiled']
        for name, arm, profile_count in (('baseline', baseline, 0), ('profiled', profiled, 5)):
            with self.subTest(arm=name):
                self.assertEqual(arm['scope'], 'native_stage_tick_offline')
                self.assertEqual((arm['resident_npcs'], arm['profiled_npcs']), (5, profile_count))
                self.assertEqual((arm['warmup_ticks'], arm['measured_ticks']), (8, 132))
                self.check_timing(arm['wall_ns_per_tick'], 132)
                for metric in ('thread_cpu_ns_per_tick', 'evaluator_thread_cpu_ns_per_tick'):
                    if arm[metric] is not None:
                        self.check_timing(arm[metric], 132)
                for metric in ('allocations_per_evaluation_window', 'allocations_per_stage_tick_window'):
                    if arm['allocator_coverage'] == 'not_measured':
                        self.assertIsNone(arm[metric])
                    else:
                        self.assertEqual(arm['allocator_coverage'],
                                         'linux_executable_operator_new_and_new_array_current_thread')
                        for counter in ('calls_total', 'requested_bytes_total', 'calls_max_tick'):
                            self.assertGreaterEqual(arm[metric][counter], 0, arm[metric])
        self.assertEqual((baseline['evaluations'], baseline['decisions']), (0, 0))
        self.assertGreater(profiled['evaluations'], 0)
        self.assertGreater(profiled['decisions'], 0)
        self.assertEqual(profiled['lod_end_counts'], [2, 1, 1, 1, None])
        self.assertGreater(profiled['known_resident_bytes'], 0)
        self.assertEqual(profiled['resident_coverage'], 'lower_bound_excluding_immutable_package_and_map_memory')

        self.assertEqual(result['kernel_coverage'], 'native_decide_with_pregated_availability')
        kernel = result['kernel']
        for field in ('profile_inputs', 'measured_calls', 'samples'):
            self.assertGreater(kernel[field], 0, kernel)
        self.check_timing(kernel['wall_ns_per_decision'], kernel['samples'])
        if kernel['thread_cpu_ns_per_decision'] is not None:
            self.assertEqual(kernel['thread_cpu_coverage'], 'current_thread')
            self.check_timing(kernel['thread_cpu_ns_per_decision'], kernel['samples'])
        else:
            self.assertEqual(kernel['thread_cpu_coverage'], 'not_measured')

    def test_nav1_empty_does_not_create_ground_from_zone(self):
        scenario = dict(self.scenario(), ticks=2, inputs=[])
        supported = self.trial('simulate', scenario)['trace']
        self.assertTrue(any(entry['kind'] == 'decision' and entry['data']['rule'] == 'rotina'
                            for entry in supported['entries']), 'A laje válida não permitiu escolher a rotina')

        # Mesmos olhos e mesma zona; só a lista de lajes NAV1 passa a ficar vazia.
        self.write_room(slab=False)
        unsupported = self.trial('simulate', scenario, ok=False)
        self.assertEqual(unsupported, {'format': 1, 'ok': False, 'code': 'intelligence_trial_start',
                                       'reason': 'Não há piso a até meio metro dos pés no início pedido.'})

    def test_missing_systems_become_notes_and_the_trial_goes_on(self):
        self.scene['studio']['bindings']['A/regra/decision'] = self.notice
        self.scene['creatures'], self.scene['species'] = [{'id': 'A/criatura/prova'}], {}
        self.write_studio()
        scenario = self.scenario()
        answer = self.trial('simulate', scenario)
        creatures, stopped = answer['notes']
        self.assertEqual(creatures, 'O ensaio não simula as criaturas desta cena.')
        self.assertIn('A/regra/decision', stopped)
        self.assertNotIn(str(self.root), stopped)
        decided = [entry['tick'] for entry in answer['trace']['entries'] if entry['kind'] == 'decision']
        self.assertGreater(max(decided), STOP_TICK, 'O ensaio não seguiu depois da parada do blueprint')
        self.assertNotIn('notes', answer['trace'])
        self.assertTrue(self.trial('replay', scenario, trace=answer['trace'])['ok'])

    def test_start_settles_on_the_floor_and_explains_a_refusal(self):
        base = dict(self.scenario(), ticks=2, inputs=[])
        x, y, z = self.eye

        def start(eye, ok=True, **more):
            return self.trial('simulate', dict(base, start=dict(eye=eye, forward=FORWARD, **more)), ok=ok)
        level = start(self.eye)['trace']['entries']
        self.assertEqual(start([x, y + .4, z])['trace']['entries'], level)
        for eye in ([x, y + .7, z], [x, y - .7, z], [10000, y, z]):
            with self.subTest(eye=eye):
                refused = start(eye, ok=False)
                self.assertEqual(refused['code'], 'intelligence_trial_start', refused)
                self.assertTrue(refused['reason'].endswith('.'), refused)
        self.assertNotEqual(start(self.eye, hour=21.5)['trace']['identity']['scene_content'],
                            start(self.eye, hour=3)['trace']['identity']['scene_content'])
        for hour in (24, -1, '21'):
            with self.subTest(hour=hour):
                self.assertEqual(start(self.eye, ok=False, hour=hour)['code'], 'intelligence_bad_request')


if __name__ == '__main__':
    unittest.main()
