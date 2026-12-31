"""Fonte do terreno do bairro: validação, composição de janelas e relevo v1 reversível.

Alturas em metros, +Y alto. Matrizes saem em [j, i]: j cresce em z (linha), i cresce em x (coluna).
Coordenadas de janela são inclusivas e globais; a fonte nunca é mutada aqui.
"""
import base64
import binascii
import math
from hashlib import blake2s
from numbers import Real

import numpy as np

import terrain_grid
import terrain_heightmap
import terrain_surface
import terrain_infra
import terrain_profile
from structure import Invalid, key


FORMAT = 1
OWNER = 'world'
STAGES = ('sculpt', 'infrastructure', 'finish')
WORLD_FIELDS = {'format', 'id', 'enabled', 'grid', 'material', 'spawn', 'base', 'layers'}
LAYER_FIELDS = {'id', 'stage', 'enabled', 'delta'}
LAYER_OPTIONAL = {'mask', 'paint'}
NOISE_FIELDS = {'kind', 'height', 'version', 'seed', 'frequency', 'amplitude'}
NOISE_VERSION = 1


def validate(world):
    """Confere a fonte inteira sem alterá-la; erro aponta campo, motivo e correção."""
    optional = {k for k in ('surface', 'infrastructure', 'pcg') if isinstance(world, dict) and k in world}
    _exact(world, WORLD_FIELDS | optional, 'world')
    if type(world['format']) is not int or world['format'] != FORMAT:
        raise Invalid(OWNER, 'format', 'formato de fonte inválido', f'Use format: {FORMAT}')
    key(world['id'], OWNER)
    if type(world['enabled']) is not bool:
        raise Invalid(OWNER, 'enabled', 'valor não é booleano', 'Use true ou false')
    nx, nz = terrain_grid.validate_grid(world['grid'])
    key(world['material'], OWNER, 'material')
    _spawn(world['spawn'], world['grid'])
    _base(world['base'], nx, nz)
    _layers(world['layers'], nx, nz)
    terrain_infra.validate(world)
    terrain_surface.validate(world, nx, nz, _cell)
    if 'pcg' in world:
        import pcg_schema  # Local: o PCG importa o terreno e não deve carregar com este módulo.
        pcg_schema.validate(world)


def compose(world, *, bounds=None, before=None, imported=None):
    """Matriz float32 [j, i] da fonte na janela inclusiva (i0, j0, i1, j1); sem bounds, a grade inteira.

    `before` exclui a camada indicada e as seguintes. `imported` é a matriz já decodificada
    por `imported(world)`, para recortar janelas sem decodificar de novo.
    """
    nx, nz = terrain_grid.validate_grid(world['grid'])
    window = _window(bounds, nx, nz)
    return _compose(world, window, nx, nz, before, imported)


class Composer:
    """Índice efêmero de alturas; o world deve permanecer imutável durante sua existência."""

    def __init__(self, world, *, imported=None):
        self.world = world
        self.nx, self.nz = terrain_grid.validate_grid(world['grid'])
        self.imported = imported
        self.indexed = {}
        for layer in world['layers']:
            if not layer['enabled'] or not layer['delta']:
                continue
            triples = []
            for name, value in layer['delta'].items():
                i, j = _cell(name, self.nx, self.nz)
                triples.append((j, i, value))
            data = np.asarray(triples, dtype=np.float64)
            data = data[np.argsort(data[:, 0], kind='stable')]
            self.indexed[layer['id']] = (data[:, 0].astype(np.intp), data[:, 1].astype(np.intp), data[:, 2])

    def compose(self, bounds=None):
        window = _window(bounds, self.nx, self.nz)
        return _compose(self.world, window, self.nx, self.nz, None, self.imported, self.indexed)


def _compose(world, window, nx, nz, before, imported, indexed=None):
    i0, j0, i1, j1 = window
    heights = _window_base(world, window, imported)
    # O perfil entra uma vez, antes do primeiro estágio finish; sem finish, ao fim da lista.
    profiled = 'infrastructure' in world and (
        before is None or any(layer['id'] == before and layer['stage'] == 'finish' for layer in world['layers']))
    for layer in _layers_before(world['layers'], before):
        if profiled and layer['stage'] == 'finish':
            terrain_profile.apply(world, window, heights, imported)
            profiled = False
        if not layer['enabled']:
            continue
        if indexed is None:
            for i, j, value in _samples(layer['delta'], window, nx, nz):
                heights[j-j0, i-i0] += value
        elif layer['delta']:
            rows, columns, values = indexed[layer['id']]
            start, end = np.searchsorted(rows, (j0, j1 + 1))
            rows, columns, values = rows[start:end], columns[start:end], values[start:end]
            inside = (columns >= i0) & (columns <= i1)
            heights[rows[inside] - j0, columns[inside] - i0] += values[inside]
    if profiled:
        terrain_profile.apply(world, window, heights, imported)
    # Conversão com estouro vira inf; a checagem abaixo recusa antes de sair da composição.
    with np.errstate(over='ignore'):
        result = heights.astype('<f4')
    if not np.isfinite(result).all():
        raise Invalid(OWNER, 'height', 'altura fora do intervalo float32', 'Use alturas e amplitudes menores')
    return result


def imported(world):
    """Matriz base importada em [j, i], decodificada; None quando a base não é import."""
    if world['base']['kind'] != 'import':
        return None
    return _decode_import(world)


def _decode_import(world):
    base = world['base']
    raw = base64.b64decode(base['bytes'], validate=True)
    return terrain_heightmap.decode(raw, base['spec'])


def _exact(value, fields, field):
    if not isinstance(value, dict) or set(value) != fields:
        raise Invalid(OWNER, field, 'campos não conferem', 'Use exatamente ' + ', '.join(sorted(fields)))


def _number(value, field):
    if (type(value) not in (float, int) and (isinstance(value, bool) or not isinstance(value, Real))) or not math.isfinite(value):
        raise Invalid(OWNER, field, 'valor não é número finito', 'Use número em metros')
    return float(value)


def _spawn(spawn, grid):
    if not isinstance(spawn, (list, tuple)) or len(spawn) != 2:
        raise Invalid(OWNER, 'spawn', 'ponto inválido', 'Use [x, z] em metros')
    x, z = (_number(v, 'spawn') for v in spawn)
    ox, oz = (float(v) for v in grid['origin'])
    width, depth = (float(v) for v in grid['size'])
    if not (ox <= x <= ox + width and oz <= z <= oz + depth):
        raise Invalid(OWNER, 'spawn', 'ponto fora da grade', 'Use um ponto dentro da origem e do tamanho da grade')


def _base(base, nx, nz):
    if not isinstance(base, dict) or 'kind' not in base:
        raise Invalid(OWNER, 'base', 'base inválida', "Use kind 'flat', 'noise' ou 'import'")
    kind = base['kind']
    if kind == 'flat':
        _exact(base, {'kind', 'height'}, 'base')
        _number(base['height'], 'height')
    elif kind == 'noise':
        _exact(base, NOISE_FIELDS, 'base')
        _number(base['height'], 'height')
        if type(base['version']) is not int or base['version'] != NOISE_VERSION:
            raise Invalid(OWNER, 'version', 'versão de ruído desconhecida', f'Use version: {NOISE_VERSION}')
        seed = base['seed']
        if type(seed) is not int or not 0 <= seed <= terrain_grid.UINT32_MAX:
            raise Invalid(OWNER, 'seed', 'semente fora de uint32', 'Use inteiro de 0 a 4294967295')
        if _number(base['frequency'], 'frequency') <= 0:
            raise Invalid(OWNER, 'frequency', 'frequência não positiva', 'Use ciclos por metro maiores que zero')
        if _number(base['amplitude'], 'amplitude') < 0:
            raise Invalid(OWNER, 'amplitude', 'amplitude negativa', 'Use metros maiores ou iguais a zero')
    elif kind == 'import':
        _exact(base, {'kind', 'spec', 'bytes'}, 'base')
        _import(base, nx, nz)
    else:
        raise Invalid(OWNER, 'base', 'tipo de base desconhecido', "Use 'flat', 'noise' ou 'import'")


def _import(base, nx, nz):
    spec = base['spec']
    if not isinstance(spec, dict):
        raise Invalid(OWNER, 'spec', 'formato inválido', 'Use um dict com as chaves do mapa de alturas')
    width, height = spec.get('width'), spec.get('height')
    if type(width) is not int or width != nx + 1 or type(height) is not int or height != nz + 1:
        raise Invalid(OWNER, 'spec', 'amostras do mapa não conferem com a grade',
                      f'Use width {nx + 1} e height {nz + 1}')
    if not isinstance(spec.get('format'), str) or spec['format'] not in terrain_heightmap.FORMATS:
        raise Invalid(OWNER, 'spec', 'formato desconhecido', "Use 'f32le' ou 'u16le'")
    expected = width * height * terrain_heightmap.FORMATS[spec['format']].itemsize
    text = base['bytes']
    if not isinstance(text, str):
        raise Invalid(OWNER, 'bytes', 'bytes inválidos', 'Use texto base64 canônico')
    if len(text) != 4 * ((expected + 2) // 3):
        raise Invalid(OWNER, 'bytes', 'tamanho base64 divergente', f'Use {expected} bytes brutos em base64')
    try:
        raw = base64.b64decode(text, validate=True)
    except binascii.Error as error:
        raise Invalid(OWNER, 'bytes', 'base64 inválido', 'Regrave o mapa em base64 padrão') from error
    if base64.b64encode(raw).decode('ascii') != text:
        raise Invalid(OWNER, 'bytes', 'base64 não canônico', 'Regrave o mapa em base64 padrão')
    terrain_heightmap.decode(raw, spec)


def _layers(layers, nx, nz):
    if not isinstance(layers, list):
        raise Invalid(OWNER, 'layers', 'lista inválida', 'Use uma lista de camadas')
    seen = set()
    rank = 0
    for layer in layers:
        if not isinstance(layer, dict) or not LAYER_FIELDS <= set(layer) or not set(layer) <= LAYER_FIELDS | LAYER_OPTIONAL:
            raise Invalid(OWNER, 'layers', 'campos não conferem', 'Use id, stage, enabled e delta; mask é opcional e paint só em finish')
        identifier = key(layer['id'], OWNER, 'layers')
        if identifier in seen:
            raise Invalid(OWNER, 'layers', 'camada duplicada', 'Atribua um id único a cada camada')
        seen.add(identifier)
        if layer['stage'] not in STAGES:
            raise Invalid(OWNER, 'stage', 'estágio desconhecido', 'Use sculpt, infrastructure ou finish')
        if 'paint' in layer and layer['stage'] != 'finish':
            raise Invalid(OWNER, 'paint', 'pintura fora de finish', 'Mova a pintura para uma camada finish')
        current = STAGES.index(layer['stage'])
        if current < rank:
            raise Invalid(OWNER, 'layers', 'estágio fora de ordem', 'Ordene sculpt, infrastructure, finish')
        rank = current
        if type(layer['enabled']) is not bool:
            raise Invalid(OWNER, 'enabled', 'valor não é booleano', 'Use true ou false')
        _delta(layer['delta'], nx, nz)


def _delta(delta, nx, nz):
    if not isinstance(delta, dict):
        raise Invalid(OWNER, 'delta', 'delta inválido', "Use um dict com chaves 'i,j'")
    for name, value in delta.items():
        _cell(name, nx, nz)
        _number(value, 'delta')


def _cell(name, nx, nz):
    # Chave canônica: dois inteiros decimais sem sinal, sem zeros à esquerda.
    a, _, b = name.partition(',') if isinstance(name, str) else ('', '', '')
    if not (a.isdecimal() and b.isdecimal() and name.isascii()
            and (len(a) == 1 or a[0] != '0') and (len(b) == 1 or b[0] != '0')):
        raise Invalid(OWNER, 'delta', 'chave de amostra inválida', "Use 'i,j' com inteiros canônicos")
    i, j = int(a), int(b)
    if i > nx or j > nz:
        raise Invalid(OWNER, 'delta', 'amostra fora da grade', f'Use 0<=i<={nx} e 0<=j<={nz}')
    return i, j


def _samples(entries, window, nx, nz):
    """Percorre o menor conjunto: as amostras da janela ou as chaves da camada validada."""
    i0, j0, i1, j1 = window
    if (i1 - i0 + 1) * (j1 - j0 + 1) < len(entries):
        for j in range(j0, j1 + 1):
            for i in range(i0, i1 + 1):
                value = entries.get(f'{i},{j}')
                if value is not None:
                    yield i, j, value
    else:
        for name, value in entries.items():
            i, j = _cell(name, nx, nz)
            if i0 <= i <= i1 and j0 <= j <= j1:
                yield i, j, value


def _window(bounds, nx, nz):
    if bounds is None:
        return 0, 0, nx, nz
    if not isinstance(bounds, (tuple, list)) or len(bounds) != 4 or any(type(v) is not int for v in bounds):
        raise Invalid(OWNER, 'bounds', 'janela inválida', 'Use (i0, j0, i1, j1) inteiros')
    i0, j0, i1, j1 = bounds
    if not (0 <= i0 <= i1 <= nx and 0 <= j0 <= j1 <= nz):
        raise Invalid(OWNER, 'bounds', 'janela fora da grade ou invertida',
                      f'Use 0<=i0<=i1<={nx} e 0<=j0<=j1<={nz}')
    return i0, j0, i1, j1


def _layers_before(layers, before):
    if before is None:
        return layers
    for index, layer in enumerate(layers):
        if layer['id'] == before:
            return layers[:index]
    raise Invalid(OWNER, 'before', 'camada não encontrada', 'Informe o id de uma camada existente')


def _window_base(world, window, source):
    """Base float64 da janela; a fonte importada entra como recorte, sem decodificar de novo."""
    i0, j0, i1, j1 = window
    base = world['base']
    shape = (j1 - j0 + 1, i1 - i0 + 1)
    if base['kind'] == 'flat':
        return np.full(shape, float(base['height']), dtype=np.float64)
    if base['kind'] == 'import':
        grid = _decode_import(world) if source is None else source
        return np.array(grid[j0:j1 + 1, i0:i1 + 1], dtype=np.float64)
    ox, oz = (float(v) for v in world['grid']['origin'])
    spacing = float(world['grid']['spacing'])
    xs = ox + np.arange(i0, i1 + 1, dtype=np.float64) * spacing
    zs = oz + np.arange(j0, j1 + 1, dtype=np.float64) * spacing
    field = _noise(base['seed'], base['frequency'], xs, zs)
    return base['height'] + base['amplitude'] * field


def _noise(seed, frequency, xs, zs):
    """Campo de ruído v1 em [-1, 1] nas posições globais xs (colunas) e zs (linhas), em metros."""
    px = xs * frequency
    pz = zs * frequency
    cx = np.floor(px).astype(np.int64)
    cz = np.floor(pz).astype(np.int64)
    x_min, z_min = int(cx.min()), int(cz.min())
    table = _lattice(seed, x_min, int(cx.max()) + 2, z_min, int(cz.max()) + 2)
    rows = (cz - z_min)[:, None]
    cols = (cx - x_min)[None, :]
    a = table[rows, cols]
    b = table[rows, cols + 1]
    c = table[rows + 1, cols]
    d = table[rows + 1, cols + 1]
    fx = _smooth(px - cx)[None, :]
    fz = _smooth(pz - cz)[:, None]
    low = a + (b - a) * fx
    high = c + (d - c) * fx
    return low + (high - low) * fz


def _lattice(seed, x0, x1, z0, z1):
    """Valores dos cantos em [z - z0, x - x0]; x1 e z1 são exclusivos."""
    table = np.empty((z1 - z0, x1 - x0), dtype=np.float64)
    for row, j in enumerate(range(z0, z1)):
        for col, i in enumerate(range(x0, x1)):
            digest = blake2s(f'{seed}:{i}:{j}'.encode('ascii'), digest_size=4).digest()
            table[row, col] = int.from_bytes(digest, 'little') / 2147483647.5 - 1.
    return table


def _smooth(t):
    return t * t * (3. - 2. * t)
