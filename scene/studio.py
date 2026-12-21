"""Autoria da biblioteca e dos circuitos, na própria planta ou bairro."""
from copy import deepcopy
from math import cos, radians, sin
from pathlib import Path

import blueprint
import editing
from structure import Invalid, bounds, key, number, vector


SECTIONS = ('imports', 'instances', 'prefabs', 'graphs', 'bindings')

# Rótulos fixos das camadas 0 a 5 do atlas de casa.
_RESERVED_LAYERS = {'vidro', 'linho', 'atlas de evidências',
                    'microdetalhe de madeira', 'microdetalhe de cal', 'microdetalhe de tecido'}
_MATERIAL_FIELDS = {'color': (0, 1), 'texture': None, 'relief': (0, 2),
                    'roughness': (0, 1), 'metallic': (0, 1), 'scale': (.1, 10)}
_DECAL_FIELDS = {'position': (-1000, 1000), 'normal': (-1, 1), 'radius': (.02, 3),
                 'color': (0, 1), 'opacity': (0, 1)}
_LIGHT_FIELDS = {'position': (-1000, 1000), 'power': (0, 1000)}
_EXTERIOR_FIELDS = {'sky': (0, 2), 'sun': (0, 2), 'wetness': (0, 2)}


def contents(source):
    return source.get('studio', {section: {} for section in SECTIONS})


def revision(doc):
    # Inclui as plantas referenciadas pelo bairro, não só as substituições locais.
    return editing.digest([doc.data, [e.describe() for b in doc.buildings.values() for e in b.entities.values()]])


def originals(doc):
    result = {}
    for building in doc.buildings.values():
        for entity in building.entities.values():
            if entity.kind not in ('switch', 'light', 'asset'):
                continue
            item = dict(entity.components, kind=entity.kind)
            if entity.kind == 'switch':
                box = bounds(entity.boxes[0])
                item['position'] = [(lo+hi)/2 for lo, hi in box]
                item['half'] = [(hi-lo)/2 for lo, hi in box]
            result[entity.id] = item
    return result


def _model(item, owner, resources):
    if not isinstance(item, dict) or set(item) - {'resource', 'position', 'yaw', 'scale', 'solid', 'light'}:
        raise ValueError(f'{owner}: componente de modelo inválido')
    if not isinstance(item.get('resource'), str) or item['resource'] not in resources:
        raise ValueError(f'{owner}: recurso ausente')
    vector(item.get('position'), owner, 'position')
    if (abs(number(item.get('yaw'), owner, 'yaw')) > editing.MAX_YAW or
            not editing.MIN_SCALE <= number(item.get('scale'), owner, 'scale') <= editing.MAX_SCALE or
            type(item.get('solid')) is not bool):
        raise ValueError(f'{owner}: confira a transformação e a colisão')
    if 'light' in item:
        light = item['light']
        if not isinstance(light, dict) or set(light) != {'offset', 'power'} or number(light['power'], owner, 'power') <= 0:
            raise ValueError(f'{owner}: componente de luz inválido')
        vector(light['offset'], owner, 'offset')


def _offset(item, offset):
    x, y, z = offset
    a = radians(item['yaw'])
    return [v + item['scale'] * d for v, d in zip(item['position'], (x*cos(a)+z*sin(a), y, z*cos(a)-x*sin(a)))]


def _add(result, name, item):
    result[name] = dict(item, kind='asset')
    if 'light' in item:
        light = item['light']
        result[name+'/light'] = dict(kind='light', position=_offset(item, light['offset']), power=light['power'])


def entities(doc, d):
    if (not isinstance(d, dict) or set(d) - {'removed', 'finishes'} != set(SECTIONS) or
            not all(isinstance(v, dict) for k, v in d.items() if k != 'finishes')):
        raise ValueError('Estrutura de biblioteca inválida')
    result = originals(doc)
    resources = {e['resource'] for e in result.values() if e['kind'] == 'asset'}
    # A planta continua sendo a fonte dos recursos e dos índices de edição.
    # Só a ocorrência indicada sai do mapa, inclusive no bairro.
    removed = d.get('removed', {})
    for owner, flag in removed.items():
        if flag is not True or result.get(owner, {}).get('kind') != 'asset':
            raise ValueError(f'{owner}: modelo da planta inválido para remoção')
        del result[owner]
    if removed:
        result = {name: item for name, item in result.items() if item.get('mount') not in removed}
    for name, metadata in d['imports'].items():
        key(name, 'imports')
        if (not isinstance(metadata, dict) or not all(isinstance(metadata.get(k), str) and metadata[k]
                for k in ('file', 'source', 'category', 'digest'))):
            raise ValueError(f'{name}: metadados de importação inválidos')
        file = (doc.path.parent / metadata['file']).resolve()
        if not file.is_relative_to(doc.path.parent) or file.suffix != '.glb' or not file.is_file():
            raise ValueError(f'{name}: GLB local ausente ou fora da pasta da cena')
        resources.add(name)
    lights = {}
    for name, item in d['instances'].items():
        root, sep, local = name.partition('/instance/')
        if not sep or root not in doc.buildings or doc.buildings[root].entities[root].components['classification'] != 'playable':
            raise ValueError(f'{name}: instância fora de casa jogável')
        key(local, name)
        _model(item, name, resources)
        _add(result, name, item)
    for name, item in result.items():
        if item['kind'] == 'light':
            root = name.partition('/')[0]
            lights[root] = lights.get(root, 0) + 1
            if lights[root] > 32:
                raise ValueError(f'{root}: máximo de 32 fontes de luz por residência')
    return result


def _finish_object(value, owner, field, fields=None, *, required=False):
    if not isinstance(value, dict):
        raise Invalid(owner, field, 'objeto inválido', 'Informe um mapa de campos')
    if fields is not None:
        for name in value:
            if name not in fields:
                raise Invalid(owner, f'{field}.{name}', 'campo desconhecido', 'Remova este campo')
        if required:
            for name in fields:
                if name not in value:
                    raise Invalid(owner, f'{field}.{name}', 'campo ausente', 'Informe este campo')
    return value


def _finish_layer(name, owner, field, editable):
    if not isinstance(name, str) or not name.strip() or name != name.strip():
        raise Invalid(owner, field, 'nome de camada inválido', 'Use o nome exato da camada, sem espaços nas pontas')
    if name in _RESERVED_LAYERS or (editable is not None and name not in editable):
        raise Invalid(owner, field, f'camada não editável: {name}', 'Escolha uma camada editável do atlas da casa')


def _finish_controls(value, owner, field, fields, *, required=False, editable=None):
    _finish_object(value, owner, field, fields, required=required)
    for name, control in value.items():
        path = f'{field}.{name}'
        if name == 'texture':
            _finish_layer(control, owner, path, editable)
            continue
        lo, hi = fields[name]
        fix = f'Use valores de {lo:g} a {hi:g}'
        try:
            values = (vector(control, owner, path) if name in ('color', 'position', 'normal')
                      else (number(control, owner, path),))
        except OverflowError:
            raise Invalid(owner, path, 'medida fora do intervalo', fix) from None
        if any(not lo <= v <= hi for v in values):
            raise Invalid(owner, path, 'medida fora do intervalo', fix)
        if name == 'normal' and sum(v*v for v in values) <= 1e-8:
            raise Invalid(owner, path, 'normal nula ou quase nula', 'Informe a direção da superfície')


def validate_finishes(doc, d, items, *, layers=None, root=None):
    """Valida acabamentos usando o mapa de entidades da cena e, se disponível, o atlas da casa."""
    finishes = _finish_object(d.get('finishes', {}), 'studio', 'finishes')
    if root is not None:
        if root not in finishes:
            return
        finishes = {root: finishes[root]}
    editable = set(layers[6:64]) if layers is not None else None
    for owner, item in finishes.items():
        building = doc.buildings.get(owner)
        if building is None or building.entities[owner].components['classification'] != 'playable':
            raise Invalid(owner, 'finishes', 'casa jogável não encontrada', 'Escolha o ID de uma casa jogável')
        _finish_object(item, owner, 'finishes', ('materials', 'decals', 'lights', 'exterior'))
        if 'materials' in item:
            materials = _finish_object(item['materials'], owner, 'finishes.materials')
            if len(materials) > 58:
                raise Invalid(owner, 'finishes.materials', 'camadas demais', 'Edite no máximo 58 camadas')
            for name, material in materials.items():
                path = f'finishes.materials.{name}'
                _finish_layer(name, owner, path, editable)
                _finish_controls(material, owner, path, _MATERIAL_FIELDS, editable=editable)
        if 'decals' in item:
            decals = item['decals']
            if not isinstance(decals, list) or len(decals) > 8:
                raise Invalid(owner, 'finishes.decals', 'lista inválida', 'Informe uma lista de até 8 decalques')
            for i, decal in enumerate(decals):
                _finish_controls(decal, owner, f'finishes.decals[{i}]', _DECAL_FIELDS, required=True)
        if 'lights' in item:
            lights = _finish_object(item['lights'], owner, 'finishes.lights')
            for name, light in lights.items():
                path = f'finishes.lights.{name}'
                if (not isinstance(name, str) or not name.startswith(owner+'/') or
                        items.get(name, {}).get('kind') != 'light'):
                    raise Invalid(owner, path, 'luz não encontrada nesta casa', 'Use o ID completo de uma luz desta casa')
                _finish_controls(light, owner, path, _LIGHT_FIELDS)
        if 'exterior' in item:
            _finish_controls(item['exterior'], owner, 'finishes.exterior', _EXTERIOR_FIELDS)


def validate(doc, d, *, layers=None):
    items = entities(doc, d)
    validate_finishes(doc, d, items, layers=layers)
    blueprint.validate(d, items)
    resources = {e['resource'] for e in originals(doc).values() if e['kind'] == 'asset'} | d['imports'].keys()
    for name, prefab in d['prefabs'].items():
        key(name, 'prefabs')
        if (not isinstance(prefab, dict) or set(prefab) != {'parts', 'bindings'} or
                not isinstance(prefab['parts'], dict) or not prefab['parts'] or not isinstance(prefab['bindings'], dict)):
            raise ValueError(f'{name}: prefab vazio ou inválido')
        local = {}
        for part, item in prefab['parts'].items():
            key(part, name)
            _model(item, name, resources)
            _add(local, 'local/'+part, item)
        blueprint.validate(dict(d, bindings=prefab['bindings']), local)
    return items


def load(path, neighborhood=False):
    doc = editing.Document(path, neighborhood)
    d = contents(doc.data)
    return d, validate(doc, d), revision(doc)


def affected(old, new):
    def changed(section):
        a, b = old.get(section, {}), new.get(section, {})
        return {k for k in a.keys() | b.keys() if a.get(k) != b.get(k)}
    graphs, models = changed('graphs'), changed('imports')
    targets = changed('bindings') | changed('instances') | changed('removed')
    targets.update(changed('finishes'))
    for d in (old, new):
        targets.update(k for k, v in d['bindings'].items() if v['graph'] in graphs)
        targets.update(k for k, v in d['instances'].items() if v['resource'] in models)
    return sorted(targets)


def preview(path, neighborhood, d, revision):
    return editing.Document(path, neighborhood).preview([], studio=d, token=revision)


def apply(path, neighborhood, proposal):
    return editing.Document(path, neighborhood).publish('apply', proposal)


def history(path, neighborhood, redo):
    return editing.Document(path, neighborhood).publish('redo' if redo else 'undo')


def _remap(binding, names):
    if any(target not in names for target in binding['refs'].values()):
        raise ValueError('Inclua também os modelos com as luzes vinculadas. Um prefab não guarda IDs de outra casa.')
    return dict(graph=binding['graph'], refs={k: names[v] for k, v in binding['refs'].items()})


def arrange(doc, d, root, action):
    op = action['op']
    if op == 'remove':
        owner = action['id']
        items = entities(doc, d)
        if not owner.startswith(root+'/') or items.get(owner, {}).get('kind') != 'asset':
            raise ValueError(f'{owner}: escolha um modelo da casa atual')
        instance = owner in d['instances']
        if instance:
            lights = {owner+'/light'} if 'light' in items[owner] else set()
        else:
            lights = {name for name, item in items.items() if item['kind'] == 'light' and item.get('mount') == owner}
        for trigger, binding in d['bindings'].items():
            if trigger != owner and not lights.isdisjoint(binding['refs'].values()):
                raise ValueError(f'Troque a luz ou remova o vínculo de {trigger} antes de apagar este modelo.')
        if lights:
            validate_finishes(doc, d, items, root=root)
            overrides = d.get('finishes', {}).get(root, {}).get('lights', {})
            for name in lights:
                overrides.pop(name, None)
        d['bindings'].pop(owner, None)
        if instance:
            del d['instances'][owner]
        else:
            d.setdefault('removed', {})[owner] = True
        return []
    if op in ('import', 'reimport'):
        import library
        name = key(action['name'], 'imports')
        if op == 'import':
            if name in d['imports']:
                raise ValueError('ID ocupado. Escolha outro ou use Reimportar.')
            info = action
        else:
            info = d['imports'][name]
        d['imports'][name] = library.import_model(doc.path, Path(info['source']).expanduser(), info['category'])
        return []
    if op == 'prefab':
        name = key(action['name'], 'prefabs')
        if name in d['prefabs']:
            raise ValueError('Esse prefab já existe')
        selected = action['selection']
        if not selected or any(not k.startswith(root+'/') for k in selected):
            raise ValueError('Escolha objetos de uma mesma casa')
        items = entities(doc, d)
        origin = items[selected[0]]['position']
        parts, names = {}, {}
        for i, owner in enumerate(selected):
            item = items[owner]
            part = str(i+1)
            names[owner] = 'local/'+part
            model = dict(resource=item['resource'], yaw=item['yaw'], scale=item['scale'],
                         solid=item.get('solid', item.get('collider') == 'footprint'),
                         position=[a-b for a, b in zip(item['position'], origin)])
            if 'light' in item:
                model['light'] = item['light']
                names[owner+'/light'] = names[owner]+'/light'
            for target, light in items.items():
                if light['kind'] == 'light' and light.get('mount') == owner:
                    model['light'] = dict(offset=light['offset'], power=light['power'])
                    names[target] = names[owner]+'/light'
            parts[part] = model
        bindings = {names[k]: _remap(d['bindings'][k], names) for k in selected if k in d['bindings']}
        d['prefabs'][name] = dict(parts=parts, bindings=bindings)
        return []
    if op not in ('place', 'instantiate'):
        raise ValueError('Operação de biblioteca desconhecida')
    if op == 'place':
        parts = {'1': dict(resource=action['name'], position=[0, 0, 0], yaw=0, scale=1, solid=True)}
        bindings = {}
    else:
        prefab = d['prefabs'][action['name']]
        parts, bindings = prefab['parts'], prefab['bindings']
    names, created = {}, []
    number = 1
    for part, original in parts.items():
        while (owner := f'{root}/instance/item-{number:03}') in d['instances']:
            number += 1
        item = deepcopy(original)
        item['position'] = [a+b for a, b in zip(item['position'], action['position'])]
        d['instances'][owner] = item
        created.append(owner)
        names['local/'+part] = owner
        names['local/'+part+'/light'] = owner+'/light'
    for trigger, binding in bindings.items():
        d['bindings'][names[trigger]] = _remap(binding, names)
    return created
