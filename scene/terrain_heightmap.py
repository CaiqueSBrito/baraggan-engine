"""Codec puro de mapas de alturas: bytes brutos <-> ndarray float32 em metros.

Saída sempre em [j, i]: j cresce em z (linha), i cresce em x (coluna).
"""
from math import isfinite

import numpy as np

from structure import Invalid

ENTITY = 'terrain'
ORIENTATIONS = ('+z', '-z')
FORMATS = {'f32le': np.dtype('<f4'), 'u16le': np.dtype('<u2')}
U16_LEVELS = 65535
REQUIRED = ('width', 'height', 'orientation', 'format', 'scale', 'range')


def _finite(value, field, problem, hint):
    # Converte número Python sem estourar float64; inteiro grande demais vira Invalid.
    if type(value) not in (int, float):
        raise Invalid(ENTITY, field, problem, hint)
    try:
        number = float(value)
    except OverflowError:
        raise Invalid(ENTITY, field, problem, hint) from None
    if not isfinite(number):
        raise Invalid(ENTITY, field, problem, hint)
    return number


def _spec(spec):
    # Valida o contrato completo antes de qualquer conversão; devolve (width, height, lo, hi).
    if not isinstance(spec, dict):
        raise Invalid(ENTITY, 'spec', 'formato inválido', 'Use um dict com ' + ', '.join(REQUIRED))
    extra = [str(key) for key in spec if key not in REQUIRED]
    if extra:
        raise Invalid(ENTITY, 'spec', 'campo desconhecido', 'Remova ' + ', '.join(extra))
    for field in REQUIRED:
        if field not in spec:
            raise Invalid(ENTITY, field, 'campo ausente', f'Inclua {field} no spec')
    width, height = spec['width'], spec['height']
    for field, value in (('width', width), ('height', height)):
        if type(value) is not int or value < 2:
            raise Invalid(ENTITY, field, 'amostras inválidas', 'Use inteiro maior ou igual a 2')
    if spec['orientation'] not in ORIENTATIONS:
        raise Invalid(ENTITY, 'orientation', 'orientação desconhecida', "Use '+z' ou '-z'")
    if not isinstance(spec['format'], str) or spec['format'] not in FORMATS:
        raise Invalid(ENTITY, 'format', 'formato desconhecido', "Use 'f32le' ou 'u16le'")
    scale = _finite(spec['scale'], 'scale', 'escala inválida', 'Use número finito positivo')
    if scale <= 0:
        raise Invalid(ENTITY, 'scale', 'escala inválida', 'Use número finito positivo')
    limits = spec['range']
    if not isinstance(limits, (tuple, list)) or len(limits) != 2:
        raise Invalid(ENTITY, 'range', 'intervalo inválido', 'Use [min, max] em metros')
    lo = _finite(limits[0], 'range', 'medida inválida', 'Use números finitos')
    hi = _finite(limits[1], 'range', 'medida inválida', 'Use números finitos')
    if not lo < hi:
        raise Invalid(ENTITY, 'range', 'intervalo não crescente', 'Use min menor que max')
    if not isfinite(hi - lo):
        raise Invalid(ENTITY, 'range', 'intervalo fora de float64', 'Use min e max com diferença finita')
    if spec['format'] == 'u16le' and not np.isclose(scale, (hi - lo) / U16_LEVELS, rtol=1e-7, atol=0):
        raise Invalid(ENTITY, 'scale', 'escala não casa com o intervalo',
                      f'Use scale = (max - min) / {U16_LEVELS}')
    return width, height, lo, hi


def _tolerances(lo, hi):
    # Arredondamento float32 de cada extremo; a folga de um extremo não vale para o outro.
    eps = np.finfo(np.float32).eps
    return eps * abs(lo), eps * abs(hi)


def decode(raw, spec):
    width, height, lo, hi = _spec(spec)
    dtype = FORMATS[spec['format']]
    expected = width * height * dtype.itemsize
    if memoryview(raw).nbytes != expected:
        raise Invalid(ENTITY, 'raw', 'tamanho bruto divergente',
                      f'Use {expected} bytes para {width}x{height} {spec["format"]}')
    values = np.frombuffer(raw, dtype=dtype).reshape((height, width))
    if spec['format'] == 'u16le':
        step = (hi - lo) / U16_LEVELS
        heights = lo + values.astype(np.float64) * step
        heights = np.where(values == U16_LEVELS, hi, heights)
    else:
        if not np.isfinite(values).all():
            raise Invalid(ENTITY, 'raw', 'amostra não finita', 'Remova NaN e infinitos do mapa')
        heights = values.astype(np.float64) * float(spec['scale'])
    tol_lo, tol_hi = _tolerances(lo, hi)
    if heights.min() < lo - tol_lo or heights.max() > hi + tol_hi:
        raise Invalid(ENTITY, 'raw', 'amostra fora do intervalo', 'Corrija o mapa ou o range do spec')
    with np.errstate(over='ignore', invalid='ignore'):
        heights = np.clip(heights, lo, hi).astype(np.float32)
    if not np.isfinite(heights).all():
        raise Invalid(ENTITY, 'raw', 'altura não representável em float32', 'Reduza o intervalo do spec')
    if spec['orientation'] == '-z':
        heights = heights[::-1]
    return np.ascontiguousarray(heights)


def encode(heights, spec):
    width, height, lo, hi = _spec(spec)
    arr = np.asarray(heights)
    if arr.dtype == np.bool_ or not (np.issubdtype(arr.dtype, np.integer)
                                     or np.issubdtype(arr.dtype, np.floating)):
        raise Invalid(ENTITY, 'heights', 'tipo numérico inválido', 'Use array float32 em metros, sem bool')
    if arr.shape != (height, width):
        raise Invalid(ENTITY, 'heights', 'forma divergente', f'Use array de forma ({height}, {width})')
    arr = arr.astype(np.float64)
    if not np.isfinite(arr).all():
        raise Invalid(ENTITY, 'heights', 'amostra não finita', 'Remova NaN e infinitos do mapa')
    tol_lo, tol_hi = _tolerances(lo, hi)
    if arr.min() < lo - tol_lo or arr.max() > hi + tol_hi:
        raise Invalid(ENTITY, 'heights', 'amostra fora do intervalo', 'Ajuste as alturas ou o range do spec')
    arr = np.clip(arr, lo, hi)
    if spec['orientation'] == '-z':
        arr = arr[::-1]
    if spec['format'] == 'u16le':
        step = (hi - lo) / U16_LEVELS
        levels = np.clip(np.rint((arr - lo) / step), 0, U16_LEVELS)
        levels = np.where(arr == hi, U16_LEVELS, levels)
        return levels.astype(FORMATS['u16le']).tobytes()
    with np.errstate(over='ignore', invalid='ignore'):
        if not np.isfinite(arr.astype(FORMATS['f32le'])).all():
            raise Invalid(ENTITY, 'heights', 'float32 não representável', 'Reduza o intervalo das alturas')
        stored = (arr / float(spec['scale'])).astype(FORMATS['f32le'])
    if not np.isfinite(stored).all():
        raise Invalid(ENTITY, 'heights', 'float32 não representável', 'Reduza a escala ou o intervalo')
    return stored.tobytes()


def precision(spec):
    _, _, lo, hi = _spec(spec)
    if spec['format'] == 'u16le':
        return float(spec['scale'])
    if float(spec['scale']) == 1.0:
        return 0.0
    return float(max(_tolerances(lo, hi)))
