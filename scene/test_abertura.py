"""Abertura do editor: a janela sobe antes do preparo e acompanha, cancela ou repete. O teste faz o papel da janela."""
import io
import json
import os
from pathlib import Path
import select
import socket
import sys
from tempfile import TemporaryDirectory
import threading
from types import SimpleNamespace
import unittest
from unittest import mock

import climate_assets
import editor
import project
import projects

OPENING = b'\x07\x00\x00\x00abertura binaria'
SLOW_PACK = '''\
import json, os, pathlib, sys, time
build = pathlib.Path(os.environ["UMBRA_PROJECT"]) / ".umbra"
(build / ".build-teste").mkdir()
(build / "pid").write_text(str(os.getpid()))
print(json.dumps({"etapa": "Calculando a luz", "progresso": 0.25}), flush=True)
time.sleep(60)
'''


class Process:
    """Processo da janela já encerrado com `status`."""

    def __init__(self, status):
        self.status = status

    def wait(self, timeout=None):
        return self.status


class FakeSession:
    """Sessão cujo `enter` segue `steps`: None (gerando), uma falha ou a abertura."""

    serve = editor.Session.serve

    def __init__(self, steps, job):
        self.steps, self.loading = steps, job
        self.terrain_work = True  # Sem pacotes para aparar depois de cada ordem.
        self.asked, self.closed = [], False

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.closed = True

    def enter(self, _place):
        step = self.steps.pop(0) if len(self.steps) > 1 else self.steps[0]
        if isinstance(step, Exception):
            raise step
        return step

    def request(self, command, _active, _rows):
        self.asked.append(command)
        return b''


class OpeningTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.patch(mock.patch.dict(os.environ, XDG_CONFIG_HOME=str(self.root / 'config')))
        self.folder = Path(projects.create('Prova', self.root, 'casa')['pasta'])
        self.patch(mock.patch.dict(os.environ, UMBRA_PROJECT=str(self.folder)))
        self.build = self.folder / '.umbra'
        self.build.mkdir(exist_ok=True)
        (self.build / 'casa.vig').write_bytes(b'casa')
        (self.build / 'casa.edit.json').write_text(json.dumps(dict(lamps=[], sound={}, bytes=4)), encoding='utf-8')
        self.log = io.StringIO()
        self.patch(mock.patch.object(sys, 'stderr', self.log))
        self.stale = self.patch(mock.patch.object(editor.pack, 'stale', return_value=[]))
        self.patch(mock.patch.object(editor.pack, 'refresh_campaign'))
        self.sessions = []
        self.steps, self.job = [OPENING], None

        def session(directory):
            current = FakeSession(self.steps, self.job)
            current.view = SimpleNamespace(package=SimpleNamespace(path=directory / 'partida.vig'))
            self.sessions.append(current)
            return current

        self.patch(mock.patch.object(editor, 'Session', session))

    def patch(self, patch):
        value = patch.start()
        self.addCleanup(patch.stop)
        return value

    def open(self, status=0, **options):
        parent, self.window = socket.socketpair()
        self.addCleanup(self.window.close)
        self.window.settimeout(10)
        self.launch_channel = self.patch(mock.patch.object(editor.ipc, 'launch_channel',
                                                          return_value=(parent, Process(status))))
        self.code = None

        def run():
            self.code = editor.open_editor({}, False, **options)

        self.thread = threading.Thread(target=run, daemon=True)
        self.thread.start()

    def finish(self):
        self.thread.join(10)
        self.assertFalse(self.thread.is_alive())
        return self.code

    def line(self):
        raw = bytearray()
        while not raw.endswith(b'\n'):
            byte = self.window.recv(1)
            self.assertTrue(byte, 'O canal fechou no meio da abertura')
            raw += byte
        return json.loads(raw)

    def until(self, key):
        """Conteúdo da próxima linha `key`; antes dela só pode vir andamento."""
        while key not in (line := self.line()):
            self.assertIn('preparando', line)
        return line[key]

    def send(self, order):
        self.window.sendall(json.dumps(dict(op=order)).encode() + b'\n')

    def rest(self):
        raw = b''
        while chunk := self.window.recv(4096):
            raw += chunk
        return raw

    def test_current_project_opens_without_subprocess_and_waits_for_the_window(self):
        self.patch(mock.patch.object(projects, 'prepare_project', side_effect=AssertionError('preparo repetido')))
        self.open()
        first = self.line()['preparando']
        self.assertEqual((first['nome'], first['etapa'], first['progresso']), ('Prova', 'Verificando pacotes', None))
        self.assertEqual(Path(self.until('pronto')), self.sessions[0].view.package.path)
        self.assertFalse(select.select([self.window], [], [], .2)[0], 'A abertura saiu antes da resposta da janela')
        # A primeira ordem de edição, colada à resposta, não pode se perder na troca de protocolo.
        self.window.sendall(b'{"op":"abrir"}\nundo 0 0\n')
        self.window.shutdown(socket.SHUT_WR)
        self.assertEqual(self.rest(), OPENING + editor.text(''))
        self.assertEqual(self.finish(), 0)
        self.assertEqual(self.sessions[0].asked, ['undo'])

    def test_window_environment_follows_current_project(self):
        manifest = self.folder / 'projeto.json'
        data = json.loads(manifest.read_text(encoding='utf-8'))
        data['clima'] = 'tempo.json'
        manifest.write_text(json.dumps(data), encoding='utf-8')
        catalog = self.folder / 'clima' / 'tempo.json'
        catalog.parent.mkdir(parents=True, exist_ok=True)
        catalog.write_text('{}', encoding='utf-8')
        folder = self.build / 'clima'
        folder.mkdir(parents=True, exist_ok=True)
        filename = 'a' * 64 + '.pan'
        with (folder / filename).open('wb') as blob:
            blob.truncate(climate_assets.PAYLOAD_BYTES)
        index = folder / 'panoramas.json'
        index.write_text(json.dumps({'formato': 1, 'panoramas': {'ceu': {'arquivo': filename}}}),
                         encoding='utf-8')
        second = Path(projects.create('Sem clima', self.root, 'casa')['pasta'])
        with mock.patch.dict(os.environ, BARAGGAN_CLIMATE_MANIFEST='/outro/indice',
                             VIGILIA_TEST_SENTINEL='preservado'):
            with mock.patch.dict(os.environ, UMBRA_PROJECT=str(self.folder)):
                project.refresh()
                self.open()
                self.until('pronto')
                env = self.launch_channel.call_args.kwargs['env']
                self.assertEqual(env['BARAGGAN_CLIMATE_MANIFEST'], str(index.resolve()))
                self.assertEqual(env['VIGILIA_TEST_SENTINEL'], 'preservado')
                self.send('cancelar')
                self.assertEqual(self.rest(), b'')
                self.assertEqual(self.finish(), editor.REOPEN_PROJECTS)
            with mock.patch.dict(os.environ, UMBRA_PROJECT=str(second)):
                self.open()
                self.until('pronto')
                env = self.launch_channel.call_args.kwargs['env']
                self.assertNotIn('BARAGGAN_CLIMATE_MANIFEST', env)
                self.assertEqual(env['VIGILIA_TEST_SENTINEL'], 'preservado')
                self.assertEqual(os.environ['BARAGGAN_CLIMATE_MANIFEST'], '/outro/indice')
                self.send('cancelar')
                self.assertEqual(self.rest(), b'')
                self.assertEqual(self.finish(), editor.REOPEN_PROJECTS)
        self.assertEqual(len(self.sessions), 2)

    def test_cancel_stops_the_running_preparation(self):
        engine = self.root / 'motor'
        (engine / 'scene').mkdir(parents=True)
        (engine / 'scene' / 'pack.py').write_text(SLOW_PACK, encoding='utf-8')
        self.patch(mock.patch.object(projects, 'ENGINE', engine))
        self.stale.return_value = ['casa']
        self.open()
        while (shown := self.line()['preparando'])['etapa'] != 'Calculando a luz':
            pass
        self.assertEqual(shown['progresso'], .25)
        self.send('cancelar')
        self.assertEqual(self.rest(), b'')
        self.assertEqual(self.finish(), editor.REOPEN_PROJECTS)
        self.assertFalse((self.build / '.build-teste').exists())
        self.assertFalse(self.sessions)
        if os.name == 'posix':
            with self.assertRaises(ProcessLookupError):
                os.kill(int((self.build / 'pid').read_text()), 0)

    def test_cancel_stops_the_scene_being_generated(self):
        self.steps, self.job = [None], SimpleNamespace(stage='Calculando a luz', share=.5, done=lambda: False)
        self.open()
        while (shown := self.line()['preparando'])['etapa'] != 'Calculando a luz':
            pass
        self.assertEqual(shown['progresso'], .5)
        self.send('cancelar')
        self.assertEqual(self.rest(), b'')
        self.assertEqual(self.finish(), editor.REOPEN_PROJECTS)
        self.assertTrue(self.sessions[0].closed)

    def test_cancel_wins_over_a_finished_scene(self):
        self.open()
        self.until('pronto')
        self.send('cancelar')
        self.assertEqual(self.rest(), b'')
        self.assertEqual(self.finish(), editor.REOPEN_PROJECTS)

    def test_failure_can_be_tried_again(self):
        self.steps = [editor.guide.Refused('A planta não tem piso.', 'Desenhe um cômodo.'), OPENING]
        start = self.patch(mock.patch.object(editor.district, 'start'))
        self.open(new_path=self.root / 'novo.json')
        self.assertEqual(self.until('falha'),
                         dict(nome='Prova', causa='A planta não tem piso.', correcao='Desenhe um cômodo.'))
        self.assertTrue(self.sessions[0].closed)
        self.send('tentar')
        self.until('pronto')
        self.send('abrir')
        self.window.shutdown(socket.SHUT_WR)
        self.assertEqual(self.rest(), OPENING)
        self.assertEqual(self.finish(), 0)
        start.assert_called_once()  # O bairro novo já existe na segunda tentativa.

    def test_closing_after_a_failed_preparation_reports_the_error(self):
        self.stale.return_value = ['casa']
        error = dict(campo='pacotes', causa='Falta a biblioteca de luz.', correcao='Compile a engine.')
        self.patch(mock.patch.object(projects, 'prepare_project', return_value=dict(erro=error)))
        self.open()
        self.assertEqual(self.until('falha'), dict(nome='Prova', causa=error['causa'], correcao=error['correcao']))
        self.window.close()
        self.assertEqual(self.finish(), 1)
        self.assertIn('Editor: Falta a biblioteca de luz.', self.log.getvalue())

    def test_closing_while_waiting_is_not_an_error(self):
        self.steps, self.job = [None], SimpleNamespace(stage='Na fila', share=0., done=lambda: False)
        self.open()
        self.line()
        self.window.close()
        self.assertEqual(self.finish(), 0)

    def test_window_code_decides_when_it_leaves_while_loading_the_scene(self):
        for status in (0, editor.REOPEN_PROJECTS, 1):
            with self.subTest(status):
                self.open(status)
                self.until('pronto')
                self.send('abrir')
                self.assertTrue(select.select([self.window], [], [], 10)[0])
                self.window.close()  # Com a abertura ainda por ler.
                self.assertEqual(self.finish(), status)


@unittest.skipIf(editor.ipc.WINDOWS, 'O descritor herdado é específico de POSIX')
class ChannelEnvironmentTests(unittest.TestCase):
    def test_child_inherits_or_receives_explicit_environment(self):
        code = ('import json, os, socket, sys; '
                'channel = socket.socket(fileno=int(sys.argv[-1])); '
                'channel.sendall(json.dumps(os.environ["VIGILIA_TEST_SENTINEL"]).encode()); '
                'channel.close()')
        with mock.patch.dict(os.environ, VIGILIA_TEST_SENTINEL='herdado'):
            for options, expected in (({}, 'herdado'),
                                      ({'env': dict(os.environ, VIGILIA_TEST_SENTINEL='privado')}, 'privado')):
                with self.subTest(expected=expected):
                    channel, process = editor.ipc.launch_channel([sys.executable, '-c', code], '--canal', **options)
                    try:
                        with channel:
                            channel.settimeout(5)
                            with channel.makefile('rb') as stream:
                                self.assertEqual(json.load(stream), expected)
                    finally:
                        status = editor.ipc.finish_window(process)
                    self.assertEqual(status, 0)


if __name__ == '__main__':
    unittest.main()
