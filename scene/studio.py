"""Autoria da biblioteca e dos circuitos, na própria planta ou bairro."""
from copy import deepcopy
from math import cos, radians, sin
from pathlib import Path

import blueprint
import editing
from structure import bounds, key, number, vector


SECTIONS = ('imports', 'instances', 'prefabs', 'graphs', 'bindings')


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
    if not isinstance(d, dict) or set(d) - {'removed'} != set(SECTIONS) or not all(isinstance(v, dict) for v in d.values()):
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


def validate(doc, d):
    items = entities(doc, d)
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
        lights = {name for name, item in items.items() if item.get('mount') == owner}
        lights.add(owner+'/light')
        for trigger, binding in d['bindings'].items():
            if trigger != owner and not lights.isdisjoint(binding['refs'].values()):
                raise ValueError(f'Troque a luz ou remova o vínculo de {trigger} antes de apagar este modelo.')
        d['bindings'].pop(owner, None)
        if owner in d['instances']:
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
