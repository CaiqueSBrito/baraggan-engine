import math

import numpy as np
from PIL import Image, ImageDraw


_WIDTH, _HEIGHT = 1360, 720
_PAPER_SIZE = (_WIDTH + 32, _HEIGHT + 32)
_PLATE_SIZE = (_WIDTH, _HEIGHT)


def _noise(rng: np.random.Generator, size: tuple[int, int], grid: tuple[int, int]) -> np.ndarray:
    samples = rng.integers(0, 256, (grid[1], grid[0]), dtype=np.uint8)
    return np.asarray(Image.fromarray(samples).resize(size, Image.Resampling.BICUBIC), dtype=np.float32)


def _ridge(rng: np.random.Generator, points: list[tuple[int, int]], tooth: float) -> list[tuple[int, int]]:
    # Irregularidade só na silhueta: os grandes desníveis são desenhados à mão.
    xs, ys = zip(*points)
    steps = np.arange(xs[0], xs[-1], 4)
    heights = np.interp(steps, xs, ys) + rng.uniform(-tooth, tooth, len(steps))
    return [(int(x), int(y)) for x, y in zip(steps, heights)] + [points[-1]]


def _sky(rng: np.random.Generator) -> Image.Image:
    y, x = np.ogrid[:_HEIGHT, :_WIDTH]
    x, y = x.astype(np.float32), y.astype(np.float32)
    opening = np.exp(-((x - 870) / 310) ** 2 - ((y - 335) / 125) ** 2)
    cloud = np.exp(-((y - 118 - 52 * np.sin(x / 310)) / 96) ** 2)
    ripples = np.sin(y / 13 + x / 184 + 0.9 * np.sin(x / 130))
    tone = 174 + 60 * opening - (59 + 11 * ripples) * cloud
    tone += (_noise(rng, _PLATE_SIZE, (10, 12)) - 127) * (0.09 + 0.20 * cloud)
    image = Image.fromarray(tone.clip(0, 255).astype(np.uint8))
    draw = ImageDraw.Draw(image)
    for _ in range(2150):
        left = int(rng.integers(-90, _WIDTH))
        top = int(rng.integers(0, 424))
        length = int(rng.integers(15, 153))
        points = [
            (left + dx, int(top + 4 * math.sin((left + dx) / 77 + top / 31) - dx * 0.044))
            for dx in (0, length // 3, 2 * length // 3, length)
        ]
        level = tone[top, min(_WIDTH - 1, max(left + length // 2, 0))]
        draw.line(points, fill=int(level - rng.uniform(5, 17)))
    return image


def _bank_edge(rows: np.ndarray, bends: list[int], offsets: list[int]) -> np.ndarray:
    # Tangentes nas duas pontas de cada trecho evitam quinas no meandro.
    x, y = np.asarray(bends), np.asarray(offsets)
    tangent = np.gradient(y, x)
    i = np.minimum(np.searchsorted(x, rows, side="right") - 1, len(x) - 2)
    span = x[i + 1] - x[i]
    t = (rows - x[i]) / span
    u = 1 - t
    return u * u * ((1 + 2 * t) * y[i] + t * span * tangent[i]) + t * t * (
        (1 + 2 * u) * y[i + 1] - u * span * tangent[i + 1]
    )


def _water(image: Image.Image, rng: np.random.Generator) -> None:
    # As três curvas seguem a mesma perspectiva: as margens e o reflexo se abrem perto.
    bends = [418, 448, 482, 515, 550, 592, 640, 684, 719]
    rows = np.arange(bends[0], _HEIGHT)
    left = _bank_edge(rows, bends, [848, 766, 699, 695, 761, 740, 605, 400, 215])
    right = _bank_edge(rows, bends, [879, 882, 865, 942, 1065, 1093, 1014, 856, 717])
    draw = ImageDraw.Draw(image)
    for i, y in enumerate(rows):
        a, b = round(left[i]), round(right[i])
        span = b - a
        level = 185 - (y - rows[0]) * 0.15 + 8 * math.sin(y / 13)
        draw.line((a, y, b, y), fill=int(level - 10))
        light = a + span * (0.55 + 0.09 * math.sin(y / 26))
        reach = span * (0.18 + 0.13 * rng.random())
        draw.line((int(light - reach), y, int(light + reach), y), fill=int(level + rng.uniform(14, 46)))
        for _ in range(2 + span // 120):
            x = int(rng.integers(a, b))
            length = int(rng.integers(3, max(4, span // 5)))
            draw.line((x, y, min(x + length, b), y), fill=int(level + rng.uniform(-40, 20)))


def _ground(
    image: Image.Image,
    rng: np.random.Generator,
    skyline: list[tuple[int, int]],
    level: int,
    slope: float,
    planes: tuple[tuple[int, tuple[tuple[int, int], ...]], ...] = (),
) -> None:
    # A máscara contém as pontas do buril; as faces claras não precisam de contorno.
    outline = skyline + [(skyline[-1][0], _HEIGHT), (skyline[0][0], _HEIGHT)]
    mask = Image.new("L", _PLATE_SIZE)
    ImageDraw.Draw(mask).polygon(outline, fill=255)
    ground = Image.new("L", _PLATE_SIZE, level)
    draw = ImageDraw.Draw(ground)
    for shade, face in planes:
        draw.polygon(face, fill=shade)
    a, b = min(x for x, _ in skyline), max(x for x, _ in skyline)
    top = min(y for _, y in skyline)
    for _ in range((b - a) * (_HEIGHT - top) // 135):
        x, y = int(rng.integers(a, b)), int(rng.integers(top, _HEIGHT))
        if not mask.getpixel((x, y)):
            continue
        length = int(rng.integers(5, 39))
        shear = slope + 0.33 * math.sin(x / 64 + y / 53) + rng.uniform(-0.37, 0.37)
        base = ground.getpixel((x, y))
        shift = rng.uniform(-18, -6) if rng.random() < 0.68 else rng.uniform(5, 16)
        draw.line((x, y, x + length, y + int(length * shear)), fill=int(base + shift))
    image.paste(ground, mask=mask)


def _pines(
    image: Image.Image,
    rng: np.random.Generator,
    skyline: list[tuple[int, int]],
    count: int,
    max_height: int,
    level: int,
) -> None:
    draw = ImageDraw.Draw(image)
    xs, ys = zip(*skyline)
    roots = np.sort(rng.integers(xs[0], xs[-1], count))
    for x, y in zip(roots, np.interp(roots, xs, ys)):
        height = max_height * rng.uniform(0.24, 1.0)
        base, top = y + height * rng.uniform(0.04, 0.19), y - height
        lean = rng.uniform(-0.13, 0.13) * height
        width = height * rng.uniform(0.12, 0.23)
        shade = level + int(rng.integers(-10, 11))
        draw.line((x, base, x + lean, top), fill=shade, width=max(1, int(height / 29)))
        for step in range(1, max(4, int(height / 5))):
            t = step / max(4, int(height / 5))
            cx, cy = x + lean * (1 - t), top + (base - top) * t
            for side in (-1, 1):
                spread = side * width * t**0.8 * rng.uniform(0.50, 1.22)
                tip = cy + height * rng.uniform(-0.04, 0.06)
                draw.polygon(((cx, cy - height * 0.12), (cx + spread, tip),
                              (cx + 0.49 * spread, tip + height * 0.025),
                              (cx, cy + height * 0.07)), fill=shade)


def _landscape(rng: np.random.Generator) -> Image.Image:
    image = _sky(rng)
    draw = ImageDraw.Draw(image)
    # As cristas mais distantes perdem contraste na abertura da tempestade.
    for level, points in (
        (168, [(0, 323), (125, 278), (231, 296), (343, 251), (397, 256), (472, 307),
               (548, 334), (611, 319), (675, 350), (756, 369), (824, 399), (1360, 396)]),
        (181, [(640, 411), (714, 392), (815, 394), (899, 367), (965, 330), (1014, 352),
               (1068, 345), (1167, 289), (1240, 307), (1360, 291)]),
        (143, [(740, 439), (844, 414), (922, 413), (966, 397), (1034, 400), (1107, 366),
               (1167, 371), (1234, 333), (1360, 334)]),
    ):
        ridge = _ridge(rng, points, 2.3)
        draw.polygon(ridge + [(points[-1][0], _HEIGHT), (points[0][0], _HEIGHT)], fill=level)
    far_bank = _ridge(rng, [(605, 463), (714, 444), (770, 431), (827, 415), (902, 418),
                            (952, 427), (1025, 412), (1117, 397), (1360, 367)], 1.8)
    _ground(image, rng, far_bank, 119, -0.13)
    _pines(image, rng, far_bank, 120, 24, 113)
    cliff_top = _ridge(rng, [(0, 206), (72, 229), (148, 259), (214, 249), (292, 275), (354, 308),
                             (401, 312), (449, 356), (511, 376), (561, 420), (638, 434), (822, 451)], 4)
    _ground(image, rng, cliff_top, 102, -0.78, (
        (124, ((69, 221), (197, 253), (226, 302), (169, 404), (98, 473), (150, 356))),
        (78, ((212, 245), (278, 268), (243, 394), (178, 445), (218, 326))),
        (128, ((292, 271), (354, 305), (377, 315), (360, 375), (283, 470), (296, 398), (255, 421))),
        (84, ((377, 309), (409, 317), (423, 368), (347, 484), (298, 505), (360, 402))),
        (132, ((437, 345), (481, 371), (514, 371), (466, 424), (405, 463), (419, 401))),
        (112, ((505, 372), (555, 408), (634, 436), (486, 487), (466, 450))),
    ))
    _pines(image, rng, cliff_top[:120], 72, 53, 85)
    _water(image, rng)

    near_left = _ridge(rng, [(0, 447), (90, 438), (164, 446), (251, 470), (317, 478),
                             (386, 503), (458, 512), (524, 549), (591, 553), (648, 581),
                             (716, 611)], 4.8)
    # O retorno do barranco recorta a água em vez de fechar sua curva distante.
    near_left += [(702, 625), (645, 643), (584, 650), (519, 679), (439, 692), (367, 720)]
    _ground(image, rng, near_left, 69, -0.30, (
        (91, ((0, 462), (199, 462), (268, 497), (221, 518), (103, 508), (0, 535))),
        (83, ((258, 477), (437, 499), (558, 552), (448, 543), (358, 517), (286, 532))),
        (105, ((496, 574), (591, 556), (716, 611), (696, 624), (577, 623), (521, 603))),
        (84, ((0, 585), (116, 558), (267, 600), (162, 614), (0, 654))),
        (97, ((0, 693), (93, 647), (225, 649), (357, 684), (239, 711), (103, 708))),
    ))
    _pines(image, rng, near_left[:99], 54, 107, 52)
    near_right = _ridge(rng, [(742, 720), (856, 693), (953, 676), (989, 642), (1049, 625),
                              (1119, 582), (1173, 572), (1237, 533), (1281, 536), (1360, 472)], 4.5)
    _ground(image, rng, near_right, 72, -0.17, (
        (107, ((739, 720), (899, 677), (989, 642), (1067, 623), (1001, 668), (905, 701), (821, 720))),
        (96, ((1022, 647), (1106, 590), (1172, 574), (1288, 524), (1360, 502),
              (1360, 541), (1259, 558), (1154, 611))),
        (89, ((1071, 719), (1136, 672), (1231, 641), (1360, 626), (1360, 657), (1261, 672), (1169, 720))),
    ))
    _pines(image, rng, near_right[84:], 37, 87, 58)
    return image


def engraving(side: int) -> np.ndarray:
    """Retorna a gravura em RGB sRGB uint8, com a primeira linha no topo."""
    rng = np.random.default_rng(184731)
    paper = Image.new("L", _PAPER_SIZE, 247)
    draw = ImageDraw.Draw(paper)
    # Marca seca da chapa, apenas no papel: sem simular a sombra do caixilho.
    draw.rectangle((8, 11, _PAPER_SIZE[0] - 9, _PAPER_SIZE[1] - 12), outline=226, width=2)
    draw.rectangle((10, 13, _PAPER_SIZE[0] - 11, _PAPER_SIZE[1] - 14), outline=252)
    paper.paste(_landscape(rng), (16, 16))
    tone = np.array(paper, dtype=np.float32)
    tone += (_noise(rng, _PAPER_SIZE, (15, 11)) - 128) * 0.09
    tone += (_noise(rng, _PAPER_SIZE, (650, 360)) - 128) * 0.053
    tone += 2.3 * rng.standard_normal(tone.shape, dtype=np.float32)
    square = Image.fromarray(tone.clip(0, 255).astype(np.uint8)).resize((side, side), Image.Resampling.LANCZOS)
    ramp = np.arange(256, dtype=np.float32)[:, None] / 255
    ink = np.array([33, 39, 40], dtype=np.float32)
    stock = np.array([216, 211, 198], dtype=np.float32)
    palette = np.rint(ink + ramp * (stock - ink)).astype(np.uint8)
    return palette[np.asarray(square)]
