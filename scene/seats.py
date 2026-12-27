"""Assento de cada NPC: onde o quadril pousa num móvel próximo e o rumo das pernas."""
from collections import namedtuple
from functools import lru_cache
from pathlib import Path
import math
import re

import numpy as np

import bake
import models

# Palavras do nome do modelo que marcam assento; casam palavra inteira (`bed` não casa `bedside`).
_SEATS = frozenset(('armchair', 'sofa', 'bed', 'junior', 'single', 'hallbench', 'bench', 'chair', 'stool',
                    'banco', 'banqueta', 'cadeira', 'poltrona', 'cama', 'puff', 'supper'))
CELL = .04            # célula do mapa do modelo, em metros
NEAR = 2.             # só móveis a esta distância do NPC são lidos
REACH = .95 # quadril até o ponto do NPC, na horizontal
HEIGHT = (.28, .65)   # superfície do assento acima do piso do NPC
HIP = .14             # raio do disco de quadril
LEVEL = .06           # desnível aceito dentro do disco
FREE = .03            # nada do modelo acima do assento dentro do disco
EDGE = .45            # borda da frente do assento, a partir do quadril
RAY = EDGE + .5       # até onde se procura a borda e a canela livre
SHIN = .15            # meia largura da canela
LEG = .35 # altura livre do modelo depois da borda
TABLE = .12 # tampo plano virado para cima, mais de TABLE acima do assento, é a borda (pernas sob ele)
OFFSETS = np.arange(-165., 181., 15.) # rumos em torno do yaw do NPC, do mais próximo ao mais longe
BACK = .6 # até onde se mede o encosto, a partir do quadril
RISE = .42 # o encosto passa do assento nesta altura; braços e tampos ficam abaixo
FINE = 5. # passo dos rumos ao procurar a parte do disco que cabe no assento, em graus
LATERAL = .16 # encosto: raios paralelos ao eixo do móvel, até este desvio lateral, em metros

Rest = namedtuple('Rest', 'x0 z0 nx nz top high')
_Placed = namedtuple('_Placed', 'x y z scale cos sin')


def _wrap(deg):
    """Ângulo em graus no intervalo [-180, 180)."""
    return (deg + 180.) % 360. - 180.


def _is_seat(resource):
    return any(word in _SEATS for word in re.split(r'[^a-z0-9]+', Path(resource).stem.lower()))


@lru_cache(maxsize=None)
def _bary(k):
    """Pesos baricêntricos de uma grade com k divisões por aresta."""
    i, j = np.meshgrid(np.arange(k + 1), np.arange(k + 1), indexing='ij')
    keep = i + j <= k
    return np.stack((i[keep] / k, j[keep] / k, (k - i[keep] - j[keep]) / k), axis=1)


def _samples(tris, up):
    """Pontos sobre as faces, com espaçamento de meia célula, e a flag de face virada para cima."""
    edges = np.linalg.norm(tris[:, [1, 2, 0]] - tris, axis=2).max(axis=1)
    levels = np.clip(np.ceil(edges / (CELL / 2)), 1, 256).astype(int)
    for k in np.unique(levels):
        index = np.flatnonzero(levels == k)
        bary = _bary(int(k))
        chunk = max(1, 500_000 // len(bary))
        for start in range(0, len(index), chunk):
            part = index[start:start + chunk]
            points = np.einsum('lv,nvd->nld', bary, tris[part])
            yield points.reshape(-1, 3), np.repeat(up[part], len(bary))


@lru_cache(maxsize=64)
def _rest(file, modified):
    """Mapa do modelo em repouso: por célula, a maior altura virada para cima e a maior de qualquer superfície."""
    glb = bake.Glb(file)
    tris, up = [], []
    for primitive, world in glb.primitives(np.eye(4)):
        attributes = primitive['attributes']
        linear = world[:3, :3]
        positions = glb.accessor(attributes['POSITION']) @ linear.T + world[:3, 3]
        if 'indices' in primitive:
            indices = glb.accessor(primitive['indices'])[:, 0]
        else:
            indices = np.arange(len(positions), dtype='<u4')
        faces = bake.triangle_indices(indices, primitive.get('mode', 4))
        if np.linalg.det(linear) < 0:
            faces = faces[:, [0, 2, 1]]  # Reflexão troca a frente do triângulo.
        if 'NORMAL' in attributes:
            normals = glb.accessor(attributes['NORMAL']) @ np.linalg.inv(linear)
            face = normals[faces].mean(axis=1)
        else:
            a, b, c = positions[faces].transpose(1, 0, 2)
            face = np.cross(b - a, c - a)
        up.append(face[:, 1] > .6 * np.linalg.norm(face, axis=1))
        tris.append(positions[faces])
    if not tris:
        raise ValueError(f'{file.name}: modelo sem malha')
    tris, up = np.concatenate(tris), np.concatenate(up)
    low, high = tris.reshape(-1, 3).min(axis=0), tris.reshape(-1, 3).max(axis=0)
    x0, z0 = float(low[0]), float(low[2])
    nx, nz = int((high[0] - x0) // CELL) + 1, int((high[2] - z0) // CELL) + 1
    top, peak = np.full(nx * nz, -np.inf), np.full(nx * nz, -np.inf)
    for points, flags in _samples(tris, up):
        ix = np.floor((points[:, 0] - x0) / CELL).astype(np.int64)
        iz = np.floor((points[:, 2] - z0) / CELL).astype(np.int64)
        flat = iz * nx + ix
        np.maximum.at(peak, flat, points[:, 1])
        np.maximum.at(top, flat[flags], points[flags, 1])
    return Rest(x0, z0, nx, nz, top.reshape(nz, nx), peak.reshape(nz, nx))


def _lookup(rest, placed, x, z):
    """Topo virado para cima e superfície mais alta do modelo colocado em (x, z) do mundo; -inf fora."""
    u = (x - placed.x) / placed.scale
    v = (z - placed.z) / placed.scale
    lx = placed.cos * u - placed.sin * v
    lz = placed.sin * u + placed.cos * v
    ix = np.floor((lx - rest.x0) / CELL).astype(np.int64)
    iz = np.floor((lz - rest.z0) / CELL).astype(np.int64)
    inside = (ix >= 0) & (ix < rest.nx) & (iz >= 0) & (iz < rest.nz)
    ix, iz = np.clip(ix, 0, rest.nx - 1), np.clip(iz, 0, rest.nz - 1)
    top = np.where(inside, rest.top[iz, ix] * placed.scale + placed.y, -np.inf)
    peak = np.where(inside, rest.high[iz, ix] * placed.scale + placed.y, -np.inf)
    return top, peak


def _option(directory, d, asset, npc):
    """Melhor assento deste móvel para o NPC: (custo, [x, y, z, yaw_graus]) ou None."""
    file = models.source(directory, d['imports'], asset['resource'])
    ax, ay, az = asset['position']
    rel = tuple(round((n - a) * 1000.) for n, a in zip(npc['position'], asset['position']))  # mm, a partir do móvel
    found = _solve(file, file.stat().st_mtime_ns, float(asset.get('scale', 1.)), round(float(asset['yaw']), 1),
                   rel, round(float(npc.get('yaw', 0.)), 1))
    if found is None:
        return None
    cost, (sx, sy, sz, yaw) = found
    return cost, [ax + sx, ay + sy, az + sz, yaw]


@lru_cache(maxsize=512)
def _solve(file, modified, scale, yaw_deg, rel, npc_yaw):
    """Assento com o móvel na origem e o NPC em `rel` (mm): (custo, (x, y, z, yaw_graus)) relativos ao móvel, ou None."""
    rest = _rest(file, modified)
    yaw = math.radians(yaw_deg)
    placed = _Placed(0., 0., 0., scale, math.cos(yaw), math.sin(yaw))
    nx, ny, nz = (v / 1000. for v in rel)

    # Centros possíveis: grade dentro do alcance, na altura do assento.
    steps = np.arange(-REACH, REACH + CELL / 2, CELL)
    gx, gz = (g.ravel() for g in np.meshgrid(steps, steps))
    near = gx * gx + gz * gz <= REACH * REACH
    cx, cz = nx + gx[near], nz + gz[near]
    top, _ = _lookup(rest, placed, cx, cz)
    band = (top >= ny + HEIGHT[0]) & (top <= ny + HEIGHT[1])
    cx, cz, h = cx[band], cz[band], top[band]
    if not len(h):
        return None

    # Disco do quadril: na metade da frente, na altura do assento (fora do modelo vale a borda); atrás pode haver encosto.
    spread = np.arange(-HIP, HIP + CELL / 2, CELL)
    ox, oz = (g.ravel() for g in np.meshgrid(spread, spread))
    ring = ox * ox + oz * oz <= HIP * HIP + 1e-12
    ox, oz = ox[ring], oz[ring]
    dt, dh = _lookup(rest, placed, cx[:, None] + ox, cz[:, None] + oz)  # (C, M)
    lift = h[:, None]
    flat = np.isfinite(dt) & (np.abs(dt - lift) <= LEVEL) & (dh <= lift + FREE)
    drop = np.isfinite(dt) & (dt < lift - LEVEL)

    # Só centros com algum rumo de FINE graus que caiba no disco seguem para o passo fino do encosto.
    fine = np.radians(np.arange(0., 360., FINE))
    ahead_fine = (ox[None, :] * np.sin(fine)[:, None] + oz[None, :] * np.cos(fine)[:, None]) > 0  # (F, M)
    fits = np.where(ahead_fine[None], (~np.isfinite(dh) | flat)[:, None, :], (~drop)[:, None, :]).all(axis=2)  # (C, F)
    keep = np.flatnonzero(fits.any(axis=1))
    if not len(keep):
        return None
    cx, cz, h, dh, flat, drop = cx[keep], cz[keep], h[keep], dh[keep], flat[keep], drop[keep]

    # Encosto: só nos quatro eixos do móvel (yaw + k·90). Por eixo, cinco raios paralelos com desvio lateral até LATERAL;
    # o eixo vale se todos batem em peak > h + RISE até BACK. Encosto = eixo válido de menor distância média.
    # A frente é o eixo oposto, exata.
    back_t = np.arange(.01, BACK + .005, .01)
    axes = np.radians(yaw_deg + 90. * np.arange(4))
    dir_x, dir_z = np.sin(axes), np.cos(axes)  # (4,)
    side = np.linspace(-LATERAL, LATERAL, 5)  # (5,)
    px = cx[:, None, None, None] + back_t * dir_x[None, :, None, None] + side[None, None, :, None] * dir_z[None, :, None, None]
    pz = cz[:, None, None, None] + back_t * dir_z[None, :, None, None] - side[None, None, :, None] * dir_x[None, :, None, None]
    _, bp = _lookup(rest, placed, px, pz)  # (C, 4, 5, T)
    over = bp > (h + RISE)[:, None, None, None]
    hit = over.any(axis=3)  # (C, 4, 5)
    reach = np.where(hit, back_t[np.argmax(over, axis=3)], 0.)  # (C, 4, 5)
    mean = np.where(hit.all(axis=2), reach.sum(axis=2) / len(side), np.inf)  # (C, 4)
    has_back = np.isfinite(mean.min(axis=1))
    front = _wrap(yaw_deg + 90. * np.argmin(mean, axis=1) + 180.)  # (C,)

    # Com encosto o rumo é o eixo oposto a ele; sem encosto, o do NPC.
    start = np.where(has_back, front, npc_yaw)  # (C,)
    ci, ki = np.nonzero(~has_back[:, None] | (OFFSETS == 0.)[None, :])  # pares (centro, rumo) a testar
    theta_deg = start[ci] + OFFSETS[ki]
    theta = np.radians(theta_deg)
    dir_x, dir_z = np.sin(theta), np.cos(theta)

    # Rumos: a borda da frente tem de vir cedo, e depois dela o modelo não pode subir além da canela livre.
    ahead = (ox[None, :] * dir_x[:, None] + oz[None, :] * dir_z[:, None]) > 0  # (P, M)
    seat_ok = np.where(ahead, ~np.isfinite(dh[ci]) | flat[ci], ~drop[ci]).all(axis=1)  # (P,)
    keep = np.flatnonzero(seat_ok)
    if not len(keep):
        return None
    ci, theta_deg, dir_x, dir_z = ci[keep], theta_deg[keep], dir_x[keep], dir_z[keep]

    t = np.arange(0., RAY + CELL / 2, CELL / 2)
    ray_x = cx[ci][:, None] + t * dir_x[:, None]  # (P, T)
    ray_z = cz[ci][:, None] + t * dir_z[:, None]
    rt, _ = _lookup(rest, placed, ray_x, ray_z)
    off = ~(rt >= h[ci][:, None] - LEVEL) | (rt > h[ci][:, None] + TABLE)  # queda ou tampo sob o qual entram as pernas; almofada curva sobe um pouco
    edge = np.where(off.any(axis=1), t[np.argmax(off, axis=1)], np.inf)

    ii = np.flatnonzero(edge <= EDGE)
    if not len(ii):
        return None
    cen, e, ray_x, ray_z = ci[ii], edge[ii], ray_x[ii], ray_z[ii]
    lateral = np.linspace(-SHIN, SHIN, 5)
    qx = ray_x[:, :, None] + lateral * dir_z[ii][:, None, None]
    qz = ray_z[:, :, None] - lateral * dir_x[ii][:, None, None]
    q_top, peak = _lookup(rest, placed, qx, qz)
    beyond = t[None, :] >= e[:, None]
    peak = np.where(beyond[:, :, None], peak, -np.inf)
    table = (peak > h[cen][:, None, None] + TABLE) & (q_top >= peak - LEVEL)
    peak = np.where(table, -np.inf, peak)
    clear = np.flatnonzero(peak.reshape(len(ii), -1).max(axis=1) <= h[cen] + LEG)
    if not len(clear):
        return None
    cen, e, theta_deg = cen[clear], e[clear], theta_deg[ii[clear]]
    # Dentro do móvel, um quadril com encosto que passou nas provas vence os sem encosto.
    backed = has_back[cen]
    if backed.any():
        cen, e, theta_deg = cen[backed], e[backed], theta_deg[backed]

    # Custo: metros até o NPC; sem encosto, mais 25 cm por 90° de giro (com encosto o rumo não é escolha);
    # borda fora de .25-.42 m custa 1,5 vezes quanto sai da faixa.
    dist = np.hypot(cx[cen] - nx, cz[cen] - nz)
    turn = np.where(has_back[cen], 0., .25 * np.abs(_wrap(theta_deg - npc_yaw)) / 90.)
    band = np.maximum(.25 - e, 0.) + np.maximum(e - .42, 0.)
    cost = dist + turn + 1.5 * band
    best = int(np.argmin(cost))
    return float(cost[best]), (float(cx[cen[best]]), float(h[cen[best]]), float(cz[cen[best]]), float(_wrap(theta_deg[best])))


def find(directory, d, entities):
    """Ponto de assento de cada NPC que tem um móvel de assento a até 2 m: {npc_id: [x, y, z, yaw_graus]}."""
    npcs = [(name, item) for name, item in entities.items() if item['kind'] == 'npc']
    seats = [item for item in entities.values() if item['kind'] == 'asset' and _is_seat(item['resource'])]
    result = {}
    for name, npc in npcs:
        best = None
        for asset in seats:
            if math.hypot(asset['position'][0] - npc['position'][0], asset['position'][2] - npc['position'][2]) > NEAR:
                continue
            option = _option(directory, d, asset, npc)
            if option and (best is None or option[0] < best[0]):
                best = option
        if best:
            result[name] = best[1]
    return result


# Deitar: o retângulo do corpo, do quadril para cada ponta e para cada lado, em metros.
LENGTH, WIDTH = .78, .24
SOFT = (.14, .24)     # quanto o colchão pode ceder e o travesseiro ou a almofada, subir, a partir do quadril
COVER = .93           # parte do retângulo que precisa ter apoio


@lru_cache(maxsize=256)
def _bed(file, modified, scale):
    """Onde um corpo deita neste modelo, com ele na origem e sem giro: (x, y, z, rumo dos pés em graus), ou None."""
    rest = _rest(file, modified)
    placed = _Placed(0., 0., 0., scale, 1., 0.)
    side = CELL * scale
    x = (rest.x0 + CELL * (np.arange(rest.nx) + .5)) * scale
    z = (rest.z0 + CELL * (np.arange(rest.nz) + .5)) * scale
    gx, gz = (g.ravel() for g in np.meshgrid(x, z))
    top = rest.top.ravel() * scale
    band = (top >= HEIGHT[0]) & (top <= HEIGHT[1])
    if band.sum() * side * side < 4 * LENGTH * WIDTH * COVER:
        return None
    gx, gz, top = gx[band], gz[band], top[band]
    middle = np.array((gx.min() + gx.max(), gz.min() + gz.max())) / 2
    order = np.argsort(np.hypot(gx - middle[0], gz - middle[1]))[:400]
    along, across = (g.ravel() for g in np.meshgrid(np.arange(-LENGTH, LENGTH + .02, .06),
                                                    np.arange(-WIDTH, WIDTH + .02, .06)))
    best = None
    for yaw in (0., 90.):
        dx, dz = math.sin(math.radians(yaw)), math.cos(math.radians(yaw))
        px = gx[order][:, None] + along * dx + across * dz
        pz = gz[order][:, None] + along * dz - across * dx
        held, peak = _lookup(rest, placed, px, pz)
        level = top[order][:, None]
        good = (held >= level - SOFT[0]) & (peak <= level + SOFT[1])
        share = good.mean(axis=1)
        fits = np.flatnonzero(share >= COVER)
        if not len(fits) or best and share[fits[0]] <= best[0]:
            continue
        i = fits[0]
        # A cabeça vai para a ponta mais alta: a do travesseiro, da cabeceira ou do braço do sofá.
        ends = [_lookup(rest, placed, gx[order[i]] + s * reach * dx, gz[order[i]] + s * reach * dz)[1]
                for s in (1, -1) for reach in [np.arange(LENGTH - .3, LENGTH + .4, .04)]]
        ends = [float(np.max(end, initial=0., where=np.isfinite(end))) for end in ends]
        best = share[i], (float(gx[order[i]]), float(top[order[i]]), float(gz[order[i]]), yaw + 180. * (ends[0] > ends[1]))
    return best and best[1]


def rests(directory, d, entities):
    """Onde se acomoda alguém em cada móvel de deitar ou sentar: {id: [x, y, z, rumo dos pés em graus, deitado]}.
    Só quando algum blueprint acomoda pessoas."""
    if not any(node['type'] == 'pessoa.acomodar' for graph in d['graphs'].values() for node in graph['nodes']):
        return {}
    result = {}
    for name, item in entities.items():
        if item['kind'] != 'asset' or not _is_seat(item['resource']):
            continue
        file = models.source(directory, d['imports'], item['resource'])
        modified, scale = file.stat().st_mtime_ns, float(item.get('scale', 1.))
        x, y, z = item['position']
        yaw = float(item['yaw'])
        if bed := _bed(file, modified, scale):
            c, s = math.cos(math.radians(yaw)), math.sin(math.radians(yaw))
            result[name] = [x + c * bed[0] + s * bed[2], y + bed[1], z - s * bed[0] + c * bed[2],
                            float(_wrap(yaw + bed[3])), True]
        elif seat := _solve(file, modified, scale, round(yaw, 1), (0, 0, 0), round(yaw, 1)):
            sx, sy, sz, feet = seat[1]
            result[name] = [x + sx, y + sy, z + sz, feet, False]
    return result
