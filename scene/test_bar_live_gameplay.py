"""Provas BAR/legado com projeto, dados e canal live isolados."""
from contextlib import contextmanager
import errno
import json
import math
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import time
import unittest
from unittest.mock import patch

import live
import project
from test_bar_regions import WorldFixture, evidence, fingerprint, read_json
import vehicle


def legacy_live(fixture, *args, ok=True):
    result = fixture.run(*fixture.engine, 'live', *args, '--json')
    if ok:
        return fixture.response(result)
    fixture.test.assertEqual(result.returncode, 1, fixture.diagnostic(result))
    fixture.test.assertFalse(result.stdout.strip(), fixture.diagnostic(result))
    payload = json.loads(result.stderr)
    fixture.test.assertIs(payload['ok'], False, payload)
    return payload


@contextmanager
def paused_live(fixture, proof, *options):
    fixture.env.pop('VIGILIA_QUADROS', None)
    complete = False
    try:
        fixture.bar('live', 'connect', '--headless', '--size', '640x360', '--data', str(fixture.data),
                    *options, engine=True, timeout=120)
        paused = fixture.bar('live', 'pause')
        fixture.test.assertIs(paused['paused'], True, paused)
        yield paused
        complete = True
    finally:
        try:
            # A combinação de projeto e runtime é exclusiva, mesmo se connect falhar.
            result = fixture.run(*fixture.engine, 'live', 'stop', '--json', timeout=15)
            if complete:
                fixture.response(result)
            elif result.returncode:
                evidence(f'{proof}-teardown', diagnostic=fixture.diagnostic(result))
        except subprocess.TimeoutExpired as error:
            if complete:
                raise
            evidence(f'{proof}-teardown', error=str(error))
        finally:
            if log := fixture.live_log():
                evidence(f'{proof}-log', tail=log)


def vehicle_at_fixture_door(fixture):
    import studio

    with patch.dict(os.environ):
        os.environ.pop('UMBRA_PROJECT', None)
        definition = project.VEHICLE
        relative = definition.relative_to(project.ROOT)
        truck = vehicle.load()
        model = project.MODELS / truck.resource
        for source in (definition, model):
            destination = fixture.project / source.relative_to(project.ROOT)
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, destination)

    manifest = fixture.project / 'projeto.json'
    manifest.write_text(json.dumps(dict(read_json(manifest), veiculo=relative.as_posix())), encoding='utf-8')
    world = read_json(fixture.world)
    house = next(row for row in world['buildings'] if row['id'] == 'A')
    profile = vehicle.profile(truck, house['position'])
    x, y, z = profile['origin']
    seat_x, _, seat_z = profile['seat']
    # Mesma orientação da vaga (+X), ao lado da cabine, no terreno aberto à frente da casa.
    side = math.copysign(1, seat_z)
    spawn = [x + seat_x, z + profile['center'][1] + side * (profile['half'][1] + .35)]
    world['world']['spawn'] = spawn
    # Com casa primária, o pacote de jogo usa o começo da casa, não a câmera livre do mundo.
    hx, hy, hz = house['position']
    world['studio'] = studio.contents(world)
    world['studio'].setdefault('start', {})[house['id']] = dict(
        position=[spawn[0] - hx, y - hy, spawn[1] - hz], yaw=90)
    fixture.world.write_text(json.dumps(world), encoding='utf-8')
    return spawn


def driving_state(reply):
    state = reply['state']
    return dict(tick=reply['tick'], paused=reply['paused'], player=state['player'], vehicle=state['vehicle'])


def drive_sample(vehicle_state):
    return {field: vehicle_state[field] for field in ('position', 'speed', 'steering', 'handbrake')}


class BarLiveOfflineTests(unittest.TestCase):
    def test_offline_and_argument_refusal(self):
        fixture = WorldFixture(self)

        def disk():
            return {path.relative_to(fixture.root): fingerprint(path) if path.is_file() else None
                    for path in fixture.root.rglob('*')}

        before = disk()
        valid = ('drive', '--seconds', '1', '--throttle', '.5')
        invalid = ('drive', '--seconds', '1', '--steer', '1.01')
        for args, message in ((valid, 'Sem janela de desenvolvimento'), (invalid, '--steer')):
            for engine in (False, True):
                with self.subTest(args=args, engine=engine):
                    refused = fixture.bar('live', *args, engine=engine, ok=False)
                    self.assertIn(message, refused['error'])
                    self.assertEqual(disk(), before)
            refused = legacy_live(fixture, *args, ok=False)
            self.assertIn(message, refused['error'])
            self.assertEqual(disk(), before)


@unittest.skipUnless(os.environ.get('BAR_TEST_LIVE') == '1', 'BAR_TEST_LIVE=1 exige engine nativa e Vulkan disponíveis')
class BarDrivingLiveTests(unittest.TestCase):
    def pulse(self, fixture, seconds, *, throttle=0, brake=0, steer=0, handbrake=False, engine=False):
        controls = ('--throttle', str(throttle), '--brake', str(brake), '--steer', str(steer))
        reply = fixture.bar('live', 'drive', '--seconds', str(seconds), *controls,
                            *(['--handbrake'] if handbrake else []), engine=engine)
        self.assertEqual(reply['action'], 'drive', reply)
        self.assertIs(reply['released'], True, reply)
        self.assertGreater(reply['ticks'], 0, reply)
        self.assertEqual(reply['controls'], dict(throttle=throttle, brake=brake, steer=steer, handbrake=handbrake))
        after = driving_state(fixture.bar('live', 'state', engine=not engine))
        self.assertEqual((after['tick'], after['paused']), (reply['tick'], True), after)
        self.assertEqual(reply['vehicle'], drive_sample(after['vehicle']), (reply, after))
        return reply

    def disable_graphics(self, fixture):
        for setting in ('shadows', 'ao', 'reflections', 'rays', 'indirect', 'temporal',
                        'atmosphere', 'autoExposure', 'depthOfField'):
            reply = fixture.bar('live', 'graphics', setting, 'off')
            self.assertIs(reply['graphics'][setting], False, (setting, reply))

    def test_drive_and_recover_after_refusal(self):
        fixture = WorldFixture(self)
        spawn = vehicle_at_fixture_door(fixture)
        fixture.build()
        with paused_live(fixture, 'bar-drive', '--weather', 'dry'):
            self.disable_graphics(fixture)
            on_foot = driving_state(fixture.bar('live', 'state'))
            position = on_foot['player']['position']
            self.assertLess(math.dist([position[0], position[2]], spawn), .4, on_foot)
            self.assertIs(on_foot['player']['seated'], False, on_foot)
            self.assertIsNone(on_foot['vehicle']['seat'], on_foot)
            denied = fixture.bar('live', 'drive', '--seconds', '1', '--throttle', '1', ok=False)
            self.assertEqual(denied['error']['field'], 'vehicle', denied)
            self.assertEqual(driving_state(fixture.bar('live', 'state', engine=True)), on_foot)

            fixture.bar('live', 'act', 'press', 'cab', engine=True)
            boarded = driving_state(fixture.bar('live', 'state'))
            self.assertEqual(boarded['vehicle']['seat'], 'driver', boarded)
            self.assertIs(boarded['vehicle']['engine'], False, boarded)
            fixture.bar('live', 'act', 'press', 'ignition')
            ready = driving_state(fixture.bar('live', 'state', engine=True))
            self.assertEqual(ready['vehicle']['seat'], 'driver', ready)
            self.assertIs(ready['vehicle']['engine'], True, ready)

            running = self.pulse(fixture, 1.5, throttle=1, steer=.5)
            active, released = running['active'], running['vehicle']
            self.assertGreater(active['speed'], .5, running)
            self.assertGreater(math.dist(ready['vehicle']['position'], active['position']), .1, running)
            self.assertGreater(active['steering'], 0, running)
            self.assertLess(abs(released['steering']), abs(active['steering']), running)
            self.assertIs(active['handbrake'], False, running)
            self.assertIs(released['handbrake'], False, running)

            braking = self.pulse(fixture, .6, throttle=.5, brake=1, steer=-.5, handbrake=True, engine=True)
            active, released = braking['active'], braking['vehicle']
            self.assertLess(abs(active['speed']), abs(running['vehicle']['speed']), (running, braking))
            self.assertLess(active['steering'], 0, braking)
            self.assertLess(abs(released['steering']), abs(active['steering']), braking)
            self.assertIs(active['handbrake'], True, braking)
            self.assertIs(released['handbrake'], False, braking)

            before = driving_state(fixture.bar('live', 'state', engine=True))
            self.assertEqual(driving_state(legacy_live(fixture, 'state')), before)
            denied = fixture.bar('live', 'drive', '--seconds', '1', '--throttle', '1.01', engine=True, ok=False)
            self.assertIn('--throttle', denied['error'])
            self.assertEqual(driving_state(fixture.bar('live', 'state')), before)
            recovered = self.pulse(fixture, 1, throttle=.75)
            self.assertGreater(recovered['tick'], before['tick'], recovered)
            self.assertGreater(recovered['active']['speed'], abs(before['vehicle']['speed']), (before, recovered))
            evidence('bar-drive', refused_on_foot_tick=on_foot['tick'], ready_tick=ready['tick'],
                     running=running, braking=braking, refusal_tick=before['tick'], recovered=recovered)

        with self.subTest(step='abandono do canal privado'):
            self.check_abandonment(fixture)

    def check_abandonment(self, fixture):
        if sys.platform != 'linux' or not hasattr(socket, 'AF_UNIX') or not hasattr(socket, 'SOCK_SEQPACKET') or live.ipc.WINDOWS:
            self.skipTest('Abandono direto exige Linux com AF_UNIX/SOCK_SEQPACKET')
        from array import array
        import fcntl
        import termios

        with patch.dict(os.environ, fixture.env | dict(UMBRA_PROJECT=str(fixture.project)), clear=True):
            live.runtime()
            address = live._address()
        self.assertEqual(Path(address).parent.parent, Path(fixture.env['XDG_RUNTIME_DIR']))

        @contextmanager
        def branch(name):
            log = fixture.root / f'{name}.log'
            data = fixture.root / name
            with patch.object(fixture, 'log', log):
                process = None
                try:
                    with patch.dict(os.environ, fixture.env | dict(UMBRA_PROJECT=str(fixture.project)), clear=True):
                        os.environ.pop('VIGILIA_QUADROS', None)
                        process, paused = live.launch(address, log, weather='dry', headless=True, data=data,
                                                      size='640x360', first='pause')
                    self.assertIs(paused['paused'], True, paused)
                    self.disable_graphics(fixture)
                    yield
                    fixture.bar('live', 'stop')
                    self.assertEqual(process.wait(timeout=10), 0)
                finally:
                    if process is not None and process.poll() is None:
                        live.close(process)
                    if tail := fixture.live_log():
                        evidence('bar-drive-abandon-log', branch=name, tail=tail)

        def rolling():
            state = driving_state(fixture.bar('live', 'state'))
            self.assertIs(state['player']['seated'], False, state)
            self.assertIsNone(state['vehicle']['seat'], state)
            self.assertIs(state['vehicle']['engine'], False, state)
            fixture.bar('live', 'act', 'press', 'cab')
            fixture.bar('live', 'act', 'press', 'ignition')
            self.pulse(fixture, 1, throttle=.75)
            state = driving_state(fixture.bar('live', 'state'))
            self.assertEqual(state['vehicle']['seat'], 'driver', state)
            self.assertIs(state['vehicle']['engine'], True, state)
            self.assertGreater(state['vehicle']['speed'], .5, state)
            self.assertIs(state['vehicle']['handbrake'], False, state)
            self.assertAlmostEqual(state['vehicle']['steering'], 0, places=3, msg=state)
            return state

        def coast(start_tick):
            for _ in range(45):
                live.request('step', address=address)
            state = driving_state(fixture.bar('live', 'state'))
            self.assertIs(state['paused'], True, state)
            self.assertEqual(state['tick'], start_tick + 45, state)
            self.assertIs(state['vehicle']['handbrake'], False, state)
            self.assertAlmostEqual(state['vehicle']['steering'], 0, places=3, msg=state)
            return state

        with branch('abandon'):
            initial = rolling()
            before = fixture.bar('live', 'status')
            self.assertEqual(before['tick'], initial['tick'], (before, initial))
            try:
                peer = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
            except OSError as error:
                if error.errno in (errno.EAFNOSUPPORT, errno.EPROTONOSUPPORT, errno.ESOCKTNOSUPPORT):
                    self.skipTest(f'Abandono direto indisponível: {error}')
                raise
            with peer:
                peer.settimeout(2)
                peer.connect(address)
                peer.sendall(json.dumps(dict(command='drive', seconds=30, throttle=1, brake=0,
                                            steer=-1, handbrake=True)).encode('utf-8'))
                pending = array('i', [0])
                deadline = time.monotonic() + 5
                # A fila do kernel esvazia quando o servidor recebe o pacote, sem espera fixa.
                while True:
                    fcntl.ioctl(peer, termios.TIOCOUTQ, pending, True)
                    if pending[0] == 0:
                        break
                    self.assertLess(time.monotonic(), deadline, 'Comando não consumido pelo servidor')
                    time.sleep(.001)

            deadline = time.monotonic() + 10
            previous = None
            while True:
                status = fixture.bar('live', 'status', engine=True, timeout=5)
                self.assertIs(status['paused'], True, status)
                self.assertEqual(status['pid'], before['pid'], status)
                if status['tick'] == previous:
                    break
                self.assertLess(time.monotonic(), deadline, (before, status, fixture.live_log()))
                previous = status['tick']
                time.sleep(.05)
            delta = status['tick'] - before['tick']
            self.assertGreater(delta, 0, (before['tick'], status['tick']))
            self.assertLess(delta, 1800, (before['tick'], status['tick']))

            cancelled = driving_state(fixture.bar('live', 'state'))
            self.assertEqual(cancelled['tick'], status['tick'], cancelled)
            self.assertLess(cancelled['vehicle']['steering'], 0, cancelled)
            self.assertIs(cancelled['vehicle']['handbrake'], True, cancelled)
            # Avança sem recobrir entradas presas com outro drive; velocidade pode persistir por inércia.
            stepped = fixture.bar('live', 'step', engine=True)
            after_step = driving_state(fixture.bar('live', 'state'))
            self.assertEqual(after_step['tick'], cancelled['tick'] + 1, after_step)
            self.assertEqual(after_step['tick'], stepped['tick'], after_step)
            self.assertIs(after_step['vehicle']['handbrake'], False, after_step)
            self.assertLessEqual(abs(after_step['vehicle']['steering']), abs(cancelled['vehicle']['steering']),
                                 (cancelled, after_step))
            abandoned_coast = coast(after_step['tick'])
            recovered = self.pulse(fixture, .75, throttle=.75)
            self.assertGreater(recovered['active']['speed'], abs(abandoned_coast['vehicle']['speed']),
                               (abandoned_coast, recovered))

        def release():
            start = rolling()
            self.assertEqual(start['vehicle'], initial['vehicle'], (start, initial))
            completed = self.pulse(fixture, (delta - .25) / 60, throttle=1, steer=-1,
                                   handbrake=True, engine=True)
            self.assertEqual(completed['ticks'], delta, completed)
            self.assertEqual(completed['tick'] - start['tick'], after_step['tick'] - initial['tick'], completed)
            self.assertEqual(completed['active'], drive_sample(cancelled['vehicle']), (completed, cancelled))
            self.assertEqual(completed['vehicle'], drive_sample(after_step['vehicle']), (completed, after_step))
            return completed

        with branch('release'):
            completed = release()
            released_coast = coast(completed['tick'])
            self.assertEqual(released_coast['tick'] - completed['tick'],
                             abandoned_coast['tick'] - after_step['tick'], (released_coast, abandoned_coast))
            self.assertEqual(drive_sample(released_coast['vehicle']), drive_sample(abandoned_coast['vehicle']),
                             (released_coast, abandoned_coast))

        with branch('held'):
            completed = release()
            held = self.pulse(fixture, (45 - .25) / 60, throttle=.75)
            self.assertEqual(held['ticks'], 45, held)
            self.assertEqual(held['tick'] - 1 - completed['tick'], 45, (held, completed))
            self.assertGreater(held['active']['speed'], abandoned_coast['vehicle']['speed'], (held, abandoned_coast))
        evidence('bar-drive-abandon', before_tick=before['tick'], after_tick=status['tick'], advanced_ticks=delta,
                 cancelled=drive_sample(cancelled['vehicle']), after_step=drive_sample(after_step['vehicle']),
                 abandoned_coast=abandoned_coast, released_coast=released_coast, held=held, recovered=recovered)


@unittest.skipUnless(os.environ.get('BAR_TEST_ANIMATION_PROJECT'), 'Exige BAR_TEST_ANIMATION_PROJECT preparado em /var/tmp')
class BarAnimationLiveTests(unittest.TestCase):
    def test_animation_snapshot_and_refusal(self):
        folder = Path(os.environ['BAR_TEST_ANIMATION_PROJECT']).resolve(strict=True)
        temporary = Path('/var/tmp').resolve()
        self.assertIn(temporary, folder.parents, 'Use somente cópia descartável em /var/tmp')
        build = folder / '.umbra'
        for path in (folder / 'projeto.json', build, build / 'dev', build / 'dev' / 'last-live.log', build / 'casa.vig'):
            self.assertTrue(path.resolve().is_relative_to(folder), f'Arquivo fora da cópia: {path}')
        self.assertTrue((folder / 'projeto.json').is_file(), folder)
        self.assertTrue((build / 'casa.vig').is_file(), 'A cópia precisa estar preparada')
        npc = os.environ.get('BAR_TEST_ANIMATION_NPC', '').strip()
        self.assertTrue(npc, 'Informe BAR_TEST_ANIMATION_NPC controlado na cópia BLUE')

        fixture = WorldFixture(self)
        fixture.project = folder
        fixture.engine = (*fixture.engine[:2], str(folder))
        fixture.log = build / 'dev' / 'last-live.log'
        with paused_live(fixture, 'bar-animation') as paused:
            args = ('animation', '--npc', npc)
            snapshot = fixture.bar('live', *args)
            self.assertEqual(fixture.bar('live', *args, engine=True), snapshot)
            self.assertEqual(legacy_live(fixture, *args), snapshot)
            self.assertEqual(snapshot['npc'], npc)
            self.assertEqual((snapshot['paused'], snapshot['tick']), (True, paused['tick']), snapshot)
            self.assertTrue(snapshot['controller'], snapshot)
            self.assertIsInstance(snapshot['parameters'], dict)
            self.assertTrue(any(state['active'] for state in snapshot['states']), snapshot)
            self.assertTrue(snapshot['transition'] is None or isinstance(snapshot['transition'], dict), snapshot)
            self.assertIsInstance(snapshot['layers'], list)
            self.assertIsInstance(snapshot['events'], list)
            if snapshot['pose_status'] == 'evaluated':
                self.assertEqual(len(snapshot['pose']['feet']), 3, snapshot)
                self.assertIn('motion_matching', snapshot['pose'])
                self.assertEqual(set(snapshot['contacts']), {'left', 'right'})
                self.assertIn('feet', snapshot['ik'])
            else:
                self.assertIn(snapshot['pose_status'], ('absent', 'reused'), snapshot)
                for field in ('pose', 'contacts', 'ik'):
                    self.assertIsNone(snapshot[field], snapshot)

            unknown = f'{npc}/nao-existe-bar-live'
            for engine in (False, True):
                reply = fixture.bar('live', 'animation', '--npc', unknown, engine=engine, ok=False)
                self.assertIn(f'NPC inexistente: {unknown}', reply['error'])
            error = legacy_live(fixture, 'animation', '--npc', unknown, ok=False)
            self.assertIn(f'NPC inexistente: {unknown}', error['error'])
            self.assertEqual(fixture.bar('live', *args, engine=True), snapshot)
            after = fixture.bar('live', 'status')
            for field in ('paused', 'tick', 'pid', 'seconds', 'player', 'player_forward'):
                self.assertEqual(after[field], paused[field], (field, paused[field], after[field]))
            evidence('bar-animation', snapshot=snapshot, refused_npc=unknown, before_tick=paused['tick'],
                     after_tick=after['tick'])
