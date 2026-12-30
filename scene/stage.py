"""Mesmos modelos e vínculos no teste do editor e no jogador independente."""
from copy import deepcopy
import json
from pathlib import Path
import struct
import sys

import acoustics
import bake
import bar_cmd_space
import blueprint
import cast
import editing
import library
import mirrors
import models
import project
import seats
import studio
import vehicle
import vehicle_visual


def block(value):
    raw = json.dumps(value, ensure_ascii=False, separators=(',', ':'), allow_nan=False).encode()
    return struct.pack('<I', len(raw)) + raw


def model_key(d, root):
    used = {item['resource'] for name, item in d['instances'].items() if name.startswith(root+'/')}
    return sorted((name, d['imports'].get(name, {}).get('digest')) for name in used)


def devices(d, entities):
    """Aparelhos ligados aos objetos presentes em `entities`, com a pose que eles têm ali."""
    exported = []
    for name, kind in sorted(d.get('devices', {}).items()):
        if name not in entities:
            continue
        item = entities[name]
        scale = item.get('scale', 1.0)
        scale = [float(v) for v in scale] if isinstance(scale, (list, tuple)) else [float(scale)] * 3
        exported.append(dict(id=name, kind=kind, position=[float(v) for v in item['position']],
                             yaw=float(item.get('yaw', 0.0)), scale=scale))
    return exported


def describe(d, entities, index, prefix=''):
    """Põe em cada modelo o nome que o jogador lê e os colisores que ele tem no pacote."""
    for item in entities.values():
        if item['kind'] == 'asset':
            item['name'] = library.title(d['imports'], item['resource'])
    for obj in index['objects']:
        if obj['bodies'] and (item := entities.get(prefix+obj['path'])):
            item['bodies'] = [obj['body'], obj['bodies']]
    # As peças da planta saem no preparo; as instâncias do Studio o motor é que deixa de desenhar.
    hidden = bar_cmd_space.concealed(d)
    for layer, names in (('objects', d['instances']), ('gameplay', d.get('npcs', {}))):
        if layer in hidden:
            for name in names.keys() & entities.keys():
                entities[name]['concealed'] = True


def doors(building):
    """Portas na ordem de `plan.doors`: a porta `i` do pacote é o corpo `i`."""
    return [entity.id for entity in building.entities.values() if entity.kind == 'door']


def creatures(d, lots, origin=(0, 0, 0)):
    """Criaturas com posições no pacote: a posição soma o lote da casa e tira a origem do pacote.
    Sem casa, a posição já é do mundo. O hospedeiro vira o ID do NPC da mesma casa, que é único no pacote."""
    table = {}
    for cid, item in d.get('creatures', {}).items():
        copy = deepcopy(item)
        house = copy.pop('casa', None)
        shift = lots[house] if house is not None else (0, 0, 0)

        def move(point):
            return [p + s - o for p, s, o in zip(point, shift, origin)]

        copy['posicao'] = move(copy['posicao'])
        if copy.get('territorio') is not None:
            copy['territorio']['centro'] = move(copy['territorio']['centro'])
        for entry in copy.get('memoria', ()):
            entry['posicao'] = move(entry['posicao'])
        host = copy.get('hospedeiro')
        if house is not None and host is not None and f'{house}/npc/{host}' in d.get('npcs', {}):
            copy['hospedeiro'] = f'{house}/npc/{host}'
        table[cid] = copy
    return table


def species(creatures, ready):
    """Fichas publicadas das espécies de `creatures`, por id; vazio quando não há criaturas."""
    species_map = {}
    for cid, item in creatures.items():
        spec_id = item['especie']
        if spec_id in species_map:
            continue
        spec_path = project.CREATURES / f'{spec_id}.json'
        if not spec_path.is_file():
            if ready:
                raise ValueError(f'Espécie "{spec_id}" da criatura "{cid}" não encontrada. Publique a espécie na aba Criaturas.')
            continue
        spec_data = json.loads(spec_path.read_text(encoding='utf-8'))
        if not spec_data.get('publicada'):
            if ready:
                raise ValueError(f'A espécie "{spec_id}" da criatura "{cid}" ainda não está publicada. Publique-a antes de jogar.')
            continue
        species_map[spec_id] = spec_data
    return species_map


def prepare(doc, d, root, entities, index, previous=None, *, ready=True, packed=None):
    if ready:
        studio.validate_finishes(doc, d, entities, layers=index['layers'], root=root)
    key = model_key(d, root)
    if packed is not None:
        geometry, payload = packed
        names = geometry['names']
    elif previous and previous[0] == key:
        names, payload = previous[1], b''
    else:
        names, payload = models.pack(doc.path, d, root)
    local = {k: item for k, item in entities.items() if k.startswith(root+'/')}
    for name in d['bindings'].keys() & local.keys():
        item = local[name]
        if item['kind'] == 'asset' and name not in d['instances']:
            file = project.MODELS / item['resource']
            center, half = editing._shape(item['resource'], file.stat().st_mtime_ns)
            item.update(center=center.tolist(), half=half.tolist())
    for name in d['instances'].keys() & local.keys():
        local[name]['sound'] = acoustics.instance(d, name)
    describe(d, local, index, root+'/')
    removed = d.get('removed', {})
    ranges = [[obj['batch'], obj['count'], obj['body'], obj['bodies']] for obj in index['objects']
              if root+'/'+obj['path'] in removed] if removed else []
    if 'absent' in index:
        ranges.append([0, 0, *index['absent']])
    # Na casa isolada, a zona do pacote leva o nome exibido do cômodo.
    chosen = d.get('ambients', {})
    ambients = {name: chosen[key] for key, (owner, name) in studio.rooms(doc).items() if owner == root and key in chosen}
    # Só as criaturas desta casa e as sem casa entram no pacote, nas coordenadas dele.
    if doc.neighborhood:
        lots = {k: building.entities[k].components['position'] for k, building in doc.buildings.items()}
        origin = lots[root]
    else:
        lots, origin = {root: (0, 0, 0)}, (0, 0, 0)
    own = {cid: item for cid, item in d.get('creatures', {}).items() if item.get('casa') in (None, root)}
    table = creatures(dict(d, creatures=own), lots, origin)
    data = dict(entities=local, names=names, removed=ranges, layers=index['layers'], lamps=index['lamps'],
                root=root, devices=devices(d, local), sound=acoustics.resolve(d, index, root),
                ambients=ambients)
    if ready:  # Antes disso, o pacote ainda tem as portas da planta anterior.
        data['doors'] = doors(doc.buildings[root])
    if packed is None:
        geometry = dict(seats=seats.find(doc.path.parent, d, entities),
                        rests=seats.rests(doc.path.parent, d, local),
                        mirrors=mirrors.find(doc.path.parent, d, entities))
    for field in ('seats', 'rests', 'mirrors'):
        if geometry.get(field):
            data[field] = geometry[field]
    if 'echo' in d.get('exterior', {}):  # Distâncias e memória só valem no bairro.
        data['exterior'] = dict(echo=d['exterior']['echo'])
    slip = acoustics.slips(d, index, root)
    if any(slip):
        data['slips'] = slip
    if (truck := vehicle.load()) is not None:
        data.update(vehicle_visual.package(truck, (0., 0., 0.)))
    if root in d.get('start', {}):
        data['start'] = d['start'][root]
    if table:
        data['creatures'] = table
        data['species'] = species(table, ready)
    return data, payload, (key, names)


def build(source, output, root='A', neighborhood=False):
    doc = editing.Document(source, neighborhood)
    d = studio.contents(doc.data)
    items = studio.validate(doc, d)
    index = json.loads(output.with_suffix('.edit.json').read_bytes())
    data, payload, _ = prepare(doc, d, root, items, index)
    data['studio'] = {k: d[k] for k in ('instances', 'graphs', 'bindings')}
    if 'finishes' in d:
        data['studio']['finishes'] = d['finishes']
    if d.get('treatments'):
        data['studio']['treatments'] = d['treatments']
    if 'motion' in d:
        data['studio']['motion'] = cast.bundle_motion(d['motion'])
    for section in ('players', 'rules', 'properties', 'items', 'actions'):
        if d.get(section):
            data['studio'][section] = d[section]
    if 'npcs' in d:
        npcs = {k: v for k, v in d['npcs'].items() if k.startswith(root+'/npc/')}
        if npcs:
            data['studio']['npcs'] = npcs
    if 'devices' in d:
        devices = {k: v for k, v in d['devices'].items() if k.startswith(root+'/')}
        if devices:
            data['studio']['devices'] = devices
    with bake.staged(output) as file:
        file.write(block(data))
        file.write(struct.pack('<I', len(payload)))
        file.write(payload)
        bake.replace(file, output)


if __name__ == '__main__':
    build(Path(sys.argv[1]), Path(sys.argv[2]))
