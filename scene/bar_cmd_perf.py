"""Comandos `region cells|streaming|lod|budget|configure` e `inspect performance` do BAR CLI.

Tudo aqui é estimativa de autoria: nenhum número vem do jogo em execução. Os totais somam só o conhecido; o que
depende do pacote preparado aparece em `unknown`. Metros em XZ globais e bytes. A célula é a região da grade do mundo, a mesma
que o jogo carrega como família de terreno; sem mundo, é o setor de 48 m do exterior.
"""
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from functools import lru_cache
from itertools import product
from math import ceil, floor, hypot, isfinite
from typing import NamedTuple

import numpy as np

import bake
import bar_cmd_query
import bar_cmd_space as space
import library
import models
import neighborhood
import pcg_schema
import sectors
import studio
import terrain
import terrain_cover
import terrain_grid
import terrain_mesh
import terrain_ops

METRICS = ('triangles', 'draw_calls', 'ram_bytes', 'vram_bytes')
INDEX = 4  # Bytes de um índice.
EYE = 1.7  # Altura padrão da câmera sobre o relevo, em metros.
COUNT, MAX_COUNT = 10, 100
MAX_SAMPLES = 2**22  # Amostras de relevo simplificadas por consulta.
# Os mesmos valores de src/world/sectors.cpp, em metros.
SLACK, PREFETCH, RETENTION = 2., 14., 32.
FACADE = 36.  # Distances::facade, em src/world/finishes.hpp.
KINDS = ('base', 'near', 'far', 'very_far', 'last')
SETTINGS = ('view', 'detail', 'budget', 'small')

BASIS = ('Estimativa no detalhe máximo, no passe principal e sem recorte de câmera. Não inclui sombras, sondas, '
         'pré-passe de profundidade, texturas compartilhadas nem peças móveis da vida do bairro. '
         'A RAM do relevo segue terrain_grid.estimate')
_PACKAGE = 'a malha só é conhecida no pacote preparado'
UNKNOWN = {
    'playable': (METRICS, f'casa jogável: {_PACKAGE}'),
    'scenery': (METRICS, f'construção de cenário: {_PACKAGE}'),
    'street': (METRICS, f'via, calçada e mobiliário: {_PACKAGE}'),
    'river': (METRICS, f'superfície de água: {_PACKAGE}'),
    'lake': (METRICS, f'superfície de água: {_PACKAGE}'),
    'npc': (METRICS, 'personagem: o custo depende do elenco e da pose na partida'),
    'model': (('ram_bytes',), 'modelo: as estruturas de CPU por instância só existem no jogo'),
}
MEASURED = dict(available=False, **dict.fromkeys(('fps', 'gpu_ms', *METRICS)),
                reason='esta consulta não executa o jogo nem lê perfis anteriores',
                how='./engine/run profile gpu mede a rota fixa do perfil; ./engine/run live state consulta uma sessão aberta')

_AREA = '--region NOME ou --rect X0,Z0,X1,Z1 (m); --relative REGIÃO|ID|X,Z desloca o retângulo'
_LIMITS = '\'{"triangles":N,"draw_calls":N,"ram_bytes":N,"vram_bytes":N}\', com ao menos um limite maior que zero'
_CAMERA = ('--height Y (m globais; padrão: relevo + '
           f'{EYE} m); --house CASA usa a distância de fachada dessa casa como primária')
_RANGE = studio.EXTERIOR_RANGE
COMMANDS = {
    'region cells': f'Listar células que tocam a área, com custo estimado, fontes e custos desconhecidos: {_AREA} '
                    f'(padrão: a cena inteira); --budget {_LIMITS}, por célula. Sem mundo, só aparecem as ocupadas',
    'region streaming': 'Estimar o que o relevo carrega para uma câmera parada, partindo da memória vazia: --at X,Z (m); '
                        f'{_CAMERA}; {_AREA} limita as células. Compara com a reserva de vídeo. Exige mundo ligado; '
                        f'até {MAX_SAMPLES} amostras de relevo',
    'region lod': f'Listar níveis de detalhe do relevo, com distâncias, triângulos e bytes: {_AREA} (padrão: a grade); '
                  f'--at X,Z (m) escolhe o nível para uma câmera; {_CAMERA}. Exige mundo ligado; até {MAX_SAMPLES} '
                  'amostras de relevo',
    'region budget': f'Somar o custo estimado da área e apontar excessos: {_AREA} (padrão: a cena inteira); '
                     f'--budget {_LIMITS}, para a área toda. Modelos repetidos contam uma vez na memória de vídeo',
    'region configure': 'Ajustar o carregamento do bairro inteiro; ao menos um, e null volta ao padrão: '
                        f'--view {_RANGE["view"][1]} a {_RANGE["view"][2]} (m); '
                        f'--detail {_RANGE["detail"][1]} a {_RANGE["detail"][2]} (multiplica as distâncias de troca); '
                        f'--budget {_RANGE["budget"][1]} a {_RANGE["budget"][2]} (MiB de vídeo, inteiro); '
                        f'--small {_RANGE["small"][1]} a {_RANGE["small"][2]} (m; 0 não recorta detalhes pequenos)',
    'inspect performance': f'Resumir custo estimado, células mais pesadas, atlas e reserva: {_AREA} (padrão: a cena '
                           f'inteira); --budget {_LIMITS}, por célula; --count 1 a {MAX_COUNT} células (padrão {COUNT}). '
                           'Medições em execução aparecem como indisponíveis',
}
_PLACE = {'region', 'rect', 'relative'}
_OPTIONS = {
    'region cells': _PLACE | {'budget'},
    'region streaming': _PLACE | {'at', 'height', 'house'},
    'region lod': _PLACE | {'at', 'height', 'house'},
    'region budget': _PLACE | {'budget'},
    'region configure': set(SETTINGS),
    'inspect performance': _PLACE | {'budget', 'count'},
}


def execute(doc, name, p):
    if name not in COMMANDS:
        raise ValueError(f'comando desconhecido: {name}')
    extra = sorted(p.keys() - _OPTIONS[name] - space._SHARED)
    if extra:
        raise ValueError(f'{name}: opções desconhecidas: {", ".join("--" + item.replace("_", "-") for item in extra)}')
    space._district(doc)
    return _HANDLERS[name](doc, p)


def costs(doc, p):
    """Custo estimado de cada célula que toca `region` ou `rect` de `p`; sem os dois, da cena inteira.

    Cada dict traz cell [i,j], rect [xmin,zmin,xmax,zmax], as METRICS conhecidas, `sources` com as parcelas,
    `unknown` com o que falta somar, `exceeded` com os limites de `p['budget']` ultrapassados e `undetermined` com os
    que o desconhecido impede de aprovar. Um modelo repetido conta em cada célula: não some a memória de vídeo delas."""
    space._district(doc)
    limits = _limits(p)
    frame = _frame(doc)
    return [_row(frame, at, load, limits) for at, load in _loads(doc, frame, _area(doc, p))]


# Células

class _Frame(NamedTuple):
    """Divisão do plano em células quadradas; `count` é o tamanho da grade em regiões, quando há mundo."""
    x: float
    z: float
    span: float
    limits: list | None = None
    count: tuple | None = None

    def at(self, x, z):
        return floor((x-self.x)/self.span), floor((z-self.z)/self.span)

    def window(self, area):
        """Índices (i0, j0, i1, j1) das células que a área toca, com fim exclusivo."""
        x0, z0, x1, z1 = area
        i, j = self.at(x0, z0)
        return (i, j, max(ceil((x1-self.x)/self.span), i+1), max(ceil((z1-self.z)/self.span), j+1))

    def grid_window(self, area):
        """O mesmo, só com as regiões da grade; a janela pode ficar vazia."""
        if area is None:
            return 0, 0, *self.count
        i0, j0, i1, j1 = self.window(area)
        return max(i0, 0), max(j0, 0), min(i1, self.count[0]), min(j1, self.count[1])

    def rect(self, at):
        i, j = at
        x0, z0 = self.x+i*self.span, self.z+j*self.span
        x1, z1 = x0+self.span, z0+self.span
        if self.count and 0 <= i < self.count[0] and 0 <= j < self.count[1]:
            x1, z1 = min(x1, self.limits[2]), min(z1, self.limits[3])
        return [x0, z0, x1, z1]


@dataclass
class _Load:
    """O que uma célula, ou a soma de várias, contém."""
    terrain: Counter = field(default_factory=Counter)  # (células em X, células em Z) da região.
    plants: Counter = field(default_factory=Counter)  # GLB das instâncias do PCG, desenhadas em grupo.
    placed: Counter = field(default_factory=Counter)  # GLB das demais instâncias, uma a uma.
    unknown: defaultdict = field(default_factory=lambda: defaultdict(set))  # Tipo -> IDs.


def _frame(doc):
    if doc.world is None:
        return _Frame(0., 0., sectors.SIZE)
    grid = doc.world['grid']
    nx, nz = terrain_grid.validate_grid(grid)
    region = grid['region']
    x, z = (float(v) for v in grid['origin'])
    return _Frame(x, z, region*float(grid['spacing']), space._extent(grid), (-(-nx//region), -(-nz//region)))


def _area(doc, p):
    """Retângulo pedido, ou None para a cena inteira."""
    if 'region' in p or 'rect' in p:
        return space.rect(doc, p)
    if 'relative' in p and 'at' not in p:
        raise ValueError('--relative exige --rect ou --at')
    return None


def _loads(doc, frame, area):
    """Pares (célula, _Load) em ordem; os elementos são lidos uma única vez e distribuídos pelas células."""
    loads = defaultdict(_Load)
    world = doc.world
    active = world is not None and world['enabled']
    if active:
        nx, nz = terrain_grid.validate_grid(world['grid'])
        region = world['grid']['region']
        i0, j0, i1, j1 = frame.grid_window(area)
        for i, j in product(range(i0, i1), range(j0, j1)):
            loads[i, j].terrain[min(region, nx-i*region), min(region, nz-j*region)] += 1
    bounds = frame.window(area) if area is not None else None
    data = studio.contents(doc.data)
    plants, files = neighborhood.pcg_items(world), {}
    for row in bar_cmd_query.objects(doc):
        ident, kind = row['id'], row['kind']
        if ident in plants or ident in data['instances']:
            at = frame.at(row['position'][0], row['position'][2])
            if bounds and not (bounds[0] <= at[0] < bounds[2] and bounds[1] <= at[1] < bounds[3]):
                continue
            generated = ident in plants
            resource = (plants if generated else data['instances'])[ident]['resource']
            if resource not in files:
                files[resource] = (neighborhood._pcg_resource(doc, data, resource) if generated else
                                   models.source(doc.path.parent, data['imports'], resource))
            load = loads[at]
            (load.plants if generated else load.placed)[files[resource]] += 1
            load.unknown['model'].add(ident)
        elif kind in UNKNOWN:
            # Sem malha para repartir, a falta vale para toda célula que a caixa do elemento toca.
            i0, j0, i1, j1 = frame.window(row['rect'])
            if bounds:
                i0, j0, i1, j1 = max(i0, bounds[0]), max(j0, bounds[1]), min(i1, bounds[2]), min(j1, bounds[3])
            for at in product(range(i0, i1), range(j0, j1)):
                loads[at].unknown[kind].add(ident)
    return sorted(loads.items(), key=lambda item: item[0])


def _merge(loads):
    total = _Load()
    for load in loads:
        total.terrain.update(load.terrain)
        total.plants.update(load.plants)
        total.placed.update(load.placed)
        for kind, idents in load.unknown.items():
            total.unknown[kind] |= idents
    return total


# Custos

@lru_cache(maxsize=None)
def _terrain(nx, nz):
    """METRICS de uma região com nx × nz células, pela fórmula de terrain_mesh.pieces: um lote por região."""
    triangles = 2*nx*nz
    grid = dict(origin=[0, 0], size=[nx, nz], spacing=1, region=max(nx, nz))
    return (triangles, 1, terrain_grid.estimate(grid)['ram_bytes'],
            sectors.VERTEX*(nx+1)*(nz+1) + 3*INDEX*triangles)


def _model(file):
    return _read_model(file, tuple(library._signature(file)))


@lru_cache(maxsize=256)
def _read_model(file, signature):
    """(triângulos, bytes de malha, tem vidro) de um GLB, só pelas contagens declaradas."""
    glb = bake.Glb(file)
    accessors, materials = glb.data['accessors'], glb.data.get('materials', ())
    vertices = triangles = 0
    glass = False
    for primitive, _ in glb.primitives(np.eye(4)):
        points = accessors[primitive['attributes']['POSITION']]['count']
        corners = accessors[primitive['indices']]['count'] if 'indices' in primitive else points
        faces = corners//3 if primitive.get('mode', 4) == 4 else max(corners-2, 0)
        triangles += faces
        # Sem normais, o preparo separa os vértices de cada face.
        vertices += points if 'NORMAL' in primitive['attributes'] else 3*faces
        if 'material' in primitive:
            glass |= materials[primitive['material']].get('alphaMode', 'OPAQUE') == 'BLEND'
    return triangles, sectors.VERTEX*vertices + 3*INDEX*triangles, glass


def _sources(load):
    result = {}
    if load.terrain:
        totals = [0]*len(METRICS)
        for shape, count in load.terrain.items():
            for k, value in enumerate(_terrain(*shape)):
                totals[k] += count*value
        result['terrain'] = dict(zip(METRICS, totals), regions=load.terrain.total())
    files = load.plants.keys() | load.placed.keys()
    if files:
        triangles = calls = video = 0
        for file in files:
            faces, size, glass = _model(file)
            plants, placed = load.plants[file], load.placed[file]
            triangles += faces*(plants+placed)
            # O vidro entra nos passes opaco e transparente e não aceita desenho em grupo.
            calls += 2*(plants+placed) if glass else placed + (plants > 0)
            video += size
        # Sem ram_bytes: a parcela é desconhecida, não zero.
        result['models'] = dict(triangles=triangles, draw_calls=calls, vram_bytes=video, resources=len(files),
                                instances=load.plants.total()+load.placed.total())
    return result


def _limits(p):
    if 'budget' not in p:
        return {}
    value = p['budget']
    if not isinstance(value, dict) or not value or value.keys() - set(METRICS):
        raise ValueError(f'--budget deve ser um objeto JSON com {", ".join(METRICS)}')
    for name, limit in value.items():
        if type(limit) not in (int, float) or not isfinite(limit) or limit <= 0:
            raise ValueError(f'--budget: {name} deve ser um número maior que zero')
    return value


def _summary(load, limits):
    sources = _sources(load)
    totals = {name: sum(source.get(name, 0) for source in sources.values()) for name in METRICS}
    unknown = [dict(kind=kind, count=len(idents), metrics=list(UNKNOWN[kind][0]), reason=UNKNOWN[kind][1])
               for kind, idents in sorted(load.unknown.items())]
    missing = {name for item in unknown for name in item['metrics']}
    exceeded = {name: dict(limit=limit, estimate=totals[name], over=totals[name]-limit)
                for name, limit in limits.items() if totals[name] > limit}
    return dict(totals, estimated=True, sources=sources, unknown=unknown, exceeded=exceeded,
                undetermined=[name for name in limits if name not in exceeded and name in missing])


def _row(frame, at, load, limits):
    return dict(cell=list(at), rect=frame.rect(at)) | _summary(load, limits)


# Carregamento e níveis de detalhe

def _settings(doc, p):
    """Ajustes vigentes do exterior e o fator que multiplica as distâncias de troca."""
    data = studio.contents(doc.data)
    exterior = data.get('exterior', {})
    result = {name: exterior.get(name, _RANGE[name][0]) for name in SETTINGS}
    facades = {house: item['distances']['facade'] for house, item in data.get('finishes', {}).items()
               if 'facade' in item.get('distances', {})}
    facade = FACADE
    if 'house' in p:
        house = space._text(p['house'], 'house')
        if house not in doc.buildings or doc.buildings[house].entities[house].components['classification'] != 'playable':
            raise ValueError(f'casa jogável não encontrada: {house}')
        facade = facades.get(house, FACADE)
    result.update(scale=result['detail']*facade/FACADE, reserve_bytes=int(result['budget'])*2**20)
    if facades and 'house' not in p:
        result['facades'] = facades  # A primária do preparo pode mudar o fator; --house aplica a dela.
    return result


def _active(doc):
    world = space._world(doc)
    if not world['enabled']:
        raise ValueError('o mundo está desligado: o relevo não é carregado no jogo')
    return world


def _camera(doc, p):
    """Posição [x, y, z] da câmera, ou None sem --at."""
    if 'at' not in p:
        if 'height' in p:
            raise ValueError('--height exige --at')
        return None
    x, z = space.point(doc, p)
    if 'height' in p:
        y = p['height']
        if type(y) not in (int, float) or not isfinite(y):
            raise ValueError('--height deve ser um número em metros')
        return [x, y, z]
    surface = terrain_ops.sample(doc.world, x, z)
    if surface is None:
        raise ValueError(f'o ponto {[x, z]} fica fora da grade; informe --height')
    return [x, surface.height+EYE, z]


class _Level(NamedTuple):
    kind: str
    near: float
    far: float  # Zero no último nível: vale até o alcance de visão.
    triangles: int
    bytes: int


def _families(doc, frame, window, eye=None, reach=None):
    """(célula, distância até a câmera, níveis) de cada região da janela, simplificada como no preparo.

    Com `reach`, pula em planta as que ficam mais longe. A distância é None sem câmera."""
    world = doc.world
    grid, region = world['grid'], world['grid']['region']
    nx, nz = terrain_grid.validate_grid(grid)
    i0, j0, i1, j1 = window
    if i0 >= i1 or j0 >= j1:
        return
    # Uma amostra a mais de cada lado, como em terrain_mesh.pieces.
    left, top = max(i0*region-1, 0), max(j0*region-1, 0)
    right, bottom = min(i1*region+1, nx), min(j1*region+1, nz)
    if (right-left+1)*(bottom-top+1) > MAX_SAMPLES:
        raise ValueError(f'área com mais de {MAX_SAMPLES} amostras de relevo; reduza-a com --region ou --rect')
    bounds = left, top, right, bottom
    heights = terrain.compose(world, bounds=bounds, imported=terrain.imported(world))
    heights = terrain_cover.Cover(neighborhood.Outdoors(doc)).lower(heights, bounds)
    for i, j in product(range(i0, i1), range(j0, j1)):
        if reach is not None and _planar(frame.rect((i, j)), eye) >= reach:
            continue
        a, b = i*region, j*region
        c, d = min(a+region, nx), min(b+region, nz)
        halo = max(a-1, 0), max(b-1, 0), min(c+1, nx), min(d+1, nz)
        part = heights[halo[1]-top:halo[3]-top+1, halo[0]-left:halo[2]-left+1]
        mesh = terrain_mesh._mesh(bake.make_mesh, grid, 0, (a, b, c, d), halo, part)
        levels = []
        for chunk in sectors.terrain_family((i, j), terrain_mesh.levels(mesh)):
            _, one = chunk.parts[0]
            levels.append(_Level(KINDS[chunk.kind], *chunk.reach, one.indices.size//3,
                                 sectors.VERTEX*len(one.vertices) + INDEX*one.indices.size))
        away = None
        if eye is not None:
            points = mesh.vertices[:, :3]
            gap = np.maximum(np.maximum(points.min(axis=0)-eye, eye-points.max(axis=0)), 0)
            away = float(np.linalg.norm(gap))
        yield (i, j), away, levels


def _planar(rect, eye):
    x0, z0, x1, z1 = rect
    return hypot(max(x0-eye[0], 0, eye[0]-x1), max(z0-eye[2], 0, eye[2]-z1))


def _choose(levels, away, settings):
    """(nível desenhado, níveis pedidos) da família, como em Sectors::rank com a memória vazia."""
    least = len(levels)-1
    if away >= settings['view']:
        return None, []
    wanted = [least]
    for n, level in enumerate(levels[:-1]):
        edge = level.far*settings['scale']-SLACK
        if away < edge:
            return n, [*wanted, n]
        if away < edge+PREFETCH:
            wanted.append(n)
    return least, wanted


def _region_streaming(doc, p):
    _active(doc)
    if 'at' not in p:
        raise ValueError('informe --at X,Z')
    frame, settings, eye, area = _frame(doc), _settings(doc, p), _camera(doc, p), _area(doc, p)
    reach = settings['view']+RETENTION
    x, _, z = eye
    window = frame.grid_window([x-reach, z-reach, x+reach, z+reach])
    if area is not None:
        other = frame.grid_window(area)
        window = *map(max, window[:2], other[:2]), *map(min, window[2:], other[2:])
    cells, states = [], Counter()
    unit = sectors.VERTEX  # A reserva é repartida em unidades de um vértice.
    essential = requested = triangles = 0
    for at, away, levels in _families(doc, frame, window, eye, reach):
        if away >= reach:
            continue
        shown, wanted = _choose(levels, away, settings)
        state = 'retained' if shown is None else 'requested'
        states[state] += 1
        size = sum(-(-levels[n].bytes//unit)*unit for n in wanted)
        if shown is not None:
            essential += -(-levels[-1].bytes//unit)*unit
            requested += size
            triangles += levels[shown].triangles
        cells.append(dict(cell=list(at), rect=frame.rect(at), distance=away, state=state,
                          level=None if shown is None else levels[shown].kind,
                          levels=[levels[n].kind for n in wanted], bytes=size))
    cells.sort(key=lambda item: (item['distance'], item['cell']))
    bounds = frame.window(area) if area is not None else None
    others = Counter()
    for row in bar_cmd_query.objects(doc):
        if row['kind'] not in ('scenery', 'street', 'river', 'lake') or _planar(row['rect'], eye) >= settings['view']:
            continue
        i0, j0, i1, j1 = frame.window(row['rect'])
        if bounds is None or i0 < bounds[2] and bounds[0] < i1 and j0 < bounds[3] and bounds[1] < j1:
            others[row['kind']] += 1
    reserve = settings['reserve_bytes']
    warnings = []
    if essential > reserve:
        warnings.append('a cobertura mínima do relevo excede a reserva: o jogo recusa a cena nesta câmera')
    elif requested > reserve:
        warnings.append('os níveis pedidos excedem a reserva: parte do relevo fica no nível mais simples')
    if others:
        warnings.append('construções, ruas e água dividem a mesma reserva e não entram na soma')
    if area is not None:
        warnings.append('a soma cobre só as células da área pedida, não tudo o que a câmera carrega')
    return dict(camera=eye, settings=settings, estimated=True,
                basis='Câmera parada e memória inicialmente vazia; `retained` só fica na memória se já estava carregada',
                states=dict(states), essential_bytes=essential, requested_bytes=requested, triangles=triangles,
                over_bytes=max(requested-reserve, 0),
                unknown=[dict(kind=kind, count=count, metrics=['vram_bytes'], reason=UNKNOWN[kind][1])
                         for kind, count in sorted(others.items())],
                measured=MEASURED, warnings=warnings, cells=cells)


def _region_lod(doc, p):
    world = _active(doc)
    frame, settings, eye, area = _frame(doc), _settings(doc, p), _camera(doc, p), _area(doc, p)
    scale = settings['scale']
    cells, single = [], 0
    for at, away, levels in _families(doc, frame, frame.grid_window(area), eye):
        single += len(levels) == 1
        row = dict(cell=list(at), rect=frame.rect(at),
                   levels=[dict(kind=level.kind, start=level.near*scale, end=level.far*scale or None,
                                triangles=level.triangles, bytes=level.bytes) for level in levels])
        if eye is not None:
            shown, _ = _choose(levels, away, settings)
            row.update(distance=away, level=None if shown is None else levels[shown].kind)
        cells.append(row)
    graphs = world['pcg']['graphs'] if 'pcg' in world else {}
    result = dict(settings=settings, estimated=True,
                  basis='Níveis simplificados do relevo atual, pela mesma rotina do preparo; distâncias em metros. '
                        f'A troca tem folga de {SLACK:g} m para cada lado',
                  facades=dict(swap=sectors.SWAP*scale, reason=f'construções de cenário: {_PACKAGE}'),
                  impostors=[dict(resource=resource, start=start, end=1.25*start)
                             for resource, start in sorted(pcg_schema.impostors(graphs).items())],
                  single_level=single, total=len(cells), cells=cells)
    return result if eye is None else dict(camera=eye) | result


# Orçamento

def _region_cells(doc, p):
    rows = costs(doc, p)
    return dict(area=_area(doc, p), cell_size=_frame(doc).span, basis=BASIS, total=len(rows), cells=rows)


def _region_budget(doc, p):
    limits, area = _limits(p), _area(doc, p)
    loads = _loads(doc, _frame(doc), area)
    return dict(area=area, cells=len(loads), limits=limits, basis=BASIS,
                total=_summary(_merge(load for _, load in loads), limits),
                settings=_settings(doc, p), measured=MEASURED)


def _region_configure(doc, p):
    patch = {name: p[name] for name in SETTINGS if name in p}
    if not patch:
        raise ValueError(f'informe ao menos um: {", ".join("--" + name for name in SETTINGS)}')
    return dict(steps=[dict(studio=dict(exterior=patch))], exterior=patch)


def _inspect_performance(doc, p):
    count = p.get('count', COUNT)
    if type(count) is not int or not 1 <= count <= MAX_COUNT:
        raise ValueError(f'--count deve ser um inteiro de 1 a {MAX_COUNT}')
    limits, area, frame = _limits(p), _area(doc, p), _frame(doc)
    loads = _loads(doc, frame, area)
    rows = [_row(frame, at, load, limits) for at, load in loads]
    exceeding = sum(bool(row['exceeded']) for row in rows)
    undetermined = sum(bool(row['undetermined']) and not row['exceeded'] for row in rows)
    rows.sort(key=lambda row: (-len(row['exceeded']), -row['triangles'], row['cell']))
    world, warnings = doc.world, []
    data = studio.contents(doc.data)
    try:
        atlas = neighborhood.terrain_budget(doc, data, world) or neighborhood.terrain_capacity(doc, data)
    except ValueError as error:
        atlas = None
        warnings.append(str(error))
    if world is not None and not world['enabled']:
        warnings.append('mundo desligado: relevo e PCG não entram na soma')
    return dict(area=area, cells=len(rows), limits=limits, exceeding=exceeding, undetermined=undetermined, basis=BASIS,
                total=_summary(_merge(load for _, load in loads), {}), heaviest=rows[:count],
                world=None if world is None else dict(terrain_grid.estimate(world['grid']), estimated=True),
                atlas=atlas, settings=_settings(doc, p), measured=MEASURED, warnings=warnings)


_HANDLERS = {
    'region cells': _region_cells,
    'region streaming': _region_streaming,
    'region lod': _region_lod,
    'region budget': _region_budget,
    'region configure': _region_configure,
    'inspect performance': _inspect_performance,
}
