"""Proposta única de bairro, cena, planta, blueprint, conteúdo e studio: prévia, gravação e histórico.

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
import district
import editing
import furniture
import guide
import life
import library_blueprints
import player_actions
import project
import scenery
import species_schema
import streets
import stretch
import works
from structure import Invalid, vector
import studio

SECTIONS = ('district', 'construction', 'content', 'studio', 'blueprint', 'scene')
DISTRICT_SPECS = {
    'create':    dict(required=('position', 'size'), optional=('kind',)),
    'street':    dict(required=('path',), optional=('kind', 'width')),
    'house':     dict(required=('position',), optional=()),
    'place':     dict(required=('id', 'position'), optional=('size',)),
    'fields':    dict(required=('id', 'fields'), optional=()),
    'path':      dict(required=('id', 'path'), optional=()),
    'duplicate': dict(required=('id', 'position'), optional=()),
    'remove':    dict(required=('id',), optional=()),
}
DISTRICT_OPS = tuple(DISTRICT_SPECS)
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
    'create_rule':   dict(required=('house',), optional=('name',), house='required'),
    'rule':          dict(required=(), optional=('id', 'entity', 'house', 'name', 'auto'), house='optional', target=True),
    'property':      dict(required=('name', 'value'), optional=('id', 'entity', 'house'), house='optional', target=True,
                          texts=('name',)),
    'blueprint':     dict(required=('library', 'owner'), optional=('house', 'refs', 'values'), house='optional',
                          texts=('library', 'owner')),
    'blueprint_set': dict(required=('house', 'library'), optional=(), house='required', texts=('library',)),
}
CONTENT_OPS = tuple(CONTENT_SPECS)
STUDIO_SECTIONS = (
    'finishes', 'ambients', 'exterior', 'acoustics', 'motion', 'treatments',
    'npcs', 'lights', 'sounds', 'objects', 'instances', 'devices',
    'players', 'life', 'rules', 'properties', 'items', 'actions', 'creatures', 'start',
)


def _trim_life(data, doc):
    block = data.get('life')
    streets = [row['id'] for row in doc.data.get('buildings', []) if row.get('classification') == 'street']
    if isinstance(block, dict) and isinstance(block.get('streets'), dict):
        if any(not isinstance(item, dict) for name, item in block['streets'].items() if name in streets):
            return
    life.trim(data, streets)


STUDIO_TRIMMERS = {
    'treatments': lambda data, _doc: studio.trim_treatments(data),
    'ambients': lambda data, _doc: studio.trim_ambients(data),
    'players': lambda data, _doc: studio.trim_players(data),
    'life': _trim_life,
    'origins': lambda data, _doc: studio.trim_origins(data),
    'items': lambda data, _doc: studio.trim_items(data),
}
SHOW_SECTIONS = (
    'district', *STUDIO_SECTIONS, 'imports', 'prefabs', 'removed', 'graphs', 'bindings', 'origins',
    'studio', 'blueprint', 'construction', 'scene',
)
FIX = 'Corrija o campo indicado e gere outra prévia'


def _refused(name, field, error):
    cause, fix = guide.explain(error)
    return Invalid(name, field, cause.rstrip('.'), fix.rstrip('.') if fix and fix != guide.GENERIC else FIX)


@contextmanager
def _section(name, field):
    # Erros de qualquer parte viram Invalid com a seção e o índice (ex.: actions[1]); a causa original fica no texto.
    try:
        yield
    except Invalid as error:
        detail = error.detail
        raise Invalid(name, field, f"{detail['entity']}.{detail['field']}: {detail['cause']}", detail['fix']) from error
    except ValueError as error:
        raise _refused(name, field, error) from error


def _input(path):
    try:
        return blueprint._input(path)
    except (OSError, ValueError) as error:
        raise Invalid('change', 'arquivo', str(error), 'Informe um JSON válido com --changes ou --proposal') from error


def _document(args):
    try:
        if args.plan is not None:
            return editing.Document(Path(args.plan), neighborhood=False)
        if args.district is not None:
            return editing.Document(Path(args.district), neighborhood=True)
        return editing.Document(*project.main_place())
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


def _district(doc, section, data):
    if not doc.neighborhood:
        raise Invalid('district', 'source', 'planta isolada não tem lotes nem ruas',
                      'Use --district com um arquivo de bairro')
    if not isinstance(section, dict) or section.keys() != {'actions'} or not isinstance(section['actions'], list):
        raise Invalid('district', 'district', 'seção inválida', 'Use {"actions": [...]}')
    disk = doc.data['buildings']
    rows = deepcopy(disk)
    created = []
    for index, raw in enumerate(section['actions']):
        with _section('district', f'actions[{index}]'):
            if not isinstance(raw, dict):
                raise ValueError(f'operação de bairro inválida: use {", ".join(DISTRICT_OPS)}')
            op = raw.get('op')
            if op == 'exterior':
                raise Invalid('exterior', 'op', 'operação exterior já é coberta por studio.exterior',
                              'Use a seção studio.exterior')
            if op not in DISTRICT_SPECS:
                raise ValueError(f'operação de bairro inválida: use {", ".join(DISTRICT_OPS)}')
            spec = DISTRICT_SPECS[op]
            allowed = {'op', *spec['required'], *spec['optional']}
            extra = sorted(raw.keys() - allowed)
            if extra:
                raise ValueError(f'{op}: campos desconhecidos: {", ".join(extra)}')
            for req in spec['required']:
                if req not in raw:
                    raise ValueError(f'{op}: campo obrigatório ausente: {req}')
            if 'id' in raw and (not isinstance(raw['id'], str) or not raw['id']):
                raise Invalid(str(raw['id']), 'id', 'lote inválido', 'Informe o ID do lote em texto')
            if op == 'fields' and not isinstance(raw['fields'], dict):
                raise Invalid(raw['id'], 'fields', 'mapa de ajustes inválido', 'Informe um objeto JSON em fields')
            before_ids = {row['id'] for row in rows}
            rows, data = district.edit(rows, data, raw, folder=doc.path.parent)
            # Valida o lote e sobreposições de volumes apontando o índice actions[index].
            doc._candidate(dict(doc.data, buildings=rows))
            created.append(dict(op=op, created=[row['id'] for row in rows if row['id'] not in before_ids]))
    merged = district.merge(rows, disk, None)
    lots = None if merged == disk else merged
    return lots, created, data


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
                elif command in ('rule', 'property'):
                    action |= {k: options[k] for k in ('name', 'auto', 'value') if k in options}
                result = authoring._arrange(doc, data, root, action, target, 'entity')
            else:
                if command == 'blueprint':
                    # Sem house, a casa é a do próprio objeto.
                    owner = options['owner']
                    root = _house(doc, options['house']) if 'house' in options else authoring._house_of(doc, owner)
                else:
                    root = _house(doc, options['house']) if 'house' in options else ''
                    name = options.get('name')
                    owner = name if isinstance(name, str) and name else root
                action = dict(op=command) | {k: v for k, v in options.items() if k != 'house'}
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


def _studio(doc, data, section):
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
        trim(data, doc)


def _operations(sections):
    blueprint_section = sections.get('blueprint') or {}
    return dict(
        district=[item.get('op') for item in (sections.get('district') or {}).get('actions', [])],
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
    if sections.get('district') is not None:
        lots, district_created, data = _district(doc, sections['district'], data)
    else:
        lots, district_created = None, []
    source = doc if lots is None else doc._candidate(dict(doc.data, buildings=lots))
    if lots is not None:
        # Rua apagada sai de life.streets mesmo quando a seção studio não foi enviada.
        _trim_life(data, source)
    layout, moved = _layout(source, sections['construction'], data) if sections.get('construction') is not None else (None, {})
    # Conteúdo, inspetor e blueprint leem o bairro e a planta já com as operações anteriores.
    if layout is not None:
        source = _candidate(source, layout)
    preview_layout = layout
    if lots is not None and layout is not None and layout['house'] not in doc.buildings:
        # Casa criada nesta mesma proposta não existe em doc.data: a planta dela vai em buildings.
        lots = source.data['buildings']
        preview_layout = None
    created = district_created + _content(source, data, sections.get('content'))
    _studio(source, data, sections.get('studio'))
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
        report = doc.preview(scene, studio=data, token=token, layout=preview_layout, buildings=lots)
    except Invalid:
        raise
    except ValueError as error:
        raise _refused('change', 'changes', error) from error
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
    defaults = studio._player_defaults()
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
                gesture=dict(values=list(blueprint.gestures())),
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
                grip=dict(type='vec3', unit='m'),
                light=instance_light_fields,
            ),
        ),
        treatments=dict(
            trimmed_defaults=True,
            defaults=blueprint.treatments(),
            fields=dict(
                nome=dict(type='string'),
                guia=dict(type='string'),
                etapas=dict(type='list'),
                segundos=dict(type='list', min=studio.TREATMENT_SECONDS[0], max=studio.TREATMENT_SECONDS[1], unit='s'),
                estoque=dict(type='int', min=studio.TREATMENT_STOCK[0], max=studio.TREATMENT_STOCK[1]),
            ),
        ),
        devices=dict(values=list(studio.DEVICE_KINDS)),
        rules=dict(fields=dict(name=dict(type='string'), auto=dict(type='bool', default=True))),
        properties=dict(values=dict(type='number')),
        items=dict(
            id_pattern=studio.ITEM_ID.pattern,
            fields=dict(
                nome=dict(type='string'),
                modelo=dict(values=sorted(studio.item_models())),
                maximo=dict(min=studio.ITEM_LIMIT[0], max=studio.ITEM_LIMIT[1]),
                visivel=dict(type='bool', default=True),
            ),
        ),
        actions=dict(
            fixed=list(player_actions.FIXED),
            defaults=player_actions.factory(),
            fields=dict(
                rotulo=dict(type='string'),
                tecla=dict(values=list(player_actions.KEYS)),
                shift=dict(type='bool', default=False),
                segurar=dict(type='bool', default=False),
                controle=dict(values=list(player_actions.BUTTONS)),
            ),
        ),
        creatures=dict(
            id_pattern=species_schema.ID_RE.pattern,
            fields=dict(
                especie=dict(type='string'),
                casa=dict(type='string'),
                posicao=dict(type='vec3', unit='m'),
                direcao=dict(type='number', unit='deg'),
                ferimentos=dict(type='object'),
                memoria=dict(type='list'),
                traumas=dict(type='list'),
                adaptacoes=dict(type='list'),
                territorio=dict(type='object'),
                hospedeiro=dict(type='string'),
            ),
        ),
        start=dict(
            fields=dict(
                position=dict(type='vec3', unit='m'),
                yaw=dict(type='number', unit='deg'),
            ),
        ),
        players=dict(
            trimmed_defaults=True,
            id_pattern=studio.PLAYER_ID.pattern,
            fields=dict(
                name=dict(type='string'),
                model=dict(values=sorted(studio._player_models()), default=studio._player_body()),
                view=dict(type='string', default=defaults['view']),
                **_fields_from_range(
                    studio.PLAYER_RANGE,
                    units=dict(eye='m', stoop='m', walk='m/s', run='m/s', sneak='m/s'),
                ),
                carries=dict(type='list', values=list(blueprint.gear()), default=list(defaults['carries'])),
                starts=dict(type='list', values=list(studio.COUNTED_GEAR), default=list(defaults['starts'])),
                plays=dict(type='bool', default=defaults['plays']),
            ),
        ),
        life=dict(
            trimmed_defaults=True,
            fields=dict(
                **{
                    name: entry | (dict(type='int') if name in life.WHOLE else {})
                    for name, entry in _fields_from_range(life.RANGE, units=dict(open='h', close='h')).items()
                },
                **{
                    name: dict(type='list', length=len(default), default=list(default))
                    for name, default in life.HOURS.items()
                },
                streets=dict(
                    fields=dict(
                        **_fields_from_range(life.STREET),
                        flow=dict(values=list(life.FLOWS), default=life._STREET['flow']),
                    ),
                ),
            ),
        ),
    )


def _district_catalog():
    # Constantes ausentes nos módulos de origem (omitidas do catálogo em vez de repetir número solto):
    # - streets.py: pontos de path (2..32), distância mínima entre pontos (1 m), folga de comprimento
    #   (width+1 m), folga do canteiro (width-4 m), mínimo do retorno (edge+1 m), limite de name (48),
    #   faixa dos canais de color (0..1).
    # - district.py: faixa de angle (-45..45 deg) em _angle e valores de turn (range(4)) em _instance.
    street_units = dict(
        width='m', sidewalk='m', median='m', corner='m', turnaround='m',
        curb='m', drains='m', spacing='m', range='m', planting='m',
    )
    street_fields = {}
    for name in streets.FIELDS:
        if name == 'kind':
            street_fields[name] = dict(values=['', *streets.KINDS])
        elif name == 'path':
            street_fields[name] = dict(type='list', unit='m')
        elif name == 'name':
            street_fields[name] = dict(type='string')
        elif name in streets.RANGES:
            lo, hi = streets.RANGES[name]
            entry = dict(min=lo, max=hi)
            if name in streets.COUNTS:
                entry['type'] = 'int'
            if name in street_units:
                entry['unit'] = street_units[name]
            street_fields[name] = entry
        elif name == 'floor':
            street_fields[name] = dict(values=list(streets.FLOORS))
        elif name == 'color':
            street_fields[name] = dict(type='vec3')
        elif name in streets.TOGGLES:
            street_fields[name] = dict(type='bool')
        else:
            street_fields[name] = {}
    scenery_fields = {}
    for name in district._SCENERY:
        if name == 'kind':
            scenery_fields[name] = dict(values=list(scenery.KINDS))
        elif name == 'color':
            scenery_fields[name] = dict(values=list(scenery.COLORS))
        elif name == 'turn':
            scenery_fields[name] = dict(type='int')
        elif name == 'lamp':
            scenery_fields[name] = dict(type='bool')
        elif name == 'angle':
            scenery_fields[name] = dict(type='number', unit='deg')
        else:
            scenery_fields[name] = {}
    return dict(
        operations={
            op: dict(required=list(spec['required']), optional=list(spec['optional']))
            for op, spec in DISTRICT_SPECS.items()
        },
        streets=dict(
            kinds=dict(streets.KINDS),
            floors=dict(streets.FLOORS),
            toggles=dict(streets.TOGGLES),
            counts=list(streets.COUNTS),
            max_length=dict(max=streets._LONGEST, unit='m'),
            defaults={kind: deepcopy(streets.defaults(kind)) for kind in ('', *streets.KINDS)},
            fields=street_fields,
            furniture={
                name: dict(half_width=half_w, half_depth=half_d, height=height, sound=sound)
                for name, (half_w, half_d, height, sound) in furniture.SIZE.items()
            },
        ),
        scenery=dict(
            kinds=dict(scenery.KINDS),
            colors=dict(scenery.COLORS),
            least={kind: dict(side=side, height=height, unit='m') for kind, (side, height) in scenery.LEAST.items()},
            fields=scenery_fields,
        ),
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
        units=dict(length='m', angle='deg', speed='m/s', impulse='N·s', memory='MiB', deviation='px', time='h'),
        sections=dict(
            district=_district_catalog(),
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
            blueprint=dict(maps=['graphs', 'bindings'], nodes=sorted(blueprint.catalog()),
                           library=[entry['id'] for entry in library_blueprints.all_ready()],
                           sets={entry['id']: entry['prontos'] for entry in library_blueprints.sets()}),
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
    if section == 'district':
        if not doc.neighborhood:
            raise Invalid('district', 'source', 'planta isolada não tem lotes nem ruas',
                          'Use --district com um arquivo de bairro')
        lots = {row['id']: row for row in doc.data['buildings']}
        if entity is None:
            content = lots
        elif entity not in lots:
            raise Invalid(entity, 'district', 'lote não encontrado no bairro',
                          'Consulte change show --section district')
        else:
            content = lots[entity]
    elif section == 'studio':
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
    if 'buildings' in report:
        affected.add('district')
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
    group.add_argument('--district', help='Bairro (district.json); padrão: o bairro do projeto ou, sem ele, a planta')


def register(commands):
    group = commands.add_parser(
        'change',
        help='Proposta única de bairro, cena, planta, blueprint, conteúdo e studio',
        description='Ordem: district, construction, content, studio (JSON Merge Patch RFC 7386 com poda de objetos esvaziados por null e limpeza de padrões), blueprint e scene.',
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
