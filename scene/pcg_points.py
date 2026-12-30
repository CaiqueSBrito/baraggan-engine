"""Pontos procedurais: sorteio estável, distribuição por área ou caminho e ruído determinístico.

Cada sorteio depende só de (semente, grafo, nó, slot, canal), nunca da ordem de visita. Coordenadas em metros,
no plano XZ do bairro; a origem das células é a origem global, então um recorte gera os mesmos pontos do todo."""
from bisect import bisect_right
from hashlib import blake2s
from json import dumps
from math import atan2, ceil, cos, degrees, floor, hypot, isfinite, pi, sin, sqrt

from structure import Invalid


LIMIT = 100000  # Candidatos ou pontos por operação; checado antes de alocar.
_SKEW = .5*(sqrt(3.)-1.)
_UNSKEW = (3.-sqrt(3.))/6.
CORNER = 30.  # Desvio, em graus, a partir do qual um vértice é canto e a cadeia de módulos recomeça nele.
_GRAD = ((1., 1.), (-1., 1.), (1., -1.), (-1., -1.), (1., 0.), (-1., 0.), (0., 1.), (0., -1.))


def rand(seed, g, n, slot, channel):
    """Número em [0, 1) de um fluxo próprio: canal diferente, valor diferente, sem estado entre chamadas."""
    digest = blake2s(dumps([seed, g, n, slot, channel], separators=(',', ':')).encode(), digest_size=8).digest()
    return int.from_bytes(digest, 'little')/2.**64


def point(slot, x, z, y=0.):
    return {'slot': slot, 'position': [x, y, z], 'normal': [0., 1., 0.], 'scale': 1., 'yaw': 0., 'radius': 0}


def distribute(kind, args, inputs, seed, g, n):
    """Pontos de uma distribuição: 'grid', 'scatter' (área) ou 'along' (caminho), ordenados por slot."""
    if kind == 'grid':
        return _grid(args, inputs, n)
    if kind == 'scatter':
        return _scatter(args, inputs, seed, g, n)
    if kind == 'along':
        return _along(args, inputs, g, n)
    raise Invalid(n, 'kind', f'distribuição desconhecida: {kind}', 'Use grid, scatter ou along')


def noise(kind, x, z, frequency, seed, g, n):
    """Ruído em [0, 1] na posição (x, z): 'perlin', 'simplex' ou 'worley' (F1). Cada família tem seus gradientes."""
    if not isfinite(frequency) or frequency <= 0:
        raise Invalid(n, 'frequency', 'frequência não positiva', 'Use um número maior que zero')
    px, pz = x*frequency, z*frequency
    if kind == 'perlin':
        return _perlin(px, pz, seed, g, n)
    if kind == 'simplex':
        return _simplex(px, pz, seed, g, n)
    if kind == 'worley':
        return _worley(px, pz, seed, g, n)
    raise Invalid(n, 'kind', f'ruído desconhecido: {kind}', 'Use perlin, simplex ou worley')


def _spacing(args, n):
    value = args.get('spacing')
    if type(value) not in (float, int) or not isfinite(value) or value <= 0:
        raise Invalid(n, 'spacing', 'espaçamento não positivo', 'Use um número maior que zero em metros')
    return float(value)


def _area(inputs, n):
    rect = inputs.get('area')
    if not isinstance(rect, (list, tuple)) or len(rect) != 4 or any(type(v) not in (float, int) or not isfinite(v) for v in rect):
        raise Invalid(n, 'area', 'retângulo inválido', 'Use [x0, z0, x1, z1] com números finitos')
    x0, z0, x1, z1 = (float(v) for v in rect)
    if x0 >= x1 or z0 >= z1:
        raise Invalid(n, 'area', 'retângulo vazio ou invertido', 'Use x0 < x1 e z0 < z1')
    return x0, z0, x1, z1


def _path(inputs, n):
    path = inputs.get('path')
    if not isinstance(path, (list, tuple)) or len(path) < 2:
        raise Invalid(n, 'path', 'caminho com menos de dois pontos', 'Use uma lista de pares [x, z]')
    out = []
    for p in path:
        if not isinstance(p, (list, tuple)) or len(p) != 2 or any(type(v) not in (float, int) or not isfinite(v) for v in p):
            raise Invalid(n, 'path', 'ponto de caminho inválido', 'Use pares [x, z] com números finitos')
        out.append((float(p[0]), float(p[1])))
    return out


def _grid(args, inputs, n):
    s = _spacing(args, n)
    x0, z0, x1, z1 = _area(inputs, n)
    # Centros (i+.5)*s no semiaberto [x0, x1): i de ceil(x0/s-.5) até antes de ceil(x1/s-.5).
    i0, i1 = ceil(x0/s-.5), ceil(x1/s-.5)
    j0, j1 = ceil(z0/s-.5), ceil(z1/s-.5)
    if (i1-i0)*(j1-j0) > LIMIT:
        raise Invalid(n, 'area', f'{(i1-i0)*(j1-j0)} pontos acima do limite de {LIMIT} (início em {x0}, {z0})',
                      'Aumente o espaçamento ou reduza a área')
    return [point(f'{i},{j}', (i+.5)*s, (j+.5)*s) for j in range(j0, j1) for i in range(i0, i1)]


def _scatter(args, inputs, seed, g, n):
    s = _spacing(args, n)
    attempts, density = args.get('attempts'), args.get('density')
    if type(attempts) is not int or not 1 <= attempts <= 32:
        raise Invalid(n, 'attempts', 'tentativas fora de 1..32', 'Use um inteiro entre 1 e 32')
    if type(density) not in (float, int) or not isfinite(density) or not 0 <= density <= 1:
        raise Invalid(n, 'density', 'densidade fora de 0..1', 'Use um número entre 0 e 1')
    x0, z0, x1, z1 = _area(inputs, n)
    # Células de largura s cobrindo a área mais uma faixa de vizinhança: candidatos de fora também competem.
    i0, j0 = floor(x0/s)-1, floor(z0/s)-1
    i1, j1 = ceil(x1/s)+1, ceil(z1/s)+1
    if (i1-i0)*(j1-j0)*attempts > LIMIT:
        raise Invalid(n, 'area', f'{(i1-i0)*(j1-j0)*attempts} candidatos acima do limite de {LIMIT} '
                      f'(semente {seed}, início em {x0}, {z0})', 'Aumente o espaçamento ou reduza a área ou as tentativas')
    cells = {}
    for i in range(i0, i1):
        for j in range(j0, j1):
            for k in range(attempts):
                slot = f'{g}/{n}/{i},{j}/{k}'
                if rand(seed, g, n, slot, 'density') >= density:
                    continue
                x = (i+rand(seed, g, n, slot, 'x'))*s
                z = (j+rand(seed, g, n, slot, 'z'))*s
                key = rand(seed, g, n, slot, 'priority'), slot
                cells.setdefault((i, j), []).append((key, x, z))
    out = []
    for (i, j), items in cells.items():
        for key, x, z in items:
            if not (x0 <= x < x1 and z0 <= z < z1):
                continue
            if _beaten(cells, i, j, key, x, z, s):
                continue
            out.append(point(key[1], x, z))
    out.sort(key=lambda p: p['slot'])
    return out


def _beaten(cells, i, j, key, x, z, s):
    """Um candidato sai se nenhum vizinho a menos de s tem prioridade menor; só as células ao lado importam."""
    for di in (-1, 0, 1):
        for dj in (-1, 0, 1):
            for other_key, ox, oz in cells.get((i+di, j+dj), ()):
                if other_key < key and hypot(ox-x, oz-z) < s:
                    return True
    return False


def _along(args, inputs, g, n):
    s = _spacing(args, n)
    path = _path(inputs, n)
    cum = [0.]
    for (ax, az), (bx, bz) in zip(path, path[1:]):
        cum.append(cum[-1]+hypot(bx-ax, bz-az))
    total = cum[-1]
    count = ceil(total/s) if total > 0 else 0
    if count > LIMIT:
        raise Invalid(n, 'path', f'{count} pontos acima do limite de {LIMIT}', 'Aumente o espaçamento ou encurte o caminho')
    out = []
    for k in range(count):
        d = k*s
        # Cada vértice cai num só segmento: o que começa nele, meio aberto no fim.
        i = bisect_right(cum, d)-1
        (ax, az), (bx, bz) = path[i], path[i+1]
        t = (d-cum[i])/(cum[i+1]-cum[i])
        out.append(point(f'{g}/{n}/{k}', ax+(bx-ax)*t, az+(bz-az)*t))
    return out


def modules(path, length, turn, g, n):
    """Peças rígidas de `length` m em cadeia ao longo do caminho: (pontos, vãos).

    Cada peça liga dois pontos do caminho à distância `length`, encostada na anterior, com o X local nessa direção
    (`turn` graus somados, para modelos deitados em outro eixo). Cantos são conservados: a cadeia recomeça neles, e o
    resto de um trecho menor que a peça vira vão, devolvido como {from, to, length}."""
    if not isfinite(length) or length <= 0:
        raise Invalid(n, 'length', 'comprimento não positivo', 'Use o comprimento da peça em metros')
    path = _path({'path': path}, n)
    path = [path[0]] + [b for a, b in zip(path, path[1:]) if a != b]
    total = sum(hypot(b[0]-a[0], b[1]-a[1]) for a, b in zip(path, path[1:]))
    if total/length > LIMIT:
        raise Invalid(n, 'path', f'peças acima do limite de {LIMIT}', 'Aumente a peça ou encurte o caminho')
    legs, leg = [], path[:1]
    for i in range(1, len(path)):
        leg.append(path[i])
        if i+1 < len(path):
            (ax, az), (bx, bz), (cx, cz) = path[i-1], path[i], path[i+1]
            ux, uz, vx, vz = bx-ax, bz-az, cx-bx, cz-bz
            if abs(degrees(atan2(ux*vz-uz*vx, ux*vx+uz*vz))) > CORNER:
                legs.append(leg)
                leg = [path[i]]
    legs.append(leg)
    out, gaps = [], []
    for number, leg in enumerate(legs):
        current = start = leg[0]
        i, k = 0, 0
        while i+1 < len(leg):
            end = leg[i+1]
            if hypot(end[0]-current[0], end[1]-current[1]) < length-1e-6:
                i, start = i+1, end
                continue
            # Primeiro cruzamento do círculo de raio `length` em volta da ponta atual com o trecho.
            dx, dz = end[0]-start[0], end[1]-start[1]
            fx, fz = start[0]-current[0], start[1]-current[1]
            a, b, c = dx*dx+dz*dz, fx*dx+fz*dz, fx*fx+fz*fz-length*length
            t = min(1., (-b+sqrt(max(0., b*b-a*c)))/a)
            q = start[0]+dx*t, start[1]+dz*t
            ux, uz = q[0]-current[0], q[1]-current[1]
            piece = point(f'{g}/{n}/{number}/{k}', (current[0]+q[0])/2, (current[1]+q[1])/2)
            piece['yaw'] = (degrees(atan2(-uz, ux))+turn) % 360.
            piece['module'], piece['ends'] = (length, turn), (current, q)
            out.append(piece)
            current = start = q
            k += 1
        rest = hypot(leg[-1][0]-current[0], leg[-1][1]-current[1])
        if rest > .01:
            gaps.append({'from': list(current), 'to': list(leg[-1]), 'length': rest})
    return out, gaps


def _lattice_gradient(kind, seed, g, n, ix, iz):
    angle = 2*pi*rand(seed, g, n, f'{kind}:{ix},{iz}', f'{kind}.grad')
    return cos(angle), sin(angle)


def _perlin(x, z, seed, g, n):
    ix, iz = floor(x), floor(z)
    fx, fz = x-ix, z-iz
    u, v = _fade(fx), _fade(fz)
    corners = []
    for dx in (0, 1):
        for dz in (0, 1):
            gx, gz = _lattice_gradient('perlin', seed, g, n, ix+dx, iz+dz)
            corners.append(gx*(fx-dx)+gz*(fz-dz))
    low = corners[0]+(corners[2]-corners[0])*u
    high = corners[1]+(corners[3]-corners[1])*u
    value = low+(high-low)*v
    return _unit((value/sqrt(.5)+1.)/2.)


def _fade(t):
    return t*t*t*(t*(t*6.-15.)+10.)


def _simplex(x, z, seed, g, n):
    skew = (x+z)*_SKEW
    i, j = floor(x+skew), floor(z+skew)
    unskew = (i+j)*_UNSKEW
    x0, z0 = x-(i-unskew), z-(j-unskew)
    i1, j1 = (1, 0) if x0 > z0 else (0, 1)
    x1, z1 = x0-i1+_UNSKEW, z0-j1+_UNSKEW
    x2, z2 = x0-1.+2.*_UNSKEW, z0-1.+2.*_UNSKEW
    total = 0.
    for ci, cj, px, pz in ((i, j, x0, z0), (i+i1, j+j1, x1, z1), (i+1, j+1, x2, z2)):
        t = .5-px*px-pz*pz
        if t <= 0:
            continue
        gx, gz = _lattice_gradient('simplex', seed, g, n, ci, cj)
        total += t*t*t*t*(gx*px+gz*pz)
    return _unit((70.*total+1.)/2.)


def _worley(x, z, seed, g, n):
    ix, iz = floor(x), floor(z)
    best = 2.
    for dx in (-1, 0, 1):
        for dz in (-1, 0, 1):
            cx, cz = ix+dx, iz+dz
            slot = f'worley:{cx},{cz}'
            fx = cx+rand(seed, g, n, slot, 'worley.x')
            fz = cz+rand(seed, g, n, slot, 'worley.z')
            best = min(best, hypot(fx-x, fz-z))
    return _unit(best)


def _unit(value):
    return min(1., max(0., value))
