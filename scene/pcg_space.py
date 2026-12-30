"""Espaço de colocação do PCG: o que ocupa o chão do bairro e a região de terreno que cada ponto possui.

Obstáculos são polígonos XZ num índice espacial: o chão fixo (lotes, ruas, acessos, partida e água), os corpos
colocados (modelos sólidos e moradores) e os objetos do próprio PCG. Um objeto ocupa o quadrado do raio; o módulo
em cadeia ocupa a faixa ao longo do seu eixo. Nada pode cruzar um obstáculo nem sair da grade do terreno.
Cada ponto tem um único dono de região; as outras que o raio toca viram refs."""
from math import ceil, cos, floor, hypot, radians, sin
from types import SimpleNamespace

import neighborhood
import pcg_schema
import polygons
import terrain_grid
from structure import Invalid


_DOOR = 1.2  # Meia largura, em metros, da faixa livre diante de cada porta.
_SPAWN = .5  # Raio, em metros, livre em volta do ponto de partida.
_MIN_RADIUS = .01


class Space:
    def __init__(self, doc, world, kept=()):
        outdoors = neighborhood.Outdoors(doc)
        self.grid = outdoors.grid
        if self.grid is None:
            raise Invalid('pcg', 'grid', 'mundo sem grade de terreno', 'Crie a grade do terreno antes de espalhar objetos')
        pcg = world.get('pcg') or {}
        self.graphs = pcg.get('graphs', {})
        self._modules = {}
        self.lakes = [spec['path'] for spec in world.get('infrastructure', {}).values() if spec['kind'] == 'lake']
        self.fixed = _fixed(outdoors, world)
        self.bodies = _bodies(doc)
        # Resultados protegidos e manuais: obstáculos que não se movem.
        self.masks = polygons.Masks([*self.fixed, *self.bodies,
                                     *(self.shape(item) for item in [*pcg.get('manual', {}).values(), *kept])])

    def shape(self, item):
        """Ocupação em planta de um item gerado ou manual."""
        return occupancy(self.graphs, item, self._modules)[0]

    def fits(self, poly):
        """Cabe o polígono convexo? Na grade, com os cantos e o meio fora dos lagos e sem cruzar obstáculo."""
        x0, z0, x1, z1 = polygons.box(poly)
        ox, oz = (float(v) for v in self.grid['origin'])
        width, depth = (float(v) for v in self.grid['size'])
        if not (ox <= x0 and x1 <= ox+width and oz <= z0 and z1 <= oz+depth):
            return False
        if any(in_lake(ring, poly) for ring in self.lakes):
            return False
        return not any(polygons.overlaps(poly, p) for p in self.masks.near(poly))

    def clear(self, point, radius):
        """Cabe o ponto com raio `radius`? O quadrado do raio cabe na grade, fora dos lagos e sem tocar obstáculo."""
        return self.fits(square(point['position'], radius))

    def reserve(self, point, radius):
        """Ocupa o quadrado do raio aceito, para os candidatos seguintes."""
        self.masks.add(square(point['position'], radius))

    def regions(self, point, radius):
        return regions(self.grid, point['position'], radius)


def regions(grid, position, radius):
    """(dono, refs): o dono é a região em que o ponto cai, limitada à última; refs, as outras que o raio toca."""
    x, _, z = position
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    region = grid['region']
    nx, nz = terrain_grid.validate_grid(grid)
    last_x, last_z = -(-nx // region)-1, -(-nz // region)-1
    owner = [min(max(floor((x-ox)/(spacing*region)), 0), last_x),
             min(max(floor((z-oz)/(spacing*region)), 0), last_z)]
    r = max(radius, 0.)
    i0, i1 = max(floor((x-r-ox)/spacing), 0), min(ceil((x+r-ox)/spacing), nx)
    j0, j1 = max(floor((z-r-oz)/spacing), 0), min(ceil((z+r-oz)/spacing), nz)
    refs = [[rx, rz] for rx, rz in terrain_grid.affected(grid, (i0, j0, i1, j1), halo=0) if [rx, rz] != owner]
    return owner, sorted(refs)


def square(position, radius):
    x, _, z = position
    h = max(radius, _MIN_RADIUS)
    return polygons.rect(x-h, z-h, x+h, z+h)


def strip(position, yaw, length, radius):
    """Faixa de um módulo: `length` ao longo do X local girado por `yaw` graus, meia espessura `radius`."""
    return _strip(_ends(position, yaw, length), max(radius, _MIN_RADIUS))[0]


def occupancy(graphs, item, modules):
    """(polígono, junta) de um item. O módulo ocupa a faixa do seu vão e tem junta (cadeia, pontas, alcance);
    os demais ocupam o quadrado do raio, sem junta. `modules` memoriza a origem por (grafo, nó)."""
    key = item['graph'], item['node']
    if key not in modules:
        modules[key] = _module(graphs, *key)
    if modules[key] is None:
        return square(item['position'], item['radius']*item['scale']), None
    length, turn = modules[key]
    yaw, length, radius = item['yaw']-turn, length*item['scale'], item['radius']*item['scale']
    joint = key, _ends(item['position'], yaw, length), reach(radius)
    return strip(item['position'], yaw, length, radius), joint


def reach(radius):
    """Distância entre pontas de peças que ainda se encostam, para meia espessura `radius`."""
    return 2*max(radius, _MIN_RADIUS)+1e-3


def meet(ends, others, within):
    return any(hypot(p[0]-q[0], p[1]-q[1]) <= within for p in ends for q in others)


def joined(a, b):
    """Juntas de peças vizinhas da mesma cadeia: o encontro delas não é colisão."""
    return a[0] == b[0] and meet(a[1], b[1], max(a[2], b[2]))


def _ends(position, yaw, length):
    x, _, z = position
    dx, dz = cos(radians(yaw))*length/2, -sin(radians(yaw))*length/2
    return [(x-dx, z-dz), (x+dx, z+dz)]


def in_lake(ring, poly):
    """Algum canto ou o meio do polígono cai dentro do lago? A margem já é obstáculo; isto cobre o interior."""
    return any(_inside(ring, x, z) for x, z in (*poly, polygons.centroid(poly)))


def _fixed(outdoors, world):
    """Chão que nada gerado ocupa: lotes, portões, portas, ruas, partida e água."""
    polys = [polygons.rect(*rect) for rect in outdoors.lots.values()]
    polys.extend(outdoors.plots.values())
    polys.extend(polygons.rect(*rect) for rect in outdoors.gates)
    polys.extend(polygons.rect(x-_DOOR, z-_DOOR, x+_DOOR, z+_DOOR) for x, z in outdoors.doors)
    polys.extend(p for row in outdoors.plan.bands.values() for p in row)
    sx, sz = world['spawn']
    polys.append(polygons.rect(sx-_SPAWN, sz-_SPAWN, sx+_SPAWN, sz+_SPAWN))
    for spec in world.get('infrastructure', {}).values():
        if spec['kind'] in ('river', 'lake'):
            # O leito é metade da largura; a margem é o blend. Os dois ficam livres.
            polys.extend(_strip(spec['path'], spec['width']/2+spec['blend']))
    return polys


def _bodies(doc):
    """Planta dos corpos colocados: modelos sólidos (inclusive cópias de prefab), pela forma do GLB, e moradores.

    Os móveis da planta não entram: já estão dentro do lote."""
    import editing  # Local: editing, models e studio carregam o resto da cena.
    import models
    import studio

    data = studio.contents(doc.data)

    def world_position(ident, position):
        root = ident.partition('/')[0]
        return neighborhood._point(position, doc.buildings[root].entities[root].components['position'])

    polys = []
    for ident, item in data.get('instances', {}).items():
        if not item.get('solid', item.get('collider') != 'none'):
            continue
        file = models.source(doc.path.parent, data['imports'], item['resource'])
        body = SimpleNamespace(id=ident, components=dict(item, resource=str(file),
                                                         position=world_position(ident, item['position'])))
        x, z, u, v, a, b, _, _ = editing.footprint(body)
        polys.append([(x+s*u*a-t*v*b, z+s*u*b+t*v*a) for s, t in ((-1, -1), (-1, 1), (1, 1), (1, -1))])
    for ident, npc in data.get('npcs', {}).items():
        polys.append(square(world_position(ident, npc['position']), float(npc.get('radius', .25))))
    return polys


def _module(graphs, graph, node):
    """(comprimento, giro) do nó `modules` que alimenta `node`; None se há outra distribuição no caminho."""
    stack, seen, found = [(graph, node)], set(), None
    while stack:
        name, ident = stack.pop()
        if (name, ident) in seen or name not in graphs or ident not in graphs[name]['nodes']:
            continue
        seen.add((name, ident))
        current = graphs[name]['nodes'][ident]
        kind = current['kind']
        if kind in ('grid', 'scatter', 'along', 'selection'):
            return None
        if kind == 'modules':
            args = pcg_schema.resolve(current['args'], graphs[name]['params'])
            found = args['length'], args['turn']
        if kind == 'subgraph':
            child = current['args']['graph']
            if child in graphs:
                stack.append((child, graphs[child]['output']))
        stack.extend((name, src) for src, dst, _ in graphs[name]['links'] if dst == ident)
    return found


def _inside(ring, x, z):
    """Paridade: cruzamentos de uma semirreta a partir do ponto com as arestas; vale para polígono côncavo."""
    inside = False
    for (ax, az), (bx, bz) in zip(ring, ring[1:] + ring[:1]):
        if (az > z) != (bz > z) and x < ax + (z-az)*(bx-ax)/(bz-az):
            inside = not inside
    return inside


def _strip(path, half):
    """Retângulos convexos ao longo de cada trecho do caminho, de meia largura `half`, sem trechos nulos."""
    out = []
    for (ax, az), (bx, bz) in zip(path, path[1:]):
        length = hypot(bx-ax, bz-az)
        if length == 0:
            continue
        nx, nz = -(bz-az)/length*half, (bx-ax)/length*half
        quad = [(ax+nx, az+nz), (bx+nx, bz+nz), (bx-nx, bz-nz), (ax-nx, az-nz)]
        if polygons.area(quad) < 0:
            quad.reverse()
        out.append(quad)
    return out
