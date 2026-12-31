"""Provas isoladas do protocolo cognitivo nativo."""
import copy
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import probes


class IntelligenceProtocolTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = TemporaryDirectory()
        cls.addClassCleanup(temporary.cleanup)
        folder = Path(temporary.name)
        cls.env = probes.environment()
        cmd = probes.template('CMakeFiles/vigilia-engine.dir/src/app/main.cpp.o', cls.env)
        objects = probes.compile_all(folder, [
            (cmd, 'src/diagnostics/intelligence.cpp'),
            (cmd, 'tests/native/intelligence_protocol_probe.cpp'),
        ], cls.env)
        cls.probe = folder / 'intelligence_protocol_probe'
        link = subprocess.run([cmd[0], *map(str, objects), '-o', str(cls.probe)],
                              cwd=probes.BUILD, env=cls.env, capture_output=True,
                              text=True, timeout=60)
        if link.returncode:
            raise RuntimeError(f'Falha ao ligar sonda:\n{link.stdout}\n{link.stderr}')

    def invoke(self, operation, *, success=True, **payload):
        process = subprocess.run([str(self.probe)], input=json.dumps(dict(operation=operation, **payload)),
                                 capture_output=True, text=True, env=self.env, timeout=10)
        diagnostic = f'saída:\n{process.stdout}\nerro:\n{process.stderr}'
        if not success:
            self.assertNotEqual(process.returncode, 0, diagnostic)
            self.assertEqual(process.stdout, '', diagnostic)
            return None
        self.assertEqual(process.returncode, 0, diagnostic)
        self.assertEqual(process.stderr, '', diagnostic)
        return json.loads(process.stdout)

    @staticmethod
    def trace():
        return {
            'format': 1, 'complete': True,
            'identity': {
                'engine': 'engine-1', 'scene_revision': 'scene-1', 'scene_content': 'scene-hash',
                'package_content': 'package-hash', 'logic_revision': 'logic-1', 'tick_hz': 60,
                'seed': 7, 'subjects': {
                    'a': {'profile': 'profile-a', 'revision': 'revision-a'},
                    'b': {'profile': 'profile-b', 'revision': 'revision-b'},
                },
            },
            'entries': [
                {'tick': 0, 'seq': 0, 'individual': 'a', 'kind': 'observation',
                 'data': {'stimulus': 'noise', 'sense': 'hearing', 'at': 0.0, 'confidence': 0.8,
                          'point': [0, 0, 0], 'source': None}},
                {'tick': 0, 'seq': 1, 'individual': 'b', 'kind': 'observation',
                 'data': {'stimulus': 'help', 'sense': 'sight', 'at': 0.0, 'confidence': 0.9,
                          'point': [0, 0, 0], 'source': 'a'}},
                {'tick': 1, 'seq': 0, 'individual': 'b', 'kind': 'controller',
                 'data': {'rule': 'respond', 'controller': 'walk', 'serial': 1, 'phase': 'started',
                          'reason': 'selected', 'destination': [0, 0, 0]}},
                {'tick': 1, 'seq': 1, 'individual': 'b', 'kind': 'result',
                 'data': {'rule': 'respond', 'serial': 1, 'phase': 'finished', 'reason': 'arrived'}},
            ],
        }

    def test_scenario_refuses_out_of_order_and_conflicting_inputs(self):
        scenario = {'format': 1, 'scene': {'package': 'local/package', 'revision': 'revision'},
                    'start': {'eye': [0, 0, 0], 'forward': [0, 0, 1]}, 'ticks': 4, 'seed': 7,
                    'inputs': [{'tick': 0, 'move': [1, 0]}, {'tick': 2, 'key': 'action'}]}
        self.assertEqual(self.invoke('validate', scenario=scenario), {'ok': True})
        invalid = []
        for tick in (0, True):
            case = copy.deepcopy(scenario)
            case['inputs'][1]['tick'] = tick
            invalid.append(case)
        case = copy.deepcopy(scenario)
        case['inputs'][0]['tick'], case['inputs'][1]['tick'] = 2, 1
        invalid.append(case)
        case = copy.deepcopy(scenario)
        case['start']['forward'] = [0, 0, 0]
        invalid.append(case)
        case = copy.deepcopy(scenario)
        case['inputs'][1]['interact'] = True
        invalid.append(case)
        for case in invalid:
            with self.subTest(scenario=case):
                self.assertEqual(self.invoke('validate', scenario=case),
                                 {'ok': False, 'error': 'invalid_argument'})
        self.assertEqual(self.invoke('validate', scenario=scenario), {'ok': True})

    def test_explanation_has_only_the_selected_subject(self):
        trace = self.trace()
        explanation = self.invoke('explain', individual='a', trace=trace)
        self.assertEqual(explanation, {'format': 1, 'ok': True, 'individual': 'a', 'complete': True,
                                       'identity': trace['identity'] | {'subjects': {'a': trace['identity']['subjects']['a']}},
                                       'entries': trace['entries'][:1]})
        self.assertIsNone(explanation['entries'][0]['data']['source'])
        self.invoke('explain', individual='absent', trace=trace, success=False)
        explanation = self.invoke('explain', individual='b', trace=trace)
        self.assertEqual(explanation, {'format': 1, 'ok': True, 'individual': 'b', 'complete': True,
                                       'identity': trace['identity'] | {'subjects': {'b': trace['identity']['subjects']['b']}},
                                       'entries': trace['entries'][1:]})
        invalid = copy.deepcopy(trace)
        invalid['entries'][0]['data']['source'] = 'b'
        self.invoke('explain', individual='a', trace=invalid, success=False)

    def test_replay_reports_first_difference_and_refuses_incompatible_trace(self):
        expected = self.trace()
        self.assertEqual(self.invoke('compare', expected=expected, actual=copy.deepcopy(expected)),
                         {'format': 1, 'ok': True, 'entries': 4})
        actual = copy.deepcopy(expected)
        actual['entries'][2]['data']['destination'][1] = 2
        actual['entries'][3]['data']['reason'] = 'changed'
        self.assertEqual(self.invoke('compare', expected=expected, actual=actual),
                         {'format': 1, 'ok': False, 'error': {
                             'code': 'replay_divergence', 'tick': 1, 'seq': 0, 'individual': 'b',
                             'field': 'entries[2].data.destination[1]', 'expected': 0, 'actual': 2}})
        actual['identity']['package_content'] = 'another-package'
        self.assertEqual(self.invoke('compare', expected=expected, actual=actual),
                         {'format': 1, 'ok': False, 'error': {
                             'code': 'identity_mismatch', 'field': 'identity.package_content',
                             'expected': 'package-hash', 'actual': 'another-package'}})
        actual['complete'] = False
        self.assertEqual(self.invoke('compare', expected=expected, actual=actual),
                         {'format': 1, 'ok': False, 'error': {'code': 'trace_incomplete'}})

        with_null = copy.deepcopy(expected)
        with_null['entries'] = with_null['entries'][:3]
        with_null['entries'][2]['data']['destination'] = None
        without_entry = copy.deepcopy(with_null)
        without_entry['entries'].pop()
        for left, right, present, absent in ((with_null, without_entry, 'expected', 'actual'),
                                             (without_entry, with_null, 'actual', 'expected')):
            with self.subTest(present=present):
                result = self.invoke('compare', expected=left, actual=right)
                self.assertFalse(result['ok'])
                error = result['error']
                self.assertEqual(error['code'], 'replay_divergence')
                self.assertEqual((error['tick'], error['seq'], error['individual']), (1, 0, 'b'))
                self.assertEqual(error['field'], 'entries[2]')
                self.assertNotIn(absent, error)
                self.assertIn(present, error)
                self.assertIn('destination', error[present]['data'])
                self.assertIsNone(error[present]['data']['destination'])
