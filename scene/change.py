"""Proposta única de cena, planta, blueprint, conteúdo e studio: prévia, gravação e histórico.

Na seção `studio`, aplica JSON Merge Patch (RFC 7386: `null` remove), podando objetos
esvaziados por `null` (exceto seções fixas como `instances`) e limpando valores padrão.
"""
from contextlib import contextmanager
from copy import deepcopy
from pathlib import Path

import acoustics
import authoring
import blueprint
import construction
import editing
import stretch
import works
from structure import Invalid, vector
import studio

SECTIONS = ('construction', 'content', 'studio', 'blueprint', 'scene')
CONTENT_SPECS = {
    'add':           dict(required=('house', 'name', 'position', 'yaw'), optional=('category', 'model'), house='required'),
    'dialogue':      dict(required=('entity', 'lines'), optional=('house',), house='optional'),
    'create_light':  dict(required=('house',), optional=('position',), house='required'),
    'create_sound':  dict(required=('house',), optional=('position', 'clip'), house='required'),
    'create_object': dict(required=('house',), optional=('name', 'position', 'yaw'), house='required'),
    'device':        dict(required=(), optional=('house', 'id', 'entity', 'kind'), target=True, house='optional'),
    'duplicate':     dict(required=(), optional=('house', 'id', 'entity', 'offset'), target=True, house='optional'),
    'remove':        dict(required=(), optional=('house', 'id', 'entity'), target=True, house='optional'),
    'category':      dict(required=('category',), optional=('house', 'id', 'entity'), target=True, house='optional'),
    'import':        dict(required=('name', 'source', 'category'), optional=('house',), house='optional',
                          texts=('name', 'source', 'category')),
    'reimport':      dict(required=('name',), optional=('house',), house='optional',
                          texts=('name',),
                          exists=('imports', 'modelo importado não encontrado', 'Use um ID presente em studio.imports')),
    'prefab':        dict(required=('house', 'name', 'selection'), optional=(), house='required',
                          texts=('name',), assets='selection'),
    'place':         dict(required=('house', 'name', 'position'), optional=(), house='required',
                          texts=('name',), vec3=('position',)),
    'instantiate':   dict(required=('house', 'name', 'position'), optional=(), house='required',
                          texts=('name',), vec3=('position',),
                          exists=('prefabs', 'prefab não encontrado', 'Use um ID presente em studio.prefabs')),
}
CONTENT_OPS = tuple(CONTENT_SPECS)
STUDIO_SECTIONS = (
    'finishes', 'ambients', 'exterior', 'acoustics', 'motion',
    'npcs', 'lights', 'sounds', 'objects', 'instances', 'devices',
)
STUDIO_TRIMMERS = {
    'ambients': studio.trim_ambients,
}
SHOW_SECTIONS = (
    *STUDIO_SECTIONS, 'imports', 'prefabs', 'removed', 'graphs', 'bindings',
    'studio', 'blueprint', 'construction', 'scene',
)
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
    try:
        if args.plan is not None:
            return editing.Document(Path(args.plan), neighborhood=False)
        return editing.Document(Path(args.district or works.DEFAULT_DISTRICT), neighborhood=True)
    except (OSError, ValueError) as error:
        raise Invalid('change', 'source', str(error), 'Informe um arquivo válido em --plan ou --district') from error


def _sections(value):
    if not isinstance(value, dict) or value.keys() - set(SECTIONS):
        raise Invalid('change', 'changes', 'seção desconhecida ou arquivo que não é objeto',
                      f'Use apenas {", ".join(SECTIONS)}')
    if not any(value.values()):
        raise Invalid('change', 'changes', 'nenhuma alteração', 'Informe ao menos uma seção não vazia')
    return value


def _house(doc, value):
    if not isinstance(value, str):
        raise ValueError('informe o ID da casa em house')
    works._building(doc, value)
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
    if items is None:
        return []
    if not isinstance(items, list):
        raise Invalid('content', 'content', 'lista inválida', f'Use [{{"op": "{"|".join(CONTENT_OPS)}", ...}}]')
    created = []
    for index, item in enumerate(items):
        with _section('content', f'[{index}]'):
            if not isinstance(item, dict) or item.get('op') not in CONTENT_SPECS:
                raise ValueError(f'operação de conteúdo inválida: use {", ".join(CONTENT_OPS)}')
            options = dict(item)
            command = options.pop('op')
            spec = CONTENT_SPECS[command]
            allowed = set(spec['required']) | set(spec['optional'])
            extra = sorted(options.keys() - allowed)
            if extra:
                raise ValueError(f'{command}: campos desconhecidos: {", ".join(extra)}')
            for req in spec['required']:
                if req not in options:
                    raise ValueError(f'{command}: campo obrigatório ausente: {req}')
            for field in spec.get('texts', ()):
                if not isinstance(options[field], str) or not options[field]:
                    raise Invalid(str(options[field]), field, f'{command}: {field} deve ser um texto não vazio',
                                  'Informe um texto não vazio')
            for field in spec.get('vec3', ()):
                options[field] = list(vector(options[field], str(options.get('name', command)), field))
            if exists := spec.get('exists'):
                section, cause, fix = exists
                if options['name'] not in data[section]:
                    raise Invalid(options['name'], 'name', cause, fix)
            if field := spec.get('assets'):
                selection = options[field]
                if (not isinstance(selection, list) or not selection
                        or not all(isinstance(s, str) for s in selection)):
                    raise Invalid(str(options.get('name', command)), field,
                                  f'{command}: {field} deve ser uma lista não vazia de IDs',
                                  'Informe os IDs dos modelos da casa')
                items_map = studio.entities(doc, data)
                for owner in selection:
                    if items_map.get(owner, {}).get('kind') != 'asset':
                        raise Invalid(owner, field, 'modelo não encontrado para prefab',
                                      'Selecione apenas modelos existentes da casa')
            if command == 'add':
                _house(doc, options['house'])
                result = authoring._add(doc, data, options)
            elif command == 'dialogue':
                if 'house' in options:
                    root = _house(doc, options['house'])
                    if not isinstance(options['entity'], str) or not options['entity'].startswith(root + '/'):
                        raise ValueError(f"{options['entity']}: entidade fora da casa {root}")
                result = authoring._dialogue(data, options)
            elif spec.get('target'):
                if 'entity' in options and 'id' in options and options['entity'] != options['id']:
                    raise ValueError('informe apenas entity ou id com o mesmo valor')
                target = options.get('entity') if 'entity' in options else options.get('id')
                if not isinstance(target, str) or not target:
                    raise ValueError('informe a entidade em entity ou id')
                root = _house(doc, options['house']) if 'house' in options else authoring._house_of(doc, target)
                action = dict(op=command, id=target)
                if command == 'duplicate':
                    action['offset'] = options.get('offset', [0.0, 0.0, 0.0])
                elif command == 'category':
                    action['category'] = authoring.category_value(target, options)
                elif command == 'device':
                    action['kind'] = options.get('kind')
                result = authoring._arrange(doc, data, root, action, target, 'entity')
            else:
                root = _house(doc, options['house']) if 'house' in options else ''
                action = dict(op=command) | {k: v for k, v in options.items() if k != 'house'}
                name = options.get('name')
                owner = name if isinstance(name, str) and name else root
                result = authoring._arrange(doc, data, root, action, owner, command)
            created.append(dict(op=command, created=result))
    return created


def _merge_patch(target, patch):
    # RFC 7386: null remove; listas e escalares substituem; dicts esvaziados por null são podados.
    # Um {} explícito sem null não é podado e segue para studio.validate recusar quando inválido.
    if not isinstance(patch, dict):
        return deepcopy(patch), False
    result = deepcopy(target) if isinstance(target, dict) else {}
    pruned = False
    for key, value in patch.items():
        if value is None:
            result.pop(key, None)
            pruned = True
        else:
            child, child_pruned = _merge_patch(result.get(key), value)
            if child_pruned and child == {}:
                result.pop(key, None)
                pruned = True
            else:
                result[key] = child
    return result, pruned


def _studio(data, section):
    if section is None:
        return
    if not isinstance(section, dict):
        raise Invalid('studio', 'studio', 'seção inválida',
                      f'Informe um mapa com seções aceitas: {", ".join(STUDIO_SECTIONS)}')
    unknown = sorted(section.keys() - set(STUDIO_SECTIONS))
    if unknown:
        raise Invalid('studio', unknown[0], f'seção de autoria desconhecida: {", ".join(unknown)}',
                      f'Use apenas {", ".join(STUDIO_SECTIONS)}')
    for key, patch in section.items():
        if patch is None:
            if key in studio.SECTIONS:
                data[key] = {}
            else:
                data.pop(key, None)
        elif not isinstance(patch, dict):
            raise Invalid('studio', key, 'remendo inválido',
                          'Informe um objeto JSON Merge Patch ou null para limpar a seção')
        else:
            merged, pruned = _merge_patch(data.get(key), patch)
            if pruned and merged == {} and key not in studio.SECTIONS:
                data.pop(key, None)
            else:
                data[key] = merged
    for trim in STUDIO_TRIMMERS.values():
        trim(data)


def _operations(sections):
    blueprint_section = sections.get('blueprint') or {}
    return dict(
        construction=[item.get('op') for item in (sections.get('construction') or {}).get('actions', [])],
        content=[item.get('op') for item in (sections.get('content') or [])],
        studio=sorted((sections.get('studio') or {}).keys()),
        blueprint=sorted(f'{key}:{name}' for key in ('graphs', 'bindings') for name in blueprint_section.get(key, {})),
        scene=[item.get('id') for item in (sections.get('scene') or [])],
    )


def _preview(doc, value, revision):
    sections = _sections(value)
    token = studio.revision(doc)
    if revision not in (None, token):
        raise Invalid('studio', 'revision', 'revisão mudou', 'Consulte novamente antes de gerar outra prévia')
    data = deepcopy(studio.contents(doc.data))
    layout, moved = _layout(doc, sections['construction'], data) if sections.get('construction') is not None else (None, {})
    # Conteúdo, inspetor e blueprint leem a planta já com as operações de construção.
    source = doc if layout is None else _candidate(doc, layout)
    created = _content(source, data, sections.get('content'))
    _studio(data, sections.get('studio'))
    _blueprint(data, sections.get('blueprint'))
    scene = sections.get('scene')
    if scene is None:
        scene = []
    if not isinstance(scene, list) or any(not isinstance(item, dict) for item in scene):
        raise Invalid('scene', 'scene', 'lista de transformações inválida', 'Use [{"id": ID, "after": {...}}]')
    # A pose pedida vale mais que a do móvel levado pela parede.
    asked = {item.get('id'): item for item in scene if isinstance(item.get('after'), dict)}
    scene = [item | dict(after=dict(position=moved[item['id']]) | item['after']) if item.get('id') in moved.keys() & asked.keys()
             else item for item in scene]
    scene += [dict(id=key, after=dict(position=position)) for key, position in moved.items() if key not in asked]
    try:
        report = doc.preview(scene, studio=data, token=token, layout=layout)
    except Invalid:
        raise
    except ValueError as error:
        raise Invalid('change', 'changes', str(error), FIX) from error
    return dict(ok=True) | report | dict(created=created, operations=_operations(sections))


def _fields_from_table(table, *, units=None, types=None, enums=None):
    units = units or {}
    types = types or {}
    enums = enums or {}
    result = {}
    for name, limit in table.items():
        entry = {}
        if isinstance(limit, tuple) and len(limit) == 2:
            entry['min'], entry['max'] = limit
        if name in types:
            entry['type'] = types[name]
        if name in enums:
            entry['values'] = list(enums[name])
        if name in units:
            entry['unit'] = units[name]
        result[name] = entry
    return result


def _fields_from_range(table, *, units=None):
    units = units or {}
    result = {}
    for name, (default, lo, hi) in table.items():
        entry = dict(default=default, min=lo, max=hi)
        if name in units:
            entry['unit'] = units[name]
        result[name] = entry
    return result


def _motion_catalog():
    try:
        import motion_base
    except ImportError:
        return dict(available=False)
    return dict(
        available=True,
        fields=list(motion_base.FIELDS),
        gaits=list(motion_base.GAITS),
        states=list(motion_base.STATES),
        weights=list(motion_base.WEIGHTS),
        depth=dict(min=0, max=motion_base.MAX_DEPTH, unit='m'),
        styles=[item['id'] for item in motion_base.styles()],
    )


def _studio_catalog():
    clips = sorted(acoustics.clips())
    materials = list(acoustics.MATERIALS)
    light_fields = _fields_from_table(
        studio._LIGHT_FIELDS,
        units=dict(position='m', range='m', radius='m', angle='deg'),
        types=dict(position='vec3', color='vec3', direction='vec3'),
    )
    instance_light_fields = {k: v for k, v in light_fields.items() if k != 'position'}
    instance_light_fields['offset'] = dict(type='vec3', unit='m')
    return dict(
        finishes=dict(
            materials=dict(
                fields=_fields_from_table(
                    studio._MATERIAL_FIELDS,
                    units=dict(scale='x'),
                    types=dict(color='vec3', texture='layer'),
                    enums=dict(sound=materials),
                ),
            ),
            decals=dict(
                optional=['slip'],
                fields=_fields_from_table(
                    studio._DECAL_FIELDS,
                    units=dict(position='m', radius='m'),
                    types=dict(position='vec3', normal='vec3', color='vec3'),
                ),
            ),
            lights=light_fields,
            exterior=_fields_from_table(studio._EXTERIOR_FIELDS),
            distances=_fields_from_table(studio._DISTANCE_FIELDS, units=dict(facade='m', detail='px')),
        ),
        ambients=dict(
            trimmed_defaults=True,
            fields=_fields_from_range(studio.AMBIENT_RANGE),
        ),
        exterior=_fields_from_range(studio.EXTERIOR_RANGE, units=dict(view='m', detail='x', budget='MiB')),
        acoustics=dict(values=materials),
        motion=_motion_catalog(),
        npcs=dict(
            fields=dict(
                name=dict(type='string'),
                position=dict(type='vec3', unit='m'),
                yaw=dict(type='number', unit='deg'),
                height=dict(type='number', unit='m'),
                radius=dict(type='number', unit='m'),
                voice_actor=dict(type='int'),
                model=dict(type='string'),
                categories=dict(type='list'),
                uncategorized=dict(type='list'),
                pose=dict(values=list(blueprint.poses())),
                mood=dict(values=list(blueprint.moods())),
                gaze=dict(values=list(studio.NPC_GAZES)),
                speed=dict(min=studio.NPC_SPEED[0], max=studio.NPC_SPEED[1], unit='m/s'),
                push_yaw=dict(min=studio.NPC_PUSH_YAW[0], max=studio.NPC_PUSH_YAW[1], unit='deg'),
                push_force=dict(min=studio.NPC_PUSH_FORCE[0], max=studio.NPC_PUSH_FORCE[1], unit='N·s'),
                **{field: dict(min=0, max=high) for field, high in studio.NPC_FACE.items()},
                marks=dict(
                    max_items=studio.NPC_MARK_LIMIT,
                    fields=list(studio.NPC_MARK_FIELDS),
                    kinds=list(blueprint.mark_kinds()),
                    parts=list(blueprint.body_parts()),
                    sides=list(blueprint.body_sides()),
                    ranges=_fields_from_table(blueprint.MARK_RANGE, units=dict(radius='m')),
                ),
            ),
        ),
        lights=dict(
            fields=dict(name=dict(type='string'), **light_fields),
        ),
        sounds=dict(
            fields=dict(
                name=dict(type='string'),
                clip=dict(values=clips, default=acoustics.DEFAULT_CLIP),
                **_fields_from_table(
                    studio._SOUND_FIELDS,
                    units=dict(position='m', range='m'),
                    types=dict(position='vec3'),
                ),
            ),
        ),
        objects=dict(
            fields=dict(
                name=dict(type='string'),
                position=dict(type='vec3', unit='m'),
                yaw=dict(type='number', unit='deg'),
            ),
        ),
        instances=dict(
            fields=dict(
                resource=dict(type='string'),
                position=dict(type='vec3', unit='m'),
                yaw=dict(min=-editing.MAX_YAW, max=editing.MAX_YAW, unit='deg'),
                scale=dict(min=editing.MIN_SCALE, max=editing.MAX_SCALE),
                solid=dict(type='bool'),
                light=instance_light_fields,
            ),
        ),
        devices=dict(values=list(studio.DEVICE_KINDS)),
    )


def _catalog():
    wcat = works.catalog()
    scat = authoring._catalog()
    editable = scat['editable']['asset']
    content_ops = {
        op: dict(
            required=list(spec['required']),
            optional=list(spec['optional']),
            house=spec['house'],
            target=bool(spec.get('target')),
        )
        for op, spec in CONTENT_SPECS.items()
    }
    return dict(
        ok=True,
        order=list(SECTIONS),
        units=dict(length='m', angle='deg', speed='m/s', impulse='N·s', memory='MiB', deviation='px'),
        sections=dict(
            construction={k: wcat[k] for k in ('unit', 'operations', 'cores', 'openings', 'axes', 'constraints')},
            content=dict(
                operations=content_ops,
                device_kinds=list(studio.DEVICE_KINDS),
                categories=['npc', *studio.DEVICE_KINDS],
                clips=sorted(acoustics.clips()),
                default_clip=acoustics.DEFAULT_CLIP,
            ),
            studio=dict(
                accepted=list(STUDIO_SECTIONS),
                patch='JSON Merge Patch (RFC 7386: null remove), com poda de objetos esvaziados por null (exceto seções fixas como instances) e limpeza de valores padrão',
                sections=_studio_catalog(),
            ),
            blueprint=dict(maps=['graphs', 'bindings'], nodes=sorted(blueprint.catalog())),
            scene=dict(
                editable=editable,
                components={k: scat['components'][k] for k in editable},
            ),
        ),
    )


def _show(doc, section, entity=None):
    if section not in SHOW_SECTIONS:
        raise Invalid('change', 'section', f'seção desconhecida: {section}',
                      f'Use uma das seções aceitas: {", ".join(SHOW_SECTIONS)}')
    token = studio.revision(doc)
    data = studio.contents(doc.data)
    if section == 'studio':
        if entity is None:
            content = data
        else:
            content = {k: v[entity] for k, v in data.items() if isinstance(v, dict) and entity in v}
            if not content:
                raise Invalid(entity, 'studio', 'entidade não encontrada em studio',
                              'Consulte change show --section studio')
    elif section == 'blueprint':
        if entity is None:
            content = dict(graphs=data['graphs'], bindings=data['bindings'])
        else:
            content = {k: data[k][entity] for k in ('graphs', 'bindings') if entity in data[k]}
            if not content:
                raise Invalid(entity, 'blueprint', 'entidade não encontrada em blueprint',
                              'Consulte change show --section blueprint')
    elif section == 'construction':
        layouts = {
            root: works._layout(doc, root)
            for root, b in doc.buildings.items()
            if b.entities[root].components['classification'] == 'playable'
        }
        if entity is None:
            content = layouts
        elif entity not in layouts:
            raise Invalid(entity, 'construction', 'casa jogável não encontrada',
                          f'Use uma das casas: {", ".join(sorted(layouts))}')
        else:
            content = layouts[entity]
    elif section == 'scene':
        assets = {
            e.id: editing.pose(e) | dict(revision=editing.revision(b, e))
            for b in doc.buildings.values()
            for e in b.entities.values()
            if e.kind == 'asset'
        }
        if entity is None:
            content = assets
        elif entity not in assets:
            raise Invalid(entity, 'scene', 'modelo editável não encontrado',
                          'Consulte change show --section scene')
        else:
            content = assets[entity]
    else:
        table = data.get(section, {})
        if entity is None:
            content = table
        elif not isinstance(table, dict) or entity not in table:
            raise Invalid(entity, section, f'entidade não encontrada na seção {section}',
                          f'Consulte change show --section {section}')
        else:
            content = table[entity]
    result = dict(ok=True, section=section, revision=token, source=str(doc.path), data=content)
    if entity is not None:
        result['entity'] = entity
    return result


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


def _catalog_command(_args):
    return _catalog()


def _show_command(args):
    return _show(_document(args), args.section, args.entity)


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
    group = commands.add_parser(
        'change',
        help='Proposta única de cena, planta, blueprint, conteúdo e studio',
        description='Ordem: construction, content, studio (JSON Merge Patch RFC 7386 com poda de objetos esvaziados por null e limpeza de padrões), blueprint e scene.',
        allow_abbrev=False,
    )
    operations = group.add_subparsers(dest='operation', required=True)
    preview = operations.add_parser(
        'preview',
        help='Gerar prévia sem gravar (em studio, null remove chaves e poda objetos esvaziados)',
        allow_abbrev=False,
    )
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
    catalog = operations.add_parser('catalog', help='Listar operações, campos, limites e unidades',
                                    allow_abbrev=False)
    catalog.set_defaults(handler=_guard(_catalog_command))
    show = operations.add_parser('show', help='Consultar conteúdo atual de uma seção e a revisão',
                                 allow_abbrev=False)
    show.add_argument('--section', required=True, help='Seção a consultar')
    show.add_argument('--entity', default=None, help='ID opcional da entidade dentro da seção')
    _scope(show)
    show.set_defaults(handler=_guard(_show_command))
