"""Converte o delta da planta em corpos de escombro e retira as caixas estáticas."""
from collections import defaultdict
from math import hypot

from structure import bounds


_EPS = 1e-6  # A mesma tolerância geométrica de damage.apply.
_MAX_SPAN = 3.0  # Um impacto de raio máximo ainda cabe inteiro; não derrubar uma laje de sala inteira.
_COMPOUND = {'stairs', 'rail', 'window', 'outlet', 'switch'}


def _overlap(a, b):
    return tuple(min(hi, end) - max(lo, start) for (lo, hi), (start, end) in zip(a, b))


def _subtract(span, cutter):
    intersection = tuple((max(lo, start), min(hi, end))
                         for (lo, hi), (start, end) in zip(span, cutter))
    if any(hi - lo <= _EPS for lo, hi in intersection):
        yield span
        return
    middle = list(span)
    for axis, (lo, hi) in enumerate(intersection):
        start, end = middle[axis]
        for a, b in ((start, lo), (hi, end)):
            if b - a > _EPS:
                part = middle.copy()
                part[axis] = a, b
                yield tuple(part)
        middle[axis] = lo, hi


def _uncovered(span, cutters):
    spans = [span]
    for cut in cutters:
        spans = [part for rest in spans for part in _subtract(rest, cut)]
        if not spans:
            break
    return spans


def _loss(old, current, falling):
    """Separa perda pelo corte de perda por gravidade, ambas contidas no volume anterior."""
    remaining, seen = defaultdict(list), defaultdict(list)
    for box in current:
        remaining[box['material']].append(bounds(box))
    cut, dropped = [], []
    for box in old:
        material = box['material']
        span = bounds(box)
        if min(hi - lo for lo, hi in span) <= _EPS:
            continue
        for unique in _uncovered(span, seen[material]):
            removed = _uncovered(unique, remaining[material])
            cut.extend((material, part) for part in removed)
            if falling:
                dropped.extend((material, part) for part in _uncovered(unique, removed))
            seen[material].append(unique)
    return cut, dropped


def _groups(parts):
    # Uma junta de face une o corpo, mas encostar só por uma aresta não basta.
    pending = list(reversed(parts))
    while pending:
        group = [pending.pop()]
        for _, span in group:
            disconnected = []
            for part in pending:
                lengths = _overlap(span, part[1])
                if min(lengths) >= -_EPS and sum(d > _EPS for d in lengths) >= 2:
                    group.append(part)
                else:
                    disconnected.append(part)
            pending = disconnected
        yield group


def _shards(group):
    low = [min(span[i][0] for _, span in group) for i in range(3)]
    high = [max(span[i][1] for _, span in group) for i in range(3)]
    axis = max(range(3), key=lambda i: high[i] - low[i])
    if high[axis] - low[axis] <= _MAX_SPAN:
        yield group
        return
    # O mesmo plano parte o núcleo e todos os acabamentos, sem inflar caixas finas.
    mid = (low[axis] + high[axis]) * .5
    sides = [], []
    for material, span in group:
        a, b = span[axis]
        if a < mid - _EPS:
            sides[0].append((material, span[:axis] + ((a, min(b, mid)),) + span[axis+1:]))
        if b > mid + _EPS:
            sides[1].append((material, span[:axis] + ((max(a, mid), b),) + span[axis+1:]))
    for side in sides:
        for part in _groups(side):
            yield from _shards(part)


def _layers(index):
    labels = index['layers']
    layers = {label.removeprefix('procedural: '): i for i, label in enumerate(labels)
              if label.startswith('procedural: ')}
    if len(labels) > 1 and labels[1] in ('linho', 'linen'):
        layers['linen'] = 1
    return layers


def _normal(wall):
    a, b = wall.components['a'], wall.components['b']
    return 2 if a[1] == b[1] else 0


def _velocity(entity, center, hits):
    if not hits:
        return [0., 0., 0.]
    floor = entity.components['floor']

    def distance(hit):
        return hypot(center[0] - hit['x'], center[1] - (3*floor + hit['height']),
                     center[2] - hit['z'])

    hit = min(hits, key=distance)
    # Na saída do corte o contorno ainda está justo: impulso tangencial
    # comprimiria o bloco contra a borda antes de ele deixar a cavidade.
    # A gravidade do Jolt atua desde o primeiro passo.
    velocity = [0., 0., 0.]
    if entity.kind == 'wall':
        velocity[_normal(entity)] = -.45 * hit['pd'] * hit['side']
    else:
        velocity[1] = -.25 * hit['pd']
    return velocity


def _fragment(group, layers, entity, hits):
    boxes = []
    weighted = [0., 0., 0.]
    total = 0.
    for material, span in group:
        if material not in layers:
            raise ValueError(f'{entity.id}: material arrancado ausente do atlas original: {material}')
        center = [(lo + hi) * .5 for lo, hi in span]
        size = [hi - lo for lo, hi in span]
        volume = size[0] * size[1] * size[2]
        total += volume
        for i, c in enumerate(center):
            weighted[i] += volume*c
        boxes.append(dict(center=center, size=size, layer=layers[material]))
    return dict(boxes=boxes, velocity=_velocity(entity, [v / total for v in weighted], hits))


def _wall_attaches(wall, accessory):
    normal = _normal(wall)
    edge_contact = accessory.kind == 'window'
    for box in wall.boxes:
        if not box.get('wallCore'):
            continue
        core = bounds(box)
        for part in accessory.boxes:
            lengths = _overlap(core, bounds(part))
            a, b = (lengths[i] for i in range(3) if i != normal)
            # Uma placa precisa de área atrás dela; o caixilho também se
            # apoia pelas arestas que encostam nas ombreiras ou no peitoril.
            if (lengths[normal] >= -.025 and max(a, b) > _EPS and
                    min(a, b) >= -_EPS and (edge_contact or min(a, b) > _EPS)):
                return True
    return False


def _falling(before, after):
    old, current = before.building.entities, after.building.entities
    # Uma recompilação a partir dos impactos pode trazer caixas de volta antes
    # do bake. Uma entidade já esvaziada nunca fornece volume para outro corpo.
    historic = {key for key in before.damage['unsupported'] if key not in old or not old[key].boxes}
    falling = set(after.damage['unsupported']) | historic
    falling.update(key for key, entity in old.items()
                   if not entity.boxes and key in current and current[key].boxes)
    for key, entity in current.items():
        c = entity.components
        # A folha, o batente e a ferragem renderizada da porta compartilham
        # slots posicionais com a exploração. Conserve o conjunto articulado.
        if entity.kind == 'door':
            falling.discard(key)
            continue
        parents = c.get('supports', ())
        if entity.kind not in ('rail', 'window'):
            mount = c.get('mount')
            parents = (mount,) if mount else ()
        if not entity.boxes or not parents:
            continue
        if all(parent in falling or parent in old and old[parent].boxes and
               (parent not in current or not current[parent].boxes) for parent in parents):
            falling.add(key)
        elif entity.kind in ('window', 'switch', 'outlet') and key in old and old[key].boxes:
            parent = parents[0]
            if (parent in current and parent in old and current[parent].kind == 'wall' and
                    _wall_attaches(old[parent], old[key]) and not _wall_attaches(current[parent], entity)):
                falling.add(key)
    return falling, historic


def _pane_in_opening(pane, opening):
    center, horizontal, vertical = pane
    axis = 0 if abs(horizontal[0]) > abs(horizontal[2]) else 2
    normal = 2 - axis
    origin, size = opening['center'], opening['size']
    return (abs(origin[axis] - center[axis]) <= _EPS and abs(origin[1] - center[1]) <= _EPS and
            abs(origin[normal] - center[normal]) <= size[normal] / 2 + _EPS and
            abs(size[axis] - 2*abs(horizontal[axis])) <= _EPS and
            abs(size[1] - 2*abs(vertical[1])) <= _EPS)


def _curtain_on_wall(curtain, opening):
    wall, u = curtain
    x, y, z = opening['center']
    anchor = wall.point(u, y - wall.floor, -.05)
    return 0 < y - wall.floor < wall.height and hypot(anchor[0] - x, anchor[2] - z) <= _EPS


def fracture(before, after, index):
    """Retorna fragmentos novos e prepara after para o bake, no referencial da cena jogável."""
    old, current = before.building.entities, after.building.entities
    falling, historic = _falling(before, after)
    layers = _layers(index)
    previous, reported = before.damage['hits'], after.damage['hits']
    hits = reported[len(previous):] if reported[:len(previous)] == previous else reported
    impacts, floor_impacts = defaultdict(list), defaultdict(list)
    for hit in hits:
        if hit['result'] in ('Sem rombo', 'Sem dano adicional'):
            continue
        impacts[hit['id']].append(hit)
        target = current.get(hit['id'])
        if target is not None and target.kind == 'floor':
            floor_impacts[target.components['floor'] - 1].append(hit)

    fragments = []
    for key, entity in old.items():
        if not entity.boxes:
            continue
        current_entity = current.get(key)
        remaining = current_entity.boxes if current_entity is not None else ()
        if key not in falling and entity.boxes == remaining:
            continue
        cut, dropped = _loss(entity.boxes, remaining, key in falling)
        relevant = (floor_impacts[entity.components['floor']] if entity.kind == 'ceiling'
                    else impacts[key])
        for group in _groups(cut):
            fragments.extend(_fragment(part, layers, entity, relevant) for part in _shards(group))
        if dropped and entity.kind in _COMPOUND:
            fragments.append(_fragment(dropped, layers, entity, ()))
        else:
            for group in _groups(dropped):
                fragments.extend(_fragment(part, layers, entity, ()) for part in _shards(group))

    lost_windows, unmounted_curtains = [], []
    removed = set()
    for key in falling:
        entity = current.get(key)
        if entity is None:
            continue
        removed.update(map(id, entity.boxes))
        if entity.kind == 'window':
            opening = entity.components['opening']
            lost_windows.append(opening)
            parent, = entity.components['supports']
            if parent in falling or parent not in current or not current[parent].boxes:
                unmounted_curtains.append(opening)

    # Vidro é uma superfície, e tecido/varão são malhas. Sem slots de porta,
    # podem sair do bake; não os converta em falsas caixas opacas de colisão.
    if lost_windows:
        after.panes = [pane for pane in after.panes
                       if not any(_pane_in_opening(pane, opening) for opening in lost_windows)]
    if unmounted_curtains:
        after.curtains = [curtain for curtain in after.curtains
                          if not any(_curtain_on_wall(curtain, opening) for opening in unmounted_curtains)]
    if removed:
        after.boxes = [box for box in after.boxes if id(box) not in removed]
        for entity in current.values():
            if any(id(box) in removed for box in entity.boxes):
                entity.boxes = [box for box in entity.boxes if id(box) not in removed]
    for key in falling & current.keys():
        entity = current[key]
        # NAV1 deriva rampas da entidade, não das caixas de degraus.
        if entity.kind == 'stairs':
            if entity.components['floor'] == 0:
                after.stairs = None
            del current[key]
    if historic - set(after.damage['unsupported']):
        after.damage = dict(after.damage, unsupported=sorted(historic | set(after.damage['unsupported'])))
    return dict(fragments=fragments)
