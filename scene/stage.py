"""Mesmos modelos e vínculos no teste do editor e no jogador independente."""
import json
import math
from pathlib import Path
import struct
import sys

import bake
import blueprint
import editing
import models
import studio


def block(value):
    raw = json.dumps(value, ensure_ascii=False, separators=(',', ':'), allow_nan=False).encode()
    return struct.pack('<I', len(raw)) + raw


def model_key(d, root):
    used = {item['resource'] for name, item in d['instances'].items() if name.startswith(root+'/')}
    return sorted((name, d['imports'].get(name, {}).get('digest')) for name in used)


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
            file = bake.ASSET_DIR / item['resource']
            center, half = editing._shape(item['resource'], file.stat().st_mtime_ns)
            item.update(center=center.tolist(), half=half.tolist())
    removed = d.get('removed', {})
    ranges = [[obj['batch'], obj['count'], obj['body'], obj['bodies']] for obj in index['objects']
              if root+'/'+obj['path'] in removed] if removed else []
    exported_devices = []
    raw_devices = d.get('devices', {})
    if isinstance(raw_devices, dict):
        for obj_id in sorted(raw_devices):
            if not obj_id.startswith(root+'/') or obj_id not in local:
                continue
            item = local[obj_id]
            pos = item['position']
            yaw = float(item.get('yaw', 0.0))
            half = math.radians(yaw) * 0.5
            rotation = [0.0, math.sin(half), 0.0, math.cos(half)]
            raw_scale = item.get('scale', 1.0)
            if isinstance(raw_scale, (list, tuple)):
                scale = [float(raw_scale[0]), float(raw_scale[1]), float(raw_scale[2])]
            else:
                s = float(raw_scale)
                scale = [s, s, s]
            exported_devices.append({
                'id': obj_id,
                'kind': raw_devices[obj_id],
                'position': [float(pos[0]), float(pos[1]), float(pos[2])],
                'yaw': yaw,
                'rotation': rotation,
                'scale': scale,
            })
    return dict(entities=local, names=names, removed=ranges, layers=index['layers'],
                root=root, devices=exported_devices), payload, (key, names)


def build(source, output, root='A', neighborhood=False):
    doc = editing.Document(source, neighborhood)
    d = studio.contents(doc.data)
    items = studio.validate(doc, d)
    index = json.loads(output.with_suffix('.edit.json').read_bytes())
    data, payload, _ = prepare(doc, d, root, items, index)
    exported = blueprint.to_legacy(d, strict=True)
    data['studio'] = {k: exported[k] for k in ('instances', 'graphs', 'bindings')}
    if 'finishes' in d:
        data['studio']['finishes'] = d['finishes']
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
