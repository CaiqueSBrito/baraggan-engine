"""Aplica a prévia de dano local à geometria já validada da casa."""
from collections import defaultdict, deque
from dataclasses import dataclass
from functools import cache
from math import inf, sqrt
from random import Random

from structure import Invalid, RESISTANCE, bounds, intersects, number


_EPS = 1e-6
_XZ = (0, 2)
_FIELDS = {'id', 'x', 'z', 'height', 'pd', 'radius', 'side'}
_TARGET_ROOTS = {'wall', 'room', 'stairs'}
_LOADS = {'wall', 'floor', 'ceiling', 'pillar', 'beam', 'stairs'}


@dataclass(frozen=True)
class _Impact:
    id: str
    x: float
    z: float
    height: float
    pd: int
    radius: float
    side: int


def _read(impacts, house):
    if not isinstance(impacts, list):
        raise Invalid(house, 'impacts', 'sequência de impactos inválida', 'Use uma lista ordenada de objetos')
    for item in impacts:
        if (not isinstance(item, dict) or not _FIELDS <= item.keys() or
                item.keys() - _FIELDS - {'op'} or item.get('op', 'hit') != 'hit'):
            raise Invalid(house, 'impacts', 'formato de impacto inválido', 'Informe id, x, z, height, pd, radius e side')
        identifier = item['id']
        path = identifier.split('/') if isinstance(identifier, str) else []
        relative = (len(path) >= 2 and path[0] != house and
                    path[0] in _TARGET_ROOTS and path[1] not in _TARGET_ROOTS)
        if len(path) < 2 or relative or any(not part or part != part.strip() for part in path):
            raise Invalid(house, 'id', 'identificador de peça incompleto', 'Use o id completo com o prefixo da casa')
        for field in ('x', 'z', 'height', 'radius'):
            try:
                number(item[field], identifier, field)
            except OverflowError as error:
                raise Invalid(identifier, field, 'medida inválida', 'Use um número finito') from error
        if type(item['pd']) is not int or not 1 <= item['pd'] <= 5:
            raise Invalid(identifier, 'pd', 'PD fora dos limites', 'Use um inteiro de 1 a 5')
        if not .05 <= item['radius'] <= 1.5:
            raise Invalid(identifier, 'radius', 'raio fora dos limites', 'Use um raio de 0,05 a 1,5 m')
        if type(item['side']) is not int or item['side'] not in (-1, 1):
            raise Invalid(identifier, 'side', 'lado inválido', 'Use 1 ou -1 para indicar a face de entrada')
        if path[0] == house:
            yield _Impact(**{name: item[name] for name in _FIELDS})


def _core(entity):
    if entity.kind == 'wall':
        return (box for box in entity.boxes if box.get('wallCore'))
    return iter(entity.boxes)


def _inside(point, volume, axes):
    return all(volume[i][0] - _EPS <= point[i] <= volume[i][1] + _EPS for i in axes)


def _surface(entities, hit):
    entity = entities.get(hit.id)
    if entity is None or entity.kind not in ('wall', 'floor'):
        raise Invalid(hit.id, 'id', 'alvo de impacto inválido', 'Escolha uma parede ou piso desta casa')
    if entity.kind == 'wall':
        c = entity.components
        # O eixo normal aponta sempre para a coordenada crescente, não para um cômodo.
        normal = 2 if c['a'][1] == c['b'][1] else 0
        across = (2 - normal, 1)
        point = (hit.x, 3*c['floor'] + hit.height, hit.z)
        line = c['a'][normal // 2]
        low, high = line-c['thickness']/2, line+c['thickness']/2
        if (hit.height >= -_EPS and
                any(_inside(point, bounds(box), across) for box in _core(entity)) and
                any(_inside(point, bounds(box), (0, 1, 2)) for box in entity.boxes)):
            return entity, normal, point, low, high
    else:
        if hit.side != 1:
            raise Invalid(hit.id, 'side', 'piso só recebe impacto de cima', 'Use lado 1')
        high = 3*entity.components['floor']
        point = (hit.x, high, hit.z)
        if abs(hit.height) <= _EPS and any(_inside(point, bounds(box), (0, 1, 2)) for box in entity.boxes):
            return entity, 1, point, high-entity.components['thickness'], high
    raise Invalid(hit.id, 'point', 'ponto fora da superfície maciça', 'Escolha um ponto na peça, fora de vãos existentes')


def _disk(normal, point, radius):
    # Faixas inscritas no círculo: AABBs de render e colisão concordam no contorno. O recuo irregular
    # imita a alvenaria partida e depende só do tiro, para o mesmo impacto repetir o mesmo rombo.
    a, b = (i for i in range(3) if i != normal)
    rng = Random(f'{normal} {point[a]:.4f} {point[b]:.4f} {radius:.4f}')
    count = min(11, max(5, round(1.9*radius/.06)))
    edges = [.95*(2*i/count-1) for i in range(count+1)]
    for start, end in zip(edges, edges[1:]):
        half = radius * sqrt(1-max(start*start, end*end))
        volume = [(-inf, inf)] * 3
        volume[a] = (point[a]+radius*start, point[a]+radius*end)
        volume[b] = (point[b]-half*rng.uniform(.86, 1), point[b]+half*rng.uniform(.86, 1))
        yield tuple(volume)


def _overlap(a, b, axes=(0, 1, 2)):
    common = list(a)
    for i in axes:
        lo, hi = max(a[i][0], b[i][0]), min(a[i][1], b[i][1])
        if hi-lo <= _EPS:
            return None
        common[i] = (lo, hi)
    return tuple(common)


def _subtract(box, cut):
    span = bounds(box)
    overlap = _overlap(span, cut)
    if overlap is None:
        return (box,)
    middle = list(span)
    pieces = []
    box = {k: v for k, v in box.items() if k != 'hidden'}  # O corte pode expor a face que estava encoberta.
    for i, (lo, hi) in enumerate(overlap):
        start, end = middle[i]
        for a, b in ((start, lo), (hi, end)):
            if b-a > _EPS:
                part = middle.copy()
                part[i] = (a, b)
                pieces.append(dict(box, center=[(a+b)/2 for a, b in part], size=[b-a for a, b in part]))
        middle[i] = (lo, hi)
    return pieces


def _cut(entity, cuts, edits):
    changed = False
    for box in entity.boxes:
        before = edits.get(id(box), (box,))
        after = before
        for cut in cuts:
            after = [piece for fragment in after for piece in _subtract(fragment, cut)]
        if len(after) != len(before) or any(a is not b for a, b in zip(after, before)):
            edits[id(box)] = after
            changed = True
    return changed


def _in_depth(volume, axis, depth):
    result = list(volume)
    result[axis] = depth
    return tuple(result)


def _hit(hit, surface, cavities, ceilings, edits):
    entity, normal, point, low, high = surface
    core = entity.components['damage']['core']
    cavity, perforation, rupture = RESISTANCE[core]
    if hit.pd < cavity:
        return 'Sem rombo'
    disk = tuple(_disk(normal, point, hit.radius))
    through = disk if hit.pd >= perforation else ()
    shallow = ()
    if not through:
        if core == 'wood':
            # Só a interseção das marcas perde o fundo; pontos separados não acumulam PD.
            previous = cavities[entity.id]
            through = tuple(overlap for current in disk for prior in previous
                            if (overlap := _overlap(current, prior)) is not None)
            previous.extend(disk)
        fraction = .55 if core == 'wood' else .25 + .15*(hit.pd-cavity)
        bite = (high-low)*fraction
        depth = (high-bite, inf) if hit.side == 1 else (-inf, low+bite)
        shallow = tuple(_in_depth(volume, normal, depth) for volume in disk)
    opened = bool(through) and _cut(entity, through, edits)
    chipped = bool(shallow) and _cut(entity, shallow, edits)
    if through and entity.kind == 'floor':
        # Não estenda o furo à laje vizinha nem ao vazio de uma escada já existente.
        footprint = tuple(overlap for cut in through for box in entity.boxes
                          if (overlap := _overlap(cut, bounds(box), _XZ)) is not None)
        for ceiling in ceilings[entity.components['floor']-1]:
            opened = _cut(ceiling, footprint, edits) or opened
    if not (opened or chipped):
        return 'Sem dano adicional'
    if hit.pd >= rupture:
        return 'Ruptura localizada'
    return 'Rombo grande (atravessou)' if opened else 'Rombo pequeno (não atravessou)'


def _touch(a, b):
    overlap = [min(hi, end)-max(lo, start) for (lo, hi), (start, end) in zip(a, b)]
    return min(overlap) >= -_EPS and sum(width > _EPS for width in overlap) >= 2


def _unsupported(building, edits):
    entities = building.entities
    affected = {entity.id for entity in entities.values()
                if any(id(box) in edits for box in entity.boxes)}
    if not affected:
        return []

    @cache
    def volumes(identifier, damaged):
        return tuple(bounds(piece) for box in _core(entities[identifier])
                     for piece in (edits.get(id(box), (box,)) if damaged else (box,)))

    @cache
    def bearing(identifier, damaged, top):
        current = volumes(identifier, damaged)
        if not current or entities[identifier].kind != 'wall':
            return current
        original = volumes(identifier, False)
        foot = min(span[1][0] for span in original)
        bases = [span for span in current if span[1][0] <= foot + _EPS]
        if not top:
            return bases
        crown = max(span[1][1] for span in original)
        if not damaged or identifier not in affected:
            return [span for span in current if span[1][1] >= crown - _EPS]
        # Um lintel separado da base não sustenta a laje, mesmo ainda visível.
        connected = set(bases)
        for span in bases:
            for neighbor in current:
                if neighbor not in connected and _touch(span, neighbor):
                    connected.add(neighbor)
                    bases.append(neighbor)
        return [span for span in bases if span[1][1] >= crown - _EPS]

    base = f'{building.id}/foundation'

    def carries(parent, child):
        if parent not in affected and child not in affected:
            return True
        contacts = bearing(child, True, False)
        if not contacts:
            return False
        if parent == base:
            return True
        supports = bearing(parent, True, True)
        if not supports:
            return False
        if any(intersects(a, b, _XZ) for a in supports for b in contacts):
            return True
        # Algumas ligações autorais são indiretas; não exija um contato que já não existia.
        return not any(intersects(a, b, _XZ) for a in bearing(parent, False, True)
                       for b in bearing(child, False, False))

    children = defaultdict(list)
    for child in entities.values():
        for parent in child.components.get('supports', ()):
            if carries(parent, child.id):
                children[parent].append(child.id)
    grounded = {base}
    queue = deque([base])
    while queue:
        for child in children[queue.popleft()]:
            if child not in grounded:
                grounded.add(child)
                queue.append(child)
    return sorted(e.id for e in entities.values() if e.kind in _LOADS and
                  e.id not in grounded and volumes(e.id, True))


def apply(plan, impacts):
    """Recorta uma planta íntegra; a ordem e as coordenadas pertencem à planta local."""
    entities = plan.building.entities
    # Valide o lote na superfície original. Um novo acerto não falha só porque
    # um acerto anterior da mesma sequência já abriu um furo naquele ponto.
    hits = [(hit, _surface(entities, hit)) for hit in _read(impacts, plan.building.id)]
    ceilings = defaultdict(list)
    for entity in entities.values():
        if entity.kind == 'ceiling':
            ceilings[entity.components['floor']].append(entity)
    cavities, edits, records = defaultdict(list), {}, []
    for hit, surface in hits:
        result = _hit(hit, surface, cavities, ceilings, edits)
        records.append(dict(id=hit.id, x=hit.x, z=hit.z, height=hit.height, pd=hit.pd,
                            radius=hit.radius, side=hit.side, result=result))
    unsupported = _unsupported(plan.building, edits)
    if edits:
        def replace(boxes):
            boxes[:] = [piece for box in boxes for piece in edits.get(id(box), (box,))]

        replace(plan.boxes)
        for entity in entities.values():
            if any(id(box) in edits for box in entity.boxes):
                replace(entity.boxes)
    for record in records:
        entities[record['id']].components['damage']['hits'].append(record)
    plan.damage = dict(hits=records, unsupported=unsupported)
