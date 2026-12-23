"""Uma janela de desenvolvimento por projeto e usuário, sem porta de rede."""
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile

import render

BUILD = Path(__file__).resolve().parents[1] / 'build'
DEV = BUILD / 'dev'
TOKEN = hashlib.sha256(bytes(BUILD)).hexdigest()[:16]
RUNTIME = Path(os.environ.get('XDG_RUNTIME_DIR') or tempfile.gettempdir()) / f'vigilia-{os.getuid()}-{TOKEN}'
ADDRESS = str(RUNTIME / 'control')
UPSCALE = ('off', 'native', 'quality', 'balanced', 'performance')


def request(command, *, optional=False, **values):
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
        client.settimeout(45)
        try:
            client.connect(ADDRESS)
        except (FileNotFoundError, ConnectionRefusedError) as exc:
            if optional:
                return None
            raise RuntimeError('Sem janela de desenvolvimento. Use ./engine/run live connect.') from exc
        client.sendall(json.dumps(dict(command=command, **values)).encode())
        data = client.recv(131072)
    if not data:
        raise RuntimeError(f'A janela encerrou a conexão. Consulte {DEV / "last-live.log"}.')
    result = json.loads(data)
    if not result.get('ok'):
        raise ValueError(result['error'])
    return result


def start(validation):
    RUNTIME.mkdir(mode=0o700, exist_ok=True)
    info = RUNTIME.lstat()
    if info.st_uid != os.getuid() or info.st_mode & 0o077 or RUNTIME.is_symlink():
        raise RuntimeError('Diretório do canal local inseguro')
    DEV.mkdir(parents=True, exist_ok=True)
    with (RUNTIME / 'start.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if status := request('status', optional=True):
            return status
        Path(ADDRESS).unlink(missing_ok=True)
        log = DEV / 'last-live.log'
        with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as listener, log.open('wb') as output:
            listener.bind(ADDRESS)
            listener.listen(8)
            listener.setblocking(False)
            fd = listener.fileno()
            command = [BUILD / 'vigilia-engine', '--no-hud', '--live-fd', str(fd)]
            if validation:
                command.append('--validation')
            process = subprocess.Popen(command, pass_fds=(fd,), stdin=subprocess.DEVNULL,
                                       stdout=output, stderr=subprocess.STDOUT, start_new_session=True)
        try:
            return request('status')
        except (OSError, RuntimeError) as exc:
            process.terminate()
            process.wait()
            raise RuntimeError(f'Falha iniciando o desenvolvimento: {log.read_text(errors="replace")[-1500:]}') from exc


def handle(args):
    action = args.action
    if action in ('connect', 'start'):
        return start(args.validation)
    values = {}
    if action == 'camera':
        values['room'] = args.room
    elif action == 'capture':
        path = (args.output or args.path or DEV / 'live.png').resolve()
        if path.suffix.lower() != '.png':
            raise ValueError('A captura requer caminho .png')
        path.parent.mkdir(parents=True, exist_ok=True)
        values['path'] = str(path)
    elif action == 'debug':
        mode = int(args.value) if args.value.isdecimal() else render.MODES.get(args.value)
        if mode not in render.MODES.values():
            raise ValueError(f'Modo de render desconhecido: {args.value}. Use {", ".join(render.MODES)}.')
        values['mode'] = mode
        if mode == render.MODES['structure']:
            request('status')
            with render.structure_overlay() as overlay:
                target = RUNTIME / 'structure'
                shutil.copyfile(overlay, target)
                values['overlay'] = str(target)
    elif action == 'graphics':
        modes = UPSCALE if args.setting == 'upscale' else ('on', 'off')
        if args.value not in modes:
            raise ValueError(f"{args.setting} aceita {', '.join(modes)}")
        values['setting'] = args.setting
        if args.setting == 'upscale':
            values['value'] = args.value
        else:
            values['enabled'] = args.value == 'on'
    elif action in ('weather', 'inspect', 'time'):
        values['value'] = args.value
    elif action in ('lamp', 'flashlight'):
        values['enabled'] = args.value == 'on'
    return request(action, **values)


def register(commands):
    group = commands.add_parser('live', help='Abrir e controlar uma sessão Vulkan privada')
    group.set_defaults(handler=handle)
    actions = group.add_subparsers(dest='action', required=True)
    actions.add_parser('connect', aliases=['start']).add_argument('--validation', action='store_true')
    for name in ('status', 'pause', 'resume', 'step', 'reset', 'events', 'stop'):
        actions.add_parser(name)
    actions.add_parser('camera').add_argument('--room', required=True, help='Cômodo ou player para voltar a Bane')
    actions.add_parser('time').add_argument('value', help='HH:MM')
    actions.add_parser('weather').add_argument('value', choices=('dry', 'rain', 'storm'))
    actions.add_parser('inspect').add_argument('value', help='ID do modelo em A, índice do colisor ou player')
    actions.add_parser('debug').add_argument('value', help='Modo de render debug, número ou off')
    capture = actions.add_parser('capture')
    capture.add_argument('path', type=Path, nargs='?')
    capture.add_argument('--output', type=Path)
    for name in ('flashlight', 'lamp'):
        actions.add_parser(name).add_argument('value', choices=('on', 'off'))
    graphics = actions.add_parser('graphics')
    graphics.add_argument('setting', choices=('shadows', 'ao', 'reflections', 'indirect', 'temporal', 'atmosphere', 'autoExposure', 'upscale'))
    graphics.add_argument('value', help=f"on ou off; em upscale, {', '.join(UPSCALE)}")
