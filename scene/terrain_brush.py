"""Pincel de escultura do terreno: um gesto vira deltas de altura em metros, sem tocar na grade.

O gesto é um dicionário com a ferramenta e os campos dela. `stroke` devolve só os deltas não nulos, por chave
global 'i,j', e nunca altera as alturas recebidas. Tudo segue coordenadas globais do bairro."""
from hashlib import blake2s
from math import ceil, floor, isfinite, sqrt

import numpy as np

from structure import Invalid, number, vector


_OWNER = 'terrain'
_COMMON = ('tool', 'path', 'radius', 'strength', 'softness')
_EXTRA = {'raise': ('amount',), 'lower': ('amount',), 'smooth': (), 'level': ('height',),
          'ramp': ('heights',), 'noise': ('seed', 'frequency', 'amplitude'),
          'erosion': ('talus', 'iterations')}
MAX_ITERATIONS = 64  # Passos de erosão por gesto.


def stroke(grid, heights, gesture, mask=None):
    _check(gesture)
    origin_x, origin_z = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    ny, nx = heights.shape
    if mask is not None:
        mask = _check_mask(mask, heights.shape)
    radius = float(gesture['radius'])
    tool = gesture['tool']
    strength = float(gesture['strength'])
    softness = float(gesture['softness'])
    corners = {}
    weights = {}
    out = {}
    try:
        touched = _touch(gesture['path'], radius, origin_x, origin_z, spacing, nx, ny)
        for j, i in sorted(touched):
            distance2, t = touched[(j, i)]
            weight = strength * _falloff(sqrt(distance2), radius, softness)
            if mask is not None:
                weight *= float(mask[j, i])
            if weight == 0.:
                continue
            if tool == 'erosion':
                weights[(j, i)] = weight
                continue
            x = origin_x + i*spacing
            z = origin_z + j*spacing
            delta = _raw(tool, gesture, heights, i, j, t, x, z, corners) * weight
            if not isfinite(delta):
                raise Invalid(_OWNER, 'gesture', 'delta não finito', 'Use valores menores para o gesto ou a grade')
            if delta != 0.:
                out[f'{i},{j}'] = delta
        if weights:
            out = _erode(heights, weights, float(gesture['talus']), gesture['iterations'])
    except OverflowError:
        raise Invalid(_OWNER, 'gesture', 'cálculo do gesto fora da faixa numérica', 'Use coordenadas e frequências menores')
    return out


def _check(gesture):
    if not isinstance(gesture, dict):
        raise Invalid(_OWNER, 'gesture', 'gesto inválido', 'Use um dicionário com a ferramenta e seus campos')
    tool = gesture.get('tool')
    if not isinstance(tool, str) or tool not in _EXTRA:
        raise Invalid(_OWNER, 'tool', f'ferramenta desconhecida: {tool}', 'Use ' + ', '.join(_EXTRA))
    allowed = {*_COMMON, *_EXTRA[tool]}
    missing = sorted(allowed - gesture.keys())
    if missing:
        raise Invalid(_OWNER, missing[0], 'campo ausente', f'Informe {missing[0]} para a ferramenta {tool}')
    unknown = sorted(gesture.keys() - allowed)
    if unknown:
        raise Invalid(_OWNER, unknown[0], 'campo não aceito por esta ferramenta', 'Remova o campo ou troque a ferramenta')
    path = gesture['path']
    if not isinstance(path, list) or not path:
        raise Invalid(_OWNER, 'path', 'caminho vazio', 'Use ao menos um ponto [x, z] em metros')
    for point in path:
        vector(point, _OWNER, 'path', 2)
    if tool == 'ramp' and (len(path) != 2 or path[0] == path[1]):
        raise Invalid(_OWNER, 'path', 'rampa precisa de dois pontos distintos', 'Informe exatamente dois pontos [x, z] diferentes')
    if number(gesture['radius'], _OWNER, 'radius') <= 0:
        raise Invalid(_OWNER, 'radius', 'raio fora do intervalo', 'Use um valor maior que zero')
    for name in ('strength', 'softness'):
        if not 0 <= number(gesture[name], _OWNER, name) <= 1:
            raise Invalid(_OWNER, name, 'valor fora do intervalo', 'Use de 0 a 1')
    if tool in ('raise', 'lower'):
        _non_negative(gesture, 'amount')
    elif tool == 'level':
        number(gesture['height'], _OWNER, 'height')
    elif tool == 'ramp':
        vector(gesture['heights'], _OWNER, 'heights', 2)
    elif tool == 'noise':
        seed = gesture['seed']
        if type(seed) is not int or not 0 <= seed <= 0xFFFFFFFF:
            raise Invalid(_OWNER, 'seed', 'semente fora do intervalo', 'Use um inteiro de 0 a 4294967295')
        if number(gesture['frequency'], _OWNER, 'frequency') <= 0:
            raise Invalid(_OWNER, 'frequency', 'frequência fora do intervalo', 'Use um valor maior que zero')
        _non_negative(gesture, 'amplitude')
    elif tool == 'erosion':
        if number(gesture['talus'], _OWNER, 'talus') <= 0:
            raise Invalid(_OWNER, 'talus', 'desnível fora do intervalo', 'Use um valor em metros maior que zero')
        iterations = gesture['iterations']
        if type(iterations) is not int or not 1 <= iterations <= MAX_ITERATIONS:
            raise Invalid(_OWNER, 'iterations', 'iterações fora do intervalo', f'Use um inteiro de 1 a {MAX_ITERATIONS}')


def _check_mask(mask, shape):
    try:
        array = np.asarray(mask)
    except (TypeError, ValueError):
        raise Invalid(_OWNER, 'mask', 'máscara não converte para array', 'Use uma matriz numérica da mesma forma da grade')
    if array.dtype != np.bool_ and (not np.issubdtype(array.dtype, np.number) or np.issubdtype(array.dtype, np.complexfloating)):
        raise Invalid(_OWNER, 'mask', 'dtype de máscara inválido', 'Use valores booleanos ou reais')
    if array.shape != shape:
        raise Invalid(_OWNER, 'mask', f'forma {array.shape} diferente de {shape}', 'Use uma máscara da mesma forma da grade de alturas')
    if not np.all(np.isfinite(array)) or np.any(array < 0) or np.any(array > 1):
        raise Invalid(_OWNER, 'mask', 'valor de máscara fora de [0, 1]', 'Use valores finitos de 0 a 1')
    return array


def _non_negative(gesture, name):
    if number(gesture[name], _OWNER, name) < 0:
        raise Invalid(_OWNER, name, 'valor negativo', 'Use zero ou um valor positivo em metros')


def _touch(path, radius, origin_x, origin_z, spacing, nx, ny):
    """Mapeia cada célula tocada à menor distância ao traçado, com a projeção do segmento que venceu.

    Só visita a caixa de cada segmento dilatada pelo raio, recortada à grade. Empate fica com o primeiro segmento.
    """
    r2 = radius*radius
    segments = list(zip(path, path[1:])) or [(path[0], path[0])]
    best = {}
    for (ax, az), (bx, bz) in segments:
        i0 = max(0, ceil((min(ax, bx) - radius - origin_x) / spacing))
        i1 = min(nx-1, floor((max(ax, bx) + radius - origin_x) / spacing))
        j0 = max(0, ceil((min(az, bz) - radius - origin_z) / spacing))
        j1 = min(ny-1, floor((max(az, bz) + radius - origin_z) / spacing))
        dx, dz = bx-ax, bz-az
        length2 = dx*dx + dz*dz
        for j in range(j0, j1+1):
            pz = origin_z + j*spacing
            for i in range(i0, i1+1):
                px = origin_x + i*spacing
                t = min(1., max(0., ((px-ax)*dx + (pz-az)*dz) / length2)) if length2 else 0.
                qx, qz = ax + t*dx, az + t*dz
                distance2 = (px-qx)**2 + (pz-qz)**2
                if distance2 > r2:
                    continue
                current = best.get((j, i))
                if current is None or distance2 < current[0]:
                    best[(j, i)] = (distance2, t)
    return best


def _falloff(distance, radius, softness):
    if softness == 0.:
        return 1. if distance <= radius else 0.
    ratio = distance / radius
    edge = 1. - softness
    if ratio >= 1.:
        return 0.
    if ratio <= edge:
        return 1.
    x = (ratio - edge) / softness
    return 1. - x*x*(3. - 2.*x)


def _raw(tool, gesture, heights, i, j, t, x, z, corners):
    """Delta da ferramenta antes do peso. Suavizar e nivelar miram a altura original, sem mutar a entrada."""
    if tool == 'raise':
        return float(gesture['amount'])
    if tool == 'lower':
        return -float(gesture['amount'])
    current = float(heights[j, i])
    if tool == 'smooth':
        return _mean_around(heights, i, j) - current
    if tool == 'level':
        return float(gesture['height']) - current
    if tool == 'ramp':
        y0, y1 = (float(v) for v in gesture['heights'])
        return y0 + (y1 - y0)*t - current
    frequency = float(gesture['frequency'])
    return float(gesture['amplitude']) * _noise(int(gesture['seed']), x*frequency, z*frequency, corners)


def _erode(heights, weights, talus, iterations):
    """Erosão térmica: o desnível acima de `talus` escorre entre vizinhos ortogonais, conservando o volume.

    `weights` traz por (j, i) a força já multiplicada por borda e máscara; cada par usa o menor peso dos dois,
    então nada entra nem sai da área tocada. Os pares de um passo leem todos a mesma altura.
    """
    j0, i0 = min(j for j, _ in weights), min(i for _, i in weights)
    j1, i1 = max(j for j, _ in weights) + 1, max(i for _, i in weights) + 1
    base = heights[j0:j1, i0:i1].astype(np.float64)
    weight = np.zeros(base.shape)
    for (j, i), value in weights.items():
        weight[j-j0, i-i0] = value
    across = np.minimum(weight[:, :-1], weight[:, 1:]) / 8.
    along = np.minimum(weight[:-1], weight[1:]) / 8.
    moved = np.zeros(base.shape)
    for _ in range(iterations):
        current = base + moved
        flow_x, flow_z = np.diff(current, axis=1), np.diff(current, axis=0)
        flow_x = (flow_x - np.clip(flow_x, -talus, talus)) * across
        flow_z = (flow_z - np.clip(flow_z, -talus, talus)) * along
        if not flow_x.any() and not flow_z.any():
            break
        moved[:, :-1] += flow_x
        moved[:, 1:] -= flow_x
        moved[:-1] += flow_z
        moved[1:] -= flow_z
    return {f'{i+i0},{j+j0}': float(moved[j, i]) for j, i in np.argwhere(moved)}


def _mean_around(heights, i, j):
    ny, nx = heights.shape
    block = heights[max(0, j-1):min(ny, j+2), max(0, i-1):min(nx, i+2)]
    return float(block.sum(dtype=np.float64)) / block.size


def _noise(seed, px, pz, corners):
    i0, j0 = floor(px), floor(pz)
    fx, fz = _smooth(px - i0), _smooth(pz - j0)
    a = _corner(seed, i0, j0, corners)
    b = _corner(seed, i0+1, j0, corners)
    c = _corner(seed, i0, j0+1, corners)
    d = _corner(seed, i0+1, j0+1, corners)
    low = a + (b - a)*fx
    high = c + (d - c)*fx
    return low + (high - low)*fz


def _corner(seed, i, j, corners):
    value = corners.get((i, j))
    if value is None:
        digest = blake2s(f'{seed}:{i}:{j}'.encode('ascii'), digest_size=4).digest()
        value = int.from_bytes(digest, 'little') / 2147483647.5 - 1.
        corners[(i, j)] = value
    return value


def _smooth(t):
    return t*t*(3. - 2.*t)
