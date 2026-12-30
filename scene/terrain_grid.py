"""Grade de terreno em metros: validação, custo, regiões afetadas e amostragem sem fenda."""

from math import acos, degrees, floor, isfinite, sqrt, ulp
from numbers import Real
from struct import pack, unpack
from typing import NamedTuple

from structure import Invalid

FIELDS = ('origin', 'size', 'spacing', 'region')
UINT32_MAX = 2**32 - 1


class Surface(NamedTuple):
    height: float
    normal: tuple
    slope: float
    material: str


def _real(value, field):
    # Bool é subclasse de int; aceitá-lo mascararia erro de escrita na ordem.
    if isinstance(value, bool) or not isinstance(value, Real):
        raise Invalid('terrain', field, 'valor não é número finito', 'Use número em metros')
    # Inteiro com mais de 1024 bits não cabe em double; recusar antes de converter.
    if isinstance(value, int) and value.bit_length() > 1024:
        raise Invalid('terrain', field, 'valor não é número finito', 'Use número em metros')
    try:
        number = float(value)
    except OverflowError:
        raise Invalid('terrain', field, 'valor não é número finito', 'Use número em metros')
    if not isfinite(number):
        raise Invalid('terrain', field, 'valor não é número finito', 'Use número em metros')
    return number


def _count(value, field):
    if isinstance(value, bool) or not isinstance(value, int) or value <= 0:
        raise Invalid('terrain', field, 'valor não é inteiro positivo', 'Use inteiro maior que zero')
    return value


def _f32(value):
    """Arredonda para float32; fora da faixa levanta OverflowError."""
    return unpack('f', pack('f', value))[0]


def _check_axis_f32(origin, spacing, count, field):
    end = origin + count * spacing
    # Confere o extremo de maior módulo: os dois vértices adjacentes precisam continuar distintos em float32.
    if abs(end) >= abs(origin):
        pair = (origin + (count - 1) * spacing, end)
    else:
        pair = (origin, origin + spacing)
    try:
        first, second = _f32(pair[0]), _f32(pair[1])
        _f32(origin)
        _f32(end)
    except OverflowError:
        raise Invalid('terrain', field, 'limite da grade não cabe em float32', 'Reduza origem ou tamanho')
    if first == second:
        raise Invalid('terrain', field, 'vértices adjacentes coincidem em float32', 'Aumente espaçamento ou reduza origem')


def validate_grid(grid):
    """Confere o dict da grade e devolve (nx, nz) em células."""
    if not isinstance(grid, dict) or set(grid) != set(FIELDS):
        raise Invalid('terrain', 'grid', 'campos da grade não conferem', 'Use exatamente ' + ', '.join(FIELDS))
    origin = grid['origin']
    size = grid['size']
    if not isinstance(origin, list) or len(origin) != 2:
        raise Invalid('terrain', 'origin', 'origem inválida', 'Use [x, z] em metros')
    if not isinstance(size, list) or len(size) != 2:
        raise Invalid('terrain', 'size', 'tamanho inválido', 'Use [largura, profundidade] em metros')
    ox, oz = (_real(v, 'origin') for v in origin)
    width, depth = (_real(v, 'size') for v in size)
    spacing = _real(grid['spacing'], 'spacing')
    region = _count(grid['region'], 'region')
    if width <= 0 or depth <= 0:
        raise Invalid('terrain', 'size', 'dimensão não positiva', 'Use largura e profundidade maiores que zero')
    if spacing <= 0:
        raise Invalid('terrain', 'spacing', 'espaçamento não positivo', 'Use espaçamento maior que zero')
    if not isfinite(ox + width) or not isfinite(oz + depth):
        raise Invalid('terrain', 'origin', 'extremo da grade não representável', 'Reduza origem ou tamanho')
    cells_x = width / spacing
    cells_z = depth / spacing
    if not isfinite(cells_x) or not isfinite(cells_z):
        raise Invalid('terrain', 'spacing', 'razão entre dimensão e espaçamento não representável', 'Use espaçamento maior ou dimensão menor')
    if abs(cells_x - round(cells_x)) > 1e-7 or abs(cells_z - round(cells_z)) > 1e-7:
        raise Invalid('terrain', 'size', 'dimensão não é múltipla do espaçamento', 'Ajuste tamanho para múltiplo de spacing')
    nx = round(cells_x)
    nz = round(cells_z)
    if not 1 <= nx <= UINT32_MAX or not 1 <= nz <= UINT32_MAX:
        raise Invalid('terrain', 'size', 'células fora de 1 até uint32', 'Ajuste tamanho ou espaçamento')
    regions_x = -(-nx // region)
    regions_z = -(-nz // region)
    if regions_x * regions_z > UINT32_MAX:
        raise Invalid('terrain', 'region', 'número de regiões fora de uint32', 'Aumente region')
    if (min(region, nx) + 1) * (min(region, nz) + 1) > UINT32_MAX:
        raise Invalid('terrain', 'region', 'vértices por região fora de uint32', 'Diminua region')
    if 6 * min(region, nx) * min(region, nz) > UINT32_MAX:
        raise Invalid('terrain', 'region', 'índices por região fora de uint32', 'Diminua region')
    _check_axis_f32(ox, spacing, nx, 'origin')
    _check_axis_f32(oz, spacing, nz, 'origin')
    return nx, nz


def estimate(grid):
    """Estima amostras, regiões, RAM e disco sem alocar a grade."""
    nx, nz = validate_grid(grid)
    region = grid['region']
    rx = -(-nx // region)
    rz = -(-nz // region)
    samples = (nx + 1) * (nz + 1)
    vertices = (nx + rx) * (nz + rz)
    disk = 4 * samples + 60 * vertices + 24 * nx * nz
    return {
        'samples': samples,
        'regions': rx * rz,
        'ram_bytes': disk + 8 * samples,
        'disk_bytes': disk,
    }


def region_key(grid, rx, rz):
    """Chave (x, z) da família de terreno: a região contada no mundo, não na origem; expandir não renumera.

    É a mesma âncora das linhas de materiais por região no motor."""
    stride = grid['region']*float(grid['spacing'])
    return tuple(r + floor(float(o)/stride + 1e-6) for r, o in zip((rx, rz), grid['origin']))


def _bound(value, field):
    if isinstance(value, bool) or not isinstance(value, int):
        raise Invalid('terrain', field, 'índice não é inteiro', 'Use índice inteiro de amostra')
    return value


def _span(low, high, region, count):
    # A região k cobre as amostras fechadas [k*region, k*region + region], por isso as bordas se repetem.
    start = max(0, low // region - 1)
    end = min(count - 1, high // region)
    return [k for k in range(start, end + 1) if k * region <= high and k * region + region >= low]


def affected(grid, bounds, halo=1):
    """Lista ordenada de (rx, rz) cujas amostras tocam o retângulo expandido por halo."""
    nx, nz = validate_grid(grid)
    region = grid['region']
    i0, j0, i1, j1 = (_bound(v, 'bounds') for v in bounds)
    halo = _bound(halo, 'halo')
    if halo < 0:
        raise Invalid('terrain', 'halo', 'halo negativo', 'Use zero ou mais amostras')
    if i0 > i1 or j0 > j1:
        raise Invalid('terrain', 'bounds', 'retângulo invertido', 'Use i0 <= i1 e j0 <= j1')
    lo_i, hi_i = max(0, i0 - halo), min(nx, i1 + halo)
    lo_j, hi_j = max(0, j0 - halo), min(nz, j1 + halo)
    if lo_i > hi_i or lo_j > hi_j:
        return []
    count_x = -(-nx // region)
    count_z = -(-nz // region)
    xs = _span(lo_i, hi_i, region, count_x)
    zs = _span(lo_j, hi_j, region, count_z)
    return [(rx, rz) for rx in xs for rz in zs]


def _cell_coord(value, origin, spacing, count):
    """Índice fracionário em células, limitado a [0, count]; None fora dos extremos double e float32 da malha."""
    end = origin + count * spacing
    low = min(origin, _f32(origin))
    high = max(end, _f32(end))
    # Tolerância de até 4 ulps no limite absorve o arredondamento do tamanho decimal.
    if value < low - 4 * ulp(low) or value > high + 4 * ulp(high):
        return None
    return min(max((value - origin) / spacing, 0.0), float(count))


def locate(grid, x, z):
    """Célula (ci, cj) e posição (u, v) nela do ponto (x, z) metros; fora da grade ou não finito devolve None.

    O domínio é o da grade inteira: quem compõe só a célula usa este resultado, sem reconferir o ponto
    contra os extremos arredondados de uma grade local."""
    nx, nz = validate_grid(grid)
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    if not (isfinite(x) and isfinite(z)):
        return None
    fi = _cell_coord(x, ox, spacing, nx)
    fj = _cell_coord(z, oz, spacing, nz)
    if fi is None or fj is None:
        return None
    # O extremo máximo usa a última célula, com u ou v igual a 1.
    ci = min(int(fi), nx - 1)
    cj = min(int(fj), nz - 1)
    return ci, cj, fi - ci, fj - cj


def sample(grid, heights, x, z, material):
    """Superfície em (x, z) metros; fora da grade ou consulta não finita devolve None."""
    found = locate(grid, x, z)
    if found is None:
        return None
    ci, cj, u, v = found
    return interpolate(heights[cj:cj + 2, ci:ci + 2], u, v, float(grid['spacing']), material)


def interpolate(cell, u, v, spacing, material):
    """Superfície em (u, v) de uma célula; `cell` são as alturas 2x2 [j, i] dos quatro cantos."""
    a = float(cell[0, 0])
    b = float(cell[0, 1])
    c = float(cell[1, 0])
    d = float(cell[1, 1])
    if u + v <= 1:
        h = a + u * (b - a) + v * (c - a)
        gx = (b - a) / spacing
        gz = (c - a) / spacing
    else:
        h = d + (1 - u) * (c - d) + (1 - v) * (b - d)
        gx = (d - c) / spacing
        gz = (d - b) / spacing
    length = sqrt(gx * gx + gz * gz + 1.0)
    normal = (-gx / length, 1.0 / length, -gz / length)
    ny = min(1.0, max(-1.0, normal[1]))
    return Surface(h, normal, degrees(acos(ny)), material)
