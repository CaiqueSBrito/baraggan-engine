"""Composição de casas jogáveis, construções de cenário e ruas. Coordenadas Y para cima."""
from copy import deepcopy
from hashlib import sha256
from itertools import count
import json
import math
import os
from pathlib import Path
import pickle
from string import ascii_uppercase

import grounds
import house
import pcg_points
import polygons
import project
import scenery
import streets
from architecture import _WALL_DEPTH
from structure import Building, Invalid, bounds, intersects, key, number, vector


FORMAT = 1


# Sem cor, frente ou luz na porta, a construção escolhe pela rua mais próxima e pelo ID.
_SCENERY = 'kind', 'color', 'turn', 'lamp', 'angle', 'canopy'


def _color(value, owner):
    if value not in scenery.COLORS:
        raise Invalid(owner, 'color', f'valor desconhecido: {value}', 'Use ' + ', '.join(scenery.COLORS))
    return value


_HOUSES = {}  # Casas montadas há pouco, por conteúdo: uma edição do bairro costuma mudar uma só.


def _house(identifier, spec, path, position, overrides):
    try:
        raw = path.read_bytes()
    except OSError:
        raw = None  # `house.load` explica a falta.
    known = identifier, str(path), raw and sha256(raw).digest(), repr(spec)
    if packed := _HOUSES.get(known):
        return pickle.loads(packed)  # Cópia: quem recebe pode alterar.
    data = None
    if spec.keys() & {'construction', 'color'}:
        import construction
        data = house.read_json(path)
        if 'construction' in spec:
            construction.replace(data, spec['construction'])
        if 'color' in spec:
            data['facade'] = _color(spec['color'], identifier)
    building = house.load(path, identifier, position, data=data, overrides=overrides).building
    building.entities[identifier].components['resource'] = spec['plan']
    if 'color' in spec:
        building.entities[identifier].components['color'] = spec['color']
    if path.read_bytes() == raw:
        if len(_HOUSES) >= 32:
            _HOUSES.pop(next(iter(list(_HOUSES))), None)
        _HOUSES[known] = pickle.dumps(building, pickle.HIGHEST_PROTOCOL)
    return building


def _instance(identifier, spec, directory):
    position = vector(spec.get('position'), identifier, 'position')
    classification = spec.get('classification')
    if classification == 'street':
        allowed = {'id', 'position', 'classification', 'size', *streets.FIELDS}
    else:
        allowed = {'id', 'position', 'classification', 'plan', 'size'}
    if classification == 'playable':
        allowed.update(('color', 'overrides', 'construction'))
    elif classification == 'scenery':
        allowed.update(_SCENERY)
    unknown = spec.keys() - allowed
    if unknown:
        raise Invalid(identifier, min(unknown), 'campo de construção desconhecido',
                      'Declare plan para playable, size para scenery, size ou path para street; a classificação determina o dano')
    if classification == 'playable':
        plan = spec.get('plan')
        if not isinstance(plan, str) or not plan or Path(plan).is_absolute() or 'size' in spec:
            raise Invalid(identifier, 'plan', 'estrutura jogável exige planta, não volume estático',
                          'Substitua size por plan com caminho relativo ao bairro')
        overrides = spec.get('overrides', {})
        if not isinstance(overrides, dict):
            raise Invalid(identifier, 'overrides', 'mapa inválido', 'Use caminhos locais de modelos')
        return _house(identifier, spec, directory / plan, position, overrides)
    if classification not in ('scenery', 'street'):
        raise Invalid(identifier, 'classification', 'classificação ausente ou desconhecida',
                      'Use playable, scenery ou street')
    if classification == 'street':
        if ('size' in spec) == ('path' in spec):
            raise Invalid(identifier, 'path', 'rua exige size ou path, um dos dois',
                          'Use size na rua antiga ou path no traçado')
        if 'width' in spec and 'path' not in spec:
            raise Invalid(identifier, 'width', 'largura só com traçado', 'Na rua antiga, a largura é o lado menor de size')
        streets.validate(identifier, spec)
        building = Building(identifier, classification, position)
        shell = building.entities[identifier]
        shell.components.update((name, spec[name]) for name in ('size', *streets.FIELDS) if name in spec)
        return building
    size = vector(spec.get('size'), identifier, 'size')
    if min(size[0], size[2]) <= 0 or 'plan' in spec:
        raise Invalid(identifier, 'size', 'medidas inválidas', 'Use dimensões positivas sem planta interna')
    building = Building(identifier, classification, position)
    shell = building.entities[identifier]
    shell.components['size'] = size
    if size[1] <= 0:
        raise Invalid(identifier, 'size', 'altura inválida', 'Use uma altura maior que zero')
    for name, known in (('kind', scenery.KINDS), ('color', scenery.COLORS), ('turn', range(4)), ('lamp', (False, True))):
        if name in spec and spec[name] not in known:
            raise Invalid(identifier, name, f'valor desconhecido: {spec[name]}', 'Use ' + ', '.join(map(str, known)))
    if 'angle' in spec:
        _angle(spec['angle'], identifier)
    if 'canopy' in spec:
        _canopy(spec['canopy'], identifier)
    kind = spec.get('kind', 'casa')
    side, height = scenery.LEAST[kind]
    if min(size[0], size[2]) < side or size[1] < height:
        raise Invalid(identifier, 'size', f'{scenery.KINDS[kind].lower()} com menos espaço do que precisa',
                      f'Use pelo menos {side} × {side} m' + f' e {height} m de altura'.replace('.', ',') * bool(height))
    shell.components.update((name, spec[name]) for name in _SCENERY if name in spec)
    shell.boxes.append(dict(center=[0, size[1]/2, 0], size=size, material=spec.get('color', 'limewash'), solid=True))
    shell.components['collider'] = 'fixed'
    building.validate()
    return building


def _angle(value, owner):
    if type(value) not in (float, int) or not math.isfinite(value) or not -45 <= value <= 45:
        raise Invalid(owner, 'angle', 'ângulo fora de -45 a 45 graus', 'Informe um número de graus entre -45 e 45')


def _canopy(value, owner):
    low, high = scenery.CANOPY
    if not low <= number(value, owner, 'canopy') <= high:
        raise Invalid(owner, 'canopy', 'valor fora do intervalo', f'Use de {low} a {high}'.replace('.', ','))


def _volumes(building):
    """Volume de cada parte da construção no mundo, com a planta no chão e se ela tem ângulo."""
    root = building.entities[building.id]
    offset = root.components['position']
    for entity in building.entities.values():
        if entity.kind == 'room':
            x0, z0, x1, z1 = entity.components['rect']
            margin = _WALL_DEPTH / 2
            y = 3 * entity.components['floor']
            local, angle = ((x0-margin, x1+margin), (y, y+3), (z0-margin, z1+margin)), 0
        elif entity.kind in ('building', 'boundary', 'gate', 'post') and entity.boxes:
            local, angle = bounds(entity.boxes[0]), entity.components.get('angle', 0)
        else:
            continue
        (x0, x1), height, (z0, z1) = local
        corners = [(x0, z0), (x1, z0), (x1, z1), (x0, z1)]
        if angle:
            corners = polygons.turned(corners, 0, 0, angle/90)
            xs, zs = zip(*corners)
            # A caixa que envolve a planta girada entra no teste de cruzamento; a planta decide quando ele existe.
            local = ((min(xs), max(xs)), height, (min(zs), max(zs)))
        plant = [(x+offset[0], z+offset[2]) for x, z in corners]
        yield entity.id, tuple((a+delta, b+delta) for (a, b), delta in zip(local, offset)), plant, bool(angle)


def load(path, *, data=None):
    path = Path(path)
    if data is None:
        data = house.read_json(path)
    if not isinstance(data, dict) or type(data.get('format')) is not int or data['format'] != FORMAT:
        raise Invalid(str(path), 'format', 'formato de bairro inválido', f'Use format: {FORMAT}')
    if not isinstance(data.get('buildings'), list):
        raise Invalid(str(path), 'buildings', 'lista de construções inválida', 'Informe uma lista de construções')
    if 'world' in data:
        # Um bairro sem casas é válido; a fonte de terreno, se houver, é conferida mesmo desligada.
        import terrain
        terrain.validate(data['world'])
    buildings = {}
    occupied = []
    for spec in data['buildings']:
        if not isinstance(spec, dict):
            raise Invalid(str(path), 'buildings', 'instância inválida', 'Informe um objeto por construção')
        identifier = key(spec.get('id'), 'buildings')
        if identifier in buildings:
            raise Invalid(identifier, 'id', 'construção duplicada', 'Atribua um identificador único')
        building = _instance(identifier, spec, path.parent)
        volumes = list(_volumes(building))
        for name, volume, plant, turned in volumes:
            for other, taken, other_plant, other_turned in occupied:
                # Sem ângulo a caixa decide; com ângulo, as plantas também precisam se cruzar.
                if intersects(volume, taken) and (not (turned or other_turned) or polygons.overlaps(plant, other_plant)):
                    raise Invalid(name, 'position', f'sobreposição com {other}', 'Separe os volumes das construções')
        occupied.extend(volumes)
        buildings[identifier] = building
    return buildings


def homes(buildings):
    """Casas jogáveis, na ordem do arquivo."""
    return [name for name, building in buildings.items()
            if building.entities[name].components['classification'] == 'playable']


def _relative(plan, folder):
    return Path(os.path.relpath(plan, folder)).as_posix()


def start(path, *, empty=False):
    """Grava um bairro novo: vazio, ou com uma rua e uma casa jogável; o resto nasce no editor."""
    path = Path(path).resolve()
    rows = () if empty else (dict(id='A', classification='playable', position=[0, 0, 0], plan=_relative(project.PLAN, path.parent)),
                             dict(id='R1', classification='street', position=[2.5, 0, _FRONT_ROAD], size=[72, 0, streets.WIDTH]))
    lines = ',\n'.join('    ' + json.dumps(row, ensure_ascii=False) for row in rows)
    try:
        with path.open('x', encoding='utf-8', newline='\n') as file:
            file.write(f'{{\n  "format": {FORMAT},\n  "buildings": [\n{lines}\n  ]\n}}\n')
    except FileExistsError as error:
        raise Invalid(path.name, 'arquivo', 'o arquivo já existe', 'Abra-o ou escolha outro nome') from error


def start_empty(name):
    """Grava um bairro vazio com o nome dado (sem extensão) e devolve o caminho; nunca sobrescreve."""
    from structure import key as name_key
    import occurrence
    path = occurrence._resolve_scene_path(name_key(name, 'bairro', 'nome') + '.json')
    start(path, empty=True)
    return path


# Meio da rua que passa diante de uma casa na origem.
_FRONT_ROAD = grounds._STREET - streets.SIDEWALK - streets.WIDTH/2
# Ordem de gravação: os campos de rua na ordem de streets.FIELDS, depois os de cenário que faltam.
_LOT = ('id', 'classification', 'position', 'plan', 'size', *streets.FIELDS,
        *(name for name in _SCENERY if name not in streets.FIELDS), 'overrides', 'construction')


def merge(rows, disk, root):
    """Lotes do rascunho com a escrita do arquivo: o cliente ordena as chaves JSON.

    O conteúdo de `root`, a casa aberta, vem sempre do disco: as peças e a planta dela viajam à parte,
    e um passo antigo do histórico não pode trazer de volta o que valia antes de salvar."""
    known = {row['id']: row for row in disk}
    result = []
    for row in rows:
        old = known.get(row['id'], {})
        if row['id'] == root:
            row = {k: v for k, v in row.items() if k not in ('overrides', 'construction')} | {
                k: old[k] for k in ('overrides', 'construction') if k in old}
        row = {k: old[k] if k in old and old[k] == row[k] else row[k]
               for k in (*(k for k in _LOT if k in row), *(k for k in row if k not in _LOT))}
        result.append(old if row == old else row)
    return result


def _measures(values, size, owner, field):
    """Medidas em metros, arredondadas ao milímetro; valor redondo sai como inteiro."""
    if not isinstance(values, list) or len(values) != size or any(
            type(v) not in (int, float) or not math.isfinite(v) for v in values):
        raise Invalid(owner, field, 'medida inválida', f'Informe {size} números em metros')
    return [int(v) if v == int(v) else v for v in (round(v, 3) for v in values)]


def _free_id(taken, stem=None):
    if stem:
        return next(name for n in count(1) if (name := f'{stem}{n}') not in taken)
    for turn in count():
        for letter in ascii_uppercase:
            identifier = f'{letter}{turn}' if turn else letter
            if identifier not in taken:
                return identifier


def _free_creature(table):
    return next(name for n in count(1) if (name := f'criatura-{n}') not in table)


def _owned(identifier, root):
    return identifier == root or identifier.startswith(root+'/')


def _rename(value, old, new):
    """Copia o valor trocando a casa nas referências por ID completo."""
    if isinstance(value, dict):
        return {_rename(k, old, new): _rename(v, old, new) for k, v in value.items()}
    if isinstance(value, list):
        return [_rename(v, old, new) for v in value]
    if isinstance(value, str) and value.startswith(old+'/'):
        return new+value[len(old):]
    return value


def _path(points, owner):
    """Traçado no mundo, em metros: a posição é o meio da caixa dos pontos, e os pontos saem relativos a ela."""
    if not isinstance(points, list) or len(points) < 2 or any(not isinstance(p, list) or len(p) != 2 for p in points):
        raise Invalid(owner, 'path', 'traçado inválido', 'Informe pelo menos dois pontos [x, z]')
    flat = _measures([v for p in points for v in p], 2*len(points), owner, 'path')
    xs, zs = flat[::2], flat[1::2]
    x, z = _measures([(min(xs)+max(xs))/2, (min(zs)+max(zs))/2], 2, owner, 'position')
    relative = _measures([v-x if i % 2 == 0 else v-z for i, v in enumerate(flat)], len(flat), owner, 'path')
    return x, z, [relative[i:i+2] for i in range(0, len(relative), 2)]


_GATE_REACH = 14.  # Alcance do portão à frente do lote, o de neighborhood.Outdoors.gates.
_BLOCK_SETBACK = .01  # Folga entre lote e calçada: absorve o arredondamento ao milímetro.


def _block(buildings, content, action, folder):
    """Quadra: ruas na borda externa e entre as fileiras e uma casa por célula, com IDs estáveis do prefixo.

    A casa não gira: a frente do lote olha a rua do lado de menor Z da célula, ao alcance do portão. O sorteio
    da semente desloca cada casa até 5% do passo, só na folga que mantém o lote fora das ruas.
    O template, se dado, é uma casa jogável do próprio bairro: sua cópia profunda leva plano, construção e sobreposições.
    Devolve cópias de buildings e content; quem chama valida os volumes e grava."""
    prefix = key(action.get('prefix'), 'quadra', 'prefix')
    x, z = _measures(action.get('position'), 2, prefix, 'position')
    dx, dz = _measures(action.get('spacing'), 2, prefix, 'spacing')
    for step in (dx, dz):
        if not 6 <= step <= 500:
            raise Invalid(prefix, 'spacing', 'espaçamento fora de 6 a 500 m', 'Use entre 6 e 500 metros')
    columns, lines = action.get('columns'), action.get('rows')
    for value, field in ((columns, 'columns'), (lines, 'rows')):
        if type(value) is not int or not 1 <= value <= 8:
            raise Invalid(prefix, field, 'quantidade fora de 1 a 8', 'Use um inteiro de 1 a 8')
    seed = action.get('seed')
    if type(seed) is not int or not 0 <= seed < 2**32:
        raise Invalid(prefix, 'seed', 'semente fora de uint32', 'Use um inteiro de 0 a 4294967295')
    width = _measures([action.get('width')], 1, prefix, 'width')[0]
    if not 2 <= width <= 20:
        raise Invalid(prefix, 'width', 'largura fora de 2 a 20 m', 'Use entre 2 e 20 metros')
    template = action.get('template')
    source = None
    if template is not None:
        source = next((row for row in buildings if row['id'] == template), None)
        if source is None or source['classification'] != 'playable':
            raise Invalid(prefix, 'template', 'casa modelo ausente ou não jogável', 'Escolha uma casa jogável do bairro')
    reach = width/2 + streets.SIDEWALK + _BLOCK_SETBACK
    wide, deep = grounds._LOT_RIGHT - grounds._LOT_LEFT, grounds._BACK - grounds._STREET
    least_x, least_z = wide + 2*reach, deep + 2*reach
    if dx < least_x - 1e-9 or dz < least_z - 1e-9:
        raise Invalid(prefix, 'spacing', f'o lote de {wide:g}x{deep:g} m não cabe entre ruas de {width:g} m',
                      f'Use --spacing de pelo menos {least_x:g}x{least_z:g} m')
    half_x, half_z = columns*dx/2, lines*dz/2
    x0, x1, z0, z1 = x-half_x, x+half_x, z-half_z, z+half_z
    # As quatro bordas vêm primeiro e conservam os IDs R1 a R4; depois, as ruas entre as fileiras.
    borders = [[[x0, z0], [x1, z0]], [[x0, z1], [x1, z1]], [[x0, z0], [x0, z1]], [[x1, z0], [x1, z1]]]
    borders += [[[x0, z0+j*dz], [x1, z0+j*dz]] for j in range(1, lines)]
    street_ids = [f'{prefix}R{n}' for n in range(1, len(borders)+1)]
    house_ids = [f'{prefix}C{j}x{i}' for j in range(lines) for i in range(columns)]
    taken = {row['id'] for row in buildings}
    for identifier in (*street_ids, *house_ids):
        if identifier in taken:
            raise Invalid(prefix, 'id', f'ID {identifier} já está em uso', f'Troque o prefixo da quadra ou remova {identifier}')
    owned = [section for section in content if section not in ('imports', 'prefabs', 'graphs', 'origins')]
    for section in owned:
        for k in content[section]:
            stale = next((hid for hid in house_ids if _owned(k, hid)), None)
            if stale is not None:
                raise Invalid(prefix, 'id', f'conteúdo já existe para {stale}', f'Remova o conteúdo de {stale} antes da quadra')
    for j in range(lines):
        for i in range(columns):
            identifier = f'{prefix}C{j}x{i}'
            shift_x = (2*pcg_points.rand(seed, prefix, 'lote', identifier, 'x') - 1) * min(.05*dx, max(dx - least_x, 0)/2)
            # Recuo da frente do lote ao eixo da rua: nem sobre ela, nem além do portão, nem sobre a de trás.
            farthest = min(_GATE_REACH, dz - deep - reach)
            setback = min(max((dz - deep)/2, reach), farthest)
            setback += (2*pcg_points.rand(seed, prefix, 'lote', identifier, 'z') - 1) * .05 * dz
            setback = min(max(setback, reach), farthest)
            px = x0 + (i+.5)*dx - (grounds._LOT_LEFT + grounds._LOT_RIGHT)/2 + shift_x
            pz = z0 + j*dz + setback - grounds._STREET
            px, pz = _measures([px, pz], 2, identifier, 'position')
            if source is None:
                buildings.append(dict(id=identifier, classification='playable', position=[px, 0, pz],
                                      plan=_relative(project.EMPTY_PLAN, folder)))
                continue
            row = deepcopy(source)
            row.update(id=identifier, position=[px, source['position'][1], pz])
            buildings.append(row)
            for section in owned:
                copies = {identifier if k == template else _rename(k, template, identifier): _rename(v, template, identifier)
                          for k, v in content[section].items() if _owned(k, template)}
                content[section].update(copies)
    for path, identifier in zip(borders, street_ids):
        x, z, relative = _path(path, identifier)
        row = dict(id=identifier, classification='street', position=[x, 0, z], path=relative, width=width)
        streets.validate(identifier, row)
        _tidy(row)
        buildings.append(row)
    return buildings, content


def _tidy(row):
    """Tira da rua os campos iguais ao padrão do tipo; a rua clássica, de tipo vazio, não grava o tipo."""
    defaults = streets.defaults(row.get('kind', ''))
    for name in [n for n in row if n in streets.FIELDS and n != 'kind' and row[n] == defaults.get(n)]:
        del row[name]
    if row.get('kind') == '':
        del row['kind']


def edit(buildings, content, action, draft=None, folder=None):
    """Aplica uma operação do editor a cópias da lista de lotes e do conteúdo de autoria.

    `draft` é o lote da casa aberta com o que ainda não foi salvo: a cópia dela nasce dele.
    `folder` é a pasta do arquivo do bairro, de onde sai o caminho da planta de uma casa nova."""
    folder = project.SCENES if folder is None else folder
    buildings, content = deepcopy(buildings), deepcopy(content)
    rows = {row['id']: row for row in buildings}
    op = action['op']
    if op == 'block':
        return _block(buildings, content, action, folder)
    if op == 'create':
        identifier = _free_id(rows)
        x, z = _measures(action.get('position'), 2, identifier, 'position')
        buildings.append(dict(id=identifier, classification='scenery', position=[x, 0, z],
                              size=_measures(action.get('size'), 3, identifier, 'size'), kind=action.get('kind', 'casa')))
        return buildings, content
    if op == 'street':
        identifier = _free_id(rows, 'R')
        x, z, path = _path(action.get('path'), identifier)
        row = dict(id=identifier, classification='street', position=[x, 0, z], path=path)
        row.update((name, action[name]) for name in ('kind', 'width') if action.get(name) is not None)
        streets.validate(identifier, row)
        _tidy(row)
        buildings.append(row)
        return buildings, content
    if op == 'exterior':
        content['exterior'] = action['fields']
        return buildings, content
    if op == 'house':
        identifier = _free_id(rows)
        x, z = _measures(action.get('position'), 2, identifier, 'position')
        buildings.append(dict(id=identifier, classification='playable', position=[x, 0, z],
                              plan=_relative(project.EMPTY_PLAN, folder)))
        return buildings, content
    target = action.get('id')
    row = rows.get(target)
    if row is None:
        raise Invalid(str(target), 'id', 'lote não encontrado', 'Atualize o bairro e selecione de novo')
    playable = row['classification'] == 'playable'
    # Recursos compartilhados não têm dono; as demais seções usam o ID completo da casa.
    owned = [section for section in content if section not in ('imports', 'prefabs', 'graphs', 'origins')]
    if op == 'place':
        x, z = _measures(action.get('position'), 2, target, 'position')
        row['position'] = [x, row['position'][1], z]
        if 'size' in action:
            if playable:
                raise Invalid(target, 'size', 'casa jogável não é um volume', 'Mude o tamanho na Planta')
            if 'path' in row:
                raise Invalid(target, 'size', 'rua com traçado não tem tamanho', 'Mude o traçado com a operação path')
            row['size'] = _measures(action['size'], 3, target, 'size')
            if row['classification'] == 'street':
                streets.validate(target, row)
    elif op == 'fields':
        if playable and action['fields'].keys() - {'color'}:
            raise Invalid(target, 'id', 'casa jogável só tem o ajuste de cor', 'Edite o resto na Planta e na Cena')
        street = row['classification'] == 'street'
        # O traçado muda só pela operação path.
        known = tuple(name for name in streets.FIELDS if name != 'path') if street else _SCENERY
        for name, value in action['fields'].items():
            if name not in known:
                raise Invalid(target, name, 'ajuste desconhecido', 'Use ' + ', '.join(known))
            if name == 'angle' and value is not None:
                _angle(value, target)
            if name == 'canopy' and value is not None and not street:
                _canopy(value, target)
            if name == 'width' and 'size' in row:
                # Rua antiga: a largura é o lado menor do tamanho, então não se grava à parte.
                width = streets.defaults(row.get('kind', ''))['width'] if value is None else value
                axis = 2 if row['size'][2] <= row['size'][0] else 0
                row['size'][axis] = _measures([width], 1, target, name)[0]
            # Nulo volta ao automático ou ao padrão.
            elif value is None or name == 'angle' and value == 0 or name == 'canopy' and value == 1 and not street:
                row.pop(name, None)
            else:
                row[name] = value
        if street:
            streets.validate(target, row)
            _tidy(row)
    elif op == 'path':
        if row['classification'] != 'street':
            raise Invalid(target, 'id', 'só a rua tem traçado', 'Escolha uma rua')
        x, z, path = _path(action.get('path'), target)
        if 'size' in row:
            # Rua antiga: o traçado troca o tamanho, e a largura passa a ser o lado menor dele.
            size = row.pop('size')
            row['width'] = _measures([min(size[0], size[2])], 1, target, 'width')[0]
        row.update(position=[x, row['position'][1], z], path=path)
        streets.validate(target, row)
        _tidy(row)
    elif op == 'duplicate':
        identifier = _free_id(rows, 'R' if row['classification'] == 'street' else None)
        x, z = _measures(action.get('position'), 2, identifier, 'position')
        source = deepcopy(draft if draft is not None and draft['id'] == target else row)
        buildings.append(dict(source, id=identifier, position=[x, row['position'][1], z]))
        for section in owned if playable else ():
            copies = {_rename(k, target, identifier) if k != target else identifier: _rename(v, target, identifier)
                      for k, v in content[section].items() if _owned(k, target)}
            content[section].update(copies)
        # A criatura diz a casa num campo, não no ID: a cópia ganha outro ID, e os vínculos copiados o seguem.
        beasts, copies = content.get('creatures', {}), {}
        for name in [name for name, item in beasts.items() if item.get('casa') == target]:
            copy = _free_creature(beasts)
            beasts[copy] = dict(deepcopy(beasts[name]), casa=identifier)
            copies[f'criatura/{name}'] = f'criatura/{copy}'
        for owner, binding in content['bindings'].items():
            if copies and _owned(owner, identifier):
                binding['refs'] = {parameter: copies.get(ref, ref) for parameter, ref in binding['refs'].items()}
    elif op == 'remove':
        buildings.remove(row)
        for section in owned if playable else ():
            content[section] = {k: v for k, v in content[section].items() if not _owned(k, target)}
            if not content[section] and section not in ('instances', 'bindings'):
                del content[section]
        if 'creatures' in content:
            content['creatures'] = {name: item for name, item in content['creatures'].items() if item.get('casa') != target}
            if not content['creatures']:
                del content['creatures']
    else:
        raise ValueError('Operação de bairro desconhecida')
    return buildings, content
