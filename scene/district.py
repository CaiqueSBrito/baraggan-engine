"""Composição de plantas jogáveis e volumes de cenário. Coordenadas Y para cima."""
from copy import deepcopy
from itertools import count
import json
import math
import os
from pathlib import Path
from string import ascii_uppercase

import house
from architecture import _WALL_DEPTH
from structure import Building, Invalid, bounds, intersects, key, vector


FORMAT = 1
DEFAULT_PLAN = Path(__file__).with_name('plan.json')
# Dois ambientes no contorno que o telhado e o quintal cobrem: dá para refazer um de cada vez.
EMPTY_PLAN = Path(__file__).with_name('plantas') / 'vazia.json'


def _instance(identifier, spec, directory):
    position = vector(spec.get('position'), identifier, 'position')
    classification = spec.get('classification')
    allowed = {'id', 'position', 'classification', 'plan', 'size'}
    if classification == 'playable':
        allowed.update(('overrides', 'construction'))
    unknown = spec.keys() - allowed
    if unknown:
        raise Invalid(identifier, min(unknown), 'campo de construção desconhecido',
                      'Declare plan para playable ou size para scenery; a classificação determina o dano')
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
    if classification != 'scenery':
        raise Invalid(identifier, 'classification', 'classificação ausente ou desconhecida', 'Use playable ou scenery')
    size = vector(spec.get('size'), identifier, 'size')
    if min(size) <= 0 or 'plan' in spec:
        raise Invalid(identifier, 'size', 'volume de cenário inválido', 'Use dimensões positivas sem planta interna')
    building = Building(identifier, classification, position)
    shell = building.entities[identifier]
    shell.boxes.append(dict(center=[0, size[1]/2, 0], size=size, material='limewash', solid=True))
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
    """Grava um bairro novo com uma casa jogável; os demais lotes nascem no editor."""
    path = Path(path).resolve()
    row = dict(id='A', classification='playable', position=[0, 0, 0], plan=_relative(DEFAULT_PLAN, path.parent))
    try:
        with path.open('x', encoding='utf-8') as file:
            file.write(f'{{\n  "format": {FORMAT},\n  "buildings": [\n    {json.dumps(row, ensure_ascii=False)}\n  ]\n}}\n')
    except FileExistsError as error:
        raise Invalid(path.name, 'arquivo', 'o arquivo já existe', 'Abra-o ou escolha outro nome') from error


_LOT = ('id', 'classification', 'position', 'plan', 'size', 'overrides', 'construction')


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


def _free_id(taken):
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
                              size=_measures(action.get('size'), 3, identifier, 'size')))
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
    elif op == 'duplicate':
        identifier = _free_id(rows)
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
