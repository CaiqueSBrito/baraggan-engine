"""Dentes, gengiva e língua para um rosto que só tem a pele, postos pelos pontos da boca dele."""
import numpy as np

# Da frente para trás, em milímetros num adulto: largura e altura de cada dente de cima e de baixo.
UPPER = ((8.6, 10.2), (6.8, 9.2), (7.6, 10.0), (7.0, 8.4), (6.8, 8.0), (9.6, 7.2))
LOWER = ((5.4, 8.8), (6.0, 8.8), (6.9, 9.6), (7.0, 8.2), (7.1, 7.8), (10.4, 7.2))
HALF_MOUTH = .0235                 # Metade da boca, do meio ao canto, no adulto das medidas acima.
# Faixas da textura comum, em V: dente, gengiva e língua, do lábio para dentro.
TOOTH, GUM, TONGUE = (0, .5), (.5, .75), (.75, 1)


def paint(size):
    """Cor linear e rugosidade de dente, gengiva e língua, numa camada que todos os rostos dividem."""
    v = (np.arange(size, dtype=np.float32)[:, None] + .5) / size
    noise = np.random.default_rng(3).standard_normal((size // 8, size // 8))
    noise = np.kron(noise, np.ones((8, 8)))[:size, :size]
    color, rough = np.empty((size, size, 3), dtype=np.float32), np.empty((size, size), dtype=np.float32)
    along = np.clip(v / TOOTH[1], 0, 1)     # 0 na borda do dente, 1 junto da gengiva.
    tooth = (.50, .455, .37) * (1 - along) ** .5 + np.array((.47, .385, .265)) * (1 - (1 - along) ** .5)
    gum, tongue = np.array((.23, .062, .052)), np.array((.26, .078, .066))
    row = v[:, 0]
    color[:] = np.where(row < TOOTH[1], tooth.T, np.where(row < GUM[1], gum[:, None], tongue[:, None])).T[:, None]
    color *= (1 + .035 * noise)[:, :, None]
    rough[:] = np.where(v < TOOTH[1], .28, np.where(v < GUM[1], .34, .42))
    return np.clip(color, 0, 1), rough


def grid(rows, columns):
    at = np.arange(rows * columns).reshape(rows, columns)
    a, b, c, d = at[:-1, :-1], at[:-1, 1:], at[1:, 1:], at[1:, :-1]
    return np.concatenate((np.stack((a, b, c), -1).reshape(-1, 3), np.stack((a, c, d), -1).reshape(-1, 3)))


def arch(length, half, front, depth):
    """Ponto e direção para fora a `length` metros do meio da arcada, uma meia elipse."""
    turn = np.linspace(0, np.pi / 2, 400)
    line = np.stack((half * np.sin(turn), front - depth * (1 - np.cos(turn))), axis=1)
    walked = np.concatenate(([0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))))
    x, z = np.interp(np.abs(length), walked, line[:, 0]), np.interp(np.abs(length), walked, line[:, 1])
    out = np.stack((x / half ** 2, (z - front + depth) / depth ** 2), axis=-1)
    out /= np.linalg.norm(out, axis=-1, keepdims=True)
    side = np.sign(length)
    return x * side, z, out[..., 0] * side, out[..., 1]


def build(lip, corner):
    """Malhas (posição, uv, faces, oclusão, do queixo) para o meio do lábio inferior e o canto da boca."""
    scale = corner[0] / HALF_MOUTH
    middle, seam = 0., lip[1] + .0005 * scale
    half, front, depth = .0265 * scale, lip[2] - .0098 * scale, .041 * scale
    parts = []

    def add(position, uv, faces, shade, jaw):
        parts.append((position.reshape(-1, 3), uv.reshape(-1, 2), faces, shade.reshape(-1), jaw))

    def row(sizes, down):
        inset = 0 if not down else .0024 * scale   # Os de baixo ficam atrás dos de cima.
        edge = seam - .0012 * scale if not down else seam - .0002 * scale
        for side in (1, -1):
            start = .00012 * scale
            for width, height in sizes:
                width, height = width * .00098 * scale, height * .001 * scale
                u, v = np.meshgrid(np.linspace(-1, 1, 7), (-.375, -.12, 0, .07, .20, .45, .72, 1))
                over, v = np.maximum(-v, 0) / .375, np.maximum(v, 0)   # Além da borda, a face de cima do dente.
                # Mais estreito junto da gengiva, cantos e borda arredondados, cara abaulada.
                along = start + width * (.5 + .5 * u * (1 - .16 * v) * (1 - .05 * (1 - v) ** 6))
                x, z, ox, oz = arch(along * side, half - inset, front - inset, depth)
                bulge = .0011 * scale * (1 - np.abs(u) ** 3.5) * (1 - .55 * v ** 2) - .0016 * scale * np.maximum(0, 1 - v * 5) ** 2
                bulge -= .0011 * scale * (np.abs(u) > .99) + (.0034 * scale + .07 * start) * over
                y = edge + (v * height + .0009 * scale * np.abs(u) ** 5 * (1 - v) ** 4) * (-1 if down else 1)
                position = np.stack((middle + x + ox * bulge, y, z + oz * bulge), axis=-1)
                shade = np.clip(.62 - 10 * (front - z) / scale, .10, .62) * (1 - .35 * v) * (1 - .4 * over)
                faces = grid(8, 7)
                add(position, np.stack((.5 + .4 * u, .02 + .46 * v), axis=-1), faces if (side > 0) != down else faces[:, ::-1],
                    shade, down)
                start += width
        # Gengiva: uma faixa atrás e acima dos dentes.
        reach = start * .98
        u, v = np.meshgrid(np.linspace(-reach, reach, 41), np.linspace(0, 1, 5))
        x, z, ox, oz = arch(u, half - inset, front - inset, depth)
        bulge = .0004 * scale + .0014 * scale * np.sin(np.pi * v)
        y = edge + (.0076 + .0070 * v) * scale * (-1 if down else 1)
        faces = grid(5, 41)
        add(np.stack((middle + x + ox * bulge, y, z + oz * bulge), axis=-1), np.stack((.5 + u, .53 + .19 * v), axis=-1),
            faces if not down else faces[:, ::-1], np.clip(.42 - 10 * (front - z) / scale, .06, .42), down)

    row(UPPER, False)
    row(LOWER, True)
    # Língua: uma lâmina grossa deitada atrás dos dentes de baixo.
    u, v = np.meshgrid(np.linspace(-1, 1, 17), np.linspace(0, 1, 13))
    wide = .0175 * scale * np.sqrt(np.clip(1 - (1 - v) ** 4 * .92, 0, 1))
    z = front - .0062 * scale - .040 * scale * v + -.004 * scale * u ** 2 * (1 - v)
    y = seam - .0030 * scale + .0050 * scale * np.sin(np.pi * np.clip(v * .8, 0, 1)) - .0045 * scale * u ** 4 \
        - .0052 * scale * (1 - v) ** 6 + .0012 * scale * np.minimum(np.abs(u) * 4, 1)
    add(np.stack((middle + wide * u, y, z), axis=-1), np.stack((.5 + .4 * u, .77 + .2 * v), axis=-1), grid(13, 17),
        np.clip(.40 - .5 * v, .05, .40), True)
    # Fundo da boca: sem ele, os lábios abertos deixam ver através da cabeça.
    u, v = np.meshgrid(np.linspace(-np.pi / 2, np.pi / 2, 13), np.linspace(-1, 1, 5))
    x, z = .028 * scale * np.sin(u) * (1 - .35 * np.maximum(-v, 0)), front - (.018 + .036 * np.cos(u)) * scale
    y = seam + np.where(v < 0, .032, .020) * v * scale
    add(np.stack((middle + x, y, z), axis=-1), np.stack((.5 + .3 * np.sin(u), .90 + .05 * v), axis=-1), grid(5, 13),
        np.full_like(x, .04), False)
    return parts


def jaw(position, lip, drop):
    """Quanto cada ponto preso ao queixo se move quando ele abre, pelo que o lábio inferior percorre."""
    hinge = lip[2] - .105
    angle = -drop[1] / (lip[2] - hinge)
    high = lip[1] - drop[2] / angle
    return angle * np.stack((np.zeros(len(position)), hinge - position[:, 2], position[:, 1] - high), axis=1)


def open_lips(position, faces, dropped, lip, reach):
    """Tira a tira de pele que emenda os lábios, a até `reach` metros de `lip`.
    Devolve as faces que ficam e as arestas da borda aberta."""
    moved = position + dropped
    corner = moved[faces]
    longest = np.max([np.linalg.norm(corner[:, a] - corner[:, b], axis=1) for a, b in ((0, 1), (1, 2), (2, 0))], axis=0)
    corner = position[faces]
    before = np.max([np.linalg.norm(corner[:, a] - corner[:, b], axis=1) for a, b in ((0, 1), (1, 2), (2, 0))], axis=0)
    # Uma face da tira liga o lábio que desce ao que fica: estica muito mais que o resto da pele.
    strip = longest - before > .16 * np.linalg.norm(dropped, axis=1).max()
    strip &= np.linalg.norm(corner.mean(axis=1) - lip, axis=1) < reach   # O queixo estica também o pescoço.
    _, first, welded = np.unique(np.rint(position * 1e6).astype(np.int64), axis=0, return_index=True, return_inverse=True)
    welded = welded.reshape(-1)

    def edges(kept):
        return welded[kept][:, ((0, 1), (1, 2), (2, 0))].reshape(-1, 2)

    outside, torn = edges(faces[~strip]), edges(faces[strip])
    known = {tuple(e) for e in np.sort(torn, axis=1).tolist()}
    rim = np.array([e for e in outside.tolist() if tuple(sorted(e)) in known], dtype=np.intp).reshape(-1, 2)
    return faces[~strip], first[rim]


def flaps(position, rim, upper, scale):
    """Dentro dos lábios: duas voltas de pele para trás da borda; na primeira elas se cruzam e fecham a boca."""
    turn = np.where(upper, 1., -1.)[:, None, None] * np.array((0, 1., 0))
    first = position[rim] + (-.0005 * turn - np.array((0, 0, .0026))) * scale
    second = position[rim] + (.0022 * turn - np.array((0, 0, .0080))) * scale
    return first, second
