"""Representação de troca. O grafo visual continua sendo a única fonte da cena."""
import ast
import json
import re


_ALIASES = {'iniciar': 'evento.inicio', 'acionar': 'interruptor.acionado',
            'acender': 'luz.acender', 'apagar': 'luz.apagar', 'alternar': 'luz.alternar'}


def _call(text):
    try:
        call = ast.parse(text, mode='eval').body
    except SyntaxError as exc:
        raise ValueError('esperado nome(argumentos)') from exc
    if not isinstance(call, ast.Call) or call.keywords or not isinstance(call.func, (ast.Name, ast.Attribute)):
        raise ValueError('use nome(argumentos posicionais)')
    args = []
    for arg in call.args:
        if isinstance(arg, ast.Name):
            args.append({'true': True, 'false': False}.get(arg.id, arg.id))
        else:
            value = ast.literal_eval(arg)
            if not isinstance(value, (str, int, float)):
                raise ValueError('esperado nome, texto, número ou booleano')
            args.append(value)
    return ast.unparse(call.func), args


def _put(table, key, value):
    if not isinstance(key, str) or not key or key in table:
        raise ValueError(f'ID inválido ou repetido: {key!r}')
    table[key] = value


def _parts(text):
    match = re.fullmatch(r'([^()]+)\(([^()]*)\)', text)
    if not match:
        raise ValueError('esperado blueprint Nome(parâmetro:tipo)')
    fields = [field.strip() for field in match[2].split(',')] if match[2].strip() else []
    return match[1].strip(), fields


def _node(graph, text, types, event, previous, row):
    name, args = _call(text if '(' in text else text + '()')
    name = _ALIASES.get(name, name)
    spec = types.get(name)
    if not spec or spec['kind'] != ('event' if event else 'action'):
        raise ValueError(f'evento ou ação inválida: {name}')
    pins = [k for k, pin in spec['inputs'].items() if pin['type'] != 'exec']
    if len(args) > len(pins):
        raise ValueError(f'{name}: argumentos demais')
    if not event and (not previous or 'saida' not in types[previous['type']]['outputs']):
        raise ValueError('ação sem evento ou sem saída de execução anterior')
    node = dict(id=f'n{len(graph["nodes"])+1}', type=name, values=dict(zip(pins, args)),
                x=12 if event else previous['x']+280, y=12+row*220)
    if not event:
        graph['edges'].append([previous['id']+'.saida', node['id']+'.entrada'])
    graph['nodes'].append(node)
    return node


def parse(source, types, existing):
    graphs, bindings = {}, {}
    graph = previous = None
    row = -1
    for number, raw in enumerate(source.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith('#'):
            continue
        try:
            op, _, body = line.partition(' ')
            if op in ('blueprint', 'grafo'):
                if op == 'grafo':
                    name, params, variables = json.loads(body)
                else:
                    name, fields = _parts(body)
                    params, variables = {}, {}
                    for field in fields:
                        key, sep, kind = field.partition(':')
                        _put(params, key.strip(), kind.strip() if sep else 'light')
                if not isinstance(params, dict) or not isinstance(variables, dict):
                    raise ValueError('parâmetros e variáveis devem ser mapas')
                graph = dict(formato=2, parameters=params, variables=variables, nodes=[], edges=[])
                _put(graphs, name, graph)
                row, previous = -1, None
            elif op == 'vinculo':
                owner, binding = json.loads(body)
                _put(bindings, owner, binding)
                graph = None
            elif re.match(r'[^()[\]]+?(?:→|->)', line):
                owner, call = re.split(r'→|->', line, maxsplit=1)
                name, refs = _parts(call.strip())
                target = graphs.get(name, existing.get(name))
                if not target:
                    raise ValueError(f'grafo desconhecido: {name}')
                params = target['parameters']
                if len(refs) != len(params):
                    raise ValueError(f'{name}: esperadas {len(params)} referências')
                _put(bindings, owner.strip(), dict(graph=name, refs=dict(zip(params, refs))))
                graph = None
            elif graph is None:
                raise ValueError('declare o blueprint antes dos nós')
            elif op == 'no':
                identifier, kind, values, fields = json.loads(body)
                if not isinstance(fields, dict) or fields.keys() - {'x', 'y', 'variavel', 'operacao'}:
                    raise ValueError('campos de nó inválidos')
                graph['nodes'].append(dict(id=identifier, type=kind, values=values, **fields))
            elif op == 'fio':
                graph['edges'].append(json.loads(body))
            else:
                event = op == 'ao' and body.endswith(':')
                if event:
                    row += 1
                previous = _node(graph, body[:-1] if event else line, types, event, previous, row)
        except (ValueError, TypeError, KeyError) as exc:
            raise ValueError(f'linha {number}: {exc}') from exc
    if not graphs and not bindings:
        raise ValueError('nenhum blueprint ou vínculo')
    return dict(graphs=graphs, bindings=bindings)


def render(selection):
    def record(tag, *values):
        return tag + ' ' + json.dumps(values, ensure_ascii=False, separators=(',', ':'))

    lines = []
    for name, graph in selection['graphs'].items():
        lines.append(record('grafo', name, graph['parameters'], graph['variables']))
        for node in graph['nodes']:
            extra = {k: v for k, v in node.items() if k not in ('id', 'type', 'values')}
            lines.append(record('no', node['id'], node['type'], node['values'], extra))
        lines.extend(record('fio', *edge) for edge in graph['edges'])
    lines.extend(record('vinculo', key, value) for key, value in selection['bindings'].items())
    return '\n'.join(lines)
