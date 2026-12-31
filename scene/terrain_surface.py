"""Superfície do terreno: paleta, base, regras, água, máscaras e pintura por camada.

`validate` não altera a fonte. Erros apontam campo, motivo e correção, como em terrain.py.
"""
import re
from math import inf, isfinite
from numbers import Real

from structure import Invalid, key


OWNER = 'world'
SURFACE_FIELDS = {'palette', 'base', 'rules', 'water'}
PALETTE_FIELDS = {'id', 'source', 'file', 'meters', 'opengl', 'dry', 'wet', 'step'}
ROLLING_FIELDS = {'rolling_dry', 'rolling_wet'}
SOURCES = ('engine', 'project')
FILE_PATTERN = re.compile(r'[A-Za-z0-9_-]+')
# Catálogo do mundo; o índice de cada entrada ocupa um byte na grade e no motor. Cada região usa até seis.
MAX_PALETTE = 64
RULE_FIELDS = {'material', 'opacity', 'altitude', 'slope', 'distance'}
RULE_FILTERS = ('altitude', 'slope', 'distance')
WEIGHT_LIMIT = 1 + 1e-7


def validate(world, nx, nz, cell):
    """Confere `world.surface` e as máscaras e pinturas das camadas; `cell` resolve chaves 'i,j'."""
    palette = _surface(world['surface']) if 'surface' in world else None
    for layer in world['layers']:
        if 'mask' in layer:
            _mask(layer['mask'], nx, nz, cell)
        if 'paint' in layer:
            if palette is None:
                raise Invalid(OWNER, 'paint', 'pintura sem superfície', 'Declare world.surface antes de pintar')
            _paint(layer['paint'], palette, nx, nz, cell)


def _surface(surface):
    if not isinstance(surface, dict) or set(surface) != SURFACE_FIELDS:
        raise Invalid(OWNER, 'surface', 'campos não conferem', 'Use exatamente palette, base, rules e water')
    palette = _palette(surface['palette'])
    base = surface['base']
    if not isinstance(base, str) or base not in palette:
        raise Invalid(OWNER, 'surface.base', 'base fora da paleta', 'Use o id de uma entrada da paleta')
    water = _water(surface['water'])
    if _rules(surface['rules'], palette) and not water:
        raise Invalid(OWNER, 'surface.rules', 'filtro de distância sem água', 'Declare polilinhas em surface.water')
    return palette


def _palette(palette):
    if not isinstance(palette, list) or not 1 <= len(palette) <= MAX_PALETTE:
        raise Invalid(OWNER, 'surface.palette', 'paleta fora do limite', f'Use de 1 a {MAX_PALETTE} entradas')
    ids = set()
    for entry in palette:
        if not isinstance(entry, dict) or set(entry) - ROLLING_FIELDS != PALETTE_FIELDS:
            raise Invalid(OWNER, 'surface.palette', 'campos da entrada não conferem', 'Use ' + ', '.join(sorted(PALETTE_FIELDS)) + '; a resistência de rodagem é opcional')
        rolling = ROLLING_FIELDS & entry.keys()
        if rolling and rolling != ROLLING_FIELDS:
            raise Invalid(OWNER, 'surface.palette', 'resistência de rodagem incompleta', 'Informe rolling_dry e rolling_wet juntos')
        for field in sorted(rolling):
            _range(entry[field], 0, 1, 'surface.palette.' + field)
        identifier = key(entry['id'], OWNER, 'surface.palette')
        if identifier in ids:
            raise Invalid(OWNER, 'surface.palette', 'entrada duplicada', 'Atribua um id único a cada entrada')
        ids.add(identifier)
        if entry['source'] not in SOURCES:
            raise Invalid(OWNER, 'surface.palette.source', 'origem desconhecida', 'Use engine ou project')
        if not isinstance(entry['file'], str) or not FILE_PATTERN.fullmatch(entry['file']):
            raise Invalid(OWNER, 'surface.palette.file', 'arquivo fora do padrão seguro', 'Use apenas letras, números, _ e -')
        _range(entry['meters'], 0.1, 100, 'surface.palette.meters')
        if type(entry['opengl']) is not bool:
            raise Invalid(OWNER, 'surface.palette.opengl', 'valor não é booleano', 'Use true ou false')
        _range(entry['dry'], 0, 2, 'surface.palette.dry')
        _range(entry['wet'], 0, 2, 'surface.palette.wet')
        if not isinstance(entry['step'], str) or not entry['step'].strip():
            raise Invalid(OWNER, 'surface.palette.step', 'passo vazio', 'Use uma string não vazia')
    return ids


def _rules(rules, palette):
    """Confere as regras em ordem; devolve True quando alguma usa filtro de distância."""
    if not isinstance(rules, list):
        raise Invalid(OWNER, 'surface.rules', 'lista inválida', 'Use uma lista ordenada de regras')
    distance = False
    for rule in rules:
        if not isinstance(rule, dict) or not {'material', 'opacity'} <= set(rule) or not set(rule) <= RULE_FIELDS:
            raise Invalid(OWNER, 'surface.rules', 'campos da regra não conferem', 'Use material, opacity e filtros altitude, slope ou distance')
        if not set(rule) & set(RULE_FILTERS):
            raise Invalid(OWNER, 'surface.rules', 'regra sem filtro', 'Use pelo menos altitude, slope ou distance')
        if not isinstance(rule['material'], str) or rule['material'] not in palette:
            raise Invalid(OWNER, 'surface.rules.material', 'material fora da paleta', 'Use o id de uma entrada da paleta')
        _range(rule['opacity'], 0, 1, 'surface.rules.opacity')
        if 'altitude' in rule:
            _pair(rule['altitude'], 'altitude')
        if 'slope' in rule:
            _pair(rule['slope'], 'slope', 0, 90)
        if 'distance' in rule:
            _pair(rule['distance'], 'distance', 0)
            distance = True
    return distance


def _pair(value, field, low=-inf, high=inf):
    if not isinstance(value, (list, tuple)) or len(value) != 2:
        raise Invalid(OWNER, f'surface.rules.{field}', 'filtro não é par', 'Use [início, fim]')
    start = _range(value[0], low, high, f'surface.rules.{field}')
    end = _range(value[1], low, high, f'surface.rules.{field}')
    if start == end:
        raise Invalid(OWNER, f'surface.rules.{field}', 'extremos iguais', 'Use dois valores distintos')


def _water(water):
    if not isinstance(water, list):
        raise Invalid(OWNER, 'surface.water', 'lista inválida', 'Use uma lista de polilinhas XZ')
    for line in water:
        if not isinstance(line, list) or len(line) < 2:
            raise Invalid(OWNER, 'surface.water', 'polilinha inválida', 'Use pelo menos dois pontos XZ')
        points = [_point(point) for point in line]
        for a, b in zip(points, points[1:]):
            if a == b:
                raise Invalid(OWNER, 'surface.water', 'segmento nulo', 'Use pontos consecutivos distintos')
    return water


def _point(point):
    if not isinstance(point, (list, tuple)) or len(point) != 2:
        raise Invalid(OWNER, 'surface.water', 'ponto não é par XZ', 'Use [x, z] em metros')
    return _real(point[0], 'surface.water'), _real(point[1], 'surface.water')


def _mask(mask, nx, nz, cell):
    if not isinstance(mask, dict):
        raise Invalid(OWNER, 'mask', 'máscara inválida', "Use um dict com chaves 'i,j'")
    for name, value in mask.items():
        cell(name, nx, nz)
        _range(value, 0, 1, 'mask')


def _paint(paint, palette, nx, nz, cell):
    if not isinstance(paint, dict) or not paint:
        raise Invalid(OWNER, 'paint', 'pintura inválida', "Use um dict não vazio com chaves 'i,j'")
    for name, weights in paint.items():
        cell(name, nx, nz)
        if not isinstance(weights, dict) or not weights:
            raise Invalid(OWNER, 'paint', 'pesos inválidos', 'Use um dict id -> peso positivo')
        total = 0.0
        for identifier, weight in weights.items():
            if identifier not in palette:
                raise Invalid(OWNER, 'paint', 'id fora da paleta', 'Use o id de uma entrada da paleta')
            value = _real(weight, 'paint')
            if value <= 0:
                raise Invalid(OWNER, 'paint', 'peso não positivo', 'Use peso maior que zero')
            total += value
        if total > WEIGHT_LIMIT:
            raise Invalid(OWNER, 'paint', 'soma dos pesos acima de 1', 'Reduza os pesos para somar até 1')


def _real(value, field):
    if isinstance(value, bool) or not isinstance(value, Real) or not isfinite(value):
        raise Invalid(OWNER, field, 'valor não é número finito', 'Use número finito')
    return float(value)


def _range(value, low, high, field):
    number = _real(value, field)
    if not low <= number <= high:
        raise Invalid(OWNER, field, 'valor fora da faixa', f'Use valor de {low} a {high}')
    return number
