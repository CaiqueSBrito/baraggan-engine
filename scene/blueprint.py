"""Autoria de blueprints com os mesmos tipos de nós do runtime da Baraggan."""
import argparse
from functools import cache
import json
import math
from pathlib import Path
import re
import sys

import cast
import project
from structure import Invalid


_SRC = Path(__file__).resolve().parents[1] / 'src'
_CATALOG = _SRC / 'blueprint/blueprint.inc'
_TABLES = _SRC / 'catalog'
_NAME = re.compile(r'VENN_(?:POSE|MOOD|GESTURE|MARK_KIND|BODY_PART|BODY_SIDE)\("([^"]+)",\s*([A-Za-z0-9_]+)\)')
_GEAR = re.compile(r'VENN_GEAR\("([^"]+)",\s*"([^"]+)",\s*([A-Za-z0-9_]+)\)')
_NODE = re.compile(
    r'\s*VENN_BLUEPRINT_NODE\("([^"]+)",\s*"([^"]+)",\s*"([^"]+)",\s*(event|action|flow|value),'
    r'\s*"([^"]*)",\s*"([^"]*)",\s*"([^"]+)"\)'
)
_RULE = re.compile(r'\s*VENN_BLUEPRINT_PIN\("([^"]+)",\s*"([^"]+)",\s*"([^"]+)"\)')
_RANGE = re.compile(r'(-?\d+(?:\.\d+)?)\.\.(-?\d+(?:\.\d+)?)')
_ACTION = re.compile(r'\s*\{"([^"]+)", SDL_SCANCODE_')
_PIN = re.compile(r'([a-z_0-9]+):(exec|number|bool|text|variavel|light|asset|npc|lugar|alvo)(!?)')
# Quem pode ter um blueprint, com o nome que o autor lê.
OWNERS = {'asset': 'Objeto', 'switch': 'Interruptor', 'npc': 'NPC', 'regra': 'Regra da cena'}
_VARIABLE_TYPES = ('number', 'bool', 'text')
_REFERENCES = ('light', 'asset', 'npc', 'lugar', 'alvo')
_LUGAR_KINDS = ('asset', 'object', 'npc', 'switch')
_OPERATIONS = ('=', '≠', '<', '≤', '>', '≥')
_NODE_FIELDS = ('x', 'y', 'variavel', 'operacao')
_VARIABLE_NODES = ('variavel.ler', 'variavel.gravar')
# Faixas das marcas do corpo, como em mark.hpp: along, amount e age de 0 a 1; radius em metros.
MARK_RANGE = dict(along=(0, 1), radius=(.01, .4), amount=(0, 1), age=(0, 1))
# Pino do nó npc.marcar com a faixa do campo da marca.
_MARK_PINS = dict(altura='along', raio='radius', forca='amount', idade='age')
# Um objeto aciona o blueprint de outro: a ação de quem liga e o evento de quem recebe.
_CONNECT, _RECEIVED = 'objeto.ligar', 'objeto.ligado'


def _pins(text, where):
    if text.count('|') != 1:
        raise ValueError(f'Catálogo de blueprints: {where}: pinos mal formados')
    result = []
    for part in text.split('|'):
        pins = {}
        for item in filter(None, part.split(',')):
            match = _PIN.fullmatch(item)
            if match is None or match[1] in pins:
                raise ValueError(f'Catálogo de blueprints: {where}: pino inválido: {item}')
            pins[match[1]] = dict(type=match[2], required=match[3] == '!')
        result.append(pins)
    return result


@cache
def _names(table):
    result = []
    for index, line in enumerate((_TABLES / table).read_text(encoding='utf-8').splitlines(), 1):
        text = line.strip()
        if not text or text.startswith('//'):
            continue
        match = _NAME.fullmatch(text)
        if match is None or match[1] in result:
            raise ValueError(f'{table}: linha {index} inválida')
        result.append(match[1])
    return tuple(result)


def poses():
    """Nomes das poses visíveis dos NPCs, na ordem da tabela única."""
    return _names('poses.inc')


def moods():
    """Nomes das expressões de rosto dos NPCs, na ordem da tabela única."""
    return _names('moods.inc')


def gestures():
    """Gestos das mãos dos NPCs, na ordem da tabela única."""
    return _names('gestures.inc')


def gear():
    """Equipamento que um personagem jogável pode carregar: {id: nome}, na ordem de gear.inc."""
    result = {}
    for index, line in enumerate((_TABLES / 'gear.inc').read_text(encoding='utf-8').splitlines(), 1):
        text = line.strip()
        if not text or text.startswith('//'):
            continue
        match = _GEAR.fullmatch(text)
        if match is None or match[1] in result:
            raise ValueError(f'gear.inc: linha {index} inválida')
        result[match[1]] = match[2]
    return result


@cache
def treatments():
    """Procedimentos de socorro de fábrica, de treatments.inc: {id: {nome, guia, estoque, etapas, segundos}}."""
    result = {}
    for index, line in enumerate((_TABLES / 'treatments.inc').read_text(encoding='utf-8').splitlines(), 1):
        macro, _, rest = line.partition('(')
        if not rest or line.startswith('//'):
            continue
        values = json.loads(f'[{rest.removesuffix(")")}]')
        if macro == 'VENN_CARE':
            name, title, guide, stock = values
            care = result[name] = dict(nome=title, guia=guide, estoque=stock, etapas=[], segundos=[])
        elif macro == 'VENN_CARE_STAGE':
            care['etapas'].append(values[0])
            care['segundos'].append(values[1])
        else:
            raise ValueError(f'treatments.inc: linha {index} inválida')
    return result


def mark_kinds():
    """Tipos de marca no corpo, na ordem da tabela única."""
    return _names('mark_kinds.inc')


def body_parts():
    """Partes do corpo que recebem marca, na ordem da tabela única."""
    return _names('body_parts.inc')


def body_sides():
    """Lados da parte de marca, na ordem da tabela única."""
    return _names('body_sides.inc')


@cache
def action_ids():
    """IDs das ações do jogador, na ordem da tabela única."""
    lines = (_SRC / 'gameplay/case_actions.hpp').read_text(encoding='utf-8').splitlines()
    result = tuple(match[1] for match in map(_ACTION.match, lines) if match)
    if not result:
        raise ValueError('case_actions.hpp: nenhuma ação encontrada')
    return result


def _apply_rule(result, node, pin, rule):
    """Opções ou faixa que VENN_BLUEPRINT_PIN dá a um pino, ou ao campo `operacao`."""
    where = f'Catálogo de blueprints: {node}.{pin}'
    spec = result.get(node)
    if spec is None:
        raise ValueError(f'Catálogo de blueprints: nó inexistente: {node}')
    options = rule.removeprefix('opções: ').split(', ') if rule.startswith('opções: ') else None
    if pin == 'operacao':
        if options is None:
            raise ValueError(f'{where}: esperada a lista de opções')
        spec['operations'] = options
        return
    if pin not in spec['inputs']:
        raise ValueError(f'{where}: pino inexistente')
    if options is not None or rule == 'ações':
        spec['inputs'][pin]['options'] = options or list(action_ids())
        if options is None:
            spec['inputs'][pin]['actions'] = True  # As do projeto, em studio.actions, valem também.
    elif rule == 'texto não vazio' and spec['inputs'][pin]['type'] == 'text':
        spec['inputs'][pin]['nonempty'] = True
    elif match := _RANGE.fullmatch(rule):
        spec['inputs'][pin].update(min=float(match[1]), max=float(match[2]))
    else:
        raise ValueError(f'{where}: regra malformada: {rule}')


@cache
def catalog():
    """Todos os tipos de nós, com título, grupo, pinos e descrição; o resultado é compartilhado.

    O pino com escolha fechada traz `options`, e com ações do jogador, também `actions`; o de número com faixa, `min` e `max`; o nó com campo `operacao`, `operations`."""
    result = {}
    for path in [_CATALOG, *sorted((_CATALOG.parent / 'nodes').glob('*.inc'))]:
        end = 0
        text = '\n'.join('' if line.startswith('//') else line
                         for line in path.read_text(encoding='utf-8').splitlines()).rstrip()
        while end < len(text):
            if match := _RULE.match(text, end):
                end = match.end()
                _apply_rule(result, *match.groups())
                continue
            match = _NODE.match(text, end)
            if match is None:
                line = text.count('\n', 0, len(text) - len(text[end:].lstrip())) + 1
                raise ValueError(f'Catálogo de blueprints: {path.name}: linha {line} inválida')
            end = match.end()
            name, title, group, kind, target, pins, description = match.groups()
            if name in result:
                raise ValueError(f'Catálogo de blueprints: nó repetido: {name}')
            inputs, outputs = _pins(pins, name)
            # Um fluxo pode operar sobre um alvo explícito; não atribui um dono ao grafo como um evento.
            explicit = target in _REFERENCES and any(pin['type'] == target and pin['required'] for pin in inputs.values())
            if (kind == 'value' and target) or (kind == 'action' and not target) or (kind == 'flow' and target and not explicit):
                raise ValueError(f'Catálogo de blueprints: alvo inválido em {name}')
            if sum(pin['type'] == 'exec' for pin in outputs.values()) > 3:
                raise ValueError(f'Catálogo de blueprints: mais de três saídas de execução em {name}')
            result[name] = dict(title=title, group=group, kind=kind, target=target, inputs=inputs, outputs=outputs,
                                description=description)
    result['valor.comparar']['operations'] = list(_OPERATIONS)
    return result


def _object(value, where):
    if not isinstance(value, dict):
        raise ValueError(f'{where}: esperado um objeto')
    return value


def _shape(value, where, required, optional=()):
    fields = _object(value, where).keys()
    if fields - set(required) - set(optional) or set(required) - fields:
        extra = f' (opcionais: {", ".join(optional)})' if optional else ''
        raise ValueError(f"{where}: campos esperados: {', '.join(required)}{extra}")


def _id(value, where):
    if not isinstance(value, str) or not value:
        raise ValueError(f'{where}: esperado um ID não vazio')
    return value


def _number(value, where):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f'{where}: esperado um número')
    if not math.isfinite(value):
        raise ValueError(f'{where}: NaN e infinito não são aceitos')
    return value


def _literal(value, kind, where):
    if kind == 'number':
        return _number(value, where)
    if kind == 'bool' and isinstance(value, bool):
        return value
    if kind == 'text' and isinstance(value, str):
        return value
    raise ValueError(f'{where}: valor incompatível com o tipo {kind}')


def _allowed(spec, value, where, actions=()):
    """Confere o valor contra a faixa ou as opções do pino. `actions`: os IDs das ações do projeto."""
    if spec.get('nonempty') and not value.strip(' \t\r\n'):
        raise ValueError(f'{where} vazio')
    if 'min' in spec and not spec['min'] <= value <= spec['max']:
        raise ValueError(f'{where} fora de {spec["min"]:g} a {spec["max"]:g}')
    options = spec.get('options')
    if options is None or value in options or spec.get('actions') and value in actions:
        return
    if len(options) > 12:
        raise ValueError(f'{where} não aceita "{value}"; veja as opções em blueprint catalog')
    raise ValueError(f'{where} não aceita "{value}"; use {", ".join(options[:-1])} ou {options[-1]}')


def _entity_kind(entities, value, where):
    identifier = _id(value, where)
    house, _, local = identifier.partition('/')
    entity = entities.get(identifier) if house and local else None
    kind = entity.get('kind') if isinstance(entity, dict) else None
    if not isinstance(kind, str):
        raise ValueError(f'{where}: entidade desconhecida: {identifier}')
    return kind


def _pin(value, where):
    text = _id(value, where)
    node, _, pin = text.rpartition('.')
    if not node or not pin:
        raise ValueError(f'{where}: ligação deve ser "nó.pino": {text}')
    return node, pin


def _pin_type(entry, kind, variables):
    return variables[entry['node']['variavel']]['tipo'] if kind == 'variavel' else kind


def _upgrade(graph, where):
    """Converte o formato 1 para o formato 2; o formato 2 volta como está."""
    _object(graph, where)
    if graph.get('formato') == 2:
        return graph
    if 'formato' in graph:
        raise ValueError(f'{where}.formato: versão desconhecida: {graph["formato"]!r}')
    _shape(graph, where, ('nodes', 'edges', 'parameters'))
    if not isinstance(graph['nodes'], list) or not isinstance(graph['edges'], list):
        raise ValueError(f'{where}: nodes e edges devem ser listas')
    types, kinds, nodes = catalog(), {}, []
    for index, node in enumerate(graph['nodes']):
        location = f'{where}.nodes[{index}]'
        _object(node, location)
        name = _id(node.get('type'), f'{location}.type')
        spec = types.get(name)
        if spec is None:
            raise ValueError(f'{location}: tipo de nó desconhecido: {name}')
        if spec['kind'] not in ('event', 'action') or not spec['target']:
            raise ValueError(f'{location}: {name} só existe no formato 2')
        identifier = _id(node.get('id'), f'{location}.id')
        if identifier in kinds:
            raise ValueError(f'{where}, nó {identifier}: ID de nó duplicado')
        kinds[identifier] = spec['kind']
        if spec['kind'] == 'action':
            _shape(node, location, ('id', 'type', 'parameter'))
            pin = next(name for name, pin_spec in spec['inputs'].items() if pin_spec['type'] == spec['target'])
            values = {pin: _id(node['parameter'], f'{location}.parameter')}
        else:
            _shape(node, location, ('id', 'type'))
            values = {}
        nodes.append(dict(id=identifier, type=name, values=values))
    edges = []
    for index, edge in enumerate(graph['edges']):
        location = f'{where}.edges[{index}]'
        if not isinstance(edge, list) or len(edge) != 2:
            raise ValueError(f'{location}: esperados dois IDs de nós [origem, destino]')
        source, destination = _id(edge[0], location), _id(edge[1], location)
        if kinds.get(source) != 'event' or kinds.get(destination) != 'action':
            raise ValueError(f'{where}, nó {source}: a aresta deve ligar um evento a uma ação do mesmo grafo')
        edges.append([f'{source}.saida', f'{destination}.entrada'])
    return dict(formato=2, nodes=nodes, edges=edges, parameters=graph['parameters'], variables={})


def upgrade(d):
    """Autoria com todos os grafos no formato 2; o disco ainda pode guardar o formato 1."""
    return d | {'graphs': {key: _upgrade(value, f'Blueprint {key}') for key, value in d.get('graphs', {}).items()}}


def _graph(graph, where, actions=(), *, check_perception=True):
    """Valida um grafo (formato 1 ou 2) e devolve o formato 2 canônico."""
    graph = _upgrade(graph, where)
    _shape(graph, where, ('formato', 'nodes', 'edges', 'parameters', 'variables'))
    if not isinstance(graph['nodes'], list) or not isinstance(graph['edges'], list):
        raise ValueError(f'{where}: nodes e edges devem ser listas')
    types = catalog()
    parameters = _object(graph['parameters'], f'{where}.parameters')
    for name, kind in parameters.items():
        _id(name, f'{where}.parameters')
        if kind not in _REFERENCES:
            raise ValueError(f'{where}.parameters.{name}: tipo de referência desconhecido: {kind!r}')
    variables = _object(graph['variables'], f'{where}.variables')
    for name, variable in variables.items():
        _id(name, f'{where}.variables')
        location = f'{where}.variables.{name}'
        _shape(variable, location, ('tipo', 'valor', 'ajustavel'), ('escopo',))
        if variable['tipo'] not in _VARIABLE_TYPES:
            raise ValueError(f'{location}: tipo desconhecido: {variable["tipo"]!r}')
        _literal(variable['valor'], variable['tipo'], f'{location}.valor')
        if not isinstance(variable['ajustavel'], bool):
            raise ValueError(f'{location}.ajustavel: esperado verdadeiro ou falso')
        if variable.get('escopo', 'partida') != 'partida':
            raise ValueError(f'{location}.escopo: esperado "partida"')
        if 'escopo' in variable and variable['ajustavel']:
            raise ValueError(f'{location}: variável de partida não pode ser ajustável')

    nodes = {}
    for index, node in enumerate(graph['nodes']):
        location = f'{where}.nodes[{index}]'
        _shape(node, location, ('id', 'type', 'values'), _NODE_FIELDS)
        identifier = _id(node['id'], f'{location}.id')
        name = _id(node['type'], f'{location}.type')
        spec = types.get(name)
        if spec is None:
            raise ValueError(f'{location}: tipo de nó desconhecido: {name}')
        if identifier in nodes:
            raise ValueError(f'{where}, nó {identifier}: ID de nó duplicado')
        here = f'{where}, nó {identifier}'
        for field in ('x', 'y'):
            if field in node:
                _number(node[field], f'{here}.{field}')
        variable = node.get('variavel')
        if name in _VARIABLE_NODES:
            if not isinstance(variable, str) or variable not in variables:
                raise ValueError(f'{here}: variável inexistente: {variable}')
        elif 'variavel' in node:
            raise ValueError(f'{here}: {name} não usa variável')
        if operations := spec.get('operations'):
            if node.get('operacao') not in operations:
                raise ValueError(f'{here}: operação inválida: esperado uma de {" ".join(operations)}')
        elif 'operacao' in node:
            raise ValueError(f'{here}: {name} não tem operação')
        pins = spec['inputs']
        for pin, value in _object(node['values'], f'{here}.values').items():
            if pin not in pins:
                raise ValueError(f'{here}.values: pino inexistente: {pin}')
            kind = pins[pin]['type']
            if kind in ('exec', 'variavel'):
                raise ValueError(f'{here}.values.{pin}: pino {kind} não recebe valor')
            if kind in _REFERENCES:
                # Um alvo é qualquer coisa da cena, então aceita parâmetro de qualquer tipo.
                if not isinstance(value, str) or value not in parameters or kind not in ('alvo', parameters[value]):
                    raise ValueError(f'{here}.values.{pin}: parâmetro inexistente ou de tipo errado: {value}')
                continue
            _literal(value, kind, f'{here}.values.{pin}')
            _allowed(pins[pin], value, f'{here}: {pin}', actions)
            if name == 'npc.animar' and pin == 'pose' and value not in poses():
                raise ValueError(f'{here}: pose inexistente: {value}')
            if name == 'npc.expressao' and pin == 'humor' and value not in moods():
                raise ValueError(f'{here}: expressão inexistente: {value}')
            if name == 'npc.gesto' and pin == 'gesto' and value not in gestures():
                raise ValueError(f'{here}: gesto inexistente: {value}')
            if name == 'npc.movimento' and pin == 'estado' and not value.strip():
                raise ValueError(f'{here}: estado de movimento vazio. Escolha Normal ou um estado do movimento do NPC.')
            if name == 'fluxo.esperar' and pin == 'segundos' and value < 0:
                raise ValueError(f'{here}: espera negativa')
            if name == 'npc.derrubar' and pin == 'forca' and not 0 <= value <= 300:
                raise ValueError(f'{here}: força de queda fora de 0 a 300 N·s')
            if name == 'npc.marcar' and pin == 'tipo' and value not in mark_kinds():
                raise ValueError(f'{here}: tipo de marca inexistente: {value}')
            if name == 'npc.marcar' and pin == 'parte' and value not in body_parts():
                raise ValueError(f'{here}: parte do corpo inexistente: {value}')
            if name == 'npc.marcar' and pin == 'lado' and value not in body_sides():
                raise ValueError(f'{here}: lado do corpo inexistente: {value}')
            if name == 'npc.limpar_marcas' and pin == 'tipo' and value not in mark_kinds():
                raise ValueError(f'{here}: tipo de marca inexistente: {value}')
            if name == 'npc.marcar' and pin in _MARK_PINS:
                low, high = MARK_RANGE[_MARK_PINS[pin]]
                if not low <= value <= high:
                    raise ValueError(f'{here}: {pin} fora de {low:g} a {high:g}')
            if name == 'evento.intervalo' and pin == 'segundos' and value <= 0:
                raise ValueError(f'{here}: intervalo ≤ 0')
        nodes[identifier] = dict(spec=spec, node=node)

    links, pairs, value_sources = {}, set(), {}
    for index, edge in enumerate(graph['edges']):
        location = f'{where}.edges[{index}]'
        if not isinstance(edge, list) or len(edge) != 2:
            raise ValueError(f'{location}: esperados dois pinos [origem, destino]')
        (source, source_pin), (target, target_pin) = _pin(edge[0], location), _pin(edge[1], location)
        for pin_node in (source, target):
            if pin_node not in nodes:
                raise ValueError(f'{where}, nó {pin_node}: nó inexistente')
        outputs, inputs = nodes[source]['spec']['outputs'], nodes[target]['spec']['inputs']
        if source_pin not in outputs:
            raise ValueError(f'{where}, nó {source}: sentido errado: {source_pin} não é saída'
                             if source_pin in nodes[source]['spec']['inputs']
                             else f'{where}, nó {source}: pino inexistente: {source_pin}')
        if target_pin not in inputs:
            raise ValueError(f'{where}, nó {target}: sentido errado: {target_pin} não é entrada'
                             if target_pin in nodes[target]['spec']['outputs']
                             else f'{where}, nó {target}: pino inexistente: {target_pin}')
        source_type = _pin_type(nodes[source], outputs[source_pin]['type'], variables)
        target_type = _pin_type(nodes[target], inputs[target_pin]['type'], variables)
        if 'exec' in (source_type, target_type):
            if source_type != target_type:
                raise ValueError(f'{where}, nó {source}: exec não liga a valor')
        elif source_type != target_type and (source_type != 'alvo' or target_type not in _REFERENCES):
            raise ValueError(f'{where}, nó {target}: tipos incompatíveis: {source_type} não liga a {target_type}')
        key = (source, source_pin, target, target_pin)
        if key in pairs:
            raise ValueError(f'{where}, nó {target}: aresta duplicada')
        pairs.add(key)
        if target_type != 'exec':
            if (target, target_pin) in links:
                raise ValueError(f'{where}, nó {target}: segunda ligação na entrada de valor {target_pin}')
            links[(target, target_pin)] = source
            # O que sai de evento, ação ou fluxo fica guardado: só nó de valor pode dar a volta.
            if nodes[source]['spec']['kind'] == 'value' or source == target:
                value_sources.setdefault(target, []).append(source)

    for identifier, entry in nodes.items():
        def filled(pin):
            return pin in entry['node']['values'] or (identifier, pin) in links

        if entry['node']['type'] == 'animacao.parametro' and filled('numero') == filled('sim'):
            raise ValueError(f'{where}, nó {identifier}: preencha só numero ou só sim')
        for pin, spec in entry['spec']['inputs'].items():
            if spec['required'] and not filled(pin):
                raise ValueError(f'{where}, nó {identifier}: entrada obrigatória vazia: {pin}')

    done = set()

    def visit(identifier, path):
        if identifier in path:
            cycle = [*path[path.index(identifier):], identifier]
            raise ValueError(f'{where}, nó {identifier}: ciclo de valores: {" → ".join(cycle)}')
        if identifier in done:
            return
        for source in value_sources.get(identifier, ()):
            visit(source, [*path, identifier])
        done.add(identifier)

    for identifier in nodes:
        visit(identifier, [])

    if check_perception:
        legacy = [(source, target) for source, target in graph['edges']
                  if source.rpartition('.')[2] == 'alvo'
                  and nodes[source.rpartition('.')[0]]['node']['type'] == 'criatura.percebeu']
        if legacy:
            incoming, outgoing = {}, {}
            for source, target in graph['edges']:
                incoming.setdefault(target, []).append(source)
                outgoing.setdefault(source.rpartition('.')[0], []).append((source, target))
            for source, target in legacy:
                event = source.rpartition('.')[0]
                compare, _, pin = target.rpartition('.')
                node = nodes[compare]['node']
                valid = node['type'] == 'alvo.igual' and pin in ('a', 'b')
                if valid:
                    other = 'b' if pin == 'a' else 'a'
                    other_sources = incoming.get(f'{compare}.{other}', ())
                    valid = ('a' not in node['values'] and 'b' not in node['values']
                             and len(other_sources) == 1)
                    if valid:
                        player, _, player_pin = other_sources[0].rpartition('.')
                        valid = player_pin == 'jogador' and nodes[player]['node']['type'] == 'jogador.quem'
                edges = outgoing.get(compare, ())
                if valid:
                    valid = len(edges) == 1 and edges[0][0] == f'{compare}.resultado'
                if valid:
                    condition, _, condition_pin = edges[0][1].rpartition('.')
                    condition_node = nodes[condition]['node']
                    valid = (condition_pin == 'teste' and condition_node['type'] == 'fluxo.condicao'
                             and 'teste' not in condition_node['values']
                             and incoming.get(f'{condition}.entrada', ()) == [f'{event}.saida'])
                if not valid:
                    raise ValueError(f'{where}: {source} → {target}: o alvo percebido não é uma entidade viva; '
                                     'ligue ponto para posição ou viu_jogador para identidade visual')
    return graph


def _connections(graphs, bindings):
    """Cada objeto ligado precisa ter um blueprint que receba a ligação, sem dar a volta."""
    types = catalog()
    def targets(identifier, received):
        graph, refs = graphs[bindings[identifier]['graph']], bindings[identifier]['refs']
        nodes = {node['id']: node for node in graph['nodes']}
        following = {}
        for source, destination in graph['edges']:
            following.setdefault(source.rpartition('.')[0], []).append(destination.rpartition('.')[0])
        # Tudo o que roda depois do evento conta, mesmo com esperas e condições no meio.
        pending = [key for key, node in nodes.items()
                   if types[node['type']]['kind'] == 'event' and (node['type'] == _RECEIVED) == received]
        reached = dict.fromkeys(pending)
        while pending:
            for key in following.get(pending.pop(), ()):
                if key not in reached:
                    reached[key] = None
                    pending.append(key)
        return list(dict.fromkeys(refs[nodes[key]['values']['objeto']]
                                  for key in reached if nodes[key]['type'] == _CONNECT
                                  and 'objeto' in nodes[key]['values']))  # Por fio, só se sabe durante a partida.

    def follow(identifier, received, path):
        for target in targets(identifier, received):
            where = path[0]
            graph = graphs.get(bindings.get(target, {}).get('graph'))
            if graph is None or all(node['type'] != _RECEIVED for node in graph['nodes']):
                raise ValueError(f'{where}: {target} precisa de um blueprint com o evento {_RECEIVED}')
            if target in path:
                raise ValueError(f"{where}: ligação circular: {' → '.join([*path, target])}")
            follow(target, True, [*path, target])

    for identifier in bindings:
        for received in (False, True):
            follow(identifier, received, [identifier])


def lost_states(d):
    """{(dono, nó): motivo} de cada Mudar movimento que pede um estado que o NPC não tem.

    Não impede abrir a cena: o movimento é do projeto, e outra cena pode ter tirado o estado."""
    motion, npcs = d.get('motion', {}), d.get('npcs', {})
    movements = cast.read()['movements']
    lost = {}
    for owner, binding in d['bindings'].items():
        for node in d['graphs'][binding['graph']]['nodes']:
            values = node['values']
            if node['type'] != 'npc.movimento' or values.get('estado', 'Normal') == 'Normal':
                continue
            npc = binding.get('refs', {}).get(values.get('npc'))
            if npc not in npcs:
                continue
            chosen = next((entry['movement'] for key in (npc, npcs[npc].get('model'))
                           if (entry := motion.get(key)) and entry.get('movement')), None)
            if values['estado'] not in (state['name'] for state in movements.get(chosen, {}).get('states', ())):
                lost[owner, node['id']] = (
                    f'{npcs[npc].get("name") or npc} não tem o movimento {values["estado"]}, pedido no nó {node["id"]}. '
                    'Escolha outro estado no nó, ou crie este no painel Movimento do NPC.')
    return lost


def validate(d, entities, *, check_perception=True):
    """Valida grafos e vínculos contra o mapa de entidades da cena; não altera a autoria."""
    _object(d, 'autoria')
    graphs = _object(d.get('graphs'), 'graphs')
    bindings = _object(d.get('bindings'), 'bindings')
    _object(entities, 'entities')
    types = catalog()
    canonical = {}
    for identifier, graph in graphs.items():
        _id(identifier, 'graphs')
        canonical[identifier] = _graph(graph, f'Blueprint {identifier}', d.get('actions', ()),
                                       check_perception=check_perception)
    shared = {}
    for identifier, graph in canonical.items():
        for name, variable in graph['variables'].items():
            if 'escopo' in variable:
                first, known = shared.setdefault(name, (identifier, variable))
                if (known['tipo'], known['valor']) != (variable['tipo'], variable['valor']):
                    raise ValueError(f'Blueprint {identifier}: a variável de partida {name} difere da de {first}')

    for identifier, binding in bindings.items():
        where = identifier
        _shape(binding, where, ('graph', 'refs'), ('values',))
        graph_name = _id(binding['graph'], f'{where}, blueprint')
        if graph_name not in canonical:
            raise ValueError(f'{where}: grafo desconhecido: {graph_name}')
        graph = canonical[graph_name]
        trigger = _entity_kind(entities, identifier, where)
        if trigger == 'door':
            raise ValueError(f'{where}: uma porta não tem blueprint próprio; use uma regra da cena')
        kinds = [types[node['type']] for node in graph['nodes']]
        events = [spec for spec in kinds if spec['kind'] == 'event']
        targets = {spec['target'] for spec in events if spec['target']}
        if trigger == 'regra' and targets:
            bound = sorted({node['type'] for node, spec in zip(graph['nodes'], kinds)
                            if spec['kind'] == 'event' and spec['target']})
            raise ValueError(f'{where}: uma regra da cena só aceita eventos sem dono; o grafo tem {", ".join(bound)}')
        if not events:
            raise ValueError(f'{where}: o blueprint {graph_name} não tem nó de evento')
        if targets - {trigger}:
            foreign = ' e a '.join(sorted(OWNERS.get(target, target) for target in targets - {trigger}))
            raise ValueError(f'{where}: o blueprint {graph_name} reage a {foreign}, e não a {OWNERS.get(trigger, trigger)}')
        refs = _object(binding['refs'], f'{where}, referências')
        parameters = graph['parameters']
        if refs.keys() != parameters.keys():
            raise ValueError(f'{where}, referências: informe todos e apenas os parâmetros do grafo')
        for parameter, target in parameters.items():
            location = f'{where}, referência {parameter}'
            # Criatura com `casa` segue a regra das outras referências; sem ela, serve a qualquer residência.
            prefix, _, name = _id(refs[parameter], location).partition('/')
            if target == 'alvo' and prefix == 'criatura' and name in d.get('creatures', {}):
                house = identifier.partition('/')[0]
                if d['creatures'][name].get('casa', house) != house:
                    raise ValueError(f'{location}: escolha uma referência da mesma residência')
                continue
            kind = _entity_kind(entities, refs[parameter], location)
            valid = target == 'alvo' or (kind in _LUGAR_KINDS if target == 'lugar' else kind == target)
            if not valid:
                raise ValueError(f'{location}: a referência deve apontar para uma entidade do tipo {target}')
            if refs[parameter].partition('/')[0] != identifier.partition('/')[0]:
                raise ValueError(f'{location}: escolha uma referência da mesma residência')
        values = _object(binding.get('values', {}), f'{where}, ajustes')
        for name, value in values.items():
            variable = graph['variables'].get(name)
            if variable is None or not variable['ajustavel']:
                raise ValueError(f'{where}, ajuste {name}: variável inexistente ou não ajustável')
            _literal(value, variable['tipo'], f'{where}, ajuste {name}')

        npcs = d.get('npcs')
        for node in graph['nodes']:
            if node['type'] != 'npc.falar' or not isinstance(node['values'].get('fala'), str):
                continue
            npc_parameter = node['values'].get('npc')
            if npc_parameter not in parameters or parameters[npc_parameter] != 'npc':
                continue
            npc_id = refs[npc_parameter]
            authored = npcs.get(npc_id) if isinstance(npcs, dict) else None
            if not isinstance(authored, dict):
                continue
            lines = [line for category in authored.get('categories', ())
                     for line in category['lines']]
            lines += authored.get('uncategorized', ())
            query = node['values']['fala']
            matches = [line for line in lines if line.get('id') == query]
            if not matches:
                matches = [line for line in lines if line.get('title') == query]
            if not matches:
                raise ValueError(f'{where}, nó {node["id"]}: fala inexistente para {npc_id}: {query}')
            if len(matches) > 1:
                raise ValueError(f'{where}, nó {node["id"]}: fala ambígua para {npc_id}: {query}')
    _connections(canonical, bindings)


def _input(path):
    if path == '-':
        return json.load(sys.stdin)
    with Path(path).open(encoding='utf-8') as source:
        return json.load(source)


def _query(d, revision, identifier):
    graphs, bindings = d['graphs'], d['bindings']
    if identifier is None:
        return dict(revision=revision, graphs=graphs, bindings=bindings)
    match = {key: binding for key, binding in bindings.items()
             if key == identifier or binding['graph'] == identifier}
    selected = {binding['graph'] for binding in match.values()}
    if identifier in graphs:
        selected.add(identifier)
    if not selected:
        raise ValueError(f'Grafo ou vínculo desconhecido: {identifier}')
    return dict(revision=revision, graphs={key: graphs[key] for key in sorted(selected)}, bindings=match)


def _replace_action(graph, old, new):
    types = catalog()
    if old == new or old not in types or new not in types:
        raise ValueError('--replace exige duas ações distintas com o mesmo tipo de parâmetro')

    def layout(spec):
        return spec['kind'], spec['target'], spec['inputs']

    if types[old]['kind'] != 'action' or layout(types[old]) != layout(types[new]):
        raise ValueError('--replace exige duas ações distintas com o mesmo tipo de parâmetro')
    if not any(node['type'] == old for node in graph['nodes']):
        raise ValueError(f'O grafo não contém a ação {old}')
    return graph | {'nodes': [node | {'type': new} if node['type'] == old else node
                              for node in graph['nodes']]}


def _candidate(d, args):
    identifier = args.id
    if args.text is not None:
        import blueprint_text
        if identifier is not None:
            raise ValueError('--text não aceita --id; declare os IDs no texto')
        text = sys.stdin.read() if args.text == '-' else Path(args.text).read_text(encoding='utf-8')
        changes = blueprint_text.parse(text, catalog(), d['graphs'])
    elif args.changes is not None:
        if identifier is not None:
            raise ValueError('--changes não aceita --id; declare os IDs no lote')
        changes = _object(_input(args.changes), 'changes')
        if changes.keys() - {'graphs', 'bindings'}:
            raise ValueError('--changes aceita somente os mapas graphs e bindings')
        changes = {key: _object(value, f'changes.{key}') for key, value in changes.items()}
        if not any(changes.values()):
            raise ValueError('--changes não contém alterações')
    else:
        identifier = _id(identifier, '--id')
        if args.graph is not None:
            changes = {'graphs': {identifier: _input(args.graph)}}
        elif args.binding is not None:
            changes = {'bindings': {identifier: _input(args.binding)}}
        else:
            if identifier not in d['graphs']:
                raise ValueError(f'Grafo desconhecido: {identifier}')
            changes = {'graphs': {identifier: _replace_action(d['graphs'][identifier], *args.replace)}}
    # Somente os registros indicados são substituídos; os outros dados seguem na proposta.
    return d | {key: d[key] | values for key, values in changes.items()}


def _pairs(items, flag):
    """Lê as repetições NOME=VALOR de --ref ou --set; nome repetido é recusado."""
    result = {}
    for item in items or []:
        name, separator, value = item.partition('=')
        if not separator or not name or not value:
            raise ValueError(f'{flag} exige NOME=VALOR: {item}')
        if name in result:
            raise ValueError(f'{flag} repetido: {name}')
        result[name] = value
    return result


def _typed(entry, name, raw):
    """Converte o texto de --set pelo tipo da variável do pronto; o que não converte segue cru para `insert` recusar."""
    variable = entry['graph']['variables'].get(name)
    kind = variable['tipo'] if variable else 'text'
    if kind == 'number':
        try:
            return float(raw)
        except ValueError:
            return raw
    if kind == 'bool':
        return {'sim': True, 'true': True, 'não': False, 'false': False}.get(raw.lower(), raw)
    return raw


def _from_library(doc, d, args):
    """Insere um blueprint pronto no objeto indicado, sobre o documento já carregado."""
    import authoring
    import library_blueprints
    import studio
    if args.id is not None:
        raise ValueError('--id não vale com --library')
    if args.library.startswith('@'):
        if args.house is None or args.to is not None or args.refs or args.sets:
            raise ValueError(f'O conjunto {args.library} entra com --house CASA, sem --to, --ref nem --set. Tire esses argumentos')
        if args.house not in doc.buildings:
            raise ValueError(f'Casa desconhecida: {args.house}. Use {", ".join(doc.buildings)}')
        studio.arrange(doc, d, args.house, dict(op='blueprint_set', library=args.library))
        return d
    if args.to is None or args.house is not None:
        raise ValueError('--library exige --to ENTIDADE; só um conjunto, como @investigacao-basica, usa --house CASA')
    entry = library_blueprints.load(args.library)
    values = {name: _typed(entry, name, raw) for name, raw in _pairs(args.sets, '--set').items()}
    action = dict(op='blueprint', owner=args.to, library=args.library,
                  refs=_pairs(args.refs, '--ref'), values=values)
    studio.arrange(doc, d, authoring._house_of(doc, args.to), action)
    return d


def _library_read(args):
    import library_blueprints
    shelf = library_blueprints.sets()
    if args.library_command == 'show':
        return next((e for e in shelf if e['id'] == args.id), None) or library_blueprints.load(args.id)
    return [dict(id=e['id'], titulo=e['titulo'], grupo=e['grupo'], dono=e['dono'], descricao=e['descricao'])
            for e in (*shelf, *library_blueprints.all_ready()) if args.group is None or e['grupo'] == args.group]


class _Parser(argparse.ArgumentParser):
    def error(self, message):
        raise ValueError(message)


def _register(commands):
    descriptions = {
        'catalog': 'Listar os tipos de nós.',
        'query': 'Consultar grafos e vínculos.',
        'validate': 'Validar grafos e vínculos da fonte.',
        'preview': 'Preparar uma proposta sem gravar a cena.',
        'apply': 'Aplicar a proposta se a revisão não mudou.',
        'undo': 'Desfazer uma edição.',
        'redo': 'Refazer uma edição.',
    }
    for name, description in descriptions.items():
        command = commands.add_parser(name, description=description, help=description, allow_abbrev=False)
        command.add_argument('--json', action='store_true', help='Emitir JSON para automação.')
        source = command.add_mutually_exclusive_group()
        source.add_argument('--plan', type=Path, help='Planta individual (padrão: a do projeto).')
        source.add_argument('--district', type=Path, help='Arquivo do bairro.')
        if name == 'query':
            command.add_argument('--id', help='ID do grafo ou ID completo da entidade vinculada.')
            command.add_argument('--compact', action='store_true', help='Texto editável para preview --text.')
        elif name == 'preview':
            command.add_argument('--id', help='ID do grafo ou da entidade para --graph, --binding ou --replace.')
            edit = command.add_mutually_exclusive_group(required=True)
            edit.add_argument('--graph', metavar='ARQUIVO', help='Grafo inteiro em JSON; - lê stdin.')
            edit.add_argument('--binding', metavar='ARQUIVO', help='Vínculo {graph, refs} em JSON; - lê stdin.')
            edit.add_argument('--changes', metavar='ARQUIVO', help='Lote {graphs, bindings} em JSON; - lê stdin.')
            edit.add_argument('--text', metavar='ARQUIVO', help='Blueprint em texto compacto; - lê stdin.')
            edit.add_argument('--replace', nargs=2, metavar=('AÇÃO_ANTIGA', 'AÇÃO_NOVA'),
                              help='Trocar o tipo de todas as ações correspondentes no grafo.')
            edit.add_argument('--library', metavar='ID', help='Blueprint pronto da biblioteca, com --to, ou conjunto @nome, com --house.')
            command.add_argument('--to', metavar='ENTIDADE', help='Objeto da casa que recebe o blueprint; com --library.')
            command.add_argument('--house', metavar='CASA', help='Casa que recebe o conjunto; cada pronto entra numa regra nova.')
            command.add_argument('--ref', dest='refs', action='append', metavar='NOME=ID',
                                 help='Referência do blueprint; repetível, com --library.')
            command.add_argument('--set', dest='sets', action='append', metavar='NOME=VALOR',
                                 help='Ajuste do blueprint; repetível, com --library.')
        elif name == 'apply':
            command.add_argument('--proposal', required=True, metavar='ARQUIVO',
                                 help='Saída de preview --json; - lê stdin.')
    library = commands.add_parser('library', description='Biblioteca de blueprints prontos.',
                                  help='Biblioteca de blueprints prontos.', allow_abbrev=False)
    library_commands = library.add_subparsers(dest='library_command', required=True)
    listing = library_commands.add_parser('list', description='Listar os blueprints prontos.',
                                          help='Listar os blueprints prontos.', allow_abbrev=False)
    listing.add_argument('--group', metavar='G', help='Mostrar só os blueprints deste grupo.')
    show = library_commands.add_parser('show', description='Mostrar um blueprint pronto.',
                                       help='Mostrar um blueprint pronto.', allow_abbrev=False)
    show.add_argument('id', metavar='ID', help='ID do blueprint pronto.')
    diff = library_commands.add_parser('diff', description='Comparar uma cópia com o pronto atual.',
                                       help='Comparar uma cópia com o pronto atual.', allow_abbrev=False)
    diff.add_argument('graph', metavar='GRAFO', help='Grafo copiado da biblioteca.')
    source = diff.add_mutually_exclusive_group()
    source.add_argument('--plan', type=Path, help='Planta individual (padrão: a do projeto).')
    source.add_argument('--district', type=Path, help='Arquivo do bairro.')
    for command in (listing, show, diff):
        command.add_argument('--json', action='store_true', help='Emitir JSON para automação.')


def _parser():
    parser = _Parser(prog='./engine/run blueprint', description='Autoria de blueprints sem GPU', allow_abbrev=False)
    commands = parser.add_subparsers(dest='command', required=True)
    _register(commands)
    return parser


def register(commands):
    root = commands.add_parser('blueprint', description='Autoria de blueprints sem GPU',
                               help='Autoria e biblioteca de blueprints', allow_abbrev=False)
    root.set_defaults(handler=execute)
    _register(root.add_subparsers(dest='command', required=True))


def execute(args):
    command = args.command
    if command == 'catalog':
        return catalog()
    if command == 'library' and args.library_command != 'diff':
        return _library_read(args)

    import studio

    neighborhood = args.district is not None
    path = args.district if neighborhood else args.plan or project.PLAN
    if command == 'apply':
        proposal = _object(_input(args.proposal), 'proposal')
        if not isinstance(proposal.get('revision'), str) or not proposal['revision']:
            raise ValueError('proposal: revisão ausente; use a saída de preview --json')
        _object(proposal.get('data'), 'proposal.data')
        return studio.apply(path, neighborhood, proposal)
    if command in ('undo', 'redo'):
        return studio.history(path, neighborhood, redo=command == 'redo')

    d, entities, revision = studio.load(path, neighborhood, check_perception=(command == 'validate'))
    if command == 'query':
        result = _query(d, revision, args.id)
        if args.compact:
            import blueprint_text
            if args.json:
                raise ValueError('--compact e --json são formatos alternativos')
            return blueprint_text.render(upgrade(result))
        return result
    if command == 'validate':
        return dict(valid=True, revision=revision)
    if command == 'library':
        import library_blueprints
        return library_blueprints.compare(d, args.graph)
    if args.library is None:
        if args.to is not None or args.house is not None or args.refs or args.sets:
            raise ValueError('--to, --house, --ref e --set só valem com --library')
        candidate = _candidate(d, args)
    else:
        import editing
        doc = editing.Document(path, neighborhood)
        candidate = _from_library(doc, d, args)
        entities = studio.entities(doc, candidate)  # O conjunto cria as regras dele.
    validate(candidate, entities)
    return studio.preview(path, neighborhood, candidate, revision)


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    try:
        args = _parser().parse_args(argv)
        result = execute(args)
        if isinstance(result, str):
            print(result)
        else:
            print(json.dumps(result, ensure_ascii=False, allow_nan=False, indent=None if args.json else 2))
        return 0
    except (OSError, ValueError) as error:
        message = str(error)
        if '--json' in argv:
            payload = {'error': error.detail if isinstance(error, Invalid) else message}
            print(json.dumps(payload, ensure_ascii=False), file=sys.stderr)
        else:
            print(message, file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
