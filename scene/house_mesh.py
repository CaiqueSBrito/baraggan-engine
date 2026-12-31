"""Malha própria de cada casa jogável de um mundo aberto e de cada móvel dela.

`bake.bake` monta as casas pelo mesmo caminho de sempre e anota aqui de quem é cada malha; `Homes` as separa em
famílias SEC2 (domínio `sectors.HOUSE`) e gera os registros. `build` refaz uma casa só, com as camadas do
pacote carregado, e `occluders` dá as caixas que sombreiam o chão em volta delas."""
import copy
import math

import numpy as np

import atlas
import bake
import bar_cmd_space
import construction
import house
import house_index
import neighborhood
import sectors
import stage
import studio

# Arquitetura que uma planta vazia passa a pedir ao ganhar parede, porta, cômodo ou escada: já vai ao atlas.
RESERVED = ('limewash', 'facade_limewash', 'sage', 'parquet', 'skirting', 'bead', 'frame_walnut', 'frame_recess', 'frame_fillet',
            'brass', 'electrical_ivory')
PANE = 128  # Lote de vidraça, lido por glass.vert.
_GLASS_FAMILY = 11  # Byte 47 dos lotes translúcidos.


def streamed(site, world):
    """As casas saem do VG10? Num bairro de mundo ativo, sem impactos gravados no preparo."""
    return bool(world and world['enabled'] and not any(site.hits.values()))


def _local_doors(boxes):
    """`boxes` com as portas contadas a partir de 1: o número não depende das casas que vêm antes."""
    first = min((box['motion'] for box in boxes if 'motion' in box), default=1)
    return [dict(box, motion=box['motion']-first+1) if 'motion' in box else box for box in boxes]


class Homes:
    """De quem é cada malha que o preparo montou, casa a casa na ordem de `plan.compose`."""

    def __init__(self, site):
        self.site = site
        self.plans = site.plans
        self.box_owner = [key for key, plan in self.plans.items() for _ in plan.boxes]
        self.curtain_owner = [key for key, plan in self.plans.items() for _ in plan.curtains]
        self.boxes = {key: [] for key in self.plans}  # (malha, caixa)
        self.yard = {key: [] for key in self.plans}  # (malha, para dentro (x, z) ou None): lote, cortinas, picape.
        self.glass = {key: [] for key in self.plans}  # Vidraças fora de plan.panes: as da picape.
        self.rig = {}  # id(malha) -> byte de movimento da peça articulada do veículo.
        self.vehicle = None
        self.objects = {key: [] for key in self.plans}
        self.fixed = {key: [] for key in self.plans}  # Corpos parados fora da planta.
        self.furniture = set()  # ids das malhas de móvel: não gravam sombra, e por isso mudam sozinhas.
        self.clues = None

    def curtain(self, number, wall, meshes):
        inward = -wall.uz, wall.ux
        self.yard[self.curtain_owner[number]].extend((mesh, inward) for mesh in meshes)

    def furnish(self, key, *, parts, **item):
        """Um móvel da casa `key`: as malhas dele e o que o registro guarda."""
        self.furniture.update(map(id, parts))
        self.objects[key].append(dict(item, parts=parts))

    def shell(self, key, posts, removed):
        """Resumo de tudo o que muda a família da casa: enquanto for o mesmo, só os móveis se refazem.

        Só entra o que a casa sozinha também tem, para o preparo inteiro e `build` darem o mesmo resumo."""
        plan = self.plans[key]
        lights = list(plan.lights)
        if abajur := plan.building.entities.get(key+'/light/abajur'):
            lights.append(abajur.components)
        finishes = self.site.studio.get('finishes', {})
        return bake.digest(repr((
            plan.building.entities[key].components['position'], _local_doors(plan.boxes), plan.doors, plan.panes,
            plan.curtains, [(light, light.get('mount') in removed) for light in lights], plan.zones, plan.outlines,
            plan.entrances, plan.stairs, key == self.site.primary, sorted(self.site.concealed), posts,
            finishes.get(key), finishes.get(self.site.primary), self.vehicle if key == self.site.primary else None)))

    def changed(self, key, old, shell):
        """Caminhos dos móveis a refazer quando só eles mudaram desde o registro `old`; None pede a casa inteira."""
        if not old or old.get('shell') != shell:
            return None
        before = old['signatures']
        return {item['path'] for item in self.objects[key] if before.get(item['path']) != item['signature']}

    def mask(self, meshes, key, changed):
        """Vértices de `meshes`, na ordem delas, que são dos móveis `changed`."""
        wanted = {id(part) for item in self.objects[key] if item['path'] in changed for part in item['parts']}
        return np.repeat(np.array([id(mesh) in wanted for mesh in meshes], dtype=bool),
                         [len(mesh.vertices) for mesh in meshes])

    def slots(self, previous):
        """{casa: slot de movimento de cada porta}; quem já está em `previous` conserva os seus."""
        taken, result = dict(previous), {}
        for key, plan in self.plans.items():
            doors = stage.doors(plan.building)
            result[key] = house_index.door_slots(taken, key, doors)
            taken[key] = dict(doors=[dict(id=ident, slot=slot) for ident, slot in zip(doors, result[key])])
        return result

    def records(self, *, layers, materials, slots, removed, posts):
        """{casa: registro}, ainda sem os resumos das famílias. `slots` vem de `Homes.slots`."""
        rows = {}
        for key, plan in self.plans.items():
            primary = key == self.site.primary
            local = copy.copy(plan)
            local.boxes = _local_doors(plan.boxes)
            family = house_index.family_key(key)
            static = [[*family, i] for i in range(sum('motion' not in box for box in plan.boxes))]
            objects = [item['saved'] if 'saved' in item else dict(
                path=item['path'],
                family=None if item['path'] in removed or not any(p.indices.size for p in item['parts'])
                else list(house_index.family_key(item['path'])),
                shape=item['shape'], pose=item['pose'], bodies=item['bodies'], sounds=item['sounds'],
                lamp=item['lamp'], slot=item['slot'], count=len(item['parts']),
                vertices=sum(len(p.vertices) for p in item['parts'])) for item in self.objects[key]]
            row = house_index.record(
                local, key=key, layers=layers, slots=slots[key], layout=self.site.layouts[key], removed=removed,
                primary=primary, objects=objects, static=static,
                glazing=[[*family, len(static)+i] for i in range(len(plan.panes))],
                structure=bake.structure_data({key: plan}, layers, materials),
                fixed=self.fixed[key] if primary else (), clues=self.clues if primary else None)
            row['shell'] = self.shell(key, posts, removed)
            row['signatures'] = {item['path']: item['signature'] for item in self.objects[key]}
            rows[key] = row
        return rows

    def chunks(self, key, record, *, lit, leaves, flags, pages, changed=None, old=None):
        """Famílias SEC2 da casa `key`, gravando em `record['families']` o resumo de cada uma.

        `lit` leva id(malha) à vista dela já iluminada, `leaves` são as malhas de cada porta da casa, `flags` os
        sinalizadores de lote por id e `pages` as páginas 2K por camada. Com `changed`, só esses móveis são
        montados: os demais resumos vêm de `old`."""
        plan = self.plans[key]
        floor = plan.building.entities[key].components['position'][1]

        def emit(part, motion=0, extra=0, inward=None):
            mesh = lit[id(part)]
            if not mesh.indices.size:
                return None
            vertices = mesh.vertices.view(np.uint8)
            batch = flags.get(id(part), 0) | extra
            group = pages.get(int(mesh.vertices[0, 8]))
            if group and not batch >> 16:
                batch |= atlas.page_flags(group)
            if batch & (8 | PANE):
                vertices[:, 47] = _GLASS_FAMILY
            vertices[:, 55] = self.rig.get(id(part), motion)
            if inward is not None and mesh.vertices[0, 8] == 1:  # Só o linho da cortina balança.
                vertices[:, 55] = house_index.WIND_SLOT
                vertices[:, 52] = round(math.atan2(*inward) / (2*math.pi) * 256) % 256
                height = np.clip(np.rint((mesh.vertices[:, 1]-floor) * 1000), 0, 65535).astype(np.uint16)
                vertices[:, 53], vertices[:, 54] = height & 255, height >> 8
            return batch, mesh

        def family(ident, parts):
            chunk = sectors.Chunk(house_index.family_key(ident), sectors.BASE,
                                  [row for row in parts if row is not None], sectors.HOUSE)
            if not chunk.parts:
                return []
            record['families']['{},{}'.format(*chunk.sector)] = house_index.family_digest([chunk])
            return [chunk]

        def kept(name):
            """A família que não se refaz conserva o resumo antigo."""
            if name in old['families']:
                record['families'][name] = old['families'][name]
                return True
            return False

        record['families'] = {}
        out = []
        if changed is None:
            # A ordem fixa o lote de cada caixa parada e de cada vidraça: ver `records`.
            rows = []
            for part, box in self.boxes[key]:
                if 'motion' in box:
                    continue
                mesh = lit[id(part)]
                points = mesh.vertices[:, :3]
                half = (points.max(axis=0) - points.min(axis=0)) * .5 + .0001
                occludes = mesh.indices[0] != mesh.indices[1] and np.count_nonzero(half > .38) >= 2
                rows.append(emit(part, extra=sectors.OCCLUDER if occludes else 0))
            for pane in (*bake.glazing(np.asarray(plan.panes, dtype='<f4').reshape(-1, 3, 3)), *self.glass[key]):
                if 'buildings' in self.site.concealed:
                    pane.indices = bake.collapsed(pane.indices)
                lit[id(pane)] = pane
                rows.append(emit(pane, extra=PANE))
            rows.extend(emit(part, inward=inward) for part, inward in self.yard[key])
            for door, parts in zip(record['doors'], leaves, strict=True):
                rows.extend(emit(part, motion=door['slot']) for part in parts)
            out += family(key, rows)
        else:
            kept('{},{}'.format(*record['key']))
        for item, row in zip(self.objects[key], record['objects'], strict=True):
            if row['family'] is None:
                continue
            if changed is not None and item['path'] not in changed and kept('{},{}'.format(*row['family'])):
                continue
            motion = house_index.MOVER_SLOTS[item['slot']] if item['slot'] in (0, 1) else 0
            out += family(item['path'], [emit(part, motion=motion) for part in item['parts']])
        return out


def build(doc, key, primary, index, check_cancel, *, textures=None):
    """(registro, blocos, luz) da casa `key` de `doc` com as camadas do pacote de `index`, sem preparar o resto do mundo.

    Materiais e modelos inéditos ou trocados entram em `textures`, um `atlas.Atlas` de `index` que o chamador
    grava (`block`) e funde no índice (`fields`); o mesmo atlas serve a várias casas.

    Os blocos trazem só as famílias que mudaram em relação a `index['houses'][key]` (todas, numa casa nova); as que
    saíram são as chaves do registro antigo ausentes de `record['families']`. `luz` são os texels uint32
    [4, 6, profundidade, altura, largura] do volume da casa, ou None quando só os móveis mudaram. Ao refazer várias
    casas, tire de `index['houses']` as removidas e junte cada registro antes da próxima, para os slots de porta.
    A luz sai com o sol de `index`, o do restante do pacote, qualquer que seja a hora de `doc` agora.
    Levanta regional.NeedsRebuild quando o pacote não tem casas em setores ou não registra esse sol e, sem
    `textures`, quando a mudança pede camadas que o atlas não tem."""
    import regional  # Local: regional também importa este módulo.
    if index.get('houses') is None:
        raise regional.NeedsRebuild('o pacote não tem as casas em setores')
    if 'sun' not in index:
        raise regional.NeedsRebuild('o pacote não registra o sol da luz calculada')
    check_cancel()
    site = neighborhood._Neighborhood(doc, [], primary, only=key)
    scene = house.read_json(bake.SCENE_DIR / 'scene.json')
    scene['lighting']['directional_toward_source'] = index['sun']
    rows, chunks, field = bake.bake(scene, site, regional.LIBRARY, None, removed=site.studio.get('removed', {}),
                                    progress=lambda stage, share: check_cancel(), loaded=index, textures=textures)
    check_cancel()
    old = index['houses'].get(key)
    if old:
        chunks = [chunk for chunk in chunks
                  if old['families'].get('{},{}'.format(*chunk.sector))
                  != rows[key]['families']['{},{}'.format(*chunk.sector)]]
    return rows[key], chunks, field


def lighting(scene, studio_data):
    """A hora da cena move o sol do seu período na luz do preparo completo; a lua da noite fica.

    Mudar só a hora não refaz o pacote: o motor aponta o sol pela hora e corrige o rebatimento dentro das casas
    em relação à direção gravada aqui."""
    hour = studio_data.get('exterior', {}).get('atmosphere', {}).get('hour')
    if hour is not None and studio.period_at(hour) < 2:
        start = 3*studio.period_at(hour)
        directions = np.asarray(scene['lighting']['directional_toward_source'], dtype=float).reshape(-1)
        directions[start:start+3] = studio.sun_toward(hour)
        scene['lighting']['directional_toward_source'] = directions.reshape(3, 3).tolist()


def occluders(doc, reaches, layer_of, cache):
    """Caixas paradas que sombreiam os recortes, sem montar as casas entre dois recortes distantes."""
    if 'buildings' in bar_cmd_space.concealed(studio.contents(doc.data)):
        return []
    materials = bake.material_catalog()
    out, shapes = [], {}
    for key, (a, b, c, d) in doc.outdoors.lots.items():
        if not any(a <= x1 and c >= x0 and b <= z1 and d >= z0 for x0, z0, x1, z1 in reaches):
            continue
        plan = construction.plan(doc, key, [])
        position = plan.building.entities[key].components['position']
        neighborhood._world(plan, position, 0)
        meshes = bake.house_box_meshes(cache, key, plan.boxes, materials, position, shapes)
        for box, mesh in zip(plan.boxes, meshes, strict=True):
            if 'motion' in box:
                continue
            mesh.vertices[:, 8] = layer_of(box['material'])
            out.append(mesh)
    return out
