"""Validação pura da infraestrutura do terreno: perfis de via, rios, lagos e cruzamentos.

Não importa terrain: quem publica a composição chama validate antes de gravar.
Coordenadas em metros, XZ global; cotas em Y."""

from math import atan2, ceil, degrees, floor, hypot, isfinite
from numbers import Real

from polygons import area
from structure import Invalid, key
from terrain_grid import validate_grid

OWNER = 'infrastructure'
EPS = 1e-9
SAME_LEVEL = 1e-6  # Tolerância, em metros, para dizer que dois eixos estão na mesma cota.
FIELDS = {
    'road': ('kind', 'mode', 'path', 'levels', 'width', 'blend', 'maxSlope'),
    'foundation': ('kind', 'mode', 'rect', 'height', 'blend'),
    'river': ('kind', 'path', 'levels', 'width', 'blend', 'depth'),
    'lake': ('kind', 'path', 'levels', 'width', 'blend', 'depth'),
}


def _num(value, ident, field):
    # Bool é subclasse de int; aceitá-lo mascararia erro de escrita.
    if isinstance(value, bool) or not isinstance(value, Real):
        raise Invalid(ident, field, 'valor não é número real', 'Use número finito em metros')
    try:
        number = float(value)
    except OverflowError:
        raise Invalid(ident, field, 'valor não é número finito', 'Use número finito em metros')
    if not isfinite(number):
        raise Invalid(ident, field, 'valor não é número finito', 'Use número finito em metros')
    return number


def _nonneg(value, ident, field):
    number = _num(value, ident, field)
    if number < 0:
        raise Invalid(ident, field, 'valor negativo', 'Use zero ou um valor positivo')
    return number


def _positive(value, ident, field):
    number = _num(value, ident, field)
    if number <= 0:
        raise Invalid(ident, field, 'valor não positivo', 'Use um valor maior que zero')
    return number


def _extent(grid):
    """Retângulo (x0, z0, x1, z1) da grade global, a partir de validate_grid."""
    nx, nz = validate_grid(grid)
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    return ox, oz, ox + nx*spacing, oz + nz*spacing


def _inside(x, z, box, ident, field, where):
    x0, z0, x1, z1 = box
    if not (x0 - EPS <= x <= x1 + EPS and z0 - EPS <= z <= z1 + EPS):
        raise Invalid(ident, field, f'{where} fica fora da grade', 'Use pontos dentro dos limites da grade')


def _point(value, ident, field):
    if not isinstance(value, list) or len(value) != 2:
        raise Invalid(ident, field, 'ponto inválido', 'Use [x, z] em metros')
    return _num(value[0], ident, field), _num(value[1], ident, field)


def _path(value, ident, box):
    if not isinstance(value, list) or len(value) < 2:
        raise Invalid(ident, 'path', 'trajeto precisa de pelo menos dois pontos', 'Use lista de [x, z]')
    points = [_point(p, ident, 'path') for p in value]
    for i, (x, z) in enumerate(points):
        _inside(x, z, box, ident, 'path', f'ponto {i}')
    for i in range(len(points) - 1):
        if points[i] == points[i + 1]:
            raise Invalid(ident, 'path', f'pontos {i} e {i + 1} coincidem', 'Remova o ponto repetido')
    return points


def _levels(value, ident, count):
    if not isinstance(value, list) or len(value) != count:
        raise Invalid(ident, 'levels', f'é preciso uma cota por ponto ({count})', f'Use {count} cotas em metros')
    return [_num(v, ident, 'levels') for v in value]


def _sub(a, b):
    return a[0] - b[0], a[1] - b[1]


def _cross(a, b):
    return a[0]*b[1] - a[1]*b[0]


def _dot(a, b):
    return a[0]*b[0] + a[1]*b[1]


def intersections(path1, path2):
    """Cruzamentos entre os segmentos de dois trajetos, como (i, t, j, u).

    i e j são os segmentos (ponto i ao i+1); t e u são os parâmetros em [0, 1] no cruzamento.
    Pontas contam. Trechos colineares que se sobrepõem dão os extremos comuns."""
    for i in range(len(path1) - 1):
        p0, p1 = path1[i], path1[i + 1]
        r = _sub(p1, p0)
        len_r = hypot(*r)
        len_r2 = _dot(r, r)
        for j in range(len(path2) - 1):
            q0, q1 = path2[j], path2[j + 1]
            s = _sub(q1, q0)
            len_s = hypot(*s)
            len_s2 = _dot(s, s)
            q = _sub(q0, p0)
            denom = _cross(r, s)
            if abs(denom) <= EPS*len_r*len_s:
                # Paralelos: só há contato se q0 estiver sobre a reta de p.
                if abs(_cross(q, r)) > EPS*len_r:
                    continue
                found = set()
                for t, point in ((0., p0), (1., p1)):
                    u = _dot(_sub(point, q0), s)/len_s2
                    if -EPS <= u <= 1 + EPS:
                        found.add((t, min(max(u, 0.), 1.)))
                for u, point in ((0., q0), (1., q1)):
                    t = _dot(_sub(point, p0), r)/len_r2
                    if -EPS <= t <= 1 + EPS:
                        found.add((min(max(t, 0.), 1.), u))
                for t, u in sorted(found):
                    yield i, t, j, u
                continue
            t = _cross(q, s)/denom
            u = _cross(q, r)/denom
            if -EPS <= t <= 1 + EPS and -EPS <= u <= 1 + EPS:
                yield i, min(max(t, 0.), 1.), j, min(max(u, 0.), 1.)


def _road(ident, spec, box):
    if spec['mode'] not in ('follow', 'grade'):
        raise Invalid(ident, 'mode', 'modo desconhecido', 'Use follow ou grade')
    path = _path(spec['path'], ident, box)
    _positive(spec['width'], ident, 'width')
    _nonneg(spec['blend'], ident, 'blend')
    slope = _num(spec['maxSlope'], ident, 'maxSlope')
    if not 0 < slope <= 45:
        raise Invalid(ident, 'maxSlope', 'inclinação fora de (0, 45]', 'Use um valor maior que zero e no máximo 45 graus')
    if spec['mode'] == 'follow':
        if spec['levels'] != []:
            raise Invalid(ident, 'levels', 'modo follow não aceita cotas', 'Use levels vazio ou mude para grade')
        return path, None
    levels = _levels(spec['levels'], ident, len(path))
    for i in range(len(path) - 1):
        dist = hypot(*_sub(path[i + 1], path[i]))
        angle = degrees(atan2(abs(levels[i + 1] - levels[i]), dist))
        if angle > slope:
            raise Invalid(ident, 'levels', f'inclinação de {angle:.2f}° no segmento {i} passa de {slope}°',
                          'Suavize as cotas ou afaste os pontos')
    return path, levels


def _foundation(ident, spec, box):
    if spec['mode'] not in ('level', 'base'):
        raise Invalid(ident, 'mode', 'modo desconhecido', 'Use level ou base')
    rect = spec['rect']
    if not isinstance(rect, list) or len(rect) != 4:
        raise Invalid(ident, 'rect', 'retângulo inválido', 'Use [x0, z0, x1, z1] em metros')
    x0, z0, x1, z1 = (_num(v, ident, 'rect') for v in rect)
    if not (x0 < x1 and z0 < z1):
        raise Invalid(ident, 'rect', 'retângulo não cresce em X e Z', 'Use x0 < x1 e z0 < z1')
    _inside(x0, z0, box, ident, 'rect', 'canto inicial')
    _inside(x1, z1, box, ident, 'rect', 'canto final')
    _num(spec['height'], ident, 'height')
    _nonneg(spec['blend'], ident, 'blend')


def _water(ident, spec, box):
    path = _path(spec['path'], ident, box)
    _positive(spec['width'], ident, 'width')
    _positive(spec['depth'], ident, 'depth')
    _nonneg(spec['blend'], ident, 'blend')
    return path, _levels(spec['levels'], ident, len(path))


def _river(ident, spec, box):
    _, levels = _water(ident, spec, box)
    for i in range(len(levels) - 1):
        if levels[i + 1] >= levels[i]:
            raise Invalid(ident, 'levels', f'o nível sobe ou repete no segmento {i}',
                          'Use cotas estritamente decrescentes na direção do rio')


def _lake(ident, spec, box):
    path, levels = _water(ident, spec, box)
    if len(path) < 4:
        raise Invalid(ident, 'path', 'lago precisa de pelo menos quatro pontos', 'Feche o contorno com ao menos três vértices')
    if path[0] != path[-1]:
        raise Invalid(ident, 'path', 'contorno do lago não fecha', 'Repita o primeiro ponto como último')
    if abs(area(path)) <= EPS:
        raise Invalid(ident, 'path', 'área do lago é nula', 'Afaste os vértices para formar uma área')
    if any(level != levels[0] for level in levels):
        raise Invalid(ident, 'levels', 'o lago precisa de nível constante', 'Use a mesma cota em todos os pontos')
    last = len(path) - 2  # Índice do último segmento do contorno fechado.
    for i, t, j, u in intersections(path, path):
        if i >= j:
            continue
        # Vértice compartilhado por segmentos vizinhos não é autointerseção.
        if j == i + 1 and t >= 1 - EPS and u <= EPS:
            continue
        if i == 0 and j == last and t <= EPS and u >= 1 - EPS:
            continue
        raise Invalid(ident, 'path', f'o contorno se cruza nos segmentos {i} e {j}', 'Remova o cruzamento do contorno')


_CHECKS = {'road': _road, 'foundation': _foundation, 'river': _river, 'lake': _lake}


def _roads_cross(entries):
    """Eixos de via com cotas que se cruzam precisam estar na mesma cota no ponto de contato."""
    for a, (ida, pa, la) in enumerate(entries):
        for idb, pb, lb in entries[a + 1:]:
            for i, t, j, u in intersections(pa, pb):
                ya = la[i] + (la[i + 1] - la[i])*t
                yb = lb[j] + (lb[j + 1] - lb[j])*u
                if abs(ya - yb) > SAME_LEVEL:
                    raise Invalid(idb, 'path', f'cruza {ida} no segmento {j} com cotas {yb:.3f} e {ya:.3f}',
                                  'Ajuste as cotas do cruzamento ou separe os eixos')


def validate(world):
    """Confere world['infrastructure'] quando presente; ausente não exige nada."""
    if 'infrastructure' not in world:
        return
    infra = world['infrastructure']
    if not isinstance(infra, dict) or not infra:
        raise Invalid(OWNER, 'infrastructure', 'infraestrutura precisa ser um objeto não vazio',
                      'Remova o campo ou use ids com objetos')
    box = _extent(world['grid'])
    grades = []
    for ident, spec in infra.items():
        key(ident, OWNER)
        if not isinstance(spec, dict):
            raise Invalid(ident, 'spec', 'entrada não é objeto', 'Use um dos quatro tipos de infraestrutura')
        kind = spec.get('kind')
        if not isinstance(kind, str) or kind not in FIELDS:
            raise Invalid(ident, 'kind', 'tipo desconhecido', 'Use road, foundation, river ou lake')
        if set(spec) != set(FIELDS[kind]):
            raise Invalid(ident, 'spec', f'campos não conferem com {kind}', 'Use exatamente ' + ', '.join(FIELDS[kind]))
        result = _CHECKS[kind](ident, spec, box)
        if kind == 'road' and result[1] is not None:
            grades.append((ident, *result))
    _roads_cross(grades)


def bounds(grid, spec):
    """Índices (i0, j0, i1, j1) inclusivos da malha global que a intervenção toca, limitados à grade.

    Vias, rios e lagos crescem pela metade da largura mais a transição; fundações só pela transição."""
    nx, nz = validate_grid(grid)
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    if spec['kind'] == 'foundation':
        x0, z0, x1, z1 = (float(v) for v in spec['rect'])
        grow = float(spec['blend'])
    else:
        xs = [float(p[0]) for p in spec['path']]
        zs = [float(p[1]) for p in spec['path']]
        x0, x1, z0, z1 = min(xs), max(xs), min(zs), max(zs)
        grow = float(spec['width'])/2 + float(spec['blend'])
    i0 = max(0, floor((x0 - grow - ox)/spacing))
    j0 = max(0, floor((z0 - grow - oz)/spacing))
    i1 = min(nx, ceil((x1 + grow - ox)/spacing))
    j1 = min(nz, ceil((z1 + grow - oz)/spacing))
    return i0, j0, i1, j1
