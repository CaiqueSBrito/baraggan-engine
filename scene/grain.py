import json
from pathlib import Path

import numpy as np

import scans


_NEUTRAL = 128 / 255
_NEUTRAL_LINEAR = ((_NEUTRAL + .055) / 1.055) ** 2.4
_LUMA = np.array([.2126, .7152, .0722], dtype=np.float32)
_TRAMA = json.loads(Path(__file__).with_name('scene.json').read_text())['scans']['trama']
# Só o padrão da trama importa: cor e rugosidade de base são removidas pela média abaixo.
_TRAMA_MATERIAL = {'scan': _TRAMA, 'color': [128, 128, 128], 'roughness': .5}
# Amplitude relativa do tom da trama: ela é microdetalhe, não a cor da parede.
TEXTILE_TONE = .25


def _field(rng, size, u_cycles, v_cycles):
    # Ruído com banda suave em ciclos por ladrilho. A FFT trabalha no toro;
    # não há células quadradas nem bordas especiais no campo.
    u = np.fft.rfftfreq(size, d=1 / size)[None, :] / u_cycles
    v = np.fft.fftfreq(size, d=1 / size)[:, None] / v_cycles
    radius2 = u * u + v * v
    spectrum = np.fft.rfft2(rng.standard_normal((size, size), dtype=np.float32))
    spectrum *= radius2 * np.exp(-radius2)
    field = np.fft.irfft2(spectrum, s=(size, size), axes=(-2, -1)).astype(np.float32)
    field /= field.std()
    return field


def _smooth(lo, hi, field):
    t = np.clip((field - lo) / (hi - lo), 0, 1)
    return t * t * (3 - 2 * t)


def _unit(field):
    return (field - field.min()) / (field.max() - field.min())


def _unorm8(values):
    return np.rint(np.clip(values, 0, 1) * 255).astype(np.uint8)


def _srgb_encode(linear):
    return np.where(linear <= .0031308, 12.92 * linear, 1.055 * linear ** (1 / 2.4) - .055)


def _encode(height):
    # -dh/dUV central e periódico; altura em frações da largura do ladrilho.
    size = height.shape[0]
    x = (np.roll(height, 1, axis=1) - np.roll(height, -1, axis=1)) * (.5 * size)
    y = (np.roll(height, 1, axis=0) - np.roll(height, -1, axis=0)) * (.5 * size)
    z = 1 / np.sqrt(1 + x * x + y * y)
    return np.stack([_NEUTRAL + .5 * x * z, _NEUTRAL + .5 * y * z, .5 + .5 * z], axis=-1)


def _pack(tone, roughness, normal_rgb, patina, linear_gb=None):
    # normal_rgb: normal já codificada em [0, 1]. linear_gb: campos lineares (G, B)
    # guardados como sRGB, para o sampler devolver os valores lineares.
    size = normal_rgb.shape[0]
    base = np.empty((size, size, 4), dtype=np.uint8)
    # Pigmento neutro: a perturbação de refletância é multiplicativa em linear.
    linear = _NEUTRAL_LINEAR * (1 + tone - tone.mean())
    base[..., :3] = _unorm8(1.055 * linear ** (1 / 2.4) - .055)[..., None]
    base[..., 3] = _unorm8(_NEUTRAL + roughness - roughness.mean())
    if linear_gb is not None:
        base[..., 1:3] = _unorm8(_srgb_encode(linear_gb))

    normal = np.empty((size, size, 4), dtype=np.uint8)
    normal[..., :3] = _unorm8(normal_rgb)
    # A pátina usa a mesma cadeia de mipmaps, sem ocupar o A do atlas original.
    normal[..., 3] = _unorm8(patina)
    return base, normal


def _wood(size):
    rng = np.random.default_rng(8441)
    fibers = np.tanh(_field(rng, size, 14, 109))
    pores = _smooth(.38, 1.95, _field(rng, size, 31, 82) + .22 * fibers)
    wear = _smooth(.08, 1.45, _field(rng, size, 9, 17))
    scratches = wear * _smooth(.72, 2.15, _field(rng, size, 8, 132))
    patina = _smooth(-.15, 1.65, _field(rng, size, 4.1, 6.8))
    # Poros no veio; riscos esparsos e verniz mais liso nas áreas sem atrito.
    height = .00011 * fibers - .00051 * pores - .00021 * scratches
    return _pack(.021 * fibers - .045 * pores + .024 * scratches,
                 .058 * pores + .037 * scratches + .031 * wear,
                 _encode(height), patina)


def _voronoi(jitter, x, y):
    # F1 e F2 em unidades de célula, com os índices das duas sementes mais próximas.
    # A grade de sementes é periódica, então a vizinhança usa índices com módulo.
    count = jitter.shape[0]
    cx0, cy0 = np.floor(x), np.floor(y)
    f1 = np.full(x.shape, np.inf, dtype=np.float32)
    f2 = np.full(x.shape, np.inf, dtype=np.float32)
    n1 = np.zeros(x.shape, dtype=np.int64)
    n2 = np.zeros(x.shape, dtype=np.int64)
    for oy in (-1, 0, 1):
        for ox in (-1, 0, 1):
            cx, cy = cx0 + ox, cy0 + oy
            ix = cx.astype(np.int64) % count
            iy = cy.astype(np.int64) % count
            d = np.hypot(x - (cx + jitter[iy, ix, 0]), y - (cy + jitter[iy, ix, 1]))
            index = iy * count + ix
            near = d < f1
            second = d < f2
            n2 = np.where(near, n1, np.where(second, index, n2))
            f2 = np.where(near, f1, np.where(second, d, f2))
            n1 = np.where(near, index, n1)
            f1 = np.minimum(f1, d)
    return f1, f2, n1, n2


def _grid(size, count):
    coord = (np.arange(size, dtype=np.float32) + .5) * (count / size)
    return np.broadcast_to(coord[None, :], (size, size)), np.broadcast_to(coord[:, None], (size, size))


def _fail(size):
    # Falhas da tinta: Voronoi 36×36 com transição de ~3 px. O rank para uniforme
    # faz a fração de área acima de cada limiar ser exata.
    rng = np.random.default_rng(1741)
    jitter = rng.random((36, 36, 2), dtype=np.float32)
    values = rng.random(36 * 36, dtype=np.float32)
    x, y = _grid(size, 36)
    f1, f2, n1, n2 = _voronoi(jitter, x, y)
    gap = (f2 - f1) * (size / 36)
    v1, v2 = values[n1], values[n2]
    middle = .5 * (v1 + v2)
    value = (middle + (v1 - middle) * _smooth(0, 3, gap)).ravel()
    mancha = _unit(_field(rng, size, 3, 3)).ravel()
    fine = _unit(_field(rng, size, 40, 40)).ravel()
    field = .50 * mancha + .36 * value + .14 * fine
    order = np.argsort(field, kind='stable')
    uniform = np.empty(field.size, dtype=np.float32)
    uniform[order] = np.linspace(0, 1, field.size, dtype=np.float32)
    return uniform.reshape(size, size)


def _crack(size):
    # Trincas: borda de Voronoi 11×11 deformada por ruído, em linha de 1–2 px,
    # sumindo onde a mancha larga é baixa.
    rng = np.random.default_rng(1907)
    jitter = rng.random((11, 11, 2), dtype=np.float32)
    x, y = _grid(size, 11)
    # Deslocamento de cerca de 4 px (0,004 uv) para a linha não sair reta.
    x = x + .044 * _field(rng, size, 20, 20)
    y = y + .044 * _field(rng, size, 20, 20)
    f1, f2, _, _ = _voronoi(jitter, x, y)
    gap = (f2 - f1) * (size / 11)
    line = 1 - _smooth(.8, 2., gap)
    mask = _smooth(.30, .55, _unit(_field(rng, size, 2.6, 2.6)))
    return line * mask


def _plaster(size):
    rng = np.random.default_rng(2389)
    grit = np.tanh(_field(rng, size, 47, 47))
    pores = _smooth(.83, 2.26, _field(rng, size, 74, 74) - .24 * grit)
    density = .86 + .14 * np.tanh(_field(rng, size, 17, 17))
    # Agregado granular irregular, sem reforçar as manchas grandes do reboco.
    grains = grit * density
    patina = _smooth(-.15, 1.65, _field(rng, size, 4.5, 5.7))
    height = .00040 * grains - .00057 * pores
    linear_gb = np.stack([_fail(size), _crack(size)], axis=-1)
    return _pack(.033 * grains - .047 * pores,
                 .032 * grains + .040 * pores,
                 _encode(height), patina, linear_gb)


def _textile(size):
    rng = np.random.default_rng(7057)
    patina = _smooth(-.15, 1.65, _field(rng, size, 5.2, 6.1))
    rgb, rough, normal = scans.surface(_TRAMA_MATERIAL, size)
    lum = rgb @ _LUMA
    tone = TEXTILE_TONE * (lum / lum.mean() - 1)
    return _pack(tone, rough, .5 + .5 * normal, patina)


def grain(size: int) -> tuple[tuple[np.ndarray, np.ndarray], ...]:
    """Gera pares RGBA8: base sRGB/rugosidade e normal linear/pátina, em ordem de camada."""
    return _wood(size), _plaster(size), _textile(size)
