"""Malha regional do terreno: cada região vira uma peça com bordas globais coincidentes."""

from functools import lru_cache
from typing import NamedTuple

import numpy as np

import terrain_grid

AO = .94
UV_SCALE = 6.
# A fração da camada leva a linha de materiais da região ao shader; 2048 camadas e 4096 linhas cabem exatas em float32.
ROW_STEP = 1 / 8192


class Sample(NamedTuple):
    bounds: tuple  # Amostras globais inclusivas da região.
    window: tuple  # bounds com uma amostra a mais de cada lado, para as normais de borda.
    base: np.ndarray  # Alturas compostas sobre window: as do bloco físico.
    halo: np.ndarray  # As desenhadas: base rebaixada sob ruas e pisos.
    weights: np.ndarray | None  # Pesos do solo sobre bounds, um canal por material; None sem superfície pintada.
    materials: tuple = ()  # Ids da paleta presentes nos pesos, na ordem do catálogo.


def sample(world, rx, rz, *, raw, cover, composer=None):
    """Lê uma região do mundo; raw vem de terrain.imported(world) e cover de terrain_cover, ou None."""
    import terrain
    import terrain_weights

    grid = world['grid']
    nx, nz = terrain_grid.validate_grid(grid)
    region = grid['region']
    bounds = i0, j0, i1, j1 = (rx * region, rz * region, min(rx * region + region, nx), min(rz * region + region, nz))
    window = (max(0, i0 - 1), max(0, j0 - 1), min(nx, i1 + 1), min(nz, j1 + 1))
    base = (terrain.compose(world, bounds=window, imported=raw)
            if composer is None else composer.compose(window))
    # O recorte sob ruas e pisos é só visual; não entra na inclinação do bioma.
    weights, materials = None, ()
    if 'surface' in world:
        terrain_weights.check_sides(world)
        weights = terrain_weights.weights(world, bounds, halo=base)
        terrain_weights.region_row(weights, rx, rz)  # Recusa o sétimo material antes de publicar qualquer peça.
        palette = world['surface']['palette']
        materials = tuple(palette[k]['id'] for k in np.flatnonzero(weights.any(axis=(0, 1))))
    return Sample(bounds, window, base, base if cover is None else cover.lower(base, window), weights, materials)


def mesh(make_mesh, grid, layer, area):
    """Malha fina de uma região amostrada."""
    return _mesh(make_mesh, grid, layer, area.bounds, area.window, area.halo, area.weights)


def pieces(world, make_mesh, layer, cache, *, cover=None, used=None, within=None):
    """Gera (centroX, centroZ, 0, malha) por região; nada sem mundo ou com ele desligado.

    `used`, quando dado, recebe os ids de material de cada região (rx, rz).
    `within`, um `sectors.Region`, limita às regiões que o recorte alcança."""
    if world is None or not world['enabled']:
        return
    import bake
    import terrain
    import terrain_weights

    grid = world['grid']
    nx, nz = terrain_grid.validate_grid(grid)
    region = grid['region']
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    raw = terrain.imported(world)
    code = bake.source(_mesh, bake.make_mesh, _pack_weights, terrain_weights.region_slots,
                       terrain_weights.compact, terrain_grid.region_key)
    regional_nx, regional_nz = -(-nx // region), -(-nz // region)
    composer = None
    if within is None:
        regions = ((rx, rz) for rx in range(regional_nx) for rz in range(regional_nz))
        if regional_nx * regional_nz >= 16 and any(
                layer['enabled'] and len(layer['delta']) >= region * region for layer in world['layers']):
            composer = terrain.Composer(world, imported=raw)
    else:
        regions = within.cells(region * spacing, (ox, oz, ox + nx * spacing, oz + nz * spacing), (ox, oz))
    for rx, rz in regions:
        area = sample(world, rx, rz, raw=raw, cover=cover, composer=composer)
        if used is not None:
            used[rx, rz] = area.materials
        i0, j0, i1, j1 = area.bounds
        if area.weights is None and _level(area.halo):
            # Chão plano: montar a grade custa menos que resumir as entradas e ler o cache.
            meshes = [mesh(make_mesh, grid, layer, area)]
        else:
            dependencies = (code, grid, layer, area.bounds, area.window, bake.digest(area.halo))
            if area.weights is not None:
                dependencies += (bake.digest(area.weights),)
            meshes = bake.cached_meshes(
                cache, ('terrain', world['id'], rx, rz), dependencies,
                lambda: [mesh(make_mesh, grid, layer, area)], label='terreno')
        yield ox + (i0 + i1) * .5 * spacing, oz + (j0 + j1) * .5 * spacing, 0, meshes[0]


def _level(heights):
    return bool((heights == heights.flat[0]).all())


def _mesh(make_mesh, grid, layer, bounds, janela, halo, weights=None):
    """Malha de bounds (amostras globais inclusivas); halo cobre janela e é recortado antes de emitir."""
    i0, j0, i1, j1 = bounds
    hi0, hj0, _, _ = janela
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    rows = slice(j0 - hj0, j1 - hj0 + 1)
    cols = slice(i0 - hi0, i1 - hi0 + 1)
    height = halo[rows, cols].astype(np.float64)
    if _level(halo):
        # Sem relevo não há gradiente a calcular nem normal a normalizar.
        normals = np.broadcast_to((-0., 1., -0.), (height.size, 3))
    else:
        # Gradiente unilateral só acontece nas bordas do halo; nas bordas globais ele coincide com a grade.
        dz, dx = np.gradient(halo.astype(np.float64), spacing)
        normals = np.stack([-dx[rows, cols], np.ones_like(height), -dz[rows, cols]], axis=-1).reshape(-1, 3)
        normals /= np.linalg.norm(normals, axis=-1, keepdims=True)
    xs = ox + np.arange(i0, i1 + 1, dtype=np.float64) * spacing
    zs = oz + np.arange(j0, j1 + 1, dtype=np.float64) * spacing
    x, z = np.meshgrid(xs, zs)
    positions = np.stack([x, height, z], axis=-1).reshape(-1, 3)
    uv = np.stack([x, z], axis=-1).reshape(-1, 2) / UV_SCALE
    ni, nj = i1 - i0 + 1, j1 - j0 + 1
    index = np.arange(ni * nj, dtype=np.uint32).reshape(nj, ni)
    a, b = index[:-1, :-1], index[:-1, 1:]
    c, d = index[1:, :-1], index[1:, 1:]
    faces = np.stack([a, c, b, d, b, c], axis=-1).reshape(-1, 3)
    mesh = make_mesh(positions, normals, uv, layer, AO, faces)
    if weights is not None:
        side = grid['region']
        _pack_weights(mesh, weights, terrain_grid.region_key(grid, i0 // side, j0 // side))
    return mesh


def coarse(mesh, factor=2):
    """Simplifica uma malha em grade regular pelo fator 2 ou 4.

    Bordas globais e as linhas e colunas 1 e n-2 ficam como estão: o colapso move vértices para o
    múltiplo anterior no interior, preservando a borda. Vértices mantidos são cópias exatas do original
    (posição, normal, UV, pesos). Devolve a própria malha quando não é grade regular, é pequena demais,
    removeria vértice acima de 1 m do alvo ou inverteria o winding. Não muta mesh."""
    if factor not in (2, 4):
        raise ValueError("factor deve ser 2 ou 4")
    vertices = mesh.vertices
    n = len(vertices)
    if n == 0:
        return mesh
    x, y, z = (vertices[:, c].astype(np.float64) for c in (0, 1, 2))
    changes = np.flatnonzero(z != z[0])
    if not len(changes):
        return mesh
    ni = int(changes[0])
    if n % ni:
        return mesh
    nj = n // ni
    if ni < 6 or nj < 6:
        return mesh
    xs, zs = x.reshape(nj, ni), z.reshape(nj, ni)
    if not (np.array_equal(xs, np.broadcast_to(xs[0], xs.shape))
            and np.array_equal(zs, np.broadcast_to(zs[:, :1], zs.shape))):
        return mesh
    if (y == y[0]).all() and (np.diff(xs[0]) > 0).all() and (np.diff(zs[:, 0]) > 0).all():
        # No chão plano o recorte só depende das dimensões e das faces da grade: uma conta serve a todas as regiões.
        found = _flat_collapse(ni, nj, factor, mesh.indices.astype('<u4', copy=False).tobytes())
    else:
        found = _collapse(x, y, z, mesh.indices, ni, nj, factor)
    if found is None:
        return mesh
    used, indices = found
    return type(mesh)(vertices[used], indices.astype(mesh.indices.dtype))


@lru_cache(maxsize=16)
def _flat_collapse(ni, nj, factor, faces):
    x = np.tile(np.arange(ni, dtype=np.float64), nj)
    z = np.repeat(np.arange(nj, dtype=np.float64), ni)
    return _collapse(x, np.zeros_like(x), z, np.frombuffer(faces, dtype='<u4'), ni, nj, factor)


def _collapse(x, y, z, indices, ni, nj, factor):
    """(vértices mantidos, índices novos) da grade ni × nj pelo fator; None quando ela fica como está."""
    i, j = np.arange(ni), np.arange(nj)
    ix, jz = i - i % factor, j - j % factor
    inside_i = (i >= 2) & (i <= ni - 3)
    inside_j = (j >= 2) & (j <= nj - 3)
    inside = inside_j[:, None] & inside_i[None, :]
    ti = np.where(inside & (ix[None, :] >= 2), ix[None, :], i[None, :])
    collapse = inside & (jz[:, None] >= 2) & (ti % factor == 0)
    tj = np.where(collapse, jz[:, None], j[:, None])
    remap = (tj * ni + ti).ravel()
    moved = np.flatnonzero(remap != np.arange(ni * nj))
    if not len(moved) or np.abs(y[moved] - y[remap[moved]]).max() > 1.:
        return None
    faces = indices.reshape(-1, 3).astype(np.intp)
    new = remap[faces]
    distinct = (new[:, 0] != new[:, 1]) & (new[:, 1] != new[:, 2]) & (new[:, 0] != new[:, 2])
    faces, new = faces[distinct], new[distinct]
    old_area, new_area = _area_xz(x, z, faces), _area_xz(x, z, new)
    flat = new_area != 0
    if (np.sign(old_area) != np.sign(new_area))[flat].any():
        return None
    new = new[flat]
    if not len(new):
        return None
    used, inverse = np.unique(new, return_inverse=True)
    return used, inverse.ravel()


def levels(mesh):
    """Retorna os níveis progressivamente menores gerados a partir da malha original."""
    output = (mesh,)
    for factor in (2, 4):
        candidate = coarse(mesh, factor)
        if candidate.indices.size < output[-1].indices.size:
            output += (candidate,)
    return output


def _area_xz(x, z, faces):
    """Área assinada no plano XZ de cada triângulo de faces (N, 3)."""
    a, b, c = faces[:, 0], faces[:, 1], faces[:, 2]
    return (x[b] - x[a]) * (z[c] - z[a]) - (x[c] - x[a]) * (z[b] - z[a])


def _pack_weights(mesh, weights, key):
    """Grava os seis pesos de cada vértice nas UV (cada trio de bytes vira um inteiro exato em float32) e,
    na fração da camada, a linha de materiais da região `key` (terrain_grid.region_key)."""
    import terrain_weights

    values = terrain_weights.compact(weights, terrain_weights.region_slots(weights)).reshape(-1, 6).astype(np.uint32)
    mesh.vertices[:, 6] = values[:, 0] + 256 * values[:, 1] + 65536 * values[:, 2]
    mesh.vertices[:, 7] = values[:, 3] + 256 * values[:, 4] + 65536 * values[:, 5]
    x, z = key
    side = terrain_weights.REGION_SIDE
    mesh.vertices[:, 8] += ((z % side) * side + x % side) * ROW_STEP
    # Byte 47 marca o solo pintado; o bake o usa para não tratar a malha como microdetalhe de família.
    mesh.vertices.view(np.uint8)[:, 47] = 240
