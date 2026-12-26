"""Mesmos modelos e vínculos no teste do editor e no jogador independente."""
import json
from pathlib import Path
import struct
import sys

import acoustics
import bake
import blueprint
import editing
import library
import mirrors
import models
import project
import seats
import studio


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


def doors(building):
    """Portas na ordem de `plan.doors`: a porta `i` do pacote é o corpo `i`."""
    return [entity.id for entity in building.entities.values() if entity.kind == 'door']


def prepare(doc, d, root, entities, index, previous=None, *, ready=True):
    if ready:
        studio.validate_finishes(doc, d, entities, layers=index['layers'], root=root)
    key = model_key(d, root)
    if previous and previous[0] == key:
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
    data = dict(entities=local, names=names, removed=ranges, layers=index['layers'], lamps=index['lamps'],
                root=root, devices=devices(d, local), sound=acoustics.resolve(d, index, root),
                ambients=ambients)
    if ready:  # Antes disso, o pacote ainda tem as portas da planta anterior.
        data['doors'] = doors(doc.buildings[root])
    seated = seats.find(doc.path, d, entities)
    if seated:
        data['seats'] = seated
    mirrored = mirrors.find(doc.path, d, entities)
    if mirrored:
        data['mirrors'] = mirrored
    slip = acoustics.slips(d, index, root)
    if any(slip):
        data['slips'] = slip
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
    if 'motion' in d:
        data['studio']['motion'] = d['motion']
    for section in ('players', 'rules', 'properties'):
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
