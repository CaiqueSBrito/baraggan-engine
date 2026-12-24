"""Composição de casas jogáveis, construções de cenário e ruas. Coordenadas Y para cima."""
from copy import deepcopy
from itertools import count
import json
import math
import os
from pathlib import Path
from string import ascii_uppercase

import grounds
import house
import scenery
import streets
from architecture import _WALL_DEPTH
from structure import Building, Invalid, bounds, intersects, key, vector


FORMAT = 1
DEFAULT_PLAN = Path(__file__).with_name('plan.json')
# Dois ambientes: a planta não fica sem cômodo, então dá para refazer um de cada vez.
EMPTY_PLAN = Path(__file__).with_name('plantas') / 'vazia.json'


# Sem cor, frente ou luz na porta, a construção escolhe pela rua mais próxima e pelo ID.
_SCENERY = 'kind', 'color', 'turn', 'lamp'


def _instance(identifier, spec, directory):
    position = vector(spec.get('position'), identifier, 'position')
    classification = spec.get('classification')
    allowed = {'id', 'position', 'classification', 'plan', 'size'}
    if classification == 'playable':
        allowed.update(('overrides', 'construction'))
    elif classification == 'scenery':
        allowed.update(_SCENERY)
    elif classification == 'street':
        allowed.update(streets.FIELDS)
    unknown = spec.keys() - allowed
    if unknown:
        raise Invalid(identifier, min(unknown), 'campo de construção desconhecido',
                      'Declare plan para playable ou size para scenery e street; a classificação determina o dano')
    if classification == 'playable':
        plan = spec.get('plan')
        if not isinstance(plan, str) or not plan or Path(plan).is_absolute() or 'size' in spec:
            raise Invalid(identifier, 'plan', 'estrutura jogável exige planta, não volume estático',
                          'Substitua size por plan com caminho relativo ao bairro')
        overrides = spec.get('overrides', {})
        if not isinstance(overrides, dict):
            raise Invalid(identifier, 'overrides', 'mapa inválido', 'Use caminhos locais de modelos')
        data = None
        if 'construction' in spec:
            import construction
            data = house.read_json(directory / plan)
            construction.replace(data, spec['construction'])
        building = house.load(directory / plan, identifier, position, data=data, overrides=overrides).building
        building.entities[identifier].components['resource'] = plan
        return building
    if classification not in ('scenery', 'street'):
        raise Invalid(identifier, 'classification', 'classificação ausente ou desconhecida',
                      'Use playable, scenery ou street')
    size = vector(spec.get('size'), identifier, 'size')
    if min(size[0], size[2]) <= 0 or 'plan' in spec:
        raise Invalid(identifier, 'size', 'medidas inválidas', 'Use dimensões positivas sem planta interna')
    building = Building(identifier, classification, position)
    shell = building.entities[identifier]
    shell.components['size'] = size
    if classification == 'street':
        streets.validate(identifier, spec)
        shell.components.update((name, spec[name]) for name in streets.FIELDS if name in spec)
        return building
    if size[1] <= 0:
        raise Invalid(identifier, 'size', 'altura inválida', 'Use uma altura maior que zero')
    for name, known in (('kind', scenery.KINDS), ('color', scenery.COLORS), ('turn', range(4)), ('lamp', (False, True))):
        if name in spec and spec[name] not in known:
            raise Invalid(identifier, name, f'valor desconhecido: {spec[name]}', 'Use ' + ', '.join(map(str, known)))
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


def _volumes(building):
    root = building.entities[building.id]
    offset = root.components['position']
    for entity in building.entities.values():
        if entity.kind == 'room':
            x0, z0, x1, z1 = entity.components['rect']
            margin = _WALL_DEPTH / 2
            y = 3 * entity.components['floor']
            local = ((x0-margin, x1+margin), (y, y+3), (z0-margin, z1+margin))
        elif entity.kind in ('building', 'boundary', 'gate', 'post') and entity.boxes:
            local = bounds(entity.boxes[0])
        else:
            continue
        yield entity.id, tuple((a+delta, b+delta) for (a, b), delta in zip(local, offset))


def load(path, *, data=None):
    path = Path(path)
    if data is None:
        data = house.read_json(path)
    if not isinstance(data, dict) or type(data.get('format')) is not int or data['format'] != FORMAT:
        raise Invalid(str(path), 'format', 'formato de bairro inválido', f'Use format: {FORMAT}')
    if not isinstance(data.get('buildings'), list) or not data['buildings']:
        raise Invalid(str(path), 'buildings', 'bairro vazio', 'Informe uma lista de construções')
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
        for name, volume in volumes:
            for other, taken in occupied:
                if intersects(volume, taken):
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


def start(path):
    """Grava um bairro novo com uma rua e uma casa jogável; o resto nasce no editor."""
    path = Path(path).resolve()
    rows = (dict(id='A', classification='playable', position=[0, 0, 0], plan=_relative(DEFAULT_PLAN, path.parent)),
            dict(id='R1', classification='street', position=[2.5, 0, _FRONT_ROAD], size=[72, 0, streets.WIDTH]))
    lines = ',\n'.join('    ' + json.dumps(row, ensure_ascii=False) for row in rows)
    try:
        with path.open('x', encoding='utf-8') as file:
            file.write(f'{{\n  "format": {FORMAT},\n  "buildings": [\n{lines}\n  ]\n}}\n')
    except FileExistsError as error:
        raise Invalid(path.name, 'arquivo', 'o arquivo já existe', 'Abra-o ou escolha outro nome') from error


# Meio da rua que passa diante de uma casa na origem.
_FRONT_ROAD = grounds._STREET - streets.SIDEWALK - streets.WIDTH/2
_LOT = ('id', 'classification', 'position', 'plan', 'size', *_SCENERY, *streets.FIELDS, 'overrides', 'construction')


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
    """Medidas em milímetros inteiros; valores redondos seguem como inteiros no arquivo."""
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


def edit(buildings, content, action, draft=None, folder=DEFAULT_PLAN.parent):
    """Aplica uma operação do editor a cópias da lista de lotes e do conteúdo de autoria.

    `draft` é o lote da casa aberta com o que ainda não foi salvo: a cópia dela nasce dele.
    `folder` é a pasta do arquivo do bairro, de onde sai o caminho da planta de uma casa nova."""
    buildings, content = deepcopy(buildings), deepcopy(content)
    rows = {row['id']: row for row in buildings}
    op = action['op']
    if op == 'create':
        identifier = _free_id(rows)
        x, z = _measures(action.get('position'), 2, identifier, 'position')
        buildings.append(dict(id=identifier, classification='scenery', position=[x, 0, z],
                              size=_measures(action.get('size'), 3, identifier, 'size'), kind=action.get('kind', 'casa')))
        return buildings, content
    if op == 'street':
        identifier = _free_id(rows, 'R')
        x, z = _measures(action.get('position'), 2, identifier, 'position')
        buildings.append(dict(id=identifier, classification='street', position=[x, 0, z],
                              size=_measures(action.get('size'), 3, identifier, 'size')))
        return buildings, content
    if op == 'exterior':
        content['exterior'] = action['fields']
        return buildings, content
    if op == 'house':
        identifier = _free_id(rows)
        x, z = _measures(action.get('position'), 2, identifier, 'position')
        buildings.append(dict(id=identifier, classification='playable', position=[x, 0, z],
                              plan=_relative(EMPTY_PLAN, folder)))
        return buildings, content
    target = action.get('id')
    row = rows.get(target)
    if row is None:
        raise Invalid(str(target), 'id', 'lote não encontrado', 'Atualize o bairro e selecione de novo')
    playable = row['classification'] == 'playable'
    # Recursos compartilhados não têm dono; as demais seções usam o ID completo da casa.
    owned = [section for section in content if section not in ('imports', 'prefabs', 'graphs')]
    if op == 'place':
        x, z = _measures(action.get('position'), 2, target, 'position')
        row['position'] = [x, row['position'][1], z]
        if 'size' in action:
            if playable:
                raise Invalid(target, 'size', 'casa jogável não é um volume', 'Mude o tamanho na Planta')
            row['size'] = _measures(action['size'], 3, target, 'size')
    elif op == 'fields':
        if playable:
            raise Invalid(target, 'id', 'casa jogável não tem estes ajustes', 'Edite a casa na Planta e na Cena')
        known = streets.FIELDS if row['classification'] == 'street' else _SCENERY
        for name, value in action['fields'].items():
            if name not in known:
                raise Invalid(target, name, 'ajuste desconhecido', 'Use ' + ', '.join(known))
            # Nulo volta ao automático ou ao padrão.
            if value is None:
                row.pop(name, None)
            else:
                row[name] = value
    elif op == 'duplicate':
        identifier = _free_id(rows, 'R' if row['classification'] == 'street' else None)
        x, z = _measures(action.get('position'), 2, identifier, 'position')
        source = deepcopy(draft if draft is not None and draft['id'] == target else row)
        buildings.append(dict(source, id=identifier, position=[x, row['position'][1], z]))
        for section in owned if playable else ():
            copies = {_rename(k, target, identifier) if k != target else identifier: _rename(v, target, identifier)
                      for k, v in content[section].items() if _owned(k, target)}
            content[section].update(copies)
    elif op == 'remove':
        if len(buildings) == 1:
            raise Invalid(target, 'id', 'último lote do bairro', 'Crie ou duplique outro antes de remover este')
        buildings.remove(row)
        for section in owned if playable else ():
            content[section] = {k: v for k, v in content[section].items() if not _owned(k, target)}
            if not content[section] and section not in ('instances', 'bindings'):
                del content[section]
    else:
        raise ValueError('Operação de bairro desconhecida')
    return buildings, content
