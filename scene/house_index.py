"""Casas independentes do mundo: um registro por casa e a reconciliação do índice sem refazer o bairro.

A malha de cada casa e de cada móvel vive em famílias SEC2 próprias (domínio `sectors.HOUSE`). O registro é JSON puro,
em coordenadas do bairro e sem número global: os de portas, colisores, zonas e objetos saem de `assemble`, na
ordem que o motor exige."""
from hashlib import blake2b
import json
import math
import struct
from types import SimpleNamespace

import numpy as np

import acoustics
import architecture
import bake
import neighborhood
import stage

MOVER_SLOTS = (121, 122)  # Mesa e cadeira da primária; as portas usam 1..120.
WIND_SLOT = 123
# Limites das tabelas que o motor aceita.
_MAX_FLIGHTS, _MAX_VOLUMES, _MAX_ZONES = 64, 64, 1024
_DARK = dict(position=(0, 0, 0), power=0, radius=.22)


def family_key(ident):
    """(x, z) da família, derivado do ID estável da casa ou do elemento."""
    return struct.unpack('<2i', blake2b(ident.encode(), digest_size=8).digest())


def family_digest(chunks):
    """Resumo do que uma família desenha: a de resumo igual não precisa ser trocada."""
    return bake.digest(*(value for chunk in chunks for flags, mesh in chunk.parts
                         for value in (int(flags), mesh.vertices, mesh.indices)))


def keys(record):
    """Chaves (x, z) das famílias de um registro."""
    return [tuple(map(int, text.split(','))) for text in record['families']]


def door_slots(houses, key, door_ids):
    """Slot de movimento de cada porta de `key`, na ordem dada: a que já existia conserva o seu.

    `houses` traz os registros das casas que continuam no mundo; junte cada registro novo antes do próximo."""
    taken = {door['slot'] for other, row in houses.items() if other != key for door in row['doors']}
    before = {door['id']: door['slot'] for door in houses[key]['doors']} if key in houses else {}
    kept = {ident: before[ident] for ident in door_ids if ident in before and before[ident] not in taken}
    free = iter(sorted(set(range(1, neighborhood.MAX_DOORS+1)) - taken - set(kept.values())))
    slots = [kept[ident] if ident in kept else next(free, None) for ident in door_ids]
    if None in slots:
        raise ValueError(f'O bairro passa de {neighborhood.MAX_DOORS} portas articuladas')
    return slots


def record(plan, *, key, layers, slots, layout, removed=(), primary=False, objects=(), static=(), families=None,
           structure=None, fixed=(), clues=None, glazing=()):
    """Registro de uma casa a partir da planta dela em coordenadas do bairro (`neighborhood._world` com porta 0).

    `layers` são os nomes das camadas do atlas, `slots` vem de `door_slots` e `layout` é o `house.layout` anterior
    ao deslocamento. Quem gera a malha informa `objects`, `static` ([x, z, lote] por caixa parada), `families`
    ({'x,z': resumo}), `structure` (`bake.structure_data` só desta casa), `glazing` ([x, z, lote] por vidro de
    `plan.panes`) e, na primária, `fixed` e `clues`."""
    building, entities = plan.building, plan.building.entities
    named = {name: i for i, name in enumerate(layers)}

    def layer(material):
        if material == 'linen':  # Camada fixa do atlas, sem rótulo procedural.
            return 1
        if (label := f'procedural: {material}') not in named:
            raise ValueError(f'material fora do atlas: {material}')
        return named[label]

    x, y, z = entities[key].components['position']
    leaves, solids, sounds = {}, [], []
    for box in plan.boxes:
        if 'motion' in box:
            leaves.setdefault(box['motion'], box['material'])
        if box.get('solid'):
            cx, cy, cz = box['center']
            w, h, d = box['size']
            solids.append((cx, cz, w/2, d/2, 1, 0, cy-h/2, cy+h/2))
            sounds.append(layer(box['material']))
    doors = [dict(id=ident, slot=slot, body=body, sound=layer(leaves[number]), latch_left=door.latch_side < 0)
             for number, (ident, slot, door, body) in enumerate(
                 zip(stage.doors(building), slots, plan.doors, architecture.leaves(plan.doors), strict=True), 1)]

    rooms = [entity for entity in entities.values() if entity.kind == 'room']
    names = {room.components['name']: f'{key}/{room.id.rsplit("/", 1)[-1]}' for room in rooms}
    flooring = {names[room.components['name']]: layer(room.components['flooring']) for room in rooms}
    zones = [(a+x, b+z, c+x, d+z, floor+y, names[name]) for name, a, b, c, d, floor in plan.zones]

    navigation = bytes(bake.navigation(plan))
    _, slabs, flights = struct.unpack_from('<4s2I', navigation)
    values = np.frombuffer(navigation, '<f4', offset=12)

    # Fora da primária, o abajur é uma lâmpada como as outras.
    abajur = entities.get(f'{key}/light/abajur')
    main = abajur.components if primary and abajur is not None else None
    others = plan.lights if primary or abajur is None else [*plan.lights, abajur.components]
    lamps = bake.baked_lamps(main or _DARK, SimpleNamespace(lights=others), removed)

    x0, z0, x1, z1, top = plan.light_limits()
    data = dict(key=family_key(key), layout=layout, doors=doors, bodies=solids, sounds=sounds, zones=zones,
                floors=[flooring[zone[5]] for zone in zones], slabs=values[:6*slabs].reshape(-1, 6),
                flights=values[6*slabs:].reshape(flights, 5), panes=plan.panes, lamps=lamps[1:],
                lamp=None if main is None else lamps[0], volume=(x0+x, z0+z, x1+x, z1+z, top+y), stairs=plan.stairs,
                objects=list(objects), static=list(static), families=families or {}, structure=structure,
                fixed=list(fixed), clues=clues, glazing=list(glazing))
    # Cópia em tipos JSON: o registro é persistido e não pode ficar preso à planta.
    return json.loads(json.dumps(data, default=lambda value: value.tolist(), allow_nan=False))


def assemble(doc, index, houses, primary):
    """(índice atualizado, housing) com os registros `houses` das casas jogáveis de `doc`.

    `index` é o do pacote carregado e não é alterado. Os colisores a partir de `index['residential']` são os do
    exterior e continuam no fim. O `housing` também vai em `índice['housing']`."""
    order = neighborhood._playable(doc, primary)
    if missing := [key for key in order if key not in houses]:
        raise ValueError(f'casa sem registro: {", ".join(missing)}')
    rows = [houses[key] for key in order]
    home = rows[0] if primary is not None else None

    doors = [door for row in rows for door in row['doors']]
    table = len(doors)
    slots = [door['slot'] for door in doors]
    if table > neighborhood.MAX_DOORS:
        raise ValueError(f'O bairro tem {table} portas articuladas; o máximo do pacote é {neighborhood.MAX_DOORS}')
    if len(set(slots)) != table or not all(1 <= slot <= neighborhood.MAX_DOORS for slot in slots):
        raise ValueError('slots de porta repetidos ou fora de 1..120; gere os registros com door_slots')

    # Ordem do VG10: folhas, mesa, cadeira, tapete e rádio, peças sólidas, picape e modelos.
    bodies = [door['body'] for door in doors] + [None]*4
    sounds = [door['sound'] for door in doors] + [None]*4
    for row in rows:
        bodies += row['bodies']
        sounds += row['sounds']
    for item in home['fixed'] if home else ():
        bodies.append(item['body'])
        sounds.append(item['sound'])
    objects = []
    for row in rows:
        for item in row['objects']:
            shapes, codes = item['bodies'], item['sounds']
            slot = item['slot'] if row is home else None
            if slot is None:
                first = len(bodies) if shapes else 0
                bodies += shapes
                sounds += codes
            else:
                first = table+slot
                bodies[first], sounds[first] = shapes[0], codes[0]
                bodies += shapes[1:]
                sounds += codes[1:]
            # A malha está na família do objeto: não há lote nem vértice no VG10 residente.
            objects.append(dict(path=item['path'], body=first, bodies=len(shapes), lamp=item['lamp'],
                                pose=item['pose'], family=item['family'], batch=0, count=0, vertex=0, vertices=0))

    if rows:
        volumes = [row['volume'] for row in rows]
    else:  # Sem casas, a grade guarda a luz ao ar livre em volta do ponto inicial.
        x, z = doc.data['world']['spawn']
        volumes = [[x-2, z-2, x+2, z+2, 3.]]
    lamp = home and home['lamp']
    if not lamp:
        x0, z0, x1, z1, top = volumes[0]
        lamp = [(x0+x1)/2, top/2, (z0+z1)/2, 0, _DARK['radius']]
    absent = bodies[table:table+4] == [None]*4
    if absent:
        # Os índices dos quatro objetos são fixos no motor: corpos sem volume.
        bodies[table:table+4] = [[lamp[0], lamp[2], 0, 0, 1, 0, -100, -100]]*4
        sounds[table:table+4] = [acoustics.body('madeira')]*4
    if None in bodies:
        raise ValueError('a planta precisa ter table, chair, rug e radiogram, ou nenhum deles')

    zones = [zone for row in rows for zone in row['zones']]
    flights = [flight for row in rows for flight in row['flights']]
    panes = [pane for row in rows for pane in row['panes']]
    exterior = index['sound']['bodies'][index['residential']:]
    if len(bodies)+len(exterior) > bake.MAX_BODIES or len(zones) > _MAX_ZONES:
        raise ValueError(f'O lugar passa do limite de {bake.MAX_BODIES} colisores ou de {_MAX_ZONES} ambientes')
    if len(flights) > _MAX_FLIGHTS or len(volumes) > _MAX_VOLUMES:
        raise ValueError(f'O lugar passa do limite de {_MAX_FLIGHTS} lances de escada ou de {_MAX_VOLUMES} casas')
    grid, lit = bake.light_grid(SimpleNamespace(light_volumes=lambda: volumes))
    families = [key for row in rows for key in keys(row)]
    if len(set(families)) != len(families):
        raise ValueError('duas casas ou elementos com a mesma chave de família; troque um dos IDs')

    housing = dict(
        format=1, order=order, grid=grid.tolist(), doors=table, bodies=bodies, tail=len(exterior),
        latch_left=[int(door['latch_left']) for door in doors], motion=[*slots, *MOVER_SLOTS], zones=zones,
        slabs=[slab for row in rows for slab in row['slabs']], flights=flights,
        stairs=home and home['stairs'], clues=home and home['clues'],
        volumes=[[x0, z0, at, width, depth] for x0, z0, _, _, _, at, width, depth in lit],
        light_boxes=volumes, families=families, static=[entry for row in rows for entry in row['static']],
        glazing=[entry for row in rows for entry in row['glazing']])
    result = dict(
        index, houses={key: houses[key] for key in order}, primary=primary, residential=len(bodies),
        housing=housing, objects=objects, layout=bake.digest([(key, row['layout']) for key, row in zip(order, rows)]),
        rooms={zone[5]: zone[5] for zone in zones}, lamps=[lamp, *(item for row in rows for item in row['lamps'])],
        sound=dict(bodies=[*sounds, *exterior], floors=[code for row in rows for code in row['floors']],
                   panes=[acoustics.pane(*pane) for pane in panes]))
    if absent:
        result['absent'] = [table, 4]
    else:
        result.pop('absent', None)
    return result, housing


def structure(houses, order, package_bytes, package_digest):
    """Documento EST1 do bairro (.estrutura) a partir da estrutura guardada em cada registro.

    `order` é o `housing['order']`; bytes e resumo são os do pacote residente, que a troca não reescreve. O lote
    de cada entrada de `static` é a posição dela em `housing['static']`."""
    materials, numbers, rows, static = [], {}, [], []
    doors = sum(len(houses[key]['doors']) for key in order)
    solid = 0
    for number, key in enumerate(order):
        own = houses[key]['structure']
        for material in own['materials']:
            if material['name'] not in numbers:
                numbers[material['name']] = len(materials)
                materials.append(material)
        renumber = [numbers[material['name']] for material in own['materials']]
        house, = own['houses']
        rows.append(dict(house, boxes=[dict(box, m=renumber[box['m']]) for box in house['boxes']]))
        # Sozinha, a casa conta os corpos depois das próprias portas; no bairro, depois de todas e das casas antes.
        shift = doors - len(houses[key]['doors']) + solid
        first = len(static)
        static.extend([number, box, first+batch, body+shift if body >= 0 else -1]
                      for _, box, batch, body in own['static'])
        solid += sum(bool(box.get('solid')) for box in house['boxes'])
    return dict(magic='EST1', version=1, package_bytes=package_bytes, package_digest=package_digest,
                materials=materials, houses=rows, static=static)


def pose_matrix(old, new):
    """Matriz 3×4 que leva os vértices de um móvel da pose [x, y, z, giro em graus, escala] antiga à nova."""
    turn, ratio = math.radians(new[3]-old[3]), new[4]/old[4]
    cos, sin = math.cos(turn)*ratio, math.sin(turn)*ratio
    linear = np.array(((cos, 0, sin), (0, ratio, 0), (-sin, 0, cos)))
    return np.column_stack((linear, np.asarray(new[:3]) - linear @ old[:3])).tolist()


def _families(houses):
    """{chave: (resumo, objeto dono ou None)} de todas as famílias."""
    found = {}
    for row in houses.values():
        objects = {tuple(item['family']): item for item in row['objects'] if item['family']}
        for key, digest in zip(keys(row), row['families'].values()):
            found[key] = digest, objects.get(key)
    return found


def changes(old, new):
    """Compara dois {casa: registro} por família.

    `upsert` são as chaves a trocar, `removed` as a retirar e `moved` {chave: matriz 3×4} as trocadas em que o
    móvel é o mesmo e só a pose mudou. As demais famílias ficam como estão."""
    before, after = _families(old), _families(new)
    upsert = sorted(key for key, (digest, _) in after.items() if key not in before or before[key][0] != digest)
    moved = {}
    for key in upsert:
        was, now = before.get(key, (None, None))[1], after[key][1]
        if was and now and (was['path'], was['shape']) == (now['path'], now['shape']) and was['pose'] != now['pose']:
            moved[key] = pose_matrix(was['pose'], now['pose'])
    return dict(upsert=upsert, removed=sorted(before.keys() - after.keys()), moved=moved)
