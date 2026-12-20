"""Acabamento offline dos atlas glTF do sofá e da poltrona, sem novas camadas."""

import math
from dataclasses import dataclass
from pathlib import Path

import numpy as np


@dataclass(frozen=True)
class _Fabric:
    weave: str
    warp_share: float
    nap: float
    contrast: float
    # Centro U/V, raios U/V e intensidade da área de contato.
    contacts: tuple[tuple[float, float, float, float, float], ...] = ()
    # Centro U/V, meia-extensão normalizada, largura em texels e direção em radianos.
    folds: tuple[tuple[float, float, float, float, float], ...] = ()
    soften_mottling: bool = False


_FABRICS = {
    'sofa': {
        # A face superior dos assentos e braços avança para V alto. A projeção
        # também serve a outras faces; não se deve pintar uma faixa em toda a largura.
        (0, 0, 4): _Fabric('plain', .56, .62, .26,
                          ((.44, .50, .22, .14, .32), (.69, .60, .11, .10, .23)),
                          ((.27, .73, .070, 3.1, 1.17), (.77, .71, .061, 2.6, 2.16)), True),
        (4, 0, 4): _Fabric('plain', .48, .68, .29,
                          ((.45, .81, .28, .10, .87), (.70, .53, .15, .14, .46),
                           (.18, .69, .11, .10, .36)),
                          ((.17, .80, .083, 3.8, .96), (.81, .76, .073, 2.4, 2.44),
                           (.87, .37, .065, 2.9, -.28)), True),
        (0, 4, 4): _Fabric('plain', .65, .55, .27,
                          ((.53, .84, .22, .12, .91), (.26, .77, .10, .11, .41)),
                          ((.67, .81, .075, 3.5, .62), (.38, .93, .068, 2.8, 1.80)), True),
        # A manta tem sarja mais alta no ponto em que o pano cai do braço.
        (4, 4, 2): _Fabric('twill', .61, .91, .22, ((.28, .40, .15, .09, .49),),
                          ((.25, .34, .14, 2.4, -.24), (.30, .64, .12, 1.9, .20))),
        (6, 4, 2): _Fabric('plain', .42, .39, .23, ((.48, .60, .24, .16, .27),),
                          ((.26, .81, .082, 2.0, 1.24), (.80, .37, .082, 1.8, -.32))),
        (6, 7, 1): _Fabric('fringe', .94, .83, .20),
        (7, 7, 1): _Fabric('plain', .71, .22, .17),
    },
    'armchair': {
        # Assento, apoios e capitonê dividem a sarja. As pregas abaixo não
        # redesenham os botões nem o xadrez pintado no atlas de origem.
        (0, 0, 4): _Fabric('twill', .66, .58, .24,
                          ((.54, .85, .24, .11, .69), (.36, .49, .19, .13, .28)),
                          ((.22, .83, .074, 3.0, 1.02), (.76, .76, .067, 2.4, 2.28))),
        (4, 0, 4): _Fabric('plain', .29, .17, .16, ((.52, .52, .22, .16, .24),),
                          ((.75, .78, .075, 2.6, 2.12),)),
        (4, 6, 2): _Fabric('plain', .47, .36, .19),
    },
}


def _smoothstep(lo, hi, x):
    t = np.clip((x - lo) / (hi - lo), 0, 1)
    return t * t * (3 - 2 * t)


def _expand(grid, n):
    # Interpolação suave de amostras nos centros, sem envolver a célula vizinha.
    def samples(count):
        p = np.clip((np.arange(n, dtype=np.float32) + .5) * (count / n) - .5, 0, count - 1)
        i = p.astype(np.intp)
        return i, np.minimum(i + 1, count - 1), _smoothstep(0, 1, p - i.astype(np.float32))

    x0, x1, fx = samples(grid.shape[1])
    y0, y1, fy = samples(grid.shape[0])
    rows = grid[:, x0] * (1 - fx) + grid[:, x1] * fx
    return rows[y0] * (1 - fy[:, None]) + rows[y1] * fy[:, None]


def _weave(fabric, warp, weft, u, v, rng):
    n = u.size

    def variation(rows, cols):
        grid = 2 * rng.random((rows, cols), dtype=np.float32) - 1
        return _expand(grid, n)

    # Variar a posição dos fios ao longo e entre mechas sem perder o entrelace.
    along_v = variation(12, warp)
    along_u = variation(weft, 13)
    tension = variation(9, 11)
    pu = np.float32(math.tau) * (warp * u + .38 * along_v + .18 * tension)
    pv = np.float32(math.tau) * (weft * v + .35 * along_u - .15 * tension)
    warp_ridge = (.5 + .5 * np.cos(pu)) ** 2
    weft_ridge = (.5 + .5 * np.cos(pv)) ** 2
    if fabric.weave == 'twill':
        crossing = 2 * _smoothstep(-.67, .67, np.cos(.25 * (pu - pv))) - 1
    elif fabric.weave == 'fringe':
        crossing = .46 * along_v
    else:
        crossing = np.cos(.5 * pu) * np.cos(.5 * pv)
    share = fabric.warp_share
    threads = (share * warp_ridge * (.75 + .34 * crossing)
               + (1 - share) * weft_ridge * (.75 - .34 * crossing))
    fuzz = fabric.nap * (.47 * variation(n // 9, n // 3) + .27 * variation(n // 3, n // 8))
    return (threads - .28125) * (1 + .27 * tension) + .34 * fuzz, fuzz, tension


def _use(fabric, u, v, tension):
    wear = np.zeros_like(tension)
    for x, y, rx, ry, strength in fabric.contacts:
        r2 = ((u - x) / rx) ** 2 + ((v - y) / ry) ** 2
        np.maximum(wear, strength * (1 - _smoothstep(.08, 1.50, r2)), out=wear)
    wear *= .83 + .17 * tension

    crease = np.zeros_like(tension)
    for x, y, span, width, angle in fabric.folds:
        dx, dy = u - x, v - y
        c, s = math.cos(angle), math.sin(angle)
        a = (c * dx + s * dy) / span
        b = (-s * dx + c * dy) * (u.size / width) - .68 * a * a
        # Sulco estreito ao lado de uma pequena crista; ambas se perdem no pano.
        profile = .42 * np.exp(-((b - 1.26) * .72) ** 2) - np.exp(-(b * b))
        crease += profile * (1 - _smoothstep(.09, 1.0, a * a)) * (.86 + .14 * tension)
    return wear, crease


def _srgb(x):
    return np.where(x <= .0031308, 12.92 * x, 1.055 * x ** (1 / 2.4) - .055)


def _bytes(x):
    return np.rint(np.clip(x, 0, 1) * 255).astype(np.uint8)


def _apply(base, normal, fabric, warp, weft, relief, seed):
    n = base.shape[0]
    t = np.arange(n, dtype=np.float32) + .5
    u, v = (t / n)[None, :], (t / n)[:, None]
    # A guarda preserva o atlas e a mistura original de borda nos primeiros mips.
    edge = _smoothstep(3, 12, np.minimum(t, n - t))
    guard = edge[:, None] * edge[None, :]
    fiber, fuzz, tension = _weave(fabric, warp, weft, u, v, np.random.default_rng(seed))
    wear, crease = _use(fabric, u, v, tension)
    pile = fiber * (1 - .62 * wear)
    gain = fabric.contrast * pile + .082 * crease + .073 * wear

    rgb = base[..., :3].astype(np.float32) / 255
    linear = np.where(rgb <= .04045, rgb / 12.92, ((rgb + .055) / 1.055) ** 2.4)
    if fabric.soften_mottling:
        # Reduz só o contraste mais largo nos três panos lisos do sofá; não
        # desfoca o albedo nem mexe no debrum pintado junto à periferia.
        lum = .2126 * linear[..., 0] + .7152 * linear[..., 1] + .0722 * linear[..., 2]
        blocks = np.log(np.maximum(lum, .012)).reshape(8, n // 8, 8, n // 8).mean(axis=(1, 3))
        center = _smoothstep(.08, .22, np.minimum(u, 1 - u)) * _smoothstep(.08, .22, np.minimum(v, 1 - v))
        gain -= .16 * center * np.clip(_expand(blocks, n) - np.median(blocks), -.48, .48)
    linear *= 1 + (guard * gain)[..., None]
    if fabric.weave == 'twill':
        # Fibras dobradas dispersam um pouco a cor em zonas de contato, sem
        # sobrepor um novo desenho à sarja ou às faixas da manta.
        scatter = (.065 * guard * wear)[..., None]
        linear += scatter * (np.array((.36, .20, .115), dtype=np.float32) - linear)
    active = guard > 0
    base[..., :3][active] = _bytes(_srgb(linear[active]))
    roughness = base[..., 3]
    rough_delta = guard * (-.071 * pile + .045 * fuzz - .058 * wear + .029 * crease)
    roughness[active] = _bytes(roughness[active].astype(np.float32) / 255 + rough_delta[active])

    # O relevo é medido em texels: soma-se sua derivada à normal glTF já
    # decodificada. Metalness (o quarto canal) não participa da composição.
    height = guard * (3.2 * relief * pile + .41 * crease)
    dv, du = np.gradient(height)
    patch = normal[..., :3]
    vectors = patch[active].astype(np.float32) * (2 / 255) - 1
    vectors[:, 0] -= vectors[:, 2] * du[active]
    vectors[:, 1] -= vectors[:, 2] * dv[active]
    vectors /= np.linalg.norm(vectors, axis=-1, keepdims=True)
    patch[active] = _bytes(vectors * .5 + .5)


def finish(name, base, normal, regions):
    """Compõe RGB sRGB, rugosidade linear e normal linear nos atlas in-place."""
    stem = Path(name).stem
    fabrics = _FABRICS[stem]
    cell = base.shape[0] // 8
    # Nos GLBs atuais as UVs não cruzam as células. Nogueira, carvalho, couro
    # e ferragens usam outras células, inclusive as decorativas da poltrona.
    for x, y, size, warp, weft, relief in regions:
        region = np.s_[y * cell:(y + size) * cell, x * cell:(x + size) * cell]
        seed = (103 if stem == 'sofa' else 557) + x + 8 * y
        _apply(base[region], normal[region], fabrics[x, y, size], warp, weft, relief, seed)
