"""Pesos globais de materiais do terreno: regras, pintura e quantização exata por janela.

`weights` devolve uint8 [j, i, max(6, catálogo)] com soma 255 por vértice, um canal por entrada da paleta;
`contact` resume um vetor. Cada região desenha até seis materiais: `region_slots` escolhe a linha deles,
`compact` recorta os pesos por ela e `sparse` os guarda como a grade de contato os lê.
Nada aqui grava arquivos: a fonte do mundo é só lida.
"""
import numpy as np

from structure import Invalid
import terrain
import terrain_grid

OWNER = 'world'
SLOTS = 6  # Materiais que uma região desenha; o motor usa a mesma regra de linha (height_grid.hpp).
FREE = 255  # Vaga sem material na linha da região.
REGION_SIDE = 64  # Regiões por eixo que a tabela do motor distingue.
SAMPLE_BYTES = 2 * SLOTS  # Seis índices do catálogo e seis pesos por amostra da grade de contato.
UNITS = 255
RULE_FILTERS = ('altitude', 'slope', 'distance')


def weights(world, bounds, *, imported=None, halo=None):
    """Pesos uint8 [j, i, max(6, catálogo)]. O halo opcional é a altura original com uma amostra de margem."""
    surface = _surface(world)
    ids, index, base = _palette(surface)
    nx, nz = terrain_grid.validate_grid(world['grid'])
    i0, j0, i1, j1 = _bounds(bounds, nx, nz)
    grid = world['grid']
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    # Uma amostra a mais de cada lado entra no halo, como em terrain_mesh, para o gradiente.
    hi0, hj0 = max(0, i0 - 1), max(0, j0 - 1)
    hi1, hj1 = min(nx, i1 + 1), min(nz, j1 + 1)
    if halo is None:
        halo = terrain.compose(world, bounds=(hi0, hj0, hi1, hj1), imported=imported)
    halo = halo.astype(np.float64, copy=False)
    rows = slice(j0 - hj0, j1 - hj0 + 1)
    cols = slice(i0 - hi0, i1 - hi0 + 1)
    rules = surface['rules']
    needed = {f for rule in rules for f in RULE_FILTERS if f in rule}
    height = halo[rows, cols]
    slope = None
    if 'slope' in needed:
        dz, dx = np.gradient(halo, spacing)
        slope = np.degrees(np.arctan(np.hypot(dx[rows, cols], dz[rows, cols])))
    distance = None
    if 'distance' in needed:
        distance = _distance(surface['water'], (i0, j0, i1, j1), (ox, oz), spacing)

    painted = [sample for layer in world['layers']
               if layer['stage'] == 'finish' and layer['enabled'] and 'paint' in layer
               for sample in terrain._samples(layer['paint'], bounds, nx, nz)]
    # Só os materiais citados aqui ocupam colunas: um catálogo grande não pesa na janela.
    used = {base, *(index[rule['material']] for rule in rules),
            *(index[identifier] for _, _, paint in painted for identifier in paint)}
    used = sorted(used, key=ids.__getitem__)  # O empate da quantização vai para o menor id.
    column = {ids[k]: c for c, k in enumerate(used)}
    vec = np.zeros((j1 - j0 + 1, i1 - i0 + 1, len(used)), dtype=np.float64)
    vec[..., column[ids[base]]] = 1.
    for rule in rules:
        factor = np.full(height.shape, float(rule['opacity']))
        if 'altitude' in rule:
            factor *= _ramp(height, rule['altitude'])
        if 'slope' in rule:
            factor *= _ramp(slope, rule['slope'])
        if 'distance' in rule:
            factor *= _ramp(distance, rule['distance'])
        vec *= (1. - factor)[..., None]
        vec[..., column[rule['material']]] += factor

    for i, j, paint in painted:
        cell = vec[j - j0, i - i0]
        cell *= 1. - sum(paint.values())
        for identifier, value in paint.items():
            cell[column[identifier]] += value

    out = np.zeros((*vec.shape[:2], max(SLOTS, len(ids))), dtype=np.uint8)
    out[..., used] = _quantize(_normalize(vec, column[ids[base]]))
    return out


def region_slots(weights):
    """Linha uint8 [6] dos materiais que os canais de `weights` pedem a uma região.

    Com todos abaixo do sexto, a linha é a identidade: a região não muda quando o catálogo cresce. Senão são
    os ativos em ordem de catálogo, com as vagas livres no fim. Mais de seis ativos é recusa."""
    active = np.flatnonzero(weights.reshape(-1, weights.shape[-1]).any(axis=0))
    if not active.size or active[-1] < SLOTS:
        return np.arange(SLOTS, dtype=np.uint8)
    if active.size > SLOTS:
        raise _crowded(f'{active.size} materiais na mesma região')
    row = np.full(SLOTS, FREE, dtype=np.uint8)
    row[:active.size] = active
    return row


def region_row(weights, rx, rz):
    """`region_slots` com a região (rx, rz) nomeada na recusa."""
    try:
        return region_slots(weights)
    except Invalid as error:
        raise Invalid(OWNER, 'surface', f'região {rx},{rz}: {error.detail["cause"]}', error.detail['fix']) from None


def compact(weights, slots):
    """Pesos [j, i, 6] na ordem da linha da região."""
    if weights.shape[-1] == SLOTS and np.array_equal(slots, np.arange(SLOTS)):
        return weights
    out = np.zeros((*weights.shape[:-1], SLOTS), dtype=np.uint8)
    taken = np.flatnonzero(slots < weights.shape[-1])
    out[..., taken] = weights[..., slots[taken]]
    return out


def sparse(weights):
    """[..., 12] por amostra: seis índices do catálogo e os seis pesos; vaga sem peso é índice 0."""
    present = weights != 0
    if (present.sum(axis=-1) > SLOTS).any():
        raise _crowded('uma amostra mistura mais de seis materiais')
    order = np.argsort(~present, axis=-1, kind='stable')[..., :SLOTS]
    taken = np.take_along_axis(weights, order, axis=-1)
    return np.ascontiguousarray(np.concatenate([np.where(taken, order, 0), taken], axis=-1).astype(np.uint8))


def check_sides(world):
    """A tabela do motor repete a cada 64 regiões: só um catálogo acima de seis depende disso."""
    nx, nz = terrain_grid.validate_grid(world['grid'])
    region = world['grid']['region']
    if len(_surface(world)['palette']) > SLOTS and max(nx, nz) > region * REGION_SIDE:
        raise Invalid(OWNER, 'grid.region', f'mais de {REGION_SIDE} regiões em um eixo com mais de seis materiais',
                      'Aumente grid.region ou use até seis materiais')


def check_regions(world, regions, *, imported=None):
    """Recusa, antes de gravar ou publicar, uma região (rx, rz) com mais de seis materiais."""
    if world is None or 'surface' not in world or len(world['surface']['palette']) <= SLOTS:
        return
    check_sides(world)
    nx, nz = terrain_grid.validate_grid(world['grid'])
    side = world['grid']['region']
    if imported is None:
        imported = terrain.imported(world)
    for rx, rz in sorted(regions):
        bounds = (rx * side, rz * side, min(rx * side + side, nx), min(rz * side + side, nz))
        region_row(weights(world, bounds, imported=imported), rx, rz)


def _crowded(reason):
    return Invalid(OWNER, 'surface', reason, 'Deixe até seis materiais por região: ajuste a pintura ou as regras')


def contact(surface, weights):
    """Resume os pesos interpolados do catálogo: material, pesos normalizados, atrito médio e passo dominante."""
    palette = surface['palette']
    ids, index, base = _palette(surface)
    count = len(palette)
    vec = _normalize(np.asarray(weights, dtype=np.float64)[:count], base)
    material = min(range(count), key=lambda k: (-vec[k], ids[k]))
    steps = {}
    for k, entry in enumerate(palette):
        steps[entry['step']] = steps.get(entry['step'], 0.) + float(vec[k])
    return {
        'material': ids[material],
        'weights': {ids[k]: float(vec[k]) for k in range(count)},
        'dry': float(sum(vec[k] * palette[k]['dry'] for k in range(count))),
        'wet': float(sum(vec[k] * palette[k]['wet'] for k in range(count))),
        'step': min(steps, key=lambda s: (-steps[s], s)),
    }


def _surface(world):
    if 'surface' not in world:
        raise Invalid(OWNER, 'surface', 'superfície ausente', 'Declare world.surface antes de pesar o terreno')
    return world['surface']


def _palette(surface):
    ids = [entry['id'] for entry in surface['palette']]
    index = {identifier: k for k, identifier in enumerate(ids)}
    return ids, index, index[surface['base']]


def _bounds(bounds, nx, nz):
    if not isinstance(bounds, (tuple, list)) or len(bounds) != 4 or any(type(v) is not int for v in bounds):
        raise Invalid(OWNER, 'bounds', 'janela inválida', 'Use (i0, j0, i1, j1) inteiros')
    i0, j0, i1, j1 = bounds
    if not (0 <= i0 <= i1 <= nx and 0 <= j0 <= j1 <= nz):
        raise Invalid(OWNER, 'bounds', 'janela fora da grade ou invertida',
                      f'Use 0<=i0<=i1<={nx} e 0<=j0<=j1<={nz}')
    return i0, j0, i1, j1


def _ramp(value, pair):
    """Suavização 0..1 entre os extremos inclusivos; o par pode ser decrescente."""
    start, end = pair
    t = np.clip((value - start) / (end - start), 0., 1.)
    return t * t * (3. - 2. * t)


def _distance(water, window, origin, spacing):
    """Menor distância horizontal em metros de cada amostra da janela às margens; só vira array quando há filtro."""
    i0, j0, i1, j1 = window
    ox, oz = origin
    px, pz = np.meshgrid(ox + np.arange(i0, i1 + 1, dtype=np.float64) * spacing,
                         oz + np.arange(j0, j1 + 1, dtype=np.float64) * spacing)
    best = np.full(px.shape, np.inf)
    for line in water:
        for (ax, az), (bx, bz) in zip(line, line[1:]):
            dx, dz = bx - ax, bz - az
            t = np.clip(((px - ax) * dx + (pz - az) * dz) / (dx * dx + dz * dz), 0., 1.)
            np.minimum(best, np.hypot(px - (ax + t * dx), pz - (az + t * dz)), out=best)
    return best


def _normalize(raw, base):
    """Pesos não negativos normalizados no último eixo; sem massa positiva, volta ao base puro."""
    clean = np.maximum(raw, 0.)
    total = clean.sum(axis=-1, keepdims=True)
    fallback = np.zeros_like(clean)
    fallback[..., base] = 1.
    return np.where(total > 0., clean / np.where(total > 0., total, 1.), fallback)


def _quantize(vec):
    """Converte para 255 unidades por maiores restos; as colunas já vêm na ordem de id, que desempata."""
    units = vec * UNITS
    floor = np.floor(units)
    deficit = (UNITS - floor.sum(axis=-1)).astype(np.int64)
    order = np.argsort(floor - units, axis=-1, kind='stable')
    position = np.argsort(order, axis=-1)
    return (floor + (position < deficit[..., None])).astype(np.uint8)
