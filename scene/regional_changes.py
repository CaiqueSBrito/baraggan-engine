"""O que mudou entre dois `editing.Document`, em termos de terreno e de PCG, para quem refaz só uma parte.

`before` e `after` são documentos inteiros: prévia, gravação, desfazer e refazer passam pelo mesmo caminho.
Só o mundo é lido; construções e autoria são comparadas por quem as refaz."""
import terrain
import terrain_grid
import terrain_infra
import terrain_profile
import terrain_resize

# Mudança em qualquer destes campos redesenha o terreno inteiro. Grade e base: ver `_whole`.
_GLOBAL = ('format', 'id', 'enabled', 'material')
_CHANNELS = ('delta', 'paint', 'mask')


def regions(before, after, report=None):
    """Regiões (rx, rz) da grade cujo terreno muda, com a margem das normais; vazio sem mudança de terreno.

    None quando o mundo nasce, some ou muda por inteiro. Perfil de via que acompanha o solo entra junto. Numa
    troca de grade incremental os índices são os da grade nova e entram as regiões novas e as de borda.
    `report` (o `world_summary` da prévia) é dispensável: a diferença é lida dos documentos."""
    old, new = before.world, after.world
    if old is new:
        return set()
    if _whole(old, new):
        return None
    grid = new['grid']
    cells, windows = _dirty(old, new)
    found = cell_regions(grid, cells)
    for window in windows:
        found.update(terrain_grid.affected(grid, window, 1))
    if old['grid'] != grid:
        found.update(terrain_resize.resize(old['grid'], grid).fresh)
    if ('surface' in old) != ('surface' in new):
        nx, nz = terrain_grid.validate_grid(grid)
        found.update(terrain_grid.affected(grid, (0, 0, nx, nz), 0))
    return found


def rects(before, after):
    """Retângulos (x0, z0, x1, z1), em metros, que contêm o terreno alterado; None quando a mudança é global."""
    return world_rects(before.world, after.world)


def world_rects(old, new):
    """Como `rects`, sobre dois mundos da fonte."""
    if old is new:
        return []
    if _whole(old, new):
        return None
    grid = new['grid']
    cells, windows = _dirty(old, new)
    if cells:
        columns, rows = [i for i, _ in cells], [j for _, j in cells]
        windows = [(min(columns), min(rows), max(columns), max(rows)), *windows]
    if old['grid'] != grid:
        windows = [*windows, *terrain_resize.resize(old['grid'], grid).strips]
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    # Uma amostra de margem: a interpolação e as normais alcançam as células vizinhas.
    return [(ox+(i0-1)*spacing, oz+(j0-1)*spacing, ox+(i1+1)*spacing, oz+(j1+1)*spacing)
            for i0, j0, i1, j1 in windows]


def pcg_changes(before, after):
    """IDs de resultados e manuais do PCG criados, removidos ou alterados."""
    return set(_pcg_diff(before.world, after.world))


def pcg_regions(before, after):
    """Regiões (rx, rz) donas ou tocadas pelos itens alterados, antes e depois, na grade de `after`."""
    found = set()
    for pair in _pcg_diff(before.world, after.world).values():
        for item in pair:
            if item is not None:
                found.add(tuple(item['region']))
                found.update(tuple(ref) for ref in item['refs'])
    return found


def _whole(old, new):
    if old is None or new is None:
        return old is not new
    if any(old.get(key) is not new.get(key) and old.get(key) != new.get(key) for key in _GLOBAL):
        return True
    if old['grid'] == new['grid']:
        return old['base'] is not new['base'] and old['base'] != new['base']
    return terrain_resize.resize(old['grid'], new['grid']) is None or not terrain_resize.same_base(old, new)


_last = None, None, None  # O mesmo par é pedido pela validação, pelo PCG e por quem refaz a cena.


def _dirty(old, new):
    """(amostras (i, j) alteradas, janelas (i0, j0, i1, j1) da infraestrutura alterada)."""
    global _last
    previous, current, result = _last
    if previous is not old or current is not new:
        result = _compare(old, new)
        _last = old, new, result
    return result


def _compare(old, new):
    if old['grid'] != new['grid']:  # O antigo nos índices novos: só conta o que mudou no mundo.
        old = terrain_resize.reindex(old, new['grid'])[0]
    cells, sculpted = set(), set()
    before, after = ({layer['id']: layer for layer in world['layers']} for world in (old, new))
    common = [ident for ident in before if ident in after]
    reordered = common != [ident for ident in after if ident in before]
    for ident in before.keys() | after.keys():
        a, b = before.get(ident), after.get(ident)
        if a is b and not reordered:
            continue
        found = set()
        toggled = a is None or b is None or a['enabled'] != b['enabled'] or a['stage'] != b['stage'] or reordered
        for channel in _CHANNELS:
            first, second = (layer.get(channel, {}) if layer else {} for layer in (a, b))
            if toggled:
                found.update(first)
                found.update(second)
            elif first is not second:
                found.update(name for name, value in second.items() if first.get(name) is not value
                             and first.get(name) != value)
                found.update(name for name in first if name not in second)
        samples = {(int(i), int(j)) for i, _, j in (name.partition(',') for name in found)}
        cells |= samples
        if any(layer and layer['stage'] == 'sculpt' for layer in (a, b)):
            sculpted |= samples
    windows = []
    grid = new['grid']
    first, second = old.get('infrastructure', {}), new.get('infrastructure', {})
    for ident in first.keys() | second.keys():
        specs = [infra.get(ident) for infra in (first, second)]
        if specs[0] != specs[1]:
            windows.extend(terrain_infra.bounds(grid, spec) for spec in specs if spec is not None)
        elif sculpted and specs[1]['kind'] == 'road' and specs[1]['mode'] == 'follow':
            windows.extend(_road_windows(old, new, specs[1], sculpted))
    return cells, windows


def _road_windows(old, new, spec, sculpted):
    """Trechos de uma via que acompanha o solo cujas cotas a escultura mudou."""
    grid = new['grid']
    i0, j0, i1, j1 = terrain_infra.bounds(grid, spec)
    if not any(i0 <= i <= i1 and j0 <= j <= j1 for i, j in sculpted):
        return []
    imported = terrain.imported(new)
    points, was = terrain_profile.axis(old, spec, imported)
    _, now = terrain_profile.axis(new, spec, imported)
    windows = []
    for k, (a, b) in enumerate(zip(was, now)):
        if a != b:
            path = points[max(0, k-1):k+2]
            windows.append(terrain_infra.bounds(grid, dict(spec, path=path)))
    return windows


def cell_regions(grid, cells):
    """Regiões com alguma amostra a até uma de distância das amostras `cells`; a região k cobre [k*r, k*r+r]."""
    if not cells:
        return set()
    nx, nz = terrain_grid.validate_grid(grid)
    region = grid['region']

    def span(sample, count):
        low, high = max(0, sample-1), min(count, sample+1)
        return range(max(0, (low-1)//region), min(-(-count//region)-1, high//region)+1)

    columns = {i: span(i, nx) for i in {i for i, _ in cells}}
    rows = {j: span(j, nz) for j in {j for _, j in cells}}
    return {(rx, rz) for i, j in cells for rx in columns[i] for rz in rows[j]}


def _pcg_diff(old, new):
    """{ID: (item antes, item depois)} dos itens colocados que mudaram."""
    first, second = ((world or {}).get('pcg') for world in (old, new))
    if first is second:
        return {}
    if first and second and old['grid'] != new['grid']:  # Trocar só de índice de região não é mudança.
        first = terrain_resize.shift_pcg(first, new['grid'])
    first, second = ({**(pcg or {}).get('results', {}), **(pcg or {}).get('manual', {})} for pcg in (first, second))
    return {ident: (first.get(ident), second.get(ident)) for ident in first.keys() | second.keys()
            if first.get(ident) is not second.get(ident) and first.get(ident) != second.get(ident)}
