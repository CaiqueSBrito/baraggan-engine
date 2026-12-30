"""Troca de grade que conserva o conteúdo: cada amostra, mapa importado e objeto fica no mesmo ponto do mundo.

Com o mesmo espaçamento, a origem anda em amostras inteiras. Se além disso a região é a mesma e a origem anda em
regiões inteiras (`resize`), o preparo refaz só as regiões novas ou de borda e as demais ficam como estão.
Índices novos = índices antigos + (di, dj). Nada aqui altera a fonte recebida."""
import base64
from typing import NamedTuple

import numpy as np

import terrain_grid
import terrain_heightmap
from structure import Invalid

_CHANNELS = ('delta', 'mask', 'paint')


class Resize(NamedTuple):
    """Passagem incremental de uma grade para outra; regiões (rx, rz) sempre da grade que as contém."""
    di: int
    dj: int
    fresh: frozenset  # Regiões novas: criadas, ou cuja borda mudou de tamanho ou de vizinhança.
    gone: frozenset  # Regiões antigas que deixam de existir.
    strips: tuple  # Janelas (i0, j0, i1, j1) da grade nova que a antiga não cobria.
    counts: tuple  # Regiões (colunas, linhas) da grade antiga.
    shift: tuple  # (colunas, linhas) de região a somar ao índice antigo.

    def previous(self, at):
        """Região antiga no mesmo lugar da região nova `at`; None se ela é inédita."""
        old = at[0] - self.shift[0], at[1] - self.shift[1]
        return old if 0 <= old[0] < self.counts[0] and 0 <= old[1] < self.counts[1] else None


def layout(old, new):
    """(di, dj) quando as duas grades partilham a malha de amostras; None com outro espaçamento ou fase."""
    spacing = float(new['spacing'])
    if float(old['spacing']) != spacing:
        return None
    shift = []
    for before, after in zip(old['origin'], new['origin']):
        cells = (float(before) - float(after)) / spacing
        if abs(cells - round(cells)) > 1e-7:
            return None
        shift.append(round(cells))
    return tuple(shift)


def resize(old, new):
    """`Resize` de `old` para `new`; None quando a mudança pede o preparo inteiro."""
    shift = layout(old, new)
    region = new['region']
    if shift is None or old['region'] != region or shift[0] % region or shift[1] % region:
        return None
    before, after = terrain_grid.validate_grid(old), terrain_grid.validate_grid(new)
    low = [max(0, d) for d in shift]
    high = [min(n, d + m) for d, m, n in zip(shift, before, after)]
    if low[0] >= high[0] or low[1] >= high[1]:
        return None
    counts = tuple(-(-n // region) for n in before)
    total = tuple(-(-n // region) for n in after)
    step = tuple(d // region for d in shift)
    kept = [{r for r in range(count) if 0 <= r - k < was and _span(r - k, m, region, d) == _span(r, n, region, 0)}
            for r_axis, (m, n, d, k, was, count) in enumerate(zip(before, after, shift, step, counts, total))]
    fresh = frozenset((rx, rz) for rx in range(total[0]) for rz in range(total[1])
                      if rx not in kept[0] or rz not in kept[1])
    gone = frozenset((rx, rz) for rx in range(counts[0]) for rz in range(counts[1])
                     if not (0 <= rx + step[0] < total[0] and 0 <= rz + step[1] < total[1]))
    (a0, b0), (a1, b1), (nx, nz) = low, high, after
    strips = tuple(box for box, used in (((0, 0, a0, nz), a0 > 0), ((a1, 0, nx, nz), a1 < nx),
                                         ((a0, 0, a1, b0), b0 > 0), ((a0, b1, a1, nz), b1 < nz)) if used)
    return Resize(*shift, fresh, gone, strips, counts, step)


def _span(r, count, region, shift):
    """Amostras da região `r` e a janela das normais dela, deslocadas."""
    low, high = r*region, min(r*region + region, count)
    return low + shift, high + shift, max(0, low - 1) + shift, min(count, high + 1) + shift


def rise(*samples):
    """Desnível entre a menor e a maior altura de `terrain_mesh.Sample`s; None é região que não existia."""
    bases = [sample.base for sample in samples if sample is not None]
    return float(max(base.max() for base in bases) - min(base.min() for base in bases))


def same_base(old, new):
    """O relevo de origem do mundo novo é o do antigo visto na grade dele."""
    if old['base'] == new['base']:
        return True
    if old['base']['kind'] != 'import' or new['base']['kind'] != 'import':
        return False
    shift = layout(old['grid'], new['grid'])
    return shift is not None and _shift_import(old['base'], new['grid'], shift) == new['base']


def reindex(world, grid):
    """(mundo visto na grade `grid`, {canal: amostras cortadas}); a grade tem de partilhar a malha (`layout`).

    Amostras e mapa importado mudam de índice, e o mapa repete a borda no que é novo; os objetos do PCG
    conservam a posição e trocam de região. Não valida: o que ficar fora da grade é recusado por quem valida."""
    shift = layout(world['grid'], grid)
    if shift is None:
        raise ValueError('as grades não partilham a malha de amostras')
    nx, nz = terrain_grid.validate_grid(grid)
    layers, dropped = _shift_layers(world['layers'], *shift, nx, nz)
    result = {**world, 'grid': grid, 'layers': layers}
    if world['base']['kind'] == 'import':
        result['base'] = _shift_import(world['base'], grid, shift)
    if 'pcg' in world:
        result['pcg'] = shift_pcg(world['pcg'], grid)
    return result, dropped


def _shift_layers(layers, di, dj, nx, nz):
    result, dropped = [], {}
    for layer in layers:
        changed = None
        for name in _CHANNELS:
            values = layer.get(name)
            if not values:
                continue
            kept = {}
            for cell, value in values.items():
                i, _, j = cell.partition(',')
                i, j = int(i) + di, int(j) + dj
                if 0 <= i <= nx and 0 <= j <= nz:
                    kept[f'{i},{j}'] = value
            if len(kept) == len(values) and not di and not dj:
                continue
            if len(kept) != len(values):
                dropped[name] = dropped.get(name, 0) + len(values) - len(kept)
            if changed is None:
                changed = dict(layer)
            # `delta` é campo obrigatório; máscara e pintura vazias não se gravam.
            if kept or name == 'delta':
                changed[name] = dict(sorted(kept.items()))
            else:
                del changed[name]
        result.append(layer if changed is None else changed)
    return result, dropped


def _shift_import(base, grid, shift):
    nx, nz = terrain_grid.validate_grid(grid)
    spec, (di, dj) = base['spec'], shift
    if not di and not dj and (spec['width'], spec['height']) == (nx + 1, nz + 1):
        return base
    raw = np.frombuffer(base64.b64decode(base['bytes']), terrain_heightmap.FORMATS[spec['format']])
    raw = raw.reshape(spec['height'], spec['width'])
    # As linhas do arquivo seguem a orientação dele; o deslocamento é nas da grade.
    flip = -1 if spec['orientation'] == '-z' else 1
    rows = np.clip(np.arange(nz + 1) - dj, 0, spec['height'] - 1)
    cols = np.clip(np.arange(nx + 1) - di, 0, spec['width'] - 1)
    moved = raw[::flip][np.ix_(rows, cols)][::flip]
    return {**base, 'spec': {**spec, 'width': nx + 1, 'height': nz + 1},
            'bytes': base64.b64encode(moved.tobytes()).decode('ascii')}


def shift_pcg(pcg, grid):
    """O PCG com a região dona e as tocadas de cada objeto calculadas na grade `grid`, como o gerador as calcula."""
    import pcg_space  # Local: o espaço do PCG importa o terreno inteiro.
    modules = {}

    def seat(item):
        source = item['graph'], item['node']
        if source not in modules:
            modules[source] = pcg_space._module(pcg['graphs'], *source)
        reach = item['radius']*item['scale']
        if modules[source] is not None:
            reach = max(reach, modules[source][0]*item['scale']/2)
        owner, refs = pcg_space.regions(grid, item['position'], reach)
        if owner == item['region'] and refs == item['refs']:
            return item
        return {**item, 'region': owner, 'refs': refs}

    result = dict(pcg)
    for name in ('results', 'manual'):
        result[name] = {ident: seat(item) for ident, item in pcg[name].items()}
    return result


def block(samples, meta, grid):
    """(metadados, amostras) do bloco de alturas do pacote levado à grade `grid`, antes dos recortes novos.

    `samples` é o bloco anterior em bytes uint8: as alturas float32 de toda a grade e, depois, os bytes fixos de
    cada amostra (pesos). Amostra inédita sai zerada: os recortes das regiões de `Resize.fresh` a preenchem."""
    old = dict(origin=meta['origin'], spacing=meta['spacing'])
    shift = layout(old, grid)
    width, depth = meta['nx'] + 1, meta['nz'] + 1
    extra, rest = divmod(samples.size - 4*width*depth, width*depth)
    if shift is None or rest or extra < 0:
        raise Invalid('terrain', 'grid', 'bloco de alturas incompatível com a grade nova', 'Refaça o preparo')
    nx, nz = terrain_grid.validate_grid(grid)
    di, dj = shift
    i0, i1 = max(0, di), min(nx, di + width - 1) + 1
    j0, j1 = max(0, dj), min(nz, dj + depth - 1) + 1
    result = np.zeros((4 + extra)*(nx + 1)*(nz + 1), np.uint8)
    at, out = 0, 0
    for stride in (4, extra):
        source = samples[at:at + stride*width*depth].reshape(depth, width, stride)
        target = result[out:out + stride*(nx + 1)*(nz + 1)].reshape(nz + 1, nx + 1, stride)
        if i0 < i1 and j0 < j1:
            target[j0:j1, i0:i1] = source[j0 - dj:j1 - dj, i0 - di:i1 - di]
        at += stride*width*depth
        out += stride*(nx + 1)*(nz + 1)
    return dict(meta, origin=list(grid['origin']), nx=nx, nz=nz, region=grid['region']), result
