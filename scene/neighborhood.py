"""Monta as residências jogáveis e o cenário no mesmo pacote VIG9."""
from collections import defaultdict
from copy import deepcopy
from dataclasses import replace
from itertools import combinations
from pathlib import Path
import struct

import acoustics
import bake
import construction
import editing
import fracture
import grounds
import house
import models
import stage
import studio
from structure import Building, Invalid


_DETAIL = 4
_TERRAIN_MARGIN = 12.
_GATE_HINGE = 3.10, grounds._STREET+.09


def _point(point, offset):
    return [p + d for p, d in zip(point, offset)]


def _rect(rect, offset):
    x, _, z = offset
    x0, z0, x1, z1 = rect
    return x0+x, z0+z, x1+x, z1+z


def _wall(wall, offset):
    x, y, z = offset
    # u e d continuam locais ao perfil; só a origem muda de referencial.
    return replace(wall, x=wall.x+x, floor=wall.floor+y, z=wall.z+z)


def _open_gate(x, z):
    a, b = _GATE_HINGE
    return a-(z-b), b+(x-a)


def _world(plan, offset, door_base):
    x, y, z = offset
    moved = set()

    def box_world(box):
        if id(box) in moved:
            return
        moved.add(id(box))
        if box.get('part') == 'gate/front':
            # Mesmo quarto de volta da serralheria em place_lot, sem um mover extra.
            cx, cy, cz = box['center']
            w, h, d = box['size']
            a, b = _open_gate(cx, cz)
            box['center'] = [a, cy, b]
            box['size'] = [d, h, w]
        box['center'] = _point(box['center'], offset)
        if 'motion' in box:
            box['motion'] += door_base
        if 'footprint' in box:
            cx, cz, u, v, a, b, low, high = box['footprint']
            box['footprint'] = cx+x, cz+z, u, v, a, b, low+y, high+y

    for box in plan.boxes:
        box_world(box)
    for boxes in plan.attachments.values():
        for box in boxes:
            box_world(box)
    for entity in plan.building.entities.values():
        fields = entity.components
        if 'position' in fields and entity.kind != 'building':
            fields['position'] = _point(fields['position'], offset)
        for end in ('a', 'b'):
            if end in fields:
                a, b = fields[end]
                fields[end] = a+x, b+z
        if 'opening' in fields:
            opening = fields['opening']
            fields['opening'] = dict(opening, center=_point(opening['center'], offset))
        if entity.kind == 'stairs':
            left, right, first, last = fields['rect']
            fields['rect'] = left+x, right+x, first+z, last+z
            fields['feet'] = 3*fields['floor'] + y
        elif 'rect' in fields:
            fields['rect'] = _rect(fields['rect'], offset)
        for box in entity.boxes:
            box_world(box)
    for asset in plan.assets:
        asset['position'] = _point(asset['position'], offset)
    plan.doors = [replace(door, wall=_wall(door.wall, offset)) for door in plan.doors]
    plan.panes = [(_point(center, offset), horizontal, vertical) for center, horizontal, vertical in plan.panes]
    plan.curtains = [(_wall(wall, offset), u) for wall, u in plan.curtains]
    if plan.stairs is not None:
        left, right, first, last = plan.stairs
        plan.stairs = left+x, right+x, first+z, last+z


def _homes(doc):
    return [key for key, building in doc.buildings.items()
            if building.entities[key].components['classification'] == 'playable']


def _playable(doc, primary):
    """Casas jogáveis na ordem das peças no pacote: a primária, se houver, vai à frente."""
    keys = _homes(doc)
    if primary is not None:
        if primary not in keys:
            raise Invalid(primary, 'classification', 'casa primária jogável ausente',
                          f'Declare {primary} com uma planta jogável')
        keys.remove(primary)
        keys.insert(0, primary)
    for key in keys:
        if doc.buildings[key].entities[key].components['position'][1] != 0:
            raise Invalid(key, 'position', 'casa jogável fora do nível da rua',
                          'Use Y = 0 para que a grade de luz e a rua tenham a mesma origem vertical')
    return keys


def _capacity(plans, items):
    doors = sum(len(plan.doors) for plan in plans.values())
    if doors > 30:
        raise ValueError(f'O bairro tem {doors} portas articuladas; o máximo do pacote é 30')
    for kind, name, limit in (('light', 'luzes', 64), ('sound', 'sons', 32)):
        total = sum(item['kind'] == kind for item in items.values())
        if total > limit:
            raise ValueError(f'O bairro soma {total} {name} nas casas jogáveis; o máximo do pacote é {limit}')


def check(doc, items):
    """Recusa na edição o que o preparo do pacote recusaria depois."""
    homes = _playable(doc, None)
    plans = {key: construction.plan(doc, key, []) for key in homes}
    _capacity(plans, items)
    if homes:
        combined = _CombinedPlan(doc.buildings[homes[0]])
        for key, plan in plans.items():
            x, y, z = doc.buildings[key].entities[key].components['position']
            combined.zones.extend((name, a+x, b+z, c+x, d+z, floor+y) for name, a, b, c, d, floor in plan.zones)
        bake.light_grid(combined)
    lots = {key: _lot(doc.buildings[key].entities[key].components['position']) for key in homes}
    for a, b in combinations(lots, 2):
        if _overlaps(lots[a], lots[b]):
            raise Invalid(b, 'position', f'terreno sobre o de {a}', 'Afaste os terrenos das casas')
    scenery = {key: _footprint(building) for key, building in doc.buildings.items() if key not in lots}
    _, road, sidewalk = _street(lots.values(), scenery.values())
    for key, rect in scenery.items():
        if _overlaps(rect, road) or _overlaps(rect, sidewalk):
            raise Invalid(key, 'position', 'construção sobre a rua', 'Deixe livres a pista e a calçada')


def _overlaps(a, b):
    return a[0] < b[2] and b[0] < a[2] and a[1] < b[3] and b[1] < a[3]


def _street(lots, volumes):
    """Limites do terreno, da pista e da calçada, alinhados ao lote (sem lotes, à construção) mais à frente."""
    left, front, right, back = zip(*lots, *volumes)
    margin = _TERRAIN_MARGIN
    outer = min(left)-margin, min(front)-margin, max(right)+margin, max(back)+margin
    street = min(rect[1] for rect in lots or volumes)
    return outer, (outer[0], street-5.6, outer[2], street-1.2), (outer[0], street-1.2, outer[2], street)


def _lot(position):
    return _rect((grounds._LOT_LEFT, grounds._STREET, grounds._LOT_RIGHT, grounds._BACK), position)


def _footprint(building):
    root = building.entities[building.id]
    x, _, z = root.components['position']
    w, _, d = root.boxes[0]['size']
    return x-w/2, z-d/2, x+w/2, z+d/2


def ground(doc):
    """Retângulo externo do terreno (x0, z0, x1, z1), do bairro ou da planta isolada."""
    if not doc.neighborhood:
        return _street([_lot((0, 0, 0))], [])[0]
    lots, volumes = [], []
    for key, building in doc.buildings.items():
        root = building.entities[key].components
        if root['classification'] == 'playable':
            lots.append(_lot(root['position']))
        else:
            volumes.append(_footprint(building))
    return _street(lots, volumes)[0]


def volumes(doc):
    """Caixas sólidas do cenário, em coordenadas do bairro e na ordem do arquivo."""
    return [dict(box, center=_point(box['center'], building.entities[key].components['position']))
            for key, building in doc.buildings.items()
            if building.entities[key].components['classification'] == 'scenery'
            for box in building.entities[key].boxes]


def sheet(doc):
    """Planta do bairro para o editor: lotes, cômodos do térreo, pista, calçada e terreno de uma casa na origem."""
    rows, lots, volumes = [], [], []
    for key, building in doc.buildings.items():
        root = building.entities[key]
        playable = root.components['classification'] == 'playable'
        position = root.components['position']
        row = dict(id=key, playable=playable, position=[position[0], position[2]])
        if playable:
            rooms = [e.components for e in building.entities.values() if e.kind == 'room']
            rect = _lot(position)
            lots.append(rect)
            row.update(plan=root.components['resource'], floors=1+max(room['floor'] for room in rooms),
                       rooms=[_rect(room['rect'], position) for room in rooms if room['floor'] == 0])
        else:
            rect = _footprint(building)
            volumes.append(rect)
            row['size'] = root.boxes[0]['size']
        rows.append(dict(row, rect=rect))
    _, road, sidewalk = _street(lots, volumes)
    return dict(lots=rows, road=road, sidewalk=sidewalk, terrain=_lot((0, 0, 0)))


def houses(doc, primary):
    """Plantas inteiras em coordenadas do bairro, na ordem do pacote, e a identidade do conjunto.

    Sem primária, todas as casas entram na ordem do arquivo; pode não haver nenhuma."""
    plans, layouts, doors = {}, {}, 0
    for key in _playable(doc, primary):
        plan = construction.plan(doc, key, [])
        layouts[key] = house.layout(plan.building)
        _world(plan, plan.building.entities[key].components['position'], doors)
        plans[key] = plan
        doors += len(plan.doors)
    return plans, bake.digest(list(layouts.items()))


def _subtract(rect, cut):
    x0, z0, x1, z1 = rect
    a, b, c, d = max(x0, cut[0]), max(z0, cut[1]), min(x1, cut[2]), min(z1, cut[3])
    if a >= c or b >= d:
        yield rect
        return
    for part in ((x0, z0, a, z1), (c, z0, x1, z1), (a, z0, c, b), (a, d, c, z1)):
        if part[0] < part[2] and part[1] < part[3]:
            yield part


def _cut(rect, masks):
    pieces = [rect]
    for mask in masks:
        pieces = [rest for part in pieces for rest in _subtract(part, mask)]
    return pieces


def _mesh(surface, make_mesh, layer):
    return make_mesh(surface.positions, surface.normals, surface.uv, layer, surface.ao, surface.faces)


def _scenery(building, road_z, variant):
    root = building.entities[building.id]
    x, y, z = root.components['position']
    w, h, d = root.boxes[0]['size']
    west, east, north, south = x-w/2, x+w/2, z-d/2, z+d/2
    base, detail = defaultdict(grounds._Surface), defaultdict(grounds._Surface)
    wall = 'limewash' if variant % 3 != 1 else 'sage'
    plaster, clay, iron = grounds._CONCRETE, grounds._CLAY, grounds._IRON
    top = y+h
    base[wall].block(west, east, y, top, north, south, .94)
    skirt = min(.34, h*.13)
    base[plaster].block(west-.06, east+.06, y-.025, y+skirt, north-.06, south+.06, .85)
    base[clay].block(west-.25, east+.25, top-.09, top+.06, north-.25, south+.25, .91)
    # Águas largas em cerâmica, com oitões sólidos; nenhum interior é gerado.
    xm, xp, zm, zp = west-.31, east+.31, north-.31, south+.31
    eave, ridge = top+.059, top+.059+min(w, d)*(.12+.035*(variant % 3))
    a, b, c, e = (xm, eave, zm), (xp, eave, zm), (xm, eave, zp), (xp, eave, zp)
    p, q = (xm, ridge, z), (xp, ridge, z)
    base[clay].polygon((a, p, q, b), .96)
    base[clay].polygon((p, c, e, q), .89)
    base[wall].polygon((a, c, p), .89)
    base[wall].polygon((b, q, e), .89)

    def facade(along, start, length, line, side, entrance):
        def panel(group, material, u, v, width, height, inset, depth, ao=1.):
            u0, u1 = start+u-width/2, start+u+width/2
            lo, hi = sorted((line + side*inset, line + side*(inset+depth)))
            coords = (u0, u1, y+v, y+v+height, lo, hi) if along else (lo, hi, y+v, y+v+height, u0, u1)
            group[material].block(*coords, ao)

        stories = max(1, round(h/3))
        spacing = h/stories
        bays = max(1, round(length/3.15))
        pitch = length/bays
        v = min(2.13, spacing*.73)
        for level in range(stories):
            for bay in range(bays):
                u = (bay+.5)*pitch
                if entrance and not level and bay == bays//2:
                    width = min(1.19, pitch*.61)
                    panel(base, 'frame_recess', u, skirt*.27, width, v, .006, .065, .82)
                    panel(detail, 'frame_walnut', u, skirt*.27+v-.07, width+.16, .14, .065, .041)
                    panel(detail, 'brass', u+width*.29, v*.49, width*.09, .037, .073, .035)
                    continue
                sill, height = (level+.35)*spacing, spacing*.38
                width = min(pitch*.57, 1.48)
                panel(base, 'frame_recess', u, sill, width, height, .007, .068, .79)
                panel(detail, plaster, u, sill-.07, width+.23, .078, .054, .082)
                panel(detail, 'frame_walnut', u, sill, min(.068, width*.12), height, .07, .019)
                panel(detail, 'frame_walnut', u, sill+height*.62, width, min(.05, height*.12), .072, .02)
        panel(detail, iron, length/2, h-.16, length, .052, .056, .066, .89)

    facade(True, west, w, north, -1, road_z <= z)
    facade(True, west, w, south, 1, road_z > z)
    facade(False, north, d, west, -1, False)
    facade(False, north, d, east, 1, False)
    for flags, group in ((0, base), (_DETAIL, detail)):
        for material, surface in group.items():
            yield material, surface, flags


class _CombinedPlan(house.Plan):
    light_grid_max = (256, 64, 64)
    outdoors = None

    def light_limits(self):
        # Sem cômodos, a grade guarda a luz ao ar livre: quem está fora dela usa a borda.
        return super().light_limits() if self.zones else self.outdoors


class _Neighborhood:
    def __init__(self, source, impacts, primary):
        self.primary = primary
        self.doc = source if isinstance(source, editing.Document) else editing.Document(source, neighborhood=True)
        self.positions = {key: building.entities[key].components['position']
                          for key, building in self.doc.buildings.items()}
        playable = _playable(self.doc, primary)
        self.scenery = [building for key, building in self.doc.buildings.items() if key not in playable]
        self.hits = defaultdict(list)
        if not isinstance(impacts, (list, tuple)):
            raise ValueError('Informe uma sequência ordenada de impactos do bairro')
        for hit in impacts:
            target = hit.get('id') if isinstance(hit, dict) else None
            root, _, part = target.partition('/') if isinstance(target, str) else ('', '', '')
            if not part or root not in playable:
                raise Invalid(str(target), 'id', 'impacto fora de uma casa jogável', 'Use o ID completo da peça da casa')
            self.hits[root].append(hit)
        self.before = {key: construction.plan(self.doc, key, []) for key in playable}
        self.fragments = []
        self.layouts = {}
        self.lost_switches = set()
        self.studio = studio.contents(self.doc.data)
        self.entities = studio.validate(self.doc, self.studio)
        _capacity(self.before, self.entities)
        self.outer, self.road, self.sidewalk = _street(
            [_lot(self.positions[key]) for key in playable], [_footprint(building) for building in self.scenery])

    def viewpoint(self):
        """Câmera inicial sem casa: em pé no meio da pista, de frente para as construções."""
        x = (self.road[0]+self.road[2])/2
        return [x, 1.7, (self.road[1]+self.road[3])/2], [x, 1.7, self.sidewalk[3]+6]

    def compose(self, layer_names, procedural_index):
        # Registre a planta sem dano no mesmo atlas que renderiza a geometria final.
        # Até uma camada inteiramente arrancada segue com seu rótulo e índice reais.
        for plan in self.before.values():
            for box in plan.boxes:
                procedural_index(box['material'])
            for boxes in plan.attachments.values():
                for box in boxes:
                    procedural_index(box['material'])
        index = dict(layers=layer_names)
        # Sem primária, o prédio que reúne as peças não é nenhuma casa do bairro.
        combined = _CombinedPlan(Building('bairro', 'playable', (0, 0, 0)) if self.primary is None else
                                 Building(self.primary, 'playable', self.positions[self.primary]))
        x, _, z = self.viewpoint()[0]
        combined.outdoors = x-2, z-2, x+2, z+2, 3.
        for key, before in self.before.items():
            offset = self.positions[key]
            if self.hits[key]:
                after = construction.plan(self.doc, key, self.hits[key])
                for part in fracture.fracture(before, after, index)['fragments']:
                    for box in part['boxes']:
                        box['center'] = _point(box['center'], offset)
                    self.fragments.append(part)
                self.lost_switches.update(e.id for e in after.building.entities.values()
                                          if e.kind == 'switch' and not e.boxes)
            else:
                after = before
            self.layouts[key] = house.layout(after.building)
            names = {e.components['name']: f'{key}/{e.id.rsplit("/", 1)[-1]}'
                     for e in after.building.entities.values() if e.kind == 'room'}
            _world(after, offset, len(combined.doors))
            combined.building.entities.update(after.building.entities)
            x, y, z = offset
            combined.zones.extend((names[name], a+x, b+z, c+x, d+z, floor+y)
                                  for name, a, b, c, d, floor in after.zones)
            for attr in ('boxes', 'doors', 'panes', 'curtains', 'lights', 'assets'):
                getattr(combined, attr).extend(getattr(after, attr))
            combined.attachments.update(after.attachments)
            if key == self.primary:
                combined.stairs = after.stairs
                combined.entrances = after.entrances
            elif lamp := after.building.entities.get(key+'/light/abajur'):
                combined.lights.append(lamp.components)
        return combined

    def volumes(self):
        return volumes(self.doc)

    def lots(self):
        # As entradas e os níveis em Plan.zones continuam locais à geometria do lote.
        for key, plan in self.before.items():
            yield self.positions[key], plan.entrances, max(zone[-1] for zone in plan.zones)-3

    def place_lot(self, meshes, offset, iron_layer):
        for mesh in meshes:
            vertices = mesh.vertices
            if len(vertices) and vertices[0, 8] == iron_layer:
                # A serralheria de grounds é agrupada; só a folha está no vão
                # entre pilares, na faixa do alinhamento frontal do terreno.
                x, y, z = vertices[:, :3].T
                gate = ((3.08 <= x) & (x <= 4.98) & (y <= 1.34) &
                        (grounds._STREET+.05 <= z) & (z <= grounds._STREET+.25))
                x[gate], z[gate] = _open_gate(x[gate], z[gate])
                vertices[gate, 3], vertices[gate, 5] = -vertices[gate, 5], vertices[gate, 3]
            if any(offset):
                vertices[:, :3] += offset

    def terrain(self, make_mesh, procedural_index):
        lots = [_lot(self.positions[key]) for key in self.before]
        outer, road, sidewalk = self.outer, self.road, self.sidewalk
        road_z = sidewalk[3]-3.
        terrain = defaultdict(grounds._Surface)
        for material, area, masks, y in (
                (grounds._EARTH, outer, (*lots, road, sidewalk), -.016),
                (grounds._EARTH, road, lots, -.028),
                (grounds._CONCRETE, sidewalk, lots, 0.)):
            for x0, z0, x1, z1 in _cut(area, masks):
                grounds._ground(terrain[material], x0, x1, z0, z1, y=y, ao=.94)
        for material, surface in terrain.items():
            yield _mesh(surface, make_mesh, procedural_index(material)), 0
        for variant, building in enumerate(self.scenery):
            for material, surface, flags in _scenery(building, road_z, variant):
                yield _mesh(surface, make_mesh, procedural_index(material)), flags

    def write_studio(self, output, index):
        data, payload, _ = table(self.doc, self.studio, self.entities, index, self.primary,
                                 fragments=self.fragments, lost=self.lost_switches)
        with bake.staged(output) as file:
            file.write(stage.block(data))
            file.write(struct.pack('<I', len(payload)))
            file.write(payload)
            bake.replace(file, output)


def table(doc, d, entities, index, primary=None, previous=None, *, ready=True, fragments=(), lost=()):
    """Tabela do Studio do bairro inteiro, em coordenadas de mundo: (dados, modelos, chave dos modelos).

    Como em `stage.prepare`, `d` e `entities` podem ser de um rascunho, e a chave devolvida, passada em
    `previous`, evita reempacotar os mesmos modelos. `index` é o do pacote preparado com a mesma primária."""
    if ready:
        studio.validate_finishes(doc, d, entities, layers=index['layers'])
    positions = {key: building.entities[key].components['position'] for key, building in doc.buildings.items()}
    world = {}
    for name, entity in entities.items():
        if name in lost:
            continue
        root = name.partition('/')[0]
        item = dict(entity, position=_point(entity['position'], positions[root]))
        if item.get('role') in ('table', 'chair', 'rug', 'radiogram') and root != primary:
            item['role'] = None
        if item['kind'] == 'asset' and name in d['bindings'] and name not in d['instances']:
            path = bake.ASSET_DIR / item['resource']
            center, half = editing._shape(item['resource'], path.stat().st_mtime_ns)
            item.update(center=center.tolist(), half=half.tolist())
        if name in d['instances']:
            item['sound'] = acoustics.instance(d, name)
        world[name] = item
    instances = {name: dict(item, position=world[name]['position']) for name, item in d['instances'].items()}
    # O empacotador precisa de um único prefixo para indexar os recursos.
    # Os IDs reais permanecem no Studio; modelos e texturas são deduplicados juntos.
    pack = dict(d, instances={f'district/instance/{i}': item for i, item in enumerate(instances.values())})
    key = stage.model_key(pack, 'district')
    if previous and previous[0] == key:
        names, payload = previous[1], b''
    else:
        names, payload = models.pack(doc.path, pack, 'district')
    finishes = deepcopy(d.get('finishes', {}))
    for owner, item in finishes.items():
        for control in (*item.get('decals', ()), *item.get('lights', {}).values()):
            if 'position' in control:
                control['position'] = _point(control['position'], positions[owner])
        if owner != primary:
            # O motor só lê os acabamentos da primária; nas outras casas, o ajuste vai na própria luz.
            for name, light in item.get('lights', {}).items():
                if name in world:
                    world[name].update(light)
    removed = [[obj['batch'], obj['count'], obj['body'], obj['bodies']] for obj in index['objects']
               if obj['path'] in d.get('removed', {})]
    if 'absent' in index:
        removed.append([0, 0, *index['absent']])
    bindings = {name: graph for name, graph in d['bindings'].items() if name in world}
    npcs = {name: dict(npc, position=world[name]['position']) for name, npc in d.get('npcs', {}).items()}
    root = primary or ''
    data = dict(entities=world, names=names, removed=removed, layers=index['layers'],
                lamps=index['lamps'], root=root, sound=acoustics.resolve(d, index, root),
                devices=stage.devices(d, world), fragments=list(fragments),
                studio=dict(instances=instances, graphs=d['graphs'], bindings=bindings, finishes=finishes,
                            npcs=npcs))
    return data, payload, (key, names)


def build(source, impacts, output, library, primary='A'):
    """Prepara o VIG9, seu índice, o Studio e o relatório isolado do bairro.

    `source` é o arquivo do bairro ou um `editing.Document` já montado, com rascunho por exemplo.
    A casa primária dá a câmera inicial, o abajur, os objetos interativos, a picape e os acabamentos.
    Com `primary=None` o pacote é a área do bairro: as casas, se houver, são todas secundárias."""
    neighborhood = _Neighborhood(source, impacts, primary)
    output, library = Path(output), Path(library)
    output.parent.mkdir(parents=True, exist_ok=True)
    scene = house.read_json(bake.SCENE_DIR / 'scene.json')
    if primary is None:
        scene['camera'], scene['target'] = neighborhood.viewpoint()
    else:
        for field in ('camera', 'target'):
            scene[field] = _point(scene[field], neighborhood.positions[primary])
    report = bake.bake(scene, neighborhood, library, output, removed=neighborhood.studio.get('removed', {}),
                       report_path=output.with_suffix('.report.json'))
    neighborhood.write_studio(output.with_suffix('.studio'), house.read_json(output.with_suffix('.edit.json')))
    return report
