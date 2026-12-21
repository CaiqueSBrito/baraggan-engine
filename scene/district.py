"""Composição de plantas jogáveis e volumes de cenário. Coordenadas Y para cima."""
from pathlib import Path

import house
from architecture import _WALL_DEPTH
from structure import Building, Invalid, bounds, intersects, key, vector


FORMAT = 1
DEFAULT_PLAN = Path(__file__).with_name('plan.json')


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
