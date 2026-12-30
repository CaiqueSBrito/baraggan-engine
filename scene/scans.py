import hashlib
import json
from pathlib import Path

import numpy as np
from PIL import Image


ROOT = Path(__file__).resolve().parents[1] / 'assets' / 'Source' / 'Superficies'
_LUMA = np.array([.2126, .7152, .0722], dtype=np.float32)
_EXT = {'cor': 'jpg', 'normal': 'png', 'rugosidade': 'jpg', 'oclusao': 'jpg'}
_MODE = {'cor': 'RGB', 'normal': 'RGB', 'rugosidade': 'L', 'oclusao': 'L'}


def resolve(materials, scans):
    """Troca o nome de escaneamento de cada material pelo dict correspondente."""
    resolved = {}
    for name, material in materials.items():
        key = material.get('scan')
        if key is None:
            resolved[name] = material
            continue
        if key not in scans:
            known = ', '.join(sorted(scans))
            raise ValueError(f'material {name!r}: escaneamento {key!r} desconhecido; use um de: {known}')
        resolved[name] = material | {'scan': scans[key]}
    return resolved


def _scan(material):
    scan = material.get('scan')
    if not isinstance(scan, dict):
        raise TypeError('material sem escaneamento resolvido: chame resolve() antes')
    return scan


def files(material):
    scan = _scan(material)
    return [ROOT / f"{scan['file']}_{name}.{ext}" for name, ext in _EXT.items()]


def digest(scan):
    """Impressão digital do escaneamento: os parâmetros e os quatro arquivos."""
    h = hashlib.sha256(json.dumps(scan, sort_keys=True).encode())
    for name, ext in _EXT.items():
        h.update((ROOT / f"{scan['file']}_{name}.{ext}").read_bytes())
    return h.hexdigest()


def _map(scan, name, size):
    image = Image.open(ROOT / f"{scan['file']}_{name}.{_EXT[name]}").convert(_MODE[name])
    if image.size != (size, size):
        image = image.resize((size, size), Image.Resampling.LANCZOS)
    return np.asarray(image, dtype=np.float32) / 255


def _srgb_to_linear(values):
    return np.where(values <= .04045, values / 12.92, ((values + .055) / 1.055) ** 2.4)


def _smoothstep(lo, hi, values):
    t = np.clip((values - lo) / (hi - lo), 0, 1)
    return t * t * (3 - 2 * t)


def _bare(color, lin, ao, m):
    """Madeira nua apagada: luminância do escaneamento tingida por `color` (sRGB), com 25% da croma."""
    w = m[..., 0]
    area = max(w.sum(), 1e-6)
    lum = lin @ _LUMA
    mean = (w * lum).sum() / area
    chroma = lin - lum[..., None]
    chroma -= (w[..., None] * chroma).sum(axis=(0, 1)) / area
    occ = .35 + .65 * ao[..., 0]
    occ /= (w * occ).sum() / area
    shade = (lum[..., None] / mean + .25 * chroma / mean) * occ[..., None]
    return _srgb_to_linear(np.asarray(color, dtype=np.float32) / 255) * shade


def surface(material, size):
    """Devolve (rgb linear, rugosidade, normal unitária) do escaneamento do material."""
    scan = _scan(material)
    lin = _srgb_to_linear(_map(scan, 'cor', size))
    ao = _map(scan, 'oclusao', size)[..., None]
    rough_src = _map(scan, 'rugosidade', size)
    normal_src = 2 * _map(scan, 'normal', size) - 1
    if scan.get('opengl'):
        normal_src[..., 1] *= -1  # V cresce para baixo no atlas.

    # Tingimento: a cor do material entra pela média, o escaneamento dá a variação.
    mean = lin.mean(axis=(0, 1))
    ratio = lin / mean
    lum = (ratio @ _LUMA)[..., None]
    hue = scan.get('hue', 1.)
    tone = np.maximum(lum + hue * (ratio - lum), 0)
    shape = tone ** scan.get('contrast', 1.) * (.35 + .65 * ao)
    shape /= shape.mean(axis=(0, 1))
    color = _srgb_to_linear(np.asarray(material['color'], dtype=np.float32) / 255)
    rgb = shape * color
    rough = material['roughness'] + .9 * (rough_src - rough_src.mean())

    if scan.get('bare'):
        # Tábua pintada lascada: a croma do escaneamento marca a madeira nua.
        chroma = (lin[..., 0] - lin[..., 2]) / lin.sum(axis=-1)
        m = _smoothstep(.07, .15, chroma - np.median(chroma))[..., None]
        rgb = rgb * (1 - m) + _bare(scan['bare'], lin, ao, m) * m
        rough = rough + .15 * m[..., 0]

    rough = np.clip(rough, .08, 1).astype(np.float32)

    # Inclinações do escaneamento, reescaladas por relief e normalizadas de novo.
    relief = scan.get('relief', 1.)
    slope = normal_src[..., :2] / np.maximum(normal_src[..., 2:], .1) * relief
    normal = np.concatenate([slope, np.ones_like(slope[..., :1])], axis=-1)
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
    return rgb.astype(np.float32), rough, normal.astype(np.float32)
