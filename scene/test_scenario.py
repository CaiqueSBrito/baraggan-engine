from copy import deepcopy
import json
import unittest
from unittest import mock

import scenario
from structure import Invalid

BASE = {
    'format': 1, 'id': 'prova', 'case': 'vig-001',
    'steps': [{'act': 'press', 'action': 'cab'}],
}


class ScenarioTests(unittest.TestCase):
    def setUp(self):
        patch = mock.patch.object(scenario, 'lines', return_value={'maraReport'})
        patch.start()
        self.addCleanup(patch.stop)

    def refuse(self, step, field):
        data = deepcopy(BASE)
        data['steps'].append(step)
        with self.assertRaises(Invalid) as caught:
            scenario.validate(data)
        self.assertEqual(caught.exception.detail['entity'], 'scenario/prova/steps/2')
        self.assertEqual(caught.exception.detail['field'], field)

    def test_accepts_every_step_kind(self):
        data = deepcopy(BASE)
        data['steps'] += [
            {'act': 'walk', 'to': [4.0, -1.9], 'timeout': 20}, {'act': 'look', 'at': 'door/0'},
            {'act': 'look', 'at': [1, 2, 3]}, {'act': 'hold', 'action': 'drag', 'seconds': 1.5},
            {'act': 'say', 'line': 'maraReport'},
            {'wait': {'path': 'doors.0.state', 'equals': 'open'}, 'timeout': 5},
            {'expect': {'path': 'evidence', 'contains': 'denial'}}, {'capture': 'fim'},
        ]
        self.assertIs(scenario.validate(data), data)

    def test_refuses_bad_steps_naming_step_and_field(self):
        for step, field in (
                ({'act': 'voar'}, 'act'),
                ({'act': 'walk', 'to': [1]}, 'to'),
                ({'act': 'walk', 'to': [1, float('nan')]}, 'to'),
                ({'act': 'look', 'at': ''}, 'at'),
                ({'act': 'press', 'action': 'drag'}, 'action'),
                ({'act': 'hold', 'action': 'cab', 'seconds': 1}, 'action'),
                ({'act': 'hold', 'action': 'drag', 'seconds': 0}, 'seconds'),
                ({'act': 'say', 'line': 'ninguem'}, 'line'),
                ({'act': 'press', 'action': 'cab', 'to': [1, 2]}, 'to'),
                ({'wait': {'path': 'clock'}}, 'path'),
                ({'wait': {'path': 'clock', 'equals': 1, 'contains': 1}}, 'path'),
                ({'wait': {'path': 'clock', 'equals': 1}, 'timeout': 0}, 'timeout'),
                ({'expect': {'path': 'clock', 'equals': 1}, 'timeout': 5}, 'timeout'),
                ({'capture': '../fora'}, 'capture'),
                ({'capture': 'a', 'act': 'press'}, 'passo'),
                ('press', 'passo')):
            with self.subTest(step=step):
                self.refuse(step, field)

    def test_refuses_bad_header(self):
        for change, field in (({'format': 2}, 'format'), ({'id': '../x'}, 'id'), ({'case': 'vig-999'}, 'arquivo'),
                              ({'weather': 'neve'}, 'weather'), ({'steps': []}, 'steps')):
            with self.subTest(change=change), self.assertRaises(Invalid) as caught:
                scenario.validate(BASE | change)
            self.assertEqual(caught.exception.detail['field'], field)

    def test_shipped_scenarios_name_existing_actions(self):
        self.assertIn('cab', scenario.actions())
        for path in sorted((scenario.ENGINE / 'scene' / 'scenarios').glob('*.json')):
            with self.subTest(path=path.name):
                scenario.validate(json.loads(path.read_text(encoding='utf-8')))


if __name__ == '__main__':
    unittest.main()
