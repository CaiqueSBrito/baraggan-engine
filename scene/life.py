"""Vida do bairro: gente e carros nas ruas por hora do dia, em `studio.life`.

Tudo é opcional e o valor igual ao padrão não ocupa o arquivo. A tabela `city` leva ao motor as ruas,
os comércios e as peças móveis; sem gente nem carros, nada disso existe."""
from math import hypot
from pathlib import Path
from random import Random

import house
import scenery
import streets
from structure import Invalid, number, vector

# Campo: (padrão, mínimo, máximo).
RANGE = {'seed': (0, 0, 9999), 'people': (0, 0, 60), 'cars': (0, 0, 24), 'open': (8., 0, 24), 'close': (19., 0, 24)}
WHOLE = 'seed', 'people', 'cars'
STREET = {'people': (1., 0, 10), 'cars': (1., 0, 10)}
FLOWS = {'auto': 'Automática', 'dupla': 'Mão dupla', 'ida': 'Única, no sentido do traçado', 'volta': 'Única, ao contrário'}
# Parcela do pico em cada hora cheia, de 0 a 23.
HOURS = {
    'people_hours': [.02, 0., 0., 0., 0., .08, .35, .85, .9, .65, .6, .7, .95, .75, .6, .65, .8, 1., 1., .8, .45, .25, .12, .06],
    'cars_hours': [.1, .08, .08, .08, .08, .15, .45, .95, .95, .65, .6, .65, .8, .7, .6, .65, .8, 1., 1., .75, .5, .35, .25, .15]}
_UMBRELLAS = 24
_DEFAULTS = {**{field: limits[0] for field, limits in RANGE.items()}, **HOURS}
_STREET = dict({field: limits[0] for field, limits in STREET.items()}, flow='auto')


def _within(value, limits, owner, field):
    _, low, high = limits
    if not low <= number(value, owner, field) <= high:
        raise Invalid(owner, field, 'medida fora do intervalo', f'Use valores de {low:g} a {high:g}')


def _fields(item, known, owner, field):
    if not isinstance(item, dict):
        raise Invalid(owner, field, 'objeto inválido', 'Informe um mapa de campos')
    for name in item:
        if name not in known:
            raise Invalid(owner, f'{field}.{name}', 'campo desconhecido', 'Remova este campo')


def validate(life):
    """Recusa o que o jogo não aceita. Rua que não existe mais não é erro: sai em `trim`."""
    _fields(life, (*_DEFAULTS, 'streets'), 'bairro', 'life')
    for field, limits in RANGE.items():
        if field in life:
            _within(life[field], limits, 'bairro', f'life.{field}')
            if field in WHOLE and life[field] != int(life[field]):
                raise Invalid('bairro', f'life.{field}', 'número quebrado', 'Use um número inteiro')
    for field in HOURS:
        for value in vector(life[field], 'bairro', f'life.{field}', 24) if field in life else ():
            _within(value, (0, 0, 1), 'bairro', f'life.{field}')
    streets = life.get('streets', {})
    if not isinstance(streets, dict):
        raise Invalid('bairro', 'life.streets', 'objeto inválido', 'Informe um mapa por rua')
    for name, item in streets.items():
        _fields(item, _STREET, name, 'life.streets')
        for field, limits in STREET.items():
            if field in item:
                _within(item[field], limits, name, field)
        if item.get('flow', 'auto') not in FLOWS:
            raise Invalid(name, 'flow', 'mão desconhecida', f'Use {", ".join(FLOWS)}')


def trim(d, streets):
    """O padrão não ocupa o arquivo, nem o que era de uma rua apagada. `streets`: os ids das ruas."""
    life = d.get('life')
    if not isinstance(life, dict):
        return
    life = {field: value for field, value in life.items() if field not in _DEFAULTS or value != _DEFAULTS[field]}
    if isinstance(life.get('streets'), dict):
        rows = {name: {field: value for field, value in item.items() if value != _STREET.get(field)}
                for name, item in life['streets'].items() if name in streets}
        life['streets'] = {name: item for name, item in rows.items() if item}
        if not life['streets']:
            del life['streets']
    if life:
        d['life'] = life
    else:
        del d['life']


def active(life):
    return bool(life.get('people') or life.get('cars'))


def _catalog():
    return house.read_json(Path(__file__).with_name('fleet.json'))


def _vehicles(life):
    """Sorteio estável dos veículos: (tipo do catálogo, carroceria)."""
    rng = Random(f'frota/{life.get("seed", 0)}')
    kinds = [item for item in _catalog()['vehicles'] if not item['bus']]
    chosen = rng.choices(kinds, [item['share'] for item in kinds], k=life.get('cars', 0))
    return [(kind, rng.choice(kind['bodies'])) for kind in chosen]


def resources(life):
    """Modelos das peças móveis, um por peça, na ordem de `City::slots`."""
    rows = []
    for kind, body in _vehicles(life):
        rows += [body, *[kind['wheel']]*4, kind['lamps'], kind['brakes']]
    umbrellas = _catalog()['umbrellas']
    return rows+[umbrellas[i % len(umbrellas)] for i in range(min(life.get('people', 0), _UMBRELLAS))]


def _junctions(nodes):
    """Encontros que se sobrepõem são um cruzamento só."""
    rows = [dict(node, ways=list(node['ways'])) for node in nodes]
    done = False
    while not done:
        done = True
        for i, a in enumerate(rows):
            for b in rows[i+1:]:
                apart = hypot(a['x']-b['x'], a['z']-b['z'])
                if apart >= a['radius']+b['radius']:
                    continue
                x, z = (a['x']+b['x'])/2, (a['z']+b['z'])/2
                a.update(x=x, z=z, radius=max(apart/2+a['radius'], apart/2+b['radius']),
                         ways=a['ways']+[way for way in b['ways'] if way not in a['ways']])
                rows.remove(b)
                done = False
                break
            if not done:
                break
    return rows


def _shops(life, outdoors):
    """Meio da fachada de cada comércio, com a normal para a rua."""
    result = []
    for key in outdoors.scenery:
        kind, _, _, _, d, _ = outdoors.shape(key)
        if kind == 'comercio':
            turn, (x, _, z) = outdoors.sites[key].turn+outdoors.angles[key], outdoors.fields[key]['position']
            (a, b), out = scenery.turned(0., -d/2, turn), scenery.turned(0., -1., turn)
            result.append(dict(x=x+a, z=z+b, out=list(out)))
    return result


def table(life, outdoors, names):
    """`city` da tabela do Studio; `names` dá o índice de cada recurso no pacote de modelos."""
    net = streets.network(outdoors.plan)
    order = {way['id']: i for i, way in enumerate(net['ways'])}
    own = life.get('streets', {})
    vehicles = [dict(size=kind['size'], axles=kind['axles'], track=kind['track'], radius=kind['radius'], cruise=kind['cruise'],
                     body=7*i, wheels=7*i+1, lamps=7*i+5, brakes=7*i+6) for i, (kind, _) in enumerate(_vehicles(life))]
    slots = [names[name] for name in resources(life)]
    first = 7*len(vehicles)
    return dict({field: life.get(field, limits[0]) for field, limits in RANGE.items()},
                hours={field.partition('_')[0]: life.get(field, default) for field, default in HOURS.items()},
                ways=[dict(way, **{**_STREET, **own.get(way['id'], {})}) for way in net['ways']],
                nodes=[dict(node, ways=[order[name] for name in node['ways']]) for node in _junctions(net['nodes'])],
                crossings=[dict(way=order[item['way']], x=item['x'], z=item['z'], length=item['length'],
                                along=list(scenery.turned(1., 0., item['heading']))) for item in net['crossings']],
                shops=_shops(life, outdoors), slots=slots, vehicles=vehicles, umbrellas=[first, len(slots)-first])


def options():
    """O que o painel do editor mostra: faixas, padrões e rótulos."""
    return dict(range=RANGE, whole=list(WHOLE), street=STREET, hours=HOURS, flows=list(FLOWS.items()))
