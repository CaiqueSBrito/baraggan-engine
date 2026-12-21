"""Compila retângulos medidos pelos eixos das paredes, em metros."""
from collections import defaultdict
from dataclasses import dataclass, field
import hashlib
import json
from math import cos, isclose, radians, sin
from pathlib import Path
import sys

import grounds
from architecture import (_Wall, _Door, _door, _window, _wall_finish, _electrical, _WALL_DEPTH,
                          _HEIGHT, _WINDOW_WIDTH, _SILL, _WINDOW_HEAD, _DOOR_HEAD, _JAMB, _ARCH_TRIM)
from structure import Building, Invalid, bounds, intersects, key, number, vector


@dataclass
class Plan:
    building: Building
    stairs: list
    lights: list = field(default_factory=list)
    zones: list = field(default_factory=list)
    attachments: dict = field(default_factory=dict)
    boxes: list = field(default_factory=list)
    assets: list = field(default_factory=list)
    doors: list = field(default_factory=list)
    panes: list = field(default_factory=list)
    curtains: list = field(default_factory=list)
    entrances: list = field(default_factory=list)


def _wall(plan, path, rooms, side, line, lo, hi, level, settings):
    building = plan.building
    owner = f'{building.id}/{path}'
    exterior = len(rooms) == 1
    bearing = settings.get('bearing', exterior)
    if settings.get('destructible', True) is not True:
        raise Invalid(owner, 'destructible', 'parede imune a dano', 'Remova a exceção; até divisórias recebem dano')
    if type(bearing) is not bool:
        raise Invalid(owner, 'bearing', 'regra estrutural inválida', 'Use true ou false para indicar sustentação')
    ux, uz = {'north': (1, 0), 'east': (0, 1), 'south': (-1, 0), 'west': (0, -1)}[side]
    sign = ux or uz
    start, end = (lo, hi) if sign > 0 else (-hi, -lo)
    # Os perfis terminam nas faces internas. A alvenaria em X fecha os cantos.
    wall = _Wall(line - uz*.05 if uz else 0, line + ux*.05 if ux else 0, ux, uz,
                 start+.05, end-.05, settings.get('material', 'limewash' if ux else 'sage'), level)
    out = plan.boxes
    start_box = len(out)
    frame = None
    door = center = None
    openings = settings.keys() & {'window', 'door', 'arch'}
    if len(openings) > 1:
        raise Invalid(owner, 'opening', 'mais de um vão no trecho', 'Escolha door, arch ou window')

    def gap(u, width, bottom, top):
        return {'center': wall.point(u, (bottom+top)/2, -_WALL_DEPTH/2),
                'size': [width, top-bottom, _WALL_DEPTH] if ux else [_WALL_DEPTH, top-bottom, width]}

    if settings.get('open'):
        if openings or settings.get('bearing'):
            raise Invalid(owner, 'open', 'vão total com folha ou apoio', 'Remova o apoio ou defina um vão parcial')
        building.add(path, 'passage', rooms, opening=gap((start+end)/2, end-start-.10, 0, _HEIGHT))
        return
    if openings:
        kind = next(iter(openings))
        u = sign * settings[kind]
        width = _WINDOW_WIDTH if kind == 'window' else number(settings.get('width', 1.15), owner, 'width')
        a, b = u - width/2, u + width/2
        if width < .65 or a < wall.start+.08 or b > wall.end-.08:
            raise Invalid(owner, 'width', f'vão de {width} m não cabe entre {lo} e {hi}', 'Ajuste centro ou largura')
        if kind == 'window':
            center = u
            frame = _window(out, wall, u)
            opening = gap(u, width, _SILL, _WINDOW_HEAD)
            plan.panes.append((wall.point(u, (_SILL+_WINDOW_HEAD)/2, -.035),
                               (ux*width/2, 0, uz*width/2), (0, (_WINDOW_HEAD-_SILL)/2, 0)))
            if settings.get('curtains'):
                plan.curtains.append((wall, u))
        elif kind == 'door':
            door = _Door(wall, a, b, -1 if settings.get('reverse') else 1)
            plan.doors.append(door)
            frame = _door(out, door, len(plan.doors))
            opening = gap(u, width-2*_JAMB, 0, _DOOR_HEAD-_JAMB)
            if exterior and ux and not level:
                plan.entrances.append((settings[kind], line - ux*.05, -ux))
        else:
            extension = .10 if ux else 0
            opening = gap(u, width-2*_ARCH_TRIM, .007, 2.2)
            for left, right in ((wall.start-extension, a), (b, wall.end+extension)):
                wall.box(out, left, right, 0, _HEIGHT, -.10, 0, wall.plaster)
                out[-1]['solid'] = True
                wall.box(out, left, right, 0, .14, -.118, .018, 'skirting')
            wall.box(out, a, b, 2.2, _HEIGHT, -.10, 0, wall.plaster)
            for edge in (a, b):
                wall.box(out, edge-_ARCH_TRIM, edge+_ARCH_TRIM, 0, 2.2, -.126, .026, 'frame_walnut')
                out[-1]['solid'] = True
            wall.box(out, a-_ARCH_TRIM, b+_ARCH_TRIM, 2.2, 2.28, -.126, .026, 'frame_walnut')
            wall.box(out, a+_ARCH_TRIM, b-_ARCH_TRIM, 0, .007, -.14, .04, 'bead')
    else:
        overhang = .10 if ux else 0
        wall.box(out, wall.start-overhang, wall.end+overhang, 0, _HEIGHT, -.1, 0, wall.plaster)
        out[-1]['solid'] = True
        wall.box(out, wall.start, wall.end, 0, .14, -.10, .02, 'skirting')
    end_frame = len(out)
    if settings.get('panels') and 'arch' not in openings:
        _wall_finish(out, wall, door, center)
    masonry = out[start_box:frame] if frame is not None else out[start_box:]
    if frame is not None:
        masonry.extend(out[end_frame:])
    wall_id = building.part(path, 'wall', rooms, masonry, [r+'/floor' for r in rooms],
                            settings.get('core', 'concrete' if bearing else 'wood'),
                            bearing=bearing, exterior=exterior, thickness=_WALL_DEPTH)
    if bearing:
        for room in rooms:
            building.entities[room+'/ceiling'].components['supports'].append(wall_id)
    if openings:
        child = f'{path}/{kind}'
        if kind == 'arch':
            building.add(child, kind, rooms, opening=opening, mount=wall_id)
        else:
            parts = dict(leaf='wood', latch='metal', hinges='metal') if door else dict(frame='wood', pane='glass')
            building.part(child, kind, rooms, out[frame:end_frame], [wall_id], 'wood',
                          opening=opening, parts=parts,
                          **dict(latch_side=door.latch_side, interaction='swing') if door else {})
    for key, y, depth in [('switch', 1.335, 0), ('outlet', .325, .012)]:
        if key in settings:
            first = len(out)
            _electrical(out, wall, sign*number(settings[key], owner, key), y, depth, key == 'switch')
            building.add(f'{path}/{key}', key, rooms, boxes=out[first:], mount=wall_id)


def _partitions(plan, edges):
    # Dividir em junções T. Uma única face autora basta para recortar os dois lados.
    for (level, horizontal, line), spans in edges.items():
        cuts = sorted({x for lo, hi, *_ in spans for x in (lo, hi)})
        for lo, hi in zip(cuts, cuts[1:]):
            adjacent = [s for s in spans if s[0] <= lo and hi <= s[1]]
            if not adjacent:
                continue
            authors = []
            for _, _, name, side, room in adjacent:
                cfg = room.get(side, {})
                if room.get('panels'):
                    cfg = {'panels': True, **cfg}
                keys = cfg.keys() & {'window', 'door', 'arch'}
                if keys and not any(lo <= cfg[k] < hi for k in keys):
                    continue
                if cfg:
                    authors.append((name, side, cfg))
            if len(authors) > 1:
                raise Invalid(plan.building.id, 'rooms', f'parede compartilhada declarada duas vezes: {authors}',
                              'Declare o trecho em apenas um dos cômodos')
            _, _, name, side, _ = adjacent[0]
            name, side, cfg = authors[0] if authors else (name, side, {})
            # A face canônica não muda com a ordem dos cômodos nem com a autoria do vão.
            faces = sorted((s[3], s[4]['id']) for s in adjacent)
            canonical, room_id = faces[0]
            path = f'wall/{room_id}/{canonical}'
            if len(faces) == 2:
                path += '/' + faces[1][1]
            elif lo != adjacent[0][0]:
                neighbor = next(s[4]['id'] for s in spans if s[1] == lo)
                path += f'/after-{neighbor}'
            rooms = tuple(f'{plan.building.id}/room/{r}' for _, r in faces)
            _wall(plan, path, rooms, side, line, lo, hi, level, cfg)


def _mounted(building, owner, mount, point):
    asset = building.entities.get(mount)
    if not asset or asset.kind != 'asset':
        raise Invalid(owner, 'mount', f'modelo ausente: {mount}', 'Indique um modelo desta casa')
    pose = asset.components
    angle = radians(pose['yaw'])
    a, b = cos(angle), -sin(angle)
    scale = pose['scale']
    x, y, z = pose['position']
    u, v, w = point
    return [x+scale*(a*u-b*w), y+scale*v, z+scale*(b*u+a*w)], a, b, scale


def build(data, identifier='A', position=(0, 0, 0), lamp=None):
    building = Building(identifier, 'playable', position)
    if data.get('destructible', True) is not True:
        raise Invalid(identifier, 'destructible', 'planta jogável imune a dano', 'Remova a exceção da planta')
    base = building.add('foundation', 'foundation')
    plan = Plan(building, vector(data['stairs'], identifier, 'stairs', 4))
    boxes = plan.boxes
    left, right, first, last = plan.stairs
    if right-left < .65 or last-first < 3:
        raise Invalid(identifier, 'stairs', 'escada pequena', 'Use largura mínima de 0,65 m e comprimento de 3 m')

    def box(x0, x1, y0, y1, z0, z1, material, solid=False):
        boxes.append({'center': [(x0+x1)/2, (y0+y1)/2, (z0+z1)/2],
                      'size': [x1-x0, y1-y0, z1-z0], 'material': material, 'solid': solid})

    edges = defaultdict(list)
    slabs = defaultdict(list)
    stair_rooms = [[], []]
    coverage = [0., 0.]
    rooms = data['rooms']
    for name, room in rooms.items():
        local = key(room.get('id'), identifier, 'rooms.id')
        path = f'room/{local}'
        owner = f'{identifier}/{path}'
        if room.get('destructible', True) is not True:
            raise Invalid(owner, 'destructible', 'cômodo imune a dano', 'Remova a exceção do cômodo')
        x0, z0, x1, z1 = vector(room['rect'], owner, 'rect', 4)
        floor = room.get('floor', 0)
        if type(floor) is not int or floor not in (0, 1) or x1-x0 < .65 or z1-z0 < .65:
            raise Invalid(owner, 'rect', 'pavimento ou retângulo inválido', 'Use piso 0 ou 1 e lados de pelo menos 0,65 m')
        rid = building.add(path, 'room', name=name, rect=room['rect'], floor=floor)
        dx = min(x1, right) - max(x0, left)
        dz = min(z1, last) - max(z0, first)
        if dx > 0 and dz > 0:
            coverage[floor] += dx*dz
            stair_rooms[floor].append(rid)
        y = floor * 3
        for other, a, b, c, d, h in plan.zones:
            if h == y and max(a, x0) < min(c, x1) and max(b, z0) < min(d, z1):
                raise Invalid(rid, 'rect', f'sobreposição com {other}', 'Separe os retângulos no mesmo pavimento')
        plan.zones.append((name, x0, z0, x1, z1, y))
        for side, line, a, b in [('north', z0, x0, x1), ('south', z1, x0, x1),
                                ('west', x0, z0, z1), ('east', x1, z0, z1)]:
            settings = room.get(side, {})
            for opening in settings.keys() & {'window', 'door', 'arch'}:
                if not a < number(settings[opening], rid, side+'.'+opening) < b:
                    raise Invalid(rid, side+'.'+opening, 'vão fora da parede', 'Posicione o centro entre as extremidades')
            edges[y, side in ('north', 'south'), line].append((a, b, name, side, room))
        for item in room.get('assets', []):
            x, height, z = vector(item['position'], rid, 'position')
            asset = key(item.get('id'), rid, 'assets.id')
            asset_path = f'{path}/asset/{asset}'
            aid = f'{identifier}/{asset_path}'
            if not isinstance(item.get('file'), str) or not item['file'].strip():
                raise Invalid(aid, 'file', 'modelo ausente', 'Indique o caminho do GLB')
            scale = number(item.get('scale', 1), aid, 'scale')
            if scale <= 0:
                raise Invalid(aid, 'scale', 'escala não positiva', 'Use um fator maior que zero')
            spec = dict(item, id=aid, position=[x, y+height, z])
            plan.assets.append(spec)
            building.add(asset_path, 'asset', [rid], resource=item['file'], position=spec['position'],
                         scale=scale, yaw=number(item.get('yaw', 0), aid, 'yaw'),
                         collider='footprint' if item.get('solid', True) else 'none', role=item.get('role'))
        fixtures = []
        for item in room.get('boxes', []):
            x, height, z = vector(item['center'], rid, 'center')
            if min(vector(item['size'], rid, 'size')) <= 0 or 'motion' in item:
                raise Invalid(rid, 'boxes', 'caixa de acabamento inválida', 'Use medidas positivas e geometria fixa')
            key(item.get('material'), rid, 'boxes.material')
            if 'mount' in item:
                mount = f"{rid}/asset/{key(item['mount'], rid, 'mount')}"
                center, a, b, scale = _mounted(building, rid, mount, item['center'])
                w, h, d = (s*scale for s in item['size'])
                cx, cy, cz = center
                # O inspetor vê a envolvente; a validação e o pacote usam a caixa orientada.
                shape = (cx, cz, w/2, d/2, a, b, cy-h/2, cy+h/2)
                box_spec = dict(item, mount=mount, local=item, footprint=shape, center=center,
                                size=[abs(a)*w+abs(b)*d, h, abs(b)*w+abs(a)*d])
                plan.attachments.setdefault(mount, []).append(box_spec)
                if item.get('solid'):
                    asset = building.entities[mount]
                    if asset.components['collider'] == 'footprint' or asset.components['role']:
                        raise Invalid(mount, 'collider', 'dois colisores', 'Use solid: false no modelo sem papel interativo')
                    asset.components['collider'] = 'compound'
            else:
                box_spec = dict(item, center=[x, y+height, z])
                boxes.append(box_spec)
            fixtures.append(box_spec)
        if fixtures:
            collider = 'fixed' if any(b.get('solid') and 'mount' not in b for b in fixtures) else 'none'
            building.add(path+'/fixtures', 'fixtures', [rid], boxes=fixtures, collider=collider)
        for ceiling in (False, True):
            begin = len(boxes)
            low, high = (y+_HEIGHT, y+2.94) if ceiling else (y-(.06 if floor else .12), y)
            material = 'limewash' if ceiling else room.get('flooring', 'parquet')
            if ceiling == bool(floor) or x1 <= left or right <= x0 or z1 <= first or last <= z0:
                box(x0, x1, low, high, z0, z1, material)
            else:
                a, b = max(x0, left), min(x1, right)
                for xl, xr, zn, zs in ((x0, a, z0, z1), (b, x1, z0, z1),
                                       (a, b, z0, min(first,z1)), (a, b, max(last,z0), z1)):
                    if xl < xr and zn < zs:
                        box(xl, xr, low, high, zn, zs, material)
            kind = 'ceiling' if ceiling else 'floor'
            supports = [base] if not floor and not ceiling else []
            slab = building.part(path+'/'+kind, kind, [rid], boxes[begin:], supports,
                                 'concrete', thickness=high-low)
            slabs[floor, kind].append(building.entities[slab])

    for upper in slabs[1, 'floor']:
        for lower in slabs[0, 'ceiling']:
            if any(intersects(bounds(a), bounds(b), (0, 2)) for a in upper.boxes for b in lower.boxes):
                upper.components['supports'].append(lower.id)
    if not all(isclose(area, (right-left)*(last-first)) for area in coverage):
        raise Invalid(identifier, 'stairs', 'escada fora da planta', 'Cubra o vão nos dois pavimentos')
    _partitions(plan, edges)
    if len(plan.doors) > 30:
        raise ValueError('mais de 30 portas articuladas')
    # Armário sobre o início da escada, fechado pelo lado do vão.
    begin = len(boxes)
    box(left, right, 3, 5.84, first-.1, first, 'sage', True)
    box(left, right, 0, 2.84, last-.1, last, 'sage', True)
    box(left-.1, left, 0, 2.84, first, last, 'sage', True)
    box(left-.12, left, 0, .14, first, last, 'skirting')
    for label, parts, level in [('top', boxes[begin:begin+1], 1), ('back', boxes[begin+1:begin+2], 0),
                                ('side', boxes[begin+2:], 0)]:
        adjacent = [s for s in slabs[level, 'floor'] if any(
            intersects(bounds(parts[0]), bounds(b), (0, 2)) for b in s.boxes)]
        building.part('stairs/'+label, 'wall', [s.rooms[0] for s in adjacent], parts,
                      [s.id for s in adjacent], 'wood', bearing=False, exterior=False, thickness=.1)
    begin = len(boxes)
    box(left-.085, left, 3, 3.10, first, last, 'frame_walnut', True)
    box(left-.095, left+.005, 3.95, 4.025, first, last, 'frame_walnut')
    for i in range(33):
        z = first + .04 + i*(last-first-.08)/32
        w = .038 if i % 8 == 0 else .016
        box(left-.042-w, left-.042+w, 3.10, 3.95, z-w, z+w, 'bead')
    building.part('stairs/rail', 'rail', stair_rooms[1], boxes[begin:],
                  [r+'/floor' for r in stair_rooms[1]], 'wood')
    begin = len(boxes)
    # Dezoito espelhos; o patamar superior fica livre para virar à esquerda.
    for i in range(18):
        a, b = first+(last-first)*i/18, first+(last-first)*(i+1)/18
        top = 3*(i+1)/18
        box(left, right, 0, top-.04, a, b, 'skirting')
        box(left, right, top-.04, top, a-.018, b, 'frame_walnut')
        box(left+.035, right-.035, top-.033, top-.024, a-.020, a-.018, 'brass')
    building.part('stairs', 'stairs', stair_rooms[0]+stair_rooms[1], boxes[begin:],
                  [r+'/floor' for r in stair_rooms[0]], 'wood', rect=plan.stairs,
                  opening=dict(center=[(left+right)/2, (_HEIGHT+3)/2, (first+last)/2],
                               size=[right-left, 3-_HEIGHT, last-first]))
    lot, outdoor_assets = grounds.build(plan.entrances)
    plan.assets.extend(outdoor_assets)
    boxes.extend(lot)
    for item in lot:
        if 'part' in item:
            kind = item['part'].split('/')[0]
            building.part(item['part'], kind, [], [item], [base], 'metal' if kind == 'gate' else 'concrete')
    building.add('grounds/fixtures', 'fixtures', boxes=[b for b in lot if 'part' not in b], collider='fixed')
    lights = data.get('lights', [])
    if lamp is not None:
        lights = [*lights, dict(lamp, id='abajur', power=1.21, radius=.42)]
    for light in lights:
        light_id = 'light/'+key(light.get('id'), identifier, 'lights.id')
        owner = f'{identifier}/{light_id}'
        attachment = {}
        if 'mount' in light:
            mount = f"{identifier}/{light['mount']}"
            offset = vector(light.get('offset'), owner, 'offset')
            point, *_ = _mounted(building, owner, mount, offset)
            attachment = dict(mount=mount, offset=offset)
        else:
            point = vector(light['position'], owner, 'position')
        x, y, z = point
        power = number(light.get('power', .78), owner, 'power')
        radius = number(light.get('radius', .22), owner, 'radius')
        if power < 0 or radius <= 0:
            raise Invalid(owner, 'power' if power < 0 else 'radius', 'luz inválida', 'Use potência ≥ 0 e raio > 0')
        owners = [f"{identifier}/room/{rooms[name]['id']}" for name, a, b, c, d, h in plan.zones
                  if a <= x < c and b <= z < d and h <= y < h+3]
        building.add(light_id, 'light', owners, position=point, power=power, radius=radius, **attachment)
        if light['id'] != 'abajur' or lamp is None:
            plan.lights.append(building.entities[owner].components)
    building.validate()
    return plan


def read_json(path):
    def unique(pairs):
        result = {}
        for name, value in pairs:
            if name in result:
                raise Invalid(str(path), name, 'chave JSON repetida', 'Use uma chave única')
            result[name] = value
        return result
    return json.loads(path.read_text(encoding='utf-8'), object_pairs_hook=unique)


def layout(building):
    """A prévia reaproveita a geometria preparada somente se a planta for compatível."""
    items = {}
    for e in building.entities.values():
        if e.kind == 'building':
            continue
        fields = {k: v for k, v in e.components.items()
                  if e.kind != 'asset' or k not in ('position', 'scale', 'yaw')}
        if e.kind == 'light' and 'mount' in fields:
            del fields['position']
        items[e.id.split('/', 1)[1]] = (e.kind, fields, [b.get('local', b) for b in e.boxes])
    # Identificadores de apoios e montagens usam o prefixo da instância.
    def local(value):
        if isinstance(value, str):
            return value.removeprefix(building.id + '/')
        if isinstance(value, dict):
            return {k: local(v) for k, v in value.items()}
        if isinstance(value, (tuple, list)):
            return [local(v) for v in value]
        return value
    return hashlib.sha256(json.dumps(local(items), sort_keys=True).encode()).hexdigest()


TRANSFORM = ('position', 'yaw', 'scale')


def assets(data):
    return {f"room/{room['id']}/asset/{item['id']}": item
            for room in data['rooms'].values() for item in room.get('assets', ())}


def load(path, identifier='A', position=(0, 0, 0), scene=None, *, data=None, overrides=None):
    if scene is None:
        scene = read_json(Path(__file__).with_name('scene.json'))
    try:
        if data is None:
            data = read_json(path)
        if overrides is not None:
            items = assets(data)
            for target, fields in overrides.items():
                if target not in items or not isinstance(fields, dict) or fields.keys() - set(TRANSFORM):
                    raise Invalid(f'{identifier}/{target}', 'overrides', 'substituição inválida',
                                  'Use o caminho local de um modelo e campos de transformação')
                items[target].update(fields)
        plan = build(data, identifier, position, scene['warm_light'])
        plan.building.entities[identifier].components['resource'] = path.name
        return plan
    except Invalid:
        raise
    except (OSError, KeyError, TypeError, AttributeError, ValueError, OverflowError) as error:
        raise Invalid(identifier, 'plan', f'{path}: {error}', 'Confira os campos e tipos da planta') from error


if __name__ == '__main__':
    try:
        path = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).with_name('plan.json')
        plan = load(path)
        for name, x0, z0, x1, z1, y in plan.zones:
            print(f'{y//3}  {name}: {x1-x0:.2f} × {z1-z0:.2f} m')
        print(f'{len(plan.zones)} setores, {len(plan.doors)} portas, {len(plan.panes)} janelas, '
              f'{len(plan.lights)} luzes fixas, {len(plan.assets)} instâncias')
    except (OSError, ValueError, KeyError, TypeError) as error:
        sys.exit(f'Planta inválida: {error}')
