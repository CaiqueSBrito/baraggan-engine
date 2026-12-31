"""Comandos `surface` e `environment` do BAR CLI: materiais, máscaras, bioma, atmosfera, clima, hora e luz local.

Só traduzem opções para propostas de change e devolvem {steps: [...]}, sem gravar. Faixas, camadas e IDs são
conferidos por terrain_ops e studio na prévia, como no editor.
"""
from math import pi, radians, sin

import bar_cmd_space
import change
import studio
from structure import number

LAYER = 'acabamento'  # Camada finish criada por `world create`.
STRENGTH, SOFTNESS = 1, .5
# Curva fixa do dia, sem data nem latitude: nasce às 6 h, se põe às 18 h e culmina ao meio-dia, a studio.NOON
# graus. Só o mapa analítico usa os multiplicadores abaixo; no motor, a hora troca o período e a direção do sol.
TWILIGHT = 12  # Distância do horizonte, em graus, até onde o céu recebe o tom de entardecer.
SKY_NIGHT = .15  # Multiplicador do céu com o sol TWILIGHT graus ou mais abaixo do horizonte.
DUSK_TINT = (0, .4, .65)  # Quanto de cada canal RGB some com o sol no horizonte.
WEATHER = {
    'clear': dict(precipitation='dry', haze=0, wetness=1, damp=0),
    'rain': dict(precipitation='rain', haze=.3, wetness=1.5, damp=.7),
    'fog': dict(precipitation='dry', haze=.8, wetness=1, damp=.25),
}
_COLORS = ('haze_color', 'dusk', 'color', 'direction')
_WEATHER_FIELDS = ('precipitation', 'haze', 'haze_start', 'haze_color', 'wetness', 'damp')
_TIME_FIELDS = ('sun', 'sky', 'dusk')
_FIELD_UNITS = {'haze_start': 'm', 'hour': 'h', 'range': 'm', 'radius': 'm', 'angle': 'graus'}


def _describe(fields):
    parts = []
    for name, limits in fields.items():
        if name == 'precipitation':
            parts.append(f'--precipitation {"|".join(studio.PRECIPITATION)}')
            continue
        low, high = limits
        form = 'X,Y,Z' if name == 'direction' else 'R,G,B' if name in _COLORS else ''
        unit = _FIELD_UNITS.get(name)
        parts.append(f'--{name.replace("_", "-")} {form + " " if form else ""}{low:g} a {high:g}'
                     + (f' ({unit})' if unit else ''))
    return '; '.join(parts)


_BRUSH = (f'--at X,Z ou --path [[X,Z],...] (m), com --relative REGIÃO|ID|X,Z opcional; --radius maior que 0 (m); '
          f'--strength 0 a 1 (padrão {STRENGTH}); --softness 0 a 1 (padrão {SOFTNESS}). Ou --gesture '
          '{"path", "radius", "strength", "softness"} no lugar dessas opções')
_LAYER = f'--layer ID (padrão {LAYER})'
_PRESETS = '; '.join(f'{name}: ' + ', '.join(f'{field} {value}' for field, value in fields.items())
                     for name, fields in WEATHER.items())
COMMANDS = {
    'surface paint': f'Pintar um material da paleta numa camada finish ativa: --material ID; {_BRUSH}; {_LAYER}. '
                     'Exige superfície definida por surface biome',
    'surface mask': 'Pintar a máscara que limita os próximos pincéis de uma camada ativa: --value 0 (protegida) a 1 '
                    f'(livre); não altera o relevo nem a pintura já feitos; {_BRUSH}; {_LAYER}',
    'surface biome': 'Trocar a superfície inteira do mundo (paleta, base, regras e água): --surface JSON ou ARQUIVO com '
                     'palette (1 a 64; até 6 por região do terreno), base, rules e water. Sem --surface, usa superficies/bioma.json do projeto. '
                     'Cada material pode ter rolling_dry e rolling_wet juntos, ambos de 0 a 1: resistência de rodagem '
                     'no seco e no molhado, independente de dry/wet (atrito). Recusa pintura fora da nova paleta',
    'environment set': f'Ajustar a atmosfera do bairro; só muda os campos informados e null volta ao padrão: '
                       f'{_describe(studio._EXTERIOR_FIELDS)}. sky, sun e wetness multiplicam, sky e sun independentes; as cores '
                       'mudam só o matiz. hour e precipitation valem como em environment time e weather',
    'environment weather': f'Aplicar chuva, umidade e neblina de um clima: --preset {"|".join(WEATHER)} ({_PRESETS}); opcionais, '
                           f'substituem o preset: {", ".join("--" + name.replace("_", "-") for name in _WEATHER_FIELDS)}. '
                           'A cena abre com esse clima no jogo e no editor; --weather na linha de comando, o clima '
                           'do arquivo do jogo e o salvo na partida têm precedência',
    'environment time': 'Definir a hora da cena: --hour 0 a 24 (h, fração decimal). Período: dia das 6 às 17 h, '
                        'entardecer das 17 às 19 h, noite no resto; de dia e ao entardecer o sol segue a hora (nasce em +X, '
                        f'{studio.NOON}° em -Z ao meio-dia, se põe em -X); à noite vale a lua do pacote. sun, sky e dusk '
                        f'voltam ao padrão; opcionais, os substituem: {", ".join("--" + name for name in _TIME_FIELDS)}. '
                        '--period na linha de comando, o período do arquivo do jogo e a ocorrência têm precedência. A luz '
                        'indireta acompanha a nova direção no próximo preparo do pacote',
    'environment light': 'Criar uma luz local numa casa jogável: --house CASA; --at X,Z e --height Y (m globais), com '
                         '--relative REGIÃO|ID|X,Z opcional; --power 0 a 1000 (padrão 1); --name TEXTO. Ou ajustar uma luz '
                         'criada assim: --id CASA/light/NOME e ao menos um campo; null remove um opcional. '
                         f'Opcionais: {_describe(studio._LAMP_FIELDS)}. Cor em RGB linear; angle é a abertura total do cone; '
                         'até 32 luzes por casa',
}
_STROKE_OPTIONS = {'at', 'path', 'relative', 'radius', 'strength', 'softness'}
_BRUSH_OPTIONS = _STROKE_OPTIONS | {'gesture', 'layer'}
_LIGHT_OPTIONS = {'power', *studio._LAMP_FIELDS}
_OPTIONS = {
    'surface paint': _BRUSH_OPTIONS | {'material'},
    'surface mask': _BRUSH_OPTIONS | {'value'},
    'surface biome': {'surface'},
    'environment set': set(studio._EXTERIOR_FIELDS),
    'environment weather': {'preset', *_WEATHER_FIELDS},
    'environment time': {'hour', *_TIME_FIELDS},
    'environment light': _LIGHT_OPTIONS | {'id', 'house', 'at', 'relative', 'height', 'name'},
}


def execute(doc, name, p):
    if name not in COMMANDS:
        raise ValueError(f'comando desconhecido: {name}')
    extra = sorted(p.keys() - _OPTIONS[name] - bar_cmd_space._SHARED)
    if extra:
        raise ValueError(f'{name}: opções desconhecidas: {", ".join("--" + item.replace("_", "-") for item in extra)}')
    return _HANDLERS[name](doc, p)


def _need(p, field):
    if field not in p:
        raise ValueError(f'informe --{field}')
    return p[field]


# Superfície

def _gesture(doc, p):
    if 'gesture' in p:
        mixed = sorted(p.keys() & _STROKE_OPTIONS)
        if mixed:
            raise ValueError(f'--gesture já traz o traçado inteiro; retire --{", --".join(mixed)}')
        return p['gesture']
    if ('at' in p) == ('path' in p):
        raise ValueError('informe --at ou --path, um dos dois')
    if 'at' in p:
        path = [bar_cmd_space.point(doc, p)]
    else:
        if not isinstance(p['path'], list) or not p['path']:
            raise ValueError('--path inválido: use [[X,Z],...] em metros')
        dx, dz = bar_cmd_space._origin(doc, p)
        points = (bar_cmd_space._numbers(point, 2, 'path', '[[X,Z],...]') for point in p['path'])
        path = [[x + dx, z + dz] for x, z in points]
    return dict(path=path, radius=_need(p, 'radius'), strength=p.get('strength', STRENGTH),
                softness=p.get('softness', SOFTNESS))


def _brush(doc, p, op, field):
    bar_cmd_space._world(doc)
    value = _need(p, field)
    layer = bar_cmd_space._text(p.get('layer', LAYER), 'layer')
    return dict(steps=[dict(world={'op': op, 'layer': layer, 'gesture': _gesture(doc, p), field: value})])


def _paint(doc, p):
    return _brush(doc, p, 'paint', 'material')


def _mask(doc, p):
    return _brush(doc, p, 'mask-paint', 'value')


def _biome(doc, p):
    bar_cmd_space._world(doc)
    if 'surface' in p:
        surface = p['surface']
        if isinstance(surface, str):
            surface = change._input(surface)
    else:
        surface = change.biome_preset()
        if surface is None:
            raise ValueError('o projeto não tem superficies/bioma.json; informe --surface')
    return dict(steps=[dict(world=dict(op='biome-set', surface=surface))])


# Atmosfera

def _fields(p, names):
    """Campos presentes em `p`; cores e direção viram listas e null segue para apagar o campo."""
    result = {}
    for name in names:
        if name not in p:
            continue
        value = p[name]
        if name in _COLORS and value is not None:
            value = list(bar_cmd_space._numbers(value, 3, name, 'X,Y,Z' if name == 'direction' else 'R,G,B'))
        result[name] = value
    return result


def _atmosphere(doc, patch, **extra):
    bar_cmd_space._district(doc)
    return dict(steps=[dict(studio=dict(exterior=dict(atmosphere=patch)))], atmosphere=patch, **extra)


def _set(doc, p):
    patch = _fields(p, studio._EXTERIOR_FIELDS)
    if not patch:
        raise ValueError('informe ao menos um campo da atmosfera; consulte ./bar catalog')
    return _atmosphere(doc, patch)


def _weather(doc, p):
    preset = _need(p, 'preset')
    if not isinstance(preset, str) or preset not in WEATHER:
        raise ValueError(f'clima desconhecido: {preset}; use {", ".join(WEATHER)}')
    return _atmosphere(doc, WEATHER[preset] | _fields(p, _WEATHER_FIELDS), preset=preset)


def _time(doc, p):
    hour = number(_need(p, 'hour'), 'environment', '--hour')
    if not 0 <= hour <= 24:
        raise ValueError('--hour deve ficar entre 0 e 24')
    elevation = studio.NOON * sin(pi * (hour - 6) / 12)
    # Os multiplicadores voltam ao padrão: o período já traz o brilho da hora, e um sun 0 antigo o apagaria.
    patch = dict(hour=hour, sun=None, sky=None, dusk=None) | _fields(p, _TIME_FIELDS)
    return _atmosphere(doc, patch, hour=hour, period=('day', 'dusk', 'night')[studio.period_at(hour)],
                       elevation=round(elevation, 2))


def _daylight(elevation):
    """Multiplicadores de sol e céu e o tom de entardecer para uma elevação solar em graus."""
    sun = max(0., sin(radians(elevation)) / sin(radians(studio.NOON)))
    rise = min(1., max(0., (elevation + TWILIGHT) / (2 * TWILIGHT)))
    sky = SKY_NIGHT + (1 - SKY_NIGHT) * rise * rise * (3 - 2 * rise)
    warmth = max(0., 1 - abs(elevation) / TWILIGHT)
    return dict(sun=round(sun, 4), sky=round(sky, 4), dusk=[round(1 - loss * warmth, 4) for loss in DUSK_TINT])


# Luz local

def _light(doc, p):
    patch = _fields(p, ('power', *studio._LAMP_FIELDS))
    if 'name' in p:
        patch['name'] = bar_cmd_space._text(p['name'], 'name')
    if 'relative' in p and 'at' not in p:
        raise ValueError('--relative desloca --at; informe os dois')
    lights = studio.contents(doc.data).get('lights', {})
    if 'id' in p:
        if 'house' in p:
            raise ValueError('informe --id para ajustar ou --house para criar, não os dois')
        ident = bar_cmd_space._text(p['id'], 'id')
        if ident not in lights:
            raise ValueError(f'luz não encontrada: {ident}; só as criadas por environment light ou pelo editor, '
                             'com ID CASA/light/NOME, são ajustadas aqui')
        house, current = ident.partition('/')[0], lights[ident]['position']
    else:
        house, current = bar_cmd_space._text(_need(p, 'house'), 'house'), None
        if house not in doc.buildings:
            raise ValueError(f'casa não encontrada: {house}')
        _need(p, 'at'), _need(p, 'height')
        ident, count = studio._next_scoped_id(house, lights.keys() | studio.originals(doc).keys(), 'light', 'luz')
        patch = dict(name=f'Luz {count}', power=1) | patch
    if 'at' in p or 'height' in p:
        # A cena guarda a posição da luz em relação à casa dona.
        base = doc.buildings[house].entities[house].components['position']
        x, y, z = current or (0, 0, 0)
        if 'at' in p:
            at = bar_cmd_space.point(doc, p)
            x, z = at[0] - base[0], at[1] - base[2]
        if 'height' in p:
            y = number(p['height'], 'environment', '--height') - base[1]
        patch['position'] = [x, y, z]
    if not patch:
        raise ValueError('informe ao menos um campo da luz; consulte ./bar catalog')
    return dict(steps=[dict(studio=dict(lights={ident: patch}))], light=ident)


_HANDLERS = {
    'surface paint': _paint,
    'surface mask': _mask,
    'surface biome': _biome,
    'environment set': _set,
    'environment weather': _weather,
    'environment time': _time,
    'environment light': _light,
}
