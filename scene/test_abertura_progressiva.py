"""Abertura progressiva do editor e da campanha nativa em projetos descartáveis."""
from concurrent.futures import ThreadPoolExecutor, wait
from contextlib import contextmanager
import io
import json
import math
import os
from pathlib import Path
import signal
import socket
import struct
import subprocess
import sys
import threading
import time
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest import mock

import startup_bench

SCENE = Path(__file__).resolve().parent
AREA = [-24., -24., -8., -8.]
 
 
def publish_with_gate(progress):
    """Porta somente da prova, dentro do processo real de publicação."""
    import pack
    import project

    phase = os.environ['UMBRA_TEST_PUBLICATION_PHASE']
    started = project.BUILD / f'.prova-{phase}-iniciada'
    release = project.BUILD / f'.prova-{phase}-liberada'
    intercepted = False

    def gated(stage, share):
        nonlocal intercepted
        progress(stage, share)
        if stage != 'Montando casas e ruas' or intercepted:
            return
        intercepted = True
        started.touch()
        deadline = time.monotonic() + 600
        signal = threading.Event()
        while not release.is_file():
            if time.monotonic() >= deadline:
                raise TimeoutError(f'Liberação não chegou: {release}')
            signal.wait(.05)
        if phase == 'falha':
            raise ValueError('falha controlada de publicação')

    pack.build(progress=gated, quiet=True, editor=True)


def read_uint32(stream):
    raw = stream.read(4)
    assert len(raw) == 4, 'Campo uint32 truncado no protocolo'
    return struct.unpack('<I', raw)[0]


def resource_data(stream):
    size = read_uint32(stream)
    raw = stream.read(size)
    assert len(raw) == size, 'JSON de recursos truncado'
    return json.loads(raw)


def height(response, point):
    """Devolve metadados e altura de um vértice da grade entregue à janela."""
    data = resource_data(response)
    grid = data.get('height_grid')
    assert grid is not None, 'A resposta não contém uma grade de colisão completa'
    nx, nz = grid['nx'], grid['nz']
    x, z = ((p - origin) / grid['spacing'] for p, origin in zip(point, grid['origin']))
    assert x.is_integer() and z.is_integer() and 0 <= x <= nx and 0 <= z <= nz, (point, grid)
    i, j = int(x), int(z)

    def sample(stream):
        stream.seek(read_uint32(stream), io.SEEK_CUR)  # Modelos.
        if data.get('regional') is not None:
            stream.seek(read_uint32(stream), io.SEEK_CUR)
        size = read_uint32(stream)
        assert grid['format'] in (1, 3), f"Formato de grade inesperado: {grid['format']}"
        # Ambos começam com todas as alturas float32; o formato 3 anexa índices e pesos.
        bytes_per_vertex = 4 if grid['format'] == 1 else 16
        assert size == (nx + 1) * (nz + 1) * bytes_per_vertex, f'Tamanho inválido da grade: {size}'
        start = stream.tell()
        assert stream.seek(0, io.SEEK_END) >= start + size, 'Bloco da grade de colisão truncado'
        stream.seek(start + (j * (nx + 1) + i) * 4)
        return struct.unpack('<f', stream.read(4))[0]

    if location := data.get('published'):
        with Path(location['path']).open('rb') as stream:
            stream.seek(location['offset'])
            return data, sample(stream)
    return data, sample(response)


def roteiro():
    """Conversa da janela com uma sessão de verdade, no projeto de `UMBRA_PROJECT`."""
    import bake
    import editor
    import pack
    import project
    import studio
    import terrain
    from test_abertura_progressiva import publish_with_gate
 
    editor.publish = publish_with_gate
    published = project.BUILD / 'casa.vig'
    assert pack.lacks_base(pack.stale())
    pack.build(quiet=True, editor=True, scene=False)
    assert pack.stale() == ['casa'], 'só o mundo deve faltar após o preparo inicial'
    assert not published.exists()

    def session():
        directory = TemporaryDirectory(prefix='.sessao-', dir=project.BUILD)
        return directory, editor.Session(Path(directory.name), progressive=not pack.world_current())

    def show(current, command='show', *, point=None):
        view = current.view
        body = dict(studio=studio.contents(view.document.data))
        response = io.BytesIO(current.request(command, view.active, [json.dumps(body).encode() + b'\n']))
        return resource_data(response) if point is None else height(response, point)

    def terrain_request(current, command, action=None):
        rows = [] if action is None else [json.dumps(dict(action=action)).encode() + b'\n']
        active = current.view.active
        receipt = current.request(command, active, rows)
        assert receipt == b'', f'{command}: esperado recibo vazio'
        _, future = current.terrain_work
        assert wait((future,), timeout=120).done, f'{command}: a tarefa de relevo não terminou'
        response = io.BytesIO(current.request('world-poll', active, []))
        state = read_uint32(response)
        assert state == 1, f'{command}: esperado estado completo (1), recebido {state}'
        return response

    def phase(name):
        os.environ['UMBRA_TEST_PUBLICATION_PHASE'] = name
        return (project.BUILD / f'.prova-{name}-iniciada',
                project.BUILD / f'.prova-{name}-liberada')
 
    def await_signal(path):
        deadline = time.monotonic() + 600
        signal = threading.Event()
        while not path.is_file():
            if time.monotonic() >= deadline:
                raise TimeoutError(f'Preparo não alcançou a porta: {path}')
            signal.wait(.05)
 
    place = editor.starting_place()
    started, release = phase('cancelamento')
    directory, first = session()
    with directory, first:
        assert first.enter(place, wait=True) is not None
        assert first.view.package.partial, 'sem base pronta, a primeira vista é a prévia'
        with first.view.package.path.open('rb') as stream:
            header = bake.HEADER.unpack(stream.read(bake.HEADER.size))
        assert 7 <= header[30] < header[4], 'o leitor VG10 exige camadas residentes e em streaming'
        assert first.final is not None, 'a cena completa é pedida em segundo plano'
        await_signal(started)
        assert not release.exists()
    assert not published.exists(), 'fechar durante o preparo não publica nada'
    assert not (project.BUILD / 'publicacao.json').exists()
    assert not list(project.BUILD.glob('.build-*'))
 
    started, release = phase('falha')
    directory, current = session()
    with directory, current:
        assert current.enter(place, wait=True) is not None
        await_signal(started)
        release.touch()
        assert current.final.finished.wait(600) and current.final.error
        try:
            show(current)
        except Exception as error:
            assert 'falha controlada de publicação' in str(error), str(error)
        else:
            raise AssertionError('A falha do preparo deve ser relatada por show')
        data = show(current)
        assert data['partial'] and data['base'] == 'falhou' and data['height_grid']['nx'] < 256
        assert not published.exists()
 
        started, release = phase('revisao')
        assert current.enter(place, wait=True) is not None
        await_signal(started)
        point, vertex = (4, -24), (132, 104)
        data, level = show(current, point=point)
        assert data['partial'] and data['base'] == 'preparando' and not data['pending'], data.get('base')
        assert data['height_grid']['nx'] < 256 and data['height_grid']['nz'] < 256
        assert level == 0, f'Grade parcial antes do gesto: esperado 0 m, obtido {level} m'

        source, history = current.view.document.path, current.view.document.history

        def disk():
            return tuple(path.read_bytes() if path.is_file() else None for path in (source, history))

        def vertex_height(world):
            return terrain.compose(world, bounds=(*vertex, *vertex))[0, 0]

        def saved_height():
            return vertex_height(json.loads(source.read_bytes())['world'])

        before = disk()
        stroke = dict(op='stroke', layer='escultura', gesture=dict(
            tool='raise', path=[list(point)], radius=2, amount=.5, strength=1, softness=.5))
        preview, level = height(terrain_request(current, 'world-preview', stroke), point)
        assert preview['partial'] and level == .5, f'Prévia parcial do gesto: esperado 0,5 m, obtido {level} m'
        for key in ('origin', 'spacing', 'nx', 'nz'):
            assert preview['height_grid'][key] == data['height_grid'][key], f'Prévia mudou o recorte: {key}'
        assert disk() == before, 'A prévia não deve gravar a fonte nem o histórico'

        cancelled, level = height(terrain_request(current, 'world-cancel'), point)
        assert cancelled['partial'] and level == 0, f'Cancelamento: esperado 0 m, obtido {level} m'
        assert disk() == before, 'O cancelamento não deve gravar a fonte nem o histórico'

        package = current.view.package
        outside = dict(stroke, gesture=dict(stroke['gesture'], path=[[112, 112]]))
        try:
            terrain_request(current, 'world-preview', outside)
        except ValueError as error:
            assert 'região ainda não preparada' in str(error), str(error)
        else:
            raise AssertionError('O gesto fora da região preparada deve ser recusado')
        assert current.view.package is package, 'A recusa não deve trocar o pacote da vista'
        assert disk() == before, 'A recusa não deve gravar a fonte nem o histórico'

        preview, level = height(terrain_request(current, 'world-preview', stroke), point)
        assert preview['partial'] and level == .5, f'Após a recusa: esperado 0,5 m, obtido {level} m'
        snapshot = terrain_request(current, 'world-apply')
        active, undos, redos, houses = (read_uint32(snapshot) for _ in range(4))
        assert (active, undos, redos) == (houses, 1, 0), (active, undos, redos, houses)
        for _ in range(houses):
            snapshot.seek(read_uint32(snapshot), io.SEEK_CUR)
        applied, level = height(snapshot, point)
        assert applied['partial'] and level == .5, f'Gravação na prévia: esperado 0,5 m, obtido {level} m'
        saved = disk()
        assert saved[0] != before[0] and saved[1] is not None and saved[1] != before[1], \
            'Aplicar deve gravar a fonte e o histórico'
        assert vertex_height(json.loads(saved[0])['world']) == .5, 'A altura gravada na fonte deve ser 0,5 m'
        assert not release.exists() and not published.exists(), 'O gesto deve ser salvo antes da publicação'

        # Edita e grava sobre a prévia.
        view = current.view
        body = studio.contents(view.document.data)
        body = dict(body, spatial=dict(regions=dict(prova=AREA)))
        current.request('apply', view.active, [json.dumps(dict(studio=body)).encode() + b'\n'])
        view = current.view
        assert studio.contents(view.document.data)['spatial']['regions']['prova'] == AREA
        assert view.document.own(current.author)['undo'] == 2
 
        release.touch()
        assert view.base.finished.wait(600) and not view.base.error, view.base.error
        assert pack.world_current(), 'a publicação deve conter a revisão mais recente'
        data, level = show(current, point=point)
        view = current.view
        assert 'partial' not in data and 'base' not in data and not view.package.partial
        assert data['height_grid']['nx'] == data['height_grid']['nz'] == 256
        assert level == .5, f'Grade publicada: esperado 0,5 m, obtido {level} m'
        assert data['studio']['spatial']['regions']['prova'] == AREA, 'a base velha não desfaz a edição'
        assert view.document.own(current.author)['undo'] == 2, 'o histórico atravessa a troca'
        current.request('undo', view.active, [])
        data = show(current)
        assert 'spatial' not in data['studio'] or not data['studio']['spatial'].get('regions')
        assert saved_height() == .5, 'Desfazer a região deve preservar a escultura'

        # As respostas de histórico podem carregar só o delta regional, sem grade integral.
        current.request('undo', view.active, [])
        level = saved_height()
        assert level == 0, f'Desfazer a escultura: esperado 0 m na fonte, obtido {level} m'
        assert view.document.own(current.author) == {'undo': 0, 'redo': 2}
        current.request('redo', view.active, [])
        level = saved_height()
        assert level == .5, f'Refazer a escultura: esperado 0,5 m na fonte, obtido {level} m'
        current.request('redo', view.active, [])
        assert saved_height() == .5, 'Refazer a região deve preservar a escultura'
        assert studio.contents(view.document.data)['spatial']['regions']['prova'] == AREA
        assert view.document.own(current.author) == {'undo': 2, 'redo': 0}
    assert published.is_file() and published.stat().st_size

    # Reabre sem prévia, com as duas edições refeitas.
    directory, reopened = session()
    with directory, reopened:
        assert reopened.enter(place, wait=True) is not None
        assert not reopened.view.package.partial, 'base pronta não volta a passar pela prévia'
        document = reopened.view.document
        level = vertex_height(document.world)
        assert level == .5, f'Reabertura: esperado 0,5 m, obtido {level} m'
        assert studio.contents(document.data)['spatial']['regions']['prova'] == AREA


class PreviewTests(unittest.TestCase):
    def test_region_frames_every_lot(self):
        import editor
        outdoors = SimpleNamespace(lots={'A': (-10., -4., 2., 8.)}, scenery={'B': (20., 0., 30., 6.)}, streets=[])
        x, z, radius = editor.visible_region(SimpleNamespace(outdoors=outdoors))
        for px, pz in ((-10., -4.), (30., 8.), (-10., 8.), (30., -4.)):
            self.assertLess(((px-x)**2 + (pz-z)**2)**.5, radius)

    def test_scattered_lots_keep_the_region_small_and_on_a_building(self):
        import editor
        lots = {'A': (0., 0., 10., 10.), 'B': (900., 0., 910., 10.), 'C': (2000., 0., 2010., 10.)}
        outdoors = SimpleNamespace(lots=lots, scenery={}, streets=[])
        self.assertEqual(editor.visible_region(SimpleNamespace(outdoors=outdoors)),
                         [905., 5., editor.PREVIEW_RADIUS])

    def test_preview_never_reaches_the_pantry_and_ready_base_skips_it(self):
        import editor
        with TemporaryDirectory() as directory:
            packages = editor.Packages(Path(directory), publication=False)
            self.addCleanup(packages.oven.close)
            packages.pantry = mock.Mock()
            packages.pantry.find.return_value = None
            job = SimpleNamespace(key=(editor.PREVIEW, 'k'), arguments=(None, {}, [0, 0, 1]), owners={'abertura'})

            def produce(_, make, arguments):
                self.assertIs(make, editor.generate_preview)
                arguments[-1].write_bytes(b'x')
                arguments[-1].with_suffix('.edit.json').write_text('{}')
            with mock.patch.object(editor.oven, 'apart', side_effect=produce), \
                    mock.patch.object(packages, '_reopen', return_value=None):
                self.assertTrue(packages._make(job).partial)
            packages.pantry.store.assert_not_called()

            stored = object()
            packages.pantry.find.return_value = Path(directory) / 'guardado.vig'
            with mock.patch.object(editor.oven, 'apart') as apart, \
                    mock.patch.object(packages, 'adopt', return_value=stored):
                self.assertIs(packages._make(job), stored)
            apart.assert_not_called()

    def test_failed_base_is_asked_again_and_blocks_terrain(self):
        import editor
        failed = SimpleNamespace(done=lambda: True, error=ValueError('sem memória'))
        session = SimpleNamespace(progressive=True, final=failed, background=mock.Mock(),
                                  unconcluded=lambda: True)
        editor.Session.conclude(session)
        self.assertIs(session.final, session.background.order.return_value)

        view = SimpleNamespace(root=None, package=SimpleNamespace(partial=True), base=None)
        with self.assertRaisesRegex(ValueError, 'Reabrir do disco'):
            editor.View._await_base(view)


class ProtocolTests(unittest.TestCase):
    def test_edits_before_the_complete_scene_and_reopens_from_it(self):
        with TemporaryDirectory(prefix='.prova-abertura-') as directory:
            folder = Path(directory) / 'projeto'
            startup_bench.world_project(folder, extent=256, separation=40)
            environment = dict(os.environ, UMBRA_PROJECT=str(folder),
                               UMBRA_CACHE=str(Path(directory) / 'cache'),
                               UMBRA_CONFIG_DIR=str(Path(directory) / 'config'),
                               XDG_CACHE_HOME=str(Path(directory) / 'xdg-cache'),
                               XDG_CONFIG_HOME=str(Path(directory) / 'xdg-config'))
            done = subprocess.run([sys.executable, __file__, '--roteiro'], cwd=SCENE, env=environment,
                                  capture_output=True, text=True, timeout=900)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)


def campaign_native_script():
    import editor
    import ipc
    import live
    import occurrence
    import progressive_play
    import project
    from test_abertura_progressiva import publish_with_gate

    directory = project.ROOT.parent
    published = project.BUILD / 'casa.vig'
    started = project.BUILD / '.prova-campanha-iniciada'
    release = project.BUILD / '.prova-campanha-liberada'
    saves = project.BUILD / 'campanha-teste'
    start = (-40, -40, 90)
    target = (-36, -40)
    evidence = {}
    if os.environ.get('UMBRA_TEST_PUBLICATION_PHASE') != 'campanha' or directory.parent != Path('/tmp'):
        raise RuntimeError('O roteiro exige um projeto descartável de campanha.')
    contract = 'clareira'
    occurrence.create(contract, district=project.WORLD, casa='A', titulo='Clareira', contratante='Ana',
                      cliente='João', endereco='Estrada', pedido='Verificar a marca', valor=100,
                      olho=[start[0], 1.62, start[1]], frente=[1, 0, 0], area=[-48, -48, -30, -32],
                      vestigios=['marca|Marca|Rastro recente|-35,1,-40'])

    def request(address, command, **values):
        reply = live.request(command, address=address, **values)
        assert reply['ok'], f'{command} {values}: {reply}'
        return reply

    def launch(command, address, log, *, env=None, extra=(), fds=()):
        with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as listener, log.open('wb') as output:
            listener.bind(os.fspath(address))
            listener.listen(8)
            listener.setblocking(False)
            fd = listener.fileno()
            return subprocess.Popen([*command, *extra, '--live-fd', str(fd),
                                     '--headless', '--size', '320x320', '--no-hud'],
                                    pass_fds=(fd, *fds), stdout=output, stderr=subprocess.STDOUT, env=env)

    def log_tail(log):
        return log.read_text(encoding='utf-8', errors='replace')[-6000:]

    @contextmanager
    def session(process, address, log):
        try:
            yield
            request(address, 'stop')
            code = process.wait(timeout=15)
            assert code == 0, f'O motor {process.pid} saiu com código {code}'
        except Exception:
            print(log_tail(log), file=sys.stderr)
            raise
        finally:
            if process.poll() is None:
                ipc.finish_window(process, timeout=0)

    def await_checkpoint(process, label, timeout, check):
        deadline = time.monotonic() + timeout
        pause = threading.Event()
        while (remaining := deadline - time.monotonic()) > 0:
            code = process.poll()
            assert code is None, f'{label}: motor {process.pid} já encerrou ({code})'
            if value := check():
                return value
            pause.wait(min(.1, remaining))
        raise TimeoutError(f'Tempo esgotado aguardando {label} no motor {process.pid}')

    def player_position(state):
        position = state['player']['position']
        assert state['on_ground'] and abs(position[1]) < .15, f'Sem apoio no terreno plano: {position}'
        return position

    def walk(address, before, destination):
        request(address, 'act', verb='walk', to=destination, timeout=6, wait=6)
        after = request(address, 'state')['state']
        position = player_position(after)
        origin = player_position(before)
        assert (math.dist(position[::2], origin[::2]) > 1 and math.dist(position[::2], destination) < .6), (
            f'Caminhada: de {origin} para {destination}, obtido {position}')
        return after

    def exercise(process, address, log):
        with session(process, address, log):
            await_checkpoint(process, 'porta da publicação', 120, started.is_file)
            evidence.update(pid=process.pid, publication_gate_s=time.monotonic() - began)
            assert not published.exists(), 'O canônico apareceu antes da caminhada'
            assert not list(saves.glob('jornada-*.json')), 'Já havia um save na partida isolada'
            paused = request(address, 'pause')
            assert paused['paused'] and paused['tick'] > 0 and paused['pid'] == process.pid, paused

            before = request(address, 'state')['state']
            origin = player_position(before)
            assert math.dist(origin[::2], start[:2]) < .6, f'Início: esperado {start[:2]}, obtido {origin}'
            after = walk(address, before, target)
            evidence.update(action_s=time.monotonic() - began, initial_position=origin,
                            partial_position=player_position(after))
            assert not published.exists(), 'O canônico apareceu durante a caminhada'

            # A troca de contexto precisa abrir a estrutura do recorte, não a do mapa em preparo.
            def offered():
                book = request(address, 'journey')['journey']
                return any(row['id'] == contract and 'accept' in row['actions'] for row in book['contracts'])

            request(address, 'resume')
            await_checkpoint(process, 'oferta na clareira', 30, offered)
            request(address, 'pause')
            for action, running in (('accept', ''), ('start', contract), ('suspend', '')):
                book = request(address, 'journey', action=action, id=contract)['journey']
                assert book['running'] == running, (action, book)
                assert not published.exists(), 'O contrato deve funcionar antes da publicação'

            refused = request(address, 'act', verb='key', key='F5')
            assert refused['message'] == 'Aguarde a conclusão do mapa para salvar.', refused
            assert not list(saves.glob('jornada-*.json')), 'F5 gravou antes da promoção'
            before_swap = request(address, 'state')
            foot = player_position(before_swap['state'])
            clock = request(address, 'journey')['journey']['time']
            assert not published.exists() and not release.exists(), 'A publicação passou antes da liberação'
            released = time.monotonic()
            release.touch()

            def promoted():
                if '[carga] promovido' in log_tail(log):
                    return time.monotonic()
                if published.is_file():
                    message = request(address, 'state', section='message')['state']['message']
                    assert not message.endswith(' para tentar novamente.'), f'Promoção recusada: {message}'
                return None

            promoted_at = await_checkpoint(process, 'promoção', 300, promoted)
            status = request(address, 'status')
            assert status['pid'] == process.pid and status['paused'] and status['tick'] == before_swap['tick'], status
            full = request(address, 'state')['state']
            full_position = player_position(full)
            assert math.dist(full_position, foot) < .1, f'Promoção: esperado {foot}, obtido {full_position}'
            current = request(address, 'journey')['journey']
            assert math.isclose(current['time'], clock, rel_tol=0, abs_tol=.01), (
                f'Relógio em pausa: antes {clock}, depois {current["time"]}')
            assert published.is_file(), 'Promoção sem pacote canônico'
            assert not list(saves.glob('jornada-*.json')), 'Promover não deveria gravar uma jornada'

            saved = request(address, 'act', verb='key', key='F5')
            paths = list(saves.glob('jornada-*.json'))
            assert len(paths) == 1 and paths[0] == Path(current['file']), (saved, paths, current['file'])
            document = json.loads(paths[0].read_text(encoding='utf-8'))
            assert document['formato'] == 'campanha', paths[0]
            assert document['contratos'][contract]['estado'] == 'suspended', document['contratos']
            exploration = document['livre']['exploracao']
            x, z = exploration['posicao_xz']
            saved_position = [x, exploration['piso'], z]
            assert math.dist(saved_position, full_position) < .1, (
                f'Save: esperado {full_position}, obtido {saved_position}')
            with open(f'/proc/{process.pid}/status', encoding='utf-8') as proc_status:
                rss = next(line for line in proc_status if line.startswith('VmHWM:'))
            evidence.update(published_s=promoted_at - began, release_to_promotion_s=promoted_at - released,
                            pre_promotion_position=foot, full_position=full_position, saved_position=saved_position,
                            paused_world_seconds=[clock, current['time']], motor_peak_rss_kib=int(rss.split()[1]),
                            inventory_observed=False)
            return paths[0]

    with ThreadPoolExecutor(max_workers=1) as workers:
        result = None
        address, log = directory / 'live', directory / 'campanha.log'

        def launch_progressive(command, option, *, env=None):
            nonlocal result
            parent, child = socket.socketpair()
            try:
                with child:
                    fd = child.fileno()
                    process = launch(command, address, log, env=env, extra=(option, str(fd)), fds=(fd,))
            except BaseException:
                parent.close()
                raise
            result = workers.submit(exercise, process, address, log)
            return parent, process

        with mock.patch.object(progressive_play, 'publish', publish_with_gate), \
                mock.patch.object(progressive_play.ipc, 'launch_channel', launch_progressive):
            began = time.monotonic()
            code = editor.play_campaign(start=start)
        assert result is not None, 'A campanha não abriu o canal progressivo'
        save = result.result()
        assert code == 0, f'Controlador da campanha saiu com código {code}'
    evidence['motor_log'] = log_tail(log).splitlines()[-30:]

    address, log = directory / 'resume', directory / 'reabertura.log'
    process = launch(editor.campaign_command(resume=True), address, log)
    with session(process, address, log):
        paused = request(address, 'pause')
        assert paused['paused'] and paused['pid'] == process.pid and process.pid != evidence['pid'], paused
        journey = request(address, 'journey')['journey']
        assert Path(journey['file']) == save, journey
        reopened = request(address, 'state')['state']
        position = player_position(reopened)
        assert math.dist(position, evidence['saved_position']) < .1, (
            f'Reabertura: esperado {evidence["saved_position"]}, obtido {position}')
        next_state = walk(address, reopened, (-34, -40))
        evidence.update(reopened_pid=process.pid, reopened_position=position,
                        reopened_walk_position=player_position(next_state))
    print(json.dumps(evidence, ensure_ascii=False), flush=True)


@unittest.skipUnless(sys.platform.startswith('linux'), 'O teste herda descritores Linux')
class CampaignNativeTests(unittest.TestCase):
    def test_joga_no_recorte_e_promove_sem_reiniciar(self):
        from host import ENGINE_EXE

        executable = SCENE.parent / 'build' / ENGINE_EXE
        if not executable.is_file() or not os.access(executable, os.X_OK):
            self.skipTest(f'Motor nativo indisponível: {executable}')
        with TemporaryDirectory(prefix='vg-', dir='/tmp') as temporary:
            directory = Path(temporary)
            project = directory / 'projeto'
            startup_bench.world_project(project, extent=256, separation=40)
            runtime = directory / 'runtime'
            runtime.mkdir(mode=0o700)
            environment = dict(os.environ, UMBRA_PROJECT=str(project), UMBRA_CACHE=str(directory / 'cache'),
                               UMBRA_CONFIG_DIR=str(directory / 'config'), XDG_CACHE_HOME=str(directory / 'xdg-cache'),
                               XDG_CONFIG_HOME=str(directory / 'xdg-config'), XDG_DATA_HOME=str(directory / 'xdg-data'),
                               XDG_STATE_HOME=str(directory / 'xdg-state'), XDG_RUNTIME_DIR=str(runtime),
                               BARAGGAN_BAKE_CPU='1', UMBRA_TEST_PUBLICATION_PHASE='campanha')
            for name in ('VIGILIA_QUADROS', 'VIGILIA_TEST_RESTORE'):
                environment.pop(name, None)
            with subprocess.Popen([sys.executable, __file__, '--roteiro-campanha'], cwd=SCENE,
                                  env=environment, start_new_session=True, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True) as child:
                try:
                    stdout, stderr = child.communicate(timeout=900)
                except subprocess.TimeoutExpired:
                    try:
                        os.killpg(child.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                    stdout, stderr = child.communicate(timeout=5)
                    logs = '\n'.join(path.read_text(encoding='utf-8', errors='replace')[-6000:]
                                     for path in directory.glob('*.log'))
                    self.fail(f'Tempo esgotado no roteiro de campanha:\n{stdout}{stderr}{logs}')
                self.assertEqual(child.returncode, 0, stdout + stderr)
            print(json.dumps(json.loads(stdout.strip().splitlines()[-1]), ensure_ascii=False), flush=True)


if __name__ == '__main__':
    if sys.argv[1:] == ['--roteiro']:
        roteiro()
    elif sys.argv[1:] == ['--roteiro-campanha']:
        campaign_native_script()
    else:
        unittest.main()
