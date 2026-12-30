"""API de autoria. O adaptador de terminal não conhece a geometria da planta."""
import argparse
from collections import Counter
from copy import deepcopy
import json
from pathlib import Path
import sys

import cast
import district
import editing
import house
import project
import studio
from structure import Invalid, RESISTANCE, STRUCTURAL
from tutorials import normalize


SOURCES = ('plan', 'district')
FILTERS = ('house', 'room', 'entity', 'resource', 'kind')
CATEGORIES = ('npc', *studio.DEVICE_KINDS)
PROPOSALS = ('preview', 'add', 'duplicate', 'remove', 'dialogue', 'category')
OPTIONS = {
    'plan': ('path', 'Planta individual, como instância A.'),
    'district': ('path', 'Bairro ou mundo; sem fonte explícita usa o mundo do projeto ou, na ausência dele, a planta.'),
    'house': ('id', 'ID da construção.'),
    'room': ('string', 'Nome ou ID do cômodo, incluindo suas paredes compartilhadas.'),
    'entity': ('id', 'ID completo de uma entidade.'),
    'resource': ('string', 'Caminho ou nome do recurso, material ou núcleo estrutural.'),
    'kind': ('enum', 'Tipo da entidade, por exemplo wall ou door.'),
    'json': ('bool', 'Emitir JSON para automação.'),
    'position': ('vec3', 'Posição XYZ em metros, relativa à casa.'),
    'yaw': ('number', 'Rotação em torno de Y, em graus.'),
    'scale': ('number', 'Fator uniforme de escala.'),
    'revision': ('string', 'Revisão da entidade consultada, para detectar alterações desde query.'),
    'changes': ('path', 'Lista JSON de operações {id, after, revision opcional}; - para stdin.'),
    'proposal': ('path', 'Saída de preview --json da mesma fonte; - para stdin.'),
    'name': ('string', 'Nome do objeto ou NPC.'),
    'category': ('enum', 'Categoria: npc, tv, amplificador, gravador ou nenhuma (remove a categoria).'),
    'model': ('id', 'Modelo de personagem do catálogo; exige --category npc.'),
    'lines': ('path', 'Objeto JSON {categories, uncategorized?} com as falas do NPC; - para stdin.'),
    'fields': ('list', 'Campos separados por vírgula: id, name, kind, rooms, components, revision.'),
    'limit': ('int', 'Máximo de entidades; padrão da consulta compacta: 25.'),
    'offset': ('vec3', 'Deslocamento XYZ em metros da cópia em relação ao original.'),
    'skip': ('int', 'Número de resultados a pular, começando em zero; use next_offset.'),
}
COMMANDS = {
    'catalog': ('Listar comandos, componentes, tipos e limites.', (), 'catalog --json'),
    'query': ('Consultar entidades. --name, --fields, --limit e --offset retornam páginas sem dependências.',
              SOURCES+FILTERS+('name', 'fields', 'limit', 'skip'),
              'query --house A --room Cozinha --kind door --fields id,name --limit 10 --json'),
    'validate': ('Validar identidades, vãos, dano e caminhos de sustentação.', SOURCES,
                 'validate --json'),
    'preview': ('Validar transformações sem gravar.', SOURCES+('entity', 'position', 'yaw', 'scale', 'revision', 'changes'),
                'preview --entity A/room/sala/asset/coffee --yaw 15 --json'),
    'apply': ('Salvar uma prévia inteira sob controle de revisão.', SOURCES+('proposal',), 'apply --proposal -'),
    'undo': ('Desfazer a última alteração salva.', SOURCES, 'undo'),
    'redo': ('Refazer a última alteração desfeita.', SOURCES, 'redo'),
    'add': ('Propor objeto ou NPC em uma casa, sem gravar.', SOURCES+('house', 'name', 'category', 'position', 'yaw', 'model', 'revision'),
            'add --house A --category npc --name Visitante --position 1 0 2 --yaw 90 --json'),
    'duplicate': ('Propor cópia de um objeto ou NPC, sem gravar.', SOURCES+('entity', 'offset', 'revision'),
                  'duplicate --entity A/room/sala/asset/coffee --offset 0.5 0 0 --json'),
    'remove': ('Propor remoção de objeto, NPC ou modelo da casa, sem gravar.', SOURCES+('entity', 'revision'),
               'remove --entity A/room/sala/asset/coffee --json'),
    'dialogue': ('Consultar ou propor as falas de um NPC, sem gravar.', SOURCES+('entity', 'lines', 'revision'),
                 'dialogue --entity ID_DO_NPC --lines falas.json --json'),
    'category': ('Propor troca de categoria de objeto, NPC ou aparelho, sem gravar. Tirar um NPC da categoria apaga suas falas; undo as recupera.', SOURCES+('entity', 'category', 'revision'),
                 'category --entity A/object/objeto-001 --category npc --json'),
}
KINDS = sorted(STRUCTURAL.keys() | {'building', 'foundation', 'room', 'asset', 'fixtures', 'switch', 'outlet',
                                    'passage', 'arch', 'light'})
COMPONENTS = {
    'classification': {'type': 'enum', 'values': ['playable', 'scenery', 'street']},
    'name': {'type': 'string'},
    'position': {'type': 'vec3', 'unit': 'm', 'axes': 'XYZ'},
    'rect': {'type': 'vec4', 'unit': 'm', 'axes': 'x0 z0 x1 z1 (stairs: x0 x1 z0 z1)'},
    'floor': {'type': 'int', 'min': 0, 'max': 1},
    'resource': {'type': 'path'},
    'scale': {'type': 'number', 'min': editing.MIN_SCALE, 'max': editing.MAX_SCALE},
    'yaw': {'type': 'number', 'unit': 'deg', 'min': -editing.MAX_YAW, 'max': editing.MAX_YAW},
    'role': {'type': 'string|null'},
    'mesh': {'type': 'object', 'fields': {'bounds': 'XYZ[min,max] m', 'materials': 'string[]', 'boxes': 'int'}},
    'collider': {'type': 'enum', 'values': sorted(set(STRUCTURAL.values()) | {'footprint', 'compound', 'none'})},
    'supports': {'type': 'id[]', 'minItems': 1},
    'bearing': {'type': 'bool'},
    'exterior': {'type': 'bool'},
    'damage': {'type': 'object', 'fields': {'core': list(RESISTANCE), 'hits': 'array'}},
    'thickness': {'type': 'number', 'unit': 'm', 'exclusiveMin': 0},
    'opening': {'type': 'object', 'fields': {'center': 'vec3 m', 'size': 'vec3 m'}},
    'parts': {'type': 'map', 'values': 'material'},
    'mount': {'type': 'id'},
    'offset': {'type': 'vec3', 'unit': 'm', 'axes': 'XYZ'},
    'interaction': {'type': 'enum', 'values': ['swing']},
    'latch_side': {'type': 'int', 'values': [-1, 1]},
    'power': {'type': 'number', 'min': 0},
    'radius': {'type': 'number', 'unit': 'm', 'exclusiveMin': 0},
    'angle': {'type': 'number', 'unit': 'deg', 'min': -45, 'max': 45},
    'path': {'type': 'vec2[]', 'unit': 'm', 'minItems': 2, 'maxItems': 32, 'axes': 'XZ relative to position'},
}


def _catalog():
    return dict(commands={name: dict(description=text, options=[*args, 'json'], example='./engine/run scene '+example)
                          for name, (text, args, example) in COMMANDS.items()},
                options={name: dict(type=t, description=help_) for name, (t, help_) in OPTIONS.items()},
                exclusive=[SOURCES], kinds=KINDS, components=COMPONENTS, structural=STRUCTURAL,
                editable={'asset': list(house.TRANSFORM)},
                resistance=dict(fields=['cavity', 'breach', 'failure'], unit='PD', profiles=RESISTANCE))


def _summary(buildings):
    report = []
    for building in buildings.values():
        items = building.entities
        counts = Counter(e.kind for e in items.values())
        report.append(dict(id=building.id, classification=items[building.id].components['classification'],
                           entities=len(items), rooms=counts['room'], damage=sum('damage' in e.components for e in items.values()),
                           supports=sum(len(e.components.get('supports', ())) for e in items.values())))
    return dict(buildings=report, counts=dict(Counter(b['classification'] for b in report)))


def _links(entity):
    yield from entity.rooms
    yield from entity.components.get('supports', ())
    if 'mount' in entity.components:
        yield entity.components['mount']
    for box in entity.boxes:
        if 'mount' in box:
            yield box['mount']


def _uses(entity, resource):
    ref = entity.components.get('resource')
    return (ref and resource in (ref, Path(ref).name) or
            entity.components.get('damage', {}).get('core') == resource or
            resource in entity.components.get('parts', {}).values() or
            any(box['material'] == resource for box in entity.boxes))


def _name(item):
    return item.components.get('name') or item.id.rsplit('/', 1)[-1]


def _matches(building, house, room, entity, resource, kind, name, roots_only):
    if house and house != building.id:
        return
    items = building.entities
    rooms = {r.id for r in items.values() if r.kind == 'room' and room in
             (r.id, r.id.split('/')[-1], r.components['name'])} if room else set()
    for item in items.values():
        if roots_only and item.kind != 'building':
            continue
        if entity and entity != item.id or kind and kind != item.kind:
            continue
        if room and item.id not in rooms and rooms.isdisjoint(item.rooms):
            continue
        if resource and not _uses(item, resource):
            continue
        if name is not None and name not in normalize(_name(item)) and name not in normalize(item.id):
            continue
        yield item


def _page(buildings, *, house=None, room=None, entity=None, resource=None, kind=None,
          name=None, fields='id,name,kind', limit=25, skip=0):
    fields = tuple(part.strip() for part in fields.split(','))
    allowed = ('id', 'name', 'kind', 'rooms', 'components', 'revision')
    if set(fields) - set(allowed) or len(fields) != len(set(fields)):
        raise Invalid('query', 'fields', 'campos inválidos ou repetidos', f'Use {", ".join(allowed)}')
    if type(limit) is not int or limit < 1:
        raise Invalid('query', 'limit', 'limite inválido', 'Use um inteiro positivo')
    if type(skip) is not int or skip < 0:
        raise Invalid('query', 'offset', 'deslocamento inválido', 'Use um inteiro a partir de zero')
    if name is not None:
        name = normalize(name.strip())
        if not name:
            raise Invalid('query', 'name', 'busca vazia', 'Informe parte do nome ou ID')
    matches = []
    for building in buildings.values():
        matches.extend((item.id, building, item)
                       for item in _matches(building, house, room, entity, resource, kind, name, False))
    matches.sort(key=lambda match: match[0])
    rows = []
    for _, building, item in matches[skip:skip + limit]:
        row = {}
        for field in fields:
            if field == 'name':
                row[field] = _name(item)
            elif field == 'components':
                row[field] = item.describe()['components']
            elif field == 'revision':
                row[field] = editing.revision(building, item) if item.kind == 'asset' else None
            else:
                row[field] = getattr(item, field)
        rows.append(row)
    return dict(entities=rows, total=len(matches), offset=skip,
                next_offset=skip + limit if skip + limit < len(matches) else None)


def select(buildings, *, house=None, room=None, entity=None, resource=None, kind=None):
    selected, dependencies = [], []
    roots_only = not any((house, room, entity, resource, kind))
    for building in buildings.values():
        items = building.entities
        matches = set()
        for item in _matches(building, house, room, entity, resource, kind, None, roots_only):
            matches.add(item.id)
            selected.append(item.describe())
            if item.kind == 'asset':
                selected[-1]['revision'] = editing.revision(building, item)
        if not matches:
            continue
        # Dependentes diretos (inclusive os vãos) e cadeia de apoios. Não expandir os irmãos.
        refs = {building.id}
        refs.update(e.id for e in items.values() if not matches.isdisjoint(_links(e)))
        pending = list(matches)
        visited = set()
        while pending:
            current = pending.pop()
            if current not in visited:
                visited.add(current)
                pending.extend(_links(items[current]))
        for ref in sorted((refs | visited) - matches):
            e = items[ref]
            fields = ('supports', 'mount', 'name', 'position', 'classification', 'resource', 'opening', 'bearing')
            dependencies.append(dict(id=ref, kind=e.kind, **{k: e.components[k] for k in fields if k in e.components}))
    if not selected:
        raise Invalid(entity or house or 'query', 'filter', 'seleção vazia', 'Consulte os IDs e tipos disponíveis')
    return dict(entities=selected, dependencies=dependencies)


def _input(value):
    if isinstance(value, (dict, list)):
        return value
    return json.load(sys.stdin) if value == '-' else house.read_json(Path(value))


def _edits(options):
    if 'changes' in options:
        changes = _input(options['changes'])
        if len(options) != 1 or not isinstance(changes, list):
            raise Invalid('scene', 'changes', 'lote inválido', 'Use somente --changes com uma lista de operações')
        return changes
    if 'entity' not in options:
        raise Invalid('scene', 'entity', 'alvo ausente', 'Indique --entity ou --changes')
    edit = dict(id=options.pop('entity'), after=options)
    if 'revision' in options:
        edit['revision'] = options.pop('revision')
    return [edit]


def execute(command, **options):
    """Única entrada das operações de autoria; argumentos são os nomes publicados por catalog."""
    if command not in COMMANDS or options.keys() - set(COMMANDS[command][1]):
        raise Invalid('scene', 'command', 'comando ou opção desconhecida', 'Consulte scene catalog')
    result = dict(format=district.FORMAT, command=command, units={'length': 'm', 'angle': 'deg'})
    if command == 'catalog':
        return result | _catalog()
    source = options.pop('district', None)
    plan = options.pop('plan', None)
    if source is not None and plan is not None:
        raise Invalid('scene', 'source', 'duas fontes de dados', 'Use plan ou district')
    if source is None and plan is None:
        source = project.world_path()
    document = editing.Document(source if source is not None else plan or project.PLAN, source is not None)
    if command in ('add', 'duplicate', 'remove', 'dialogue', 'category'):
        return result | _draft(command, document, options)
    if command == 'query':
        query = _page if options.keys() & {'name', 'fields', 'limit', 'skip'} else select
        return result | query(document.buildings, **options)
    if command == 'validate':
        return result | _summary(document.buildings)
    if command == 'preview':
        return result | document.preview(_edits(options))
    if command == 'apply' and 'proposal' not in options:
        raise Invalid('scene', 'proposal', 'prévia ausente', 'Informe --proposal arquivo ou --proposal -')
    return result | document.publish(command, _input(options['proposal']) if command == 'apply' else None)


_DRAFT_FIX = 'Consulte query ou dialogue, corrija o valor e gere outra prévia'


def _draft(command, document, options):
    """Monta a proposta sobre cópia da planta. Só `apply` grava, com a revisão consultada."""
    data = deepcopy(studio.contents(document.data))
    token = studio.revision(document)
    if options.get('revision') not in (None, token):
        raise Invalid('studio', 'revision', 'revisão mudou', 'Consulte novamente antes de gerar outra prévia')
    if command in ('duplicate', 'remove', 'dialogue', 'category') and 'entity' not in options:
        raise Invalid('scene', 'entity', 'alvo ausente', 'Informe --entity ID')
    subject = options.get('entity', options.get('house', 'studio'))
    if command == 'add':
        created = _add(document, data, options)
    elif command == 'dialogue':
        if 'lines' not in options:
            npc = _npc(data, subject)
            return dict(npc=subject, revision=token, **{k: npc[k] for k in ('categories', 'uncategorized') if k in npc})
        created = _dialogue(data, options)
    else:
        root = _house_of(document, subject)
        action = dict(op=command, id=subject)
        if command == 'duplicate':
            action['offset'] = options.get('offset', [0.0, 0.0, 0.0])
        elif command == 'category':
            action['category'] = category_value(subject, options)
        created = _arrange(document, data, root, action, subject, 'entity')
    report = _preview(document, data, token, subject)
    report['created'] = created
    return report


def _add(document, data, options):
    if 'house' not in options:
        raise Invalid('scene', 'house', 'casa ausente', 'Informe --house ID')
    root = options['house']
    if root not in document.buildings:
        raise Invalid(root, 'house', 'casa inexistente', 'Consulte query sem filtros para ver as casas')
    for field, cause in (('name', 'Informe --name NOME'), ('position', 'Informe --position X Y Z'),
                         ('yaw', 'Informe --yaw GRAUS')):
        if field not in options:
            raise Invalid(root, field, 'campo ausente', cause)
    category, model = options.get('category', ''), options.get('model')
    if model is not None and category != 'npc':
        raise Invalid(root, 'model', 'modelo só se aplica a NPC', 'Informe --category npc ou remova --model')
    if model is not None:
        _check_model(model)
    action = dict(op='create_object', name=options.get('name'), position=options['position'],
                  yaw=options['yaw'])
    created = _arrange(document, data, root, action, root, 'object')
    if category:
        # Trocar para NPC gera novo ID; aparelho mantém o ID do objeto e studio devolve [].
        action = dict(op='category', id=created[0], category=category)
        created = _arrange(document, data, root, action, created[0], 'category') or created
    if model is not None:
        # studio.arrange não tem operação de modelo: o campo é gravado aqui e validado por studio no preview.
        data['npcs'][created[0]]['model'] = model
    return created


def _check_model(model):
    try:
        catalog = cast.read()
    except ValueError as error:
        raise Invalid(model, 'model', str(error), 'Corrija o elenco.json do projeto') from error
    # Fichas de criatura usam 'species' e não são modelo de NPC: só personagem e corpo jogável.
    bodies = {item['id'] for item in catalog['extras'] if item.get('kind') == 'player'}
    if model not in {item['id'] for item in catalog['characters']} | bodies:
        raise Invalid(model, 'model', 'modelo ausente do catálogo de personagens',
                      'Use um id definido no elenco.json do projeto')


def category_value(entity, options):
    # 'nenhuma' tira a categoria; studio recebe '' para objeto sem categoria.
    if 'category' not in options:
        raise Invalid(entity, 'category', 'categoria ausente', 'Informe --category npc|tv|amplificador|gravador|nenhuma')
    return '' if options['category'] == 'nenhuma' else options['category']


def _npc(data, entity):
    npcs = data.get('npcs')
    if not isinstance(npcs, dict) or entity not in npcs:
        raise Invalid(entity, 'entity', 'NPC inexistente ou entidade que não é NPC',
                      'Use o ID completo de um NPC, no formato CASA/npc/NOME')
    return npcs[entity]


def _dialogue(data, options):
    entity = options['entity']
    npc = _npc(data, entity)
    lines = _input(options['lines'])
    if not isinstance(lines, dict) or 'categories' not in lines or lines.keys() - {'categories', 'uncategorized'}:
        raise Invalid(entity, 'lines', 'formato de falas inválido',
                      'Envie um objeto com categories e, opcional, uncategorized')
    npc['categories'] = lines['categories']
    if 'uncategorized' in lines:
        npc['uncategorized'] = lines['uncategorized']
    else:
        npc.pop('uncategorized', None)
    return []


def _house_of(document, entity):
    root = entity.partition('/')[0]
    if root not in document.buildings:
        raise Invalid(entity, 'entity', 'entidade fora das casas carregadas',
                      'Use o ID completo, por exemplo A/room/sala/asset/coffee')
    return root


def _arrange(document, data, root, action, entity, field):
    try:
        return studio.arrange(document, data, root, action)
    except Invalid:
        raise
    except ValueError as error:
        raise Invalid(entity, field, str(error), _DRAFT_FIX) from error


def _preview(document, data, token, entity):
    try:
        return document.preview([], studio=data, token=token)
    except Invalid:
        raise
    except ValueError as error:
        raise Invalid(entity, 'studio', str(error), _DRAFT_FIX) from error


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise Invalid('scene', 'arguments', message, 'Consulte ./engine/run scene --help', code='invalid_arguments')


def _parser():
    parser = Parser(prog='./engine/run scene', description='Baraggan Engine · Edição de cenas sem janela ou GPU')
    sub = parser.add_subparsers(dest='command', required=True)
    for name, (text, args, example) in COMMANDS.items():
        cmd = sub.add_parser(name, description=text, help=text, epilog='Exemplo: ./engine/run scene '+example)
        sources = cmd.add_mutually_exclusive_group() if 'plan' in args else None
        for arg in (*args, 'json'):
            target = sources if arg in SOURCES else cmd
            kwargs = {'action': 'store_true'} if arg == 'json' else {'default': argparse.SUPPRESS}
            if arg == 'kind':
                kwargs['choices'] = KINDS
            elif arg == 'category':
                kwargs['choices'] = CATEGORIES + (('nenhuma',) if name == 'category' else ())
            elif arg in ('position', 'offset'):
                kwargs.update(nargs=3, type=float, metavar=('X', 'Y', 'Z'))
            elif arg in ('yaw', 'scale'):
                kwargs['type'] = float
            elif arg in ('limit', 'skip'):
                kwargs['type'] = int
            if arg == 'skip':
                target.add_argument('--skip', '--offset', dest=arg, help=OPTIONS[arg][1], **kwargs)
            else:
                target.add_argument('--'+arg, help=OPTIONS[arg][1], **kwargs)
    return parser


def _print(result):
    print(f"Baraggan Engine · {result['command']} · formato {result['format']} · metros e graus")
    if 'commands' in result:
        for name, cmd in result['commands'].items():
            print(f"{name}: {cmd['description']}\n  {cmd['example']}")
            print(' ', ' '.join('--'+arg for arg in cmd['options']))
        print('Tipos:', ', '.join(result['kinds']))
        for name, field in result['components'].items():
            print(' ', name, json.dumps(field, ensure_ascii=False))
        print('PD (cavidade, perfuração, falha):', result['resistance']['profiles'])
    elif 'buildings' in result:
        for row in result['buildings']:
            noun = 'entidade' if row['entities'] == 1 else 'entidades'
            print('{id} · {classification} · {entities} {noun} · {rooms} ambientes · '
                  '{damage} peças destrutíveis · {supports} apoios'.format(noun=noun, **row))
        print('Estrutura válida.')
    elif 'npc' in result:
        print(f"{result['npc']} · revisão {result['revision']}")
        for category in result['categories']:
            print(f"{category['name']}:")
            for line in category['lines']:
                print(' ', json.dumps(line, ensure_ascii=False))
        for line in result.get('uncategorized', []):
            print('sem categoria:', json.dumps(line, ensure_ascii=False))
    elif 'changes' in result:
        print('Prévia, sem gravação.' if result['command'] in PROPOSALS else 'Gravado:', result['source'])
        for row in result['changes']:
            print(row['id'])
            for field, value in row['after'].items():
                if value != row['before'][field]:
                    print(f"  {field}: {row['before'][field]} → {value}")
        print('Regenerar:', ', '.join(result['regenerate']))
        if result.get('created'):
            print('Criados:', ', '.join(result['created']))
    elif 'total' in result:
        for row in result['entities']:
            print(json.dumps(row, ensure_ascii=False))
        print(f"{result['total']} entidades; próximo offset: {result['next_offset']}")
    else:
        for row in result['entities']:
            print(f"{row['id']} · {row['kind']}  {', '.join(row['rooms'])}")
            for name, value in row['components'].items():
                print(f'  {name}: {json.dumps(value, ensure_ascii=False)}')
        for ref in result['dependencies']:
            data = {k: v for k, v in ref.items() if k not in ('id', 'kind')}
            print('  ↳', ref['id'], ref['kind'], json.dumps(data, ensure_ascii=False))


def main():
    as_json = '--json' in sys.argv[1:]
    try:
        args = vars(_parser().parse_args())
        args.pop('json')
        result = execute(**args)
        if as_json:
            print(json.dumps(result, ensure_ascii=False, allow_nan=False))
        else:
            _print(result)
        return 0
    except (OSError, ValueError, OverflowError) as error:
        if not isinstance(error, Invalid):
            error = Invalid('scene', 'source', str(error), 'Verifique o caminho e o formato JSON',
                            code='file_error' if isinstance(error, OSError) else 'invalid_value')
        if as_json:
            print(json.dumps(dict(format=district.FORMAT, error=error.detail), ensure_ascii=False), file=sys.stderr)
        else:
            print(error, file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
