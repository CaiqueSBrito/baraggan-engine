"""Comandos `capture` e `inspect map` do BAR CLI: vista aérea e mapas de diagnóstico em PNG.

São renders analíticos em planta, calculados na CPU a partir da autoria; nenhum é um quadro da GPU nem medição da
partida. A câmera é ortográfica, vista de cima, com +X à direita e +Z para baixo, e segue só o retângulo pedido.
A mesma cena com os mesmos parâmetros dá os mesmos pixels. Nada aqui altera a cena: as imagens são derivados em
`.umbra/bar/maps/`, ou vão para o arquivo de --output.
"""
from collections import defaultdict
from hashlib import sha256
from io import BytesIO
from math import ceil, cos, floor, hypot, isfinite, log10, pi, radians, sin
import os
from pathlib import Path
from tempfile import NamedTemporaryFile
from typing import NamedTuple

import numpy as np
from PIL import Image, ImageDraw, ImageFont, PngImagePlugin

import bar_cmd_query as query
import bar_cmd_space as space
import bar_cmd_surface as surface
import editing
import neighborhood
import pcg_space
import polygons
import project
import studio
import terrain
import terrain_grid

RESOLUTION, MIN_RESOLUTION, MAX_RESOLUTION = 1024, 256, 2048
MIN_SIDE = 16  # Lado menor aceito no mapa, em pixels.
STRIP = 2**22  # Amostras de relevo compostas de cada vez.
MAX_CELLS = 512  # Células de densidade por lado.
WEATHER = 'clear'
HOURS = dict(aerial=9., light=20.)  # Manhã mostra o relevo; noite mostra as luzes.
METRICS = {'triangles': 'triângulos', 'draw_calls': 'chamadas de desenho', 'ram_bytes': 'RAM', 'vram_bytes': 'VRAM'}
STAMP = 'BAR render analitico'  # Marca do PNG; só um arquivo com ela pode ser substituído por --output.
NOTE = 'Render analítico em planta, calculado da autoria; não é quadro da GPU'

# Cores lineares do dia e da lâmpada, as mesmas de daylight.slang. Exposição fixa: branco ao meio-dia dá 1.
SUN, SKY = np.array([5.80, 5.15, 4.25], np.float32), np.array([1.55, 2.05, 2.60], np.float32)
TUNGSTEN = 1., .58, .28
LAMP_POWER, LAMP_RANGE = .78, 7.  # Padrões de uma luz sem esses campos.
EXPOSURE = 1/7.2
LUMINANCE = np.array([.2126, .7152, .0722], np.float32)
LIGHT_RANGE = .05, 20.  # Escala fixa do mapa de luz, para comparar capturas.

# Fundo e texto da folha; fuligem escura com letra clara.
SOOT, INK, FAINT = (24, 22, 20), (234, 228, 216), (168, 160, 148)
BACKDROP, NEUTRAL = (40, 37, 34), (66, 62, 57)
STYLES = {
    'ground': ((122, 128, 92), 'Terreno'),
    'shore': ((158, 146, 110), 'Margem'),
    'water': ((58, 104, 138), 'Água'),
    'walk': ((168, 164, 154), 'Calçada'),
    'road': ((86, 84, 84), 'Pista'),
    'lot': ((146, 150, 112), 'Lote jogável'),
    'roof': ((164, 92, 68), 'Construção'),
    'object': ((214, 178, 112), 'Objeto ou porta'),
    'vegetation': ((52, 88, 48), 'Vegetação gerada'),
    'npc': ((206, 96, 150), 'Pessoa'),
    'light': ((255, 226, 120), 'Luz (círculo)'),
    'gameplay': ((206, 96, 150), 'Gameplay (quadrado)'),
}
# Do fundo para a frente. De cima, o telhado cobre o que está dentro da casa; no minimapa, a planta fica aberta.
_AERIAL = ('shore', 'water', 'walk', 'road', 'lot', 'object', 'npc', 'roof', 'vegetation')
_MINIMAP = ('shore', 'water', 'walk', 'road', 'lot', 'roof', 'object', 'vegetation', 'light', 'npc', 'gameplay')
_COOL = np.array([(68, 1, 84), (59, 82, 139), (33, 145, 140), (94, 201, 98), (253, 231, 37)], np.float32)
_HOT = np.array([(48, 18, 82), (120, 28, 109), (190, 55, 82), (245, 125, 21), (252, 240, 150)], np.float32)

_AREA = ('--region NOME ou --rect X0,Z0,X1,Z1 (m), com --relative REGIÃO|ID|X,Z opcional (padrão: a grade, ou a área '
         f'construída sem mundo); --resolution {MIN_RESOLUTION} a {MAX_RESOLUTION} px no lado maior (padrão {RESOLUTION})')
_FILE = ('--output ARQUIVO.png em pasta existente, que só substitui outra captura (padrão: .umbra/bar/maps/). '
         'Com --preview nada é gravado')
_SKY = (f'--hour 0 a 24 (h, padrão a hora da cena ou {{:g}}); --weather {"|".join(surface.WEATHER)} '
        f'(padrão o clima da cena ou {WEATHER}). sun e sky da cena multiplicam a luz')
_FILTERS = (f'--kind TIPO[,TIPO]; --tag TAG[,TAG]; --layer CAMADA[,CAMADA] de {", ".join(query.LAYERS)}')
_HIDDEN = '--hidden true inclui camadas ocultas'
_ESTIMATE = 'Render analítico, não é quadro da GPU'
COMMANDS = {
    'capture aerial': f'Gravar a vista aérea ortográfica: {_AREA}; {_SKY.format(HOURS["aerial"])}; {_FILTERS}; {_HIDDEN}; '
                      f'{_FILE}. Relevo sombreado, sem texturas nem sombras projetadas. {_ESTIMATE}',
    'capture minimap': f'Gravar o mapa esquemático com regiões e ponto de partida: {_AREA}; {_FILTERS}; {_HIDDEN}; {_FILE}',
    'capture height': f'Gravar o mapa de alturas (m) com curvas de nível: {_AREA}; {_FILE}. Exige mundo',
    'capture density': f'Gravar a contagem de elementos por célula: {_AREA}; --cell m (padrão automático, até {MAX_CELLS} '
                       f'células por lado); {_FILTERS}; {_HIDDEN}; {_FILE}',
    'capture collision': f'Gravar o que ocupa o chão, os acessos e as áreas proibidas: {_AREA}; {_FILTERS}; {_FILE}. '
                         'Inclui camadas ocultas; é a ocupação de autoria, não o colisor da partida',
    'capture light': f'Gravar a luz estimada no chão, em escala fixa: {_AREA}; {_SKY.format(HOURS["light"])}; {_FILE}. Soma '
                     'sol, céu e luzes da cena, sem paredes nem sombras. ' + _ESTIMATE,
    'capture performance': f'Gravar o custo estimado por célula: {_AREA}; --metric {"|".join(METRICS)} (padrão triangles); '
                           f'{_FILE}. Um X marca células com custo desconhecido. Não é medição em execução',
    'inspect map': 'Calcular um mapa sem gravar imagem, com legenda, valores e digest: --map '
                   'aerial|minimap|height|density|collision|light|performance e as opções do capture correspondente, '
                   'menos --output',
}
_PLACE = {'region', 'rect', 'relative', 'resolution'}
_FILTER = {'kind', 'tag', 'layer'}
_OPTIONS = {
    'aerial': _PLACE | _FILTER | {'hidden', 'hour', 'weather'},
    'minimap': _PLACE | _FILTER | {'hidden'},
    'height': _PLACE,
    'density': _PLACE | _FILTER | {'hidden', 'cell'},
    'collision': _PLACE | _FILTER,
    'light': _PLACE | {'hour', 'weather'},
    'performance': _PLACE | {'metric'},
}


def execute(doc, name, p):
    if name not in COMMANDS:
        raise ValueError(f'comando desconhecido: {name}')
    inspecting = name == 'inspect map'
    kind = p.get('map') if inspecting else name.split()[1]
    if not isinstance(kind, str) or kind not in _RENDER:
        raise ValueError(f'informe --map com um destes: {", ".join(_RENDER)}')
    extra = sorted(p.keys() - _OPTIONS[kind] - {'map' if inspecting else 'output'} - space._SHARED)
    if extra:
        raise ValueError(f'{name}: opções desconhecidas: {", ".join("--" + item.replace("_", "-") for item in extra)}')
    frame = _frame(doc, p)
    options = {key: p[key] for key in sorted(_OPTIONS[kind] - _PLACE) if key in p}
    if 'hour' in _OPTIONS[kind]:
        options.update(_sky(doc, p, kind))
    saving = not (inspecting or p.get('preview') or p.get('batch'))
    # O destino é conferido antes do cálculo, que pode demorar.
    path = _target(doc, p, kind, frame, options) if saving or 'output' in p else None
    title, image, legend, values = _RENDER[kind](doc, p, frame, options)
    sheet, corner = _sheet(doc, title, image, legend, frame, options)
    if saving:
        _save(path, sheet)
    return dict(map=kind, title=title, path=str(path) if saving else None, saved=saving, analytic=True, note=NOTE,
                size=list(sheet.size), map_rect=[*corner, *image.size], meters_per_pixel=1/frame.scale,
                parameters=dict(options, rect=frame.area, resolution=max(frame.columns, frame.rows),
                                camera='ortográfica de cima; +X à direita, +Z para baixo'),
                legend=legend, values=values, digest=sha256(repr(image.size).encode()+image.tobytes()).hexdigest(),
                warnings=_warnings(doc))


def _warnings(doc):
    if doc.world is None:
        return ['a cena não tem mundo: o chão aparece plano']
    return [] if doc.world['enabled'] else ['mundo desligado: o relevo do mapa não aparece no jogo']


# Enquadramento e opções

class _Frame(NamedTuple):
    area: list
    scale: float  # Pixels por metro.
    columns: int
    rows: int

    def at(self, x, z):
        # No PIL, a coordenada inteira é o centro do pixel.
        return (x-self.area[0])*self.scale-.5, (z-self.area[1])*self.scale-.5

    def axes(self):
        """Coordenadas X e Z, em metros, do centro de cada coluna e linha."""
        return (self.area[0]+(np.arange(self.columns)+.5)/self.scale, self.area[1]+(np.arange(self.rows)+.5)/self.scale)


def _frame(doc, p):
    size = p.get('resolution', RESOLUTION)
    if type(size) is not int or not MIN_RESOLUTION <= size <= MAX_RESOLUTION:
        raise ValueError(f'--resolution deve ser um inteiro de {MIN_RESOLUTION} a {MAX_RESOLUTION}')
    if 'relative' in p and 'rect' not in p:
        raise ValueError('--relative exige --rect')
    if doc.world is None and not p.keys() & {'region', 'rect'}:
        area = [float(v) for v in neighborhood.ground(doc)]
    else:
        area = space.rect(doc, p)
    width, depth = area[2]-area[0], area[3]-area[1]
    scale = size/max(width, depth)
    columns, rows = round(width*scale), round(depth*scale)
    if min(columns, rows) < MIN_SIDE:
        raise ValueError(f'área estreita demais: o lado menor teria menos de {MIN_SIDE} px; aumente-o ou use --resolution maior')
    return _Frame(area, scale, columns, rows)


def _sky(doc, p, kind):
    """Hora e clima pedidos; sem eles, os gravados na atmosfera da cena."""
    scene = doc.data.get('studio', {}).get('exterior', {}).get('atmosphere', {})
    hour = p.get('hour', scene.get('hour', HOURS[kind]))
    if type(hour) not in (int, float) or not isfinite(hour) or not 0 <= hour <= 24:
        raise ValueError('--hour deve ser um número de 0 a 24')
    authored = {name: scene[name] for name in ('precipitation', 'haze', 'damp') if name in scene}
    weather = p.get('weather', 'cena' if authored else WEATHER)
    if 'weather' in p and (not isinstance(weather, str) or weather not in surface.WEATHER):
        raise ValueError(f'--weather deve ser um destes: {", ".join(surface.WEATHER)}')
    sky = authored if weather == 'cena' else surface.WEATHER[weather]
    atmosphere = dict(precipitation=sky.get('precipitation', 'dry'), haze=sky.get('haze', 0), damp=sky.get('damp', 0),
                      sun=scene.get('sun', 1), sky=scene.get('sky', 1))
    return dict(hour=float(hour), weather=weather, atmosphere=atmosphere)


# Elementos

def _shapes(doc, p, frame):
    accepts = query._filter(doc, p)
    x0, z0, x1, z1 = frame.area
    result = []
    for shape in query._shapes(doc):
        a, b, c, d = shape.row['rect']
        if a <= x1 and c >= x0 and b <= z1 and d >= z0 and accepts(shape):
            result.append(shape)
    return result


def _styled(doc, outdoors, shapes):
    """Polígonos por estilo; um elemento sem corpo vira um polígono de um só ponto."""
    found = defaultdict(list)
    for shape in shapes:
        row = shape.row
        layer, ident = row['layer'], row['id']
        if layer == 'roads':
            found['walk'] += shape.polys
            found['road'] += outdoors.plan.roads[ident]
        elif layer == 'water':
            found['shore'] += shape.polys
            found['water'] += [shape.ring] if shape.ring else _river(doc.world['infrastructure'][ident])
        elif row['kind'] == 'playable':
            building = doc.buildings[ident]
            position = building.entities[ident].components['position']
            found['lot'] += shape.polys
            found['roof'] += [polygons.rect(*neighborhood._rect(e.components['rect'], position))
                              for e in building.entities.values() if e.kind == 'room']
        elif row['kind'] == 'scenery':
            found['roof'] += shape.polys
        elif row['kind'] == 'npc':
            found['npc'] += shape.polys
        else:
            found[{'lights': 'light', 'vegetation': 'vegetation', 'gameplay': 'gameplay'}.get(layer, 'object')] += shape.polys
    return found


def _river(spec):
    half = spec['width']/2
    # Os discos fecham as juntas entre os trechos retos.
    discs = [[(x+half*cos(k*pi/8), z+half*sin(k*pi/8)) for k in range(16)] for x, z in spec['path']]
    return pcg_space._strip(spec['path'], half)+discs


def _draw(draw, frame, polys, fill, outline=None, square=False):
    for poly in polys:
        points = [frame.at(x, z) for x, z in poly]
        if len(points) > 1:
            draw.polygon(points, fill=fill, outline=outline)
            continue
        x, y = points[0]
        (draw.rectangle if square else draw.ellipse)((x-3, y-3, x+3, y+3), fill=fill, outline=outline)


def _cross(draw, frame, rect, color):
    """Contorno com diagonais: a marca se reconhece sem depender da cor."""
    (x0, y0), (x1, y1) = frame.at(rect[0], rect[1]), frame.at(rect[2], rect[3])
    draw.rectangle((x0, y0, x1, y1), outline=color, width=2)
    draw.line((x0, y0, x1, y1), fill=color)
    draw.line((x0, y1, x1, y0), fill=color)


def _swatch(color, label):
    return dict(color=[int(round(float(v))) for v in color], label=label)


def _styles_legend(found, order):
    return [_swatch(*STYLES[name]) for name in ('ground', *order) if name == 'ground' or found.get(name)]


# Relevo

def _heights(doc, frame):
    """Altura em metros no centro de cada pixel, nas mesmas faces de terrain_grid.sample; NaN fora da grade."""
    world = doc.world
    if world is None:
        return None
    grid = world['grid']
    nx, nz = terrain_grid.validate_grid(grid)
    spacing = float(grid['spacing'])
    result = np.full((frame.rows, frame.columns), np.nan, np.float32)
    ci, u, columns = _cells(frame.axes()[0], float(grid['origin'][0]), spacing, nx)
    cj, v, rows = _cells(frame.axes()[1], float(grid['origin'][1]), spacing, nz)
    if not len(columns) or not len(rows):
        return result
    i0, i1 = int(ci[0]), int(ci[-1])+1
    width = i1-i0+1
    if width*int(cj[-1]-cj[0]+2) > query.MAX_SAMPLES:
        raise ValueError(f'área com mais de {query.MAX_SAMPLES} amostras de relevo; reduza-a com --region ou --rect')
    imported, ii, u = terrain.imported(world), ci-i0, u.astype(np.float32)
    start = 0
    while start < len(rows):
        # Faixas de linhas limitam a memória; cada uma compõe só as amostras que os pixels leem.
        stop = int(np.searchsorted(cj, cj[start]+max(STRIP//width, 1)))
        j0 = int(cj[start])
        block = terrain.compose(world, bounds=(i0, j0, i1, int(cj[stop-1])+1), imported=imported)
        jj, w = (cj[start:stop]-j0)[:, None], v[start:stop, None].astype(np.float32)
        a, b, c, d = block[jj, ii], block[jj, ii+1], block[jj+1, ii], block[jj+1, ii+1]
        result[rows[start]:rows[stop-1]+1, columns[0]:columns[-1]+1] = np.where(
            u+w <= 1, a+u*(b-a)+w*(c-a), d+(1-u)*(c-d)+(1-w)*(b-d))
        start = stop
    return result


def _cells(values, origin, spacing, count):
    """Célula, fração dentro dela e índice dos valores que caem na grade."""
    at = (values-origin)/spacing
    inside = np.flatnonzero((at >= 0) & (at <= count))
    at = at[inside]
    cell = np.minimum(at.astype(np.int64), count-1)
    return cell, at-cell, inside


def _ground(frame, heights, color):
    base = np.empty((frame.rows, frame.columns, 3), np.uint8)
    base[:] = color
    if heights is not None:
        base[np.isnan(heights)] = BACKDROP
    return base


def _edges(marks):
    """Pixels em que a marca muda em relação ao vizinho da direita ou de baixo."""
    result = np.zeros(marks.shape, bool)
    result[:, :-1] = marks[:, 1:] != marks[:, :-1]
    result[:-1] |= marks[1:] != marks[:-1]
    return result


def _context(doc, frame, base, found=None):
    """Contornos de vias, água, lotes e construções sobre um mapa de valores."""
    if found is None:
        found = _styled(doc, neighborhood.Outdoors(doc), _shapes(doc, {}, frame))
    marks = Image.new('L', (frame.columns, frame.rows))
    draw = ImageDraw.Draw(marks)
    for index, name in enumerate(('water', 'walk', 'lot', 'roof'), 1):
        _draw(draw, frame, found.get(name, ()), index)
    base[_edges(np.asarray(marks))] = INK
    return base


# Escalas

def _ramp(stops, t):
    """Cor uint8 de cada valor de 0 a 1."""
    at = np.linspace(0, 1, len(stops))
    return np.stack([np.interp(t, at, stops[:, k]) for k in range(3)], axis=-1).round().astype(np.uint8)


def _ramp_legend(stops, labels):
    return [_swatch(color, label) for color, label in zip(stops, labels)]


def _nice(value):
    """Menor 1, 2 ou 5 × 10ⁿ que não fica abaixo de `value`."""
    power = 10.**floor(log10(value))
    return next(step*power for step in (1, 2, 5, 10) if step*power >= value*(1-1e-9))


# Luz

def _daylight(options):
    """Direção para o sol, multiplicadores do dia e a atmosfera da hora e do clima pedidos."""
    turn = pi*(options['hour']-6)/12
    elevation = studio.NOON*sin(turn)
    e = radians(elevation)
    # O sol nasce em +X e passa por -Z, no alto da folha: a sombra cai para baixo e o relevo não parece invertido.
    toward = cos(e)*cos(turn), sin(e), -cos(e)*sin(turn)
    if elevation < 0:
        toward = 0., 0., 0.
    air, day = options['atmosphere'], surface._daylight(elevation)
    day.update(sun=day['sun']*air['sun'], sky=day['sky']*air['sky'])
    return elevation, toward, day, air


def _natural(frame, heights, options, flat):
    """Sol e céu em RGB linear sobre cada pixel; `flat` marca o que não acompanha o relevo."""
    _, (x, y, z), day, air = _daylight(options)
    facing = np.full((frame.rows, frame.columns), y, np.float32)
    if heights is not None and y > 0:
        along, across = (np.nan_to_num(g) for g in np.gradient(heights, 1/frame.scale))
        slope = (y-across*x-along*z)/np.sqrt(1+across*across+along*along)
        facing = np.where(flat, facing, np.maximum(slope, 0)).astype(np.float32)
    # `day.sun` já traz a queda pela altura do sol sobre um plano; dividir por y devolve a luz de frente.
    wet = air['precipitation'] != 'dry'
    # A chuva tira o sol direto e esfria o céu, como em light.slang com a intensidade de cada clima.
    rain = dict(dry=0., rain=.62, storm=1.)[air['precipitation']]
    direct = day['sun']/y*(1-air['haze'])*(1-.91*rain) if y > 1e-6 else 0.
    overcast = np.array([1-(1-c)*rain for c in (.46, .56, .68)], np.float32) if wet else 1.
    return facing[..., None]*(SUN*np.float32(direct))+SKY*overcast*np.array(day['dusk'], np.float32)*np.float32(day['sky'])


def _lights(doc, outdoors, elevation):
    """Luzes reais da cena: as da rua, acesas do entardecer ao amanhecer, e as das casas, como se todas acesas."""
    if elevation < surface.TWILIGHT:
        yield from outdoors.lamps().values()
    data = studio.contents(doc.data)
    for ident, item in studio.entities(doc, data).items():
        if item['kind'] == 'light':
            root = ident.partition('/')[0]
            item = item | studio._override(data, ident)
            x, _, z = doc.buildings[root].entities[root].components['position']
            a, b, c = item['position']
            yield dict(item, position=[a+x, b, c+z])


def _artificial(doc, outdoors, frame, elevation):
    """Luz das lâmpadas no chão da rua ou da casa, com a queda de room.frag.slang e sem oclusão."""
    total = np.zeros((frame.rows, frame.columns, 3), np.float32)
    xs, zs = frame.axes()
    count = 0
    for lamp in _lights(doc, outdoors, elevation):
        x, y, z = lamp['position']
        power, reach = lamp.get('power', LAMP_POWER), lamp.get('range', LAMP_RANGE)
        i0, i1 = np.searchsorted(xs, (x-reach, x+reach))
        j0, j1 = np.searchsorted(zs, (z-reach, z+reach))
        if power <= 0 or i0 == i1 or j0 == j1:
            continue
        count += 1
        height = max(y, .3)
        dx, dz = xs[i0:i1]-x, (zs[j0:j1]-z)[:, None]
        r2 = dx*dx+dz*dz+height*height
        r = np.sqrt(r2)
        limit = reach*reach
        light = 1.6*power*(1-_smooth((r2-limit*25/49)/(limit*24/49)))/(.16+r2)*height/r
        if 'angle' in lamp:
            u, v, w = lamp.get('direction', (0., -1., 0.))
            edge = cos(radians(lamp['angle']/2))
            light *= _smooth(((dx*u-height*v+dz*w)/(r*hypot(u, v, w))-edge)/((1-edge)*.25))
        total[j0:j1, i0:i1] += (light[..., None]*np.array(lamp.get('color', TUNGSTEN))).astype(np.float32)
    return total, count


def _smooth(t):
    t = np.clip(t, 0, 1)
    return t*t*(3-2*t)


# Mapas: cada um devolve título, imagem, legenda e valores

def _aerial(doc, p, frame, options):
    outdoors, heights = neighborhood.Outdoors(doc), _heights(doc, frame)
    found = _styled(doc, outdoors, _shapes(doc, p, frame))
    size = frame.columns, frame.rows
    image, marks = Image.fromarray(_ground(frame, heights, STYLES['ground'][0])), Image.new('L', size)
    draw, mark = ImageDraw.Draw(image), ImageDraw.Draw(marks)
    for name in _AERIAL:
        # Sons, gatilhos e outros pontos sem corpo não se veem de cima.
        found[name] = polys = [poly for poly in found.get(name, ()) if len(poly) > 1]
        _draw(draw, frame, polys, STYLES[name][0])
        _draw(mark, frame, polys, {'water': 1, 'roof': 2}.get(name, 0))
    marks = np.asarray(marks)
    elevation, _, day, air = _daylight(options)
    lamps, count = _artificial(doc, outdoors, frame, elevation)
    lamps[marks == 2] = 0  # As luzes ficam abaixo do telhado.
    light = (_natural(frame, heights, options, marks > 0)+lamps)*np.float32(EXPOSURE)
    color = (np.asarray(image, np.float32)/255)**2.2*(1-.3*air['damp'])*light
    if air['haze']:
        veil = SKY*np.float32(day['sky']*EXPOSURE)
        color += (veil-color)*np.float32(air['haze']*.5)
    pixels = np.rint(np.clip(color, 0, 1)**(1/2.2)*255).astype(np.uint8)
    if heights is not None:
        outside = np.isnan(heights) & (np.asarray(image) == BACKDROP).all(axis=-1)
        pixels[outside] = BACKDROP
    return 'Vista aérea', Image.fromarray(pixels), _styles_legend(found, _AERIAL), dict(
        sun_elevation=round(elevation, 2), lamps=count)


def _minimap(doc, p, frame, options):
    heights = _heights(doc, frame)
    found = _styled(doc, neighborhood.Outdoors(doc), _shapes(doc, p, frame))
    image = Image.fromarray(_ground(frame, heights, STYLES['ground'][0]))
    draw = ImageDraw.Draw(image)
    for name in _MINIMAP:
        _draw(draw, frame, found.get(name, ()), STYLES[name][0], outline=SOOT if name in ('light', 'gameplay', 'npc') else None,
              square=name == 'gameplay')
    legend = _styles_legend(found, _MINIMAP)
    font, regions = _font('Regular', _text_size(frame)), []
    for name, rect in sorted(space.spatial(doc).get('regions', {}).items()):
        if query._crosses(rect, frame.area):
            regions.append(name)
            (x0, y0), (x1, y1) = frame.at(rect[0], rect[1]), frame.at(rect[2], rect[3])
            draw.rectangle((x0, y0, x1, y1), outline=INK, width=2)
            draw.text((max(x0, 0)+5, max(y0, 0)+3), name, font=font, fill=INK, stroke_width=2, stroke_fill=SOOT)
    if regions:
        legend.append(_swatch(INK, 'Região nomeada (contorno)'))
    if doc.world is not None:
        x, y = frame.at(*doc.world['spawn'])
        if 0 <= x < frame.columns and 0 <= y < frame.rows:
            for color, width in ((SOOT, 5), (INK, 2)):
                draw.line((x-8, y, x+8, y), fill=color, width=width)
                draw.line((x, y-8, x, y+8), fill=color, width=width)
            legend.append(_swatch(INK, 'Partida (cruz)'))
    return 'Minimapa', image, legend, dict(regions=regions)


def _height(doc, p, frame, options):
    space._world(doc)
    heights = _heights(doc, frame)
    inside = ~np.isnan(heights)
    if not inside.any():
        raise ValueError('a área fica fora da grade do mundo')
    low, high = float(heights[inside].min()), float(heights[inside].max())
    span = high-low
    filled = np.where(inside, heights, low)
    base = _ramp(_COOL, (filled-low)/span if span else np.zeros_like(filled))
    interval = None
    if span > .01:
        interval = _nice(span/12)
        lines = _edges(np.floor(filled/interval)) & inside
        base[lines] = base[lines]//2
    base[~inside] = BACKDROP
    labels = [f'{low+span*k/4:.2f} m' for k in range(5)] if span else [f'{low:.2f} m']
    return 'Alturas', Image.fromarray(_context(doc, frame, base)), _ramp_legend(_COOL, labels), dict(
        min=low, max=high, contour_interval=interval, unit='m')


def _density(doc, p, frame, options):
    x0, z0, x1, z1 = frame.area
    side = max(x1-x0, z1-z0)
    cell = p.get('cell', _nice(side/50))
    if type(cell) not in (int, float) or not isfinite(cell) or cell <= 0 or side/cell > MAX_CELLS:
        raise ValueError(f'--cell deve ser um número a partir de {side/MAX_CELLS:.4g} metros nesta área')
    options['cell'] = float(cell)
    nx, nz = (ceil(room/cell-1e-9) for room in (x1-x0, z1-z0))
    shapes = _shapes(doc, p, frame)
    at = [row['position'] for row in (shape.row for shape in shapes)
          if x0 <= row['position'][0] <= x1 and z0 <= row['position'][2] <= z1]
    points = np.array(at, np.float64).reshape(-1, 3)
    i = np.minimum(((points[:, 0]-x0)/cell).astype(np.int64), nx-1)
    j = np.minimum(((points[:, 2]-z0)/cell).astype(np.int64), nz-1)
    counts = np.bincount(j*nx+i, minlength=nx*nz).reshape(nz, nx)
    top = int(counts.max())
    colors = _ramp(_HOT, counts/max(top, 1))
    colors[counts == 0] = NEUTRAL
    xs, zs = frame.axes()
    base = colors[np.minimum(((zs-z0)/cell).astype(np.int64), nz-1)[:, None], np.minimum(((xs-x0)/cell).astype(np.int64), nx-1)]
    legend = [_swatch(NEUTRAL, '0 elementos')]
    if top:
        # Só contagens inteiras existem: a legenda mostra a cor exata de cada uma.
        steps = np.unique(np.linspace(1, top, 5).round().astype(int))
        legend += _ramp_legend(_ramp(_HOT, steps/top), [str(int(step)) for step in steps])
    peak = np.unravel_index(int(np.argmax(counts)), counts.shape)
    return f'Densidade por célula de {cell:g} m', Image.fromarray(_context(doc, frame, base)), legend, dict(
        total=len(at), max=top, max_at=[x0+(int(peak[1])+.5)*cell, z0+(int(peak[0])+.5)*cell] if top else None,
        mean=float(counts.mean()), unit='elementos por célula, pela posição')


def _collision(doc, p, frame, options):
    colors = dict(road=(150, 130, 84), water=(58, 104, 138), access=(94, 201, 98), solid=(214, 84, 58), forbidden=(236, 120, 236))
    outdoors, shapes = neighborhood.Outdoors(doc), _shapes(doc, dict(p, hidden=True), frame)
    image = Image.fromarray(_ground(frame, None, NEUTRAL))
    draw = ImageDraw.Draw(image)
    groups = defaultdict(list)
    for shape in shapes:
        if shape.solid:
            groups[{'roads': 'road', 'water': 'water'}.get(shape.row['layer'], 'solid')].append(shape)
    for name in ('road', 'water'):
        for shape in groups[name]:
            _draw(draw, frame, [*([shape.ring] if shape.ring else ()), *shape.polys], colors[name])
    door = pcg_space._DOOR
    accesses = [gate for gate in (*outdoors.gates, *((x-door, z-door, x+door, z+door) for x, z in outdoors.doors))
                if query._crosses(gate, frame.area)]
    for shape in groups['solid']:
        _draw(draw, frame, shape.polys, colors['solid'], outline=INK)
    # Os acessos vêm por cima, só no contorno: um sólido embaixo deles é o que se procura.
    for gate in accesses:
        draw.rectangle((*frame.at(gate[0], gate[1]), *frame.at(gate[2], gate[3])), outline=colors['access'], width=2)
    forbidden = {name: rule for name, rule in query._constraints(doc, frame.area).items() if rule.get('forbidden')}
    for rule in forbidden.values():
        _cross(draw, frame, rule['rect'], colors['forbidden'])
    legend = [_swatch(NEUTRAL, 'Livre')]
    legend += [_swatch(colors[name], label) for name, label, present in (
        ('solid', 'Sólido (cheio, contorno claro)', groups['solid']), ('road', 'Via ocupada', groups['road']),
        ('water', 'Água e margem', groups['water']), ('access', 'Acesso a manter livre (contorno)', accesses),
        ('forbidden', 'Área proibida (contorno com X)', forbidden)) if present]
    return 'Colisão e ocupação', image, legend, dict(
        solids=len(groups['solid']), roads=len(groups['road']), water=len(groups['water']), accesses=len(accesses),
        forbidden=sorted(forbidden))


def _light(doc, p, frame, options):
    outdoors, heights = neighborhood.Outdoors(doc), _heights(doc, frame)
    # Uma camada oculta continua fazendo teto e iluminando a cena.
    found = _styled(doc, outdoors, _shapes(doc, dict(hidden=True), frame))
    marks = Image.new('L', (frame.columns, frame.rows))
    draw = ImageDraw.Draw(marks)
    _draw(draw, frame, found.get('water', ()), 1)
    _draw(draw, frame, found.get('roof', ()), 2)
    marks = np.asarray(marks)
    natural = _natural(frame, heights, options, marks > 0)
    natural[marks == 2] = 0  # Sob o telhado só contam as lâmpadas.
    elevation = _daylight(options)[0]
    lamps, count = _artificial(doc, outdoors, frame, elevation)
    level = (natural+lamps)@LUMINANCE
    low, high = LIGHT_RANGE
    base = _ramp(_HOT, np.log(np.clip(level, low, high)/low)/np.log(high/low))
    labels = [f'{low*(high/low)**(k/4):.2g}' for k in range(5)]
    labels[0], labels[-1] = f'até {labels[0]}', f'{labels[-1]} ou mais'
    return 'Iluminação estimada no chão', Image.fromarray(_context(doc, frame, base, found)), _ramp_legend(_HOT, labels), dict(
        min=float(level.min()), mean=float(level.mean()), max=float(level.max()), lamps=count,
        sun_elevation=round(elevation, 2), unit='luminância linear relativa da engine, sem exposição; escala logarítmica fixa')


def _performance(doc, p, frame, options):
    import bar_cmd_perf  # Local: só este mapa depende da estimativa de custos.
    metric = p.get('metric', 'triangles')
    if not isinstance(metric, str) or metric not in METRICS:
        raise ValueError(f'--metric deve ser um destes: {", ".join(METRICS)}')
    options['metric'] = metric
    # O retângulo já resolvido vale também quando a cena não tem mundo.
    rows = bar_cmd_perf.costs(doc, dict(rect=frame.area))
    # Com parcelas desconhecidas, o valor da célula é só o mínimo já contado.
    partial = [row for row in rows if any(metric in item['metrics'] for item in row['unknown'])]
    peak = max(rows, key=lambda row: row[metric], default=None)
    top = peak[metric] if peak else 0
    base = Image.fromarray(_ground(frame, None, NEUTRAL))
    draw = ImageDraw.Draw(base)
    for row in rows:
        x0, z0, x1, z1 = row['rect']
        color = tuple(int(v) for v in _ramp(_HOT, row[metric]/top if top else 0.))
        draw.rectangle((*frame.at(x0, z0), *frame.at(x1, z1)), fill=color, outline=SOOT)
    for row in partial:
        _cross(draw, frame, row['rect'], FAINT)
    legend = _ramp_legend(_HOT, [_amount(metric, top*k/4) for k in range(5)]) if top else [_swatch(_HOT[0], _amount(metric, 0))]
    if partial:
        legend.append(_swatch(FAINT, 'Valor mínimo: falta parte do custo (X)'))
    return f'Custo estimado por célula: {METRICS[metric]}', Image.fromarray(_context(doc, frame, np.array(base))), legend, dict(
        estimated=True, cells=len(rows), partial=len(partial), max=top,
        max_cell=list(peak['cell']) if peak else None, unit='bytes' if metric.endswith('_bytes') else METRICS[metric])


def _amount(metric, value):
    if metric.endswith('_bytes'):
        return f'{value/2**20:.1f} MiB'
    return f'{value:,.0f}'.replace(',', '.')


_RENDER = {'aerial': _aerial, 'minimap': _minimap, 'height': _height, 'density': _density, 'collision': _collision,
           'light': _light, 'performance': _performance}


# Folha e arquivo

def _text_size(frame):
    return max(14, round(max(frame.columns, frame.rows)/64))


def _font(weight, size):
    # O traçado básico dá o mesmo texto com ou sem libraqm.
    return ImageFont.truetype(project._ENGINE_ASSETS / 'Fonts' / f'IBMPlexSans-{weight}.ttf', size,
                              layout_engine=ImageFont.Layout.BASIC)


def _wrap(text, font, width):
    lines = ['']
    for word in text.split():
        joined = f'{lines[-1]} {word}'.strip()
        if font.getlength(joined) <= width:
            lines[-1] = joined
            continue
        while font.getlength(word) > width:
            word = word[:-2]+'…'
        lines.append(word)
    return [line for line in lines if line]


def _sheet(doc, title, image, legend, frame, options):
    """Mapa com título, parâmetros, legenda e escala numa faixa abaixo; devolve também o canto do mapa na folha."""
    size = _text_size(frame)
    font, bold = _font('Regular', size), _font('SemiBold', round(size*1.3))
    pad, line = size, round(size*1.5)
    # Um mapa estreito ainda deixa largura para ler a legenda.
    width = max(frame.columns, size*34)
    room = width-2*pad
    x0, z0, x1, z1 = frame.area
    facts = [doc.path.name, f'X {x0:g} a {x1:g} m, Z {z0:g} a {z1:g} m', '+X à direita, +Z para baixo']
    if 'hour' in options:
        minutes = round(options['hour']*60)
        facts.append(f'{minutes//60:02d}:{minutes % 60:02d}, clima {options["weather"]}')
    heading, details = _wrap(title, bold, room), [text for fact in (' · '.join(facts), NOTE) for text in _wrap(fact, font, room)]
    placed, x, y = [], 0, 0
    for item in legend:
        label = _wrap(item['label'], font, room-line)[0]
        span = line+font.getlength(label)+size*1.5
        if x and x+span-size*1.5 > room:
            x, y = 0, y+line
        placed.append((x, y, item['color'], label))
        x += span
    top = frame.rows+pad
    keys = top+len(heading)*round(line*1.3)+len(details)*line+size//2
    bar = keys+y+line+size
    sheet = Image.new('RGB', (width, bar+line+pad//2), SOOT)
    corner = (width-frame.columns)//2, 0
    sheet.paste(image, corner)
    draw = ImageDraw.Draw(sheet)
    y = top
    for text in heading:
        draw.text((pad, y), text, font=bold, fill=INK)
        y += round(line*1.3)
    for text in details:
        draw.text((pad, y), text, font=font, fill=FAINT)
        y += line
    for x, y, color, label in placed:
        draw.rectangle((pad+x, keys+y+size//5, pad+x+size, keys+y+size//5+size), fill=tuple(color), outline=INK)
        draw.text((pad+x+line, keys+y), label, font=font, fill=INK)
    # A maior medida redonda que cabe em um terço do mapa.
    limit = frame.columns/frame.scale/3
    power = 10.**floor(log10(limit))
    length = max(step*power for step in (1, 2, 5) if step*power <= limit*(1+1e-9))
    end, middle = pad+length*frame.scale, bar+size*.7
    draw.line((pad, middle, end, middle), fill=INK, width=2)
    for x in (pad, end):
        draw.line((x, middle-size*.3, x, middle+size*.3), fill=INK, width=2)
    draw.text((end+size*.6, bar), f'{length:g} m', font=font, fill=INK)
    return sheet, corner


def _target(doc, p, kind, frame, options):
    if 'output' not in p:
        # A revisão entra no nome: capturas de antes e depois ficam lado a lado.
        name = editing.digest([studio.revision(doc), frame.area, frame.columns, frame.rows, options])[:16]
        return project.BUILD / 'bar' / 'maps' / editing.digest(str(doc.path)) / f'{kind}-{name}.png'
    if not isinstance(p['output'], str) or not p['output'].strip():
        raise ValueError('--output deve ser o caminho de um arquivo .png')
    path = Path(p['output']).expanduser().resolve()
    if path.suffix.lower() != '.png':
        raise ValueError('--output deve terminar em .png')
    if not path.parent.is_dir():
        raise ValueError(f'--output: pasta inexistente: {path.parent}')
    if path.exists() and not _captured(path):
        raise ValueError(f'--output: {path} já existe e não é uma captura; escolha outro nome')
    return path


def _captured(path):
    if not path.is_file():
        return False
    try:
        with Image.open(path) as image:
            return image.info.get('Software') == STAMP
    except OSError:  # Não é uma imagem.
        return False


def _save(path, sheet):
    info = PngImagePlugin.PngInfo()
    info.add_text('Software', STAMP)
    data = BytesIO()
    sheet.save(data, 'PNG', pnginfo=info)
    if project.BUILD in path.parents:
        path.parent.mkdir(parents=True, exist_ok=True)
    with NamedTemporaryFile(dir=path.parent, suffix='.png', delete=False) as file:
        try:
            file.write(data.getbuffer())
            file.close()
            os.replace(file.name, path)
        finally:
            file.close()
            Path(file.name).unlink(missing_ok=True)
