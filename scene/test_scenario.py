import argparse
from copy import deepcopy
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import project
import replay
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
            {'act': 'say', 'line': 'maraReport'}, {'act': 'key', 'key': 'Right'}, {'act': 'click'},
            {'act': 'item', 'do': 'equip', 'id': 'camera'}, {'act': 'item', 'do': 'stow'},
            {'wait': {'path': 'doors.0.state', 'equals': 'open'}, 'timeout': 5},
            {'expect': {'path': 'evidence', 'contains': 'denial'}}, {'capture': 'fim'},
            {'act': 'press', 'action': 'place-box'}, {'act': 'hold', 'action': 'lock', 'seconds': 1}, {'reopen': True},
        ]
        self.assertIs(scenario.validate(data), data)

    def test_without_case_accepts_play_but_not_lines(self):
        data = {'format': 1, 'id': 'prova', 'weather': 'storm',
                'steps': [{'act': 'press', 'action': 'save'}, {'reopen': True}]}
        # Um projeto sem ocorrência não tem as falas compiladas.
        with mock.patch.object(scenario, 'lines', side_effect=ValueError('Falas ausentes')):
            self.assertIs(scenario.validate(data), data)
            data['steps'].append({'act': 'say', 'line': 'maraReport'})
            with self.assertRaises(Invalid) as caught:
                scenario.validate(data)
        self.assertEqual(caught.exception.detail['entity'], 'scenario/prova/steps/3')
        self.assertEqual(caught.exception.detail['field'], 'act')

    def test_refuses_bad_steps_naming_step_and_field(self):
        for step, field in (
                ({'act': 'voar'}, 'act'),
                ({'act': 'walk', 'to': [1]}, 'to'),
                ({'act': 'walk', 'to': [1, float('nan')]}, 'to'),
                ({'act': 'look', 'at': ''}, 'at'),
                ({'act': 'press', 'action': 'drag'}, 'action'),
                ({'act': 'hold', 'action': 'voar', 'seconds': 1}, 'action'),
                ({'act': 'hold', 'action': 'drag', 'seconds': 0}, 'seconds'),
                ({'act': 'say', 'line': 'ninguem'}, 'line'),
                ({'act': 'press', 'action': 'cab', 'to': [1, 2]}, 'to'),
                ({'act': 'key', 'key': ''}, 'key'),
                ({'act': 'click', 'at': [1, 2]}, 'at'),
                ({'act': 'item', 'do': 'jogar', 'id': 'camera'}, 'do'),
                ({'act': 'item', 'do': 'equip'}, 'id'),
                ({'act': 'item', 'do': 'stow', 'id': 'camera'}, 'id'),
                ({'wait': {'path': 'clock'}}, 'path'),
                ({'wait': {'path': 'clock', 'equals': 1, 'contains': 1}}, 'path'),
                ({'wait': {'path': 'clock', 'equals': 1}, 'timeout': 0}, 'timeout'),
                ({'expect': {'path': 'clock', 'equals': 1}, 'timeout': 5}, 'timeout'),
                ({'capture': '../fora'}, 'capture'),
                ({'capture': 'a', 'act': 'press'}, 'passo'),
                ({'reopen': False}, 'reopen'),
                ({'reopen': 1}, 'reopen'),
                ({'reopen': True, 'timeout': 5}, 'timeout'),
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
        examples = scenario.ENGINE / 'tests' / 'scenarios'
        self.assertTrue((examples / 'casa-de-exemplo.json').is_file())
        for path in sorted(examples.glob('*.json')):
            with self.subTest(path=path.name):
                self.assertNotIn('case', scenario.load(path))

    def test_project_walkthroughs(self):
        for path in sorted((project.ROOT / 'cenarios' / 'percursos').glob('*.json')):
            with self.subTest(path=path.name):
                scenario.load(path)


class ReopenTests(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.directory = Path(folder.name)
        patch = mock.patch.object(scenario.live, 'runtime', return_value=self.directory)
        patch.start()
        self.addCleanup(patch.stop)
        self.open, self.sessions, self.events = None, [], []

    def launch(self, address, log, **options):
        self.assertIsNone(self.open, 'a sessão anterior ainda estava aberta')
        self.open = len(self.sessions)
        self.sessions.append((address, options))
        self.events.append('abre')
        return self.open, {'ok': True}

    def close(self, process):
        self.assertEqual(process, self.open)
        self.open = None
        self.events.append('fecha')

    def request(self, command, **values):
        self.assertIsNotNone(self.open)
        self.events.append(values.get('action', command))
        return {'ok': True}

    def run_with(self, launch, **header):
        data = {'format': 1, 'id': 'prova', **header, 'steps': [
            {'act': 'press', 'action': 'save'}, {'reopen': True}, {'act': 'press', 'action': 'load'}]}
        with mock.patch.multiple(scenario.live, launch=launch, close=self.close, request=self.request):
            return scenario.run(data, self.directory)

    def test_reopens_with_the_same_arguments_and_data(self):
        for header in ({'weather': 'storm'}, {'case': 'vig-001'}):
            with self.subTest(header=header):
                self.sessions, self.events = [], []
                result = self.run_with(self.launch, **header)
                self.assertTrue(result['ok'], result)
                self.assertEqual(self.events, ['abre', 'save', 'fecha', 'abre', 'load', 'fecha'])
                self.assertEqual(self.sessions[0], self.sessions[1])
                options = self.sessions[0][1]
                self.assertEqual(options['data'], self.directory / 'dados')
                self.assertEqual((options['case'], options['weather']), (header.get('case'), header.get('weather')))

    def test_compact_scenario_keeps_first_failure_and_writes_full_report(self):
        path = self.directory / 'check.json'
        path.write_text(json.dumps(dict(format=1, id='check', steps=[
            {'expect': {'path': 'doors.0.state', 'equals': 'open'}}, {'reopen': True}])), encoding='utf-8')

        def request(command, **values):
            if command == 'wait':
                return dict(ok=False, expected='open', actual='closed')
            self.assertEqual(command, 'state')
            raise RuntimeError('sessão encerrou antes de enviar o estado')

        parser = argparse.ArgumentParser()
        replay.register(parser.add_subparsers(required=True))
        args = parser.parse_args(['test', 'scenario', str(path), '--summary'])
        with mock.patch.object(replay, '_root', return_value=self.directory), \
                mock.patch.multiple(scenario.live, launch=self.launch, close=self.close, request=request):
            result = args.handler(args)
        self.assertEqual(result, dict(ok=False, scenario='check', report=result['report'],
                                      step=1, expected='open', actual='closed'))
        report = json.loads(Path(result['report']).read_text(encoding='utf-8'))
        self.assertEqual(report['steps'][0]['expect']['path'], 'doors.0.state')
        self.assertIn('estado', report['state_error'])
        self.assertEqual(self.events, ['abre', 'fecha'])

    def test_failed_reopen_reports_the_step(self):
        def launch(*args, **options):
            if self.sessions:
                raise RuntimeError('Falha iniciando')
            return self.launch(*args, **options)

        result = self.run_with(launch)
        self.assertEqual((result['ok'], result['step'], result['error']), (False, 2, 'Falha iniciando'))
        self.assertEqual(self.events, ['abre', 'save', 'fecha'])


if __name__ == '__main__':
    unittest.main()
