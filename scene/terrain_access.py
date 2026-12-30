"""Acessos do bairro sobre a infraestrutura: cotas de cruzamento, perfis, apoios e portões livres.

Só roda com mundo ativo que tem infrastructure. Recusa o candidato antes de qualquer gravação."""
from itertools import combinations
from math import atan2, ceil, degrees, floor, hypot

import numpy as np

import district
import neighborhood
import polygons
import terrain
import terrain_grid
import terrain_infra
import terrain_ops
import terrain_profile
from structure import Invalid

TOL = 1e-4  # Tolerância, em metros, para comparar a planta declarada com a planta atual.
LEVEL_TOL = .01  # Diferença máxima de cota entre dois eixos no cruzamento, em metros.
SUPPORT_TOL = .05  # Diferença máxima entre o chão e a altura de uma fundação base, em metros.
STEP = .5  # Espaçamento dos pontos do teste de acesso, em metros.
REACH = 2.  # Comprimento do portão quando nenhum eixo de rua o interrompe, em metros.
MAX_ACCESS_SLOPE = 45.  # Declive máximo, em graus, do piso do acesso.
STEP_UP = .17  # Desnível máximo entre o portão e o piso do lote, em metros (degrau nativo).
EXCESS_TOL = .001  # Piora tolerada do terreno acima do piso em relação ao mundo anterior, em metros.


def check(doc, world, near=None):
    """Recusa cruzamento em cotas incompatíveis, perfil órfão, fundação sem apoio e entrada bloqueada.

    `near` são os retângulos (x0, z0, x1, z1) do terreno alterado desde um estado já aceito: só as vias, os
    lotes e os portões que os tocam são conferidos de novo. Sem ele, o bairro inteiro."""
    outdoors = doc.outdoors
    infra = world.get('infrastructure') or {}
    water = _water(*world['spawn'], infra)
    if water is not None:
        raise Invalid(water, 'spawn', 'ponto inicial dentro de rio ou lago', 'Mova o ponto para solo seco')
    roads = {road.id: road for road in outdoors.streets}
    for ident in sorted(roads.keys() & infra.keys()):
        if infra[ident]['kind'] in ('river', 'lake'):
            raise Invalid(ident, 'id', 'água e via usam o mesmo identificador', 'Escolha um ID exclusivo para o rio ou lago')
    profiles = {ident: spec for ident, spec in infra.items() if spec['kind'] == 'road'}
    foundations = {ident: spec for ident, spec in infra.items() if spec['kind'] == 'foundation'}
    for ident in profiles:
        if ident not in roads:
            raise Invalid(ident, 'id', 'perfil sem via correspondente', 'Remova o perfil órfão')
    imported = terrain.imported(world)
    paths, levels = {}, {}
    changed = roads.keys()
    if near is not None:
        # Uma via alterada também se confere contra as que a cruzam, mesmo que elas estejam fora.
        changed = {ident for ident, road in roads.items()
                   if _touches(near, _around(road.line.points, profiles.get(ident), road))}
    needed = set(changed) if near is None else {
        other for ident in changed for other, road in roads.items()
        if other == ident or terrain_infra.intersections(roads[ident].line.points, road.line.points)}
    for ident, road in roads.items():
        if ident not in needed:
            continue
        spec = profiles.get(ident)
        if spec is None:
            paths[ident] = road.line.points
            levels[ident] = [0.] * len(road.line.points)
            continue
        _road_plan(ident, spec, road)
        paths[ident], levels[ident] = terrain_profile.axis(world, spec, imported)
        _slope(ident, spec, paths[ident], levels[ident])
    for road_a, road_b in combinations([road for ident, road in roads.items() if ident in needed], 2):
        if road_a.id not in profiles and road_b.id not in profiles or \
                road_a.id not in changed and road_b.id not in changed:
            continue
        for i, t, j, u in terrain_infra.intersections(paths[road_a.id], paths[road_b.id]):
            za, zb = _lerp(levels[road_a.id], i, t), _lerp(levels[road_b.id], j, u)
            if abs(za - zb) > LEVEL_TOL:
                x, z = _at(paths[road_a.id], i, t)
                raise Invalid(f'{road_a.id}/{road_b.id}', 'levels',
                              f'cotas diferem {abs(za - zb):.3f} m em ({x:.2f}, {z:.2f})',
                              'Ajuste as cotas do cruzamento')
    rects = {ident: _foundation_plan(ident, spec, outdoors) for ident, spec in foundations.items()}
    gates = dict(zip(outdoors.lots, outdoors.gates))
    grid = world['grid']
    buildings = list(doc.buildings.values())
    for ident, lot in outdoors.lots.items():
        gate = gates[ident]
        if ident not in foundations and not _in_grid(gate, grid):
            continue
        rect = rects.get(ident, _rect(lot))
        if near is not None and not _touches(near, rect) and not _touches(near, gate):
            continue
        spec = foundations.get(ident)
        points = [(rect[0], rect[1]), (rect[2], rect[3]), (gate[0], gate[1]), (gate[2], gate[3])]
        surface = _sampler(world, imported, points)
        if spec is not None and spec['mode'] == 'base':
            _support(ident, spec['height'], rect, surface, grid)
        reach = _reach(gate, roads)
        floor = outdoors.fields[ident]['position'][1]
        excess = _clearance(ident, rect, reach, surface, grid, floor, infra)
        if excess > 0 and not _was_excess(doc, world, ident, rect, floor, excess):
            raise Invalid(ident, 'gate', f'terreno {excess:.2f} m acima do piso do lote',
                          'Nivele o lote com o piso')
        _access(ident, reach, surface, buildings, ident, infra)


def defaults(doc):
    """Specs sugeridas por ID para o Inspector: via em follow e lote em nível, com os campos derivados da planta."""
    outdoors = doc.outdoors
    result = {}
    for road in outdoors.streets:
        result[road.id] = {'kind': 'road', 'mode': 'follow', 'path': [list(p) for p in road.line.points],
                           'levels': [], 'width': 2*road.reach, 'blend': 2, 'maxSlope': 12}
    for ident, lot in outdoors.lots.items():
        _, height, _ = outdoors.fields[ident]['position']
        result[ident] = {'kind': 'foundation', 'mode': 'level', 'rect': list(lot), 'height': height, 'blend': 2}
    return result


def _rect(lot):
    return tuple(float(v) for v in lot)


def _touches(near, rect):
    """Algum retângulo de `near` cruza `rect`? Os dois aceitam cantos em qualquer ordem."""
    x0, x1 = sorted((rect[0], rect[2]))
    z0, z1 = sorted((rect[1], rect[3]))
    return any(a <= x1 and x0 <= c and b <= z1 and z0 <= d for a, b, c, d in near)


def _around(points, spec, road):
    """Retângulo da via com a transição do perfil."""
    grow = road.reach + (float(spec['blend']) if spec else 0.)
    xs, zs = [p[0] for p in points], [p[1] for p in points]
    return min(xs)-grow, min(zs)-grow, max(xs)+grow, max(zs)+grow


def _close(a, b):
    return abs(a - b) <= TOL


def _road_plan(ident, spec, road):
    """Perfil de via acompanha a planta: mesmo trajeto e mesma largura total."""
    same_path = len(spec['path']) == len(road.line.points) and all(
        _close(p[0], q[0]) and _close(p[1], q[1]) for p, q in zip(spec['path'], road.line.points))
    if not same_path or not _close(spec['width'], 2*road.reach):
        raise Invalid(ident, 'path', 'a planta da via mudou; renove ou remova o perfil antes de alterar a planta',
                      'Renove o perfil ou remova-o antes de alterar a planta')


def _foundation_plan(ident, spec, outdoors):
    """Fundação acompanha o lote: mesmo retângulo e altura igual à posição do lote; devolve o retângulo."""
    lot = outdoors.lots.get(ident)
    if lot is None:
        raise Invalid(ident, 'id', 'fundação sem lote correspondente', 'Remova a fundação órfã')
    rect = _rect(lot)
    _, height, _ = outdoors.fields[ident]['position']
    if len(spec['rect']) != 4 or not all(_close(a, b) for a, b in zip(spec['rect'], rect)) \
            or not _close(spec['height'], height):
        raise Invalid(ident, 'rect', 'a planta do lote mudou; renove ou remova a fundação antes de alterar a planta',
                      'Renove a fundação ou remova-a antes de alterar a planta')
    return rect


def _slope(ident, spec, points, levels):
    """Cada trecho do eixo respeita o declive máximo da via."""
    for i in range(len(points) - 1):
        length = hypot(points[i+1][0] - points[i][0], points[i+1][1] - points[i][1])
        angle = degrees(atan2(abs(levels[i+1] - levels[i]), length))
        if angle > spec['maxSlope']:
            raise Invalid(ident, 'levels', f'inclinação de {angle:.1f}° no trecho {i} acima do limite',
                          'Suavize as cotas ou alongue o trecho')


def _lerp(values, i, t):
    return values[i] + (values[i+1] - values[i])*t


def _at(points, i, t):
    return points[i][0] + (points[i+1][0] - points[i][0])*t, points[i][1] + (points[i+1][1] - points[i][1])*t


def _sampler(world, imported, points):
    """Compõe só a janela que envolve os pontos, uma vez, e devolve o amostrador de superfície local."""
    nx, nz = terrain_grid.validate_grid(world['grid'])
    ox, oz = (float(v) for v in world['grid']['origin'])
    spacing = float(world['grid']['spacing'])
    xs = [p[0] for p in points]
    zs = [p[1] for p in points]
    i0 = min(max(floor((min(xs) - ox)/spacing), 0), nx - 1)
    j0 = min(max(floor((min(zs) - oz)/spacing), 0), nz - 1)
    i1 = min(max(ceil((max(xs) - ox)/spacing) + 1, i0 + 1), nx)
    j1 = min(max(ceil((max(zs) - oz)/spacing) + 1, j0 + 1), nz)
    heights = terrain.compose(world, bounds=(i0, j0, i1, j1), imported=imported)
    grid, material = world['grid'], world['material']

    def surface(x, z):
        found = terrain_grid.locate(grid, x, z)
        if found is None:
            return None
        i, j, u, v = found
        if not (i0 <= i < i1 and j0 <= j < j1):
            return None
        i, j = i-i0, j-j0
        return terrain_grid.interpolate(heights[j:j+2, i:i+2], u, v, spacing, material)

    return surface


def _support(ident, height, rect, surface, grid):
    """Fundação base apoiada no chão: cantos, centro e perímetro a cada espaçamento da grade."""
    x0, z0, x1, z1 = rect
    spacing = float(grid['spacing'])
    nx, nz = max(1, ceil((x1 - x0)/spacing)), max(1, ceil((z1 - z0)/spacing))
    pts = {(x0 + (x1 - x0)*k/nx, z) for k in range(nx + 1) for z in (z0, z1)}
    pts |= {(x, z0 + (z1 - z0)*k/nz) for k in range(nz + 1) for x in (x0, x1)}
    pts.add(((x0 + x1)/2, (z0 + z1)/2))
    for x, z in sorted(pts):
        s = surface(x, z)
        if s is None:
            raise Invalid(ident, 'rect', f'apoio fora da grade em ({x:.2f}, {z:.2f})', 'Use um lote dentro da grade')
        if abs(s.height - height) > SUPPORT_TOL:
            raise Invalid(ident, 'height', f'sem apoio a {abs(s.height - height):.2f} m da altura em ({x:.2f}, {z:.2f})',
                          'Ajuste a altura ou a base da fundação')


def _in_grid(gate, grid):
    """Verdadeiro quando as duas pontas do portão ficam dentro da grade."""
    nx, nz = terrain_grid.validate_grid(grid)
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    x1, z1 = ox + nx*spacing, oz + nz*spacing
    return all(ox <= x <= x1 and oz <= z <= z1 for x, z in ((gate[0], gate[1]), (gate[2], gate[3])))


def _reach(gate, roads):
    """Portão até o primeiro eixo de rua que cruza a linha central; sem cruzamento, REACH metros da borda do lote."""
    gx0, gz0, gx1, gz1 = gate
    length = abs(gz0 - gz1)
    if length == 0:
        return gate
    cx = (gx0 + gx1)/2
    line = [(cx, gz1), (cx, gz0)]
    hits = [t for road in roads.values() for _, t, _, _ in terrain_infra.intersections(line, road.line.points)]
    reach = min(hits)*length if hits else min(REACH, length)
    return gx0, gz1 + (gz0 - gz1)*reach/length, gx1, gz1


def _excess(rect, surface, grid, level):
    """Maior altura do terreno acima do piso nos vértices da grade contidos no lote inteiro, inclusive limites."""
    x0, z0, x1, z1 = rect
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    excess = 0.
    for j in range(ceil((z0 - oz)/spacing), floor((z1 - oz)/spacing) + 1):
        for i in range(ceil((x0 - ox)/spacing), floor((x1 - ox)/spacing) + 1):
            s = surface(ox + i*spacing, oz + j*spacing)
            if s is not None:
                excess = max(excess, s.height - level)
    return excess


def _clearance(ident, rect, gate, surface, grid, floor, infra):
    """Desnível do portão em relação ao piso, água no percurso até o lote e excesso de terreno acima do piso."""
    gx0, gz0, gx1, gz1 = gate
    x0, z0, x1, z1 = rect
    cx = (gx0 + gx1)/2
    edge = surface(cx, gz1)
    if edge is None:
        raise Invalid(ident, 'gate', 'portão sem chão na borda do lote', 'Ajuste o terreno ou a posição do lote')
    diff = abs(edge.height - floor)
    if diff > STEP_UP:
        raise Invalid(ident, 'gate', f'desnível de {diff:.2f} m em relação ao piso',
                      'Nivele o lote e ligue o portão ao terreno')
    for px, pz in ((cx, gz1), (cx, gz0), (x0, z0), (x1, z0), (x0, z1), (x1, z1), ((x0 + x1)/2, (z0 + z1)/2)):
        water = _water(px, pz, infra)
        if water is not None:
            raise Invalid(ident, 'gate', f'acesso interceptado pela água {water}', 'Afaste a água da entrada')
    return _excess(rect, surface, grid, floor)


def _was_excess(doc, world, ident, rect, floor, excess):
    """Aceita excesso só se o mundo anterior já o tinha, sem piora acima de EXCESS_TOL; sem mundo anterior, recusa."""
    previous = doc.world
    if previous is None or previous is world:
        return False
    x0, z0, x1, z1 = rect
    surface = _sampler(previous, terrain.imported(previous), [(x0, z0), (x1, z1)])
    return excess - _excess(rect, surface, previous['grid'], floor) <= EXCESS_TOL


def _access(ident, gate, surface, buildings, lot_id, infra):
    """Linha central do portão, da borda do lote até a outra ponta, sem declive, sólido nem água."""
    gx0, gz0, gx1, gz1 = gate
    cx = (gx0 + gx1)/2
    z_lot, z_far = gz1, gz0
    n = max(1, ceil(abs(z_far - z_lot)/STEP))
    for k in range(n + 1):
        x, z = cx, z_lot + (z_far - z_lot)*k/n
        s = surface(x, z)
        if s is None:
            raise Invalid(ident, 'gate', f'acesso sem chão em ({x:.2f}, {z:.2f})', 'Ajuste o terreno ou a posição do lote')
        if s.slope > MAX_ACCESS_SLOPE:
            raise Invalid(ident, 'gate', f'declive de {s.slope:.1f}° no acesso', 'Suavize o declive do acesso')
        blocker = _solid(x, z, s.height, buildings, lot_id)
        if blocker is not None:
            raise Invalid(ident, 'gate', f'acesso cruza o sólido {blocker}', 'Afaste a construção da entrada')
        water = _water(x, z, infra)
        if water is not None:
            raise Invalid(ident, 'gate', f'acesso interceptado pela água {water}', 'Afaste a água da entrada')


def _solid(x, z, ground, buildings, lot_id):
    """Primeiro sólido externo de district._volumes que cruza o corpo em pé nesta posição; None se nenhum."""
    top = ground + terrain_ops.BODY_HEIGHT
    body = polygons.rect(x - terrain_ops.BODY_HALF, z - terrain_ops.BODY_HALF,
                         x + terrain_ops.BODY_HALF, z + terrain_ops.BODY_HALF)
    for building in buildings:
        if building.id == lot_id:
            continue
        for identifier, (_, (y0, y1), _), plant, _ in district._volumes(building):
            if y0 < top and ground < y1 and polygons.overlaps(body, plant):
                return identifier
    return None


def _water(x, z, infra):
    """Água que intercepta o ponto: dentro do lago ou dentro da faixa do rio."""
    px, pz = np.array([x]), np.array([z])
    for ident, spec in infra.items():
        if spec['kind'] == 'lake':
            if terrain_profile._inside(px, pz, spec['path'])[0]:
                return ident
        elif spec['kind'] == 'river':
            dist, _ = terrain_profile.project(px, pz, spec['path'], spec['levels'])
            if dist[0] <= spec['width']/2:
                return ident
    return None
