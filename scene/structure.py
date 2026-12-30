"""Entidades de autoria em metros locais. Nenhum índice do pacote é uma identidade."""
from collections import defaultdict, deque
from dataclasses import dataclass
from math import isfinite


class Invalid(ValueError):
    def __init__(self, entity, field, cause, fix, *, code='invalid_value'):
        self.detail = dict(code=code, entity=entity, field=field, cause=cause, fix=fix)
        super().__init__(f'{entity} · {field}: {cause}. {fix}')


def key(value, owner, field='id'):
    if not isinstance(value, str) or not value.strip() or '/' in value or value != value.strip():
        raise Invalid(owner, field, 'identificador inválido', 'Use um nome não vazio sem barras ou espaços nas pontas')
    return value


def number(value, owner, field):
    if type(value) not in (float, int) or not isfinite(value):
        raise Invalid(owner, field, 'medida inválida', 'Use um número finito')
    return value


def vector(value, owner, field, length=3):
    if not isinstance(value, (tuple, list)) or len(value) != length:
        raise Invalid(owner, field, 'dimensão inválida', f'Use {length} números finitos')
    for item in value:
        number(item, owner, field)
    return value


def bounds(box):
    return tuple((c-s/2, c+s/2) for c, s in zip(box['center'], box['size']))


def intersects(a, b, axes=(0, 1, 2)):
    # Laço aberto: um bairro compara milhões de pares, e quase todos se separam no primeiro eixo.
    for i in axes:
        (low, high), (start, end) = a[i], b[i]
        if (high if high < end else end) - (low if low > start else start) <= 1e-6:
            return False
    return True


def _subtract(rect, hole):
    x0, z0, x1, z1 = rect
    a, b, c, d = max(x0, hole[0]), max(z0, hole[1]), min(x1, hole[2]), min(z1, hole[3])
    if a >= c or b >= d:
        yield rect
        return
    for part in ((x0, z0, a, z1), (c, z0, x1, z1), (a, z0, c, b), (a, d, c, z1)):
        if part[0] < part[2] and part[1] < part[3]:
            yield part


def carve(rect, holes):
    """Retângulos (x0, z0, x1, z1) que sobram de `rect` sem os `holes`."""
    pieces = [rect]
    for hole in holes:
        pieces = [rest for part in pieces for rest in _subtract(part, hole)]
    return pieces


# PD mínima para cavidade, perfuração e perda do trecho intacto, respectivamente.
RESISTANCE = {'wood': (1, 2, 3), 'concrete': (2, 4, 5), 'metal': (3, 4, 5)}
STRUCTURAL = {
    'floor': 'slab', 'ceiling': 'slab', 'stairs': 'ramp', 'rail': 'fixed',
    'wall': 'fixed', 'door': 'hinged', 'window': 'frame',
    'pillar': 'fixed', 'beam': 'fixed',
    'boundary': 'fixed', 'post': 'fixed', 'gate': 'fixed',
}


@dataclass
class Entity:
    id: str
    kind: str
    rooms: tuple[str, ...]
    components: dict
    boxes: list

    def describe(self):
        components = self.components.copy()
        if self.boxes:
            extents = [bounds(box) for box in self.boxes]
            components['mesh'] = {
                'bounds': [(min(lo for lo, hi in axis), max(hi for lo, hi in axis)) for axis in zip(*extents)],
                'materials': sorted({box['material'] for box in self.boxes}),
                'boxes': len(self.boxes),
            }
        return dict(id=self.id, kind=self.kind, rooms=self.rooms, components=components)


class Building:
    def __init__(self, identifier, classification, position):
        self.id = key(identifier, 'building')
        self.entities = {}
        self.add('', 'building', classification=classification, position=vector(position, self.id, 'position'))

    def add(self, path, kind, rooms=(), *, boxes=None, **components):
        identifier = f'{self.id}/{path}' if path else self.id
        if identifier in self.entities:
            raise Invalid(identifier, 'id', 'identificador repetido', 'Atribua um id próprio a cada instância')
        self.entities[identifier] = Entity(identifier, kind, tuple(rooms), components, boxes or [])
        return identifier

    def part(self, path, kind, rooms, boxes, supports, core, **components):
        return self.add(path, kind, rooms, boxes=boxes, supports=list(supports),
                        damage={'core': core, 'hits': []}, collider=STRUCTURAL[kind], **components)

    def validate(self):
        root = self.entities[self.id]
        classification = root.components['classification']
        if classification == 'street':
            return
        if classification == 'scenery':
            if len(self.entities) != 1 or not root.boxes or 'damage' in root.components or 'supports' in root.components:
                raise Invalid(self.id, 'classification', 'cenário com interior ou sem volume', 'Forneça só o volume externo')
            return
        if classification != 'playable':
            raise Invalid(self.id, 'classification', 'classificação desconhecida', 'Use playable, scenery ou street')
        base = f'{self.id}/foundation'
        if base not in self.entities or self.entities[base].kind != 'foundation':
            raise Invalid(self.id, 'foundation', 'fundação ausente', 'Defina a raiz da estrutura jogável')
        children = defaultdict(list)
        degree = {}
        for part in self.entities.values():
            if part.kind not in STRUCTURAL:
                continue
            c = part.components
            damage = c.get('damage')
            core = damage.get('core') if isinstance(damage, dict) else None
            if not isinstance(core, str) or core not in RESISTANCE:
                raise Invalid(part.id, 'damage.core', 'sem resposta a dano', 'Use wood, concrete ou metal como núcleo')
            if not isinstance(damage.get('hits'), list):
                raise Invalid(part.id, 'damage.hits', 'estado de dano inválido', 'Inicialize a lista de impactos da peça')
            if not part.boxes or c.get('collider') != STRUCTURAL[part.kind]:
                raise Invalid(part.id, 'collider', 'trecho incompleto', 'Gere malha e colisor juntos')
            degree[part.id] = 0
            for parent in c.get('supports', ()):
                target = self.entities.get(parent)
                if not target or (parent != base and target.kind not in STRUCTURAL):
                    raise Invalid(part.id, 'supports', f'apoio inexistente: {parent}', 'Use uma peça desta instância')
                if target.kind == 'wall' and not target.components['bearing'] and part.kind not in ('door', 'window'):
                    raise Invalid(part.id, 'supports', f'divisória não portante: {parent}', 'Escolha uma peça portante')
                children[parent].append(part.id)
                degree[part.id] += 1
        # Uma ligação local (inclusive um ciclo) não basta: é preciso chegar à fundação.
        reached = {base}
        queue = deque([base])
        while queue:
            for child in children[queue.popleft()]:
                if child not in reached:
                    reached.add(child)
                    queue.append(child)
        for part in self.entities.values():
            if part.kind in STRUCTURAL and part.id not in reached:
                raise Invalid(part.id, 'supports', 'sem caminho até a fundação', 'Verifique os apoios e o pavimento inferior')
        # Um apoio alternativo até a raiz não torna válido um ciclo de dependências.
        queue = deque([base])
        while queue:
            for child in children[queue.popleft()]:
                degree[child] -= 1
                if not degree[child]:
                    queue.append(child)
        for part, remaining in degree.items():
            if remaining:
                raise Invalid(part, 'supports', 'ciclo entre apoios', 'Desfaça a dependência circular')
        self._check_openings()

    def _openings(self):
        for part in self.entities.values():
            if 'opening' in part.components:
                yield part.id, part.components['opening']

    def _check_openings(self):
        fixed = []
        gaps = [(owner, bounds(box)) for owner, box in self._openings()]
        for part in self.entities.values():
            for box in part.boxes:
                if 'footprint' in box:
                    self.check_footprint(box['mount'], box['footprint'])
                elif box.get('solid') or part.kind in ('fixtures', 'floor', 'ceiling'):
                    fixed.append((part.id, bounds(box)))
        for opening, gap in gaps:
            for owner, solid in fixed:
                if intersects(gap, solid):
                    raise Invalid(opening, 'opening', f'vão obstruído por {owner}', 'Recorte ou desloque o sólido fixo')

    def check_footprint(self, owner, footprint):
        """Testa o colisor orientado que será gravado no pacote, sem inflá-lo para uma AABB."""
        x, z, u, v, ax, az, bottom, top = footprint
        a, b = abs(ax), abs(az)
        for opening, gap in self._openings():
            cx, cy, cz = gap['center']
            w, h, d = (s/2 for s in gap['size'])
            dx, dz = cx-x, cz-z
            # Eixos separadores: altura, X e Z da planta e os dois eixos locais do modelo.
            if min(top-cy+h, cy+h-bottom,
                   w + a*u + b*v - abs(dx), d + b*u + a*v - abs(dz),
                   u + a*w + b*d - abs(ax*dx + az*dz),
                   v + b*w + a*d - abs(ax*dz - az*dx)) > 1e-6:
                raise Invalid(opening, 'opening', f'vão obstruído por {owner}', 'Desloque o modelo ou o vão')
