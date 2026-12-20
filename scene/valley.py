import math

import numpy as np
from PIL import Image, ImageDraw, ImageFilter


_EYE = 1.54
_VERTICAL = math.radians(105)
_STRIP = 48
_AA = 3
_SUN_U = .5 + math.atan2(-1, .36) / math.tau
_SUN_ELEVATION = math.atan2(.155, math.hypot(1, .36))

_DUSK_LAND = (
    ((62, 77, 100), (114, 124, 144)),
    ((49, 65, 84), (100, 114, 128)),
    ((42, 58, 70), (87, 103, 112)),
    ((43, 57, 60), (73, 88, 91)),
)
_NIGHT_LAND = (
    ((50, 66, 82), (71, 88, 106)),
    ((44, 60, 74), (63, 81, 96)),
    ((37, 54, 62), (58, 77, 87)),
    ((33, 49, 53), (51, 69, 75)),
)
_LAMP = (249, 173, 89)


def _project(u: float, distance: float, x: float, y: float, z: float) -> tuple[float, float]:
    # X acompanha o azimute; Z se afasta radialmente do observador.
    radial = distance + z
    return (u + math.atan2(x, radial) / math.tau,
            .5 - math.atan2(y - _EYE, math.hypot(x, radial)) / _VERTICAL)


def _smooth(t):
    t = np.clip(t, 0, 1)
    return t * t * (3 - 2 * t)


def _lerp(a, b, t):
    return a + (b - a) * t


def _wrapped_delta(u, center):
    return (u - center + .5) % 1 - .5


def _sunward(u):
    return np.exp(-(_wrapped_delta(u, _SUN_U) / .118) ** 2)


class _Field:
    def __init__(self, rng: np.random.Generator, size: int, nx: int, ny: int):
        grid = rng.uniform(-1, 1, (ny, nx)).astype(np.float32)
        # Só U é periódico. Toda a vizinhança cúbica atravessa a emenda.
        tile = Image.fromarray(np.pad(grid, ((0, 0), (2, 2)), mode='wrap'))
        self.rows = np.asarray(tile.resize((size, ny), Image.Resampling.BICUBIC,
                                           box=(2, 0, nx + 2, ny)))
        self.columns = np.arange(size)

    def sample(self, v):
        y = v * (len(self.rows) - 1)
        floor = np.floor(y).astype(np.intp)
        t = y - floor.astype(np.float32)
        last = len(self.rows) - 1
        a, b, c, d = (self.rows[np.clip(floor + shift, 0, last), self.columns]
                      for shift in (-1, 0, 1, 2))
        return b + .5 * t * (c - a + t * (2 * a - 5 * b + 4 * c - d
                                           + t * (3 * (b - c) + d - a)))


def _profile(u, heights):
    heights = np.asarray(heights, dtype=np.float32)
    p = len(heights) * (u % 1)
    i = p.astype(np.intp)
    f = p - i.astype(np.float32)
    a, b, c, d = (heights[(i + shift) % len(heights)] for shift in (-1, 0, 1, 2))
    return b + .5 * f * (c - a + f * (2 * a - 5 * b + 4 * c - d
                                      + f * (3 * (b - c) + d - a)))


def _sky(fields, u, v):
    broad, billows, ribs, fine = fields
    drift = .021 * broad.sample(v) + .011 * billows.sample(v)
    horizontal = v + drift
    bank = broad.sample(horizontal)
    clouds = billows.sample(horizontal * .92 + .029 * bank)
    filaments = ribs.sample(horizontal + .008 * clouds)
    grain = fine.sample(v)
    # Fendas baixas e descontínuas, sem ponto luminoso que sugira um disco.
    west = np.exp(-(_wrapped_delta(u, .285) / .084) ** 2)
    opening = west * np.exp(-((v - .451 - .007 * bank) / .032) ** 2)
    opening *= _smooth(.57 - .77 * clouds - .29 * filaments)
    deck = _smooth(.77 + .60 * bank + .34 * clouds + .20 * filaments
                   - .31 * np.exp(-((horizontal - .448) / .054) ** 2))
    horizon = _smooth(v / .54)
    light = 8 * bank + 8 * clouds + 5 * filaments + 2 * grain
    rim = _smooth((deck - .17) * 3) * _smooth((.78 - deck) * 3) * opening
    rgb = np.empty((*deck.shape, 3), dtype=np.float32)
    for channel, (top, low, cover, glow) in enumerate(((88, 168, 32, 43),
                                                        (107, 175, 32, 27),
                                                        (127, 177, 30, 4))):
        rgb[..., channel] = _lerp(top, low, horizon) - deck * cover + light + opening * glow + rim * 12

    # O halo e o núcleo usam distância angular ao mesmo ponto no céu esférico.
    elevation = (.5 - v) * _VERTICAL
    cos_angle = (np.sin(elevation) * math.sin(_SUN_ELEVATION)
                 + np.cos(elevation) * math.cos(_SUN_ELEVATION)
                 * np.cos(math.tau * _wrapped_delta(u, _SUN_U)))
    angular = np.maximum(1 - cos_angle, 0)
    clear = _smooth(.99 - .77 * deck - .24 * clouds)
    halo = np.exp(-angular / .019) * (.25 + .75 * clear)
    core = np.exp(-angular / .00046) * clear
    underside = (np.exp(-angular / .032) * np.exp(-((v - .455 - .012 * bank) / .047) ** 2)
                 * _smooth((deck - .19) * 2.8) * _smooth((.96 - deck) * 2.5))
    dusk = np.empty_like(rgb)
    night = np.empty_like(rgb)
    low_glow = np.exp(-((horizontal - .470) / .084) ** 2) * (1 - .52 * deck)
    for c, (top, low, cover, warm, sun, rim_light) in enumerate((
            (62, 136, 32, 88, 89, 96), (75, 134, 33, 50, 66, 57),
            (99, 145, 35, 17, 32, 25))):
        dusk[..., c] = (_lerp(top, low, horizon) - deck * cover + light * .79
                        + halo * warm + core * sun + underside * rim_light)
    for c, (top, low, cover, glow) in enumerate((
            (38, 98, 17, 9), (55, 119, 20, 12), (74, 136, 23, 15))):
        night[..., c] = (_lerp(top, low, horizon) - deck * cover + light * .57
                         + low_glow * glow)
    return rgb, dusk, night

def _terrain_profiles(rng, u):
    # Alturas em metros numa seção radial para cada distância; não partem da borda da imagem.
    descriptions = (
        (4300, (395, 465, 650, 435, 565, 515, 760, 415, 525, 350, 480, 480), 32,
         (84, 104, 119), (137, 149, 158), .73),
        (1850, (132, 174, 218, 141, 126, 201, 130, 169, 241, 140, 167, 148), 16,
         (70, 91, 101), (128, 142, 146), .50),
        (740, (45, 37, 63, 39, 40, 34, 39, 46, 32, 66, 48, 36), 8,
         (57, 77, 77), (117, 133, 132), .26),
        (280, (13, 11, 8, 13, 12, 14, 8, 12, 19, 12, 8, 15), 4,
         (57, 72, 65), (92, 109, 103), .13),
    )
    layers = []
    for depth, heights, relief, canopy, fog, air in descriptions:
        shaping = _profile(u, heights)
        folds = _profile(u, rng.uniform(-1, 1, 61))
        bumps = _profile(u, rng.uniform(-1, 1, 207))
        trees = _profile(u, rng.uniform(-1, 1, 773))
        elevation = shaping + relief * (.66 * folds + .33 * bumps + .12 * trees)
        edge = .5 - np.arctan((elevation - _EYE) / depth) / _VERTICAL
        light = (_profile(u + 0.001, heights) - _profile(u - 0.001, heights)) / relief
        layers.append((edge, light + .23 * folds, canopy, fog, air))
    return layers


def _land(strips, layers, fields, field_edge, sunward, v, size):
    rgb, dusk, night = strips
    rolling, small, grain = (field.sample(v) for field in fields)
    # O contraste se perde do alto das copas ao fundo úmido do vale, em distâncias distintas.
    for i, (edge, folds, canopy, fog, air) in enumerate(layers):
        below = v - edge
        opacity = _smooth(below * (size / (2.25 - .35 * i)) + .5)
        pooling = _smooth((v - .462 + .007 * rolling - .003 * folds) / (.057 + .003 * i))
        pooling = np.clip(_lerp(air, .94, pooling) + .08 * rolling, 0, 1)
        relief = (3.4 + 1.8 * i) * rolling + (1 + .65 * i) * small + (1 + .2 * i) * grain
        relief += (3 + i) * np.clip(folds, -1, 1) * (1 - pooling)
        day_relief = relief * (1 - .65 * pooling)
        for c in range(3):
            color = _lerp(canopy[c], fog[c], pooling) + day_relief
            rgb[..., c] += (color - rgb[..., c]) * opacity
        # A mesma bruma recebe luz rasante só perto do azimute do sol.
        warmth = sunward * (.63 + .37 * pooling)
        dusk_relief = day_relief + 3 * sunward * np.clip(folds, -1, 1)
        night_relief = relief * (1.06 - .61 * pooling)
        dusk_canopy, dusk_fog = _DUSK_LAND[i]
        night_canopy, night_fog = _NIGHT_LAND[i]
        for c, warm in enumerate((40, 21, 5)):
            color = _lerp(dusk_canopy[c], dusk_fog[c], pooling) + dusk_relief + warmth * warm
            dusk[..., c] += (color - dusk[..., c]) * opacity
            color = _lerp(night_canopy[c], night_fog[c], pooling) + night_relief
            night[..., c] += (color - night[..., c]) * opacity

    # A distância ao chão cresce com a tangente do ângulo de depressão.
    depression = np.maximum((v - .5) * _VERTICAL, .001)
    distance = _EYE / np.tan(depression)
    opacity = _smooth((v - field_edge + .004 * rolling) / .037)
    haze = _smooth(distance / 56)
    # Terra batida e capim desigual, mais próximos apenas no rodapé da vista.
    grass = _smooth(.52 + rolling * .44 + small * .32 + grain * .12)
    mottling = rolling * 7 + small * 5 + grain * 3
    for c, (soil, leaf, vapor) in enumerate(((77, 51, 103), (73, 66, 117), (62, 52, 109))):
        color = _lerp(_lerp(soil, leaf, grass) + mottling, vapor, haze * .77)
        rgb[..., c] += (color - rgb[..., c]) * opacity
    for c, (soil, leaf, vapor, warm) in enumerate((
            (58, 41, 92, 27), (55, 54, 104, 13), (53, 50, 111, 3))):
        color = _lerp(_lerp(soil, leaf, grass) + mottling * .82,
                      vapor + sunward * warm, haze * .77)
        dusk[..., c] += (color - dusk[..., c]) * opacity
    for c, (soil, leaf, vapor) in enumerate(((43, 32, 62), (53, 50, 80), (56, 53, 85))):
        color = _lerp(_lerp(soil, leaf, grass) + mottling * .70, vapor, haze * .77)
        night[..., c] += (color - night[..., c]) * opacity


def _tone(color, distance, offset=0):
    air = .10 + .55 * (1 - math.exp(-distance / 95))
    return tuple(round(_lerp(c + offset, fog, air)) for c, fog in zip(color, (119, 134, 137)))


class _Patch:
    def __init__(self, size, bounds, moving=False):
        self.size = size
        pad = 5 if moving else 2
        self.x = math.floor(min(p[0] for p in bounds) * size) - pad
        self.y = math.floor(min(p[1] for p in bounds) * size) - pad
        width = math.ceil(max(p[0] for p in bounds) * size) - self.x + pad + 1
        height = math.ceil(max(p[1] for p in bounds) * size) - self.y + pad + 1
        self.image = Image.new('RGBA', (width * _AA, height * _AA))
        self.draw = ImageDraw.Draw(self.image)
        self.emission = None
        self.emit = None
        self.flex = Image.new('L', self.image.size) if moving else None
        self.flex_draw = None if self.flex is None else ImageDraw.Draw(self.flex)

    def _point(self, p):
        return (_AA * (p[0] * self.size - self.x), _AA * (p[1] * self.size - self.y))

    def polygon(self, points, color, emission=0, *, flex=0):
        points = [self._point(p) for p in points]
        self.draw.polygon(points, fill=color)
        if self.flex_draw is not None:
            self.flex_draw.polygon(points, fill=flex)
        if emission and self.emit is None:
            self.emission = Image.new('L', self.image.size)
            self.emit = ImageDraw.Draw(self.emission)
        if self.emit is not None:
            self.emit.polygon(points, fill=emission)

    def line(self, points, color, width):
        points = [self._point(p) for p in points]
        width = max(1, round(width * self.size * _AA))
        self.draw.line(points, fill=color, width=width)
        if self.emit is not None:
            self.emit.line(points, fill=0, width=width)

    def ellipse(self, lo, hi, color):
        bounds = (self._point(lo), self._point(hi))
        self.draw.ellipse(bounds, fill=color)
        if self.emit is not None:
            self.emit.ellipse(bounds, fill=0)

    def paste(self, images, wind, u):
        rgb, dusk, night = images
        w, h = (n // _AA for n in self.image.size)
        pixels = np.asarray(self.image.resize((w, h), Image.Resampling.LANCZOS))
        top, bottom = max(self.y, 0), min(self.y + h, self.size)
        if top >= bottom:
            return
        # BOX mantém a emissão dentro da cobertura dos vidros, sem halos de reamostragem.
        lamps = (None if self.emission is None else
                 np.asarray(self.emission.resize((w, h), Image.Resampling.BOX)))
        flex = fringe = None
        if self.flex is not None:
            moving = self.flex.resize((w, h), Image.Resampling.LANCZOS)
            flex = np.asarray(moving)
            fringe = np.asarray(moving.filter(ImageFilter.MaxFilter(3))
                                .filter(ImageFilter.GaussianBlur(.85)))
        dusk_warmth = _sunward(u)
        # O objeto é projetado em U contínuo; só o destino do recorte se enrola.
        start = 0
        while start < w:
            x = (self.x + start) % self.size
            count = min(w - start, self.size - x)
            local = (slice(top - self.y, bottom - self.y), slice(start, start + count))
            patch = pixels[local]
            dest = rgb[top:bottom, x:x + count]
            alpha = patch[..., 3:4].astype(np.uint16)
            dest[:] = (dest * (255 - alpha) + patch[..., :3] * alpha + 127) // 255

            # Reaproveita a cor rasterizada e o alfa; a luminância guarda juntas e folhagem.
            alpha = alpha[..., 0]
            uncovered = 255 - alpha

            # O bit baixo guarda oclusores já pintados; os outros guardam vento.
            # A copa à frente pode substituí-los onde tem cobertura, mas sua margem não.
            mask = wind[top:bottom, x:x + count]
            blocked = mask & 1
            retained = ((mask & 254) * uncovered + 127) // 255
            if flex is None:
                blocked |= alpha != 0
            else:
                moving = np.minimum(flex[local], alpha)
                blocked |= (alpha != 0) & (moving == 0)
                margin = (fringe[local] * uncovered + 127) // 255
                margin[blocked != 0] = 0
                np.maximum(retained, margin, out=retained)
                retained += moving
            mask[:] = (retained & 254) | blocked

            luma = (patch[..., 0] + 2 * patch[..., 1].astype(np.float32) + patch[..., 2]) * .25
            dusk_base = .80 * luma
            # Reserva contraste antes da atenuação noturna de .55 em espaço linear.
            night_base = .72 * (luma - 96)
            if lamps is not None:
                lamp = np.minimum(lamps[local], alpha)
                night_alpha = alpha - lamp
            else:
                night_alpha = alpha
            for c, (cool, warm, ambient) in enumerate(zip((-4, 3, 13), (19, 9, -1), (50, 66, 73))):
                chroma = patch[..., c] - luma
                color = dusk_base + .52 * chroma + cool + warm * dusk_warmth
                color = np.rint(np.clip(color, 0, 255)).astype(np.uint16)
                dest = dusk[top:bottom, x:x + count, c]
                dest[:] = (dest * uncovered + color * alpha + 127) // 255

                color = night_base + .11 * chroma + ambient
                color = np.rint(np.clip(color, 0, 255)).astype(np.uint16)
                dest = night[top:bottom, x:x + count, c]
                mixed = dest * uncovered + color * night_alpha
                if lamps is not None:
                    mixed += _LAMP[c] * lamp
                dest[:] = (mixed + 127) // 255
            start += count


def _visible(points):
    x0, y0 = points[0]
    a, b = points[1], points[2]
    return (a[0] - x0) * (b[1] - y0) < (b[0] - x0) * (a[1] - y0)


def _quad(quad, s, t):
    # Parametrização das faces: da base ao topo, da esquerda à direita.
    a, b, c, d = quad
    return tuple(_lerp(_lerp(a[k], b[k], s), _lerp(d[k], c[k], s), t) for k in range(3))


def _house(images, wind, rng, u, distance, grade, width, height, lit=False, tank=False):
    length = width * rng.uniform(.60, .96)
    yaw = rng.uniform(-.66, .66)
    if tank:
        yaw = -.47
    cos, sin = math.cos(yaw), math.sin(yaw)

    def project(p):
        x, y, z = p
        return _project(u, distance, x * cos - z * sin, y + grade, z * cos + x * sin)

    x, z = width / 2, length / 2
    apex = height + width * rng.uniform(.18, .29)
    inset = 0 if tank else rng.choice((0, .08, .23, .38))
    crest = rng.uniform(-.23, .12) * z
    over = rng.uniform(.23, .42)
    walls = ((-x, -z), (x, -z), (x, z), (-x, z))
    eaves = ((-x-over, height, -z-over), (x+over, height, -z-over),
             (x+over, height, z+over), (-x-over, height, z+over))
    ridge_x = x + over if inset == 0 else x - inset * width
    lo, hi = (-ridge_x, apex, crest), (ridge_x, apex, crest)
    roofs = ((eaves[0], eaves[1], hi, lo), (eaves[1], eaves[2], hi, hi),
             (eaves[2], eaves[3], lo, hi), (eaves[3], eaves[0], lo, lo))
    bounds = [project(p) for p in (*eaves, lo, hi)]
    bounds.extend(project((a, 0, b)) for a, b in walls)
    if tank:
        bounds.extend(project((a * .7, apex + 1.15, z * .46)) for a in (-x, x))
    patch = _Patch(len(images[0]), bounds)
    # No vão da direita a casa do tanque recebe uma lâmpada sem mudar a janela diurna.
    night_lit = tank or (lit and min(abs(_wrapped_delta(u, p)) for p in (.25, .50)) < .061)
    wall = ((129, 122, 105), (143, 134, 117), (110, 109, 97),
            (125, 113, 99), (143, 143, 128))[rng.integers(5)]
    clay = ((134, 84, 69), (111, 72, 57), (153, 94, 72),
            (123, 88, 71), (104, 75, 68))[rng.integers(5)]
    shadow = _tone((54, 50, 45), distance)
    faces = ((0, 0), (1, -14), (2, -7), (3, -11))
    for i, shade in faces:
        a, b = walls[i]
        c, d = walls[(i + 1) % 4]
        face = ((a, 0, b), (c, 0, d), (c, height, d), (a, height, b))
        points = [project(p) for p in face]
        if not _visible(points):
            continue
        patch.polygon(points, _tone(wall, distance, shade))

        def panel(x0, y0, x1, y1, color, emission=0):
            patch.polygon([project(_quad(face, s, t)) for s, t in
                           ((x0, y0), (x1, y0), (x1, y1), (x0, y1))], color, emission)

        panel(0, 0, 1, .13, _tone(wall, distance, shade - 31))
        panel(0, .87, 1, 1, _tone(wall, distance, shade - 24))
        # Escorridos estreitos no reboco e umidade junto à fundação.
        for _ in range(8):
            s = rng.uniform(.03, .92)
            t = rng.uniform(.12, .30)
            panel(s, t, s + rng.uniform(.012, .059), t + rng.uniform(.04, .21),
                  _tone(wall, distance, shade + rng.uniform(-16, 4)))
        if i in (1, 3):
            panel(.35, .38, .61, .67, shadow)
            if inset == 0:
                peak = project((a, apex, crest))
                patch.polygon([points[3], points[2], peak], _tone(wall, distance, shade - 9))
                v0 = peak[1] + .40 * (points[2][1] - peak[1])
                v1 = peak[1] + .56 * (points[2][1] - peak[1])
                patch.ellipse((peak[0] - .0007, v0), (peak[0] + .0007, v1), shadow)
        else:
            door = rng.uniform(.13, .27)
            panel(door, .12, door + .16, .64, _tone((73, 65, 56), distance, shade))
            for s in (.50, .76):
                t = rng.uniform(.44, .54)
                panel(s-.022, t-.047, s+.167, t+.262, _tone(wall, distance, shade - 34))
                warm = lit and s == .50
                inner = _tone((236, 166, 83) if warm else (60, 65, 63), distance * (.30 if warm else 1))
                lamp = night_lit and s == .50
                panel(s, t, s+.144, t+.22, inner, 174 if lamp else 0)
                if warm:
                    panel(s+.022, t+.035, s+.072, t+.18, _tone((252, 206, 130), distance * .4),
                          245 if lamp else 0)
                panel(s+.083, t, s+.098, t+.22, shadow)

    for i, roof in enumerate(roofs):
        if i % 2 and inset == 0:
            continue
        points = [project(p) for p in roof]
        if not _visible(points):
            continue
        shade = (4, -10, -18, -6)[i]
        patch.polygon(points, _tone(clay, distance, shade))
        patch.line(points[:2], shadow, max(.00018, .09 / (distance * _VERTICAL)))
        # Fiadas e juntas seguem as faces em perspectiva; barro velho não tem cor uniforme.
        rows = max(3, min(17, round(math.dist(roof[0], roof[3]) / .29)))
        cols = max(4, min(28, round(math.dist(roof[0], roof[1]) / .26)))
        for row in range(rows):
            t = row / rows
            patch.line([project(_quad(roof, s, t)) for s in (0, 1)],
                       _tone(clay, distance, shade - 12), .00016)
            for col in range(cols):
                s = (col + .23 + .47 * (row % 2)) / cols
                if rng.random() < .29:
                    points = [project(_quad(roof, a, b)) for a, b in
                              ((s, t), (s+.27/cols, t), (s+.27/cols, (row+1)/rows), (s, (row+1)/rows))]
                    patch.polygon(points, _tone(clay, distance, shade + rng.uniform(-16, 13)))
    patch.line([project(lo), project(hi)], _tone(clay, distance, 16), .00029)

    if tank:
        tx, tz = x * .44, z * .46
        low, high, radius = apex - .46, apex + .68, .57
        wall_color = _tone((83, 95, 96), distance)
        a, b = project((tx-radius, low, tz)), project((tx+radius, high, tz))
        patch.polygon((a, (b[0], a[1]), b, (a[0], b[1])), wall_color)
        patch.ellipse((a[0], a[1] - .0008), (b[0], a[1] + .0008), wall_color)
        patch.ellipse((a[0], b[1] - .0011), (b[0], b[1] + .0011), _tone((110, 122, 120), distance))
    patch.paste(images, wind, u)


def _tree(images, wind, rng, u, distance, grade, height, spread, sparse=False):
    # O esqueleto cresce em metros: X tangencial, Y vertical e Z radial.
    def project(p):
        x, y, z = p
        return _project(u, distance, x, y + grade, z)

    shapes = []
    contrast = .42 + .58 * math.exp(-distance / 100)
    leaf = ((47, 63, 51), (56, 71, 52), (63, 76, 54), (49, 67, 58))[rng.integers(4)]
    wood = (56, 51, 44)
    crown_flex = round(255 * (.55 + .45 * math.exp(-max(0, distance - 35) / 105)))

    def limb(path, radii, strengths):
        # Fita afilada em espaço angular, com juntas contínuas nas dobras.
        points = [project(p) for p in path]
        sides = []
        for i, ((a, b), radius) in enumerate(zip(points, radii)):
            before, after = points[max(0, i - 1)], points[min(i + 1, len(points) - 1)]
            dx = (after[0] - before[0]) * math.tau
            dy = (after[1] - before[1]) * _VERTICAL
            scale = radius / ((distance + path[i][2]) * max(1e-9, math.hypot(dx, dy)))
            du, dv = dy * scale / math.tau, dx * scale / _VERTICAL
            sides.append(((a - du, b + dv), (a + du, b - dv)))
        for i, strength in enumerate(strengths):
            a, b = sides[i]
            c, d = sides[i + 1]
            z = .5 * (path[i][2] + path[i + 1][2])
            color = _tone(wood, distance + z, -i * 1.8 * contrast)
            shapes.append((z, (a, b, d, c), color, round(strength * crown_flex)))

    def foliage(tip, fullness):
        x, y, z = tip
        rx = spread * fullness * rng.uniform(.16, .31)
        ry = height * fullness * rng.uniform(.046, .108)
        phase = rng.uniform(0, math.tau)
        tint = rng.uniform(-11, 8) + 13 * (y / height - .65)

        def lobe(cx, cy, cz, w, h, tilt, shade, count):
            points = []
            for i in range(count):
                a = tilt + math.tau * i / count
                edge = rng.uniform(.79, 1.17)
                points.append(project((cx + w * math.cos(a) * edge,
                                       cy + h * math.sin(a) * edge,
                                       cz + w * .33 * math.sin(a + phase))))
            color = _tone(leaf, distance + cz, shade * contrast)
            shapes.append((cz, points, color, crown_flex))

        # Núcleo sombreado e volumes menores sobrepostos, com vazios entre as pontas.
        lobe(x, y - .14 * ry, z, rx * .73, ry * .67, phase, tint - 8, 11)
        for _ in range(5 if sparse else 7):
            a = rng.uniform(0, math.tau)
            r = rng.uniform(.42, 1.19)
            cx, cy = x + rx * r * math.cos(a), y + ry * r * math.sin(a)
            cz = z + rx * rng.uniform(-.86, .67)
            light = 12 * math.sin(a) + rng.uniform(-6, 8)
            lobe(cx, cy, cz, rx * rng.uniform(.27, .60), ry * rng.uniform(.28, .65),
                 a, tint + light, 8)

    trunk_levels = (0, .26, .53, .76, .92)
    lean_x, lean_z = rng.uniform(-.27, .27, 2) * spread
    trunk = [(0., 0., 0.)]
    for t in trunk_levels[1:]:
        trunk.append((lean_x * t + spread * rng.uniform(-.062, .062), height * t,
                      lean_z * t + spread * rng.uniform(-.062, .062)))
    limb(trunk, tuple(height * r for r in (.029, .022, .015, .008, 0)), (0, 0, 0, 0))

    phase = rng.uniform(0, math.tau)
    for i in range(6 if sparse else 8):
        t = (.33 if sparse else .24) + .073 * i + rng.uniform(-.033, .034)
        segment = next(j for j in range(1, len(trunk)) if t <= trunk_levels[j])
        f = (t - trunk_levels[segment - 1]) / (trunk_levels[segment] - trunk_levels[segment - 1])
        root = tuple(_lerp(a, b, f) for a, b in zip(trunk[segment - 1], trunk[segment]))
        angle = phase + i * 2.39996 + rng.uniform(-.63, .63)
        reach = spread * rng.uniform(.62, 1.15) * (1.13 - .46 * t)
        rise = height * min(1.01 - t, rng.uniform(.20, .39))

        def out(a, r, y):
            return (root[0] + reach * r * math.cos(a), root[1] + rise * y,
                    root[2] + reach * r * math.sin(a))

        elbow = out(angle, rng.uniform(.37, .58), rng.uniform(.35, .63))
        tip = out(angle + rng.uniform(-.31, .31), 1, 1)
        radius = height * rng.uniform(.008, .014) * (1.1 - .58 * t)
        limb((root, elbow, tip), (radius, radius * .61, 0), (0, .32))
        foliage(tip, rng.uniform(.79, 1.38))
        for j in range(1 if sparse else 2):
            a = angle + (-1 if j == 0 else 1) * rng.uniform(.44, 1.37)
            offshoot = out(a, rng.uniform(.65, 1.18), rng.uniform(.70, 1.21))
            joint = tuple(_lerp(m, n, .42) for m, n in zip(elbow, offshoot))
            limb((elbow, joint, offshoot), (radius * .54, radius * .29, 0), (.24, .64))
            if not sparse or rng.random() < .72:
                foliage(offshoot, rng.uniform(.59, 1.08))

    foliage(trunk[-1], rng.uniform(.78, 1.16))
    if not sparse:
        foliage((trunk[-1][0], height * 1.01, trunk[-1][2] - spread * .14), .84)
    bounds = [p for _, points, _, _ in shapes for p in points]
    patch = _Patch(len(images[0]), bounds, moving=True)
    for _, points, color, flex in sorted(shapes, key=lambda shape: shape[0], reverse=True):
        patch.polygon(points, color, flex=flex)
    patch.paste(images, wind, u)


def _consume_legacy_tree_rng(rng, sparse):
    # Preserva a posição do RNG do casario, inclusive o cache da escolha inteira.
    # A antiga árvore sorteava a inclinação, a paleta, os galhos e 52 valores por copa.
    rng.random()
    rng.integers(4)
    crowns = 23
    if sparse:
        crowns = 16
        for _ in range(7):
            rng.random(8)
            crowns -= rng.random() <= .48
    else:
        rng.random(70)
    rng.random(52 * crowns)


def _wall(images, wind, rng, u, distance, grade, length, height):
    turn = rng.uniform(-.64, .36)

    def at(f, y):
        x = length * (f - .5)
        return _project(u, distance, x, grade + y, x * turn)

    top = height * rng.uniform(.89, 1.04)
    points = [at(f, y) for f, y in ((0, 0), (1, .02), (1, top), (0, height))]
    patch = _Patch(len(images[0]), points)
    mortar = (100, 94, 79)
    patch.polygon(points, _tone(mortar, distance))
    for i in range(3):
        for j in range(9):
            left = (j + .43 * (i % 2)) / 9
            right = min(left + .103, 1)
            low, high = height * (.05 + .27 * i), height * (.28 + .27 * i)
            patch.polygon([at(f, y) for f, y in
                           ((left, low), (right, low), (right, high), (left, high))],
                          _tone((114, 96, 79), distance, rng.uniform(-13, 9)))
    patch.line(points[2:], _tone(mortar, distance, 14), .0007)
    patch.paste(images, wind, u)


def _settlements(images, wind, rng):
    # No primeiro recorte o casario desce para a sela; no outro, a empena fica à frente.
    houses = [
        (.205, 106, -.20, 6.3, 3.5), (.234, 76, -.78, 5.6, 3.6, True),
        (.251, 134, -1.8, 7.3, 3.2), (.260, 96, -1.4, 6.2, 3.1),
        (.277, 66, -.88, 6.2, 3.9, True), (.303, 91, .24, 5.4, 3.1),
        (.450, 84, -.72, 6.2, 3.4), (.470, 57, -.59, 5.8, 3.4, True),
        (.489, 105, .70, 7.5, 4.4), (.500, 43, -.23, 6.8, 3.3, False, True),
        (.522, 67, -.63, 6.4, 3.3, True), (.552, 97, -.54, 5.6, 3.3),
    ]
    trees = [
        (.217, 29, -.12, 4.9, 2.05, True), (.286, 56, -.68, 3.15, 1.6),
        (.305, 34, -.3, 3.8, 1.65), (.195, 48, -.51, 3.5, 1.75),
        (.542, 27, -.15, 5.5, 2.45, True), (.455, 45, -.43, 3.85, 1.3),
        (.498, 64, -.52, 3.9, 1.55), (.565, 72, -.86, 4.8, 2.35),
        (.250, 24, -.32, .88, 1.65), (.278, 20, -.28, 1.16, 1.7),
        (.475, 22, -.24, 1.42, 1.65), (.515, 26, -.46, 1.32, 1.67),
        (.993, 42, -.40, 5.15, 3.45), (.008, 81, -.83, 3.6, 1.8),
    ]
    walls = [(.262, 31, -.46, 4.6, 1.10), (.494, 26, -.31, 4.3, 1.25),
             (.536, 36, -.42, 5.4, 1.11)]

    for center, count in ((.035, 6), (.103, 5), (.384, 4), (.664, 7), (.780, 6), (.916, 4)):
        for i in range(count):
            u = center + (i - (count - 1) / 2) * rng.uniform(.011, .017)
            houses.append((u, rng.uniform(79, 156), rng.uniform(-1.7, 1.0),
                           rng.uniform(4.7, 8.3), rng.uniform(2.9, 3.9), rng.random() < .12))
    for i in range(105):
        u = (i + rng.uniform(-.44, .44)) / 105
        in_view = min(abs(_wrapped_delta(u, p)) for p in (.25, .50)) < .061
        distance = rng.uniform(110, 220) if in_view else rng.uniform(29, 199)
        trees.append((u, distance, rng.uniform(-1.4, .4), rng.uniform(2.6, 6.1),
                      rng.uniform(1.1, 3.3), rng.random() < .22))

    objects = [(data[1], draw, data, index) for draw, group in
               ((_house, houses), (_tree, trees), (_wall, walls))
               for index, data in enumerate(group)]
    for _, draw, data, index in sorted(objects, key=lambda item: item[0], reverse=True):
        if draw is _tree:
            _consume_legacy_tree_rng(rng, data[-1])
            draw(images, wind, np.random.default_rng(43627 + index), *data)
        else:
            draw(images, wind, rng, *data)


def valley(size: int) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Retorna dia, entardecer e noite RGB sRGB (H×W×3) e peso de vento (H×W).

    Os quatro arrays são uint8, com H = W = size.

    U é cíclico e o horizonte geométrico fica em V=.5.
    """
    rng = np.random.default_rng(7829)
    sky = tuple(_Field(rng, size, x, y) for x, y in ((10, 8), (34, 17), (93, 33), (231, 88)))
    land = tuple(_Field(rng, size, x, y) for x, y in ((74, 26), (163, 61), (393, 149)))
    ticks = (np.arange(size, dtype=np.float32) + .5) / size
    layers = _terrain_profiles(rng, ticks)
    field_edge = .509 + .009 * _profile(ticks, (0, 1, -.3, .65, .5, -.45, .1, 1, .25, .7, 0))
    images = tuple(np.empty((size, size, 3), dtype=np.uint8) for _ in range(3))
    sunward = _sunward(ticks)
    for top in range(0, size, _STRIP):
        v = ticks[top:top + _STRIP, None]
        strips = _sky(sky, ticks, v)
        _land(strips, layers, land, field_edge, sunward, v, size)
        for image, strip in zip(images, strips):
            np.clip(strip, 0, 255, out=strip)
            np.rint(strip, out=strip)
            image[top:top + len(v)] = strip
    wind = np.zeros((size, size), dtype=np.uint8)
    _settlements(images, wind, rng)
    np.bitwise_and(wind, 254, out=wind)
    for top in range(0, size, _STRIP):
        strip = wind[top:top + _STRIP]
        strip[strip == 254] = 255
    return (*images, wind)
