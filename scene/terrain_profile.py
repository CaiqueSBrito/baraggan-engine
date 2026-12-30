"""Perfil de infraestrutura recomposto a partir do solo anterior, janela a janela.

Cada intervenção vira um peso e uma cota alvo em cada vértice da janela. Em cada vértice vence o maior
peso (empate: fundação, depois via, depois água, depois ID estável) e a cota é aplicada uma única vez.
Vértices fora dos limites de cada intervenção não são tocados."""

from math import ceil, floor, hypot

import numpy as np

import terrain
import terrain_grid
import terrain_infra
from structure import Invalid

MAX_AXIS_POINTS = 100000  # Limite de pontos do eixo recomposto em follow, verificado antes de alocar.

RANK = {'foundation': 3, 'road': 2, 'river': 1, 'lake': 1}


def sample_base(world, x, z, imported=None):
    """Altura do solo anterior ao estágio de infraestrutura em (x, z) metros.

    Compõe só a célula que contém o ponto, com camadas de sculpt e sem infraestrutura."""
    found = terrain_grid.locate(world['grid'], x, z)
    if found is None:
        raise Invalid('perfil', 'path', f'ponto ({x:.3f}, {z:.3f}) fica fora da grade',
                      'Use pontos dentro dos limites da grade')
    i, j, u, v = found
    base = {k: w for k, w in world.items() if k != 'infrastructure'}
    base['layers'] = [layer for layer in world['layers'] if layer['stage'] == 'sculpt']
    heights = terrain.compose(base, bounds=(i, j, i + 1, j + 1), imported=imported)
    return terrain_grid.interpolate(heights, u, v, float(world['grid']['spacing']), world['material']).height


def axis(world, spec, imported=None):
    """Eixo da via em metros: em follow, cada trecho em partes iguais de até um espaçamento, com cota do solo anterior; outros casos mantêm a planta."""
    path = [(float(x), float(z)) for x, z in spec['path']]
    if spec['kind'] != 'road' or spec['mode'] != 'follow':
        return path, levels(world, spec, imported)
    spacing = float(world['grid']['spacing'])
    steps = [max(1, ceil(hypot(bx - ax, bz - az)/spacing)) for (ax, az), (bx, bz) in zip(path, path[1:])]
    if sum(steps) + 1 > MAX_AXIS_POINTS:
        raise Invalid('perfil', 'path', f'trajeto com {sum(steps) + 1} pontos acima do limite',
                      'Encurte o trajeto ou aumente o espaçamento da grade')
    dense = []
    for ((ax, az), (bx, bz)), n in zip(zip(path, path[1:]), steps):
        for k in range(n):
            t = k/n
            dense.append((ax + (bx - ax)*t, az + (bz - az)*t))
    dense.append(path[-1])
    return dense, [sample_base(world, x, z, imported) for x, z in dense]


def levels(world, spec, imported=None):
    """Cotas do eixo: a própria lista em grade, rio e lago; em follow, o solo anterior em cada vértice."""
    if spec['kind'] == 'road' and spec['mode'] == 'follow':
        return [sample_base(world, float(x), float(z), imported) for x, z in spec['path']]
    return [float(v) for v in spec['levels']]


def project(x, z, path, levels):
    """Distância e cota do ponto mais próximo do polilinha, em arrays. Empate fica com o primeiro segmento."""
    x, z = np.broadcast_arrays(np.asarray(x, dtype=np.float64), np.asarray(z, dtype=np.float64))
    best_d2 = np.full(x.shape, np.inf)
    best_level = np.zeros(x.shape)
    for (ax, az), (bx, bz), la, lb in zip(path, path[1:], levels, levels[1:]):
        dx, dz = bx - ax, bz - az
        t = np.clip(((x - ax)*dx + (z - az)*dz)/(dx*dx + dz*dz), 0.0, 1.0)
        d2 = (ax + t*dx - x)**2 + (az + t*dz - z)**2
        closer = d2 < best_d2
        np.copyto(best_d2, d2, where=closer)
        np.copyto(best_level, la + (lb - la)*t, where=closer)
    return np.sqrt(best_d2), best_level


def _inside(x, z, path):
    """Interior pela regra par/ímpar: alterna a cada aresta cruzada à esquerda do ponto."""
    inside = np.zeros(x.shape, dtype=bool)
    for (ax, az), (bx, bz) in zip(path, path[1:]):
        crosses = (az > z) != (bz > z)
        denom = np.where(crosses, bz - az, 1.0)
        xcross = ax + (z - az)*(bx - ax)/denom
        inside ^= crosses & (x < xcross)
    return inside


def _weight(outer, blend):
    """Peso 1 até a borda do núcleo, 1 - smoothstep até blend, zero além; sem divisão por zero."""
    if blend > 0:
        t = np.clip(outer/blend, 0.0, 1.0)
        return 1.0 - t*t*(3.0 - 2.0*t)
    return (outer <= 0.0).astype(np.float64)


def _field(world, spec, imported, x, z):
    """Peso e cota alvo de uma intervenção nos vértices (x, z); None quando ela não altera o solo."""
    kind = spec['kind']
    if kind == 'foundation':
        if spec['mode'] != 'level':
            return None
        x0, z0, x1, z1 = (float(v) for v in spec['rect'])
        dx = np.maximum(np.maximum(x0 - x, x - x1), 0.0)
        dz = np.maximum(np.maximum(z0 - z, z - z1), 0.0)
        weight = _weight(np.hypot(dx, dz), float(spec['blend']))
        return weight, np.full(x.shape, float(spec['height']))
    if kind == 'road':
        path, road_levels = axis(world, spec, imported)
        dist, level = project(x, z, path, road_levels)
        outer = np.maximum(0.0, dist - float(spec['width'])/2)
        return _weight(outer, float(spec['blend'])), level
    path = [(float(px), float(pz)) for px, pz in spec['path']]
    if kind == 'river':
        dist, level = project(x, z, path, levels(world, spec, imported))
        outer = np.maximum(0.0, dist - float(spec['width'])/2)
        return _weight(outer, float(spec['blend'])), level - float(spec['depth'])
    # Lago: interior na cota menos a profundidade; a margem externa sobe até a cota da borda.
    dist, level = project(x, z, path, levels(world, spec, imported))
    inside = _inside(x, z, path)
    outer = np.where(inside, 0.0, dist)
    target = np.where(inside, level - float(spec['depth']), level)
    return _weight(outer, float(spec['blend'])), target


def apply(world, window, heights, imported=None):
    """Recompõe in-place a janela inclusiva (i0, j0, i1, j1) de float64 [j, i] com a infraestrutura."""
    infra = world.get('infrastructure')
    if not infra:
        return
    i0, j0, i1, j1 = window
    ox, oz = (float(v) for v in world['grid']['origin'])
    spacing = float(world['grid']['spacing'])
    full_rank = np.full(heights.shape, -1, dtype=np.int8)
    full_target = np.zeros(heights.shape)
    sum_w = np.zeros(heights.shape)
    sum_wt = np.zeros(heights.shape)
    max_w = np.zeros(heights.shape)
    for ident in sorted(infra):
        spec = infra[ident]
        bi0, bj0, bi1, bj1 = terrain_infra.bounds(world['grid'], spec)
        li, hi = max(i0, bi0), min(i1, bi1)
        lj, hj = max(j0, bj0), min(j1, bj1)
        if li > hi or lj > hj:
            continue
        field = _field(world, spec, imported,
                       *np.meshgrid(ox + np.arange(li, hi + 1, dtype=np.float64)*spacing,
                                    oz + np.arange(lj, hj + 1, dtype=np.float64)*spacing))
        if field is None:
            continue
        weight, target = field
        rank = RANK[spec['kind']]
        section = (slice(lj - j0, hj - j0 + 1), slice(li - i0, hi - i0 + 1))
        full = weight >= 1.0
        frs, fts = full_rank[section], full_target[section]
        take = full & (rank > frs)
        frs[take] = rank
        fts[take] = target[take]
        mw = max_w[section]
        np.maximum(mw, weight, out=mw)
        partial = (weight > 0) & ~full
        odds = np.divide(weight, 1.0 - weight, out=np.zeros_like(weight), where=partial)
        sum_w[section] += odds
        sum_wt[section] += odds*target
    has_full = full_rank >= 0
    amount = max_w
    mean = sum_wt/np.where(sum_w > 0, sum_w, 1.0)
    target = np.where(has_full, full_target, mean)
    touched = amount > 0
    heights[touched] = heights[touched]*(1 - amount[touched]) + target[touched]*amount[touched]
