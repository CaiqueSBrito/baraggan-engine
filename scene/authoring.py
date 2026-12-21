"""API de autoria. O adaptador de terminal não conhece a geometria da planta."""
import argparse
from collections import Counter
import json
from pathlib import Path
import sys

import district
import editing
import house
from structure import Invalid, RESISTANCE, STRUCTURAL


SOURCES = ('plan', 'district')
FILTERS = ('house', 'room', 'entity', 'resource', 'kind')
OPTIONS = {
    'plan': ('path', 'Planta individual, como instância A (padrão: Casa dos Venn).'),
    'district': ('path', 'Bairro; caminhos das plantas são relativos a este arquivo.'),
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
}
COMMANDS = {
    'catalog': ('Listar comandos, componentes, tipos e limites.', (), 'catalog --json'),
    'query': ('Consultar entidades e dependências. Sem filtros, listar construções.', SOURCES+FILTERS,
              'query --house A --room Cozinha --kind wall'),
    'validate': ('Validar identidades, vãos, dano e caminhos de sustentação.', SOURCES,
                 'validate --district engine/scene/district.json'),
    'preview': ('Validar transformações sem gravar.', SOURCES+('entity', 'position', 'yaw', 'scale', 'revision', 'changes'),
                'preview --entity A/room/sala/asset/coffee --yaw 15 --json'),
    'apply': ('Salvar uma prévia inteira sob controle de revisão.', SOURCES+('proposal',), 'apply --proposal -'),
    'undo': ('Desfazer a última alteração salva.', SOURCES, 'undo'),
    'redo': ('Refazer a última alteração desfeita.', SOURCES, 'redo'),
}
KINDS = sorted(STRUCTURAL.keys() | {'building', 'foundation', 'room', 'asset', 'fixtures', 'switch', 'outlet',
                                    'passage', 'arch', 'light'})
COMPONENTS = {
    'classification': {'type': 'enum', 'values': ['playable', 'scenery']},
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


def select(buildings, *, house=None, room=None, entity=None, resource=None, kind=None):
    selected, dependencies = [], []
    roots_only = not any((house, room, entity, resource, kind))
    for building in buildings.values():
        if house and house != building.id:
            continue
        items = building.entities
        rooms = {r.id for r in items.values() if r.kind == 'room' and room in
                 (r.id, r.id.split('/')[-1], r.components['name'])} if room else set()
        matches = set()
        for item in items.values():
            if roots_only and item.kind != 'building':
                continue
            if entity and entity != item.id or kind and kind != item.kind:
                continue
            if room and item.id not in rooms and rooms.isdisjoint(item.rooms):
                continue
            if resource and not _uses(item, resource):
                continue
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
    document = editing.Document(source if source is not None else plan or district.DEFAULT_PLAN, source is not None)
    if command == 'query':
        return result | select(document.buildings, **options)
    if command == 'validate':
        return result | _summary(document.buildings)
    if command == 'preview':
        return result | document.preview(_edits(options))
    if command == 'apply' and 'proposal' not in options:
        raise Invalid('scene', 'proposal', 'prévia ausente', 'Informe --proposal arquivo ou --proposal -')
    return result | document.publish(command, _input(options['proposal']) if command == 'apply' else None)


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise Invalid('scene', 'arguments', message, 'Consulte ./engine/run scene --help')


def _parser():
    parser = Parser(prog='./engine/run scene', description='Autoria sem janela ou GPU · VIGÍLIA')
    sub = parser.add_subparsers(dest='command', required=True)
    for name, (text, args, example) in COMMANDS.items():
        cmd = sub.add_parser(name, description=text, help=text, epilog='Exemplo: ./engine/run scene '+example)
        sources = cmd.add_mutually_exclusive_group() if 'plan' in args else None
        for arg in (*args, 'json'):
            target = sources if arg in SOURCES else cmd
            kwargs = {'action': 'store_true'} if arg == 'json' else {'default': argparse.SUPPRESS}
            if arg == 'kind':
                kwargs['choices'] = KINDS
            elif arg == 'position':
                kwargs.update(nargs=3, type=float, metavar=('X', 'Y', 'Z'))
            elif arg in ('yaw', 'scale'):
                kwargs['type'] = float
            target.add_argument('--'+arg, help=OPTIONS[arg][1], **kwargs)
    return parser


def _print(result):
    print(f"VIGÍLIA · {result['command']} · formato {result['format']} · metros e graus")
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
    elif 'changes' in result:
        print('Prévia, sem gravação.' if result['command'] == 'preview' else 'Gravado:', result['source'])
        for row in result['changes']:
            print(row['id'])
            for field, value in row['after'].items():
                if value != row['before'][field]:
                    print(f"  {field}: {row['before'][field]} → {value}")
        print('Regenerar:', ', '.join(result['regenerate']))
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
            error = Invalid('scene', 'source', str(error), 'Verifique o caminho e o formato JSON')
        if as_json:
            print(json.dumps(dict(format=district.FORMAT, error=error.detail), ensure_ascii=False), file=sys.stderr)
        else:
            print(error, file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
