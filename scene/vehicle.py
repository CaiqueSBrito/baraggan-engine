"""Veículo declarado em projeto.json: volume, peças articuladas e vidro. Sem ele vale a picape de case_pickup."""
from dataclasses import dataclass
import json
import math
from pathlib import Path
import struct

import project
from structure import Invalid

RIG = 200  # Byte de movimento da primeira peça articulada; src/world/visibility.hpp: rigSlot.
MAX_PARTS = 24  # src/render/view.hpp: maxRig.
KINDS = ('porta_motorista', 'porta_passageiro', 'tampa', 'volante', 'roda_direcao', 'roda',
         'ponteiro_velocidade', 'ponteiro_rotacao', 'limpador', 'farol', 'freio', 're')


@dataclass(frozen=True)
class Part:
    node: str
    kind: str
    pivot: tuple
    axis: tuple
    angle: float  # Radianos do aberto ou do esterço máximo.


@dataclass(frozen=True)
class Vehicle:
    resource: str  # GLB relativo a modelos/.
    position: tuple
    center: tuple
    half: tuple
    base: float
    top: float
    glass: frozenset
    parts: tuple
    driving: dict | None = None

    def codes(self):
        return {part.node: RIG + i for i, part in enumerate(self.parts)}


def _nodes(file):
    """Nós de raiz do GLB, por nome, sem ler a geometria."""
    with file.open('rb') as stream:
        head = stream.read(20)
        if len(head) != 20:
            raise ValueError('cabeçalho GLB 2 incompleto')
        magic, version, size, length, kind = struct.unpack('<4s3I4s', head)
        if (magic != b'glTF' or version != 2 or kind != b'JSON'
                or size != file.stat().st_size or length > size - 20):
            raise ValueError('cabeçalho GLB 2 inválido')
        data = json.loads(stream.read(length))
    roots = data['scenes'][data.get('scene', 0)]['nodes']
    nodes = {}
    for i in roots:
        node = data['nodes'][i]
        name = node.get('name')
        if name:
            if name in nodes:
                raise ValueError(f'nó de raiz ambíguo: "{name}"')
            nodes[name] = node
    return nodes


def _numbers(value, count):
    if (not isinstance(value, list) or len(value) != count
            or any(type(n) not in (int, float) or not math.isfinite(n) for n in value)):
        raise ValueError(f'esperados {count} números')
    return tuple(float(n) for n in value)


def _part(row, nodes, seen):
    name = row['no']
    node = nodes.get(name)
    if node is None:
        raise ValueError(f'o modelo não tem o nó de raiz "{name}"')
    if name in seen:
        raise ValueError(f'nó "{name}" repetido')
    seen.add(name)
    if (node.get('rotation', [0, 0, 0, 1]) != [0, 0, 0, 1] or node.get('scale', [1, 1, 1]) != [1, 1, 1]
            or 'matrix' in node):
        raise ValueError(f'o nó "{name}" só pode ter translação, que é o pivô')
    if row['tipo'] not in KINDS:
        raise ValueError(f'tipo deve ser um de {", ".join(KINDS)}')
    axis = _numbers(row['eixo'], 3)
    length = math.hypot(*axis)
    if not length:
        raise ValueError('eixo nulo')
    degrees, = _numbers([row['graus']], 1)
    return Part(name, row['tipo'], _numbers(node.get('translation', [0, 0, 0]), 3),
                tuple(v / length for v in axis), math.radians(degrees))


# Limites de autoria em unidades SI, exceto rotação (rpm).
LIMITS = {
    'mass': (100, 30000), 'suspension': (.03, 1), 'spring': (500, 500000),
    'damping': (50, 50000), 'torque': (10, 5000), 'idle': (200, 3000),
    'redline': (1000, 16000), 'reverse': (.1, 20), 'final_drive': (.1, 20),
    'brake': (100, 500000), 'response': (.1, 40),
    'load': (1, 25000), 'motor_hz': (10, 500), 'horn_hz': (50, 2000),
}
POINTS = ('com', 'eye', 'seat', 'passenger', 'exit', 'cargo', 'hold', 'shoulder', 'chase', 'shift')
PAIRS = ('headlights', 'hands', 'feet')


def _driving(data, parts, center, half, top):
    if not isinstance(data, dict):
        raise ValueError('conducao deve ser um objeto')
    fields = {*LIMITS, *POINTS, *PAIRS, 'gears', 'drive', 'automatic', 'id'}
    if missing := fields - data.keys():
        raise ValueError('faltam: ' + ', '.join(sorted(missing)))
    if extra := data.keys() - fields:
        raise ValueError('campos desconhecidos: ' + ', '.join(sorted(extra)))
    if not isinstance(data['id'], str) or not data['id'].strip():
        raise ValueError('informe a identidade persistente')
    if data['drive'] not in ('rear', 'front', 'all') or type(data['automatic']) is not bool:
        raise ValueError('use drive rear, front ou all e automatic booleano')
    for key, (lo, hi) in LIMITS.items():
        value = data[key]
        if type(value) not in (int, float) or not lo <= value <= hi:
            raise ValueError(f'{key}: use de {lo} a {hi}')
    if data['redline'] <= data['idle']:
        raise ValueError('o limite de giro deve superar a marcha lenta')
    gears = _numbers(data['gears'], len(data['gears']))
    if not 1 <= len(gears) <= 8 or gears[0] > 20 or gears[-1] < .1 or any(
            a <= b for a, b in zip(gears, gears[1:])):
        raise ValueError('use de 1 a 8 marchas com relações decrescentes de 20 a 0,1')
    cx, cz = center
    hx, hz = half
    for key in (*POINTS, *PAIRS):
        points = data[key] if key in PAIRS else [data[key]]
        if key in PAIRS and (not isinstance(points, list) or len(points) != 2):
            raise ValueError(f'{key}: informe dois pontos')
        for item in points:
            x, y, z = _numbers(item, 3)
            inside = abs(x-cx) <= hx and abs(z-cz) <= hz
            if max(abs(x), abs(y), abs(z)) > 50:
                raise ValueError(f'{key}: ponto distante da carroceria')
            if key == 'exit' and abs(x-cx) < hx+.25 and abs(z-cz) < hz+.25:
                raise ValueError('exit: deixe espaço para o jogador ao lado da carroceria')
            if key not in ('exit', 'chase', 'shoulder', 'headlights', 'cargo') and not (inside and 0 <= y <= top):
                raise ValueError(f'{key}: ponto fora da carroceria')
    wheels = []
    for kind in ('porta_motorista', 'porta_passageiro', 'tampa', 'volante', 'roda_direcao', 'roda'):
        rows = [p for p in parts if p.kind == kind]
        axle = kind in ('roda_direcao', 'roda')
        if len(rows) != (2 if axle else 1) or any(not p.angle for p in rows):
            raise ValueError(f'confira a quantidade de peças e o curso de {kind}')
        if axle:
            left, right = sorted(rows, key=lambda p: -p.pivot[2])
            if not (left.pivot[2] > cz > right.pivot[2]) or abs(left.pivot[0]-right.pivot[0]) > .01:
                raise ValueError(f'{kind}: alinhe as rodas em lados opostos do eixo')
            if kind == 'roda_direcao':
                steer = left.angle
                if not .01 < steer < math.pi/2 or abs(steer-right.angle) > .001:
                    raise ValueError('esterço dianteiro incompatível')
            wheels.extend((left.pivot, right.pivot))
    radius = sum(p[1] for p in wheels) / 4
    if not .05 <= radius <= 2 or wheels[0][0] - wheels[2][0] < .5 or any(
            abs(y-radius) > .01 or abs(x-cx) > hx or abs(z-cz) > hz for x, y, z in wheels):
        raise ValueError('confira altura de apoio, entre-eixos e volume das rodas')
    return dict(data, wheels=wheels, radius=radius, steer=steer)


def profile(truck, origin):
    """Pontos locais e origem global; o veículo legado não ganha física por inferência."""
    if truck is None or truck.driving is None:
        return {}
    return dict(truck.driving, origin=[a+b for a, b in zip(origin, truck.position)],
                center=truck.center, half=truck.half, base=truck.base, top=truck.top)


def load():
    """Definição validada do veículo do projeto; None quando o projeto não declara um."""
    file = project.VEHICLE
    if file is None:
        return None
    try:
        data = json.loads(file.read_text(encoding='utf-8'))
    except (OSError, ValueError) as error:
        raise Invalid(str(file), 'veiculo', str(error), 'Confira o JSON do veículo.') from error
    return parse(file, data)


def parse(file, data, source=None):
    field = 'veiculo'
    try:
        field = 'formato'
        if type(data['formato']) is not int or data['formato'] != 1:
            raise ValueError('use formato 1')
        field = 'modelo'
        if not isinstance(data['modelo'], str) or Path(data['modelo']).is_absolute():
            raise ValueError('informe o caminho relativo de um modelo GLB')
        model = (file.parent / data['modelo']).resolve()
        resource = model.relative_to(project.MODELS.resolve()).as_posix()
        if model.suffix.lower() != '.glb':
            raise ValueError('informe um modelo GLB')
        nodes = _nodes(source or model)
        field = 'posicao'
        position = _numbers(data['posicao'], 3)
        field = 'volume'
        volume = data['volume']
        center, half = _numbers(volume['centro'], 2), _numbers(volume['meias'], 2)
        base, top = _numbers([volume['base'], volume['topo']], 2)
        if min(half) <= 0 or top <= base:
            raise ValueError('volume vazio')
        field = 'vidro'
        glass = data['vidro']
        if not isinstance(glass, list) or not all(isinstance(name, str) for name in glass):
            raise ValueError('informe os nomes dos materiais de vidro')
        field = 'partes'
        rows = data['partes']
        if not isinstance(rows, list) or len(rows) > MAX_PARTS:
            raise ValueError(f'informe até {MAX_PARTS} peças')
        parts, seen = [], set()
        for i, row in enumerate(rows):
            field = f'partes[{i}]'
            parts.append(_part(row, nodes, seen))
        field = 'conducao'
        driving = _driving(data[field], parts, center, half, top) if field in data else None
    except (OSError, ValueError, KeyError, TypeError, IndexError, AttributeError, OverflowError) as error:
        raise Invalid(str(file), field, f'definição do veículo inválida: {error}',
                      'Corrija o arquivo apontado por "veiculo" em projeto.json ou o modelo dele.') from error
    return Vehicle(resource, position, center, half, base, top, frozenset(glass), tuple(parts), driving)


def body(truck):
    """(x, z, meia x, meia z, base, topo) da picape no referencial da casa."""
    if truck is None:
        import case_pickup
        return case_pickup.BODY
    (x, y, z), (cx, cz), (half_x, half_z) = truck.position, truck.center, truck.half
    return x + cx, z + cz, half_x, half_z, y + truck.base, y + truck.top


def table(truck, origin):
    """Peças articuladas nas coordenadas do pacote; `origin` é a casa onde o veículo está."""
    return [dict(no=part.node, tipo=part.kind, eixo=list(part.axis), angulo=part.angle,
                 pivo=[a + b + c for a, b, c in zip(origin, truck.position, part.pivot)])
            for part in truck.parts]


def glaze(vertices):
    """UV do vidro em metros, como nas vidraças da casa, na camada 0 do atlas."""
    import numpy as np
    nx, nz = vertices[:, 3], vertices[:, 5]
    length = np.hypot(nx, nz)
    flat = length < 1e-3
    length[flat] = 1
    tx, tz = np.where(flat, 1., nz / length), np.where(flat, 0., -nx / length)
    vertices[:, 6] = vertices[:, 0] * tx + vertices[:, 2] * tz
    vertices[:, 7] = -vertices[:, 1]
    vertices[:, 8] = 0
