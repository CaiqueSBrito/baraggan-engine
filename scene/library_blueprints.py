"""Biblioteca de blueprints prontos: a engine guarda o modelo; o projeto recebe uma cópia do autor."""
import copy
import json
from pathlib import Path

import blueprint
import project

FOLDER = Path(__file__).resolve().parents[1] / 'blueprints'
SETS = 'conjuntos.json'
_FIELDS = ('formato', 'id', 'versao', 'titulo', 'grupo', 'descricao', 'dono', 'refs', 'dados', 'ajustes', 'graph')
_ORIGIN_FIELDS = ('blueprint', 'versao', 'impressao', 'titulo', 'refs', 'ajustes')
_AJUSTE_OPTIONAL = ('descricao', 'min', 'max', 'unidade')
# Campos que só posicionam o nó na tela; ficam fora da impressão e da comparação.
_POSITION = ('x', 'y')
# Seções do projeto que um pronto pode trazer em `dados`, cada uma {ID: definição}; studio.py as valida.
_DATA_SECTIONS = ('actions', 'items')


def _is_int(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _text(value, where):
    if not isinstance(value, str) or not value.strip():
        raise ValueError(f'{where}: esperado um texto não vazio')
    return value


def _content(node):
    return {key: value for key, value in node.items() if key not in _POSITION}


def _check_refs(refs, where):
    for name, ref in blueprint._object(refs, where).items():
        location = f'{where}.{name}'
        blueprint._shape(ref, location, ('titulo',), ('descricao',))
        _text(ref['titulo'], f'{location}.titulo')
        if 'descricao' in ref:
            _text(ref['descricao'], f'{location}.descricao')


def _check_ajustes(ajustes, where):
    for name, ajuste in blueprint._object(ajustes, where).items():
        location = f'{where}.{name}'
        blueprint._shape(ajuste, location, ('titulo',), _AJUSTE_OPTIONAL)
        _text(ajuste['titulo'], f'{location}.titulo')
        for field in ('descricao', 'unidade'):
            if field in ajuste:
                _text(ajuste[field], f'{location}.{field}')
        for field in ('min', 'max'):
            if field in ajuste:
                blueprint._literal(ajuste[field], 'number', f'{location}.{field}')
        if 'min' in ajuste and 'max' in ajuste and ajuste['min'] >= ajuste['max']:
            raise ValueError(f'{location}: min deve ser menor que max')


def _outside(ajuste, value):
    """Valor fora da faixa do ajuste; sem min nem max, nada fica fora."""
    low, high = ajuste.get('min'), ajuste.get('max')
    return (low is not None and value < low) or (high is not None and value > high)


def _faixa(name, ajuste):
    """Mensagem de faixa do ajuste, no texto que o autor lê."""
    low, high = ajuste.get('min'), ajuste.get('max')
    if low is not None and high is not None:
        faixa = f'de {low:g} a {high:g}'
    elif low is not None:
        faixa = f'de no mínimo {low:g}'
    else:
        faixa = f'de no máximo {high:g}'
    unidade = f' {ajuste["unidade"]}' if 'unidade' in ajuste else ''
    return f'{ajuste["titulo"]} ({name}): use {faixa}{unidade}'


def _check_data(data, where):
    for section, table in blueprint._object(data, where).items():
        if section not in _DATA_SECTIONS:
            raise ValueError(f'{where}: seção desconhecida: {section}')
        for name, definition in blueprint._object(table, f'{where}.{section}').items():
            blueprint._object(definition, f'{where}.{section}.{name}')


def load(identifier):
    """Lê um blueprint pronto da engine e confere o formato antes de usar."""
    if not isinstance(identifier, str) or '/' in identifier or not (FOLDER / f'{identifier}.json').is_file():
        raise ValueError(f'Blueprint pronto desconhecido: {identifier}')
    path = FOLDER / f'{identifier}.json'
    where = f'Blueprint pronto {identifier}'
    entry = json.loads(path.read_text(encoding='utf-8'))
    blueprint._shape(entry, where, _FIELDS)
    if not (_is_int(entry['formato']) and entry['formato'] == 1):
        raise ValueError(f'{where}.formato: esperado 1')
    if entry['id'] != identifier:
        raise ValueError(f'{where}.id: deve ser igual ao nome do arquivo')
    if not _is_int(entry['versao']) or entry['versao'] < 1:
        raise ValueError(f'{where}.versao: esperado um inteiro maior ou igual a 1')
    for field in ('titulo', 'grupo', 'descricao'):
        _text(entry[field], f'{where}.{field}')
    if entry['dono'] not in blueprint.OWNERS:
        raise ValueError(f'{where}.dono: esperado asset, switch, npc ou regra')
    _check_data(entry['dados'], f'{where}.dados')

    graph = blueprint._graph(entry['graph'], f'{where}.graph', entry['dados'].get('actions', ()))
    types = blueprint.catalog()
    for node in graph['nodes']:
        spec = types[node['type']]
        if spec['kind'] == 'event' and spec['target'] and spec['target'] != entry['dono']:
            raise ValueError(f'{where}, nó {node["id"]}: o evento espera {spec["target"]}, '
                             f'mas o dono é {entry["dono"]}')

    _check_refs(entry['refs'], f'{where}.refs')
    if entry['refs'].keys() != graph['parameters'].keys():
        raise ValueError(f'{where}.refs: informe todos e apenas os parâmetros do grafo')

    _check_ajustes(entry['ajustes'], f'{where}.ajustes')
    variables = graph['variables']
    adjustable = {name for name, variable in variables.items() if variable['ajustavel']}
    if entry['ajustes'].keys() != adjustable:
        raise ValueError(f'{where}.ajustes: informe exatamente as variáveis ajustáveis do grafo')
    for name, ajuste in entry['ajustes'].items():
        variable = variables[name]
        if variable['tipo'] != 'number' and ('min' in ajuste or 'max' in ajuste):
            raise ValueError(f'{where}.ajustes.{name}: min e max só valem para variável number')
        if _outside(ajuste, variable['valor']):
            raise ValueError(f'{where}.ajustes.{name}: valor de fábrica fora da faixa')
    return entry


def all_ready():
    """Todos os blueprints prontos, por título."""
    return sorted((load(path.stem) for path in FOLDER.glob('*.json') if path.name != SETS), key=lambda entry: entry['titulo'])


def sets():
    """Conjuntos de prontos que entram de uma vez, um por regra: [{id: '@nome', titulo, descricao, prontos}]."""
    result = []
    overrides = blueprint._object(project.set_overrides(), 'conjuntos.json')
    for name, entry in json.loads((FOLDER / SETS).read_text(encoding='utf-8')).items():
        where = f'Conjunto {name}'
        blueprint._shape(entry, where, ('titulo', 'descricao', 'prontos'), ('valores', 'dados'))
        for field in ('titulo', 'descricao'):
            _text(entry[field], f'{where}.{field}')
        for identifier in entry['prontos']:
            ready = load(identifier)
            if ready['dono'] != 'regra' or ready['refs']:
                raise ValueError(f'{where}: {identifier} precisa de um objeto da cena e não entra num conjunto')
        chosen = entry.get('valores', {})
        for identifier, values in blueprint._object(overrides.get(name, {}), where).items():
            chosen.setdefault(identifier, {}).update(blueprint._object(values, f'{where}.{identifier}'))
        for identifier, values in chosen.items():
            if identifier not in entry['prontos']:
                raise ValueError(f'{where}.valores: {identifier} não está no conjunto')
            _checked(load(identifier), blueprint._object(values, f'{where}.valores.{identifier}'), f'{where}.valores.{identifier}')
        data = entry.get('dados', {})
        _check_data(data, f'{where}.dados')
        # Na forma de um pronto, para as listas do editor e do terminal.
        result.append(dict(id=f'@{name}', titulo=entry['titulo'], grupo='Conjuntos', descricao=entry['descricao'], dono='conjunto',
                           prontos=entry['prontos'], valores=chosen, dados=data))
    return result


def missing(d, root, name):
    """Prontos do conjunto `name` que nenhuma regra da casa `root` usa ainda: [(id, título)]."""
    entry = next((entry for entry in sets() if entry['id'] == name), None)
    if entry is None:
        raise ValueError(f'Conjunto desconhecido: {name}. Use {", ".join(entry["id"] for entry in sets())}')
    origins = d.get('origins', {})
    used = {origins[binding['graph']]['blueprint'] for owner, binding in d['bindings'].items()
            if owner.startswith(f'{root}/regra/') and binding['graph'] in origins}
    found = [(ident, load(ident)['titulo']) for ident in entry['prontos'] if ident not in used]
    if not found:
        raise ValueError(f'{root}: a casa já tem todos os blueprints de {name}')
    return found


def fill(d, data):
    """Põe no projeto as definições de `data`; as que ele já tem ficam como estão."""
    for section, table in data.items():
        if table:
            d[section] = copy.deepcopy(table) | d.get(section, {})


def fingerprint(graph):
    """Impressão do conteúdo sem posições; a mesma conta do C++ (semanticFingerprint)."""
    stripped = graph | {'nodes': [_content(node) for node in graph['nodes']]}
    text = json.dumps(stripped, ensure_ascii=False, sort_keys=True, separators=(',', ':'))
    value = 14695981039346656037
    for byte in text.encode('utf-8'):
        value = ((value ^ byte) * 1099511628211) % 2**64
    return f'{value:016x}'


def _free_name(graphs, title):
    name, number = title, 2
    while name in graphs:
        name, number = f'{title}-{number}', number + 1
    return name


def _checked(entry, values, where):
    """Confere os ajustes contra o pronto e devolve os valores como vão para o projeto."""
    converted = {}
    for name, value in values.items():
        if name not in entry['ajustes']:
            raise ValueError(f'{where}: ajuste desconhecido: {name}')
        ajuste = entry['ajustes'][name]
        kind = entry['graph']['variables'][name]['tipo']
        blueprint._literal(value, kind, f'{ajuste["titulo"]} ({name})')
        if _outside(ajuste, value):
            raise ValueError(_faixa(name, ajuste))
        # Número sempre grava como float: 6 e 6.0 dão os mesmos bytes no arquivo.
        converted[name] = float(value) if kind == 'number' else value
    return converted


def insert(d, items, library, owner, refs, values):
    """Copia um blueprint pronto para o projeto e liga o objeto a ele; tudo é conferido antes de gravar."""
    entry = load(library)
    refs = blueprint._object(refs, 'refs')
    values = blueprint._object(values, 'values')
    entity = items.get(owner)
    kind = entity.get('kind') if isinstance(entity, dict) else None
    if kind is None:
        raise ValueError(f'{owner}: objeto ou regra não encontrado')
    if kind != entry['dono']:
        raise ValueError(f'{owner}: o blueprint pronto "{entry["titulo"]}" reage a {blueprint.OWNERS[entry["dono"]]}')
    for name in refs:
        if name not in entry['refs']:
            raise ValueError(f'{owner}: referência desconhecida: {name}')
    values = _checked(entry, values, owner)
    for section, table in entry['dados'].items():
        for name, definition in table.items():
            if d.get(section, {}).get(name, definition) != definition:
                raise ValueError(f'{owner}: o projeto já define {section}.{name} de outro jeito. '
                                 'Use o blueprint com a sua definição ou troque a dela antes')
    fill(d, entry['dados'])

    impressao = fingerprint(entry['graph'])
    graphs = d['graphs']
    name = next((key for key, origin in d.get('origins', {}).items()
                 if origin['blueprint'] == library and origin['impressao'] == impressao
                 and key in graphs and fingerprint(graphs[key]) == impressao), None)
    reused = name is not None
    if not reused:
        name = _free_name(graphs, entry['titulo'])

    # Só reaproveita os valores do vínculo quando ele já usa esse mesmo grafo.
    previous = d['bindings'].get(owner)
    if previous is None or previous['graph'] != name:
        previous = {}
    binding = {'graph': name, 'refs': previous.get('refs', {}) | refs}
    merged = previous.get('values', {}) | values
    if merged:
        binding['values'] = merged

    if not reused:
        graphs[name] = copy.deepcopy(entry['graph'])
        d.setdefault('origins', {})[name] = dict(blueprint=library, versao=entry['versao'], impressao=impressao,
                                                 titulo=entry['titulo'], refs=entry['refs'],
                                                 ajustes=entry['ajustes'])
    d['bindings'][owner] = binding
    return name


def _check_ranges(bindings, graphs, origins):
    for owner, binding in bindings.items():
        origin = origins.get(binding.get('graph'))
        if origin is None:
            continue
        variables = graphs[binding['graph']].get('variables', {})
        for name, value in binding.get('values', {}).items():
            ajuste = origin['ajustes'].get(name)
            variable = variables.get(name)
            # Variável que o autor tirou da cópia não tem faixa a conferir.
            if ajuste is None or variable is None:
                continue
            if isinstance(value, (int, float)) and not isinstance(value, bool) and _outside(ajuste, value):
                raise ValueError(f'{owner}: {_faixa(name, ajuste)}')


def validate(d):
    """Confere as origens e os valores ajustados contra as faixas do blueprint pronto."""
    origins = blueprint._object(d.get('origins', {}), 'origins')
    graphs = d.get('graphs', {})
    for name, origin in origins.items():
        where = f'origins.{name}'
        if name not in graphs:
            raise ValueError(f'{where}: grafo inexistente')
        blueprint._shape(origin, where, _ORIGIN_FIELDS)
        _text(origin['blueprint'], f'{where}.blueprint')
        if not _is_int(origin['versao']) or origin['versao'] < 1:
            raise ValueError(f'{where}.versao: esperado um inteiro maior ou igual a 1')
        _text(origin['impressao'], f'{where}.impressao')
        _text(origin['titulo'], f'{where}.titulo')
        _check_refs(origin['refs'], f'{where}.refs')
        _check_ajustes(origin['ajustes'], f'{where}.ajustes')
    _check_ranges(blueprint._object(d.get('bindings', {}), 'bindings'), graphs, origins)
    for prefab in d.get('prefabs', {}).values():
        if isinstance(prefab, dict):
            _check_ranges(blueprint._object(prefab.get('bindings', {}), 'prefab.bindings'), graphs, origins)


def _difference(project, ready):
    return {
        'somente_no_projeto': sorted(project.keys() - ready.keys()),
        'somente_no_pronto': sorted(ready.keys() - project.keys()),
        'mudaram': sorted(key for key in project.keys() & ready.keys() if project[key] != ready[key]),
    }


def _edge_difference(project, ready):
    return {
        'somente_no_projeto': [list(edge) for edge in sorted(project - ready)],
        'somente_no_pronto': [list(edge) for edge in sorted(ready - project)],
    }


def compare(d, name):
    """Diferenças entre a cópia do projeto e o blueprint pronto atual da engine."""
    origin = d.get('origins', {}).get(name)
    if origin is None:
        raise ValueError(f'{name} não veio da biblioteca')
    project = d['graphs'][name]
    ready = load(origin['blueprint'])
    ready_graph = ready['graph']
    return dict(
        grafo=name,
        blueprint=origin['blueprint'],
        versao=origin['versao'],
        versao_atual=ready['versao'],
        situacao='original' if fingerprint(project) == origin['impressao'] else 'modificado',
        diferencas=dict(
            nodes=_difference({node['id']: _content(node) for node in project['nodes']},
                              {node['id']: _content(node) for node in ready_graph['nodes']}),
            edges=_edge_difference({tuple(edge) for edge in project['edges']},
                                   {tuple(edge) for edge in ready_graph['edges']}),
            variables=_difference(project['variables'], ready_graph['variables']),
        ),
    )
