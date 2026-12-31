import math
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter


_EYE = 1.54  # Altura da âncora panorâmica em shaders/lighting.frag.slang.
_VERTICAL = math.radians(105)
_STRIP = 48
_AA = 3
_SUN_U = .5 + math.atan2(-1, -.24) / math.tau
_SUN_ELEVATION = math.atan2(.198, math.hypot(1, .24))
HDR_SKY = Path(__file__).resolve().parents[1] / 'assets/Source/Superficies/kloofendal_48d.npz'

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


def _day_sky(width, height):
    # O panorama preserva a projeção do vale até 15° e acomoda o zênite acima dela.
    with np.load(HDR_SKY) as data:
        sky = data['sky']
    h, w, _ = sky.shape
    sy, sx = np.unravel_index(sky[..., 1].argmax(), (h, w))
    azimuth = .5 + math.atan2(-1, -.36) / math.tau
    altitude = math.atan2(.49, math.hypot(1, .36))
    sky = np.roll(sky, round(azimuth*w - .5) - sx, axis=1)
    angle = (.5 - (np.arange(height//2) + .5) / height) * 105
    angle += np.maximum(angle - 15, 0)
    y = np.interp(angle, [0, math.degrees(altitude), 90], [h-1, sy, 0])
    # Comprimir os destaques para o atlas sRGB. O disco é desenhado na direção da luz.
    sky /= 1.65 + sky
    rgb = np.empty((height//2, width, 3), dtype=np.uint8)
    for c in range(3):
        channel = Image.fromarray(sky[..., c]).resize((width, h), Image.Resampling.BILINEAR)
        rows = np.asarray(channel)
        lo = y.astype(int)
        values = _lerp(rows[lo], rows[np.minimum(lo+1, h-1)], (y-lo).astype(np.float32)[:, None])
        rgb[..., c] = np.rint(255 * (1.055 * values ** (1/2.4) - .055)).clip(0,255)
    return rgb


def _sky(fields, u, v, rgb):
    broad, billows, ribs, fine = fields
    drift = .021 * broad.sample(v) + .011 * billows.sample(v)
    horizontal = v + drift
    bank = broad.sample(horizontal)
    clouds = billows.sample(horizontal * .92 + .029 * bank)
    filaments = ribs.sample(horizontal + .008 * clouds)
    grain = fine.sample(v)
    deck = _smooth(.77 + .60 * bank + .34 * clouds + .20 * filaments
                   - .31 * np.exp(-((horizontal - .448) / .054) ** 2))
    horizon = _smooth(v / .54)
    light = 8 * bank + 8 * clouds + 5 * filaments + 2 * grain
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


def _land(strips, layers, fields, field_edge, sunward, u, v, size):
    rgb, dusk, night = strips
    rolling, small, grain = (field.sample(v) for field in fields)
    canopy_cover = _smooth(.48 + .69 * rolling + .38 * small)
    # O contraste se perde do alto das copas ao fundo úmido do vale, em distâncias distintas.
    for i, (edge, folds, canopy, fog, air) in enumerate(layers):
        below = v - edge
        opacity = _smooth(below * (size / (2.25 - .35 * i)) + .5)
        pooling = _smooth((below + .009 + .008 * rolling - .003 * folds) / (.065 + .004 * i))
        pooling = np.clip(_lerp(air, .92, pooling) + .09 * rolling, 0, 1)
        # Dobras largas e manchas de mata de bordas partidas; o grão some primeiro na serra.
        cover = (canopy_cover - .45) * (3 + 15 * (1 - air))
        relief = (4 + 1.2 * i) * rolling + (1 + 2 * i) * small + (.4 + 1.1 * i) * grain
        relief += (5 + 2 * i) * np.clip(folds, -1, 1) * (1 - pooling)
        day_relief = (cover + relief) * (1 - .66 * pooling)
        for c in range(3):
            color = (_lerp(canopy[c], fog[c], pooling) + day_relief
                     + (0, 3, -2)[c] * canopy_cover * (1 - pooling))
            rgb[..., c] += (color - rgb[..., c]) * opacity
        # A mesma bruma recebe luz rasante só perto do azimute do sol.
        warmth = sunward * (.63 + .37 * pooling)
        dusk_relief = day_relief + 3 * sunward * np.clip(folds, -1, 1)
        night_relief = (cover * .63 + relief) * (1.02 - .65 * pooling)
        dusk_canopy, dusk_fog = _DUSK_LAND[i]
        night_canopy, night_fog = _NIGHT_LAND[i]
        for c, warm in enumerate((40, 21, 5)):
            color = _lerp(dusk_canopy[c], dusk_fog[c], pooling) + dusk_relief + warmth * warm
            dusk[..., c] += (color - dusk[..., c]) * opacity
            color = _lerp(night_canopy[c], night_fog[c], pooling) + night_relief
            night[..., c] += (color - night[..., c]) * opacity

    # A textura do chão acompanha a profundidade; pequenas manchas desaparecem ao longe.
    depression = np.maximum((v - .5) * _VERTICAL, .001)
    distance = _EYE / np.tan(depression)
    ground_v = np.clip(.88 - .17 * np.log1p(distance / 2), 0, 1)
    patches = fields[0].sample(ground_v + .038 * rolling)
    stems = fields[1].sample(ground_v + .026 * patches)
    speckles = fields[2].sample(ground_v)
    detail = 1 / (1 + (distance / 34) ** 2)
    opacity = _smooth((v - field_edge + .006 * rolling + .002 * small) / .042)
    haze = _smooth(distance / 112)
    grass = _smooth(.52 + .67 * patches + (.16 + .28 * detail) * stems)
    mottling = 10 * patches + detail * (8 * stems + 5 * speckles)

    # Caminhos de terra variam de largura e se perdem tanto no capim quanto na bruma.
    bend = _smooth((distance - 10) / 88)
    width = (1.25 + .33 * stems) / (math.tau * np.maximum(distance, 8))
    track = np.zeros_like(patches)
    for start, end, curve in ((.218, .278, -.020), (.466, .514, .016), (.845, .934, .025)):
        center = _lerp(start, end, bend) + curve * bend * (1 - bend) * 4
        delta = np.abs(_wrapped_delta(u, center + .0019 * patches))
        track = np.maximum(track, 1 - _smooth((delta / width - .45) / .95))
    track *= _smooth((distance - 8) / 16) * (1 - _smooth((distance - 67) / 94))
    track *= .76 + .21 * stems

    for c, (soil, leaf, vapor, tread) in enumerate((
            (79, 48, 108, 103), (73, 70, 120, 93), (59, 47, 112, 76))):
        color = _lerp(_lerp(soil, leaf, grass), tread, track) + mottling
        color = _lerp(color, vapor, haze * .79)
        rgb[..., c] += (color - rgb[..., c]) * opacity
    for c, (soil, leaf, vapor, warm, tread) in enumerate((
            (63, 40, 95, 27, 87), (57, 57, 106, 13, 75), (52, 47, 113, 3, 67))):
        color = _lerp(_lerp(soil, leaf, grass), tread, track) + mottling * .82
        color = _lerp(color, vapor + sunward * warm, haze * .79)
        dusk[..., c] += (color - dusk[..., c]) * opacity
    for c, (soil, leaf, vapor, tread) in enumerate((
            (43, 30, 64, 54), (53, 52, 80, 63), (56, 52, 85, 64))):
        color = _lerp(_lerp(soil, leaf, grass), tread, track) + mottling * .70
        color = _lerp(color, vapor, haze * .79)
        night[..., c] += (color - night[..., c]) * opacity


def _tone(color, distance, offset=0):
    air = .10 + .55 * (1 - math.exp(-distance / 95))
    return tuple(round(_lerp(c + offset, fog, air)) for c, fog in zip(color, (119, 134, 137)))


class _Patch:
    def __init__(self, shape, bounds, moving=False):
        self.height, self.width = shape
        pad = 5 if moving else 2
        self.x = math.floor(min(p[0] for p in bounds) * self.width) - pad
        self.y = math.floor(min(p[1] for p in bounds) * self.height) - pad
        width = math.ceil(max(p[0] for p in bounds) * self.width) - self.x + pad + 1
        height = math.ceil(max(p[1] for p in bounds) * self.height) - self.y + pad + 1
        self.image = Image.new('RGBA', (width * _AA, height * _AA))
        self.draw = ImageDraw.Draw(self.image)
        self.emission = None
        self.emit = None
        self.flex = Image.new('L', self.image.size) if moving else None
        self.flex_draw = None if self.flex is None else ImageDraw.Draw(self.flex)

    def _point(self, p):
        return (_AA * (p[0] * self.width - self.x), _AA * (p[1] * self.height - self.y))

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
        width = max(1, round(width * self.height * _AA))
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
        top, bottom = max(self.y, 0), min(self.y + h, self.height)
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
            x = (self.x + start) % self.width
            count = min(w - start, self.width - x)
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


def _house(images, wind, rng, u, distance, grade, width, height, style, lit=False, tank=False):
    length = width * rng.uniform(.56, .97)
    yaw = -.47 if tank else rng.uniform(-1.15, 1.08)
    cos, sin = math.cos(yaw), math.sin(yaw)

    def project(p):
        x, y, z = p
        return _project(u, distance, x * cos - z * sin, y + grade, z * cos + x * sin)

    x, z = width / 2, length / 2
    shed = style == 'shed'
    gable = style == 'gable'
    rise = height * (rng.uniform(.18, .39) if shed else rng.uniform(.30, .64))
    apex = height + rise
    crest = rng.uniform(-.24, .23) * z
    over = rng.uniform(.17, .39)
    walls = ((-x, -z), (x, -z), (x, z), (-x, z))

    def eave(yz):
        return height + rise * (yz + z) / length if shed else height

    eaves = tuple((a + math.copysign(over, a), eave(b + math.copysign(over, b)),
                  b + math.copysign(over, b)) for a, b in walls)
    ridge_x = x + over if gable else x * rng.uniform(.24, .69)
    lo, hi = (-ridge_x, apex, crest), (ridge_x, apex, crest)
    if shed:
        roofs = ((0, eaves),)
    else:
        roofs = [(0, (eaves[0], eaves[1], hi, lo)), (2, (eaves[2], eaves[3], lo, hi))]
        if not gable:
            roofs += [(1, (eaves[1], eaves[2], hi, hi)), (3, (eaves[3], eaves[0], lo, lo))]
    bounds = [project(p) for p in eaves]
    if not shed:
        bounds.extend((project(lo), project(hi)))
    bounds.extend(project((a, 0, b)) for a, b in walls)
    if tank:
        bounds.extend(project((a * .7, apex + 1.15, z * .46)) for a in (-x, x))
    patch = _Patch(wind.shape, bounds)
    night_lit = tank or (lit and min(abs(_wrapped_delta(u, p)) for p in (.25, .50)) < .061)
    wall = ((138, 126, 103), (151, 145, 128), (97, 109, 98),
            (116, 98, 79), (124, 119, 110), (114, 104, 90))[rng.integers(6)]
    roof_colors = ((115, 76, 62), (88, 81, 74), (135, 95, 73), (92, 102, 96))
    roof_color = roof_colors[rng.integers(4) if shed else rng.integers(3)]
    shadow = _tone((49, 47, 44), distance)
    sun = math.tau * (_SUN_U - u) + yaw
    side_light = (-math.cos(sun), math.sin(sun), math.cos(sun), -math.sin(sun))
    detail = math.exp(-distance / 132)
    layout = rng.integers(3)

    for i, light in enumerate(side_light):
        a, b = walls[i]
        c, d = walls[(i + 1) % 4]
        face = ((a, 0, b), (c, 0, d), (c, height, d), (a, height, b))
        outline = (face[0], face[1], (c, eave(d), d), (a, eave(b), b))
        points = [project(p) for p in outline]
        if not _visible(points):
            continue
        shade = -17 + 27 * max(light, 0)
        if gable and i in (1, 3):
            points.insert(3, project((a, apex, crest)))
        patch.polygon(points, _tone(wall, distance, shade))

        def panel(x0, y0, x1, y1, color, emission=0):
            patch.polygon([project(_quad(face, s, t)) for s, t in
                           ((x0, y0), (x1, y0), (x1, y1), (x0, y1))], color, emission)

        # A umidade sobe irregularmente; o escurecimento mais forte fica junto ao chão.
        damp = [(0, 0), (1, 0)] + [(s / 8, rng.uniform(.035, .17)) for s in range(8, -1, -1)]
        patch.polygon([project(_quad(face, s, t)) for s, t in damp],
                      _tone(wall, distance, shade - 29 * detail))
        if not shed:
            panel(0, .90, 1, 1, _tone(wall, distance, shade - 15 * detail))
        for _ in range(5):
            s = rng.uniform(.04, .91)
            t = rng.uniform(.07, .18)
            panel(s, t, s + rng.uniform(.025, .082), t + rng.uniform(.08, .29),
                  _tone(wall, distance, shade - rng.uniform(3, 17) * detail))

        if i in (1, 3):
            windows = ((.37, .45, .24, .18),) if layout != 2 else ((.22, .36, .10, .31),)
            if gable and layout == 1:
                center = project((a, height + rise * .38, crest))
                ru = .17 / (math.tau * distance)
                rv = .19 / (_VERTICAL * distance)
                patch.ellipse((center[0] - ru, center[1] - rv), (center[0] + ru, center[1] + rv), shadow)
        else:
            door = (.13, .66, .37)[layout]
            panel(door, 0, door + (.24 if shed else .16), .68 if shed else .63,
                  _tone((75, 60, 46), distance, shade))
            windows = (((.58, .43, .19, .26), (.82, .49, .11, .19)),
                       ((.16, .47, .32, .21),),
                       ((.13, .43, .13, .28), (.73, .43, .16, .28)))[layout]
        for j, (s, t, w, h) in enumerate(windows):
            t += rng.uniform(-.045, .045)
            panel(s-.018, t-.028, s+w+.018, t+h+.023, _tone(wall, distance, shade - 28))
            warm = lit and j == 0 and i == 0
            lamp = night_lit and j == 0 and (i == 0 or tank)
            inner = _tone((228, 155, 82) if warm else (53, 62, 59), distance * (.32 if warm else 1))
            panel(s, t, s+w, t+h, inner, 174 if lamp else 0)
            if w > .15:
                panel(s+w*.55, t, s+w*.64, t+h, shadow)
            if warm:
                panel(s+w*.11, t+h*.18, s+w*.36, t+h*.78, _tone((249, 198, 119), distance * .33),
                      236 if lamp else 0)

    ridge_visible = False
    for i, roof in roofs:
        points = [project(p) for p in roof]
        if not _visible(points):
            continue
        ridge_visible = True
        shade = -12 + 21 * max(side_light[i], 0)
        patch.polygon(points, _tone(roof_color, distance, shade))
        # Manchas largas sobrevivem aos mips; fiadas só onde a face tem cobertura.
        for _ in range(7):
            s, t = rng.uniform(.02, .76, 2)
            w, h = rng.uniform(.10, .22), rng.uniform(.07, .22)
            corners = ((s, t), (s+w, t+.02), (s+w*.81, t+h), (s+w*.14, t+h*.8))
            patch.polygon([project(_quad(roof, a, b)) for a, b in corners],
                          _tone(roof_color, distance, shade + rng.uniform(-25, 19) * detail))
        span = patch.height * max(abs(points[3][1] - points[0][1]), abs(points[2][1] - points[1][1]))
        courses = min(12, int(span / 1.3))
        for row in range(1, courses):
            t = row / courses
            patch.line([project(_quad(roof, s, t)) for s in (0, 1)],
                       _tone(roof_color, distance, shade - 11 * detail), .065 / (distance * _VERTICAL))
        patch.line(points[:2], _tone(roof_color, distance, shade - 27), .10 / (distance * _VERTICAL))
    if ridge_visible and not shed:
        patch.line([project(lo), project(hi)], _tone(roof_color, distance, 6), .12 / (distance * _VERTICAL))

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
    narrow = spread / height < .37
    lobes = (4 if sparse else 6) if distance < 93 else (2 if sparse else 4)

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
        rx = spread * fullness * rng.uniform(.16, .26 if narrow else .35)
        ry = height * fullness * rng.uniform(.053 if narrow else .032, .127 if narrow else .089)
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
        for _ in range(lobes):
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
    patch = _Patch(wind.shape, bounds, moving=True)
    for _, points, color, flex in sorted(shapes, key=lambda shape: shape[0], reverse=True):
        patch.polygon(points, color, flex=flex)
    patch.paste(images, wind, u)


def _contact(images, u, distance, grade, width, strength):
    # Sombra de contato macia antes do casario e das copas; não grava no alfa de vento.
    rows, cols = images[0].shape[:2]
    _, v = _project(u, distance, 0, grade, 0)
    ru = width / (math.tau * distance)
    _, far_v = _project(u, distance, 0, grade, width * .69)
    rv = max(v - far_v, .85 / rows)
    x0, x1 = math.ceil((u - ru) * cols - .5), math.floor((u + ru) * cols - .5)
    y0 = max(0, math.ceil((v - rv) * rows - .5))
    y1 = min(rows - 1, math.floor((v + rv) * rows - .5))
    if x0 > x1 or y0 > y1:
        return
    xs, ys = np.arange(x0, x1 + 1), np.arange(y0, y1 + 1)
    dx = ((xs + .5) / cols - u) / ru
    dy = ((ys + .5) / rows - v) / rv
    falloff = _smooth(1 - dx**2 - dy[:, None]**2)
    region = np.ix_(ys, xs % cols)
    strength *= math.exp(-distance / 135)
    for image, light in zip(images, (1, .86, .71)):
        image[region] = np.rint(image[region] * (1 - light * strength * falloff[..., None]))


def _scrub(images, wind, rng, u, distance, grade, width, height):
    # Touceiras de bases desencontradas, com miolo escuro e pontas móveis.
    fronds = []
    leaf = ((58, 71, 50), (70, 78, 52), (46, 61, 48), (73, 73, 52))[rng.integers(4)]
    for i in range(rng.integers(5, 10)):
        x, z = width * rng.uniform(-.52, .52), width * rng.uniform(-.44, .44)
        w, h = width * rng.uniform(.11, .28), height * rng.uniform(.38, 1.12)
        tilt = w * rng.uniform(-1.2, 1.2)
        outline = ((-w*.46, 0), (-w, h*.49), (tilt-w*.39, h*.87), (tilt, h),
                   (tilt+w*.57, h*.78), (w, h*.41), (w*.48, 0))
        points = [_project(u, distance, x + a, grade + b, z) for a, b in outline]
        fronds.append((z, i, points, _tone(leaf, distance + z, rng.uniform(-17, 12))))
    patch = _Patch(wind.shape, [p for _, _, points, _ in fronds for p in points], moving=True)
    for _, i, points, color in sorted(fronds, reverse=True):
        patch.polygon(points, color, flex=144 + (19 * i) % 89)
    patch.paste(images, wind, u)


def _wall(images, wind, rng, u, distance, grade, length, height):
    turn = rng.uniform(-.64, .36)

    def at(f, y):
        x = length * (f - .5)
        return _project(u, distance, x, grade + y, x * turn)

    top = height * rng.uniform(.89, 1.04)
    points = [at(f, y) for f, y in ((0, 0), (1, .02), (1, top), (0, height))]
    patch = _Patch(wind.shape, points)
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
    # Pequenos núcleos em cotas diferentes, com vazios entre eles.
    houses = [
        (.200, 130, .12, 5.4, 2.7, 'hip'),
        (.230, 72, -.94, 7.4, 4.1, 'gable', True),
        (.244, 61, -.91, 3.7, 1.95, 'shed'),
        (.259, 105, -1.70, 6.1, 2.7, 'hip'),
        (.284, 58, -.56, 5.1, 3.7, 'gable', True),
        (.303, 116, .48, 8.0, 3.0, 'hip'),
        (.447, 118, .78, 7.9, 2.8, 'hip'),
        (.469, 66, -.99, 5.0, 2.4, 'shed', True),
        (.487, 83, .27, 4.8, 4.0, 'gable'),
        (.500, 43, -.23, 6.8, 3.3, 'gable', False, True),
        (.516, 55, -.92, 4.2, 2.15, 'shed'),
        (.545, 102, .14, 7.8, 3.7, 'hip', True),
    ]
    trees = [
        (.217, 31, -.31, 4.5, 1.41, True), (.265, 71, -.77, 3.6, 2.34),
        (.306, 38, -.3, 3.0, 2.01), (.196, 48, -.51, 3.5, 1.75),
        (.540, 29, -.35, 4.65, 2.62, True), (.455, 45, -.43, 3.85, 1.3),
        (.479, 62, -.52, 3.9, 1.55), (.555, 71, -.86, 4.8, 2.35),
        (.993, 42, -.40, 5.15, 3.45), (.008, 81, -.83, 3.6, 1.8),
    ]
    walls = [(.257, 47, -.72, 5.5, .70), (.492, 34, -.35, 4.9, .79),
             (.530, 50, -.77, 6.1, .91)]
    scrub = [(.250, 24, -.32, 2.85, .81), (.278, 20, -.28, 2.4, 1.16),
             (.475, 22, -.24, 2.3, .98), (.515, 26, -.46, 2.8, 1.45)]
    for center, distance, grade, count in (
            (.202, 43, -.51, 5), (.240, 55, -.82, 7), (.274, 69, -1.08, 5),
            (.300, 33, -.68, 4), (.466, 57, -.87, 6), (.499, 40, -.24, 5),
            (.517, 48, -.91, 7), (.545, 32, -.66, 5), (.995, 51, -.58, 7)):
        for _ in range(count):
            scrub.append((center + rng.normal(0, .009), distance + rng.uniform(-7.5, 6),
                          grade + rng.uniform(-.30, .18), rng.uniform(.85, 3.75),
                          rng.uniform(.48, 1.71)))

    for center, count in ((.035, 6), (.103, 5), (.384, 4), (.664, 7), (.780, 6), (.916, 4)):
        for i in range(count):
            u = center + (i - (count - 1) / 2) * rng.uniform(.009, .020)
            style = rng.choice(('gable', 'hip', 'shed'))
            houses.append((u, rng.uniform(75, 165), rng.uniform(-1.9, 1.3),
                           rng.uniform(3.8, 8.6), rng.uniform(2.05, 4.5), style, rng.random() < .12))
    for _ in range(19):
        center = rng.random()
        for _ in range(rng.integers(3, 9)):
            u = center + rng.normal(0, .018)
            in_view = min(abs(_wrapped_delta(u, p)) for p in (.25, .50)) < .061
            distance = rng.uniform(95, 218) if in_view else rng.uniform(28, 200)
            trees.append((u, distance, rng.uniform(-1.4, .45), rng.uniform(2.4, 6.5),
                          rng.uniform(1.0, 3.65), rng.random() < .25))

    objects = [(data[1], draw, data, seed + index)
               for draw, group, seed in ((_house, houses, 61482), (_tree, trees, 43627),
                                         (_wall, walls, 73281), (_scrub, scrub, 28263))
               for index, data in enumerate(group)]
    ordered = sorted(objects, key=lambda item: item[0], reverse=True)
    for _, draw, data, _ in ordered:
        u, distance, grade = data[:3]
        if draw is _house or draw is _wall or draw is _scrub:
            _contact(images, u, distance, grade, data[3] * .76, .29 if draw is _scrub else .43)
        elif distance < 110:
            _contact(images, u, distance, grade, data[4] * .69, .28)
    for _, draw, data, seed in ordered:
        draw(images, wind, np.random.default_rng(seed), *data)


def valley(width: int, height: int, village: bool = True) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Dia, entardecer e noite sRGB e peso de vento. U cíclico; horizonte em V=.5.

    `village`: casas, árvores e muros pintados a até 220 m. Com um mundo em volta, esse trecho já tem relevo e
    casas de verdade, e as copas pintadas sobrariam no horizonte.
    """
    rng = np.random.default_rng(7829)
    sky = tuple(_Field(rng, width, x, y) for x, y in ((10, 8), (34, 17), (93, 33), (231, 88)))
    land = tuple(_Field(rng, width, x, y) for x, y in ((74, 26), (163, 61), (393, 149)))
    ticks = (np.arange(width, dtype=np.float32) + .5) / width
    rows = (np.arange(height, dtype=np.float32) + .5) / height
    layers = _terrain_profiles(rng, ticks)
    field_edge = .509 + .009 * _profile(ticks, (0, 1, -.3, .65, .5, -.45, .1, 1, .25, .7, 0))
    images = tuple(np.empty((height, width, 3), dtype=np.uint8) for _ in range(3))
    sunward = _sunward(ticks)
    daylight = _day_sky(width, height)
    for top in range(0, height, _STRIP):
        v = rows[top:top + _STRIP, None]
        rgb = daylight[np.minimum(np.arange(top, top+len(v)), len(daylight)-1)].astype(np.float32)
        strips = _sky(sky, ticks, v, rgb)
        _land(strips, layers, land, field_edge, sunward, ticks, v, height)
        for image, strip in zip(images, strips):
            np.clip(strip, 0, 255, out=strip)
            np.rint(strip, out=strip)
            image[top:top + len(v)] = strip
    wind = np.zeros((height, width), dtype=np.uint8)
    if village:
        _settlements(images, wind, rng)
    np.bitwise_and(wind, 254, out=wind)
    for top in range(0, height, _STRIP):
        strip = wind[top:top + _STRIP]
        strip[strip == 254] = 255
    return (*images, wind)
