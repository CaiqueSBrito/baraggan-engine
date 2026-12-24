"""Proposta única de cena, planta, blueprint e conteúdo: prévia, gravação e histórico."""
from contextlib import contextmanager
from copy import deepcopy
from pathlib import Path

import authoring
import blueprint
import construction
import editing
import stretch
import works
from structure import Invalid
import studio

SECTIONS = ('scene', 'construction', 'blueprint', 'content')
CONTENT_OPS = ('add', 'duplicate', 'remove', 'dialogue', 'category')
FIX = 'Corrija o campo indicado e gere outra prévia'


@contextmanager
def _section(name, field):
    # Erros de qualquer parte viram Invalid com a seção e o índice (ex.: actions[1]); a causa original fica no texto.
    try:
        yield
    except Invalid as error:
        detail = error.detail
        raise Invalid(name, field, f"{detail['entity']}.{detail['field']}: {detail['cause']}", detail['fix']) from error
    except ValueError as error:
        raise Invalid(name, field, str(error), FIX) from error


def _input(path):
    try:
        return blueprint._input(path)
    except (OSError, ValueError) as error:
        raise Invalid('change', 'arquivo', str(error), 'Informe um JSON válido com --changes ou --proposal') from error


def _document(args):
    if args.plan is not None:
        return editing.Document(Path(args.plan), neighborhood=False)
    return editing.Document(Path(args.district or works.DEFAULT_DISTRICT), neighborhood=True)


def _sections(value):
    if not isinstance(value, dict) or value.keys() - set(SECTIONS):
        raise Invalid('change', 'changes', 'seção desconhecida ou arquivo que não é objeto',
                      f'Use apenas {", ".join(SECTIONS)}')
    if not any(value.values()):
        raise Invalid('change', 'changes', 'nenhuma alteração', 'Informe ao menos uma seção não vazia')
    return value


def _candidate(doc, layout):
    # Candidato com a planta já alterada, usado para encadear operações e validar o passo seguinte.
    data = deepcopy(doc.data)
    construction.stage(doc, data, layout['house'], layout['design'])
    return doc._candidate(data)


def _layout(doc, section, data):
    """Planta depois das operações e as posições dos móveis que andaram com as paredes; muda `data` junto."""
    if (not isinstance(section, dict) or section.keys() != {'house', 'actions'}
            or not isinstance(section['house'], str) or not isinstance(section['actions'], list)):
        raise Invalid('construction', 'construction', 'seção inválida', 'Use {"house": "B", "actions": [...]}')
    root = section['house']
    design = works._layout(doc, root)
    building = works._building(doc, root)
    moved = {}
    for index, raw in enumerate(section['actions']):
        with _section('construction', f'actions[{index}]'):
            action = works._action(raw)
            before, design = design, construction.edit(design, building, action)
            moved.update(stretch.furnish(building, before, design, data))
            if action['op'] == 'remove':
                studio.release_room(data, action['id'])
            building = works._building(_candidate(doc, dict(house=root, design=design)), root)
            for key, position in moved.items():
                building.entities[key].components['position'] = position
    return dict(house=root, design=design), moved


def _blueprint(data, section):
    if section is None:
        return
    if not isinstance(section, dict) or section.keys() - {'graphs', 'bindings'}:
        raise Invalid('blueprint', 'blueprint', 'chave desconhecida', 'Use apenas os mapas graphs e bindings')
    for key, values in section.items():
        with _section('blueprint', key):
            data[key] = data.get(key, {}) | blueprint._object(values, f'blueprint.{key}')


def _content(doc, data, items):
    if not isinstance(items, list):
        raise Invalid('content', 'content', 'lista inválida', 'Use [{"op": "add|duplicate|remove|dialogue", ...}]')
    created = []
    for index, item in enumerate(items):
        with _section('content', f'[{index}]'):
            if not isinstance(item, dict) or item.get('op') not in CONTENT_OPS:
                raise ValueError(f'operação de conteúdo inválida: use {", ".join(CONTENT_OPS)}')
            options = dict(item)
            command = options.pop('op')
            if command == 'add':
                result = authoring._add(doc, data, options)
            elif command == 'dialogue':
                result = authoring._dialogue(data, options)
            else:
                if 'entity' not in options:
                    raise ValueError('informe a entidade em entity')
                entity = options['entity']
                root = authoring._house_of(doc, entity)
                action = dict(op=command, id=entity)
                if command == 'duplicate':
                    action['offset'] = options.get('offset', [0.0, 0.0, 0.0])
                elif command == 'category':
                    action['category'] = authoring.category_value(entity, options)
                result = authoring._arrange(doc, data, root, action, entity, 'entity')
            created.append(dict(op=command, created=result))
    return created


def _operations(sections):
    blueprint_section = sections.get('blueprint') or {}
    return dict(
        scene=[item.get('id') for item in sections.get('scene', [])],
        construction=[item.get('op') for item in (sections.get('construction') or {}).get('actions', [])],
        blueprint=sorted(f'{key}:{name}' for key in ('graphs', 'bindings') for name in blueprint_section.get(key, {})),
        content=[item.get('op') for item in sections.get('content', [])],
    )


def _preview(doc, value, revision):
    sections = _sections(value)
    token = studio.revision(doc)
    if revision not in (None, token):
        raise Invalid('studio', 'revision', 'revisão mudou', 'Consulte novamente antes de gerar outra prévia')
    data = deepcopy(studio.contents(doc.data))
    layout, moved = _layout(doc, sections['construction'], data) if 'construction' in sections else (None, {})
    # Conteúdo e blueprint leem a planta já com as operações de construção.
    source = doc if layout is None else _candidate(doc, layout)
    created = _content(source, data, sections.get('content', []))
    _blueprint(data, sections.get('blueprint'))
    scene = sections.get('scene', [])
    if not isinstance(scene, list) or any(not isinstance(item, dict) for item in scene):
        raise Invalid('scene', 'scene', 'lista de transformações inválida', 'Use [{"id": ID, "after": {...}}]')
    # A pose pedida vale mais que a do móvel levado pela parede.
    asked = {item.get('id'): item for item in scene if isinstance(item.get('after'), dict)}
    scene = [item | dict(after=dict(position=moved[item['id']]) | item['after']) if item.get('id') in moved.keys() & asked.keys()
             else item for item in scene]
    scene += [dict(id=key, after=dict(position=position)) for key, position in moved.items() if key not in asked]
    with _section('change', 'changes'):
        report = doc.preview(scene, studio=data, token=token, layout=layout)
    return dict(ok=True) | report | dict(created=created, operations=_operations(sections))


def _receipt(report):
    # A revisão do relatório é a anterior à gravação; devolvê-la induziria a uma prévia recusada.
    affected = set(report['affected']) | {change['id'] for change in report['changes']}
    if 'construction' in report:
        affected.add(report['construction']['house'])
    return dict(ok=True, affected=sorted(affected))


def _preview_command(args):
    return _preview(_document(args), _input(args.changes), args.revision)


def _apply_command(args):
    return _receipt(_document(args).publish('apply', _input(args.proposal)))


def _history_command(args):
    return _receipt(_document(args).publish(args.history))


def _guard(function):
    def handler(args):
        try:
            return function(args)
        except Invalid as error:
            return dict(ok=False, error=str(error), detail=error.detail)
    return handler


def _scope(parser):
    group = parser.add_mutually_exclusive_group()
    group.add_argument('--plan', help='Planta individual (plan.json)')
    group.add_argument('--district', help='Bairro (district.json); padrão: o bairro do projeto')


def register(commands):
    group = commands.add_parser('change', help='Proposta única de cena, planta, blueprint e conteúdo',
                                allow_abbrev=False)
    operations = group.add_subparsers(dest='operation', required=True)
    preview = operations.add_parser('preview', help='Gerar prévia sem gravar', allow_abbrev=False)
    preview.add_argument('--changes', required=True, help='Arquivo JSON ou - para stdin')
    preview.add_argument('--revision', help='Revisão consultada; recusa se a cena mudou')
    _scope(preview)
    preview.set_defaults(handler=_guard(_preview_command))
    apply = operations.add_parser('apply', help='Gravar uma prévia com a revisão consultada', allow_abbrev=False)
    apply.add_argument('--proposal', required=True, help='Saída de change preview, arquivo JSON ou -')
    _scope(apply)
    apply.set_defaults(handler=_guard(_apply_command))
    for name in ('undo', 'redo'):
        history = operations.add_parser(name, help='Desfazer ou refazer a última proposta gravada',
                                        allow_abbrev=False)
        _scope(history)
        history.set_defaults(handler=_guard(_history_command), history=name)
