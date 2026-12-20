import numpy as np


_NEUTRAL = 128 / 255
_NEUTRAL_LINEAR = ((_NEUTRAL + .055) / 1.055) ** 2.4


def _field(rng, size, u_cycles, v_cycles):
    # Ruído com banda suave em ciclos por ladrilho. A FFT trabalha no toro;
    # não há células quadradas nem bordas especiais no campo.
    u = np.fft.rfftfreq(size, d=1 / size)[None, :] / u_cycles
    v = np.fft.fftfreq(size, d=1 / size)[:, None] / v_cycles
    radius2 = u * u + v * v
    spectrum = np.fft.rfft2(rng.standard_normal((size, size), dtype=np.float32))
    spectrum *= radius2 * np.exp(-radius2)
    field = np.fft.irfft2(spectrum, s=(size, size), axes=(-2, -1)).astype(np.float32)
    field /= max(float(field.std()), .04)
    return field


def _smooth(lo, hi, field):
    t = np.clip((field - lo) / (hi - lo), 0, 1)
    return t * t * (3 - 2 * t)


def _unorm8(values):
    return np.rint(np.clip(values, 0, 1) * 255).astype(np.uint8)


def _pack(tone, roughness, height, patina):
    size = height.shape[0]
    base = np.empty((size, size, 4), dtype=np.uint8)
    normal = np.empty_like(base)
    # Pigmento neutro: a perturbação de refletância é multiplicativa em linear.
    linear = _NEUTRAL_LINEAR * (1 + tone - tone.mean())
    base[..., :3] = _unorm8(1.055 * linear ** (1 / 2.4) - .055)[..., None]
    base[..., 3] = _unorm8(_NEUTRAL + roughness - roughness.mean())

    # -dh/dUV central e periódico; altura em frações da largura do ladrilho.
    x = (np.roll(height, 1, axis=1) - np.roll(height, -1, axis=1)) * (.5 * size)
    y = (np.roll(height, 1, axis=0) - np.roll(height, -1, axis=0)) * (.5 * size)
    z = 1 / np.sqrt(1 + x * x + y * y)
    normal[..., 0] = _unorm8(_NEUTRAL + .5 * x * z)
    normal[..., 1] = _unorm8(_NEUTRAL + .5 * y * z)
    normal[..., 2] = _unorm8(.5 + .5 * z)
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
    return _pack(.021 * fibers - .045 * pores + .024 * scratches,
                 .058 * pores + .037 * scratches + .031 * wear,
                 .00011 * fibers - .00051 * pores - .00021 * scratches, patina)


def _plaster(size):
    rng = np.random.default_rng(2389)
    grit = np.tanh(_field(rng, size, 47, 47))
    pores = _smooth(.83, 2.26, _field(rng, size, 74, 74) - .24 * grit)
    density = .86 + .14 * np.tanh(_field(rng, size, 17, 17))
    # Agregado granular irregular, sem reforçar as manchas grandes do reboco.
    grains = grit * density
    patina = _smooth(-.15, 1.65, _field(rng, size, 4.5, 5.7))
    return _pack(.033 * grains - .047 * pores,
                 .032 * grains + .040 * pores,
                 .00040 * grains - .00057 * pores, patina)


def _textile(size):
    rng = np.random.default_rng(7057)
    warp = _smooth(-.40, 1.63, _field(rng, size, 67, 18))
    weft = _smooth(-.43, 1.57, _field(rng, size, 21, 59))
    crossing = .30 * np.tanh(_field(rng, size, 32, 29))
    # Fibras cruzadas, com variação na dominância local e sem grade fixa sobre o atlas.
    nap = (.52 + crossing) * warp + (.48 - crossing) * weft
    patina = _smooth(-.15, 1.65, _field(rng, size, 5.2, 6.1))
    return _pack(.048 * nap, .046 * nap, .00060 * nap, patina)


def grain(size: int) -> tuple[tuple[np.ndarray, np.ndarray], ...]:
    """Gera pares RGBA8: base sRGB/rugosidade e normal linear/pátina, em ordem de camada."""
    return _wood(size), _plaster(size), _textile(size)
