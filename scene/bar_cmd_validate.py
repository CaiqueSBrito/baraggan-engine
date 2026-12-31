"""Comandos `validate world` e `inspect navigation` do BAR CLI: problemas espaciais com ID, coordenada e método.

Metros em XZ globais e graus de declive. Os elementos são os de `bar_cmd_query.objects`, lidos aqui com o corpo de cada
um; o relevo vem de `terrain.compose` e `terrain_ops.sample_many`. As recusas são as mesmas do editor. Nada grava.
"""
from collections import Counter
from heapq import heappop, heappush
from math import atan2, ceil, floor, hypot, pi, radians, sqrt, tan
from typing import NamedTuple

import numpy as np

import bar_cmd_query as query
import bar_cmd_space as space
import district
import neighborhood
import pcg_space
import polygons
import scenery
from structure import Invalid, bounds
import studio
import terrain
import terrain_access
import terrain_grid
import terrain_ops
import terrain_profile

TOLERANCE = .1  # Vão sob a base e invasão entre sólidos aceitos, em metros.
STEP, MIN_STEP, MAX_STEP = .5, .1, 10.
FINE_STEP = .6  # Até este passo, um portão ou uma porta sempre cabe na grade de navegação.
MAX_CELLS = 2**22  # Células de navegação por consulta.
PIT_DEPTH, PIT_AREA = 1., 25.  # Profundidade mínima (m) e área em que ela é medida (m²).
MAX_PITS = 100000  # Pontos baixos examinados por consulta.
MAX_HOLES = 200  # Amostras não finitas isoladas uma a uma; depois delas, só o bloco.
_FLOOR = 3.  # Pé-direito das casas jogáveis, em metros.
_SLOPE, _WATER, _SOLID = 1, 2, 3

_AREA = '--region NOME ou --rect X0,Z0,X1,Z1 (m); --relative REGIÃO|ID|X,Z desloca o retângulo'
_WALK = (f'--slope-max graus (0 a 90, padrão {terrain_ops.MAX_SPAWN_SLOPE:g}); --step m da grade de navegação '
         f'({MIN_STEP:g} a {MAX_STEP:g}, padrão {STEP:g}, maior se a área passar de {MAX_CELLS} células)')
COMMANDS = {
    'validate world': f'Localizar objetos flutuantes, sólidos sobrepostos, buracos e caminhos inacessíveis: {_AREA} '
                      '(padrão: a grade); --tolerance m de vão sob a base e de invasão entre sólidos (0 a 10, padrão '
                      f'{TOLERANCE:g}); --hole-depth m (0.01 a 1000, padrão {PIT_DEPTH:g}); {_WALK}. issues traz '
                      'category, severity, ids, position [x,y,z] e message; não grava',
    'inspect navigation': 'Conferir a pé, do ponto inicial até portões, portas externas, pessoas e objetos ao ar livre: '
                          f'{_AREA} (padrão: a grade ou o bairro); --from e --to, cada um ID ou [X,Z] (padrões: o spawn '
                          f'e todos os alvos); --relative vale também para os pares; {_WALK}',
}
_PLACE = {'region', 'rect', 'relative'}
_OPTIONS = {
    'validate world': _PLACE | {'tolerance', 'hole_depth', 'slope_max', 'step'},
    'inspect navigation': _PLACE | {'from', 'to', 'slope_max', 'step'},
}
# Opções da transação, tratadas por bar_cli e bar_tx.
_SHARED = {'revision', 'preview', 'batch', 'agent'}


def execute(doc, name, p):
    if name not in COMMANDS:
        raise ValueError(f'comando desconhecido: {name}')
    extra = sorted(p.keys() - _OPTIONS[name] - _SHARED)
    if extra:
        raise ValueError(f'{name}: opções desconhecidas: {", ".join("--" + item.replace("_", "-") for item in extra)}')
    return _HANDLERS[name](doc, p)


def _issue(category, severity, ids, position, message, **fields):
    return dict(category=category, severity=severity, ids=ids,
                position=None if position is None else [None if v is None else float(v) for v in position],
                message=message, **fields)


# Leitura da cena

class _Scene:
    def __init__(self, doc):
        self.doc, self.world = doc, doc.world
        self.data = studio.contents(doc.data)
        self.items = studio.entities(doc, self.data)
        self.shapes = list(query._shapes(doc))
        self.outdoors = neighborhood.Outdoors(doc)
        self.generated = query._generated(self.world)
        self.models, self.missing = {}, {}
        for ident, item in self.generated.items():
            if item['resource'] in self.missing:
                continue
            try:
                self.models[ident] = query._model(doc, self.data, ident, item, item['position'])
            except ValueError as error:
                self.missing[item['resource']] = ident, error

    def rug(self, ident):
        return self.items.get(ident, {}).get('role') == 'rug'


def _area(doc, p):
    """Área consultada, recortada na grade quando há mundo."""
    if doc.world is None:
        return space.rect(doc, p) if p.keys() & {'region', 'rect'} else [float(v) for v in neighborhood.ground(doc)]
    return query._clip(space.rect(doc, p), space._extent(doc.world['grid']))


def _within(area, x, z):
    return area[0] <= x <= area[2] and area[1] <= z <= area[3]


class _Relief(NamedTuple):
    origin: tuple
    spacing: float
    heights: np.ndarray  # [j, i]; NaN onde o relevo não é finito.
    holes: list  # Blocos (x0, z0, x1, z1) sem altura finita.


def _relief(world, area):
    grid = world['grid']
    nx, nz = terrain_grid.validate_grid(grid)
    s = float(grid['spacing'])
    ox, oz = (float(v) for v in grid['origin'])
    i0, j0 = max(floor((area[0]-ox)/s+1e-6), 0), max(floor((area[1]-oz)/s+1e-6), 0)
    i1, j1 = min(ceil((area[2]-ox)/s-1e-6), nx), min(ceil((area[3]-oz)/s-1e-6), nz)
    i0, j0 = min(i0, nx-1), min(j0, nz-1)
    i1, j1 = max(i1, i0+1), max(j1, j0+1)
    if (i1-i0+1)*(j1-j0+1) > query.MAX_SAMPLES:
        raise ValueError(f'área com mais de {query.MAX_SAMPLES} amostras de relevo; reduza-a com --region ou --rect')
    blocks = []
    heights = _compose(world, (i0, j0, i1, j1), terrain.imported(world), blocks)
    holes = [(ox+a*s, oz+b*s, ox+c*s, oz+d*s) for a, b, c, d in blocks]
    return _Relief((ox+i0*s, oz+j0*s), s, heights, holes)


def _compose(world, window, raw, holes):
    """Composição que isola as amostras não finitas, em vez de recusar a janela inteira."""
    try:
        return terrain.compose(world, bounds=window, imported=raw)
    except Invalid as error:
        if error.detail['field'] != 'height':
            raise
    i0, j0, i1, j1 = window
    if i0 == i1 and j0 == j1 or len(holes) >= MAX_HOLES:
        holes.append(window)
        return np.full((j1-j0+1, i1-i0+1), np.nan, dtype=np.float32)
    if i1-i0 >= j1-j0:
        middle = (i0+i1)//2
        parts, axis = ((i0, j0, middle, j1), (middle+1, j0, i1, j1)), 1
    else:
        middle = (j0+j1)//2
        parts, axis = ((i0, j0, i1, middle), (i0, middle+1, i1, j1)), 0
    return np.concatenate([_compose(world, part, raw, holes) for part in parts], axis=axis)


def _grounds(world, points):
    """Altura do chão por ponto; None sem terreno finito. Sem mundo, o bairro é plano na cota zero."""
    if world is None:
        return dict.fromkeys(points, 0.)
    try:
        return {point: surface and surface.height for point, surface in terrain_ops.sample_many(world, points).items()}
    except Invalid as error:
        if error.detail['field'] != 'height':
            raise
    if len(points) == 1:
        return {points[0]: None}
    # Um buraco invalida a janela toda: a divisão conserva a leitura dos outros pontos.
    points = sorted(points)
    middle = len(points)//2
    return _grounds(world, points[:middle]) | _grounds(world, points[middle:])


# Objetos flutuantes

def _floating(scene, area, tolerance):
    lots, bodies = [], []
    for shape in scene.shapes:
        if not query._touches(shape, area):
            continue
        if shape.row['kind'] in query.BUILDINGS:
            plot = shape.polys[0]
            points = [*plot, *(((a+c)/2, (b+d)/2) for (a, b), (c, d) in zip(plot, plot[1:]+plot[:1])),
                      polygons.centroid(plot)]
            lots.append((shape.row, shape.row['position'][1], points))
        elif shape.row['id'] in scene.generated and shape.row['kind'] == 'pcg':
            x, y, z = shape.row['position']
            model = scene.models.get(shape.row['id'])
            lots.append((shape.row, model[1][0] if model else y, [(x, z)]))
        elif shape.span:
            bodies.append(shape)
    # O apoio pode estar fora da área: a ligação considera todos os corpos das casas consultadas.
    roots = {shape.root for shape in bodies}
    linked = [shape for shape in scene.shapes if shape.span and shape.root in roots]
    centers = {shape.row['id']: _center(shape) for shape in linked}
    ground = _grounds(scene.world, list({*centers.values(), *(point for _, _, points in lots for point in points)}))
    for resource, (ident, error) in scene.missing.items():
        position = scene.generated[ident]['position']
        if _within(area, position[0], position[2]):
            yield _issue('resource', 'error', [ident], position, str(error), resource=resource)
    for row, base, points in lots:
        yield from _hanging(row, base, points, ground, tolerance)
    loose = {}
    for root in roots:
        family = [shape for shape in linked if shape.root == root]
        loose.update(_unsupported(scene.doc.buildings[root], family, centers, ground, tolerance))
    for shape in bodies:
        ident = shape.row['id']
        if ident in loose:
            x, z = centers[ident]
            gap = loose[ident]
            message = ('sem apoio nem terreno abaixo' if gap is None else
                       f'base {gap:.2f} m acima do apoio mais próximo' if gap > tolerance else
                       'preso só a outro objeto sem apoio')
            yield _issue('floating', 'error', [ident], (x, shape.span[0], z), message, gap=gap)


def _center(shape):
    x0, z0, x1, z1 = shape.row['rect']
    return (x0+x1)/2, (z0+z1)/2


def _hanging(row, base, points, ground, tolerance):
    """Base rígida sobre o relevo: todos os pontos medidos precisam de chão a até `tolerance` metros."""
    outside = next((point for point in points if ground[point] is None), None)
    if outside is not None:
        x, z = outside
        yield _issue('floating', 'error', [row['id']], (x, base, z), 'base sem terreno finito abaixo', gap=None)
        return
    gaps = [base-ground[point] for point in points]
    worst = max(gaps)
    if worst > tolerance:
        x, z = points[gaps.index(worst)]
        whole = min(gaps) > tolerance
        yield _issue('floating', 'error' if whole else 'warning', [row['id']], (x, base, z),
                     f'{"base inteira" if whole else "parte da base"} até {worst:.2f} m acima do terreno', gap=float(worst))


def _unsupported(building, family, centers, ground, tolerance):
    """{ID: vão até o apoio abaixo} dos corpos que não chegam ao chão nem à construção, nem por outro corpo."""
    offset = building.entities[building.id].components['position']
    fixed, mounted = [], []
    for entity in building.entities.values():
        for box in entity.boxes:
            volume = [v+d for axis, d in zip(bounds(box), offset) for v in axis]
            if 'mount' in box:
                mounted.append((box['mount'], volume))
            else:
                fixed.append(volume)
    walls = np.array(fixed, dtype=float).reshape(-1, 6)
    ids = [shape.row['id'] for shape in family]
    volumes = np.array([[r[0], r[2], *shape.span, r[1], r[3]] for shape in family for r in (shape.row['rect'],)])
    index = {ident: k for k, ident in enumerate(ids)}
    links = [set() for _ in ids]
    # Uma peça montada num modelo leva o contato dela para ele.
    owners = [(index[mount], np.array(volume)) for mount, volume in mounted if mount in index]
    parts = [*enumerate(volumes), *owners]
    pending, held = [], set()
    for k, volume in parts:
        level = ground[centers[ids[k]]]
        if level is not None and volume[2]-level <= tolerance or _contacts(walls, volume, tolerance).any():
            if k not in held:
                held.add(k)
                pending.append(k)
        for other in np.flatnonzero(_contacts(volumes, volume, tolerance)):
            links[k].add(int(other))
            links[int(other)].add(k)
    while pending:
        for other in links[pending.pop()] - held:
            held.add(other)
            pending.append(other)
    loose = {}
    for k in set(range(len(ids))) - held:
        x0, x1, base, _, z0, z1 = volumes[k]
        level = ground[centers[ids[k]]]
        tops = [] if level is None else [level]
        for rows in (walls, np.delete(volumes, k, axis=0)):
            under = (rows[:, 0] < x1) & (x0 < rows[:, 1]) & (rows[:, 4] < z1) & (z0 < rows[:, 5]) & (rows[:, 3] <= base+tolerance)
            tops.extend(rows[under, 3])
        loose[ids[k]] = float(base-max(tops)) if tops else None
    return loose


def _contacts(rows, volume, tolerance):
    return ((rows[:, ::2] <= volume[1::2]+tolerance) & (rows[:, 1::2] >= volume[::2]-tolerance)).all(axis=1)


# Sólidos sobrepostos

def _overlaps(scene, area, tolerance):
    solids = [shape for shape in scene.shapes
              if shape.solid and query._touches(shape, area) and not scene.rug(shape.row['id'])]
    index, owner, reported = polygons.Masks(), {}, set()
    lakes = [shape for shape in solids if shape.ring is not None]
    for shape in solids:
        found = {}
        for poly in shape.polys:
            for mask in index.near(poly):
                other = owner[id(mask)]
                if other.row['id'] not in found and polygons.overlaps(poly, mask, tolerance) \
                        and _conflict(shape, other, tolerance):
                    found[other.row['id']] = other, polygons.intersect(poly, mask)
        # As margens já estão no índice; falta quem ficou inteiro dentro do contorno de um lago.
        for lake in lakes:
            if lake.row['id'] not in found and _conflict(shape, lake, tolerance) and query._within(lake.ring, shape.polys):
                found[lake.row['id']] = lake, shape.polys[0]
        for other, common in found.values():
            pair = sorted((shape.row, other.row), key=lambda row: row['id'])
            ids = [row['id'] for row in pair]
            x, z = polygons.centroid(common) if common else _center(shape)
            # Um lago pode encontrar o mesmo elemento pelo contorno e, na vez dele, pela margem.
            if tuple(ids) in reported or not _within(area, x, z):
                continue
            reported.add(tuple(ids))
            y = max(shape.span[0], other.span[0]) if shape.span and other.span else \
                max(shape.row['position'][1], other.row['position'][1])
            loose = all(row['kind'] in ('asset', 'npc', 'pcg') for row in pair)
            yield _issue('overlap', 'warning' if loose else 'error', ids, (x, y, z),
                         f'{pair[0]["kind"]} e {pair[1]["kind"]} ocupam o mesmo espaço', kinds=[row['kind'] for row in pair])
        for poly in shape.polys:
            index.add(poly)
            owner[id(poly)] = shape


def _conflict(a, b, tolerance):
    if not query._apart(a, b) or a.row['layer'] == b.row['layer'] == 'water':
        return False
    if a.span and b.span:
        return min(a.span[1], b.span[1])-max(a.span[0], b.span[0]) > tolerance
    # A pista e o lote de uma casa jogável são chão para pessoas e modelos, não volume.
    body, place = (a, b) if a.span else (b, a)
    return not (body.span and place.row['kind'] in ('street', 'playable'))


# Buracos do relevo

def _holes(scene, relief, depth, skipped):
    for x0, z0, x1, z1 in relief.holes:
        yield _issue('hole', 'error', [scene.world['id']], ((x0+x1)/2, None, (z0+z1)/2), 'relevo sem altura finita',
                     rect=[x0, z0, x1, z1])
    infra = scene.world.get('infrastructure') or {}
    (ox, oz), s = relief.origin, relief.spacing
    for j, i, bottom, fall in _pits(relief, depth, skipped):
        x, z = ox+i*s, oz+j*s
        # O leito de um rio ou lago é fundo de propósito.
        if terrain_access._water(x, z, infra) is None:
            yield _issue('depression', 'warning', [scene.world['id']], (x, bottom, z),
                         f'depressão fechada de {fall:.2f} m em até {PIT_AREA:g} m²', depth=fall)


def _pits(relief, depth, skipped):
    """(j, i, fundo, profundidade) das depressões que enchem `depth` metros antes de vazar ou de cobrir PIT_AREA."""
    # Um buraco escoa como a borda: a depressão precisa ser fechada por chão.
    h = np.where(np.isfinite(relief.heights), relief.heights, -np.inf)
    rows, columns = h.shape
    if min(rows, columns) < 3:
        return
    cap = max(9, ceil(PIT_AREA/relief.spacing**2))
    core = h[1:-1, 1:-1]
    low, rim = np.isfinite(core), np.zeros(core.shape, dtype=bool)
    around = [(dj, di) for dj in (-1, 0, 1) for di in (-1, 0, 1) if dj or di]
    for dj, di in around:
        other = h[1+dj:rows-1+dj, 1+di:columns-1+di]
        low &= core <= other
        rim |= core < other
    low &= rim
    # Sem parede de `depth` metros na janela com `cap` células, a água cobre `cap` células antes de subir tanto.
    reach = ceil((sqrt(cap)-1)/2)
    top = np.pad(h, reach, constant_values=np.inf)
    for axis in (0, 1):
        source = np.moveaxis(top, axis, 0)
        size = source.shape[0]-2*reach
        highest = source[:size].copy()
        for k in range(1, 2*reach+1):
            np.maximum(highest, source[k:size+k], out=highest)
        top = np.moveaxis(highest, 0, axis)
    low &= top[1:-1, 1:-1]-np.where(low, core, 0.) >= depth
    seeds = np.argwhere(low)+1
    seeds = seeds[np.argsort(h[seeds[:, 0], seeds[:, 1]], kind='stable')]
    if len(seeds) > MAX_PITS:
        skipped['depressions'] = f'só os {MAX_PITS} pontos mais baixos de {len(seeds)} foram examinados; reduza a área'
        seeds = seeds[:MAX_PITS]
    seen = set()
    for j, i in seeds.tolist():
        if (j, i) in seen:
            continue
        level = bottom = float(h[j, i])
        heap, queued, taken = [(bottom, j, i)], {(j, i)}, []
        while heap and len(taken) < cap:
            value, a, b = heappop(heap)
            if value < bottom:
                break
            level = max(level, value)
            if a in (0, rows-1) or b in (0, columns-1):
                break
            taken.append((a, b))
            for dj, di in around:
                cell = a+dj, b+di
                if cell not in queued:
                    queued.add(cell)
                    heappush(heap, (float(h[cell]), *cell))
        # Quem parte daqui enche no máximo até o mesmo nível, de um fundo mais alto.
        seen.update(taken)
        if level-bottom >= depth:
            yield j, i, bottom, level-bottom


# Navegação

class _Goal(NamedTuple):
    ident: str | None
    kind: str
    position: list
    polys: list | None = None  # Área que vale como chegada; None usa o ponto.
    radius: float = 0.


class _Navigation:
    """Grade de células livres para o corpo do jogador, com o motivo de cada bloqueio."""

    def __init__(self, scene, relief, area, step, limit):
        self.origin, self.step = (area[0], area[1]), step
        self.margin = max(terrain_ops.BODY_HALF, step/2)  # Metade do passo impede atravessar uma parede fina.
        nx, nz = (max(1, ceil((b-a)/step-1e-9)) for a, b in ((area[0], area[2]), (area[1], area[3])))
        self.xs, self.zs = area[0]+(np.arange(nx)+.5)*step, area[1]+(np.arange(nz)+.5)*step
        self.cause = np.zeros((nz, nx), dtype=np.uint8)
        if relief is None:
            self.heights = np.zeros((nz, nx), dtype=np.float32)
        else:
            self._terrain(relief, limit)
        self._water((scene.world or {}).get('infrastructure') or {})
        for poly in _obstacles(scene, self.height):
            self._block(poly, self.margin, _SOLID)
        self.free = self.cause == 0
        self.steps = None

    def _terrain(self, relief, limit):
        (ox, oz), s, h = relief.origin, relief.spacing, relief.heights
        fi, fj = np.clip((self.xs-ox)/s, 0, h.shape[1]-1), np.clip((self.zs-oz)/s, 0, h.shape[0]-1)
        ci, cj = np.minimum(fi.astype(int), h.shape[1]-2), np.minimum(fj.astype(int), h.shape[0]-2)
        u, v = (fi-ci).astype(np.float32)[None, :], (fj-cj).astype(np.float32)[:, None]
        a, b = h[cj[:, None], ci], h[cj[:, None], ci+1]
        c, d = h[cj[:, None]+1, ci], h[cj[:, None]+1, ci+1]
        # As mesmas duas faces de terrain_grid.sample.
        first = u+v <= 1
        self.heights = np.where(first, a+u*(b-a)+v*(c-a), d+(1-u)*(c-d)+(1-v)*(b-d))
        grade = np.where(first, np.hypot(b-a, c-a), np.hypot(d-c, d-b))/s
        # NaN não passa na comparação: um buraco também bloqueia.
        self.cause[~(grade <= tan(radians(limit))+1e-5)] = _SLOPE

    def _water(self, infra):
        for spec in infra.values():
            if spec['kind'] == 'river':
                for quad in pcg_space._strip(spec['path'], spec['width']/2):
                    self._block(quad, self.step/2, _WATER)
            elif spec['kind'] == 'lake':
                window = self._window(polygons.box(spec['path']), 0.)
                x, z = np.meshgrid(self.xs[window[1]], self.zs[window[0]])
                if x.size:
                    inside = terrain_profile._inside(x.ravel(), z.ravel(), spec['path']).reshape(x.shape)
                    self.cause[window][inside] = _WATER

    def _window(self, box, margin):
        (ox, oz), (nz, nx) = self.origin, self.cause.shape
        x0, z0, x1, z1 = box
        i0, i1 = max(floor((x0-margin-ox)/self.step), 0), min(floor((x1+margin-ox)/self.step)+1, nx)
        j0, j1 = max(floor((z0-margin-oz)/self.step), 0), min(floor((z1+margin-oz)/self.step)+1, nz)
        return slice(j0, max(j0, j1)), slice(i0, max(i0, i1))

    def _mask(self, poly, margin):
        """Janela e células com o centro a até `margin` metros das arestas do polígono convexo."""
        window = self._window(polygons.box(poly), margin)
        xs, zs = self.xs[window[1]][None, :], self.zs[window[0]][:, None]
        inside = np.ones((zs.size, xs.size), dtype=bool)
        if polygons.area(poly) < 0:
            poly = poly[::-1]
        ax, az = poly[-1]
        for bx, bz in poly:
            length = hypot(bx-ax, bz-az)
            if length:
                inside &= (bz-az)*(xs-ax)-(bx-ax)*(zs-az) >= -margin*length
            ax, az = bx, bz
        return window, inside

    def _block(self, poly, margin, cause):
        window, inside = self._mask(poly, margin)
        self.cause[window][inside] = cause

    def height(self, x, z):
        """Chão na célula do ponto; None fora da área ou num buraco."""
        i, j = floor((x-self.origin[0])/self.step), floor((z-self.origin[1])/self.step)
        if not (0 <= j < self.cause.shape[0] and 0 <= i < self.cause.shape[1]):
            return None
        level = float(self.heights[j, i])
        return level if level == level else None

    def cells(self, goal, allowed):
        """Índices (linhas, colunas) das células de `allowed` que valem como chegada ao alvo."""
        radius = max(goal.radius, self.margin+self.step)
        polys = goal.polys
        if polys is None:
            x, _, z = goal.position
            polys, radius = [polygons.rect(x-radius, z-radius, x+radius, z+radius)], 0.
        rows, columns = [], []
        for poly in polys:
            window, inside = self._mask(poly, radius)
            j, i = np.nonzero(inside & allowed[window])
            rows.append(j+window[0].start)
            columns.append(i+window[1].start)
        return np.concatenate(rows), np.concatenate(columns)

    def flood(self, start):
        """Marca em passos a distância de `start` a cada célula alcançada; falso quando a partida está bloqueada."""
        j, i = self.cells(start, self.free)
        if not len(j):
            return False
        if start.polys is None:
            # Só a célula livre mais próxima: outra poderia estar do outro lado de uma parede.
            x, _, z = start.position
            best = int(np.argmin((self.xs[i]-x)**2+(self.zs[j]-z)**2))
            j, i = j[best:best+1], i[best:best+1]
        nz, nx = self.free.shape
        width = nx+2
        steps = np.full((nz+2)*width, -1, dtype=np.int32)
        inner = steps.reshape(nz+2, width)[1:-1, 1:-1]
        open_ = np.pad(self.free, 1).ravel()
        front = np.unique((j+1)*width+i+1)
        open_[front], steps[front], count = False, 0, 0
        while len(front):
            count += 1
            near = np.concatenate((front-1, front+1, front-width, front+width))
            front = np.unique(near[open_[near]])
            open_[front], steps[front] = False, count
        self.steps = inner
        self.reached = inner >= 0
        rows, columns = np.nonzero(self.reached)
        self.border = rows, columns, self.xs[columns], self.zs[rows]
        return True

    def visit(self, goal):
        """Resultado de um alvo; sem chegada, traz o ponto alcançado mais próximo dele."""
        row = dict(id=goal.ident, kind=goal.kind, position=[float(v) for v in goal.position])
        j, i = self.cells(goal, self.reached)
        if len(j):
            return row | dict(reached=True, distance=float(self.steps[j, i].min())*self.step)
        x, _, z = goal.position
        rows, columns, xs, zs = self.border
        away = (xs-x)**2+(zs-z)**2
        best = int(np.argmin(away))
        nearest = [float(xs[best]), float(self.heights[rows[best], columns[best]]), float(zs[best])]
        return row | dict(reached=False, nearest=nearest, gap=sqrt(float(away[best])))


def _obstacles(scene, height):
    """Plantas convexas que barram um corpo em pé."""
    def tall(low, high):
        return low < terrain_ops.BODY_HEIGHT and high > terrain_access.STEP_UP

    for solid in scene.outdoors.solids():
        x, y, z = solid['center']
        w, h, d = solid['size']
        if tall(y-h/2, y+h/2):  # Medidas a partir do chão do bairro.
            cos, sin = solid['axis']
            yield polygons.turned(polygons.rect(x-w/2, z-d/2, x+w/2, z+d/2), x, z, atan2(sin, cos)/(pi/2))
    for ident in scene.outdoors.lots:
        building = scene.doc.buildings[ident]
        base = building.entities[ident].components['position'][1]
        for part, (_, (low, high), _), plant, _ in district._volumes(building):
            # O portão abre; os cômodos fecham a casa inteira, porque a chegada é a porta externa.
            if building.entities[part].kind != 'gate' and tall(low-base, high-base):
                yield plant
    models = [(shape.polys[0], shape.span) for shape in scene.shapes if shape.solid and shape.row['kind'] == 'asset']
    for ident, item in scene.generated.items():
        if item['solid']:
            if 'trunk' in item:
                x, y, z = item['position']
                r = item['trunk']*item['scale']
                models.append((polygons.rect(x-r, z-r, x+r, z+r), (y, y+terrain_ops.BODY_HEIGHT)))
            elif ident in scene.models:
                models.append(scene.models[ident])
            else:
                x, y, z = item['position']
                r = max(item['radius']*item['scale'], pcg_space._MIN_RADIUS)
                models.append((polygons.rect(x-r, z-r, x+r, z+r), (y, y+terrain_ops.BODY_HEIGHT)))
    for poly, (low, high) in models:
        level = height(*polygons.centroid(poly))
        if level is not None and tall(low-level, high-level):
            yield poly


def _goals(scene, area):
    """Portões, portas externas do térreo, entradas de cenário e o que há para encontrar ao ar livre."""
    doc, outdoors = scene.doc, scene.outdoors
    door = pcg_space._DOOR
    goals = []
    for ident, (x0, _, x1, z1) in zip(outdoors.lots, outdoors.gates):
        goals.append(_Goal(ident, 'gate', [(x0+x1)/2, outdoors.fields[ident]['position'][1], z1],
                           [polygons.rect(x0, z1-door, x1, z1)]))
    entrances = [key for key, site in outdoors.sites.items()
                 if site.yard is not None and _has_entrance(outdoors, key)]
    for ident, (x, z) in zip(entrances, outdoors.doors, strict=True):
        goals.append(_Goal(ident, 'entrance', [x, outdoors.fields[ident]['position'][1], z], radius=door))
    rooms = {ident: [plant for part, _, plant, _ in district._volumes(doc.buildings[ident])
                     if doc.buildings[ident].entities[part].kind == 'room'] for ident in outdoors.lots}
    for shape in scene.shapes:
        ident, kind, position = shape.row['id'], shape.row['kind'], shape.row['position']
        if kind == 'door':
            entities = doc.buildings[shape.root].entities
            fields = entities[ident].components
            if fields['opening']['center'][1] < _FLOOR and any(
                    entities[wall].components.get('exterior') for wall in fields['supports']):
                goals.append(_Goal(ident, kind, position, radius=door))
        elif kind in ('npc', 'object') and not any(
                pcg_space._inside(plant, position[0], position[2]) for plants in rooms.values() for plant in plants):
            goals.append(_Goal(ident, kind, position))
    return [goal for goal in goals if _within(area, goal.position[0], goal.position[2])]


def _has_entrance(outdoors, key):
    kind, _, w, h, d, _ = outdoors.shape(key)
    return scenery.porch(key, kind, w, h, d, True) is not None


def _walk_options(p, area):
    limit = query._number(p, 'slope_max', terrain_ops.MAX_SPAWN_SLOPE, 0, space.SLOPE_MAX, 'graus')
    least = sqrt((area[2]-area[0])*(area[3]-area[1])/MAX_CELLS)
    step = query._number(p, 'step', None, MIN_STEP, MAX_STEP, 'metros')
    if step is None:
        step = max(STEP, least)
    elif step < least:
        raise ValueError(f'--step passa de {MAX_CELLS} células; use ao menos {least:.2f} m ou reduza a área')
    return step, limit


def _walk_precision(nav, limit):
    return dict(method='flood fill em quatro direções, do ponto inicial, com o declive no centro de cada célula',
                step=nav.step, slope_max=limit, body=[2*terrain_ops.BODY_HALF, terrain_ops.BODY_HEIGHT],
                passage=nav.step+2*nav.margin,
                limits='passagem mais estreita que passage (m) pode constar fechada; portões contam como abertos, água '
                       'sempre barra e o interior das casas não é percorrido')


# Comandos

def _validate(doc, p):
    area = _area(doc, p)
    tolerance = query._number(p, 'tolerance', TOLERANCE, 0, 10, 'metros')
    depth = query._number(p, 'hole_depth', PIT_DEPTH, .01, 1000, 'metros')
    step, limit = _walk_options(p, area)
    scene, world, skipped = _Scene(doc), doc.world, {}
    issues = [*_refusals(scene), *_floating(scene, area, tolerance), *_overlaps(scene, area, tolerance)]
    precision = dict(
        floating=dict(method='altura da base contra terreno, caixas da construção e corpos vizinhos', tolerance=tolerance,
                      limits='modelos pela caixa envolvente; contato lateral conta como fixação; construções por cantos, '
                             'meios e centro; gerados só no ponto de apoio'),
        overlap=dict(method='interseção das plantas num índice espacial', tolerance=tolerance,
                     limits='sem altura conhecida, vale a planta; água inclui a margem; modelo contra parede da própria '
                            'casa não entra'),
        checks=dict(method='terrain_ops.check, terrain_access.check e neighborhood.check na cena inteira',
                    limits='cada conferência para na primeira recusa'))
    relief = None
    if world is None:
        skipped['holes'] = skipped['paths'] = 'a cena não tem mundo'
    else:
        relief = _relief(world, area)
        issues += _holes(scene, relief, depth, skipped)
        precision['holes'] = dict(method='amostras não finitas e enchimento a partir dos pontos baixos',
                                  spacing=relief.spacing, depth=depth, area=PIT_AREA,
                                  limits='mede as amostras da grade; a borda da área conta como saída')
        x, z = world['spawn']
        if not _within(area, x, z):
            skipped['paths'] = 'o ponto inicial fica fora da área; use inspect navigation com --from'
        else:
            nav = _Navigation(scene, relief, area, step, limit)
            whole = area == [float(v) for v in space._extent(world['grid'])]
            issues += _unreachable(scene, nav, area, whole and step <= FINE_STEP)
            precision['paths'] = _walk_precision(nav, limit)
    order = {'error': 0, 'warning': 1}
    issues.sort(key=lambda item: (order[item['severity']], item['category'], item['ids']))
    counts = Counter(item['severity'] for item in issues)
    return dict(rect=area, valid=not counts['error'], total=len(issues), severities=dict(sorted(counts.items())),
                categories=dict(sorted(Counter(item['category'] for item in issues).items())),
                issues=issues, precision=precision, skipped=skipped)


def _refusals(scene):
    """Recusas que o editor aplicaria à cena inteira, com o lugar do elemento recusado."""
    doc, world = scene.doc, scene.world
    checks = [('terrain', lambda: terrain_ops.check(doc))]
    if world is not None and world['enabled'] and (doc.buildings or world.get('infrastructure')):
        # terrain_ops.check para no ponto inicial; o acesso é conferido mesmo assim.
        checks.append(('access', lambda: terrain_access.check(doc, world)))
    if doc.neighborhood:
        checks.append(('neighborhood', lambda: neighborhood.check(doc, scene.items)))
    seen = set()
    for category, check in checks:
        try:
            check()
        except ValueError as error:
            if str(error) in seen:
                continue
            seen.add(str(error))
            detail = getattr(error, 'detail', None) or {}
            entity = detail.get('entity')
            position = None
            if detail.get('field') == 'spawn' and world is not None:
                x, z = world['spawn']
                position = x, _grounds(world, [(x, z)])[x, z], z
            elif entity is not None:
                position = next((shape.row['position'] for shape in scene.shapes if shape.row['id'] == entity), None)
            yield _issue(category, 'error', [] if entity is None else [entity], position, str(error))


def _unreachable(scene, nav, area, certain):
    x, z = scene.world['spawn']
    start = [x, nav.height(x, z), z]
    if not nav.flood(_Goal(None, 'spawn', start)):
        yield _issue('unreachable', 'error', [scene.world['id']], start, 'ponto inicial sem célula livre em volta')
        return
    for goal in _goals(scene, area):
        row = nav.visit(goal)
        if not row['reached']:
            yield _issue('unreachable', 'error' if certain else 'warning', [goal.ident], goal.position,
                         f'{goal.kind} sem caminho desde o ponto inicial; a chegada para a {row["gap"]:.1f} m',
                         kind=goal.kind, nearest=row['nearest'])


def _navigate(doc, p):
    places = {key: p[key] for key in ('region', 'rect', 'relative') if key in p}
    area = _area(doc, places)
    step, limit = _walk_options(p, area)
    if 'from' not in p and doc.world is None:
        raise ValueError('a cena não tem mundo nem ponto inicial; informe --from com um ID ou [X,Z]')
    if 'from' in p:
        start = _end(doc, p, 'from', area)
    else:
        x, z = doc.world['spawn']
        if not _within(area, x, z):
            raise ValueError(f'o ponto inicial {[x, z]} fica fora da área {area}; informe --from')
        start = _Goal(None, 'spawn', [x, 0., z])
    target = _end(doc, p, 'to', area) if 'to' in p else None
    scene = _Scene(doc)
    nav = _Navigation(scene, None if doc.world is None else _relief(doc.world, area), area, step, limit)
    goals = _goals(scene, area) if target is None else [target]
    start, *goals = (_grounded(goal, nav) for goal in (start, *goals))
    if not nav.flood(start):
        raise ValueError(f'ponto inicial {start.position[::2]} sem célula livre em volta; use outro --from ou --slope-max maior')
    targets = [nav.visit(goal) for goal in goals]
    cell = step*step
    return dict(rect=area, start=dict(id=start.ident, kind=start.kind, position=start.position),
                total=len(targets), unreachable=sum(not row['reached'] for row in targets),
                walkable=float(nav.free.sum())*cell, reachable=float(nav.reached.sum())*cell,
                blocked={name: float((nav.cause == cause).sum())*cell
                         for name, cause in (('slope', _SLOPE), ('water', _WATER), ('solid', _SOLID))},
                targets=sorted(targets, key=lambda row: (row['reached'], row['id'] or '')),
                precision=_walk_precision(nav, limit) | dict(distance='percurso em ângulos retos, até 41% maior que o real',
                                                             area='walkable, reachable e blocked em m²'))


def _grounded(goal, nav):
    """Um par X,Z recebe a altura do chão; elementos conservam a própria."""
    if goal.ident is not None:
        return goal
    x, _, z = goal.position
    return goal._replace(position=[float(x), nav.height(x, z) or 0., float(z)])


def _end(doc, p, option, area):
    value = p[option]
    if isinstance(value, list) or isinstance(value, str) and ',' in value:
        x, z = space.point(doc, dict(p, at=value))
        if not _within(area, x, z):
            raise ValueError(f'--{option}: {[x, z]} fica fora da área {area}')
        return _Goal(None, 'point', [x, 0., z])
    shape = query._find(doc, value, option)
    if not query._touches(shape, area):
        raise ValueError(f'--{option}: {shape.row["id"]} fica fora da área {area}')
    solid = len(shape.polys[0]) > 1
    return _Goal(shape.row['id'], shape.row['kind'], shape.row['position'], shape.polys if solid else None,
                 pcg_space._DOOR if shape.row['kind'] == 'door' else 0.)


_HANDLERS = {
    'validate world': _validate,
    'inspect navigation': _navigate,
}
