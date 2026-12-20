"""Compila retângulos medidos pelos eixos das paredes, em metros."""
from collections import defaultdict
from dataclasses import dataclass, field
import json
from pathlib import Path
import sys

from architecture import (_Wall, _Door, _door, _window, _wall_finish, _electrical,
                          _HEIGHT, _WINDOW_WIDTH, _SILL, _WINDOW_HEAD)


@dataclass
class Plan:
    stairs: list
    lights: list
    zones: list = field(default_factory=list)
    boxes: list = field(default_factory=list)
    assets: list = field(default_factory=list)
    doors: list = field(default_factory=list)
    panes: list = field(default_factory=list)
    curtains: list = field(default_factory=list)
    entrances: list = field(default_factory=list)


def _wall(plan, owner, side, line, lo, hi, level, settings, exterior):
    if settings.get('open'):
        return
    ux, uz = {'north': (1, 0), 'east': (0, 1), 'south': (-1, 0), 'west': (0, -1)}[side]
    sign = ux or uz
    start, end = (lo, hi) if sign > 0 else (-hi, -lo)
    # Os perfis terminam nas faces internas. A alvenaria em X fecha os cantos.
    wall = _Wall(line - uz*.05 if uz else 0, line + ux*.05 if ux else 0, ux, uz,
                 start+.05, end-.05, settings.get('material', 'limewash' if ux else 'sage'), level)
    out = plan.boxes
    door = center = None
    openings = settings.keys() & {'window', 'door', 'arch'}
    if len(openings) > 1:
        raise ValueError(f'{owner}/{side}: mais de um vão no mesmo trecho')
    if openings:
        kind = next(iter(openings))
        u = sign * settings[kind]
        width = _WINDOW_WIDTH if kind == 'window' else settings.get('width', 1.15)
        a, b = u - width/2, u + width/2
        if width < .65 or a < wall.start+.08 or b > wall.end-.08:
            raise ValueError(f'{owner}/{side}: vão de {width} m não cabe entre {lo} e {hi}')
        if kind == 'window':
            center = u
            _window(out, wall, u)
            plan.panes.append((wall.point(u, (_SILL+_WINDOW_HEAD)/2, -.035),
                               (ux*width/2, 0, uz*width/2), (0, (_WINDOW_HEAD-_SILL)/2, 0)))
            if settings.get('curtains'):
                plan.curtains.append((wall, u))
        elif kind == 'door':
            door = _Door(wall, a, b, -1 if settings.get('reverse') else 1)
            plan.doors.append(door)
            _door(out, door, len(plan.doors))
            if exterior and ux and not level:
                plan.entrances.append((settings[kind], line - ux*.05, -ux))
        else:
            extension = .10 if ux else 0
            for left, right in ((wall.start-extension, a), (b, wall.end+extension)):
                wall.box(out, left, right, 0, _HEIGHT, -.10, 0, wall.plaster)
                out[-1]['solid'] = True
                wall.box(out, left, right, 0, .14, -.118, .018, 'skirting')
            wall.box(out, a, b, 2.2, _HEIGHT, -.10, 0, wall.plaster)
            for edge in (a, b):
                wall.box(out, edge-.047, edge+.047, 0, 2.2, -.126, .026, 'frame_walnut')
                out[-1]['solid'] = True
            wall.box(out, a-.047, b+.047, 2.2, 2.28, -.126, .026, 'frame_walnut')
            wall.box(out, a+.047, b-.047, 0, .007, -.14, .04, 'bead')
    else:
        overhang = .10 if ux else 0
        wall.box(out, wall.start-overhang, wall.end+overhang, 0, _HEIGHT, -.1, 0, wall.plaster)
        out[-1]['solid'] = True
        wall.box(out, wall.start, wall.end, 0, .14, -.10, .02, 'skirting')
    if settings.get('panels') and 'arch' not in openings:
        _wall_finish(out, wall, door, center)
    for key, y, depth in [('switch', 1.335, 0), ('outlet', .325, .012)]:
        if key in settings:
            _electrical(out, wall, sign*settings[key], y, depth, key == 'switch')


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
                raise ValueError(f'parede compartilhada declarada duas vezes: {authors}')
            _, _, name, side, _ = adjacent[0]
            name, side, cfg = authors[0] if authors else (name, side, {})
            _wall(plan, name, side, line, lo, hi, level, cfg, len(adjacent) == 1)


def build(data):
    plan = Plan(data['stairs'], data.get('lights', []))
    boxes = plan.boxes
    left, right, first, last = plan.stairs
    if right-left < .65 or last-first < 3:
        raise ValueError('escada: largura mínima 0,65 m e comprimento mínimo 3 m')

    def box(x0, x1, y0, y1, z0, z1, material, solid=False):
        boxes.append({'center': [(x0+x1)/2, (y0+y1)/2, (z0+z1)/2],
                      'size': [x1-x0, y1-y0, z1-z0], 'material': material, 'solid': solid})

    edges = defaultdict(list)
    rooms = data['rooms']
    for name, room in rooms.items():
        x0, z0, x1, z1 = room['rect']
        floor = room.get('floor', 0)
        if floor not in (0, 1) or x1-x0 < .65 or z1-z0 < .65:
            raise ValueError(f'{name}: pavimento ou retângulo inválido')
        y = floor * 3
        for other, a, b, c, d, h in plan.zones:
            if h == y and max(a, x0) < min(c, x1) and max(b, z0) < min(d, z1):
                raise ValueError(f'{name}: sobreposição com {other}')
        plan.zones.append((name, x0, z0, x1, z1, y))
        for side, line, a, b in [('north', z0, x0, x1), ('south', z1, x0, x1),
                                ('west', x0, z0, z1), ('east', x1, z0, z1)]:
            settings = room.get(side, {})
            for key in settings.keys() & {'window', 'door', 'arch'}:
                if not a < settings[key] < b:
                    raise ValueError(f'{name}/{side}: {key} fora da parede')
            edges[y, side in ('north', 'south'), line].append((a, b, name, side, room))
        for item in room.get('assets', []):
            x, height, z = item['position']
            plan.assets.append({**item, 'position': [x, y+height, z]})
        for item in room.get('boxes', []):
            x, height, z = item['center']
            boxes.append({**item, 'center': [x, y+height, z]})
        for ceiling in (False, True):
            low, high = (y+_HEIGHT, y+2.94) if ceiling else (y-(.06 if floor else .12), y)
            material = 'limewash' if ceiling else room.get('flooring', 'parquet')
            if ceiling == bool(floor) or x1 <= left or right <= x0 or z1 <= first or last <= z0:
                box(x0, x1, low, high, z0, z1, material)
                continue
            a, b = max(x0, left), min(x1, right)
            for xl, xr, zn, zs in ((x0, a, z0, z1), (b, x1, z0, z1),
                                   (a, b, z0, min(first,z1)), (a, b, max(last,z0), z1)):
                if xl < xr and zn < zs:
                    box(xl, xr, low, high, zn, zs, material)
    _partitions(plan, edges)
    if len(plan.doors) > 30:
        raise ValueError('mais de 30 portas articuladas')
    # Armário sobre o início da escada, fechado pelo lado do vão.
    box(left, right, 3, 5.84, first-.1, first, 'sage', True)
    box(left, right, 0, 2.84, last-.1, last, 'sage', True)
    box(left-.1, left, 0, 2.84, first, last, 'sage', True)
    box(left-.12, left, 0, .14, first, last, 'skirting')
    box(left-.085, left, 3, 3.10, first, last, 'frame_walnut', True)
    box(left-.095, left+.005, 3.95, 4.025, first, last, 'frame_walnut')
    for i in range(33):
        z = first + .04 + i*(last-first-.08)/32
        w = .038 if i % 8 == 0 else .016
        box(left-.042-w, left-.042+w, 3.10, 3.95, z-w, z+w, 'bead')
    # Dezoito espelhos; o patamar superior fica livre para virar à esquerda.
    for i in range(18):
        a, b = first+(last-first)*i/18, first+(last-first)*(i+1)/18
        top = 3*(i+1)/18
        box(left, right, 0, top-.04, a, b, 'skirting')
        box(left, right, top-.04, top, a-.018, b, 'frame_walnut')
        box(left+.035, right-.035, top-.033, top-.024, a-.020, a-.018, 'brass')
    return plan


def load(path):
    return build(json.loads(path.read_text(encoding='utf-8')))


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
