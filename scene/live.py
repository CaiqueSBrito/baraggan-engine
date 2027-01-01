"""Uma janela de desenvolvimento por projeto e usuário, sem porta de rede."""
import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import socket
import stat
import subprocess
import sys
import tempfile
import time

from host import ENGINE_EXE, lock_file, unlock_file
import ipc
import project
import render

BUILD = Path(__file__).resolve().parents[1] / 'build'
UPSCALE = ('off', 'native', 'quality', 'balanced', 'performance')
WEATHER = ('dry', 'rain', 'storm')
SECTIONS = ('residents', 'inventory', 'contract', 'evidence', 'player', 'dialogue', 'doors', 'npcs', 'creatures',
            'hint', 'message', 'clock', 'power', 'interface', 'vehicle')
ITEM = ('take', 'store', 'equip', 'stow', 'carry')
CASE = ('state', 'act', 'wait', 'why', 'journey', 'drive')  # falha estruturada em vez de lançar
CONTRACT_ACTIONS = ('accept', 'travel', 'mark', 'start', 'suspend', 'conclude', 'abandon')


def _dev():
    return project.BUILD / 'dev'


def _token():
    paths = (os.path.normcase(BUILD), os.path.normcase(project.ROOT)) if ipc.WINDOWS else (BUILD, project.ROOT)
    return hashlib.sha256(f'{paths[0]}\0{paths[1]}'.encode('utf-8')).hexdigest()[:16]


def _runtime():
    root = os.environ.get('LOCALAPPDATA' if ipc.WINDOWS else 'XDG_RUNTIME_DIR') or tempfile.gettempdir()
    return Path(root) / f'vigilia-{ipc.user_key()}-{_token()}'


def _address():
    return str(_runtime() / 'control')


def request(command, *, optional=False, address=None, wait=0, **values):
    """Envia um comando. `wait` soma ao limite os segundos de simulação que ele pode consumir."""
    if address is None:
        address = _address()
    packet = json.dumps(dict(command=command, **values)).encode()
    try:
        data = ipc.exchange(address, packet, 45 + 4 * wait)
    except ipc.EndpointAbsent as error:
        if optional:
            return None
        raise RuntimeError('Sem janela de desenvolvimento. Use ./engine/run live connect.') from error
    return _reply(command, data)


def _reply(command, data):
    if not data:
        raise RuntimeError(f'A janela encerrou a conexão. Consulte {_dev() / "last-live.log"}.')
    try:
        result = json.loads(data)
    except ValueError as error:
        raise ValueError('Resposta inválida do canal de desenvolvimento') from error
    if not isinstance(result, dict) or not isinstance(result.get('ok'), bool):
        raise ValueError('Resposta inválida do canal de desenvolvimento')
    if not result['ok'] and command not in CASE:
        raise ValueError(result.get('error') or 'A janela recusou o pedido de desenvolvimento')
    return result


def runtime():
    folder = _runtime()
    folder.mkdir(mode=0o700, exist_ok=True)
    info = folder.lstat()
    if ipc.WINDOWS:
        unsafe = info.st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT
    else:
        unsafe = info.st_uid != os.getuid() or info.st_mode & 0o077
    if unsafe or not stat.S_ISDIR(info.st_mode):
        raise RuntimeError('Diretório do canal local inseguro')
    return folder


def close(process):
    """Encerra a sessão privada mesmo se a janela não atender ao pedido de saída."""
    ipc.close_tree(process)


def _initial_request(process, address, command):
    if not ipc.WINDOWS:
        return request(command, address=address)
    packet = json.dumps(dict(command=command)).encode()
    deadline = time.monotonic() + 45
    while (remaining := deadline - time.monotonic()) > 0:
        if process.poll() is not None:
            raise RuntimeError('A janela encerrou antes de abrir o canal de desenvolvimento')
        try:
            return _reply(command, ipc.exchange(address, packet, remaining, process=process))
        except ipc.EndpointAbsent:
            time.sleep(min(0.05, remaining))
    raise TimeoutError('Tempo esgotado aguardando o canal de desenvolvimento')


def launch(address, log, *, validation=False, case=None, jogo=None, weather=None, headless=False, data=None, size=None, first='status'):
    """Abre uma janela com o canal em `address` e devolve o processo e a resposta ao comando `first`."""
    address = str(address)
    environment = os.environ.copy()
    if ipc.WINDOWS:
        environment[ipc.LIVE_PIPE_ENV] = ipc.live_pipe_name(address)
    else:
        Path(address).unlink(missing_ok=True)
    if data is not None:
        data_dir = Path(data).resolve()
        data_dir.mkdir(parents=True, exist_ok=True)
        environment['XDG_DATA_HOME'] = str(data_dir)
    if case:
        command = [sys.executable, Path(__file__).with_name('incident.py'), '--ocorrencia', case]
    elif jogo:
        import native_module
        command = [BUILD / ENGINE_EXE, *native_module.arguments(), '--jogo', str(Path(jogo).resolve())]
    else:
        import native_module
        import pack

        pack.ensure()
        from animation_controller_prepare import ensure
        ensure()
        module = native_module.arguments() if project.world_path() is not None else []
        command = [BUILD / ENGINE_EXE, *module, '--packages', str(project.BUILD), '--no-hud']
    if size and not case:
        command += '--size', size
    if weather:
        command += '--weather', weather
    if headless:
        command.append('--headless')
    if validation:
        command.append('--validation')
    if data is not None and ipc.WINDOWS and not case:
        command += '--dados', str(data_dir)  # No Windows, a SDL ignora XDG_DATA_HOME.
    process = None
    try:
        with log.open('wb') as output:
            options = dict(stdout=output, stderr=subprocess.STDOUT, env=environment)
            if ipc.WINDOWS:
                process = ipc.launch_tree([*command, '--live-fd', '0'], **options)
            else:
                with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as listener:
                    listener.bind(address)
                    listener.listen(8)
                    listener.setblocking(False)
                    fd = listener.fileno()
                    process = ipc.launch_tree([*command, '--live-fd', str(fd)], pass_fds=(fd,),
                                              stdin=subprocess.DEVNULL, **options)
        return process, _initial_request(process, address, first)
    except BaseException as error:
        if process is not None:
            close(process)
        if not isinstance(error, (OSError, RuntimeError, ValueError)):
            raise
        try:
            with log.open('rb') as output:
                length = output.seek(0, os.SEEK_END)
                output.seek(max(0, length - 6000))
                diagnostic = output.read().decode(errors='replace')[-1500:]
        except OSError:
            diagnostic = ''
        raise RuntimeError(f'Falha iniciando o desenvolvimento ({log}): {diagnostic or error}') from error


def start(validation, case=None, weather=None, *, jogo=None, headless=False, data=None, size=None):
    if case and jogo:
        raise ValueError('Use --case ou --jogo, não ambos.')
    if weather and jogo:
        raise ValueError('Com --jogo, o clima inicial vem do arquivo do jogo. Retire --weather.')
    rt = runtime()
    dev_dir = _dev()
    dev_dir.mkdir(parents=True, exist_ok=True)
    with (rt / 'start.lock').open('a') as lock:
        lock_file(lock)
        try:
            if status := request('status', optional=True):
                if case and status.get('case') != case:
                    current = f'a ocorrência {status["case"]}' if 'case' in status else 'a exploração da casa'
                    raise ValueError(f'A janela aberta mostra {current}. Use ./engine/run live stop antes de abrir {case}.')
                return status
            if data is None:
                data = dev_dir / ('caso' if case else 'jogo' if jogo else 'livre')
                if case:
                    shutil.rmtree(data, ignore_errors=True)
            process, status = launch(_address(), dev_dir / 'last-live.log', validation=validation, case=case, jogo=jogo,
                                     weather=weather, headless=headless, data=data, size=size)
            try:
                ipc.detach_tree(process)
            except BaseException:
                close(process)
                raise
            return status
        finally:
            unlock_file(lock)


def literal(text):
    """Valor de uma condição: JSON quando for um (true, 3, null); senão, o próprio texto."""
    try:
        return json.loads(text)
    except ValueError:
        return text


def play(args):
    """Comandos que consultam ou jogam a partida aberta."""
    action = args.action
    if action == 'journey':
        if args.operation in CONTRACT_ACTIONS:
            if not args.id:
                raise ValueError('Informe o ID do contrato.')
            return request('journey', action=args.operation, id=args.id)
        if args.id is not None:
            raise ValueError('A consulta e a abertura ou fechamento do painel não recebem ID.')
        return request('journey', **({'action': args.operation} if args.operation else {}))
    if action == 'state':
        return request('state', **({'section': args.section} if args.section else {}))
    if action == 'why':
        return request('why', target=args.target)
    if action == 'wait':
        kind = next(key for key in ('equals', 'atLeast', 'contains') if getattr(args, key) is not None)
        value = getattr(args, kind)
        return request('wait', wait=args.timeout, timeout=args.timeout, path=args.path,
                       **{kind: value if kind == 'atLeast' else literal(value)})
    verb = args.verb
    if verb == 'walk':
        if len(args.to) not in (2, 3):
            raise ValueError('--to recebe X Z, no piso atual, ou X Y Z')
        return request('act', wait=args.timeout, verb=verb, to=args.to, timeout=args.timeout)
    if verb == 'look':
        if len(args.at) not in (1, 3):
            raise ValueError('--at recebe um ID ou X Y Z')
        return request('act', verb=verb, at=args.at[0] if len(args.at) == 1 else [float(v) for v in args.at])
    if verb == 'key':
        return request('act', verb=verb, key=args.name)
    if verb == 'click':
        return request('act', verb=verb)
    if verb == 'item':
        if (args.do == 'stow') != (args.id is None):
            raise ValueError('stow não recebe ID; take, store, equip e carry exigem um')
        return request('act', verb=verb, do=args.do, **({'id': args.id} if args.id else {}))
    if verb == 'press':
        return request('act', verb=verb, action=args.name)
    if verb == 'hold':
        return request('act', wait=args.seconds, verb=verb, action=args.name, seconds=args.seconds)
    return request('act', wait=args.timeout, verb=verb, line=args.line, timeout=args.timeout)


def handle(args):
    action = args.action
    if action in ('connect', 'start'):
        return start(args.validation, args.case, args.weather, jogo=args.jogo, headless=args.headless,
                     data=args.data, size=args.size)
    if action == 'drive':
        for name, low, high in (('seconds', 0, 30), ('throttle', 0, 1), ('brake', 0, 1), ('steer', -1, 1)):
            value = getattr(args, name)
            if not math.isfinite(value) or not low <= value <= high or (name == 'seconds' and value == 0):
                raise ValueError(f'--{name} fora da faixa válida')
        return request('drive', wait=args.seconds, seconds=args.seconds, throttle=args.throttle,
                       brake=args.brake, steer=args.steer, handbrake=args.handbrake)
    if action in CASE:
        return play(args)
    values = {}
    if action == 'menu':
        if args.choose is not None:
            values['choose'] = args.choose
        elif args.set is not None:
            if '=' not in args.set:
                raise ValueError('--set requer o formato ID=VALOR.')
            key, val = args.set.split('=', 1)
            if not key.strip():
                raise ValueError('--set requer uma chave não vazia antes de "=".')
            values['set'] = True
            values['id'] = key.strip()
            values['value'] = val
        return request('menu', **values)
    if action == 'camera':
        if args.room is not None and (args.eye is not None or args.look is not None):
            raise ValueError('Use --room ou --eye/--look, não ambos.')
        pose = render.free_camera(args.eye, args.look)
        if pose is not None:
            values['eye'], values['look'] = list(pose[0]), list(pose[1])
        elif args.room is not None:
            values['room'] = args.room
        else:
            raise ValueError('Informe --room ou o par --eye e --look.')
    elif action == 'capture':
        path = (args.output or args.path or _dev() / 'live.png').resolve()
        if path.suffix.lower() != '.png':
            raise ValueError('A captura requer caminho .png')
        path.parent.mkdir(parents=True, exist_ok=True)
        values['path'] = str(path)
    elif action == 'animation':
        return request('animation', npc=args.npc)
    elif action == 'population':
        if args.hour is not None:
            values['hour'] = args.hour
        if args.shot is not None:
            values['shot'] = list(args.shot)
        if args.settle is not None:
            values['settle'] = args.settle
    elif action == 'debug':
        mode = int(args.value) if args.value.isdecimal() else render.MODES.get(args.value)
        if mode not in render.MODES.values():
            raise ValueError(f'Modo de render desconhecido: {args.value}. Use {", ".join(render.MODES)}.')
        values['mode'] = mode
        if mode == render.MODES['structure']:
            request('status')
            with render.structure_overlay() as overlay:
                target = _runtime() / 'structure'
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
    connect = actions.add_parser('connect', aliases=['start'])
    connect.add_argument('--validation', action='store_true')
    connect.add_argument('--case', metavar='ID', help='Abrir uma ocorrência, com partida salva isolada')
    connect.add_argument('--jogo', metavar='PATH', help='Abrir a partir de um arquivo de definição do jogo')
    connect.add_argument('--weather', choices=WEATHER, help='Clima inicial; com a janela aberta, use live weather')
    connect.add_argument('--headless', action='store_true', help='Abrir sem servidor gráfico')
    connect.add_argument('--data', metavar='PATH', help='Pasta isolada para XDG_DATA_HOME')
    connect.add_argument('--size', metavar='WxH', help='Tamanho inicial da janela (ex.: 1280x720)')
    drive = actions.add_parser('drive', help='Controlar o veículo durante um intervalo de simulação')
    drive.add_argument('--seconds', type=float, required=True, help='Duração em segundos: maior que 0 e até 30')
    drive.add_argument('--throttle', type=float, default=0, help='Acelerador entre 0 e 1')
    drive.add_argument('--brake', type=float, default=0, help='Freio entre 0 e 1')
    drive.add_argument('--steer', type=float, default=0, help='Direção entre -1 e 1')
    drive.add_argument('--handbrake', action='store_true', help='Acionar o freio de mão')
    menu_cmd = actions.add_parser('menu', help='Consultar ou operar as telas de título, pausa e opções')
    menu_group = menu_cmd.add_mutually_exclusive_group()
    menu_group.add_argument('--choose', metavar='ID', help='Acionar o item pelo identificador')
    menu_group.add_argument('--set', metavar='ID=VALOR', help='Alterar uma opção pelo identificador')
    for name in ('status', 'pause', 'resume', 'step', 'reset', 'events', 'stop'):
        actions.add_parser(name)
    camera = actions.add_parser('camera')
    camera.add_argument('--room', help='Cômodo ou player para voltar ao jogador')
    camera.add_argument('--eye', type=float, nargs=3, metavar=('X', 'Y', 'Z'),
                        help='Posição da câmera em metros')
    camera.add_argument('--look', type=float, nargs=3, metavar=('X', 'Y', 'Z'),
                        help='Ponto observado pela câmera em metros')
    actions.add_parser('time').add_argument('value', help='HH:MM')
    actions.add_parser('weather').add_argument('value', choices=WEATHER)
    actions.add_parser('inspect').add_argument('value', help='ID do modelo em A, índice do colisor ou player')
    population = actions.add_parser('population', help='Gente da rua: hora livre, tiro ou assentamento')
    population.add_argument('--hour', type=float, help='Relógio livre em horas')
    population.add_argument('--shot', type=float, nargs=2, metavar=('X', 'Z'), help='Tiro no chão, em metros')
    population.add_argument('--settle', type=float, metavar='SEGUNDOS', help='Corre a simulação antes de ver')
    actions.add_parser('animation', help='Inspecionar a animação de um NPC em execução').add_argument(
        '--npc', required=True, metavar='ID', help='ID da instância na cena')
    actions.add_parser('debug').add_argument('value', help='Modo de render debug, número ou off')
    capture = actions.add_parser('capture')
    capture.add_argument('path', type=Path, nargs='?')
    capture.add_argument('--output', type=Path)
    for name in ('flashlight', 'lamp'):
        actions.add_parser(name).add_argument('value', choices=('on', 'off'))
    graphics = actions.add_parser('graphics')
    graphics.add_argument('setting', choices=('shadows', 'ao', 'reflections', 'rays', 'indirect', 'temporal', 'atmosphere', 'autoExposure', 'depthOfField', 'upscale'))
    graphics.add_argument('value', help=f"on ou off; em upscale, {', '.join(UPSCALE)}")

    journey = actions.add_parser('journey', help='Consultar a campanha ou agir sobre um contrato')
    journey.add_argument('operation', nargs='?', choices=('open', 'close', *CONTRACT_ACTIONS))
    journey.add_argument('id', nargs='?', metavar='ID')
    actions.add_parser('state', help='Estado da partida aberta').add_argument('--section', choices=SECTIONS)
    why = actions.add_parser('why', help='O que falta para uma fala, ação ou desfecho')
    why.add_argument('target', help='line/ID, action/AÇÃO ou outcome/success')
    wait = actions.add_parser('wait', help='Avançar a simulação até uma condição do estado')
    wait.add_argument('--path', required=True, help='Caminho em live state, como residents.npc.speaking')
    wait.add_argument('--timeout', type=float, default=10, help='Limite em segundos de simulação')
    condition = wait.add_mutually_exclusive_group(required=True)
    condition.add_argument('--equals', metavar='V')
    condition.add_argument('--at-least', dest='atLeast', type=float, metavar='N')
    condition.add_argument('--contains', metavar='V')
    act = actions.add_parser('act', help='Jogar a partida com as entradas do jogo')
    verbs = act.add_subparsers(dest='verb', required=True)
    walk = verbs.add_parser('walk')
    walk.add_argument('--to', type=float, nargs='+', required=True, metavar='N', help='X Z ou X Y Z')
    walk.add_argument('--timeout', type=float, default=20)
    verbs.add_parser('look').add_argument('--at', nargs='+', required=True, help='ID ou X Y Z')
    verbs.add_parser('press').add_argument('name', metavar='AÇÃO')
    verbs.add_parser('key', help='Apertar uma tecla pelo nome da SDL').add_argument('name', metavar='TECLA')
    verbs.add_parser('click', help='Clicar no meio da tela, como o disparo da foto')
    item = verbs.add_parser('item', help='Usar os botões do inventário e dos aparelhos')
    item.add_argument('do', choices=ITEM)
    item.add_argument('id', nargs='?', metavar='ID')
    hold = verbs.add_parser('hold')
    hold.add_argument('name', metavar='AÇÃO')
    hold.add_argument('--seconds', type=float, required=True)
    say = verbs.add_parser('say')
    say.add_argument('line', metavar='ID_DA_FALA')
    say.add_argument('--timeout', type=float, default=10)
