"""Relevo do rosto: rugas que cada expressão aprofunda e a trama fina da pele, desenhadas sobre a malha."""
import numpy as np

# Traços em meias distâncias entre os olhos, a partir do meio deles; o lado esquerdo espelha o direito.
# Zona, largura, profundidade e pontos do traço.
FOREHEAD, FROWN, SQUINT, SMILE = range(4)
FOLDS = (
    (FOREHEAD, .085, .80, ((0, 1.36), (.5, 1.42), (1.0, 1.50), (1.45, 1.42))),
    (FOREHEAD, .080, 1.0, ((0, 1.80), (.5, 1.86), (1.05, 1.92), (1.55, 1.78))),
    (FOREHEAD, .080, .70, ((.12, 2.24), (.6, 2.30), (1.1, 2.30), (1.45, 2.20))),
    (FROWN, .085, 1.0, ((.24, .52), (.27, .82), (.36, 1.16))),
    (FROWN, .075, .65, ((0, .30), (.22, .24), (.34, .12))),
    (SQUINT, .055, .85, ((1.66, .16), (1.92, .34), (2.12, .56))),
    (SQUINT, .055, 1.0, ((1.70, -.04), (1.98, -.02), (2.24, .06))),
    (SQUINT, .055, .80, ((1.66, -.22), (1.90, -.38), (2.10, -.58))),
    (SQUINT, .060, .55, ((.50, -.52), (.85, -.68), (1.25, -.62), (1.52, -.42))),
    (SMILE, .110, 1.0, ((.74, -1.28), (.98, -1.66), (1.16, -2.08), (1.22, -2.48))),
    (SMILE, .070, .55, ((1.02, -2.14), (1.10, -2.36), (1.06, -2.62))),
)
REACH = .30            # Até onde uma zona vale em volta do traço.
FLAT = .5              # Altura da pele lisa na textura.


def distance(points, line):
    """Distância de cada ponto ao traço, arredondado nos cantos."""
    line = np.asarray(line, dtype=np.float32)
    for _ in range(2):
        inner = np.stack((.75 * line[:-1] + .25 * line[1:], .25 * line[:-1] + .75 * line[1:]), axis=1).reshape(-1, 2)
        line = np.concatenate((line[:1], inner[1:-1], line[-1:]))
    nearest = np.full(len(points), np.inf, dtype=np.float32)
    for a, b in zip(line, line[1:]):
        along = np.clip((points - a) @ (b - a) / ((b - a) @ (b - a)), 0, 1)
        nearest = np.minimum(nearest, np.linalg.norm(points - a - along[:, None] * (b - a), axis=1))
    return nearest


def weights(place):
    """Quanto cada zona de rugas alcança cada ponto do rosto."""
    side = np.stack((np.abs(place[:, 0]), place[:, 1]), axis=1).astype(np.float32)
    result = np.zeros((len(place), 4), dtype=np.float32)
    for zone, _, _, line in FOLDS:
        near = np.clip(1.5 - distance(side, line) / REACH, 0, 1)
        result[:, zone] = np.maximum(result[:, zone], near * near * (3 - 2 * near))
    return result * (place[:, 2:3] > -3.2)


def spread(uv, faces, values, size):
    """Leva valores dos vértices a cada ponto da textura; NaN onde nenhum triângulo chega."""
    canvas = np.full((size, size, values.shape[1]), np.nan, dtype=np.float32)
    corners = uv[faces] * size - .5
    low = np.clip(np.floor(corners.min(axis=1)).astype(int), 0, size - 1)
    high = np.clip(np.ceil(corners.max(axis=1)).astype(int), 0, size - 1)
    edge = corners[:, 1:] - corners[:, :1]
    area = edge[:, 0, 0] * edge[:, 1, 1] - edge[:, 0, 1] * edge[:, 1, 0]
    for t in np.flatnonzero(np.abs(area) > 1e-9):
        x, y = np.meshgrid(np.arange(low[t, 0], high[t, 0] + 1), np.arange(low[t, 1], high[t, 1] + 1))
        dx, dy = x - corners[t, 0, 0], y - corners[t, 0, 1]
        b = (dx * edge[t, 1, 1] - dy * edge[t, 1, 0]) / area[t]
        c = (dy * edge[t, 0, 0] - dx * edge[t, 0, 1]) / area[t]
        inside = (b >= -.02) & (c >= -.02) & (b + c <= 1.02)
        if inside.any():
            share = np.stack((1 - b - c, b, c), axis=-1)[inside]
            canvas[y[inside], x[inside]] = share @ values[faces[t]]
    return canvas


def blurred(image, radius):
    """Média de vizinhos, com a textura repetida nas bordas."""
    wave = np.hypot(np.fft.fftfreq(image.shape[0])[:, None], np.fft.rfftfreq(image.shape[1])[None])
    return np.fft.irfft2(np.fft.rfft2(image) * np.exp(-2 * (np.pi * radius * wave) ** 2), s=image.shape)


def relief(position, uv, faces, middle, unit, size):
    """Altura das rugas, de 0 a 1 com a pele lisa em FLAT, e a inclinação da trama da pele em cada ponto."""
    place = np.asarray((position - middle) / unit, dtype=np.float32)
    front = (place[faces][:, :, 2] > -3.2).all(axis=1)
    canvas = spread(uv, faces[front], place, size)
    known = ~np.isnan(canvas[:, :, 0])
    points = canvas[known]
    side = np.stack((np.abs(points[:, 0]), points[:, 1]), axis=1)
    # Nenhum traço é reto nem igual dos dois lados.
    rng = np.random.default_rng(7)
    side[:, 1] += .045 * np.sin(points[:, 0] * 4.1 + .8) + .025 * np.sin(points[:, 0] * 9.7 + points[:, 1] * 3)
    side[:, 0] += .030 * np.sin(points[:, 1] * 5.3 + np.sign(points[:, 0]))
    height = np.zeros(len(points), dtype=np.float32)
    for _, width, depth, line in FOLDS:
        away = distance(side, line) / width
        end = np.minimum(np.linalg.norm(side - line[0], axis=1), np.linalg.norm(side - line[-1], axis=1))
        fade = np.clip(.25 + end / .35, 0, 1) if line[0][0] > .05 else np.clip(
            .25 + np.linalg.norm(side - line[-1], axis=1) / .35, 0, 1)
        fold = -np.exp(-away * away) + .42 * np.exp(-(away - 2.1) ** 2 / 1.6)
        height += depth * fade * fold
    folds = np.full((size, size), FLAT, dtype=np.float32)
    folds[known] = np.clip(FLAT + .5 * height, 0, 1)
    # Poros e sulcos rasos, em milímetros; o tamanho de um ponto da textura sai da malha.
    texel = np.nanmedian(np.linalg.norm(np.diff(canvas, axis=1), axis=2)) * unit * 1000
    noise = rng.standard_normal((size, size))
    fine, broad = blurred(noise, .22 / texel), blurred(noise[::-1], .55 / texel)
    grain = -.022 * np.maximum(fine / fine.std(), -.5) + .014 * broad / broad.std()
    slope = np.stack((np.gradient(grain, axis=1), np.gradient(grain, axis=0)), axis=2) / texel
    slope[~known] = 0
    return folds, slope.astype(np.float32)
