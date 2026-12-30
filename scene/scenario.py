"""Cenários em JSON, com ou sem ocorrência: passos e verificações jogados pelo canal local, sem recompilar."""
import json
import math
import os
from pathlib import Path
import re

import house
import live
import occurrence
from structure import Invalid

ENGINE = Path(__file__).resolve().parents[1]
FORMAT = 1
KINDS = ('act', 'wait', 'expect', 'capture', 'reopen')
CONDITIONS = ('equals', 'atLeast', 'contains')
NAME = re.compile(r'[A-Za-z0-9][A-Za-z0-9_-]{0,63}')
# Campos de cada ação: obrigatórios e opcionais, além de "act".
ACTS = {
    'walk': (('to',), ('timeout',)),
    'look': (('at',), ()),
    'press': (('action',), ()),
    'hold': (('action', 'seconds'), ()),
    'key': (('key',), ()),
    'click': ((), ()),
    'item': (('do',), ('id',)),
    'say': (('line',), ('timeout',)),
}


def actions():
    """Ações do caso e se cada uma precisa ficar segurada, lidas da tabela que o jogo usa."""
    table = (ENGINE / 'src/gameplay/case_actions.hpp').read_text(encoding='utf-8')
    return {name: hold == 'true'
            for name, hold in re.findall(r'\{"([\w-]+)",\s*SDL_SCANCODE_\w+,\s*\w+,\s*(true|false)', table)}


def lines(manifest):
    """IDs das falas que a ocorrência oferece: as do elenco dela, na cena onde ela acontece."""
    if not manifest['elenco']:
        return set()
    place = manifest['local']
    scene = house.read_json(occurrence._resolve_scene_path(place.get('planta') or place['bairro']))
    building = 'A' if 'planta' in place else place['casa']
    return {line.get('id') or line['title']
            for owner, npc in scene.get('studio', {}).get('npcs', {}).items() if owner.split('/')[0] == building
            for category in npc.get('categories', ()) for line in category['lines']}


def _fields(value, owner, required, optional=()):
    if not isinstance(value, dict):
        raise Invalid(owner, 'passo', 'não é um objeto', 'Use {"campo": valor}.')
    for name in required:
        if name not in value:
            raise Invalid(owner, name, 'campo ausente', f'Informe "{name}".')
    for name in value:
        if name not in (*required, *optional):
            raise Invalid(owner, name, 'campo desconhecido', f'Use {", ".join((*required, *optional))}.')


def _number(value, owner, field, positive=False):
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value) or \
            positive and value <= 0:
        raise Invalid(owner, field, f'número inválido: {value}',
                      f'Informe um número {"maior que zero" if positive else "finito"}.')


def _point(value, owner, field, sizes):
    if not isinstance(value, list) or len(value) not in sizes:
        raise Invalid(owner, field, 'ponto inválido', f'Use uma lista com {" ou ".join(map(str, sizes))} números.')
    for number in value:
        _number(number, owner, field)


def _member(value, owner, field, options, cause):
    if value not in options:
        raise Invalid(owner, field, f'{cause}: {value}', f'Use {", ".join(sorted(options))}.')


def _condition(value, owner):
    _fields(value, owner, ('path',), CONDITIONS)
    kinds = [name for name in CONDITIONS if name in value]
    if len(kinds) != 1:
        raise Invalid(owner, 'path', 'a condição precisa de um comparador',
                      f'Use só um entre {", ".join(CONDITIONS)}.')
    if not isinstance(value['path'], str) or not value['path']:
        raise Invalid(owner, 'path', 'caminho inválido', 'Use um caminho de live state, como doors.0.state.')
    if 'atLeast' in value:
        _number(value['atLeast'], owner, 'atLeast')


def _step(value, owner, names, lines):
    """Valida um passo. `lines` é None no cenário sem ocorrência, onde não há fala."""
    kinds = [kind for kind in KINDS if isinstance(value, dict) and kind in value]
    if len(kinds) != 1:
        raise Invalid(owner, 'passo', 'tipo de passo ausente ou repetido', f'Use só um entre {", ".join(KINDS)}.')
    kind = kinds[0]
    if kind == 'capture':
        _fields(value, owner, (kind,))
        if not isinstance(value[kind], str) or not NAME.fullmatch(value[kind]):
            raise Invalid(owner, kind, 'nome inválido', 'Use letras ASCII, números, hífens ou sublinhados.')
        return
    if kind == 'reopen':
        _fields(value, owner, (kind,))
        if value[kind] is not True:
            raise Invalid(owner, kind, f'valor inválido: {value[kind]}', 'Use {"reopen": true}.')
        return
    if kind != 'act':
        _fields(value, owner, (kind,), ('timeout',) if kind == 'wait' else ())
        _condition(value[kind], owner)
    else:
        verb = value['act']
        if not isinstance(verb, str) or verb not in ACTS:
            raise Invalid(owner, 'act', f'ação desconhecida: {verb}', f'Use {", ".join(ACTS)}.')
        required, optional = ACTS[verb]
        _fields(value, owner, ('act', *required), optional)
        if verb == 'walk':
            _point(value['to'], owner, 'to', (2, 3))
        elif verb == 'look' and not (isinstance(value['at'], str) and value['at']):
            _point(value['at'], owner, 'at', (3,))
        elif verb in ('press', 'hold'):
            # Uma regra pode pedir que qualquer ação fique segurada; as que o jogo já segura não têm toque.
            holding = verb == 'hold'
            _member(value['action'], owner, 'action', [name for name, hold in names.items() if holding or not hold],
                    'ação inexistente' if holding else 'ação inexistente ou que precisa ficar segurada')
            if holding:
                _number(value['seconds'], owner, 'seconds', positive=True)
        elif verb == 'key' and not (isinstance(value['key'], str) and value['key']):
            raise Invalid(owner, 'key', 'tecla inválida', 'Use o nome da SDL, como Right, Space, 1 ou F3.')
        elif verb == 'item':
            _member(value['do'], owner, 'do', live.ITEM, 'operação desconhecida')
            if (value['do'] == 'stow') != ('id' not in value) or not isinstance(value.get('id', ''), str):
                raise Invalid(owner, 'id', 'ID ausente ou sobrando', 'stow não recebe ID; as outras operações exigem um.')
        elif verb == 'say' and lines is None:
            raise Invalid(owner, 'act', 'não há falas sem ocorrência', 'Informe "case" no cenário ou retire o passo.')
        elif verb == 'say' and value['line'] not in lines:
            raise Invalid(owner, 'line', f'fala inexistente: {value["line"]}',
                          'Use uma fala dos moradores da cena; consulte live state --section dialogue.')
    if 'timeout' in value:
        _number(value['timeout'], owner, 'timeout', positive=True)


def load(path):
    """Lê e valida o cenário inteiro, antes de abrir a janela."""
    path = Path(path)
    if not path.is_file():
        raise ValueError(f'Cenário não encontrado: {path}')
    try:
        data = json.loads(path.read_text(encoding='utf-8'))
    except ValueError as error:
        raise ValueError(f'{path}: JSON inválido: {error}') from error
    return validate(data)


def validate(data):
    _fields(data, 'scenario', ('format', 'id', 'steps'), ('case', 'weather'))
    name = data['id']
    if not isinstance(name, str) or not NAME.fullmatch(name):
        raise Invalid('scenario', 'id', f'identificador inválido: {name}',
                      'Use letras ASCII, números, hífens ou sublinhados.')
    owner = f'scenario/{name}'
    if data['format'] != FORMAT:
        raise Invalid(owner, 'format', f'formato {data["format"]} não aceito', f'Use {FORMAT}.')
    manifest = occurrence.load(data['case']) if 'case' in data else None
    if 'weather' in data:
        _member(data['weather'], owner, 'weather', live.WEATHER, 'clima desconhecido')
    if not isinstance(data['steps'], list) or not data['steps']:
        raise Invalid(owner, 'steps', 'lista vazia ou inválida', 'Informe ao menos um passo.')
    names, known = actions(), None if manifest is None else lines(manifest)
    for index, step in enumerate(data['steps'], 1):
        _step(step, f'{owner}/steps/{index}', names, known)
    return data


def _play(step, directory, address):
    """Executa um passo e devolve a resposta da engine."""
    if 'capture' in step:
        return live.request('capture', address=address, path=str(directory / f'{step["capture"]}.png'))
    if 'act' in step:
        values = {name: value for name, value in step.items() if name != 'act'}
        budget = values.get('timeout', values.get('seconds', 20))
        return live.request('act', address=address, wait=budget, verb=step['act'], **values)
    # Uma verificação é a espera sem prazo: vale o estado de agora, e a simulação não avança.
    kind = 'wait' if 'wait' in step else 'expect'
    timeout = step.get('timeout', 10) if kind == 'wait' else 0
    return live.request('wait', address=address, wait=timeout, timeout=timeout, **step[kind])


def run(scenario, directory):
    """Joga o cenário na ocorrência dele ou no lugar principal do projeto, sem tela e com partida salva isolada."""
    log = directory / 'execucao.log'
    result = {'ok': True, 'id': scenario['id'], 'case': scenario.get('case'), 'steps': []}
    address = str(live.runtime() / f'cenario-{os.getpid()}')
    process = None

    def launch():
        # A primeira ordem é a pausa: a partir daí o tempo só passa dentro dos passos.
        return live.launch(address, log, case=scenario.get('case'), weather=scenario.get('weather'),
                           headless=True, data=directory / 'dados', first='pause')

    try:
        process, _ = launch()
        for index, step in enumerate(scenario['steps'], 1):
            if 'reopen' in step:
                live.close(process)
                process = None
                log = directory / f'execucao-{index}.log'  # Cada sessão tem o seu registro.
                process, reply = launch()
            else:
                reply = _play(step, directory, address)
            done = {name: reply[name] for name in ('ticks', 'elapsed', 'message', 'changed', 'path') if name in reply}
            result['steps'].append({'step': index, **step, 'result': done})
            if reply['ok']:
                continue
            result.update(ok=False, step=index)
            if 'error' in reply:
                result['error'] = reply['error']
            else:
                result.update(expected=reply['expected'], actual=reply['actual'])
            result['state'] = live.request('state', address=address)['state']
            break
    except (OSError, RuntimeError, ValueError) as error:
        if result['ok']:
            result.update(ok=False, step=len(result['steps']) + 1, error=str(error))
        else:
            result['state_error'] = str(error)
    finally:
        if process is not None:
            live.close(process)
        Path(address).unlink(missing_ok=True)
    result['log'] = str(log)
    return result
