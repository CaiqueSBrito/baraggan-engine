"""Amostras compactas para a miniatura animada do esqueleto, inclusive GLB sem malha."""
from math import ceil, isfinite
from types import SimpleNamespace

import numpy as np

from bake import node_transform
from species_mesh import CHANNELS, _sample, _worlds

_PREVIEW_RATE = 12
_PREVIEW_LIMIT = 49


def _values(glb, sampler, times, rotation):
    keys = glb.accessor(sampler['input'])[:, 0].astype(np.float64)
    values = glb.accessor(sampler['output']).astype(np.float64)
    method = sampler.get('interpolation', 'LINEAR')
    if method in ('LINEAR', 'STEP'):
        return _sample(times, keys, values, rotation, method == 'STEP')
    if method != 'CUBICSPLINE':
        raise ValueError(f'Interpolação glTF desconhecida: {method}.')
    points = values.reshape(len(keys), 3, -1)
    low = np.clip(np.searchsorted(keys, times, side='right') - 1, 0, len(keys) - 1)
    high = np.minimum(low + 1, len(keys) - 1)
    span = keys[high] - keys[low]
    at = np.clip(np.divide(times - keys[low], span, out=np.zeros_like(times), where=span > 0), 0, 1)[:, None]
    span = span[:, None]
    square = at * at
    cube = square * at
    # glTF armazena tangente de entrada, valor e tangente de saída. Tangentes são por segundo.
    return ((2 * cube - 3 * square + 1) * points[low, 1]
            + (cube - 2 * square + at) * span * points[low, 2]
            + (-2 * cube + 3 * square) * points[high, 1]
            + (cube - square) * span * points[high, 0])


def _skeleton(document, targets):
    nodes = document['nodes']
    parents = [-1] * len(nodes)
    for index, node in enumerate(nodes):
        for child in node.get('children', ()):
            parents[child] = index
    joints = {joint for skin in document.get('skins', ()) for joint in skin['joints']}
    shown = joints | targets
    # Inclui ancestrais que não são juntas do skin: podem mover o conjunto inteiro.
    order, visited = [], set()
    for index in sorted(shown):
        chain, seen = [], set()
        while index != -1 and index not in visited:
            if index in seen:
                raise ValueError('Hierarquia de animação circular.')
            chain.append(index)
            seen.add(index)
            index = parents[index]
        order.extend(reversed(chain))
        visited.update(seen)
    world, tree = {}, {}
    for index in order:
        parent = parents[index]
        local = node_transform(nodes[index])
        world[index] = local if parent == -1 else world[parent] @ local
        tree[index] = parent, world[index]
    return SimpleNamespace(tree=tree, nodes=nodes)


def sample(glb, name, times, shown=()):
    """(esqueleto, matrizes de mundo por nó) do clipe `name` nos instantes `times` da fonte."""
    matches = [item for item in glb.data.get('animations', ()) if (item.get('name') or '').strip() == name]
    if len(matches) != 1:
        raise ValueError(f'O nome de clipe “{name}” precisa identificar uma única animação.')
    animation, = matches
    tracks = {}
    for channel in animation['channels']:
        target = channel['target']
        kind = target['path']
        if kind not in CHANNELS or 'node' not in target:
            continue
        sampler = animation['samplers'][channel['sampler']]
        tracks.setdefault(target['node'], {})[kind] = _values(glb, sampler, times, kind == 'rotation')
    loaded = _skeleton(glb.data, set(tracks) | set(shown))
    return loaded, _worlds(loaded, tracks, len(times))


def timeline(start, stop, speed=1., reverse=False):
    """(duração de reprodução, instantes na fonte) de uma prévia; `start` e `stop` são segundos na fonte."""
    duration = (stop - start) / speed
    if not isfinite(duration) or duration < 0:
        raise ValueError('Duração de prévia inválida.')
    frames = (min(_PREVIEW_LIMIT, max(2, ceil(min(duration, 4) * _PREVIEW_RATE) + 1))
              if duration else 1)
    a, b = (stop, start) if reverse else (start, stop)
    return duration, np.linspace(a, b, frames)


def build(glb, name, *, start, stop, speed=1., reverse=False, loop=False):
    """`start` e `stop` são segundos na fonte; `duration` é tempo de reprodução."""
    duration, times = timeline(start, stop, speed, reverse)
    loaded, worlds = sample(glb, name, times)
    frames = len(times)
    positions = np.empty((frames, len(worlds), 3), dtype=np.float32)
    indices = {index: i for i, index in enumerate(worlds)}
    for index, matrix in worlds.items():
        positions[:, indices[index], :] = matrix[:, :3, 3]
    if not np.isfinite(positions).all():
        raise ValueError('O esqueleto tem posições inválidas na miniatura.')
    return dict(duration=duration, loop=bool(loop),
                parents=[indices.get(loaded.tree[i][0], -1) for i in worlds],
                names=[loaded.nodes[i].get('name') or f'Nó {i}' for i in worlds],
                frames=positions.tolist())
