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
import occurrence
import partitions
import project
import stretch
from structure import Invalid, RESISTANCE
import studio


SCENE_DIR = Path(__file__).resolve().parent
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
    'stretch': ('id', 'line'),
    'properties': ('id', 'core', 'bearing', 'thickness', 'height'),
    'opening': ('id', 'opening', 'center', 'width', 'reverse'),
    'switch': ('id', 'clearance'),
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
    graph = dict(formato=2, parameters={'luz': 'light'}, variables={},
                 nodes=[dict(id='pressed', type='interruptor.acionado', values={}),
                        dict(id='toggle', type='luz.alternar', values={'luz': 'luz'})],
                 edges=[['pressed.saida', 'toggle.entrada']])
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
               '--output', str(project.BUILD / 'dev' / 'works' / 'cozinha_quintal')]
    return dict(proposal, action=action, before=before, after=_focus(plan.building),
                circuit=dict(trigger=trigger, binding=KITCHEN_BINDING, graph=graph),
                replay=dict(scenario=KITCHEN_SCENARIO, command=shlex.join(command)))


def _proposal(doc, path):
    value = blueprint._input(path)
    layout = value.get('construction') if isinstance(value, dict) else None
    if (not isinstance(layout, dict) or layout.keys() != {'house', 'design'} or
            not isinstance(layout['house'], str) or not isinstance(layout['design'], dict) or
            value.get('source') != str(doc.path) or value.get('neighborhood') is not True or not isinstance(value.get('changes'), list) or not isinstance(value.get('data'), dict)):
        raise Invalid('works', 'proposal', 'proposta arquitetônica inválida ou de outra fonte',
                      'Use o JSON de works preview ou works kitchen para este bairro')
    _building(doc, layout['house'])
    return value


def _execute_occurrence(args):
    action = args.occurrence_command
    if action == 'list':
        return occurrence.list_occurrences()
    if action == 'show':
        import occurrence_editing
        result = occurrence.show(args.id)
        result['token'] = occurrence_editing.token({k: v for k, v in result.items() if k != 'arquivos'})
        return result
    if action == 'update':
        import occurrence_editing
        try:
            manifest = blueprint._input(args.manifesto)
        except (OSError, ValueError) as error:
            raise Invalid(f'occurrence/{args.id}', 'manifesto', str(error),
                          'Informe um arquivo JSON válido ou - para entrada padrão.') from error
        desk = occurrence_editing.Desk(project.OCCURRENCES)
        return desk.update(args.id, manifest, args.token)
    if action == 'prepare':
        return occurrence.prepare(args.id, district=args.district)
    if action == 'upgrade':
        import occurrence_rules
        return occurrence_rules.upgrade(args.id, apply=args.apply)
    if action == 'check':
        import occurrence_check  # NumPy só entra neste ramo
        draft = None if args.manifesto is None else occurrence.load_file(args.manifesto, expected_id=args.id)
        return occurrence_check.check(args.id, draft)
    owner = f'occurrence/{args.id}'
    created = occurrence.create(
        args.id,
        casa=args.casa,
        titulo=args.titulo,
        contratante=args.contratante,
        cliente=args.cliente,
        endereco=args.endereco,
        pedido=args.pedido,
        valor=args.valor,
        desconto=args.desconto,
        moeda=args.moeda,
        relogio=occurrence.parse_clock(args.relogio, owner, 'relogio'),
        olho=None if args.olho is None else occurrence.parse_vector(args.olho, owner, 'olho'),
        frente=None if args.frente is None else occurrence.parse_vector(args.frente, owner, 'frente'),
        deposito=None if args.deposito is None else occurrence.parse_vector(args.deposito, owner, 'deposito'),
        sem_deposito=args.sem_deposito,
        disjuntor=None if args.disjuntor is None else occurrence.parse_vector(args.disjuntor, owner, 'disjuntor'),
        sem_disjuntor=args.sem_disjuntor,
        vigilia=None if args.vigilia is None else [
            occurrence.parse_vector(item, owner, f'vigilia[{i}]') for i, item in enumerate(args.vigilia)
        ],
        vestigios=args.vestigio,
        aviso=args.aviso,
        rotulo=args.rotulo,
        regras=args.regra,
        district=args.district,
        casas=args.casa_extra,
        area=None if args.area is None else _area(args.area, owner),
    )
    import occurrence_rules
    return created | occurrence_rules.upgrade(args.id, apply=True)


def _area(text, owner):
    parts = text.split(',')
    try:
        values = [float(part) for part in parts]
    except ValueError:
        values = []
    if len(values) != 4:
        raise Invalid(owner, 'local.area', f'área inválida: {text!r}', 'Use x0,z0,x1,z1 em coordenadas de mundo.')
    return values


def execute(args):
    command = args.command
    if command == 'catalog':
        return catalog()
    if command == 'occurrence':
        return _execute_occurrence(args)
    doc = editing.Document(args.district, neighborhood=True) if args.district else editing.Document(*project.main_place())
    if command in ('undo', 'redo'):
        return doc.publish(command)
    if command == 'apply':
        return doc.publish('apply', _proposal(doc, args.proposal))
    if command == 'validate':
        if args.proposal is not None:
            proposal = _proposal(doc, args.proposal)
            report = doc.preview(proposal['changes'], studio=proposal['data'], token=proposal.get('revision'), layout=proposal['construction'])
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
    data = deepcopy(studio.contents(doc.data))
    if action['op'] == 'remove':
        studio.release_room(data, action['id'])
    moved = [dict(id=key, after=dict(position=position))
             for key, position in stretch.furnish(building, source, design, data).items()]
    return doc.preview(moved, studio=data, token=token, layout=dict(house=args.house, design=design))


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
            action.add_argument('--district', type=Path, default=None, help='Arquivo do bairro')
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
    occ = sub.add_parser('occurrence', help='Gerenciar manifestos de ocorrência', allow_abbrev=False)
    occ_sub = occ.add_subparsers(dest='occurrence_command', required=True)
    occ_list = occ_sub.add_parser('list', help='Listar ocorrências registradas', allow_abbrev=False)
    occ_list.add_argument('--json', action='store_true', help='Emitir JSON em uma linha')
    occ_show = occ_sub.add_parser('show', help='Mostrar manifesto completo de uma ocorrência', allow_abbrev=False)
    occ_show.add_argument('id', help='ID da ocorrência (ex.: caso-01)')
    occ_show.add_argument('--json', action='store_true', help='Emitir JSON em uma linha')
    occ_check = occ_sub.add_parser('check', help='Verificar se a ocorrência pode ser concluída', allow_abbrev=False)
    occ_check.add_argument('id', help='ID da ocorrência (ex.: caso-01)')
    occ_check.add_argument('--manifesto', type=Path, default=None, metavar='ARQUIVO',
                           help='Verificar este rascunho em vez do manifesto gravado')
    occ_check.add_argument('--json', action='store_true', help='Emitir JSON em uma linha')
    occ_prepare = occ_sub.add_parser('prepare', help='Gerar o pacote da ocorrência', allow_abbrev=False)
    occ_prepare.add_argument('id', help='ID da ocorrência')
    occ_prepare.add_argument('--district', type=Path, default=None, help='Arquivo do bairro (padrão: do manifesto)')
    occ_prepare.add_argument('--json', action='store_true', help='Emitir JSON em uma linha')
    occ_upgrade = occ_sub.add_parser('upgrade', help='Pôr as regras que faltam na casa e no manifesto', allow_abbrev=False)
    occ_upgrade.add_argument('id', help='ID da ocorrência (ex.: caso-01)')
    occ_upgrade.add_argument('--apply', action='store_true', help='Gravar; sem isto, só mostra o que falta')
    occ_upgrade.add_argument('--json', action='store_true', help='Emitir JSON em uma linha')
    occ_update = occ_sub.add_parser('update', help='Atualizar manifesto de uma ocorrência existente', allow_abbrev=False)
    occ_update.add_argument('id', help='ID da ocorrência (ex.: caso-02)')
    occ_update.add_argument('--manifesto', required=True, metavar='ARQUIVO',
                            help='Manifesto JSON atualizado; - lê stdin')
    occ_update.add_argument('--token', required=True, help='Token obtido em works occurrence show')
    occ_update.add_argument('--json', action='store_true', help='Emitir JSON em uma linha')
    occ_create = occ_sub.add_parser('create', help='Criar manifesto de ocorrência numa casa ou na área do bairro', allow_abbrev=False)
    occ_create.add_argument('id', help='ID da ocorrência (a-z, 0-9, hífen; até 32 caracteres)')
    occ_create.add_argument('--casa', default=None,
                            help='ID da casa playable no bairro; sem ela a ocorrência usa a área inteira. '
                                 'Num projeto sem bairro, a ocorrência usa a planta principal')
    occ_create.add_argument('--titulo', required=True, help='Título exibido no HUD')
    occ_create.add_argument('--contratante', required=True, help='Nome do contratante')
    occ_create.add_argument('--cliente', required=True, help='Nome do cliente')
    occ_create.add_argument('--endereco', required=True, help='Endereço da ocorrência')
    occ_create.add_argument('--pedido', required=True, help='Descrição do pedido no contrato')
    occ_create.add_argument('--valor', type=int, required=True, help='Valor combinado (inteiro > 0)')
    occ_create.add_argument('--moeda', default=None, help='Moeda escrita depois do valor; sem ela, só o número')
    occ_create.add_argument('--desconto', type=int, default=occurrence.DEFAULT_DISCOUNT, help='Desconto percentual por dano (0..100)')
    occ_create.add_argument('--relogio', default='20:30', help='Horário inicial HH:MM (padrão: 20:30)')
    occ_create.add_argument('--olho', default=None, help='Posição inicial do olho x,y,z (mundo)')
    occ_create.add_argument('--frente', default=None, help='Direção inicial da câmera x,y,z')
    occ_create.add_argument('--deposito', default=None, help='Posição do depósito x,y,z (mundo)')
    occ_create.add_argument('--sem-deposito', action='store_true', help='Ocorrência sem ponto de equipamento (deposito: null)')
    occ_create.add_argument('--disjuntor', default=None, help='Posição do disjuntor x,y,z (mundo)')
    occ_create.add_argument('--sem-disjuntor', action='store_true', help='Sem disjuntor operável (disjuntor: null)')
    occ_create.add_argument('--vigilia', action='append', default=None, help='Ponto de vigília x,y,z (repetível)')
    occ_create.add_argument('--vestigio', action='append', required=True,
                            help='Vestígio no formato id|titulo|nota|x,y,z[|alcance] (repetível)')
    occ_create.add_argument('--aviso', default=None, help='Texto inicial de abertura.aviso')
    occ_create.add_argument('--rotulo', default=None, help='Rótulo da ocorrência no cabeçalho')
    occ_create.add_argument('--regra', action='append', default=[], metavar='ID',
                            help='Regra da cena que vale nesta ocorrência: <casa>/regra/<chave> (repetível)')
    occ_create.add_argument('--casa-extra', action='append', default=[], metavar='ID',
                            help='Outra casa ligada à ocorrência (repetível)')
    occ_create.add_argument('--area', default=None, metavar='X0,Z0,X1,Z1',
                            help='Área de interesse em coordenadas de mundo (use --area=... com valores negativos)')
    occ_create.add_argument('--district', type=Path, default=None, help='Arquivo do bairro')
    occ_create.add_argument('--json', action='store_true', help='Emitir JSON em uma linha')
    return parser


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    try:
        args = _parser().parse_args(argv)
        result = execute(args)
        if args.command == 'occurrence' and args.occurrence_command == 'check':
            import occurrence_check  # NumPy só entra neste ramo
            print(json.dumps(result, ensure_ascii=False, allow_nan=False) if args.json else occurrence_check.format_report(result))
            return 0 if result['ok'] else 1
        print(json.dumps(result, ensure_ascii=False, allow_nan=False, indent=None if args.json else 2))
    except (OSError, ValueError, TypeError, KeyError, OverflowError) as error:
        if not isinstance(error, Invalid):
            error = Invalid('works', 'source', str(error), 'Confira a origem e o formato JSON')
        message = json.dumps(dict(error=error.detail), ensure_ascii=False) if '--json' in argv else str(error)
        print(message, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
