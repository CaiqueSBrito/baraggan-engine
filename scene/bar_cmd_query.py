"""Comandos `find`, `inspect` e `select` do BAR CLI: busca de área livre, inspeção espacial e seleção por agente.

Metros em XZ globais e graus de declive. A geometria vem das mesmas fontes do jogo: lotes, plantas e ruas de
`neighborhood.Outdoors`, volume dos modelos de `editing.footprint` e ocupação de `pcg_space.Space`.
Nada aqui altera a cena. A seleção é um derivado em `.umbra/bar/selection/`, um arquivo por fonte e agente.
"""
from collections import Counter
import json
from math import atan, ceil, degrees, floor, hypot, isfinite, radians, tan
from types import SimpleNamespace
from typing import NamedTuple

import numpy as np

import bar_cmd_space as space
import editing
import house
import models
import neighborhood
import pcg_space
import polygons
import project
from structure import Invalid
import studio
import terrain
import terrain_grid
import terrain_ops

LAYERS = ('buildings', 'roads', 'water', 'vegetation', 'objects', 'lights', 'gameplay')
BUILDINGS = ('playable', 'scenery')
_ENTITY_LAYERS = {'asset': 'objects', 'light': 'lights', 'door': 'buildings', 'switch': 'buildings'}
RADIUS, MAX_RADIUS = 50., 1000.
COUNT, MAX_COUNT = 10, 100
MAX_CANDIDATES = 20000  # Posições testadas por busca.
MAX_SAMPLES = 2**24  # Amostras de relevo compostas por consulta; 4 × 4 km a 1 m cabem.

_AREA = '--region NOME ou --rect X0,Z0,X1,Z1 (m); --relative REGIÃO|ID|X,Z desloca o retângulo'
_FILTERS = ('--kind TIPO[,TIPO]; --tag TAG[,TAG]; --layer CAMADA[,CAMADA] de ' + ', '.join(LAYERS) +
            '; --hidden true inclui camadas ocultas')
_SELECT = (f'{_AREA}; ou --at X,Z com --radius m (padrão {RADIUS:g}, até {MAX_RADIUS:g}); {_FILTERS}. '
           '--agent ID separa a seleção (padrão default). Com --preview nada é guardado')
COMMANDS = {
    'find free': 'Achar retângulos livres alinhados aos eixos: --size LxP (m); opcionais: --slope-max graus (0 a 90); '
                 f'--clearance m até obstáculos; {_AREA} (padrão: a grade); --step m entre posições testadas; '
                 f'--count 1 a {MAX_COUNT} (padrão {COUNT}). Testa até {MAX_CANDIDATES} posições, a área inteira, '
                 'acessos e studio.spatial.constraints. Exige mundo',
    'inspect nearby': f'Listar elementos por distância em planta: --at X,Z; --relative REGIÃO|ID|X,Z; --radius m '
                      f'(padrão {RADIUS:g}, até {MAX_RADIUS:g}); {_FILTERS}',
    'inspect region': f'Resumir relevo, restrições e elementos que tocam a área: {_AREA} (padrão: a grade); {_FILTERS}',
    'inspect slope': f'Medir altura (m) e declive (graus): --at X,Z com --relative, ou {_AREA} (padrão: a grade); '
                     '--slope-max graus (0 a 90) informa a fração da área acima do limite',
    'inspect collision': 'Listar o que ocupa um lugar: --id ID, ou --at X,Z (canto mínimo) com --size LxP (m), '
                         f'ou {_AREA}. Inclui camadas ocultas; sem altura conhecida, vale a planta',
    'inspect distance': 'Medir em metros a distância entre dois lugares: --from e --to, cada um ID ou [X,Z]; '
                        '--relative REGIÃO|ID|X,Z vale para os pares',
    'select buildings': f'Selecionar construções jogáveis e de cenário: {_SELECT}',
    'select objects': f'Selecionar qualquer elemento, inclusive construções, ruas e água; filtre por camada: {_SELECT}',
}
_PLACE = {'region', 'rect', 'relative'}
_FILTER = {'kind', 'tag', 'layer', 'hidden'}
_OPTIONS = {
    'find free': _PLACE | {'size', 'slope_max', 'clearance', 'step', 'count'},
    'inspect nearby': {'at', 'relative', 'radius'} | _FILTER,
    'inspect region': _PLACE | _FILTER,
    'inspect slope': _PLACE | {'at', 'slope_max'},
    'inspect collision': _PLACE | {'id', 'at', 'size'},
    'inspect distance': {'from', 'to', 'relative'},
    'select buildings': _PLACE | {'at', 'radius'} | _FILTER,
    'select objects': _PLACE | {'at', 'radius'} | _FILTER,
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


# Elementos da cena

class _Shape(NamedTuple):
    """Elemento e sua planta: polígonos convexos, ou um só ponto quando ele não tem corpo."""
    row: dict
    polys: list
    solid: bool = False
    span: tuple | None = None  # Alturas (base, topo), em metros; None vale para qualquer altura.
    ring: list | None = None  # Contorno de lago, que pode ser côncavo.
    variant: str | None = None  # Tipo da construção ou da rua, também aceito em --kind.
    root: str | None = None  # Construção a que pertence.
    joint: tuple | None = None  # Junta da peça de cerca do PCG; ver pcg_space.occupancy.


def objects(doc):
    """Elementos com lugar no mundo: dicts com id, kind, position [x,y,z], rect [xmin,zmin,xmax,zmax] e layer.

    O `rect` da água inclui a margem, como na ocupação do PCG. Luzes, sons e objetos vazios têm `rect` sem área.
    Regras não entram: não têm lugar."""
    return [shape.row for shape in _shapes(doc)]


def _shapes(doc):
    yield from _built(doc)
    yield from _entities(doc)
    world = doc.world or {}
    for ident, spec in world.get('infrastructure', {}).items():
        if spec['kind'] in ('river', 'lake'):
            yield _water(ident, spec)
    graphs, modules = (world.get('pcg') or {}).get('graphs', {}), {}
    for ident, item in _generated(world).items():
        poly, joint = pcg_space.occupancy(graphs, item, modules)
        yield _shape(ident, 'pcg', item['position'], [poly], 'vegetation', solid=item['solid'], joint=joint)


def _shape(ident, kind, position, polys, layer, **fields):
    box = polygons.box([p for poly in polys for p in poly])
    row = dict(id=ident, kind=kind, position=[float(v) for v in position], rect=[float(v) for v in box], layer=layer)
    return _Shape(row, polys, **fields)


def _built(doc):
    outdoors = neighborhood.Outdoors(doc)
    for ident, plot in outdoors.plots.items():
        fields = outdoors.fields[ident]
        scenery = fields['classification'] == 'scenery'
        yield _shape(ident, fields['classification'], fields['position'], [plot], 'buildings', solid=True, root=ident,
                     variant=fields.get('kind', 'casa') if scenery else None)
    for road in outdoors.streets:
        x, z = road.point(0.)  # A linha começa em -comprimento/2: zero é o meio da rua.
        yield _shape(road.id, 'street', (x, outdoors.fields[road.id]['position'][1], z), outdoors.plan.bands[road.id],
                     'roads', solid=True, root=road.id, variant=road.kind or None)


def _entities(doc):
    data = studio.contents(doc.data)
    for ident, item in studio.entities(doc, data).items():
        if 'position' not in item:
            continue
        kind, root = item['kind'], ident.partition('/')[0]
        # As peças guardam posição local; a do mundo soma a da construção.
        x, y, z = position = neighborhood._point(item['position'], doc.buildings[root].entities[root].components['position'])
        poly, solid, span = [(x, z)], False, None
        if kind == 'asset':
            poly, span = _model(doc, data, ident, item, position)
            solid = item['solid'] if 'solid' in item else item['collider'] != 'none'
        elif kind == 'npc':
            r = item['radius']
            poly, solid, span = polygons.rect(x-r, z-r, x+r, z+r), True, (y, y+item['height'])
        elif 'half' in item:
            u, _, v = item['half']
            poly = polygons.rect(x-u, z-v, x+u, z+v)
        yield _shape(ident, kind, position, [poly], _ENTITY_LAYERS.get(kind, 'gameplay'), solid=solid, span=span, root=root)


def _model(doc, data, ident, item, position):
    """Planta orientada e alturas de um modelo, lidas do GLB."""
    file = models.source(doc.path.parent, data['imports'], item['resource'])
    entity = SimpleNamespace(id=ident, components=dict(item, resource=str(file), position=position))
    x, z, u, v, a, b, low, high = editing.footprint(entity)
    corners = [(x+s*u*a-t*v*b, z+s*u*b+t*v*a) for s, t in ((-1, -1), (-1, 1), (1, 1), (1, -1))]
    return corners, (low, high)


def _water(ident, spec):
    path = [tuple(p) for p in spec['path']]
    lake = spec['kind'] == 'lake'
    polys = pcg_space._strip(path, spec['width']/2+spec['blend'])
    if lake:
        x, z = polygons.centroid(path)
        level = spec['levels'][0]
    else:
        middle = len(path)//2
        (x, z), level = path[middle], spec['levels'][middle]
    return _shape(ident, spec['kind'], (x, level, z), polys, 'water', solid=True, ring=path if lake else None)


def _generated(world):
    # A autoria também consulta o que está num mundo desligado.
    return neighborhood.pcg_items(dict(world, enabled=True) if world else None)


# Geometria em planta

def _touches(shape, area):
    """O elemento ocupa parte de [x0, z0, x1, z1]? Um elemento sem corpo conta até na borda."""
    x0, z0, x1, z1 = area
    a, b, c, d = shape.row['rect']
    if a > x1 or c < x0 or b > z1 or d < z0:
        return False
    square = polygons.rect(*area)
    # As margens cobrem o contorno do lago; sem tocá-las, a área está toda dentro ou toda fora.
    return (any(len(poly) == 1 or polygons.overlaps(poly, square) for poly in shape.polys) or
            shape.ring is not None and pcg_space._inside(shape.ring, x0, z0))


def _overlap(a, b):
    if a.span and b.span and (a.span[0] >= b.span[1] or b.span[0] >= a.span[1]):
        return False
    (x0, z0, x1, z1), (u0, w0, u1, w1) = a.row['rect'], b.row['rect']
    if x0 >= u1 or u0 >= x1 or z0 >= w1 or w0 >= z1:
        return False
    return (any(polygons.overlaps(p, q) for p in a.polys for q in b.polys) or
            _within(a.ring, b.polys) or _within(b.ring, a.polys))


def _within(ring, polys):
    return ring is not None and any(pcg_space._inside(ring, *poly[0]) for poly in polys)


def _distance(a, b):
    """Metros entre as bordas de dois elementos em planta; zero quando se tocam."""
    if _within(a.ring, b.polys) or _within(b.ring, a.polys):
        return 0.
    return min(_gap(p, q) for p in a.polys for q in b.polys)


def _gap(p, q):
    if len(p) > 1 and len(q) > 1:
        if polygons.overlaps(p, q):
            return 0.
    elif len(q) > 1 and pcg_space._inside(q, *p[0]) or len(p) > 1 and pcg_space._inside(p, *q[0]):
        return 0.
    return min(min(_to_border(v, q) for v in p), min(_to_border(v, p) for v in q))


def _to_border(point, poly):
    x, z = point
    best, (ax, az) = float('inf'), poly[-1]
    for bx, bz in poly:
        dx, dz = bx-ax, bz-az
        length = dx*dx+dz*dz
        t = min(max(((x-ax)*dx+(z-az)*dz)/length, 0.), 1.) if length else 0.
        best = min(best, hypot(ax+t*dx-x, az+t*dz-z))
        ax, az = bx, bz
    return best


class _Relief:
    """Alturas e declive por célula da parte de `area` que cai na grade."""

    def __init__(self, world, area):
        grid = world['grid']
        nx, nz = terrain_grid.validate_grid(grid)
        self.spacing = s = float(grid['spacing'])
        ox, oz = (float(v) for v in grid['origin'])
        x0, z0, x1, z1 = area
        i0, j0 = max(floor((x0-ox)/s+1e-6), 0), max(floor((z0-oz)/s+1e-6), 0)
        i1, j1 = min(ceil((x1-ox)/s-1e-6), nx), min(ceil((z1-oz)/s-1e-6), nz)
        if i0 >= i1 or j0 >= j1:
            raise ValueError('a área fica fora da grade do mundo')
        if (i1-i0+1)*(j1-j0+1) > MAX_SAMPLES:
            raise ValueError(f'área com mais de {MAX_SAMPLES} amostras de relevo; reduza-a com --region ou --rect')
        self.origin = ox+i0*s, oz+j0*s
        self.heights = h = terrain.compose(world, bounds=(i0, j0, i1, j1), imported=terrain.imported(world))
        # As mesmas duas faces de terrain_grid.sample; vale a mais íngreme de cada célula.
        across, along = np.diff(h, axis=1)/s, np.diff(h, axis=0)/s
        self.grades = np.maximum(np.hypot(across[:-1], along[:, :-1]), np.hypot(across[1:], along[:, 1:]))
        self.steep = {}

    def window(self, area):
        """Fatias das células que a área toca."""
        (x, z), s = self.origin, self.spacing
        x0, z0, x1, z1 = area
        rows, columns = self.grades.shape
        return (slice(max(floor((z0-z)/s+1e-6), 0), min(ceil((z1-z)/s-1e-6), rows)),
                slice(max(floor((x0-x)/s+1e-6), 0), min(ceil((x1-x)/s-1e-6), columns)))

    def allows(self, area, limit):
        """Nenhuma célula tocada passa de `limit` graus? A soma acumulada responde sem reler a área."""
        if limit >= 90:
            return True
        total = self.steep.get(limit)
        if total is None:
            total = np.zeros([n+1 for n in self.grades.shape], dtype=np.int32)
            total[1:, 1:] = self.above(limit).cumsum(axis=0, dtype=np.int32).cumsum(axis=1, dtype=np.int32)
            self.steep[limit] = total
        rows, columns = self.window(area)
        return (total[rows.stop, columns.stop]-total[rows.start, columns.stop]
                - total[rows.stop, columns.start]+total[rows.start, columns.start]) == 0

    def above(self, limit):
        # A folga absorve o arredondamento float32 de uma rampa exatamente no limite.
        return self.grades > tan(radians(limit))+1e-5

    def summary(self, limit=None):
        j, i = np.unravel_index(int(np.argmax(self.grades)), self.grades.shape)
        x, z = self.origin
        result = dict(height=dict(min=float(self.heights.min()), max=float(self.heights.max())),
                      slope=dict(mean=float(np.degrees(np.arctan(self.grades)).mean()), max=_degrees(self.grades[j, i]),
                                 max_at=[x+(float(i)+.5)*self.spacing, z+(float(j)+.5)*self.spacing]))
        if limit is not None:
            result['slope'].update(limit=limit, above=float(self.above(limit).mean()) if limit < 90 else 0.)
        return result


def _degrees(grade):
    return degrees(atan(float(grade)))


# Leitura de opções

def _number(p, key, default, low, high, unit):
    value = p.get(key, default)
    if value is default:
        return value
    if type(value) not in (int, float) or not isfinite(value) or not low <= value <= high:
        limits = f'de {low:g} a {high:g}' if isfinite(high) else f'a partir de {low:g}'
        raise ValueError(f'--{key.replace("_", "-")} deve ser um número {limits} {unit}')
    return float(value)


def _slope_max(p):
    return _number(p, 'slope_max', None, 0, space.SLOPE_MAX, 'graus')


def _names(p, key):
    """Conjunto de nomes de uma opção escrita como A,B ou lista; None quando ausente."""
    if key not in p:
        return None
    value = p[key]
    items = value if isinstance(value, list) else str(value).split(',')
    if not items or any(not isinstance(item, str) or not item.strip() for item in items):
        raise ValueError(f'--{key} deve ter um ou mais nomes separados por vírgula')
    return {item.strip() for item in items}


def _filter(doc, p):
    """Predicado de tipo, tag e camada; as camadas ocultas só entram com --hidden true."""
    kinds, wanted, layers = (_names(p, key) for key in ('kind', 'tag', 'layer'))
    if layers and (unknown := sorted(layers - set(LAYERS))):
        raise ValueError(f'camada desconhecida: {", ".join(unknown)}; use {", ".join(LAYERS)}')
    show = p.get('hidden', False)
    if type(show) is not bool:
        raise ValueError('--hidden deve ser true ou false')
    data = space.spatial(doc)
    tags = data.get('tags', {})
    hidden = set() if show else {layer for layer, flag in data.get('hidden', {}).items() if flag}

    def accepts(shape):
        row = shape.row
        return (row['layer'] not in hidden and (layers is None or row['layer'] in layers) and
                (kinds is None or row['kind'] in kinds or shape.variant in kinds) and
                (wanted is None or not wanted.isdisjoint(tags.get(row['id'], ()))))
    return accepts


def _near(doc, p):
    """Pares (distância, elemento) aceitos pelos filtros até --radius de --at, do mais perto ao mais longe."""
    x, z = space.point(doc, p)
    radius = _number(p, 'radius', RADIUS, 0, MAX_RADIUS, 'metros')
    accepts, spot = _filter(doc, p), _spot(x, z)
    found = []
    for shape in _shapes(doc):
        a, b, c, d = shape.row['rect']
        # A caixa nunca está mais longe que o elemento: descarta sem medir os polígonos.
        if hypot(max(a-x, 0., x-c), max(b-z, 0., z-d)) <= radius and accepts(shape):
            away = _distance(shape, spot)
            if away <= radius:
                found.append((away, shape))
    found.sort(key=lambda item: (item[0], item[1].row['id']))
    return [x, z], radius, found


def _spot(x, z):
    return _shape(None, 'point', (x, 0., z), [[(x, z)]], None)


def _find(doc, value, option):
    ident = str(value) if type(value) is int else value  # O terminal lê IDs só com dígitos como número.
    if not isinstance(ident, str) or not ident:
        raise ValueError(f'--{option} deve ser um ID')
    shape = next((shape for shape in _shapes(doc) if shape.row['id'] == ident), None)
    if shape is None:
        raise ValueError(f'--{option}: elemento não encontrado: {ident}; consulte ./bar inspect region')
    return shape


def _constraints(doc, area):
    """Restrições nomeadas que tocam a área."""
    return {name: rule for name, rule in sorted(space.spatial(doc).get('constraints', {}).items())
            if _crosses(rule['rect'], area)}


def _crosses(a, b):
    return a[0] < b[2] and b[0] < a[2] and a[1] < b[3] and b[1] < a[3]


def _grown(area, margin):
    x0, z0, x1, z1 = area
    return [x0-margin, z0-margin, x1+margin, z1+margin]


# Busca de área livre

def _find_free(doc, p):
    width, depth = space.size(p)
    limit = _slope_max(p)
    clearance = _number(p, 'clearance', 0., 0, float('inf'), 'metros')
    count = p.get('count', COUNT)
    if type(count) is not int or not 1 <= count <= MAX_COUNT:
        raise ValueError(f'--count deve ser um inteiro de 1 a {MAX_COUNT}')
    if doc.world is None:
        raise ValueError('a cena não tem mundo; use ./bar world create --size LxP')
    world = doc.world
    area = _clip(space.rect(doc, p), space._extent(world['grid']))
    if width > area[2]-area[0]+1e-9 or depth > area[3]-area[1]+1e-9:
        raise ValueError(f'{width:g}x{depth:g} m não cabe na área de busca {area}')
    xs, zs, step = _lattice(area, width, depth, float(world['grid']['spacing']), p)
    # Os manuais já entram como obstáculo do mundo; os gerados, só quando informados.
    manual = (world.get('pcg') or {}).get('manual', {})
    ground = pcg_space.Space(doc, world, kept=[item for ident, item in _generated(world).items() if ident not in manual])
    relief = _Relief(world, area)
    rules = list(space.spatial(doc).get('constraints', {}).values())
    found, refused, tested = [], Counter(), 0
    for z in zs:
        for x in xs:
            place = [x, z, x+width, z+depth]
            if any(_crosses(place, other) for other in found):
                continue
            tested += 1
            reason = _refusal(place, ground, relief, rules, limit, clearance)
            if reason:
                refused[reason] += 1
                continue
            found.append(place)
            if len(found) == count:
                break
        if len(found) == count:
            break
    centers = [((x0+x1)/2, (z0+z1)/2) for x0, z0, x1, z1 in found]
    surfaces = terrain_ops.sample_many(world, centers)
    free = [dict(rect=place, center=[x, surfaces[x, z].height, z], slope_max=_degrees(relief.grades[relief.window(place)].max()))
            for place, (x, z) in zip(found, centers)]
    # Sem `complete`, a contagem pedida encerrou a busca. O passo limita o que ela enxerga.
    return dict(size=[width, depth], area=area, free=free,
                search=dict(step=step, tested=tested, refused=dict(sorted(refused.items())), complete=len(found) < count))


def _clip(area, limits):
    x0, z0, x1, z1 = (max(area[0], limits[0]), max(area[1], limits[1]), min(area[2], limits[2]), min(area[3], limits[3]))
    if x0 >= x1 or z0 >= z1:
        raise ValueError(f'a área {area} fica fora da grade {limits}')
    return [x0, z0, x1, z1]


def _lattice(area, width, depth, spacing, p):
    """Cantos mínimos a testar em X e Z e o passo usado; sem --step, ele cresce até caber no limite."""
    x0, z0, x1, z1 = area
    free = max(x1-x0-width, 0.), max(z1-z0-depth, 0.)
    step = _number(p, 'step', None, .01, float('inf'), 'metros')
    if step is None:
        step = max(spacing, min(width, depth)/4)
        while _positions(free[0], step)*_positions(free[1], step) > MAX_CANDIDATES:
            step *= 1.25
    elif _positions(free[0], step)*_positions(free[1], step) > MAX_CANDIDATES:
        raise ValueError(f'--step testa mais de {MAX_CANDIDATES} posições; aumente-o ou reduza a área')
    # A última posição encosta na borda oposta, mesmo fora do passo.
    xs, zs = ([low+min(i*step, room) for i in range(_positions(room, step))] for low, room in zip((x0, z0), free))
    return xs, zs, step


def _positions(room, step):
    return ceil(room/step-1e-9)+1


def _refusal(place, ground, relief, rules, limit, clearance):
    """Motivo da recusa de um lugar, ou None quando ele está livre."""
    limits = [] if limit is None else [limit]
    for rule in rules:
        margin = rule.get('clearance', 0)
        if rule.get('forbidden'):
            if _crosses(_grown(place, margin), rule['rect']):
                return 'forbidden'
        elif _crosses(place, rule['rect']):
            clearance = max(clearance, margin)
            if 'slope_max' in rule:
                limits.append(rule['slope_max'])
    if limits and not relief.allows(place, min(limits)):
        return 'slope'
    square = polygons.rect(*_grown(place, clearance))
    if any(pcg_space._inside(ring, place[0], place[1]) for ring in ground.lakes):
        return 'obstacle'
    if any(polygons.overlaps(square, poly) for poly in ground.masks.near(square)):
        return 'obstacle'
    return None


# Inspeção

def _nearby(doc, p):
    at, radius, found = _near(doc, p)
    return dict(at=at, radius=radius, total=len(found), items=[dict(shape.row, distance=away) for away, shape in found])


def _region(doc, p):
    area = space.rect(doc, p)
    accepts = _filter(doc, p)
    rows = [shape.row for shape in _shapes(doc) if accepts(shape) and _touches(shape, area)]
    result = dict(rect=area, size=[area[2]-area[0], area[3]-area[1]], total=len(rows),
                  layers=dict(sorted(Counter(row['layer'] for row in rows).items())),
                  kinds=dict(sorted(Counter(row['kind'] for row in rows).items())),
                  constraints=_constraints(doc, area), items=rows)
    if doc.world is None or not _crosses(area, space._extent(doc.world['grid'])):
        return result | dict(terrain=None)
    return result | dict(terrain=_Relief(doc.world, area).summary())


def _slope(doc, p):
    limit = _slope_max(p)
    if doc.world is None:
        raise ValueError('a cena não tem mundo; use ./bar world create --size LxP')
    if 'at' not in p:
        area = space.rect(doc, p)
        return dict(rect=area) | _Relief(doc.world, area).summary(limit)
    if 'region' in p or 'rect' in p:
        raise ValueError('informe --at ou uma área, não os dois')
    x, z = space.point(doc, p)
    surface = terrain_ops.sample(doc.world, x, z)
    if surface is None:
        raise ValueError(f'o ponto {[x, z]} fica fora da grade do mundo')
    result = dict(position=[x, surface.height, z], slope=surface.slope, normal=list(surface.normal))
    return result if limit is None else result | dict(limit=limit, above=surface.slope > limit)


def _collision(doc, p):
    if 'id' in p:
        if p.keys() & {'at', 'size', 'region', 'rect', 'relative'}:
            raise ValueError('informe --id ou uma área, não os dois')
        target = _find(doc, p['id'], 'id')
        area = target.row['rect']
        rows = [shape.row for shape in _shapes(doc) if shape.solid and _apart(shape, target) and _overlap(shape, target)]
        blocked = {name: rule for name, rule in _constraints(doc, area).items() if rule.get('forbidden')}
        return dict(target=target.row, collides=bool(rows or blocked), items=rows, forbidden=blocked)
    if 'at' in p or 'size' in p:
        if 'region' in p or 'rect' in p:
            raise ValueError('informe --at com --size, ou --region, ou --rect')
        x, z = space.point(doc, p)
        width, depth = space.size(p)
        area = [x, z, x+width, z+depth]
    elif 'region' in p or 'rect' in p:
        area = space.rect(doc, p)
    else:
        raise ValueError('informe --id, --at com --size, --region ou --rect')
    rows = [shape.row for shape in _shapes(doc) if shape.solid and _touches(shape, area)]
    blocked = {name: rule for name, rule in _constraints(doc, area).items() if rule.get('forbidden')}
    outdoors = neighborhood.Outdoors(doc)
    door = pcg_space._DOOR
    accesses = [list(gate) for gate in (*outdoors.gates, *((x-door, z-door, x+door, z+door) for x, z in outdoors.doors))
                if _crosses(gate, area)]
    return dict(rect=area, collides=bool(rows or blocked or accesses), items=rows, forbidden=blocked, accesses=accesses)


def _apart(shape, target):
    """Pares que podem colidir: nem o próprio elemento, nem a construção e o que está nela, nem ruas que se cruzam,
    nem peças vizinhas de uma cerca."""
    a, b = shape.row, target.row
    if a['id'] == b['id'] or a['kind'] == b['kind'] == 'street':
        return False
    if shape.joint and target.joint and pcg_space.joined(shape.joint, target.joint):
        return False
    return shape.root is None or shape.root != target.root or shape.root not in (a['id'], b['id'])


def _distances(doc, p):
    ends = []
    for option in ('from', 'to'):
        if option not in p:
            raise ValueError(f'informe --{option} com um ID ou [X,Z]')
        value = p[option]
        if isinstance(value, list) or isinstance(value, str) and ',' in value:
            ends.append(_spot(*space.point(doc, dict(p, at=value))))
        else:
            ends.append(_find(doc, value, option))
    a, b = ends
    (ax, _, az), (bx, _, bz) = a.row['position'], b.row['position']
    # Um par não tem altura; entre dois elementos, `rise` é a diferença das posições em Y.
    rise = None if None in (a.row['id'], b.row['id']) else b.row['position'][1]-a.row['position'][1]
    return {'from': _end(a), 'to': _end(b), 'distance': _distance(a, b), 'centers': hypot(bx-ax, bz-az), 'rise': rise}


def _end(shape):
    x, _, z = shape.row['position']
    return dict(at=[x, z]) if shape.row['id'] is None else shape.row


# Seleção por agente

def _select_buildings(doc, p):
    return _select(doc, p, lambda shape: shape.row['kind'] in BUILDINGS)


def _select_objects(doc, p):
    return _select(doc, p, lambda shape: True)


def _select(doc, p, wanted):
    path, agent = _selection(doc, p)
    if 'at' in p:
        if 'region' in p or 'rect' in p:
            raise ValueError('informe --at com --radius ou uma área, não os dois')
        shapes = [shape for _, shape in _near(doc, p)[2]]
    elif 'radius' in p:
        raise ValueError('--radius exige --at X,Z')
    else:
        accepts = _filter(doc, p)
        shapes = [shape for shape in _shapes(doc) if accepts(shape)]
        if 'region' in p or 'rect' in p:
            area = space.rect(doc, p)
            shapes = [shape for shape in shapes if _touches(shape, area)]
        elif 'relative' in p:
            raise ValueError('--relative exige --rect ou --at')
    rows = [shape.row for shape in shapes if wanted(shape)]
    ids, token = sorted({row['id'] for row in rows}), studio.revision(doc)
    saved = not (p.get('preview') or p.get('batch'))
    if saved:
        path.parent.mkdir(parents=True, exist_ok=True)
        editing._replace(path, json.dumps(dict(ids=ids, revision=token), ensure_ascii=False))
    return dict(agent=agent, revision=token, saved=saved, total=len(ids), ids=ids,
                layers=dict(sorted(Counter(row['layer'] for row in rows).items())))


def selected(doc, p):
    """IDs guardados pelo agente de `p` nesta fonte; recusa a seleção ausente ou feita em outra revisão."""
    path, agent = _selection(doc, p)
    again = 'use ./bar select buildings ou ./bar select objects'
    try:
        record = house.read_json(path)
    except FileNotFoundError:
        raise ValueError(f'o agente {agent} não tem seleção nesta cena; {again}') from None
    except ValueError as error:
        raise ValueError(f'seleção do agente {agent} ilegível; {again}') from error
    if not isinstance(record, dict) or record.keys() != {'ids', 'revision'} or not isinstance(record['ids'], list):
        raise ValueError(f'seleção do agente {agent} ilegível; {again}')
    if record['revision'] != studio.revision(doc):
        raise Invalid('studio', 'selection', f'seleção do agente {agent} obsoleta: a cena mudou',
                      f'Refaça a seleção: {again}', code='stale_revision')
    return record['ids']


def _selection(doc, p):
    agent = p.get('agent', 'default')
    if not isinstance(agent, str) or not agent.strip():
        raise ValueError('--agent deve ser um texto não vazio')
    return project.BUILD / 'bar' / 'selection' / f'{editing.digest([str(doc.path), agent])}.json', agent


_HANDLERS = {
    'find free': _find_free,
    'inspect nearby': _nearby,
    'inspect region': _region,
    'inspect slope': _slope,
    'inspect collision': _collision,
    'inspect distance': _distances,
    'select buildings': _select_buildings,
    'select objects': _select_objects,
}
