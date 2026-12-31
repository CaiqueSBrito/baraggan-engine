"""Esquema do grafo PCG: catálogo tipado, argumentos, ordem topológica e recusa antes de gerar.

Recusa grafos com ciclos, pinos ausentes/duplicados/desconhecidos, tipos incompatíveis, nós sem ligação à saída,
argumentos fora do contrato e referências quebradas. Não gera pontos nem consulta recursos: isso é do gerador.
"""
import re
from hashlib import blake2s

import terrain_grid
from structure import Invalid, key, number

OWNER = 'pcg'
FORMAT = 1
SEED_MAX = 2 ** 32 - 1
MAX_DEPTH = 32  # Profundidade máxima de nós encadeados e de subgrafos aninhados.
MAX_NODES = 1024
MAX_ATTEMPTS = 32
NOISE = ('perlin', 'simplex', 'worley')
_DIGEST = re.compile(r'[0-9a-f]{20}')
_WORLD_FIELDS = ('format', 'graphs', 'results', 'protected', 'excluded', 'manual')
_GRAPH_FIELDS = ('format', 'seed', 'runtime', 'params', 'nodes', 'links', 'output')
_NODE_FIELDS = ('kind', 'x', 'y', 'args')
_ITEM_FIELDS = ('graph', 'node', 'resource', 'position', 'yaw', 'scale', 'radius', 'solid', 'normal', 'region', 'refs')
MAX_RADIUS = 1000.  # Raio efetivo máximo, em metros.
_MODEL_FIELDS = ('resource', 'weight', 'radius')

# Tipo de saída, pinos obrigatórios (nome -> tipo) e argumentos com valores ilustrativos.
# Os argumentos listados são o conjunto exato aceito; listas que dependem do autor começam vazias e são recusadas
# pela validação até o autor preenchê-las.
CATALOG = {
    'region': dict(output='area', inputs={}, defaults={'rect': [0., 0., 10., 10.]}),
    'volume': dict(output='area', inputs={}, defaults={'rect': [0., 0., 10., 10.]}),
    'path': dict(output='path', inputs={}, defaults={'path': [[0., 0.], [10., 0.]]}),
    'spline': dict(output='path', inputs={}, defaults={'path': [[0., 0.], [10., 0.]]}),
    'mask': dict(output='mask', inputs={}, defaults={'rect': [0., 0., 10., 10.], 'density': 1.}),
    'surface': dict(output='surface', inputs={}, defaults={}),
    'selection': dict(output='points', inputs={}, defaults={'ids': []}),
    'resources': dict(output='models', inputs={}, defaults={'models': []}),
    'grid': dict(output='points', inputs={'area': 'area'}, defaults={'spacing': 2.}),
    'scatter': dict(output='points', inputs={'area': 'area'},
                    defaults={'spacing': 2., 'attempts': 8, 'density': .5}),
    'along': dict(output='points', inputs={'path': 'path'}, defaults={'spacing': 2.}),
    'modules': dict(output='points', inputs={'path': 'path'}, defaults={'length': 2., 'turn': 0.}),
    'density': dict(output='points', inputs={'points': 'points', 'mask': 'mask'}, defaults={}),
    'perlin': dict(output='points', inputs={'points': 'points'}, defaults={'frequency': .1, 'min': 0., 'max': 1.}),
    'simplex': dict(output='points', inputs={'points': 'points'},
                    defaults={'frequency': .1, 'min': 0., 'max': 1.}),
    'worley': dict(output='points', inputs={'points': 'points'}, defaults={'frequency': .1, 'min': 0., 'max': 1.}),
    'altitude': dict(output='points', inputs={'points': 'points', 'surface': 'surface'},
                     defaults={'min': 0., 'max': 10.}),
    'slope': dict(output='points', inputs={'points': 'points', 'surface': 'surface'},
                  defaults={'min': 0., 'max': 45.}),
    'material': dict(output='points', inputs={'points': 'points', 'surface': 'surface'}, defaults={'ids': []}),
    'distance': dict(output='points', inputs={'points': 'points', 'path': 'path'}, defaults={'min': 0., 'max': 10.}),
    'collision': dict(output='points', inputs={'points': 'points'}, defaults={'radius': 1.}),
    'exclude': dict(output='points', inputs={'points': 'points', 'area': 'area'}, defaults={}),
    'project': dict(output='points', inputs={'points': 'points', 'surface': 'surface'}, defaults={}),
    'align': dict(output='points', inputs={'points': 'points', 'surface': 'surface'}, defaults={}),
    'scale': dict(output='points', inputs={'points': 'points'}, defaults={'min': .8, 'max': 1.2}),
    'yaw': dict(output='points', inputs={'points': 'points'}, defaults={'min': 0., 'max': 360.}),
    'choose': dict(output='points', inputs={'points': 'points', 'models': 'models'}, defaults={}),
    'instances': dict(output='objects', inputs={'points': 'points'}, defaults={'solid': False}),
    'set': dict(output='objects', inputs={'points': 'points'}, defaults={'solid': False}),
    'editable': dict(output='objects', inputs={'points': 'points'}, defaults={'solid': False}),
    'subgraph': dict(output='objects', inputs={}, defaults={'graph': '', 'params': {}}),
    'merge': dict(output='objects', inputs={'a': 'objects', 'b': 'objects'}, defaults={}),
}


def identifier(world_id, graph, node, slot):
    """ID estável do item: o digest vem do slot de distribuição, não da ordem de visita nem da posição final."""
    digest = blake2s(slot.encode('utf-8'), digest_size=10).hexdigest()
    return f'pcg/{world_id}/{graph}/{node}/{digest}'


def resolve(args, params):
    """Substitui strings '$nome' pelos valores de params, recursivamente, sem mutar a fonte."""
    if isinstance(args, dict):
        return {name: resolve(value, params) for name, value in args.items()}
    if isinstance(args, list):
        return [resolve(value, params) for value in args]
    if isinstance(args, str) and args.startswith('$'):
        name = args[1:]
        if name not in params:
            raise Invalid(OWNER, 'params', f'parâmetro {name} desconhecido', 'Declare o parâmetro no grafo')
        return params[name]
    return args


def validate(world):
    """Valida world.pcg quando existe; a ausência do campo é o mundo sem geração."""
    pcg = world.get('pcg')
    if pcg is None:
        return
    _exact(pcg, 'pcg', _WORLD_FIELDS)
    if not _is_int(pcg['format'], FORMAT):
        raise Invalid(OWNER, 'format', 'versão do pcg não suportada', f'Use format {FORMAT}')
    world_id = key(world['id'], OWNER, 'id')
    graphs = pcg['graphs']
    validate_graphs(world, graphs)
    nx, nz, extent = _grid(world['grid'])
    dims = (nx, nz)
    _sorted_keys(pcg['results'], 'results')
    _sorted_keys(pcg['manual'], 'manual')
    for ident, item in pcg['results'].items():
        graph, node = _parts(ident, world_id)
        _item(item, dims, extent)
        if (item['graph'], item['node']) != (graph, node):
            raise Invalid(OWNER, 'results', f'item {ident} não bate com o ID', 'Regere o item ou corrija o ID')
        if item['graph'] not in graphs or node not in graphs[graph]['nodes']:
            raise Invalid(OWNER, 'results', f'item {ident} aponta para grafo ou nó inexistente', 'Regere o item')
        if CATALOG[graphs[graph]['nodes'][node]['kind']]['output'] != 'objects':
            raise Invalid(OWNER, 'results', f'item {ident} vem de nó que não produz objetos', 'Regere o item')
    for ident, item in pcg['manual'].items():
        _parts(ident, world_id)
        _item(item, dims, extent)
    results, manual = set(pcg['results']), set(pcg['manual'])
    _ids(pcg['protected'], 'protected')
    _ids(pcg['excluded'], 'excluded')
    orphans = sorted(set(pcg['protected']) - results)
    if orphans:
        raise Invalid(OWNER, 'protected', f'protegido sem resultado: {orphans[0]}', 'Remova a proteção órfã')
    for ident in pcg['excluded']:
        _parts(ident, world_id)
    both = sorted(set(pcg['excluded']) & results)
    if both:
        raise Invalid(OWNER, 'excluded', f'excluído com resultado vivo: {both[0]}', 'Remova o ID de excluídos ou o resultado')
    loose = sorted(manual - set(pcg['excluded']))
    if loose:
        raise Invalid(OWNER, 'manual', f'manual sem exclusão registrada: {loose[0]}', 'Registre o ID em excluded')


def validate_graphs(world, graphs):
    """Valida os grafos contra catálogo, grade e chamadas entre grafos; devolve a ordem de cada um.

    Não depende de world.pcg.results, para que a regeneração valide antes de gerar.
    """
    _nx, _nz, extent = _grid(world['grid'])
    if not isinstance(graphs, dict):
        raise Invalid(OWNER, 'graphs', 'grafos inválidos', 'Use um dict nome -> grafo')
    orders, calls = {}, {}
    for name, graph in graphs.items():
        _name(name, 'graphs')
        orders[name] = order(graph)
    for name, graph in graphs.items():
        calls[name] = set()
        for node_name in orders[name]:
            node = graph['nodes'][node_name]
            args = resolve(node['args'], graph['params'])
            _check_fields(node['kind'], args, extent)
            if node['kind'] == 'subgraph':
                _check_subgraph(args, graphs, calls[name])
    for name in graphs:
        _depth(name, calls, [], {})
    impostors(graphs)
    return orders


def impostors(graphs):
    """Início da troca, em metros por unidade de escala. A declaração vale para o recurso PCG inteiro."""
    result = {}
    for graph in graphs.values():
        for node in graph['nodes'].values():
            if node['kind'] != 'resources':
                continue
            for model in resolve(node['args'], graph['params'])['models']:
                if 'impostor' not in model:
                    continue
                key, start = model['resource'], model['impostor']
                if result.setdefault(key, start) != start:
                    raise Invalid(OWNER, 'impostor', f'distâncias conflitantes para {key}', 'Use uma por recurso')
    return result


def order(graph):
    """Ordem topológica determinística dos nós, upstream primeiro; recusa estrutura, tipos, ciclos e profundidade."""
    _graph_shape(graph)
    nodes, output = graph['nodes'], graph['output']
    if output not in nodes:
        raise Invalid(OWNER, 'output', 'saída inexistente', 'Aponte output para um nó do grafo')
    if CATALOG[nodes[output]['kind']]['output'] != 'objects':
        raise Invalid(OWNER, 'output', 'saída não produz objetos', 'Ligue a saída a um nó de objetos')
    sources = {name: {} for name in nodes}
    for src, dst, pin in graph['links']:
        if src not in nodes or dst not in nodes:
            raise Invalid(OWNER, 'links', 'ligação aponta para nó inexistente', 'Remova ou corrija a ligação')
        spec = CATALOG[nodes[dst]['kind']]['inputs']
        if pin not in spec:
            raise Invalid(OWNER, 'links', f'pino {pin} desconhecido em {dst}', 'Use um pino do tipo do nó')
        if pin in sources[dst]:
            raise Invalid(OWNER, 'links', f'pino {pin} duplicado em {dst}', 'Ligue cada pino uma única vez')
        if CATALOG[nodes[src]['kind']]['output'] != spec[pin]:
            raise Invalid(OWNER, 'links', f'tipo incompatível em {dst}.{pin}', 'Ligue uma saída do mesmo tipo')
        sources[dst][pin] = src
    for name, node in nodes.items():
        missing = [pin for pin in CATALOG[node['kind']]['inputs'] if pin not in sources[name]]
        if missing:
            raise Invalid(OWNER, 'links', f'pino {missing[0]} ausente em {name}', 'Ligue o pino obrigatório')

    state, depth, result = {}, {}, []

    def visit(name):
        mark = state.get(name)
        if mark == 'open':
            raise Invalid(OWNER, 'links', f'ciclo envolvendo {name}', 'Remova a ligação circular')
        if mark == 'done':
            return depth[name]
        state[name] = 'open'
        upstream = [visit(src) for src in sorted(set(sources[name].values()))]
        level = 1 + max(upstream, default=0)
        if level > MAX_DEPTH:
            raise Invalid(OWNER, 'links', f'profundidade acima de {MAX_DEPTH} em {name}', 'Encurte a cadeia de nós')
        state[name] = 'done'
        depth[name] = level
        result.append(name)
        return level

    visit(output)
    unreachable = sorted(set(nodes) - set(result))
    if unreachable:
        raise Invalid(OWNER, 'nodes', f'nó sem ligação à saída: {unreachable[0]}', 'Ligue o nó à saída ou remova-o')
    return result


def _graph_shape(graph):
    _exact(graph, 'graph', _GRAPH_FIELDS)
    if not _is_int(graph['format'], FORMAT):
        raise Invalid(OWNER, 'format', 'versão do grafo não suportada', f'Use format {FORMAT}')
    seed = graph['seed']
    if type(seed) is not int or not 0 <= seed <= SEED_MAX:
        raise Invalid(OWNER, 'seed', 'seed fora de uint32', 'Use um inteiro de 0 a 4294967295')
    if type(graph['runtime']) is not bool:
        raise Invalid(OWNER, 'runtime', 'valor não é booleano', 'Use true ou false')
    if not isinstance(graph['params'], dict):
        raise Invalid(OWNER, 'params', 'parâmetros inválidos', 'Use um dict nome -> número')
    for name, value in graph['params'].items():
        _name(name, 'params')
        number(value, OWNER, 'params')
    nodes = graph['nodes']
    if not isinstance(nodes, dict) or len(nodes) > MAX_NODES:
        raise Invalid(OWNER, 'nodes', f'nós inválidos ou acima de {MAX_NODES}', 'Use um dict com até 1024 nós')
    for name, node in nodes.items():
        _name(name, 'nodes')
        _exact(node, f'nó {name}', _NODE_FIELDS)
        if not isinstance(node['kind'], str) or node['kind'] not in CATALOG:
            raise Invalid(OWNER, 'kind', f'tipo de nó desconhecido em {name}', 'Use um tipo do catálogo')
        number(node['x'], OWNER, 'x')
        number(node['y'], OWNER, 'y')
        if not isinstance(node['args'], dict):
            raise Invalid(OWNER, 'args', f'argumentos inválidos em {name}', 'Use um objeto de argumentos')
    if not isinstance(graph['links'], list):
        raise Invalid(OWNER, 'links', 'ligações inválidas', 'Use uma lista de [origem, destino, pino]')
    for link in graph['links']:
        if not isinstance(link, (list, tuple)) or len(link) != 3 or not all(isinstance(v, str) for v in link):
            raise Invalid(OWNER, 'links', 'ligação malformada', 'Use [origem, destino, pino] com textos')
    if not isinstance(graph['output'], str):
        raise Invalid(OWNER, 'output', 'saída inválida', 'Use o ID de um nó')


def _check_fields(kind, args, extent):
    fields = CATALOG[kind]['defaults']
    missing = [field for field in fields if field not in args]
    extra = [field for field in args if field not in fields]
    if missing or extra:
        raise Invalid(OWNER, 'args', f'{kind}: argumentos inválidos (faltam {missing}, sobram {extra})',
                      f'Use exatamente {", ".join(fields) or "nenhum argumento"}')
    for field, value in args.items():
        _RULES[field](value, field, kind, extent)
    if 'min' in args and 'max' in args and args['min'] > args['max']:
        raise Invalid(OWNER, 'min', f'{kind}: mínimo acima do máximo', 'Use min menor ou igual a max')


def _check_subgraph(args, graphs, calls):
    target = args['graph']
    if target not in graphs:
        raise Invalid(OWNER, 'graph', f'subgrafo {target} inexistente', 'Crie o grafo ou aponte para um existente')
    declared = graphs[target]['params']
    unknown = [name for name in args['params'] if name not in declared]
    if unknown:
        raise Invalid(OWNER, 'params', f'parâmetro {unknown[0]} desconhecido em {target}',
                      'Use um parâmetro declarado no subgrafo')
    calls.add(target)


def _depth(name, calls, stack, memo):
    """Profundidade de chamadas a partir do grafo; repetir um nome na pilha é recursão, direta ou indireta."""
    if name in stack:
        raise Invalid(OWNER, 'graph', f'chamada circular envolvendo {name}', 'Remova a chamada que fecha o ciclo')
    if name in memo:
        return memo[name]
    stack.append(name)
    level = 1 + max((_depth(target, calls, stack, memo) for target in sorted(calls[name])), default=0)
    stack.pop()
    if level > MAX_DEPTH:
        raise Invalid(OWNER, 'graph', f'subgrafos aninhados acima de {MAX_DEPTH}', 'Reduza o aninhamento')
    memo[name] = level
    return level


def _item(item, dims, extent):
    trunk = isinstance(item, dict) and 'trunk' in item
    _exact(item, 'item', (*_ITEM_FIELDS, 'trunk') if trunk else _ITEM_FIELDS)
    _name(item['graph'], 'graph')
    _name(item['node'], 'node')
    _text(item['resource'], 'resource')
    position = _vector(item['position'], 'position')
    _inside(position[0], position[2], position[0], position[2], 'position', extent)
    _real(item['yaw'], 'yaw')
    from editing import MIN_SCALE, MAX_SCALE  # Local: editing carrega este módulo.
    scale = _real(item['scale'], 'scale')
    if not MIN_SCALE <= scale <= MAX_SCALE:
        raise Invalid(OWNER, 'scale', 'escala fora dos limites', f'Use escala entre {MIN_SCALE} e {MAX_SCALE}')
    radius = _real(item['radius'], 'radius')
    if not 0 <= radius <= MAX_RADIUS:
        raise Invalid(OWNER, 'radius', 'raio fora de 0 a 1000 m', 'Use raio entre 0 e 1000 metros')
    if radius*scale > MAX_RADIUS:
        raise Invalid(OWNER, 'radius', 'raio efetivo acima de 1000 m', 'Reduza o raio ou a escala')
    if trunk:
        _trunk(item['trunk'], radius, 'trunk')
    if type(item['solid']) is not bool:
        raise Invalid(OWNER, 'solid', 'valor não é booleano', 'Use true ou false')
    if sum(v * v for v in _vector(item['normal'], 'normal')) == 0:
        raise Invalid(OWNER, 'normal', 'normal nula', 'Use um vetor de direção não nulo')
    region = _cell(item['region'], 'region', dims)
    if not isinstance(item['refs'], list):
        raise Invalid(OWNER, 'refs', 'refs inválidas', 'Use uma lista de [rx, rz]')
    refs = [_cell(ref, 'refs', dims) for ref in item['refs']]
    if len(set(refs)) != len(refs) or region in refs:
        raise Invalid(OWNER, 'refs', 'refs repetidas ou incluem a região dona', 'Liste cada outra região tocada uma vez')


def _trunk(value, radius, field):
    """Raio do tronco na escala 1: o que barra a passagem quando a copa é mais larga. Cabe no raio reservado."""
    if not 0 < _real(value, field) <= radius:
        raise Invalid(OWNER, field, 'raio do tronco inválido', 'Use mais que zero e até o raio do recurso')


def _grid(grid):
    nx, nz = terrain_grid.validate_grid(grid)
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    return nx, nz, (ox, oz, ox + nx * spacing, oz + nz * spacing)


def _parts(ident, world_id):
    prefix = f'pcg/{world_id}/'
    tail = ident[len(prefix):].split('/') if isinstance(ident, str) and ident.startswith(prefix) else []
    if len(tail) != 3 or not _DIGEST.fullmatch(tail[2]):
        raise Invalid(OWNER, 'id', f'ID fora do formato: {ident}', 'Use pcg/<mundo>/<grafo>/<nó>/<digest>')
    return tail[0], tail[1]


def _ids(value, field):
    if not isinstance(value, list) or not all(isinstance(v, str) for v in value):
        raise Invalid(OWNER, field, 'lista de IDs inválida', 'Use uma lista de textos')
    if value != sorted(set(value)):
        raise Invalid(OWNER, field, 'IDs repetidos ou fora de ordem', 'Ordene e remova repetidos')


def _sorted_keys(value, field):
    if not isinstance(value, dict):
        raise Invalid(OWNER, field, 'esperado um dict de IDs', 'Use um dict ID -> item')
    if list(value) != sorted(value):
        raise Invalid(OWNER, field, 'IDs fora de ordem lexicográfica', 'Ordene as chaves')


def _exact(value, field, fields):
    if not isinstance(value, dict):
        raise Invalid(OWNER, field, 'esperado um objeto', f'Use um objeto com {", ".join(fields)}')
    missing = [name for name in fields if name not in value]
    extra = [name for name in value if name not in fields]
    if missing or extra:
        raise Invalid(OWNER, field, f'campos inválidos (faltam {missing}, sobram {extra})',
                      f'Use exatamente {", ".join(fields)}')


def _is_int(value, expected):
    return type(value) is int and value == expected


def _name(value, field):
    key(value, OWNER, field)
    if not value.isascii() or any(c.isspace() for c in value):
        raise Invalid(OWNER, field, 'nome não ASCII ou com espaço', 'Use letras, números, - e _ sem espaços')
    return value


def _text(value, field):
    if not isinstance(value, str) or not value.strip() or value != value.strip():
        raise Invalid(OWNER, field, 'texto vazio ou com espaços nas pontas', 'Use um texto não vazio')
    return value


def _real(value, field):
    return number(value, OWNER, field)


def _vector(value, field, count=3):
    if not isinstance(value, list) or len(value) != count:
        raise Invalid(OWNER, field, 'vetor inválido', f'Use {count} números')
    return [_real(v, field) for v in value]


def _cell(value, field, dims):
    nx, nz = dims
    if not isinstance(value, list) or len(value) != 2 or any(type(v) is not int for v in value):
        raise Invalid(OWNER, field, 'região inválida', 'Use [rx, rz] com inteiros')
    rx, rz = value
    if not (0 <= rx < nx and 0 <= rz < nz):
        raise Invalid(OWNER, field, 'região fora da grade', 'Use índices dentro da grade')
    return rx, rz


def _inside(x0, z0, x1, z1, field, extent):
    ex0, ez0, ex1, ez1 = extent
    if not (ex0 <= x0 and ez0 <= z0 and x1 <= ex1 and z1 <= ez1):
        raise Invalid(OWNER, field, 'ponto fora da grade', 'Mantenha os pontos dentro da grade')


def _rect_rule(value, field, kind, extent):
    if not isinstance(value, list) or len(value) != 4:
        raise Invalid(OWNER, field, 'retângulo inválido', 'Use [x0, z0, x1, z1]')
    x0, z0, x1, z1 = (_real(v, field) for v in value)
    if not (x0 < x1 and z0 < z1):
        raise Invalid(OWNER, field, 'retângulo sem área', 'Use x0 < x1 e z0 < z1')
    _inside(x0, z0, x1, z1, field, extent)


def _path_rule(value, field, kind, extent):
    if not isinstance(value, list) or len(value) < 2:
        raise Invalid(OWNER, field, 'caminho com menos de dois pontos', 'Use pelo menos dois [x, z]')
    for point in value:
        x, z = _vector(point, field, 2)
        _inside(x, z, x, z, field, extent)


def _unit_rule(value, field, kind, extent):
    if not 0. <= _real(value, field) <= 1.:
        raise Invalid(OWNER, field, 'valor fora de 0 a 1', 'Use um valor de 0 a 1')


def _positive_rule(value, field, kind, extent):
    if _real(value, field) <= 0:
        raise Invalid(OWNER, field, 'valor não positivo', 'Use um valor maior que zero')


def _nonnegative_rule(value, field, kind, extent):
    if _real(value, field) < 0:
        raise Invalid(OWNER, field, 'valor negativo', 'Use um valor maior ou igual a zero')


def _bound_rule(value, field, kind, extent):
    if kind in NOISE:
        _unit_rule(value, field, kind, extent)
    else:
        _real(value, field)


def _real_rule(value, field, kind, extent):
    _real(value, field)


def _attempts_rule(value, field, kind, extent):
    if type(value) is not int or not 1 <= value <= MAX_ATTEMPTS:
        raise Invalid(OWNER, field, f'tentativas fora de 1 a {MAX_ATTEMPTS}', 'Use um inteiro nesse intervalo')


def _ids_rule(value, field, kind, extent):
    if not isinstance(value, list):
        raise Invalid(OWNER, field, 'lista de IDs inválida', 'Use uma lista de IDs')
    names = [_name(v, field) for v in value]
    if len(set(names)) != len(names):
        raise Invalid(OWNER, field, 'IDs repetidos', 'Remova repetidos')


def _models_rule(value, field, kind, extent):
    if not isinstance(value, list) or not value:
        raise Invalid(OWNER, field, 'lista de recursos vazia', 'Informe ao menos um recurso')
    for model in value:
        extras = [name for name in ('impostor', 'trunk') if isinstance(model, dict) and name in model]
        _exact(model, field, (*_MODEL_FIELDS, *extras))
        if 'impostor' in extras and not 1 <= _real(model['impostor'], field) <= 100000:
            raise Invalid(OWNER, field, 'distância do impostor inválida', 'Use 1 a 100000 metros')
        _text(model['resource'], field)
        if _real(model['weight'], field) <= 0:
            raise Invalid(OWNER, field, 'peso não positivo', 'Use peso maior que zero')
        if _real(model['radius'], field) < 0:
            raise Invalid(OWNER, field, 'raio negativo', 'Use raio maior ou igual a zero')
        if 'trunk' in extras:
            _trunk(model['trunk'], model['radius'], field)


def _solid_rule(value, field, kind, extent):
    if type(value) is not bool:
        raise Invalid(OWNER, field, 'valor não é booleano', 'Use true ou false')


def _graph_rule(value, field, kind, extent):
    _name(value, field)


def _params_rule(value, field, kind, extent):
    if not isinstance(value, dict):
        raise Invalid(OWNER, field, 'parâmetros inválidos', 'Use um dict nome -> número')
    for name, number_value in value.items():
        _name(name, field)
        _real(number_value, field)


_RULES = {
    'rect': _rect_rule,
    'path': _path_rule,
    'density': _unit_rule,
    'spacing': _positive_rule,
    'length': _positive_rule,
    'turn': _real_rule,
    'attempts': _attempts_rule,
    'frequency': _positive_rule,
    'min': _bound_rule,
    'max': _bound_rule,
    'radius': _nonnegative_rule,
    'ids': _ids_rule,
    'models': _models_rule,
    'solid': _solid_rule,
    'graph': _graph_rule,
    'params': _params_rule,
}
