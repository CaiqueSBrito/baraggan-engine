"""Compila retângulos medidos pelos eixos das paredes, em metros."""
from collections import defaultdict
from dataclasses import dataclass, field, replace
import hashlib
import json
from math import cos, isclose, radians, sin
from pathlib import Path
import sys

import grounds
import partitions
from architecture import (_Wall, _Door, _door, _window, _wall_finish, _room_trim, _electrical, _WALL_DEPTH,
                          _HEIGHT, _WINDOW_WIDTH, _SILL, _WINDOW_HEAD, _DOOR_HEAD, _CASING, _JAMB, _ARCH_TRIM, _SKIN, FACADE)
from structure import Building, Invalid, bounds, intersects, key, number, vector


@dataclass
class Plan:
    building: Building
    stairs: list | tuple | None = None
    lights: list = field(default_factory=list)
    zones: list = field(default_factory=list)
    attachments: dict = field(default_factory=dict)
    boxes: list = field(default_factory=list)
    assets: list = field(default_factory=list)
    doors: list = field(default_factory=list)
    panes: list = field(default_factory=list)
    curtains: list = field(default_factory=list)
    entrances: list = field(default_factory=list)
    facade: str = FACADE + 'limewash'  # Material de toda a face externa: paredes, empenas e muro do lote.
    outlines: tuple = ()  # Contorno externo de cada pavimento, em retângulos.
    damage: dict = field(default_factory=lambda: dict(hits=[], unsupported=[]))

    def light_limits(self):
        _, x0, z0, x1, z1, top = zip(*self.zones)
        return min(x0)-.04, min(z0)-.04, max(x1)+.04, max(z1)+.04, max(top)+2.93

    def light_volumes(self):
        """Limites de cada grade de luz: numa planta só, a da casa."""
        return [self.light_limits()]


def _skin_end(plan, wall, u, step, half, level):
    """Até onde vai o revestimento externo na ponta `u`; `step` aponta para fora do trecho."""
    def room(d):
        x, _, z = wall.point(u + .2*step, 0, d)
        return any(x0 < x < x1 and z0 < z < z1 for _, x0, z0, x1, z1, y in plan.zones if y == level)

    if room(-_WALL_DEPTH-.2):
        return u - half*step  # Canto para dentro: para na parede que cruza.
    if room(.2):
        return u  # A fachada segue reta: o trecho vizinho começa aqui.
    return u + (half + (_SKIN if wall.ux else 0))*step


def _wall(plan, segment, floors, ceilings, crossings):
    building = plan.building
    owner = f'{building.id}/{segment.path}'
    settings = segment.settings
    level = 3 * segment.floor
    ux, uz = {'north': (1, 0), 'east': (0, 1), 'south': (-1, 0), 'west': (0, -1)}[segment.side]
    axis, sign = (0, ux) if ux else (1, uz)
    line = segment.a[1-axis]
    lo, hi = segment.a[axis], segment.b[axis]
    start, end = (lo, hi) if sign > 0 else (-hi, -lo)
    thickness, height = partitions.dimensions(settings, owner)
    exterior = not segment.detached and not segment.stair and len(segment.rooms) == 1
    bearing = settings.get('bearing', exterior)
    if settings.get('destructible', True) is not True:
        raise Invalid(owner, 'destructible', 'parede imune a dano', 'Remova a exceção; até divisórias recebem dano')
    if type(bearing) is not bool:
        raise Invalid(owner, 'bearing', 'regra estrutural inválida', 'Use true ou false para indicar sustentação')
    core = partitions.wall_core(settings, owner, bearing)
    # Em paredes geradas, os perfis em Z terminam antes dos encontros com as paredes em X.
    corner = not (segment.detached or segment.stair)
    inset = min(.05, (hi-lo)/4) if corner else 0
    joins = None
    loose = False, False
    trimmed = start+inset, end-inset
    if uz and corner:
        def offset(z):
            return min((min(inset, d/2) for x0, x1, line_z, d in crossings
                        if abs(line_z-z) <= partitions.EPS and x0-partitions.EPS <= line <= x1+partitions.EPS),
                       default=0)

        first, last = offset(sign*start), offset(sign*end)
        joins = start+first, end-last
        loose = not first, not last
        trimmed = start + (inset if first else 0), end - (inset if last else 0)
    wall = _Wall(line - uz*thickness/2 if uz else 0, line + ux*thickness/2 if ux else 0, ux, uz,
                 *trimmed, settings.get('material', 'limewash' if ux else 'sage'), level,
                 thickness, height, 2*inset if ux else 0, corner, segment.edited, joins, loose)
    if exterior:
        halves = (inset, inset) if ux else (first, last)
        wall = replace(wall, facade=plan.facade, skin=(_skin_end(plan, wall, start, -1, halves[0], level),
                                                       _skin_end(plan, wall, end, 1, halves[1], level)))
    openings = settings.keys() & {'window', 'door', 'arch'}
    if len(openings) > 1:
        raise Invalid(owner, 'opening', 'mais de um vão no trecho', 'Escolha door, arch ou window')
    reverse = settings.get('reverse', False)
    if type(reverse) is not bool:
        raise Invalid(owner, 'reverse', 'sentido inválido', 'Use true ou false')
    kind = next(iter(openings), 'none')
    clearance = None
    if 'entrySwitchClearance' in settings:
        clearance = number(settings['entrySwitchClearance'], owner, 'entrySwitchClearance')
        if not (kind == 'door' and exterior and ux and not level and clearance >= .032):
            raise Invalid(owner, 'entrySwitchClearance', 'circuito de entrada incompatível',
                          'Use uma porta exterior no eixo X, no térreo, com interruptor fora do vão')
    center = (lo+hi)/2
    width = 0.
    rooms = segment.rooms

    def gap(u, width, bottom, top):
        return {'center': wall.point(u, (bottom+top)/2, -_WALL_DEPTH/2),
                'size': [width, top-bottom, thickness] if ux else [thickness, top-bottom, width]}

    if settings.get('open'):
        if openings or (settings.get('bearing') and not segment.edited):
            raise Invalid(owner, 'open', 'vão total com folha ou apoio', 'Remova o apoio ou defina um vão parcial')
        clear = min(.05, (hi-lo)/4)
        opening = gap(sign*center, hi-lo-2*clear if segment.edited else end-start-.10, 0, height)
        if segment.detached or segment.stair:
            rooms = tuple(s.rooms[0] for s in partitions.contacts(
                floors, [gap(sign*center, hi-lo, 0, height)], level, 0))
        building.add(segment.path, 'passage', rooms, opening=opening, supports=[],
                     damage=dict(core=core, hits=[]),
                     **partitions.wall_components(segment, bearing=False, thickness=thickness, height=height,
                                                  gap_kind='open', center=center, width=hi-lo,
                                                  reverse=reverse, exterior=exterior))
        return

    out = plan.boxes
    start_box = len(out)
    frame = None
    door = window_center = None
    if openings:
        center = number(settings[kind], owner, 'center')
        u = sign * center
        width = number(settings.get('width', _WINDOW_WIDTH if kind == 'window' else 1.15), owner, 'width')
        a, b = u - width/2, u + width/2
        head = {'window': _WINDOW_HEAD+.042, 'door': _DOOR_HEAD+.069, 'arch': 2.28}[kind]
        if width < partitions.minimum_gap_width(kind) or a < wall.start+.08 or b > wall.end-.08:
            raise Invalid(owner, 'width', f'vão de {width} m não cabe entre {lo} e {hi}', 'Ajuste centro ou largura')
        if height < head:
            raise Invalid(owner, 'height', 'parede baixa para o vão', 'Aumente a altura ou feche o vão')
        if kind == 'window':
            window_center = u
            frame = _window(out, wall, u, width)
            opening = gap(u, width, _SILL, _WINDOW_HEAD)
            plan.panes.append((wall.point(u, (_SILL+_WINDOW_HEAD)/2, -.035),
                               (ux*width/2, 0, uz*width/2), (0, (_WINDOW_HEAD-_SILL)/2, 0)))
            if settings.get('curtains') and height >= 2.66:
                plan.curtains.append((wall, u))
        elif kind == 'door':
            door = _Door(wall, a, b, -1 if reverse else 1)
            plan.doors.append(door)
            frame = _door(out, door, len(plan.doors))
            opening = gap(u, width-2*_JAMB, 0, _DOOR_HEAD-_JAMB)
            if exterior and ux and not level:
                plan.entrances.append((center, line - ux*thickness/2, -ux))
        else:
            opening = gap(u, width-2*_ARCH_TRIM, .007, 2.2)
            first_edge, last_edge = wall.core_ends()
            for left, right in ((first_edge, a), (b, last_edge)):
                wall.core(out, left, right, 0, height)
                wall.box(out, left, right, 0, .14, -.118, .018, 'skirting')
            wall.core(out, a, b, 2.2, height)
            for edge in (a, b):
                wall.box(out, edge-_ARCH_TRIM, edge+_ARCH_TRIM, 0, 2.2, -.126, .026, 'frame_walnut', bevel=.004)['solid'] = True
            wall.box(out, a-_ARCH_TRIM, b+_ARCH_TRIM, 2.2, 2.28, -.126, .026, 'frame_walnut', bevel=.004)
            wall.box(out, a+_ARCH_TRIM, b-_ARCH_TRIM, 0, .007, -.14, .04, 'bead')
    else:
        wall.core(out, *wall.core_ends(), 0, height)
        if not settings.get('panels') and (settings.get('trims') or [None])[0] is None:
            # Rodapé de parede sem lambril nem guarnição: perfil com meia-esquadria nas quinas.
            wall.moulding(out, *wall.ends(0), 0, min(height, .14), -.002, .034, 'skirting', 'rodape')
        else:
            wall.box(out, wall.start, wall.end, 0, min(height, .14), -.10, .02, 'skirting')
    end_frame = len(out)
    if settings.get('panels') and kind != 'arch':
        _wall_finish(out, wall, door, window_center)
    if 'trims' in settings:
        inside, outside = settings['trims']
        # O lambril completo já traz a própria cimalha.
        trims = (None if settings.get('panels') and kind != 'arch' else inside, outside)
        gap_edge = {'door': _CASING, 'arch': _ARCH_TRIM}.get(kind)
        _room_trim(out, wall, None if gap_edge is None else (a - gap_edge, b + gap_edge),
                   trims if sign > 0 else [t and (t[0], t[1][::-1]) for t in trims], inset, kind)
    masonry = out[start_box:frame] + out[end_frame:] if frame is not None else out[start_box:]
    if segment.edited:
        supports = [p.id for p in partitions.contacts(floors, (b for b in masonry if b.get('wallCore')), level, 0)]
        if segment.detached or segment.stair:
            rooms = tuple(building.entities[s].rooms[0] for s in supports)
        if not supports and segment.floor == 0:
            supports = [f'{building.id}/foundation']
    else:
        supports = [r+'/floor' for r in rooms]
    wall_id = building.part(segment.path, 'wall', rooms, masonry, supports, core,
                            **partitions.wall_components(segment, bearing=bearing, thickness=thickness,
                                                         height=height, gap_kind=kind, center=center,
                                                         width=width, reverse=reverse, exterior=exterior))
    if bearing:
        if segment.edited:
            partitions.ceiling_support(building.entities[wall_id], ceilings, level)
        else:
            for room in rooms:
                building.entities[room+'/ceiling'].components['supports'].append(wall_id)
    if openings:
        child = f'{segment.path}/{kind}'
        if kind == 'arch':
            building.add(child, kind, rooms, opening=opening, mount=wall_id)
        else:
            parts = dict(leaf='wood', latch='metal', hinges='metal') if door else dict(frame='wood', pane='glass')
            building.part(child, kind, rooms, out[frame:end_frame], [wall_id], 'wood',
                          opening=opening, parts=parts,
                          **dict(latch_side=door.latch_side, interaction='swing') if door else {})
    if clearance is not None:
        settings = dict(settings, switch=center + sign * door.latch_side * (width/2 + clearance))
        # A arandela vem do lote; a fonte é dinâmica e não entra no bake das luzes fixas.
        building.add(f'{segment.path}/light', 'light', rooms, mount=wall_id,
                     position=wall.point(sign*center, 2.30, -.28), power=3., radius=.36)
    for key, y, depth in [('switch', 1.335, 0), ('outlet', .325, .012)]:
        if key in settings:
            u = sign * number(settings[key], owner, key)
            if segment.edited:
                in_gap = (openings and a-.032 < u < b+.032 and
                          (kind != 'window' or y+.047 > _SILL-_SILL_APRON and y-.047 < _WINDOW_HEAD))
                if not wall.start+.032 <= u <= wall.end-.032 or y+.047 > height or in_gap:
                    raise Invalid(owner, key, 'acessório fora da alvenaria', 'Mantenha o interruptor ou a tomada fora do vão')
            first = len(out)
            _electrical(out, wall, u, y, depth, key == 'switch')
            building.add(f'{segment.path}/{key}', key, rooms, boxes=out[first:], mount=wall_id)


def _partitions(plan, edges, data):
    building = plan.building
    floors = [p for p in building.entities.values() if p.kind == 'floor']
    ceilings = [p for p in building.entities.values() if p.kind == 'ceiling']
    highest = max((p.components['floor'] for p in building.entities.values() if p.kind == 'room'), default=0)
    segments = list(partitions.walls(data, building, edges, plan.stairs))
    crossings = defaultdict(list)
    for segment in segments:
        if segment.a[1] == segment.b[1] and not segment.settings.get('open'):
            depth, _ = partitions.dimensions(segment.settings, f'{building.id}/{segment.path}')
            crossings[segment.floor].append((segment.a[0], segment.b[0], segment.a[1], depth))
    for segment in segments:
        if segment.floor > highest:
            raise Invalid(f'{building.id}/{segment.path}', 'floor', 'pavimento ausente', 'Crie o pavimento primeiro')
        if not segment.stair or segment.edited:
            _wall(plan, segment, floors, ceilings, crossings.get(segment.floor, ()))
            continue
        # Conservar o armário da escada sem mudar a posição, os perfis ou os IDs existentes.
        left, right, first, last = plan.stairs
        level = segment.floor * 3
        side = segment.path == 'stairs/side'
        x0, x1 = (left-.1, left) if side else (left, right)
        z0, z1 = ((first, last) if side else (first-.1, first) if level else (last-.1, last))
        core = dict(center=[(x0+x1)/2, (level+(level+_HEIGHT))/2, (z0+z1)/2],
                    size=[x1-x0, (level+_HEIGHT)-level, z1-z0], material='sage', solid=True, wallCore=True)
        parts = [core]
        if side:
            parts.append(dict(center=[((left-.12)+left)/2, .07, (first+last)/2],
                              size=[left-(left-.12), .14, last-first], material='skirting', solid=False))
        x, z = (x0+x1)/2, (z0+z1)/2
        finish = next((room['trim'] for room in data['rooms'].values() if room.get('floor', 0) == segment.floor
                       and 'trim' in room and room['rect'][0] < x < room['rect'][2]
                       and room['rect'][1] < z < room['rect'][3]), None)
        if finish:
            # Só a face do cômodo leva o acabamento; a outra fica atrás dos degraus.
            upper = level > 0
            wall = (_Wall(x0, 0, 0, 1, z0, z1, 'sage', level, corner_trim=False) if side else
                    _Wall(0, z1, 1, 0, x0 if upper else x0-.12, x1, 'sage', level))
            _room_trim(parts, wall, None, (None, (finish, (0, 0))) if upper else ((finish, (0, 0)), None), 0,
                       'none' if side else 'wall')
            if side:
                # Montante na ponta livre, ao pé da escada.
                wall.box(parts, z0-.02, z0+.05, 0, _HEIGHT, -.126, .026, 'frame_walnut')
            for part in parts:
                part.setdefault('solid', False)
        supports = partitions.contacts(floors, [core], level, 0)
        plan.boxes.extend(parts)
        building.part(segment.path, 'wall', [s.rooms[0] for s in supports], parts, [s.id for s in supports], 'wood',
                      **partitions.wall_components(segment, bearing=False, thickness=.1, height=_HEIGHT,
                                                   center=sum(p[1 if side else 0] for p in (segment.a, segment.b))/2))
    partitions.members(data, plan, floors, ceilings)
    for segment in segments:
        if 'entrySwitchClearance' not in segment.settings:
            continue
        path = f'{building.id}/{segment.path}'
        opening = building.entities[path+'/door'].components['opening']
        x, _, z = opening['center']
        cut = bounds(dict(center=(x, _DOOR_HEAD/2, z),
                          size=(building.entities[path].components['gapWidth'], _DOOR_HEAD, opening['size'][2])))
        for pillar in building.entities.values():
            if pillar.kind == 'pillar' and any(intersects(cut, bounds(box)) for box in pillar.boxes):
                raise Invalid(path, 'opening', f'vão corta o pilar {pillar.id}',
                              'Desloque ou reduza o vão, mantendo o apoio')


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
    initial = data.get('stairs')
    plan = Plan(building, vector(initial, identifier, 'stairs', 4) if initial is not None else None)
    plan.facade = FACADE + key(data.get('facade', 'limewash'), identifier, 'facade')
    boxes = plan.boxes
    flights = {} if plan.stairs is None else {0: plan.stairs}
    extra = data.get('extraStairs', [])
    if not isinstance(extra, list):
        raise Invalid(identifier, 'extraStairs', 'lista de lances inválida', 'Use uma lista de lances por pavimento')
    for entry in extra:
        floor = entry.get('floor') if isinstance(entry, dict) else None
        if type(floor) is not int or not 1 <= floor <= 3 or floor in flights:
            raise Invalid(identifier, 'extraStairs.floor', 'pavimento inválido ou repetido',
                          'Use no máximo um lance por pavimento inferior entre 1 e 3')
        left, first, right, last = vector(entry.get('rect'), f'{identifier}/stairs/{floor}', 'rect', 4)
        flights[floor] = [left, right, first, last]

    def stair_path(floor):
        return 'stairs' if not floor else f'stairs/{floor}'

    for floor, (left, right, first, last) in flights.items():
        if right-left < .65 or last-first < 3:
            raise Invalid(f'{identifier}/{stair_path(floor)}', 'rect', 'escada pequena',
                          'Use largura mínima de 0,65 m e comprimento de 3 m')

    def box(x0, x1, y0, y1, z0, z1, material, solid=False):
        boxes.append({'center': [(x0+x1)/2, (y0+y1)/2, (z0+z1)/2],
                      'size': [x1-x0, y1-y0, z1-z0], 'material': material, 'solid': solid})

    edges = defaultdict(list)
    slabs = defaultdict(list)
    stair_rooms = defaultdict(list)
    coverage = defaultdict(float)
    floors = set()
    rooms = data['rooms']
    for name, room in rooms.items():
        local = key(room.get('id'), identifier, 'rooms.id')
        path = f'room/{local}'
        owner = f'{identifier}/{path}'
        if room.get('destructible', True) is not True:
            raise Invalid(owner, 'destructible', 'cômodo imune a dano', 'Remova a exceção do cômodo')
        x0, z0, x1, z1 = vector(room['rect'], owner, 'rect', 4)
        floor = room.get('floor', 0)
        if type(floor) is not int or not 0 <= floor <= 4 or x1-x0 < .65 or z1-z0 < .65:
            raise Invalid(owner, 'rect', 'pavimento ou retângulo inválido',
                          'Use pavimento de 0 a 4 e lados de pelo menos 0,65 m')
        floors.add(floor)
        floor_core, ceiling_core = room.get('floorCore', 'concrete'), room.get('ceilingCore', 'concrete')
        for field, core in (('floorCore', floor_core), ('ceilingCore', ceiling_core)):
            if core not in ('wood', 'concrete', 'metal'):
                raise Invalid(owner, field, 'núcleo inválido', 'Use wood, concrete ou metal')
        flooring = key(room.get('flooring', 'parquet'), owner, 'flooring')
        ceiling_finish = key(room.get('ceiling', 'limewash'), owner, 'ceiling')
        for field, material in room.get('trim', {}).items():
            if field not in ('dado', 'band'):
                raise Invalid(owner, 'trim', f'acabamento desconhecido: {field}', 'Use dado ou band')
            key(material, owner, 'trim.'+field)
        rid = building.add(path, 'room', name=name, rect=room['rect'], floor=floor,
                           floorCore=floor_core, ceilingCore=ceiling_core, flooring=flooring, ceiling=ceiling_finish)
        for lower in (floor-1, floor):
            if lower not in flights:
                continue
            left, right, first, last = flights[lower]
            dx = min(x1, right) - max(x0, left)
            dz = min(z1, last) - max(z0, first)
            if dx > 0 and dz > 0:
                coverage[lower, floor] += dx*dz
                stair_rooms[lower, floor].append(rid)
        y = floor * 3
        for other, a, b, c, d, h in plan.zones:
            if h == y and max(a, x0) < min(c, x1) and max(b, z0) < min(d, z1):
                raise Invalid(rid, 'rect', f'sobreposição com {other}', 'Separe os retângulos no mesmo pavimento')
        plan.zones.append((name, x0, z0, x1, z1, y))
        for side, line, a, b in [('north', z0, x0, x1), ('south', z1, x0, x1),
                                ('west', x0, z0, z1), ('east', x1, z0, z1)]:
            settings = room.get(side, {})
            for opening in settings.keys() & {'window', 'door', 'arch', 'switch', 'outlet'}:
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
            if 'bevel' in item:
                bevel = number(item['bevel'], rid, 'boxes.bevel')
                if not 0 <= bevel <= .05:
                    raise Invalid(rid, 'boxes.bevel', 'chanfro fora da faixa', 'Use de 0 a 0.05 m')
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
            material = ceiling_finish if ceiling else flooring
            opening = flights.get(floor if ceiling else floor-1)
            if opening is not None:
                left, right, first, last = opening
            if opening is None or x1 <= left or right <= x0 or z1 <= first or last <= z0:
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
                                 ceiling_core if ceiling else floor_core, thickness=high-low, floor=floor)
            slabs[floor, kind].append(building.entities[slab])

    if not floors or floors != set(range(max(floors)+1)):
        raise Invalid(identifier, 'rooms.floor', 'sequência de pavimentos incompleta', 'Comece no térreo e não pule pavimentos')
    x0, z0, x1, z1, top = plan.light_limits()
    if max(x1-x0, z1-z0, top) > 16:
        raise Invalid(identifier, 'rooms.rect', 'grade de luz excede 16 m por eixo',
                      'Use retângulos cuja projeção total caiba em 15,92 m por eixo horizontal')
    for floor, (left, right, first, last) in flights.items():
        if not all(isclose(coverage[floor, level], (right-left)*(last-first)) for level in (floor, floor+1)):
            raise Invalid(f'{identifier}/{stair_path(floor)}', 'rect', 'escada fora da planta',
                          'Cubra o vão nos dois pavimentos')
    _partitions(plan, edges, data)

    # A laje de cima encosta no teto inferior e pode também pousar diretamente
    # sobre membros cuja altura alcança sua face inferior. Não conte divisórias.
    framing = defaultdict(list)
    for entity in building.entities.values():
        if entity.kind in ('pillar', 'beam') or (entity.kind == 'wall' and entity.components['bearing']):
            for piece in entity.boxes:
                if entity.kind == 'wall' and not piece.get('wallCore'):
                    continue
                framing[entity.components['floor']].append((entity.id, bounds(piece)))
    for floor in sorted(floors - {0}):
        underneath = [(entity.id, bounds(piece)) for entity in slabs[floor-1, 'ceiling'] for piece in entity.boxes]
        underneath.extend(framing[floor-1])
        for upper in slabs[floor, 'floor']:
            pieces = [bounds(piece) for piece in upper.boxes]
            support = upper.components['supports']
            for parent, aabb in underneath:
                if parent not in support and any(
                    aabb[1][0] < piece[1][0] <= aabb[1][1] + 1e-6 and intersects(aabb, piece, (0, 2))
                    for piece in pieces
                ):
                    support.append(parent)
    if len(plan.doors) > 30:
        raise ValueError('mais de 30 portas articuladas')
    if plan.stairs is not None:
        left, right, first, last = plan.stairs
        begin = len(boxes)
        box(left-.085, left, 3, 3.10, first, last, 'frame_walnut', True)
        box(left-.095, left+.005, 3.95, 4.025, first, last, 'frame_walnut')
        for i in range(33):
            z = first + .04 + i*(last-first-.08)/32
            w = .038 if i % 8 == 0 else .016
            box(left-.042-w, left-.042+w, 3.10, 3.95, z-w, z+w, 'bead')
        owners = stair_rooms[0, 1]
        building.part('stairs/rail', 'rail', owners, boxes[begin:], [r+'/floor' for r in owners], 'wood')
    for floor, rect in sorted(flights.items()):
        left, right, first, last = rect
        y = floor * 3
        begin = len(boxes)
        # Dezoito espelhos em +Z; o último degrau encontra a laje superior.
        for i in range(18):
            a, b = first+(last-first)*i/18, first+(last-first)*(i+1)/18
            top = y+3*(i+1)/18
            box(left, right, y, top-.04, a, b, 'skirting')
            box(left, right, top-.04, top, a-.018, b, 'frame_walnut')
            box(left+.035, right-.035, top-.033, top-.024, a-.020, a-.018, 'brass')
        lower, upper = stair_rooms[floor, floor], stair_rooms[floor, floor+1]
        footprint = ((left, right), (y, y+3), (first, last))
        supports = [r+'/floor' for r in lower if any(intersects(bounds(piece), footprint, (0, 2))
                    for piece in building.entities[r+'/floor'].boxes)]
        building.part(stair_path(floor), 'stairs', lower+upper, boxes[begin:], supports, 'wood',
                      rect=rect, floor=floor,
                      opening=dict(center=[(left+right)/2, y+(_HEIGHT+3)/2, (first+last)/2],
                                   size=[right-left, 3-_HEIGHT, last-first]))
    plan.outlines = grounds.outlines(plan.zones)
    if not grounds.fits(plan.outlines):
        raise Invalid(identifier, 'rooms.rect', 'cômodo fora do terreno',
                      'Deixe meio metro livre até os muros: X de {} a {} m e Z de {} a {} m'.format(*grounds.ROOMS))
    lot, outdoor_assets = grounds.build(plan.outlines, plan.entrances, plan.facade)
    plan.assets.extend(outdoor_assets)
    boxes.extend(lot)
    for item in lot:
        if 'part' in item:
            kind = item['part'].split('/')[0]
            building.part(item['part'], kind, [], [item], [base], 'metal' if kind == 'gate' else 'concrete')
    building.add('grounds/fixtures', 'fixtures', boxes=[b for b in lot if 'part' not in b], collider='fixed')
    lights = data.get('lights', [])
    if lamp is not None and f"{identifier}/{lamp['mount']}" not in building.entities:
        lamp = None  # Casa sem o móvel do abajur.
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
    if data.get('impacts'):
        import damage
        damage.apply(plan, data['impacts'])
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
        import project

        path = Path(sys.argv[1]) if len(sys.argv) > 1 else project.PLAN
        plan = load(path)
        for name, x0, z0, x1, z1, y in plan.zones:
            print(f'{y//3}  {name}: {x1-x0:.2f} × {z1-z0:.2f} m')
        print(f'{len(plan.zones)} setores, {len(plan.doors)} portas, {len(plan.panes)} janelas, '
              f'{len(plan.lights)} luzes fixas, {len(plan.assets)} instâncias')
    except (OSError, ValueError, KeyError, TypeError) as error:
        sys.exit(f'Planta inválida: {error}')
