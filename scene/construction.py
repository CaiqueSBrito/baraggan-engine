"""Autoria estrutural em metros locais. A folha 2D é uma projeção do mesmo Plan usado no bake."""
from copy import deepcopy

import house
import partitions
import stretch
from structure import vector


FIELDS = ('walls', 'members', 'stairs', 'extraStairs')
SLABS = ('floorCore', 'ceilingCore', 'flooring', 'ceiling')
ROOM = ('id', 'rect', 'floor', *SLABS)
_KEPT = (*ROOM, 'boxes')  # Os armários fixos entram na planta porque andam com as paredes.


def design(data):
    result = {k: data[k] for k in FIELDS if k in data}
    result['rooms'] = {name: {k: room[k] for k in _KEPT if k in room} for name, room in data['rooms'].items()}
    return result


def replace(data, layout):
    if not isinstance(layout, dict) or layout.keys() - {'rooms', *FIELDS} or not isinstance(layout.get('rooms'), dict):
        raise ValueError('Planta de edição inválida')
    rooms = {}
    # O cliente ordena chaves JSON. Manter a ordem dos modelos e das portas
    # existentes: seus índices são usados no histórico e na simulação.
    items = layout['rooms']
    names = [name for name in data['rooms'] if name in items]
    names.extend(name for name in items if name not in data['rooms'])
    for name in names:
        item = items[name]
        if not name.strip() or len(name.encode()) >= 48 or not isinstance(item, dict) or item.keys() - set(_KEPT):
            raise ValueError('Cômodo inválido; use um nome de até 47 bytes')
        old = data['rooms'].get(name, {})
        if old and any(item.get(k) != old.get(k) for k in ('id', 'floor')):
            raise ValueError(f'{name}: a edição da planta não pode substituir o cômodo')
        rooms[name] = {k: v for k, v in old.items() if k not in ROOM} | item
    for name in data['rooms'].keys() - rooms.keys():
        if data['rooms'][name].keys() - set(ROOM):
            raise ValueError(f'{name}: remova os elementos do cômodo antes de apagá-lo')
    for k in FIELDS:
        if k in layout:
            data[k] = layout[k]
        else:
            data.pop(k, None)
    data['rooms'] = rooms


def source(doc, root):
    if not doc.neighborhood:
        return doc.data, None
    spec = next(b for b in doc.data['buildings'] if b['id'] == root)
    data = house.read_json(doc.path.parent / spec['plan'])
    if 'construction' in spec:
        replace(data, spec['construction'])
    if 'color' in spec:
        data['facade'] = spec['color']
    return data, spec


def recorded(doc, root):
    """A planta como está gravada, com a mesma ordem de chaves: desfazer devolve os mesmos bytes."""
    if doc.neighborhood:
        spec = next(b for b in doc.data['buildings'] if b['id'] == root)
        if 'construction' in spec:
            return spec['construction']
    return design(source(doc, root)[0])


def stage(doc, data, root, layout):
    if not doc.neighborhood:
        replace(data, layout)
        return
    spec = next(b for b in data['buildings'] if b['id'] == root)
    base = house.read_json(doc.path.parent / spec['plan'])
    if layout == design(base):
        spec.pop('construction', None)
    else:
        spec['construction'] = layout


def plan(doc, root, hits):
    data, spec = source(doc, root)
    if spec:
        return house.load(doc.path.parent / spec['plan'], root, spec['position'],
                          data=dict(data, impacts=hits), overrides=spec.get('overrides'))
    return house.load(doc.path, data=dict(data, impacts=hits))


def edit(layout, building, action):
    result = deepcopy(layout)
    op = action['op']
    target = building.entities.get(action.get('id'))
    rooms = result['rooms']
    if op == 'room':
        name = action['name'].strip()
        if not name or name in rooms:
            raise ValueError('Escolha um nome único para o cômodo')
        n = 1
        while f'{building.id}/room/comodo-{n}' in building.entities:
            n += 1
        rooms[name] = dict(id=f'comodo-{n}', floor=action['floor'], rect=action['rect'])
    elif target and target.kind == 'room' and op in ('slab', 'remove'):
        name = target.components['name']
        if op == 'slab':
            rooms[name].update({k: action[k] for k in SLABS})
        else:
            del rooms[name]
            # Descartar as edições das faces exclusivas da peça removida.
            for path in list(result.get('walls', {})):
                wall = building.entities.get(f'{building.id}/{path}')
                if wall and target.id in wall.rooms:
                    del result['walls'][path]
    elif op == 'stretch':
        stretch.apply(result, building, action)
    elif op == 'stairs' or op == 'remove' and target and target.kind == 'stairs':
        floor = action['floor'] if op == 'stairs' else target.components['floor']
        if op == 'stairs':
            left, first, right, last = vector(action['rect'], building.id, 'rect', 4)
        if not floor:
            if op == 'remove':
                result.pop('stairs', None)
                for path in list(result.get('walls', {})):
                    if path.startswith('stairs/'):
                        del result['walls'][path]
            else:
                result['stairs'] = [left, right, first, last]
        else:
            flights = [s for s in result.get('extraStairs', []) if s['floor'] != floor]
            if op == 'stairs':
                flights.append(dict(floor=floor, rect=action['rect']))
            if flights:
                result['extraStairs'] = flights
            else:
                result.pop('extraStairs', None)
    else:
        partitions.edit(result, building, action)
    if not result.get('walls'):
        result.pop('walls', None)
    return result


def sheet(plan):
    items = plan.building.entities
    result = dict(rooms=[], walls=[], members=[], stairs=[], damage=plan.damage)
    for key, entity in items.items():
        c = entity.components
        if entity.kind == 'room':
            result['rooms'].append(dict(c, id=key, supports=items[key+'/floor'].components['supports'],
                                        ceilingSupports=items[key+'/ceiling'].components['supports']))
        elif entity.kind in ('wall', 'passage', 'pillar', 'beam'):
            row = dict(id=key, floor=c['floor'], a=c['a'], b=c['b'], core=c['damage']['core'], supports=c['supports'])
            if entity.kind in ('wall', 'passage'):
                result['walls'].append(dict(row, bearing=c['bearing'], height=c['height'], thickness=c['thickness'],
                                            opening=c['gapKind'], center=c['gapCenter'], width=c['gapWidth'], reverse=c['reverse']))
            else:
                result['members'].append(dict(row, kind=entity.kind))
        elif entity.kind == 'stairs':
            left, right, first, last = c['rect']
            result['stairs'].append(dict(id=key, floor=c['floor'], rect=[left, first, right, last], supports=c['supports']))
    return result
