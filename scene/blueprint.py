"""Autoria de blueprints com os mesmos tipos de nós do runtime Venn."""
import argparse
from functools import cache
import json
from pathlib import Path
import re
import sys


_CATALOG = Path(__file__).resolve().parents[1] / 'venn' / 'blueprint.inc'
_REGISTRATION = re.compile(
    r'VENN_BLUEPRINT_(EVENT|ACTION)\("([^"]+)",\s*"([^"]+)"(?:,\s*([A-Za-z_]\w*))?\)'
)
# Um objeto aciona o blueprint de outro: a ação de quem liga e o evento de quem recebe.
_CONNECT, _RECEIVED = 'objeto.ligar', 'objeto.ligado'


@cache
def _catalog():
    result = {}
    for index, line in enumerate(_CATALOG.read_text(encoding='utf-8').splitlines(), 1):
        line = line.strip()
        if not line or line.startswith('//'):
            continue
        match = _REGISTRATION.fullmatch(line)
        if match is None:
            raise ValueError(f'Catálogo de blueprints: linha {index} inválida')
        kind, name, target, handler = match.groups()
        if name in result or (kind == 'ACTION') != (handler is not None):
            raise ValueError(f'Catálogo de blueprints: registro inválido de {name}')
        result[name] = dict(kind=kind.lower(), target=target)
    return result


def catalog():
    return {name: spec.copy() for name, spec in _catalog().items()}


def _object(value, where):
    if not isinstance(value, dict):
        raise ValueError(f'{where}: esperado um objeto')
    return value


def _fields(value, where, *fields):
    if _object(value, where).keys() != set(fields):
        raise ValueError(f"{where}: campos esperados: {', '.join(fields)}")


def _id(value, where):
    if not isinstance(value, str) or not value:
        raise ValueError(f'{where}: esperado um ID não vazio')
    return value


def _entity_kind(entities, value, where):
    identifier = _id(value, where)
    house, _, local = identifier.partition('/')
    entity = entities.get(identifier) if house and local else None
    kind = entity.get('kind') if isinstance(entity, dict) else None
    if not isinstance(kind, str):
        raise ValueError(f'{where}: entidade desconhecida: {identifier}')
    return kind


def _validate_graph(graph, where, types, parameter_types):
    _fields(graph, where, 'nodes', 'edges', 'parameters')
    parameters = _object(graph['parameters'], f'{where}.parameters')
    for parameter, kind in parameters.items():
        _id(parameter, f'{where}.parameters')
        if not isinstance(kind, str) or kind not in parameter_types:
            raise ValueError(f'{where}.parameters.{parameter}: tipo de referência desconhecido: {kind!r}')

    if not isinstance(graph['nodes'], list) or not isinstance(graph['edges'], list):
        raise ValueError(f'{where}: nodes e edges devem ser listas')
    nodes, event_targets = {}, set()
    for index, node in enumerate(graph['nodes']):
        location = f'{where}.nodes[{index}]'
        _object(node, location)
        identifier = _id(node.get('id'), f'{location}.id')
        name = _id(node.get('type'), f'{location}.type')
        spec = types.get(name)
        if spec is None:
            raise ValueError(f'{location}: tipo de nó desconhecido: {name}')
        if identifier in nodes:
            raise ValueError(f'{location}: ID de nó duplicado: {identifier}')
        kind, target = spec['kind'], spec['target']
        if kind == 'action':
            _fields(node, location, 'id', 'type', 'parameter')
            parameter = _id(node['parameter'], f'{location}.parameter')
            if parameters.get(parameter) != target:
                raise ValueError(f'{location}: ação exige um parâmetro declarado do tipo {target}: {parameter}')
        else:
            _fields(node, location, 'id', 'type')
            event_targets.add(target)
        nodes[identifier] = kind

    edges = set()
    for index, edge in enumerate(graph['edges']):
        location = f'{where}.edges[{index}]'
        if not isinstance(edge, list) or len(edge) != 2:
            raise ValueError(f'{location}: esperados dois IDs de nós [origem, destino]')
        source = _id(edge[0], location)
        destination = _id(edge[1], location)
        if nodes.get(source) != 'event' or nodes.get(destination) != 'action':
            raise ValueError(f'{location}: a aresta deve ligar um evento a uma ação do mesmo grafo')
        if (source, destination) in edges:
            raise ValueError(f'{location}: aresta duplicada')
        edges.add((source, destination))
    return event_targets


def validate(d, entities):
    """Valida grafos e vínculos contra o mapa de entidades da cena; não altera a autoria."""
    _object(d, 'autoria')
    graphs = _object(d.get('graphs'), 'graphs')
    bindings = _object(d.get('bindings'), 'bindings')
    _object(entities, 'entities')
    types = _catalog()
    parameter_types = {spec['target'] for spec in types.values() if spec['kind'] == 'action'}
    event_targets = {}
    for identifier, graph in graphs.items():
        _id(identifier, 'graphs')
        event_targets[identifier] = _validate_graph(graph, f'graphs.{identifier}', types, parameter_types)

    for identifier, binding in bindings.items():
        where = f'bindings.{identifier}'
        _fields(binding, where, 'graph', 'refs')
        graph = _id(binding['graph'], f'{where}.graph')
        if graph not in graphs:
            raise ValueError(f'{where}: grafo desconhecido: {graph}')
        trigger = _entity_kind(entities, identifier, where)
        if event_targets[graph] != {trigger}:
            raise ValueError(f'{where}: o grafo deve ter eventos e todos devem aceitar {trigger}')
        refs = _object(binding['refs'], f'{where}.refs')
        parameters = graphs[graph]['parameters']
        if refs.keys() != parameters.keys():
            raise ValueError(f'{where}.refs: informe todos e apenas os parâmetros do grafo')
        for parameter, target in parameters.items():
            location = f'{where}.refs.{parameter}'
            if _entity_kind(entities, refs[parameter], location) != target:
                raise ValueError(f'{location}: a referência deve apontar para uma entidade do tipo {target}')
            if refs[parameter].partition('/')[0] != identifier.partition('/')[0]:
                raise ValueError(f'{location}: escolha uma referência da mesma residência')
    _connections(graphs, bindings)


def _connections(graphs, bindings):
    """Cada objeto ligado precisa ter um blueprint que receba a ligação, sem dar a volta."""
    def targets(identifier, received):
        graph, refs = graphs[bindings[identifier]['graph']], bindings[identifier]['refs']
        nodes = {node['id']: node for node in graph['nodes']}
        return [refs[nodes[action]['parameter']] for event, action in graph['edges']
                if (nodes[event]['type'] == _RECEIVED) == received and nodes[action]['type'] == _CONNECT]

    def follow(identifier, received, path):
        for target in targets(identifier, received):
            where = f'bindings.{path[0]}'
            graph = graphs.get(bindings.get(target, {}).get('graph'))
            if graph is None or all(node['type'] != _RECEIVED for node in graph['nodes']):
                raise ValueError(f'{where}: {target} precisa de um blueprint com o evento {_RECEIVED}')
            if target in path:
                raise ValueError(f"{where}: ligação circular: {' → '.join([*path, target])}")
            follow(target, True, [*path, target])

    for identifier in bindings:
        for received in (False, True):
            follow(identifier, received, [identifier])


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
    types = _catalog()
    if (old == new or old not in types or new not in types or
            types[old]['kind'] != 'action' or types[old] != types[new]):
        raise ValueError('--replace exige duas ações distintas com o mesmo tipo de parâmetro')
    if not any(node['type'] == old for node in graph['nodes']):
        raise ValueError(f'O grafo não contém a ação {old}')
    return graph | {'nodes': [node | {'type': new} if node['type'] == old else node
                              for node in graph['nodes']]}


def _candidate(d, args):
    identifier = args.id
    if args.changes is not None:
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


class _Parser(argparse.ArgumentParser):
    def error(self, message):
        raise ValueError(message)


def _parser():
    parser = _Parser(prog='./engine/run blueprint', description='Autoria de blueprints sem GPU', allow_abbrev=False)
    commands = parser.add_subparsers(dest='command', required=True)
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
        source.add_argument('--plan', type=Path, help='Planta individual (padrão: Casa dos Venn).')
        source.add_argument('--district', type=Path, help='Arquivo do bairro.')
        if name == 'query':
            command.add_argument('--id', help='ID do grafo ou ID completo da entidade vinculada.')
        elif name == 'preview':
            command.add_argument('--id', help='ID do grafo ou da entidade para --graph, --binding ou --replace.')
            edit = command.add_mutually_exclusive_group(required=True)
            edit.add_argument('--graph', metavar='ARQUIVO', help='Grafo inteiro em JSON; - lê stdin.')
            edit.add_argument('--binding', metavar='ARQUIVO', help='Vínculo {graph, refs} em JSON; - lê stdin.')
            edit.add_argument('--changes', metavar='ARQUIVO', help='Lote {graphs, bindings} em JSON; - lê stdin.')
            edit.add_argument('--replace', nargs=2, metavar=('AÇÃO_ANTIGA', 'AÇÃO_NOVA'),
                              help='Trocar o tipo de todas as ações correspondentes no grafo.')
        elif name == 'apply':
            command.add_argument('--proposal', required=True, metavar='ARQUIVO',
                                 help='Saída de preview --json; - lê stdin.')
    return parser


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    try:
        args = _parser().parse_args(argv)
        command = args.command
        if command == 'catalog':
            result = catalog()
        else:
            import studio

            neighborhood = args.district is not None
            path = args.district if neighborhood else args.plan or Path(__file__).with_name('plan.json')
            if command == 'apply':
                proposal = _object(_input(args.proposal), 'proposal')
                if not isinstance(proposal.get('revision'), str) or not proposal['revision']:
                    raise ValueError('proposal: revisão ausente; use a saída de preview --json')
                _object(proposal.get('data'), 'proposal.data')
                result = studio.apply(path, neighborhood, proposal)
            elif command in ('undo', 'redo'):
                result = studio.history(path, neighborhood, redo=command == 'redo')
            else:
                d, entities, revision = studio.load(path, neighborhood)
                validate(d, entities)
                if command == 'query':
                    result = _query(d, revision, args.id)
                elif command == 'validate':
                    result = dict(valid=True, revision=revision)
                else:
                    candidate = _candidate(d, args)
                    validate(candidate, entities)
                    result = studio.preview(path, neighborhood, candidate, revision)
        print(json.dumps(result, ensure_ascii=False, allow_nan=False, indent=None if args.json else 2))
        return 0
    except (OSError, ValueError) as error:
        message = str(error)
        print(json.dumps({'error': message}, ensure_ascii=False) if '--json' in argv else f'Blueprint: {message}',
              file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
