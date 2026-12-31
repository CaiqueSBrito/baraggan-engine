"""Manifestos de ocorrência (formato 1), validação, criação, preparo e resolução."""
from copy import deepcopy
import json
import math
import os
from pathlib import Path
import re
from host import DAYLIGHT

import vehicle
import cast
import casts
import construction
import editing
import house
import occurrence_rules
import project
import species_schema
import studio
from structure import Invalid, bounds


ENGINE_DIR = Path(__file__).resolve().parents[1]
BUILD_DIR = ENGINE_DIR / 'build'
LIBRARY = BUILD_DIR / DAYLIGHT


def package_root():
    return project.BUILD / 'ocorrencias'


def main_package():
    return project.BUILD / 'casa.vig'


def main_index():
    return project.BUILD / 'casa.edit.json'


def main_studio():
    return project.BUILD / 'casa.studio'

ID_RE = re.compile(r'^[a-z0-9][a-z0-9-]{0,31}$')
TRACE_RE = re.compile(r'^[a-z0-9-]{1,32}$')
CLOCK_RE = re.compile(r'^(\d{2}):(\d{2})$')
RULE_RE = re.compile(r'[^/\s](?:[^/]*[^/\s])?/regra/[^/\s](?:[^/]*[^/\s])?')
PLAYER_RADIUS = .25

TOP_KEYS = (
    'formato', 'id', 'rotulo', 'titulo', 'contrato', 'relogio', 'local',
    'elenco', 'abertura', 'kit', 'deposito', 'disjuntor', 'vigilia', 'vestigios',
)
CONTRACT_KEYS = ('contratante', 'cliente', 'endereco', 'pedido', 'valor', 'desconto_dano')
PLAN_PLACE_KEYS = ('planta',)
DISTRICT_PLACE_KEYS = ('bairro', 'casa', 'revisao')
DISTRICT_PLACE_OPTIONAL = ('area', 'casas')
KIT_KEYS = ('socorro',)
DEPOSIT_KEYS = ('posicao', 'alcance', 'cartuchos', 'socorro', 'cameras', 'sensores', 'armadilhas', 'aviso')
TRACE_KEYS = ('id', 'titulo', 'nota', 'posicao', 'alcance')
CREATURE_KEYS = ('id', 'especie', 'posicao', 'direcao', 'ferimentos', 'memoria', 'traumas',
                 'adaptacoes', 'territorio', 'hospedeiro')
CREATURE_MEMORY_KEYS = ('sentido', 'posicao')
CREATURE_ADAPT_KEYS = ('agente', 'fator')
CREATURE_TERRITORY_KEYS = ('centro', 'raio')

# Corpo em pé na chegada: do degrau acima do piso ao alto da cabeça, medido a partir do olho.
ARRIVAL_EYE, ARRIVAL_STEP, ARRIVAL_HEAD = 1.48, .17, .12
# Quanto o piso da chegada pode ficar abaixo do relevo antes de contar como enterrado.
ARRIVAL_BURIED = .3
DEFAULT_CLOCK = 73800
DEFAULT_DISCOUNT = 10
DEFAULT_TRACE_REACH = 1.6
DEFAULT_KIT = {'socorro': 1}
DEFAULT_OPENING_NOTICE = 'Contrato ativo: inspecione o local e registre os vestígios.'
DEFAULT_DEPOSIT_NOTICE = 'O equipamento está no ponto de apoio.'
DEFAULT_DEPOSIT_STATS = {
    'alcance': 2.2,
    'cartuchos': 12,
    'socorro': 2,
    'cameras': 2,
    'sensores': 2,
    'armadilhas': 1,
}


def _manifest_path(identifier):
    return project.OCCURRENCES / f'{identifier}.json'


def _resolve_scene_path(value):
    candidate = Path(value)
    if not candidate.is_absolute():
        candidate = project.SCENES / candidate
    return candidate.resolve()


def _relative_to_scene(path):
    resolved = Path(path).resolve()
    try:
        return resolved.relative_to(project.SCENES.resolve()).as_posix()
    except ValueError:
        return str(resolved)


def _check_id(identifier, owner=None, field='id'):
    if not isinstance(identifier, str) or not ID_RE.fullmatch(identifier):
        raise Invalid(
            owner or str(identifier), field, 'identificador inválido',
            'Use de 1 a 32 caracteres: letras minúsculas, dígitos ou hífen, começando por letra ou dígito.',
        )
    return identifier


def _require_int(value, owner, field, *, minimum=None, maximum=None):
    if isinstance(value, bool) or not isinstance(value, int):
        raise Invalid(owner, field, 'inteiro inválido', 'Informe um número inteiro.')
    if minimum is not None and value < minimum:
        raise Invalid(owner, field, f'valor menor que {minimum}', f'Use um inteiro >= {minimum}.')
    if maximum is not None and value > maximum:
        raise Invalid(owner, field, f'valor maior que {maximum}', f'Use um inteiro <= {maximum}.')
    return value


def _require_number(value, owner, field, *, positive=False):
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise Invalid(owner, field, 'número inválido', 'Informe um número finito.')
    if positive and value <= 0:
        raise Invalid(owner, field, 'valor deve ser positivo', 'Informe um número maior que zero.')
    return float(value)


def _require_text(value, owner, field, *, nonempty=True):
    if not isinstance(value, str) or (nonempty and not value.strip()):
        raise Invalid(owner, field, 'texto inválido', 'Informe um texto não vazio.')
    return value


def _require_vec3(value, owner, field, *, normalize=False):
    if not isinstance(value, (list, tuple)) or len(value) != 3:
        raise Invalid(owner, field, 'vetor inválido', 'Informe [x, y, z] com três números finitos.')
    result = [_require_number(component, owner, field) for component in value]
    if normalize:
        length = math.sqrt(sum(c * c for c in result))
        if length <= 1e-6:
            raise Invalid(owner, field, 'direção nula', 'Informe um vetor de direção diferente de zero.')
        result = [c / length for c in result]
    return result


def _require_keys(obj, owner, field, required, *, optional=()):
    if not isinstance(obj, dict):
        raise Invalid(owner, field, 'objeto inválido', f'Informe um objeto JSON com: {", ".join(required)}.')
    missing = [key for key in required if key not in obj]
    if missing:
        raise Invalid(owner, f'{field}.{missing[0]}', 'campo obrigatório ausente', f'Inclua "{missing[0]}" em {field}.')
    allowed = set(required) | set(optional)
    extra = [key for key in obj if key not in allowed]
    if extra:
        raise Invalid(owner, f'{field}.{extra[0]}', 'campo desconhecido', f'Remova "{extra[0]}" de {field}.')
    return obj


def _shift_point(point, offset):
    return [float(a) + float(b) for a, b in zip(point, offset)]


def parse_vector(text, owner='works', field='vector'):
    """Converte 'x,y,z' em lista de três floats finitos."""
    parts = text.split(',') if isinstance(text, str) else []
    if len(parts) != 3:
        raise Invalid(owner, field, f'vetor inválido: {text!r}', 'Use o formato x,y,z com três números finitos.')
    values = []
    for part in parts:
        try:
            values.append(_require_number(float(part.strip()), owner, field))
        except ValueError as error:
            raise Invalid(owner, field, f'número inválido em {text!r}', 'Use o formato x,y,z com números finitos.') from error
    return values


def parse_clock(text, owner='works', field='relogio'):
    """Converte 'HH:MM' em segundos desde 00:00."""
    if not isinstance(text, str):
        raise Invalid(owner, field, 'horário inválido', 'Use o formato HH:MM entre 00:00 e 23:59.')
    match = CLOCK_RE.fullmatch(text.strip())
    if not match:
        raise Invalid(owner, field, f'horário inválido: {text!r}', 'Use o formato HH:MM (ex.: 20:30).')
    hour, minute = int(match.group(1)), int(match.group(2))
    if not (0 <= hour <= 23 and 0 <= minute <= 59):
        raise Invalid(owner, field, f'horário fora do dia: {text!r}', 'Use hora entre 00–23 e minuto entre 00–59.')
    return hour * 3600 + minute * 60


def parse_trace(text, owner='works', field='vestigio'):
    """Converte 'id|titulo|nota|x,y,z[|alcance]' no objeto de vestígio."""
    parts = text.split('|') if isinstance(text, str) else []
    if len(parts) not in (4, 5):
        raise Invalid(
            owner, field, f'formato inválido de vestígio: {text!r}',
            'Use id|titulo|nota|x,y,z ou id|titulo|nota|x,y,z|alcance.',
        )
    trace_id, title, note, pos_text = (p.strip() for p in parts[:4])
    if not TRACE_RE.fullmatch(trace_id):
        raise Invalid(owner, f'{field}.id', f'id de vestígio inválido: {trace_id!r}',
                      'Use de 1 a 32 caracteres: letras minúsculas, dígitos ou hífen.')
    _require_text(title, owner, f'{field}.titulo')
    _require_text(note, owner, f'{field}.nota')
    position = parse_vector(pos_text, owner, f'{field}.posicao')
    reach = DEFAULT_TRACE_REACH
    if len(parts) == 5:
        try:
            reach = _require_number(float(parts[4].strip()), owner, f'{field}.alcance', positive=True)
        except ValueError as error:
            raise Invalid(owner, f'{field}.alcance', f'alcance inválido: {parts[4]!r}',
                          'Informe um número positivo em metros.') from error
    return {'id': trace_id, 'titulo': title, 'nota': note, 'posicao': position, 'alcance': reach}


def shift_plan(plan, offset):
    """Desloca uma planta local para o espaço de mundo do bairro, incluindo zonas."""
    ox, oy, oz = (float(v) for v in offset)
    if not any((ox, oy, oz)):
        return plan
    import neighborhood
    neighborhood._world(plan, (ox, oy, oz), 0)
    plan.zones = [
        (name, x0 + ox, z0 + oz, x1 + ox, z1 + oz, floor + oy)
        for name, x0, z0, x1, z1, floor in plan.zones
    ]
    return plan


def _playable_building(doc, casa, owner):
    building = doc.buildings.get(casa)
    if building is None:
        raise Invalid(owner, 'casa', f'casa "{casa}" não encontrada no bairro', 'Escolha uma instância playable do bairro.')
    if building.entities[casa].components.get('classification') != 'playable':
        raise Invalid(owner, 'casa', f'casa "{casa}" não é playable',
                      'Escolha um prédio com classificação "playable" em district.json.')
    return building


def _building_bounds(doc, casa, *, world=True):
    plan = construction.plan(doc, casa, [])
    spans = []
    for entity in plan.building.entities.values():
        local_name = entity.id.partition('/')[2]
        if entity.kind in ('building', 'boundary', 'gate', 'post') or local_name.startswith('grounds/'):
            continue
        spans.extend(bounds(box) for box in entity.boxes)
    if not spans:
        spans = [bounds(box) for box in plan.boxes]
    limits = tuple((min(s[i][0] for s in spans), max(s[i][1] for s in spans)) for i in range(3))
    if world:
        offset = tuple(float(v) for v in doc.buildings[casa].entities[casa].components['position'])
        limits = tuple((lo + d, hi + d) for (lo, hi), d in zip(limits, offset))
    return limits


def primary(doc):
    """Casa primária do pacote do mundo: a primeira jogável com a planta do projeto, senão a primeira."""
    rows = [row for row in doc.data['buildings'] if row.get('classification') == 'playable']
    plan = project.PLAN.resolve()
    for row in rows:
        if (doc.path.parent / row['plan']).resolve() == plan:
            return row['id']
    return rows[0]['id'] if rows else None


def houses_of(place):
    """Casas de um local de bairro: a da ocorrência, se houver, e as outras que ela liga."""
    return [house for house in (place.get('casa'), *place.get('casas', ())) if house is not None]


def check_world(place, owner):
    """Num projeto com mundo, nenhuma ocorrência acontece fora dele: não há uma fase por caso."""
    world = project.world_path()
    if world is None:
        return
    if 'planta' in place or _resolve_scene_path(place['bairro']) != world:
        raise Invalid(owner, 'local.planta' if 'planta' in place else 'local.bairro',
                      'esta ocorrência está fora do mundo do projeto',
                      f'Use "local": {{"bairro": "{_relative_to_scene(world)}", "casa": ..., "revisao": ""}} '
                      'com posições de mundo.')


def _check_links(manifest, doc, owner):
    """Casas e área citadas precisam existir no lugar."""
    place = manifest['local']
    for house in houses_of(place):
        _playable_building(doc, house, owner)
    if area := place.get('area'):
        import neighborhood
        x0, z0, x1, z1 = neighborhood.ground(doc)
        if not (x0 <= area[0] and z0 <= area[1] and area[2] <= x1 and area[3] <= z1):
            raise Invalid(owner, 'local.area', 'a área de interesse sai do terreno',
                          f'Use um retângulo dentro de X [{x0:g}, {x1:g}] e Z [{z0:g}, {z1:g}].')


def _park_point(spot, local):
    a = math.radians(spot['graus'])
    x, y, z = local
    return _shift_point(spot['posicao'], (x*math.cos(a)-z*math.sin(a), y, x*math.sin(a)+z*math.cos(a)))


def _check_parking(opening, doc, owner, terrain_bounds, solids):
    """As quatro rodas precisam de apoio; teste de eixos separadores para a vaga girada."""
    spot = opening['estacionamento']
    field = 'abertura.estacionamento'
    truck = vehicle.load()
    a = math.radians(spot['graus'])
    c, s = math.cos(a), math.sin(a)
    cx, cz = truck.center
    x, y, z = _park_point(spot, (cx, 0, cz))
    hx, hz = truck.half
    rx, rz = abs(c)*hx + abs(s)*hz, abs(s)*hx + abs(c)*hz
    x0, z0, x1, z1 = terrain_bounds
    if not (x0 <= x-rx and x+rx <= x1 and z0 <= z-rz and z+rz <= z1):
        raise Invalid(owner, field, 'parte do veículo sairia do mapa', 'Mova a vaga para dentro do terreno.')
    world = doc.data.get('world')
    heights = [0.]
    if world and world['enabled']:
        import terrain_ops
        wheels = [_park_point(spot, p) for p in truck.driving['wheels']]
        samples = terrain_ops.sample_many(world, [(px, pz) for px, _, pz in wheels])
        heights = [surface.height for surface in samples.values() if surface is not None]
        if len(heights) != 4:
            raise Invalid(owner, field, 'roda sem apoio', 'Escolha uma vaga sobre o terreno.')
    if max(abs(h-y) for h in heights) > max(ARRIVAL_BURIED, truck.driving['suspension']):
        raise Invalid(owner, field, 'altura ou inclinação incompatível com as rodas', 'Ajuste Y ou escolha piso mais plano.')

    def overlap(px, pz, w, d):
        dx, dz = px-x, pz-z
        return (abs(dx) < rx+w and abs(dz) < rz+d and
                abs(c*dx+s*dz) < hx + abs(c)*w + abs(s)*d and
                abs(c*dz-s*dx) < hz + abs(s)*w + abs(c)*d)

    def blocked(box, ox=0., oz=0.):
        (px, py, pz), (w, h, d) = box['center'], box['size']
        return (box.get('solid') and py-h/2 < y+truck.top and py+h/2 > y+max(truck.base, ARRIVAL_STEP)
                and overlap(px+ox, pz+oz, w/2, d/2))

    occupied = any(blocked(box) for box in solids)
    for key, building in doc.buildings.items():
        fields = building.entities[key].components
        if occupied or fields['classification'] != 'playable':
            continue
        (left, right), _, (back, front) = _building_bounds(doc, key)
        if not (x-rx-1 <= right and x+rx+1 >= left and z-rz-1 <= front and z+rz+1 >= back):
            continue
        ox, _, oz = fields['position']
        occupied = any(blocked(box, ox, oz) for box in construction.plan(doc, key, []).boxes)
    if not opening['cabine']:
        px, _, pz = opening['olho']
        occupied |= overlap(px, pz, PLAYER_RADIUS, PLAYER_RADIUS)
    if occupied:
        raise Invalid(owner, field, 'vaga ocupada', 'Afaste o veículo de construções, objetos e do jogador a pé.')


def check_arrival(manifest, doc, owner):
    """Ponto de chegada seguro no mundo: no terreno, acima do chão e fora de paredes e da picape."""
    opening = manifest['abertura']
    cab = opening['cabine']
    field = 'abertura.degrau' if cab else 'abertura.olho'
    if cab:
        x, feet, z = opening['degrau']
    else:
        x, eye, z = opening['olho']
        feet = eye - ARRIVAL_EYE
        home = primary(doc)  # A picape do pacote único fica diante da casa primária.
        if home is not None and 'estacionamento' not in opening:
            _require_free_start(opening['olho'], doc.buildings[home].entities[home].components['position'], owner)
    import neighborhood
    x0, z0, x1, z1 = neighborhood.ground(doc)
    if not (x0 <= x <= x1 and z0 <= z <= z1):
        raise Invalid(owner, field, 'o ponto de chegada está fora do terreno', 'Escolha um ponto dentro do mundo.')
    world, ground = doc.data.get('world'), 0.  # Sem relevo, o chão do bairro fica no nível da rua.
    if world is not None and world['enabled']:
        import terrain_ops
        if (surface := terrain_ops.sample(world, x, z)) is not None:
            ground = surface.height
    if feet < ground - ARRIVAL_BURIED:
        raise Invalid(owner, field, 'o ponto de chegada está abaixo do chão',
                      f'O chão ali está em Y = {ground:.2f}; suba o ponto.')
    low, high = feet + ARRIVAL_STEP, feet + ARRIVAL_EYE + ARRIVAL_HEAD

    def blocks(box, dx=0., dz=0.):
        (cx, cy, cz), (w, h, d) = box['center'], box['size']
        return (abs(x - cx - dx) < w/2 + PLAYER_RADIUS and abs(z - cz - dz) < d/2 + PLAYER_RADIUS
                and cy - h/2 < high and cy + h/2 > low)

    solids = neighborhood.volumes(doc)
    if 'estacionamento' in opening:
        _check_parking(opening, doc, owner, (x0, z0, x1, z1), solids)
    solid = any(blocks(box) for box in solids if box.get('solid'))
    for house, building in doc.buildings.items():
        if solid:
            break
        fields = building.entities[house].components
        if fields['classification'] != 'playable':
            continue
        hx, _, hz = fields['position']
        left, _, back = (lo for lo, _ in _building_bounds(doc, house))
        right, _, front = (hi for _, hi in _building_bounds(doc, house))
        if not (left - 1 <= x <= right + 1 and back - 1 <= z <= front + 1):
            continue
        solid = any(blocks(box, hx, hz) for box in construction.plan(doc, house, []).boxes
                    if box.get('solid') and 'motion' not in box)
    if solid:
        raise Invalid(owner, field, 'o ponto de chegada fica dentro de um volume sólido',
                      'Escolha um ponto livre, ao lado de paredes, móveis e construções.')


def check_place(manifest, doc, owner):
    """Vínculos de um manifesto válido com o bairro `doc`, e a chegada segura quando ele é o mundo."""
    check_world(manifest['local'], owner)
    _check_links(manifest, doc, owner)
    _check_player_place(manifest, doc, owner)
    _check_rules_place(manifest, doc, owner)
    if project.world_path() is not None:
        check_arrival(manifest, doc, owner)


def _district(path, owner, field):
    path = _resolve_scene_path(path)
    if not path.is_file():
        raise Invalid(owner, field, f'bairro não encontrado: {path}', 'Confira o caminho do bairro.')
    return editing.Document(path, neighborhood=True)


def _site(doc, casa, owner):
    """Planta e deslocamento da casa no bairro; sem casa, nenhuma planta e a origem do mundo."""
    if casa is None:
        return None, (0.0, 0.0, 0.0)
    building = _playable_building(doc, casa, owner)
    spec = next(b for b in doc.data['buildings'] if b['id'] == casa)
    offset = tuple(float(v) for v in building.entities[casa].components['position'])
    return (doc.path.parent / spec['plan']).resolve(), offset


def points(manifest):
    """Pontos de mundo do manifesto: (caminho JSON, nome para o autor, posição)."""
    opening = manifest['abertura']
    yield '/abertura/olho', 'O ponto inicial', opening['olho']
    if opening['degrau'] is not None:
        yield '/abertura/degrau', 'O ponto ao descer da cabine', opening['degrau']
    if 'estacionamento' in opening:
        yield '/abertura/estacionamento/posicao', 'A vaga do veículo', opening['estacionamento']['posicao']
    if manifest['deposito'] is not None:
        yield '/deposito/posicao', 'O depósito', manifest['deposito']['posicao']
    if manifest['disjuntor'] is not None:
        yield '/disjuntor', 'O quadro de luz', manifest['disjuntor']
    for i, point in enumerate(manifest['vigilia']):
        yield f'/vigilia/{i}', f'O ponto de vigília {i+1}', point
    for i, trace in enumerate(manifest['vestigios']):
        yield f'/vestigios/{i}/posicao', f'O vestígio "{trace["titulo"]}"', trace['posicao']


def position_notices(manifest, doc=None):
    """Avisos de posição de um manifesto válido: [{level, target, text, fix}]. Nunca bloqueiam.

    `doc` é o documento do local (com rascunho, por exemplo); ausente, é lido do disco."""
    import neighborhood
    place = manifest['local']
    if doc is None:
        doc = (editing.Document(_resolve_scene_path(place['planta'])) if 'planta' in place
               else _district(place['bairro'], f'occurrence/{manifest["id"]}', 'local.bairro'))
    x0, z0, x1, z1 = neighborhood.ground(doc)
    casa = 'A' if 'planta' in place else place['casa']
    notices = []
    for target, label, point in points(manifest):
        if not (x0 <= point[0] <= x1 and z0 <= point[2] <= z1):
            text, fix = f'{label} está fora do terreno.', 'Arraste-o para dentro.'
        elif target == '/disjuntor' and casa in doc.buildings and not all(
                lo-1e-6 <= value <= hi+1e-6 for value, (lo, hi) in zip(point, _building_bounds(doc, casa))):
            text, fix = f'{label} está fora do prédio.', 'Arraste-o para dentro da casa.'
        elif (area := place.get('area')) and target.startswith(('/vestigios/', '/vigilia/')) \
                and not (area[0] <= point[0] <= area[2] and area[1] <= point[2] <= area[3]):
            text, fix = f'{label} está fora da área de interesse.', 'Aumente a área ou traga o ponto para dentro.'
        else:
            continue
        notices.append(dict(level='notice', target=target, text=text, fix=fix))
    return notices


def _require_free_start(eye, offset, owner):
    """Quem começa a pé não pode nascer dentro da picape, que fica estacionada diante da casa."""
    x, z, half_x, half_z, *_ = vehicle.body(vehicle.load())
    if abs(eye[0]-offset[0]-x) < half_x+PLAYER_RADIUS and abs(eye[2]-offset[2]-z) < half_z+PLAYER_RADIUS:
        raise Invalid(owner, 'abertura.olho', 'o jogador começaria preso dentro da picape',
                      f'Afaste o ponto inicial: a picape ocupa X [{x-half_x:.2f}, {x+half_x:.2f}] e '
                      f'Z [{z-half_z:.2f}, {z+half_z:.2f}] em relação à casa.')


def _check_relative_path(value, owner, field):
    _require_text(value, owner, field)
    candidate = Path(value)
    if not candidate.is_absolute() and '..' in candidate.parts:
        raise Invalid(owner, field, 'caminho fora da pasta da cena', 'Use um caminho relativo sem "..".')
    return value


def _check_creatures(value, owner):
    """Criaturas da ocorrência: chave opcional; a espécie e o modelo são resolvidos pelo jogo."""
    if not isinstance(value, list):
        raise Invalid(owner, 'criaturas', 'lista inválida', 'Use uma lista de criaturas.')
    creatures, seen = [], set()
    for index, raw in enumerate(value):
        field = f'criaturas[{index}]'
        item = _require_keys(raw, owner, field, CREATURE_KEYS)
        ident = _check_id(item['id'], owner, f'{field}.id')
        if ident in seen:
            raise Invalid(owner, f'{field}.id', 'id repetido', 'Cada criatura precisa de um id único.')
        seen.add(ident)
        species = item['especie']
        if not isinstance(species, str) or not species_schema.ID_RE.fullmatch(species):
            raise Invalid(owner, f'{field}.especie', 'identificador de espécie inválido',
                          'Use o id de uma ficha em criaturas/.')
        if not isinstance(item['ferimentos'], dict):
            raise Invalid(owner, f'{field}.ferimentos', 'objeto inválido', 'Use {"parte": 0.3}.')
        wounds = {}
        for part, share in item['ferimentos'].items():
            share = _require_number(share, owner, f'{field}.ferimentos.{part}')
            if not 0 <= share <= 1:
                raise Invalid(owner, f'{field}.ferimentos.{part}', 'fora de 0 a 1', 'Use uma fração de 0 a 1.')
            wounds[_check_id(part, owner, f'{field}.ferimentos')] = share
        memory = []
        for number, entry in enumerate(_items(item['memoria'], owner, f'{field}.memoria')):
            entry = _require_keys(entry, owner, f'{field}.memoria[{number}]', CREATURE_MEMORY_KEYS)
            memory.append({
                'sentido': _require_text(entry['sentido'], owner, f'{field}.memoria[{number}].sentido'),
                'posicao': _require_vec3(entry['posicao'], owner, f'{field}.memoria[{number}].posicao'),
            })
        traumas = [_check_id(trauma, owner, f'{field}.traumas')
                   for trauma in _items(item['traumas'], owner, f'{field}.traumas')]
        adaptations = []
        for number, entry in enumerate(_items(item['adaptacoes'], owner, f'{field}.adaptacoes')):
            entry = _require_keys(entry, owner, f'{field}.adaptacoes[{number}]', CREATURE_ADAPT_KEYS)
            adaptations.append({
                'agente': _check_id(entry['agente'], owner, f'{field}.adaptacoes[{number}].agente'),
                'fator': _require_number(entry['fator'], owner, f'{field}.adaptacoes[{number}].fator'),
            })
        territory = item['territorio']
        if territory is not None:
            territory = _require_keys(territory, owner, f'{field}.territorio', CREATURE_TERRITORY_KEYS)
            territory = {
                'centro': _require_vec3(territory['centro'], owner, f'{field}.territorio.centro'),
                'raio': _require_number(territory['raio'], owner, f'{field}.territorio.raio', positive=True),
            }
        host = item['hospedeiro']
        creatures.append({
            'id': ident,
            'especie': species,
            'posicao': _require_vec3(item['posicao'], owner, f'{field}.posicao'),
            'direcao': _require_number(item['direcao'], owner, f'{field}.direcao'),
            'ferimentos': wounds,
            'memoria': memory,
            'traumas': traumas,
            'adaptacoes': adaptations,
            'territorio': territory,
            'hospedeiro': None if host is None else _check_id(host, owner, f'{field}.hospedeiro'),
        })
    return creatures


def _check_player(value, owner):
    """`jogador` é o id de um personagem; só `resolve` e `prepare` conferem se a cena o tem."""
    if not isinstance(value, str) or not studio.PLAYER_ID.fullmatch(value):
        raise Invalid(owner, 'jogador', 'id de personagem inválido', 'Use o id de um personagem da cena')
    return value


def _check_player_place(manifest, doc, owner):
    """Recusa `jogador` que o bairro do lugar não tem em `studio.players`, dizendo o id."""
    usual = cast.usual()['id']
    player = manifest.get('jogador', usual)
    if player != usual and player not in studio.contents(doc.data).get('players', {}):
        raise Invalid(owner, 'jogador', f'personagem "{player}" não existe nesta cena',
                      f'Escolha um personagem da cena ou "{usual}"')


def _check_rules(value, owner):
    """`regras` cita regras da cena; só `_check_rules_place` confere se o lugar as tem."""
    if not isinstance(value, list):
        raise Invalid(owner, 'regras', 'lista inválida', 'Use uma lista de IDs, como ["A/regra/trancas"].')
    if not value:
        raise Invalid(owner, 'regras', 'lista vazia', 'Cite ao menos uma regra ou apague a chave "regras".')
    for index, rule in enumerate(value):
        if not isinstance(rule, str) or not RULE_RE.fullmatch(rule):
            raise Invalid(owner, f'regras[{index}]', f'id de regra inválido: {rule!r}',
                          'Use <casa>/regra/<chave>, como "A/regra/trancas".')
        if rule in value[:index]:
            raise Invalid(owner, f'regras[{index}]', f'regra repetida: "{rule}"', 'Cite cada regra uma vez.')
    return list(value)


def _check_rules_place(manifest, doc, owner):
    """Recusa regra citada que o lugar não tem ou que está sem blueprint, dizendo o id."""
    cited = manifest.get('regras')
    if not cited:
        return
    data = studio.contents(doc.data)
    rules = data.get('rules', {})
    for index, rule in enumerate(cited):
        if rule not in rules:
            raise Invalid(owner, f'regras[{index}]', f'a regra "{rule}" não existe nesta cena',
                          'Tire-a da ocorrência ou, se ela é nova no editor, publique a cena antes.')
        if rule not in data['bindings']:
            raise Invalid(owner, f'regras[{index}]', f'a regra "{rule}" está sem blueprint',
                          'Escolha o blueprint dela em Regras da cena e publique, ou tire-a da ocorrência.')


def _items(value, owner, field):
    if not isinstance(value, list):
        raise Invalid(owner, field, 'lista inválida', f'Use uma lista em {field}.')
    return value


def _check_area(value, owner):
    """Retângulo [x0, z0, x1, z1] de mundo."""
    if not isinstance(value, (list, tuple)) or len(value) != 4:
        raise Invalid(owner, 'local.area', 'área inválida', 'Informe [x0, z0, x1, z1] em coordenadas de mundo.')
    x0, z0, x1, z1 = (_require_number(item, owner, 'local.area') for item in value)
    if not (x0 < x1 and z0 < z1):
        raise Invalid(owner, 'local.area', 'área vazia ou invertida', 'Use x0 < x1 e z0 < z1.')
    return [x0, z0, x1, z1]


def _check_houses(value, casa, owner):
    """Outras casas ligadas à ocorrência, sem repetir nem citar a dela."""
    if not isinstance(value, list) or not value:
        raise Invalid(owner, 'local.casas', 'lista de casas inválida',
                      'Liste os ids das outras casas ou apague a chave "casas".')
    for index, house in enumerate(value):
        _require_text(house, owner, f'local.casas[{index}]')
        if house == casa or house in value[:index]:
            raise Invalid(owner, f'local.casas[{index}]', f'casa repetida: "{house}"', 'Cite cada casa uma vez.')
    return list(value)


def validate(data, *, expected_id=None):
    """Valida um manifesto no formato 1 e devolve uma cópia com frente normalizada."""
    if not isinstance(data, dict):
        raise Invalid('manifesto', 'raiz', 'manifesto inválido', 'Informe um objeto JSON.')
    raw_id = data.get('id')
    owner = f'occurrence/{raw_id}' if isinstance(raw_id, str) and ID_RE.fullmatch(raw_id) else 'manifesto'
    _require_keys(data, owner, 'manifesto', TOP_KEYS, optional=('criaturas', 'jogador', 'regras'))

    fmt = _require_int(data['formato'], owner, 'formato')
    if fmt != 1:
        raise Invalid(owner, 'formato', f'formato não suportado: {fmt}', 'Declare "formato": 1.')

    occ_id = _check_id(data['id'], owner, 'id')
    owner = f'occurrence/{occ_id}'
    if expected_id is not None and occ_id != expected_id:
        raise Invalid(owner, 'id', f'id "{occ_id}" diferente do esperado "{expected_id}"',
                      f'Ajuste "id" para "{expected_id}".')

    label = _require_text(data['rotulo'], owner, 'rotulo')
    title = _require_text(data['titulo'], owner, 'titulo')

    contract = _require_keys(data['contrato'], owner, 'contrato', CONTRACT_KEYS, optional=('moeda',))
    contractor = _require_text(contract['contratante'], owner, 'contrato.contratante')
    client = _require_text(contract['cliente'], owner, 'contrato.cliente')
    address = _require_text(contract['endereco'], owner, 'contrato.endereco')
    request = _require_text(contract['pedido'], owner, 'contrato.pedido')
    payment = _require_int(contract['valor'], owner, 'contrato.valor', minimum=1)
    discount = _require_int(contract['desconto_dano'], owner, 'contrato.desconto_dano', minimum=0, maximum=100)

    clock = _require_int(data['relogio'], owner, 'relogio', minimum=0, maximum=86399)

    raw_place = data['local']
    if not isinstance(raw_place, dict):
        raise Invalid(owner, 'local', 'objeto inválido',
                      'Use {"planta": "..."} ou {"bairro": "...", "casa": "..." ou null, "revisao": "..."}.')
    if set(raw_place) == set(PLAN_PLACE_KEYS):
        place = {'planta': _check_relative_path(raw_place['planta'], owner, 'local.planta')}
    elif set(DISTRICT_PLACE_KEYS) <= set(raw_place) <= {*DISTRICT_PLACE_KEYS, *DISTRICT_PLACE_OPTIONAL}:
        casa = raw_place['casa']
        place = {
            'bairro': _check_relative_path(raw_place['bairro'], owner, 'local.bairro'),
            'casa': None if casa is None else _require_text(casa, owner, 'local.casa'),
            'revisao': _require_text(raw_place['revisao'], owner, 'local.revisao', nonempty=False),
        }
        if 'area' in raw_place:
            place['area'] = _check_area(raw_place['area'], owner)
        if 'casas' in raw_place:
            place['casas'] = _check_houses(raw_place['casas'], place['casa'], owner)
    else:
        raise Invalid(owner, 'local', 'campos do local inválidos',
                      'Use exclusivamente {"planta"} ou {"bairro", "casa", "revisao"} com "area" e "casas" opcionais.')

    cast = data['elenco']
    rules = casts.load()
    if not isinstance(cast, str) or cast and cast not in rules:
        options = ', '.join(json.dumps(name, ensure_ascii=False) for name in ('', *rules))
        raise Invalid(owner, 'elenco', f'elenco inválido: {cast!r}', f'Use um destes, de elencos.json: {options}.')

    raw_open = _require_keys(data['abertura'], owner, 'abertura',
                             ('olho', 'frente', 'cabine', 'aviso'), optional=('degrau', 'estacionamento'))
    eye = _require_vec3(raw_open['olho'], owner, 'abertura.olho')
    forward = _require_vec3(raw_open['frente'], owner, 'abertura.frente', normalize=True)
    cab = raw_open['cabine']
    if type(cab) is not bool:
        raise Invalid(owner, 'abertura.cabine', 'booleano inválido', 'Use true ou false.')
    if cab and not (cast and rules[cast]['cabine']):
        raise Invalid(owner, 'abertura.cabine', 'o elenco desta ocorrência não começa na cabine',
                      'Use "cabine": false ou escolha um elenco com cabine.')
    raw_step = raw_open.get('degrau')
    parking = None
    if 'estacionamento' in raw_open:
        key = 'abertura.estacionamento'
        raw = _require_keys(raw_open['estacionamento'], owner, key, ('posicao', 'graus'))
        parking = dict(posicao=_require_vec3(raw['posicao'], owner, key+'.posicao'),
                       graus=_require_number(raw['graus'], owner, key+'.graus') % 360)
        truck = vehicle.load()
        if not truck or not truck.driving or 'bairro' not in place or project.world_path() is None:
            raise Invalid(owner, key, 'vaga sem mundo ou veículo dirigível', 'Configure mundo e veículo no projeto.')
        if cab:
            eye = _park_point(parking, truck.driving['eye'])
            raw_step = _park_point(parking, truck.driving['exit'])
    if cab:
        if raw_step is None:
            raise Invalid(owner, 'abertura.degrau', 'degrau obrigatório quando cabine é true',
                          'Informe [x, y, z] para abertura.degrau.')
        step = _require_vec3(raw_step, owner, 'abertura.degrau')
    else:
        step = None if raw_step is None else _require_vec3(raw_step, owner, 'abertura.degrau')
    opening_notice = _require_text(raw_open['aviso'], owner, 'abertura.aviso')

    raw_kit = _require_keys(data['kit'], owner, 'kit', KIT_KEYS)
    kit = {'socorro': _require_int(raw_kit['socorro'], owner, 'kit.socorro', minimum=0)}

    raw_deposit = data['deposito']
    if raw_deposit is None:
        deposit = None
    else:
        _require_keys(raw_deposit, owner, 'deposito', DEPOSIT_KEYS)
        deposit = {
            'posicao': _require_vec3(raw_deposit['posicao'], owner, 'deposito.posicao'),
            'alcance': _require_number(raw_deposit['alcance'], owner, 'deposito.alcance', positive=True),
            'cartuchos': _require_int(raw_deposit['cartuchos'], owner, 'deposito.cartuchos', minimum=0),
            'socorro': _require_int(raw_deposit['socorro'], owner, 'deposito.socorro', minimum=0),
            'cameras': _require_int(raw_deposit['cameras'], owner, 'deposito.cameras', minimum=0),
            'sensores': _require_int(raw_deposit['sensores'], owner, 'deposito.sensores', minimum=0),
            'armadilhas': _require_int(raw_deposit['armadilhas'], owner, 'deposito.armadilhas', minimum=0),
            'aviso': _require_text(raw_deposit['aviso'], owner, 'deposito.aviso'),
        }

    breaker = None if data['disjuntor'] is None else _require_vec3(data['disjuntor'], owner, 'disjuntor')
    if breaker is not None and 'bairro' in place and place['casa'] is None:
        raise Invalid(owner, 'disjuntor', 'quadro de luz sem casa',
                      'Use "disjuntor": null numa ocorrência de área ou escolha a casa em local.casa.')

    if not isinstance(data['vigilia'], list):
        raise Invalid(owner, 'vigilia', 'lista inválida', 'Informe uma lista de posições [x, y, z].')
    watch = [_require_vec3(point, owner, f'vigilia[{i}]') for i, point in enumerate(data['vigilia'])]

    if not isinstance(data['vestigios'], list):
        raise Invalid(owner, 'vestigios', 'lista inválida', 'Informe uma lista de vestígios.')
    traces = []
    seen_traces = set()
    for i, item in enumerate(data['vestigios']):
        field = f'vestigios[{i}]'
        _require_keys(item, owner, field, TRACE_KEYS, optional=('grupo', 'lavagem'))
        trace_id = _require_text(item['id'], owner, f'{field}.id')
        if not TRACE_RE.fullmatch(trace_id):
            raise Invalid(owner, f'{field}.id', f'id de vestígio inválido: {trace_id!r}',
                          'Use de 1 a 32 caracteres: letras minúsculas, dígitos ou hífen.')
        if trace_id in seen_traces:
            raise Invalid(owner, f'{field}.id', f'id de vestígio repetido: "{trace_id}"',
                          'Use um id único para cada vestígio.')
        seen_traces.add(trace_id)
        trace = {
            'id': trace_id,
            'titulo': _require_text(item['titulo'], owner, f'{field}.titulo'),
            'nota': _require_text(item['nota'], owner, f'{field}.nota'),
            'posicao': _require_vec3(item['posicao'], owner, f'{field}.posicao'),
            'alcance': _require_number(item['alcance'], owner, f'{field}.alcance', positive=True),
        }
        if 'grupo' in item:
            group = _require_text(item['grupo'], owner, f'{field}.grupo')
            if not TRACE_RE.fullmatch(group):
                raise Invalid(owner, f'{field}.grupo', f'grupo de vestígio inválido: {group!r}',
                              'Use de 1 a 32 caracteres: letras minúsculas, dígitos ou hífen.')
            trace['grupo'] = group
        if 'lavagem' in item:
            if 'grupo' not in item:
                raise Invalid(owner, f'{field}.lavagem', 'lavagem exige grupo',
                              'Informe um grupo para o vestígio lavável.')
            wash = item['lavagem']
            if isinstance(wash, bool) or not isinstance(wash, (int, float)) or not 0 < wash <= 1.e12 / 60.:
                raise Invalid(owner, f'{field}.lavagem', 'dose de lavagem inválida',
                              'Use um número maior que zero e menor ou igual a 1e12 / 60.')
            trace['lavagem'] = float(wash)
        traces.append(trace)

    groups_with_dry_source = {trace['grupo'] for trace in traces
                              if 'grupo' in trace and 'lavagem' not in trace}
    for i, trace in enumerate(traces):
        if 'lavagem' in trace and trace['grupo'] not in groups_with_dry_source:
            raise Invalid(owner, f'vestigios[{i}].lavagem',
                          'o grupo precisa de pelo menos uma alternativa não lavável',
                          'Adicione uma fonte do mesmo grupo sem lavagem.')

    if cast == '' and not traces:
        raise Invalid(owner, 'vestigios', 'ocorrência sem elenco exige ao menos um vestígio',
                      'Informe ao menos um item em "vestigios".')

    return {
        'formato': 1,
        'id': occ_id,
        'rotulo': label,
        'titulo': title,
        'contrato': {
            'contratante': contractor,
            'cliente': client,
            'endereco': address,
            'pedido': request,
            'valor': payment,
            'desconto_dano': discount,
            **({'moeda': _require_text(contract['moeda'], owner, 'contrato.moeda')} if 'moeda' in contract else {}),
        },
        'relogio': clock,
        'local': place,
        'elenco': cast,
        'abertura': {
            'olho': eye,
            'frente': forward,
            'cabine': cab,
            'degrau': step,
            'aviso': opening_notice,
            **({'estacionamento': parking} if parking else {}),
        },
        'kit': kit,
        'deposito': deposit,
        'disjuntor': breaker,
        'vigilia': watch,
        'vestigios': traces,
        **({'criaturas': _check_creatures(data['criaturas'], owner)} if 'criaturas' in data else {}),
        **({'jogador': _check_player(data['jogador'], owner)} if 'jogador' in data else {}),
        **({'regras': _check_rules(data['regras'], owner)} if 'regras' in data else {}),
    }


def _save_manifest(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    text = json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False) + '\n'
    editing._replace(path, text)


def load_file(path, *, expected_id=None):
    target = Path(path)
    if not target.is_file():
        raise Invalid(str(target), 'arquivo', 'manifesto não encontrado', 'Confira o caminho da ocorrência.')
    try:
        raw = house.read_json(target)
    except OSError as error:
        raise Invalid(str(target), 'arquivo', str(error), 'Confira as permissões e o arquivo JSON.') from error
    return validate(raw, expected_id=expected_id)


def load(identifier):
    occ_id = _check_id(identifier)
    path = _manifest_path(occ_id)
    if not path.is_file():
        raise Invalid(f'occurrence/{occ_id}', 'arquivo', 'ocorrência não encontrada',
                      'Consulte ./engine/run works occurrence list.')
    return load_file(path, expected_id=occ_id)


def resolve(identifier, manifest=None, *, doc=None):
    """Resolve caminhos e referencial de uma ocorrência gravada ou do rascunho em `manifest`.

    `is_legacy` diz só que o local é a planta principal; `casa` None num bairro é a área inteira.
    No mundo (`world`), o pacote é o principal do projeto, o mesmo para todas. `doc` evita remontá-lo."""
    manifest = load(identifier) if manifest is None else validate(manifest, expected_id=_check_id(identifier))
    occ_id = manifest['id']
    manifest_path = _manifest_path(occ_id).resolve()
    place = manifest['local']
    check_world(place, f'occurrence/{occ_id}')
    world = project.world_path() is not None
    if 'planta' in place:
        plan_path = _resolve_scene_path(place['planta'])
        return {
            'id': occ_id,
            'manifest': manifest,
            'manifest_path': manifest_path,
            'is_legacy': True,
            'world': False,
            'district_path': None,
            'casa': None,
            'plan_path': plan_path,
            'package_dir': project.BUILD,
            'package': main_package(),
            'index': main_index(),
            'studio': main_studio(),
            'structure': project.BUILD / 'casa.estrutura',
            'offset': (0.0, 0.0, 0.0),
        }

    if doc is None:
        doc = _district(place['bairro'], f'occurrence/{occ_id}', 'local.bairro')
    _check_links(manifest, doc, f'occurrence/{occ_id}')
    _check_player_place(manifest, doc, f'occurrence/{occ_id}')
    casa = place['casa']
    plan_path, offset = _site(doc, casa, f'occurrence/{occ_id}')
    package_dir = project.BUILD if world else (package_root() / occ_id).resolve()
    return {
        'id': occ_id,
        'manifest': manifest,
        'manifest_path': manifest_path,
        'is_legacy': False,
        'world': world,
        'district_path': doc.path,
        'casa': casa,
        'plan_path': plan_path,
        'package_dir': package_dir,
        'package': package_dir / 'casa.vig',
        'index': package_dir / 'casa.edit.json',
        'studio': package_dir / 'casa.studio',
        'structure': package_dir / 'casa.estrutura',
        'offset': offset,
    }


def list_occurrences():
    items = []
    if not project.OCCURRENCES.is_dir():
        return items
    doc = current = None
    if project.world_path() is not None:
        import pack
        doc, current = editing.Document(project.WORLD, neighborhood=True), pack.world_current()
    for path in sorted(project.OCCURRENCES.glob('*.json')):
        occ_id = path.stem
        resolved = resolve(occ_id, doc=doc)
        manifest = resolved['manifest']
        place = manifest['local']
        prepared = _prepared(resolved, current)
        items.append({
            'id': manifest['id'],
            'rotulo': manifest['rotulo'],
            'titulo': manifest['titulo'],
            'elenco': manifest['elenco'],
            'casa': place.get('casa'),
            'planta': place.get('planta'),
            'bairro': place.get('bairro'),
            'casas': place.get('casas', []),
            'area': place.get('area'),
            'revisao': place.get('revisao'),
            'vestigios': len(manifest['vestigios']),
            'preparada': prepared,
            'pacote': str(resolved['package']),
        })
    return items


def show(identifier):
    resolved = resolve(identifier)
    result = deepcopy(resolved['manifest'])
    result['arquivos'] = {
        'manifesto': str(resolved['manifest_path']),
        'pacote': str(resolved['package']),
        'indice': str(resolved['index']),
        'studio': str(resolved['studio']),
        'estrutura': str(resolved['structure']),
        'preparada': _prepared(resolved),
    }
    return result


def _prepared(resolved, current=None):
    """Os artefatos existem e, no mundo, correspondem a ele como está no disco."""
    if not all(resolved[key].is_file() for key in ('package', 'index', 'studio', 'structure')):
        return False
    if not resolved['world']:
        return True
    if current is None:
        import pack
        current = pack.world_current()
    return current


def _base_defaults():
    """Só herda coordenadas locais da planta principal."""
    identifier = project.initial_occurrence()
    if identifier is None or not _manifest_path(_check_id(identifier)).is_file():
        return None
    base = load(identifier)
    place, offset = base['local'], (0., 0., 0.)
    if 'planta' in place:
        plan_path = _resolve_scene_path(place['planta'])
    elif place['casa'] is not None:
        doc = _district(place['bairro'], f'occurrence/{identifier}', 'local.bairro')
        plan_path, offset = _site(doc, place['casa'], f'occurrence/{identifier}')
    else:
        return None
    if plan_path != project.PLAN.resolve():
        return None

    def local(point):
        return [value - shift for value, shift in zip(point, offset)]

    opening = base['abertura']
    x, _, z = local(opening['degrau'] if opening['cabine'] else opening['olho'])
    return {
        'olho': [x, local(opening['olho'])[1], z],
        'frente': list(opening['frente']),
        'disjuntor': None if base['disjuntor'] is None else local(base['disjuntor']),
        'vigilia': [local(p) for p in base['vigilia']],
    }


def create(
    identifier,
    *,
    casa=None,
    titulo,
    contratante,
    cliente,
    endereco,
    pedido,
    valor,
    desconto=DEFAULT_DISCOUNT,
    moeda=None,
    relogio=DEFAULT_CLOCK,
    olho=None,
    frente=None,
    deposito=None,
    sem_deposito=False,
    disjuntor=None,
    sem_disjuntor=False,
    vigilia=None,
    vestigios=(),
    aviso=None,
    rotulo=None,
    regras=(),
    district=None,
    casas=(),
    area=None,
):
    occ_id = _check_id(identifier)
    owner = f'occurrence/{occ_id}'
    path = _manifest_path(occ_id)
    if path.exists():
        raise Invalid(owner, 'id', f'ocorrência "{occ_id}" já existe', 'Escolha outro ID ou use show/prepare.')
    if deposito is not None and sem_deposito:
        raise Invalid(owner, 'deposito', 'opções conflitantes', 'Use apenas --deposito ou --sem-deposito.')
    if disjuntor is not None and sem_disjuntor:
        raise Invalid(owner, 'disjuntor', 'opções conflitantes', 'Use apenas --disjuntor ou --sem-disjuntor.')

    if district is None and project.district_path() is None:
        # Projeto de uma casa só: a ocorrência usa a planta principal, como a criada no editor.
        if casa not in (None, 'A'):
            raise Invalid(owner, 'casa', f'este projeto não tem bairro; casa "{casa}" não existe',
                          'Omita --casa ou informe --district.')
        if casas or area is not None:
            raise Invalid(owner, 'local', 'este projeto não tem bairro: não há outras casas nem área',
                          'Omita --casa-extra e --area.')
        plan_path, offset = project.PLAN.resolve(), (0.0, 0.0, 0.0)
        doc = editing.Document(plan_path)
        local = {'planta': _relative_to_scene(plan_path)}
    else:
        doc = _district(project.DISTRICT if district is None else district, owner, 'district')
        plan_path, offset = _site(doc, casa, owner)
        local = {'bairro': _relative_to_scene(doc.path), 'casa': casa, 'revisao': ''}
        if casas:
            local['casas'] = list(casas)
        if area is not None:
            local['area'] = list(area)
        check_world(local, owner)
    world = project.world_path() is not None
    defaults = _base_defaults() if plan_path == project.PLAN.resolve() else None

    if olho is not None:
        eye = _require_vec3(olho, owner, 'abertura.olho')
    elif defaults:
        eye = _shift_point(defaults['olho'], offset)
    else:
        raise Invalid(owner, 'abertura.olho', 'posição inicial obrigatória neste lugar',
                      'Informe --olho x,y,z.')
    if plan_path is not None and not world:
        _require_free_start(eye, offset, owner)

    if frente is not None:
        forward = _require_vec3(frente, owner, 'abertura.frente', normalize=True)
    elif defaults:
        forward = list(defaults['frente'])
    else:
        raise Invalid(owner, 'abertura.frente', 'direção inicial obrigatória neste lugar',
                      'Informe --frente x,y,z.')

    if sem_disjuntor:
        breaker = None
    elif disjuntor is not None:
        breaker = _require_vec3(disjuntor, owner, 'disjuntor')
    elif defaults and defaults['disjuntor'] is not None:
        breaker = _shift_point(defaults['disjuntor'], offset)
    else:
        breaker = None

    if vigilia is not None:
        watch = [_require_vec3(p, owner, f'vigilia[{i}]') for i, p in enumerate(vigilia)]
    elif defaults:
        watch = [_shift_point(p, offset) for p in defaults['vigilia']]
    else:
        watch = []

    if not vestigios:
        raise Invalid(owner, 'vestigios', 'ao menos um vestígio é obrigatório',
                      'Informe --vestigio "id|titulo|nota|x,y,z[|alcance]".')
    parsed_traces = [parse_trace(item, owner, f'vestigios[{i}]') if isinstance(item, str) else item
                     for i, item in enumerate(vestigios)]

    deposit_obj = None
    if deposito is not None and not sem_deposito:
        pos = _require_vec3(deposito, owner, 'deposito.posicao')
        deposit_obj = {'posicao': pos, **DEFAULT_DEPOSIT_STATS, 'aviso': DEFAULT_DEPOSIT_NOTICE}

    manifest = {
        'formato': 1,
        'id': occ_id,
        'rotulo': rotulo if rotulo is not None else f'OCORRÊNCIA {occ_id.upper()}',
        'titulo': titulo,
        'contrato': {
            'contratante': contratante,
            'cliente': cliente,
            'endereco': endereco,
            'pedido': pedido,
            'valor': valor,
            'desconto_dano': desconto,
            **({} if moeda is None else {'moeda': moeda}),
        },
        'relogio': relogio,
        'local': local,
        'elenco': '',
        'abertura': {
            'olho': eye,
            'frente': forward,
            'cabine': False,
            'degrau': None,
            'aviso': aviso if aviso is not None else DEFAULT_OPENING_NOTICE,
        },
        'kit': dict(DEFAULT_KIT),
        'deposito': deposit_obj,
        'disjuntor': breaker,
        'vigilia': watch,
        'vestigios': parsed_traces,
        **({'regras': list(regras)} if regras else {}),
    }
    validated = validate(manifest, expected_id=occ_id)
    if world:
        check_place(validated, doc, owner)
    else:
        _check_rules_place(validated, doc, owner)
    if path.exists():
        raise Invalid(owner, 'id', f'ocorrência "{occ_id}" já existe', 'Escolha outro ID.')
    data, rules, created = occurrence_rules.complete(validated, doc)
    if created:
        occurrence_rules.publish(doc, data)
    if rules:
        validated = validate(dict(validated, regras=rules), expected_id=occ_id)
    _save_manifest(path, validated)
    return validated


def _prepare_world(manifest, district):
    """Prepara o pacote único do mundo e grava a revisão efetiva do caso; nada é montado por ocorrência."""
    occ_id = manifest['id']
    owner = f'occurrence/{occ_id}'
    check_world(manifest['local'], owner)
    if district is not None and _resolve_scene_path(district) != project.world_path():
        raise Invalid(owner, 'district', 'este projeto tem um mundo único', 'Omita --district.')
    doc = editing.Document(project.WORLD, neighborhood=True)
    check_place(manifest, doc, owner)
    waiting = occurrence_rules.notice(manifest, doc)
    if waiting:
        raise Invalid(owner, 'regras', 'faltam regras desta ocorrência', waiting)

    import campaign
    import pack
    pack.ensure()
    revision = campaign.revision(doc, manifest)
    manifest_path = _manifest_path(occ_id)
    if manifest['local']['revisao'] != revision:
        manifest['local']['revisao'] = revision
        _save_manifest(manifest_path, validate(manifest, expected_id=occ_id))
    package = main_package()
    return {
        'id': occ_id,
        'casa': manifest['local']['casa'],
        'revisao': revision,
        'pacote': str(package),
        'indice': str(package.with_suffix('.edit.json')),
        'studio': str(package.with_suffix('.studio')),
        'estrutura': str(package.with_suffix('.estrutura')),
        'relatorio': str(project.BUILD / 'dev' / 'bake-report.json'),
        'campanha': str(campaign.path()),
        'manifesto': str(manifest_path.resolve()),
    }


def prepare(identifier, *, district=None):
    """Prepara o bairro da ocorrência em <projeto>/.umbra/ocorrencias/<id>/ e grava revisao.

    A casa da ocorrência, se houver, é a primária do pacote. Num projeto com mundo, prepara o pacote único."""
    occ_id = _check_id(identifier)
    owner = f'occurrence/{occ_id}'
    manifest_path = _manifest_path(occ_id)
    manifest = load(occ_id)
    place = manifest['local']
    if project.world_path() is not None:
        return _prepare_world(manifest, district)
    if 'planta' in place:
        raise Invalid(owner, 'local', 'esta ocorrência usa a planta principal',
                      'Use ./engine/run project build para preparar o pacote principal.')
    if not LIBRARY.is_file():
        raise Invalid(owner, 'libdaylight', f'biblioteca ausente: {LIBRARY}',
                      'Prepare a engine com ./engine/run build antes de preparar ocorrências.')

    doc = _district(district if district is not None else place['bairro'], owner, 'local.bairro')
    _check_player_place(manifest, doc, owner)
    _check_rules_place(manifest, doc, owner)
    waiting = occurrence_rules.notice(manifest, doc)
    if waiting:
        raise Invalid(owner, 'regras', 'faltam regras desta ocorrência', waiting)
    casa = place['casa']
    _site(doc, casa, owner)
    token = studio.package_revision(doc)
    package = (package_root() / occ_id).resolve() / 'casa.vig'

    import neighborhood
    neighborhood.build(doc.path, [], package, LIBRARY, primary=casa)

    token_after = studio.package_revision(editing.Document(doc.path, neighborhood=True))
    if token_after != token:
        raise Invalid(owner, 'local.revisao', 'o bairro mudou durante a preparação',
                      f'Execute novamente ./engine/run works occurrence prepare {occ_id}.')

    place['revisao'] = token_after
    validated = validate(manifest, expected_id=occ_id)
    _save_manifest(manifest_path, validated)
    return {
        'id': occ_id,
        'casa': casa,
        'revisao': token_after,
        'pacote': str(package),
        'indice': str(package.with_suffix('.edit.json')),
        'studio': str(package.with_suffix('.studio')),
        'estrutura': str(package.with_suffix('.estrutura')),
        'relatorio': str(package.with_suffix('.report.json')),
        'manifesto': str(manifest_path.resolve()),
    }
