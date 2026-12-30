"""Linha de comando e pasta de dados das sessões abertas por live.py, sem abrir a engine."""
import argparse
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import live
import pack


class LiveRequestTests(unittest.TestCase):
    def test_optional_only_hides_missing_endpoint(self):
        for error in (live.ipc.EndpointAbsent('canal'), PermissionError('acesso negado')):
            with self.subTest(error=error), mock.patch.object(live.ipc, 'exchange', side_effect=error):
                if isinstance(error, live.ipc.EndpointAbsent):
                    self.assertIsNone(live.request('status', optional=True))
                else:
                    with self.assertRaises(PermissionError):
                        live.request('status', optional=True)
        for data, error in ((b'', RuntimeError), (b'[]', ValueError)):
            with self.subTest(data=data), mock.patch.object(live.ipc, 'exchange', return_value=data):
                with self.assertRaises(error):
                    live.request('status', optional=True)


class LiveStartTests(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.dev = self.root / 'dev'
        self.popen, self.ensure = mock.Mock(), mock.Mock()
        for patch in (
                mock.patch.object(live, '_dev', return_value=self.dev),
                mock.patch.object(live, '_runtime', return_value=self.root / 'canal'),
                mock.patch.object(live, 'request', side_effect=lambda command, optional=False, **_:
                                  None if optional else {'ok': True}),
                mock.patch.object(live, '_initial_request', return_value={'ok': True}),
                mock.patch.object(live.ipc, 'launch_tree', self.popen),
                mock.patch.object(live.ipc, 'detach_tree'),
                mock.patch('native_module.arguments', return_value=[]),
                mock.patch.object(pack, 'ensure', self.ensure)):
            patch.start()
            self.addCleanup(patch.stop)
        self.parser = argparse.ArgumentParser()
        live.register(self.parser.add_subparsers())

    def connect(self, *options):
        """Abre pela linha de comando e devolve os argumentos da engine e a pasta de dados."""
        live.handle(self.parser.parse_args(['live', 'connect', *options]))
        command = [str(part) for part in self.popen.call_args.args[0]]
        return command, Path(self.popen.call_args.kwargs['env']['XDG_DATA_HOME'])

    def test_free_session_takes_weather_and_keeps_its_data(self):
        save = self.dev / 'livre' / 'partida.json'
        save.parent.mkdir(parents=True)
        save.write_text('{}')
        command, data = self.connect('--weather', 'storm', '--headless')
        self.assertEqual(command[command.index('--weather') + 1], 'storm')
        self.assertIn('--headless', command)
        self.assertNotIn('--ocorrencia', command)
        self.assertEqual(data, (self.dev / 'livre').resolve())
        self.assertTrue(save.is_file())
        self.ensure.assert_called_once_with()

    def test_free_session_uses_given_data(self):
        _, data = self.connect('--data', str(self.root / 'outra'))
        self.assertEqual(data, (self.root / 'outra').resolve())
        self.assertFalse((self.dev / 'livre').exists())

    def test_case_starts_with_clean_data(self):
        save = self.dev / 'caso' / 'partida.json'
        save.parent.mkdir(parents=True)
        save.write_text('{}')
        command, data = self.connect('--case', 'vig-001', '--weather', 'dry')
        self.assertEqual(command[command.index('--ocorrencia') + 1], 'vig-001')
        self.assertEqual(command[command.index('--weather') + 1], 'dry')
        self.assertEqual(data, (self.dev / 'caso').resolve())
        self.assertFalse(save.exists())

    def test_game_file_owns_the_weather(self):
        with self.assertRaisesRegex(ValueError, '--jogo'):
            self.connect('--jogo', 'jogo.json', '--weather', 'dry')
        self.popen.assert_not_called()


if __name__ == '__main__':
    unittest.main()
