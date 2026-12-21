"""Mesmos modelos e vínculos no teste do editor e no jogador independente."""
import json
from pathlib import Path
import struct
import sys

import bake
import editing
import models
import studio


def block(value):
    raw = json.dumps(value, ensure_ascii=False, separators=(',', ':'), allow_nan=False).encode()
    return struct.pack('<I', len(raw)) + raw


def model_key(d, root):
    used = {item['resource'] for name, item in d['instances'].items() if name.startswith(root+'/')}
    return sorted((name, d['imports'].get(name, {}).get('digest')) for name in used)


def prepare(doc, d, root, entities, previous=None):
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
    return dict(entities=local, names=names), payload, (key, names)


def build(source, output):
    doc = editing.Document(source)
    d = studio.contents(doc.data)
    items = studio.validate(doc, d)
    data, payload, _ = prepare(doc, d, 'A', items)
    data['studio'] = {k: d[k] for k in ('instances', 'graphs', 'bindings')}
    with bake.staged(output) as file:
        file.write(block(data))
        file.write(struct.pack('<I', len(payload)))
        file.write(payload)
        bake.replace(file, output)


if __name__ == '__main__':
    build(Path(sys.argv[1]), Path(sys.argv[2]))
