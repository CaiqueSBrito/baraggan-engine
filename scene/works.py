"""Consulta arquitetônica e autoria transacional do bairro, sem abrir o editor."""
import argparse
from copy import deepcopy
import json
from pathlib import Path
import shlex
import sys

import blueprint
import construction
import editing
import house
import partitions
from structure import Invalid, RESISTANCE
import studio


SCENE_DIR = Path(__file__).resolve().parent
DEFAULT_DISTRICT = SCENE_DIR / 'district.json'
KITCHEN_HOUSE = 'B'
KITCHEN_ROOM = 'room/cozinha'
KITCHEN_WALL = 'wall/cozinha/south'
KITCHEN_GRAPH = 'quintal-cozinha-B'
KITCHEN_SCENARIO = 'cozinha_quintal'
KITCHEN_BINDING = dict(graph=KITCHEN_GRAPH, refs={'luz': f'{KITCHEN_HOUSE}/{KITCHEN_WALL}/light'})
OPERATIONS = {
    'room': ('name', 'floor', 'rect'),
    'slab': ('id', *construction.SLABS),
    'stairs': ('floor', 'rect'),
    'wall': ('floor', 'a', 'b', 'core', 'bearing', 'thickness', 'height'),
    'pillar': ('floor', 'a', 'b', 'core'),
    'beam': ('floor', 'a', 'b', 'core'),
    'move': ('id', 'a', 'b'),
    'properties': ('id', 'core', 'bearing', 'thickness', 'height'),
    'opening': ('id', 'opening', 'center', 'width', 'reverse'),
    'remove': ('id',),
}


def catalog():
    return dict(unit='m', operations={op: ['op', *fields] for op, fields in OPERATIONS.items()},
                axes=dict(a=['x', 'z'], b=['x', 'z'], rect=['xMin', 'zMin', 'xMax', 'zMax'],
                          center='X em parede no eixo X; Z em parede no eixo Z'),
                types=dict(floor='inteiro a partir de zero', id='ID completo na casa',
                           name='texto não vazio', bearing='booleano', reverse='booleano'),
                cores=list(RESISTANCE), openings={kind: {'minWidth': partitions.minimum_gap_width(kind)}
                                                 if kind in partitions._PARTIAL else {}
                                                 for kind in partitions._GAPS},
                constraints=dict(pillar='a e b são o mesmo ponto', beam='as duas pontas precisam de apoio',
                                 wallHeight='positiva e no máximo 3 m'),
                fittings=dict(door='folha de madeira, ferragens metálicas e interação de giro',
                              switch='placa elétrica arquitetônica e gatilho de blueprint',
                              exteriorLight='arandela da entrada e fonte pontual dinâmica'),
                blueprint=blueprint.catalog())


def _building(doc, root):
    building = doc.buildings.get(root)
    if building is None or building.entities[root].components['classification'] != 'playable':
        raise Invalid(root, 'house', 'casa jogável não encontrada', 'Escolha uma instância jogável do bairro')
    return building


def _focus(building):
    items = building.entities
    room_id, wall_id = (f'{building.id}/{path}' for path in (KITCHEN_ROOM, KITCHEN_WALL))
    room, wall = items.get(room_id), items.get(wall_id)
    if room is None or wall is None or not wall.components.get('exterior') or wall.rooms != (room_id,):
        raise Invalid(wall_id, 'id', 'parede exterior canônica da cozinha não encontrada',
                      'Consulte a planta atual e preserve o ID da cozinha e da sua parede sul')
    related = [part for part in items.values() if part.id.startswith(wall_id+'/')]
    supports = {f'{room_id}/{slab}' for slab in ('floor', 'ceiling')}
    supports.update(wall.components['supports'])
    supports.update(part.id for part in items.values() if wall_id in part.components.get('supports', ()))
    c = wall.components
    axial, line = (0, c['a'][1]) if c['a'][0] != c['b'][0] else (1, c['a'][0])
    for part in items.values():
        p = part.components
        if part.kind != 'pillar' or p['floor'] != c['floor']:
            continue
        if any((abs(box['center'][2-2*axial]-line) < (box['size'][2-2*axial]+c['thickness'])/2 and
                c['a'][axial]-box['size'][2*axial]/2 < box['center'][2*axial] < c['b'][axial]+box['size'][2*axial]/2)
               for box in part.boxes):
            supports.add(part.id)
    return dict(room=room.describe(), wall=wall.describe(),
                openings=[part.describe() for part in related if 'opening' in part.components] +
                         ([wall.describe()] if 'opening' in c else []),
                supports=[items[part].describe() for part in sorted(supports)],
                switches=[part.describe() for part in related if part.kind == 'switch'],
                lights=[part.describe() for part in related if part.kind == 'light'])


def _action(value):
    op = value.get('op') if isinstance(value, dict) else None
    fields = OPERATIONS.get(op) if isinstance(op, str) else None
    if fields is None:
        raise Invalid('works', 'op', 'operação desconhecida', 'Consulte works catalog')
    if value.keys() != {'op', *fields}:
        raise Invalid('works', 'action', f'{op}: campos obrigatórios: op, '+', '.join(fields),
                      'Envie todos e somente os campos da operação')
    for field in ('id', 'name'):
        if field in value and not isinstance(value[field], str):
            raise Invalid('works', field, 'valor não textual', 'Use um texto')
    if 'floor' in value and (type(value['floor']) is not int or value['floor'] < 0):
        raise Invalid('works', 'floor', 'pavimento inválido', 'Use um inteiro a partir de zero')
    return value


def _layout(doc, root):
    return construction.design(construction.source(doc, root)[0])


def _token(doc, expected=None):
    token = studio.revision(doc)
    if expected is not None and expected != token:
        raise Invalid('studio', 'revision', 'revisão mudou', 'Consulte novamente antes de gerar outra prévia')
    return token


def _kitchen(doc, token, center, width):
    root = KITCHEN_HOUSE
    building = _building(doc, root)
    before = _focus(building)
    wall = before['wall']['components']
    existing_door = wall['gapKind'] == 'door'
    wall_id = before['wall']['id']
    trigger = wall_id+'/switch'
    action = dict(op='opening', id=wall_id, opening='door',
                  center=wall['gapCenter'] if center is None else center,
                  width=(wall['gapWidth'] if existing_door else 1.20) if width is None else width,
                  reverse=wall['reverse'] if existing_door else False)
    original = _layout(doc, root)
    layout = construction.edit(original, building, action)
    layout['walls'][KITCHEN_WALL].setdefault('entrySwitchClearance', .24)
    data = deepcopy(studio.contents(doc.data))
    graph = dict(parameters={'luz': 'light'}, nodes=[dict(id='pressed', type='interruptor.acionado'),
                 dict(id='toggle', type='luz.alternar', parameter='luz')], edges=[['pressed', 'toggle']])
    if data['graphs'].get(KITCHEN_GRAPH, graph) != graph:
        raise Invalid(KITCHEN_GRAPH, 'graph', 'ID de grafo já usado', 'Preserve o grafo existente e libere outro ID')
    if data['bindings'].get(trigger, KITCHEN_BINDING) != KITCHEN_BINDING:
        raise Invalid(trigger, 'bindings', 'interruptor já ligado a outro circuito',
                      'Resolva o vínculo existente sem sobrescrever outros circuitos')
    data['graphs'][KITCHEN_GRAPH] = graph
    data['bindings'][trigger] = KITCHEN_BINDING
    if original == layout and data == studio.contents(doc.data):
        raise Invalid(wall_id, 'construction', 'a proposta não altera a entrada', 'Informe outro centro ou largura')
    proposal = doc.preview([], studio=data, token=token, layout=dict(house=root, design=layout))
    source, spec = construction.source(doc, root)
    construction.replace(source, layout)
    plan = house.load(doc.path.parent / spec['plan'], root, spec['position'], data=source,
                      overrides=spec.get('overrides'))
    command = ['python3', 'engine/scene/works_replay.py', '--district', str(doc.path),
               '--output', 'engine/build/dev/works/cozinha_quintal']
    return dict(proposal, action=action, before=before, after=_focus(plan.building),
                circuit=dict(trigger=trigger, binding=KITCHEN_BINDING, graph=graph),
                replay=dict(scenario=KITCHEN_SCENARIO, command=shlex.join(command)))


def _proposal(doc, path):
    value = blueprint._input(path)
    layout = value.get('construction') if isinstance(value, dict) else None
    if (not isinstance(layout, dict) or layout.keys() != {'house', 'design'} or
            not isinstance(layout['house'], str) or not isinstance(layout['design'], dict) or
            value.get('source') != str(doc.path) or value.get('neighborhood') is not True or
            value.get('changes') != [] or not isinstance(value.get('data'), dict)):
        raise Invalid('works', 'proposal', 'proposta arquitetônica inválida ou de outra fonte',
                      'Use o JSON de works preview ou works kitchen para este bairro')
    _building(doc, layout['house'])
    return value


def execute(args):
    command = args.command
    if command == 'catalog':
        return catalog()
    doc = editing.Document(args.district, neighborhood=True)
    if command in ('undo', 'redo'):
        return doc.publish(command)
    if command == 'apply':
        return doc.publish('apply', _proposal(doc, args.proposal))
    if command == 'validate':
        if args.proposal is not None:
            proposal = _proposal(doc, args.proposal)
            report = doc.preview([], studio=proposal['data'], token=proposal.get('revision'), layout=proposal['construction'])
            return dict(report, valid=True)
        studio.validate(doc, studio.contents(doc.data))
        return dict(valid=True, source=str(doc.path), revision=studio.revision(doc))
    token = _token(doc, getattr(args, 'revision', None))
    if command == 'kitchen':
        return _kitchen(doc, token, args.center, args.width)
    building = _building(doc, args.house)
    if command == 'query':
        result = _focus(building)
        data = studio.contents(doc.data)
        wall = result['wall']['id']
        bindings = {name: binding for name, binding in data['bindings'].items()
                    if name.startswith(wall+'/') or any(target.startswith(wall+'/') for target in binding['refs'].values())}
        return dict(result, source=str(doc.path), house=args.house, revision=token,
                    bindings=bindings, graphs={b['graph']: data['graphs'][b['graph']] for b in bindings.values()},
                    options=catalog())
    action = _action(blueprint._input(args.action))
    source = _layout(doc, args.house)
    design = construction.edit(source, building, action)
    if design == source:
        raise Invalid(args.house, 'construction', 'a operação não altera a planta', 'Informe valores diferentes dos atuais')
    return doc.preview([], studio=studio.contents(doc.data), token=token, layout=dict(house=args.house, design=design))


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise Invalid('works', 'arguments', message, 'Consulte ./engine/run works --help')


def _parser():
    parser = Parser(prog='./engine/run works', description='Consultar e editar a arquitetura do bairro', allow_abbrev=False)
    sub = parser.add_subparsers(dest='command', required=True)
    commands = dict(query='Consultar cozinha, parede sul, apoios, vãos e circuito', catalog='Listar operações e parâmetros',
                    preview='Validar operação JSON e gerar proposta sem gravar', kitchen='Propor uma entrada da cozinha de B no quintal',
                    validate='Validar bairro ou proposta', apply='Publicar proposta validando a revisão',
                    undo='Desfazer a última transação', redo='Refazer a última transação desfeita')
    for name, help_text in commands.items():
        action = sub.add_parser(name, help=help_text, allow_abbrev=False)
        action.add_argument('--json', action='store_true', help='Emitir JSON em uma linha')
        if name != 'catalog':
            action.add_argument('--district', type=Path, default=DEFAULT_DISTRICT, help='Arquivo do bairro')
        if name in ('query', 'preview'):
            action.add_argument('--house', default=KITCHEN_HOUSE, help='ID da casa jogável')
        if name in ('preview', 'kitchen'):
            action.add_argument('--revision', help='Exigir a revisão obtida na consulta')
        if name == 'preview':
            action.add_argument('--action', required=True, metavar='ARQUIVO', help='Operação JSON; - lê stdin')
        if name in ('validate', 'apply'):
            action.add_argument('--proposal', required=name == 'apply', metavar='ARQUIVO', help='Proposta JSON; - lê stdin')
        if name == 'kitchen':
            action.add_argument('--center', type=float, help='Centro X local da porta, em metros')
            action.add_argument('--width', type=float, help='Largura nominal da porta, em metros')
    return parser


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    try:
        args = _parser().parse_args(argv)
        print(json.dumps(execute(args), ensure_ascii=False, allow_nan=False, indent=None if args.json else 2))
    except (OSError, ValueError, TypeError, KeyError, OverflowError) as error:
        if not isinstance(error, Invalid):
            error = Invalid('works', 'source', str(error), 'Confira a origem e o formato JSON')
        message = json.dumps(dict(error=error.detail), ensure_ascii=False) if '--json' in argv else str(error)
        print(message, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
