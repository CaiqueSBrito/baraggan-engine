"""Detalhes de inspeção das faces superiores de coffee.glb e radiogram.glb."""
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont


_FONTS = Path(__file__).resolve().parents[1] / 'assets' / 'Fonts'
SERIF, SANS = _FONTS / 'DejaVuSerif-Bold.ttf', _FONTS / 'DejaVuSans.ttf'

# Origem e largura em oitavos do atlas glTF, altura local e quadrante novo.
_FACES = {
    'coffee.glb': ((4, 0, 4, .5055, 0, 0), (7, 5, 1, .552, 1, 0)),
    'radiogram.glb': ((5, 4, 1, .893, 0, 1), (4, 6, 1, .895, 1, 1)),
}


def remap(filename, vertices, base_y, scale):
    if filename not in _FACES:
        return
    uv = vertices[:, 6:8]
    for x, y, size, height, u, v in _FACES[filename]:
        local = (uv * 8 - (x, y)) / size
        face = ((vertices[:, 4] > .999) & (np.abs(vertices[:, 1] - base_y - scale*height) < .0001*scale + 1e-6)
                & np.all((local > 0) & (local < 1), axis=1))
        # Preservar a margem do atlas original e as UVs das laterais.
        uv[face] = (local[face] + (u, v)) * .5
        vertices[face, 8:10] = (2, 1)


def _label(draw, x, y, r):
    def ring(radius, color, width):
        draw.ellipse((x-radius, y-radius, x+radius, y+radius), outline=color, width=width)
    red, gold = '#a33324', '#f8ce89'
    draw.ellipse((x-r, y-r, x+r, y+r), fill=red)
    ring(int(r*.93), gold, max(1, r//60))
    ring(int(r*.86), gold, max(1, r//145))
    draw.text((x, y-.42*r), 'SONORA', font=ImageFont.truetype(SERIF, int(.26*r)),
              fill=gold, anchor='mm')
    draw.text((x, y+.42*r), '33  /  LADO A', font=ImageFont.truetype(SANS, int(.14*r)),
              fill=gold, anchor='mm')
    ring(int(.24*r), '#772419', max(1, r//60))
    draw.ellipse((x-.06*r, y-.06*r, x+.06*r, y+.06*r), fill='#241713')


def atlas():
    # Capa Sonora de tools/venn/coffee.py, agora com o selo da própria vitrola.
    page = Image.new('RGB', (512, 512), '#e4cd9e')
    ink = ImageDraw.Draw(page)
    ink.rectangle((22, 22, 489, 489), outline='#613628', width=4)
    ink.text((38, 29), 'SONORA', font=ImageFont.truetype(SERIF, 78), fill='#862e25')
    ink.text((44, 132), 'DISCOS  /  RÁDIO  /  CULTURA', font=ImageFont.truetype(SANS, 24), fill='#312626')
    ink.rectangle((45, 172, 76, 462), fill='#a33324')
    for r in range(139, 46, -7):
        ink.ellipse((290-r, 320-r, 290+r, 320+r), fill='#272329', outline='#695047', width=2)
    _label(ink, 290, 320, 48)
    label = Image.new('RGB', page.size, '#a33324')
    _label(ImageDraw.Draw(label), 256, 256, 244)

    rng = np.random.default_rng(173)
    base = np.empty((1024, 1024, 4), dtype=np.uint8)
    normal = np.empty_like(base)
    normal[:] = (128, 128, 255, 0)
    for image, region in ((page, base[:512, :512]), (label, base[512:, 512:])):
        fiber = rng.normal(0, 3.5, (512, 512))
        region[..., :3] = np.clip(np.asarray(image) + fiber[..., None], 0, 255)
        region[..., 3] = 175 + fiber * 2

    axis = (np.arange(512, dtype=np.float32) - 255.5) / 244
    x, y = np.meshgrid(axis, axis)
    r = np.hypot(x, y)
    # Sulcos agrupados em faixas, separados por intervalos mais polidos.
    band = np.clip((np.abs(np.sin(24*r)) - .1) * 9, 0, 1) * (r < .97)
    groove = np.sin(422*r) * band
    vinyl = base[512:, :512]
    vinyl[..., :3] = (26, 24, 28) + (4*groove + 6*band)[..., None]
    vinyl[..., 3] = 46 + 28*band + 11*groove
    normal[512:, :512, :2] = 128 + (9 * groove / r)[..., None] * np.stack((x, y), axis=-1)

    # Menisco, restos de espuma e pequenas bolhas presas à borda da xícara.
    edge = np.exp(-((r - .966) * 26)**2)
    crema = np.exp(-((r - .91 + .023*np.sin(19*x + 8*y)) * 17)**2) * (.55 + .43*np.sin(12*y + 4*x))
    for a, radius in zip(rng.uniform(0, 6.283, 67), rng.uniform(.004, .032, 67)):
        cx, cy = round(256 + 222*np.cos(a)), round(256 + 222*np.sin(a))
        area = np.s_[cy-10:cy+10, cx-10:cx+10]
        d = np.hypot(x[area]-x[cy, cx], y[area]-y[cy, cx])
        crema[area] += np.exp(-((d-radius)*355)**2)
    cup = base[:512, 512:]
    cup[..., :3] = (39, 19, 12) + np.minimum(1, crema + .28*edge)[..., None] * (126, 84, 45)
    cup[..., 3] = 23 + 53*np.minimum(1, crema)
    normal[:512, 512:, :2] = 128 - (27 * edge)[..., None] * np.stack((x, y), axis=-1)
    return base, normal
