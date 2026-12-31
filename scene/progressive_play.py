"""Preparo local e oferta privada da publicação integral de uma partida."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import select
import sys
import tempfile

import bake
import campaign
import editing
import guide
import host
import ipc
import neighborhood
import occurrence
import oven
import pack
import project
import projects
import studio


def opening_start(doc, start):
    """Retorna o centro global e o rumo inicial, sem alterar a vaga autorada da casa."""
    if start is not None:
        return tuple(start)
    primary = occurrence.primary(doc)
    if primary is None:
        world = doc.world
        if not world or not world.get('enabled'):
            raise ValueError('A abertura local deve ficar dentro do terreno jogável.')
        x, z = world['spawn']
        return x, z, 0
    offset = doc.buildings[primary].entities[primary].components['position']
    entry = studio.contents(doc.data).get('start', {}).get(primary)
    position = entry.get('position') if entry is not None else None
    if position is None:
        with (bake.SCENE_DIR / 'scene.json').open(encoding='utf-8') as file:
            position = json.load(file)['camera']
    return position[0] + offset[0], position[2] + offset[2], 0


def build_local(output, start, progress):
    """Gera no processo filho uma região jogável, sem publicar no caminho canônico."""
    doc = editing.Document(project.WORLD, neighborhood=True)
    revision = pack._digest_world()
    if not doc._fresh():
        raise ValueError('O mundo mudou durante o preparo. Prepare a cena novamente.')
    primary = occurrence.primary(doc)
    x, z, _ = opening_start(doc, start)
    neighborhood.build(doc, [], output, pack.ENGINE_BUILD / host.DAYLIGHT, primary=primary,
                       progress=progress, play_region=neighborhood.PlayRegion(x, z, 64.))
    if pack._digest_world() != revision or not doc._fresh():
        raise ValueError('O mundo mudou durante o preparo. Prepare a cena novamente.')


def publish(progress):
    pack.build(progress=progress, quiet=True, editor=True)


@contextmanager
def _publication_lock():
    with (project.BUILD / '.build.lock').open('a') as lock:
        host.lock_file(lock)
        try:
            yield
        finally:
            host.unlock_file(lock)


def stage_offer(directory, serial):
    """Fixa por links uma geração completa já publicada na sessão privada."""
    with _publication_lock():
        if not pack.world_current() or project.world_path() is None:
            return None
        revision = pack._read_state()['pacotes']['casa']['digest']
        path = Path(directory) / f'completo-{serial}.vig'
        for suffix in ('.vig', '.studio', '.sectors', '.texhi', '.edit.json', '.estrutura'):
            source = project.BUILD / ('casa' + suffix)
            if source.is_file():
                path.with_suffix(suffix).hardlink_to(source)
        return serial, path, revision


@contextmanager
def _scene_publication_lock():
    with _publication_lock():
        fd = host.directory_lock_fd(project.SCENES)
        try:
            host.lock_file(fd)
            try:
                yield
            finally:
                host.unlock_file(fd)
        finally:
            os.close(fd)


@contextmanager
def approved(revision):
    """Protege a confirmação final contra uma nova publicação ou gravação de cena."""
    with _scene_publication_lock():
        current = pack.world_current()
        yield bool(current and project.world_path() is not None
                   and pack._read_state()['pacotes']['casa']['digest'] == revision)


def _messages(channel):
    buffer = bytearray()
    while True:
        if not select.select([channel], [], [], .05)[0]:
            yield None
            continue
        data = channel.recv(4096)
        if not data:
            return
        buffer.extend(data)
        while b'\n' in buffer:
            line, _, rest = buffer.partition(b'\n')
            if len(line) > 65536:
                raise ValueError('Mensagem do canal excede 64 KiB.')
            buffer = rest
            message = json.loads(line.decode('utf-8'))
            if not isinstance(message, dict) or message.get('op') not in ('jogando', 'pronto', 'resultado'):
                raise ValueError('Mensagem inválida no canal.')
            if message['op'] != 'jogando' and type(message.get('id')) is not int:
                raise ValueError('Identificador inválido no canal.')
            if message['op'] == 'resultado' and message.get('estado') not in ('feito', 'adiado', 'descartado', 'falha'):
                raise ValueError('Resultado inválido no canal.')
            yield message
        if len(buffer) > 65536:
            raise ValueError('Mensagem do canal excede 64 KiB.')


def _changed(error):
    return guide.explain(error)[0].startswith('O mundo mudou durante o preparo.')


def _remove_offer(path):
    for suffix in ('.vig', '.studio', '.sectors', '.texhi', '.edit.json', '.estrutura'):
        path.with_suffix(suffix).unlink(missing_ok=True)


def serve(channel, directory):
    """Coordena publicação e confirmação sem controlar a vida da janela."""
    queue = oven.Oven(lambda job: oven.apart(job, publish, ()))
    job = offer = None
    serial = 0
    messages = _messages(channel)

    def order():
        return queue.order('publicacao', (), 'partida')

    def refuse(result):
        nonlocal offer
        _remove_offer(offer[1])
        offer = None
        projects.send_line(channel, {'op': 'falha', 'causa': result.get('causa', 'Falha ao carregar o mundo.')})

    try:
        for message in messages:
            if job and job.done():
                error, job = job.error, None
                if error:
                    if _changed(error):
                        job = order()
                    else:
                        projects.send_line(channel, {'op': 'falha', 'causa': guide.explain(error)[0]})
                else:
                    serial += 1
                    offer = stage_offer(directory, serial)
                    if offer is None:
                        job = order()
                    else:
                        number, path, revision = offer
                        projects.send_line(channel, {'op': 'oferta', 'id': number,
                                                     'pacote': str(path), 'revisao': revision})
            if message is None:
                continue
            op = message['op']
            if op == 'jogando':
                if job is None and offer is None:
                    job = order()
            elif op == 'pronto':
                if offer is None or message.get('id') != offer[0]:
                    continue
                number, path, revision = offer
                with approved(revision) as current:
                    projects.send_line(channel, {'op': 'promover' if current else 'descartar', 'id': number})
                    for result in messages:
                        if result is None:
                            continue
                        if result.get('op') != 'resultado' or result.get('id') != number:
                            continue
                        state = result['estado']
                        break
                    else:
                        return
                if state == 'feito':
                    return
                if state == 'adiado':
                    continue
                if state == 'descartado':
                    _remove_offer(path)
                    offer = None
                    job = order()
                else:
                    refuse(result)
            elif op == 'resultado':
                if offer is not None and message['id'] == offer[0] and message['estado'] == 'falha':
                    refuse(message)
            else:
                raise ValueError('Operação inválida no canal.')
    finally:
        queue.close()


def play(command, start, env, needed):
    """Prepara a região inicial antes da janela e publica o restante em segundo plano."""
    from animation_controller_prepare import ensure

    project.BUILD.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=project.BUILD, prefix='.campanha-local-') as directory:
        if any(name not in ('casa', 'studio') for name in needed):
            pack.build(scene=False, editor=True, quiet=True)
        ensure()
        output = Path(directory) / 'casa.vig'
        queue = oven.Oven(lambda job: oven.apart(job, build_local, job.arguments))
        try:
            while True:
                doc = editing.Document(project.WORLD, neighborhood=True)
                revision = pack._digest_world()
                job = queue.order('local', (output, start), 'partida')
                job.finished.wait()
                if job.error:
                    if _changed(job.error):
                        continue
                    raise job.error
                with _scene_publication_lock():
                    if doc._fresh() and pack._digest_world() == revision:
                        campaign.write(doc)
                        break
        finally:
            queue.close()
        command = list(command)
        command[command.index('--package') + 1] = output
        if start is None and occurrence.primary(doc) is None:
            command += ['--inicio', *map(str, opening_start(doc, start))]
        channel, process = ipc.launch_channel(command, '--progressive-fd', env=env)
        try:
            with channel:
                try:
                    serve(channel, directory)
                except (OSError, ValueError, UnicodeError) as error:
                    print(f'Canal de campanha: {error}', file=sys.stderr)
            return process.wait()
        except KeyboardInterrupt:
            ipc.finish_window(process)
            raise
