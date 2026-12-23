"""Lança uma ocorrência e converte contatos em deltas do pacote da casa."""
import argparse
from collections import defaultdict
from copy import copy, deepcopy
from dataclasses import replace
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import time

import architecture
import bake
import construction
import damage
import editing
import fracture
import house
import occurrence
import studio
from structure import bounds

SCENE = Path(__file__).resolve().parent
BUILD = SCENE.parent / 'build'
WORD = struct.Struct('<I')
POINT = struct.Struct('<3f')


def impact(plan, point):
    # O contato está alguns milímetros dentro do colisor. Use o núcleo,
    # não a moldura, para decidir se existe parede atrás do acabamento.
    # `plan` já está no espaço de mundo do prédio (Structure desloca antes).
    local = tuple(point)
    x, y, z = local
    for entity in plan.building.entities.values():
        if entity.kind not in ('floor', 'wall'):
            continue
        c = entity.components
        height = y - 3*c['floor']
        if entity.kind == 'floor':
            if not -c['thickness'] <= height <= 0:
                continue
            normal, height, side = 1, 0, 1
        else:
            normal = 2 if c['a'][1] == c['b'][1] else 0
            side = 1 if local[normal] >= c['a'][normal//2] else -1
        for box in entity.boxes:
            if entity.kind == 'wall' and not box.get('wallCore'):
                continue
            if all(lo-1e-6 <= a <= hi+1e-6 for (lo, hi), a in zip(bounds(box), local)):
                return dict(id=entity.id, x=x, z=z, height=height, side=side, pd=5, radius=.46)
    return None


def key(box):
    return tuple(box['center']), tuple(box['size']), box['material'], bool(box.get('solid'))


class Structure:
    def __init__(self, plan=None, index_path=None, offset=(0.0, 0.0, 0.0), *, occurrence_id=None):
        base = house.load(SCENE / 'plan.json') if plan is None else plan
        self.offset = tuple(float(v) for v in offset)
        # Se o pacote foi assado em coordenadas de mundo, deslocamos uma cópia da planta
        # para manter layout, impactos, fratura e navegação no mesmo referencial.
        self.base = occurrence.shift_plan(deepcopy(base), self.offset) if any(self.offset) else base
        self.index = house.read_json(BUILD / 'casa.edit.json' if index_path is None else index_path)
        if house.layout(self.base.building) != self.index['layout']:
            if occurrence_id and occurrence_id != occurrence.VIG_ID:
                raise ValueError(
                    f'A planta mudou. Atualize o pacote com ./engine/run works occurrence prepare {occurrence_id}'
                )
            raise ValueError('A planta mudou. Atualize o pacote com ./engine/run build --affected')
        self.layers = fracture._layers(self.index)
        self.materials = house.read_json(SCENE / 'scene.json')['materials'] | architecture.MATERIALS
        # Mesma ordem de bake: folhas e quatro objetos interativos precedem os sólidos;
        # apenas as caixas sem movimento ocupam o início da tabela de lotes.
        self.static = defaultdict(list)
        batch, body = 0, len(self.base.doors) + 4
        for box in self.base.boxes:
            solid = box.get('solid')
            if 'motion' not in box:
                self.static[key(box)].append((batch, body if solid else None))
                batch += 1
            if solid:
                body += 1
        self.previous = self.base
        self.points = ()

    def _damage_plan(self, hits):
        # O recorte substitui caixas, sem alterar seus dados. Preserve a identidade
        # entre a lista da planta e as entidades, mas isole listas e registros de dano.
        building = copy(self.base.building)
        building.entities = {}
        targets = {hit['id'] for hit in hits}
        for identifier, entity in self.base.building.entities.items():
            components = entity.components
            if identifier in targets:
                damage_state = components['damage']
                components = dict(components, damage=dict(damage_state, hits=damage_state['hits'].copy()))
            building.entities[identifier] = replace(entity, boxes=entity.boxes.copy(), components=components)
        return replace(self.base, building=building, boxes=self.base.boxes.copy())

    def rebuild(self, points, applied):
        # Uma fratura por impacto, inclusive no F9: os índices persistidos identificam
        # a ordem de criação, não a diferença entre a planta inteira e o último rombo.
        start = time.perf_counter()
        points = tuple(points)
        prefix = applied if applied and self.points == points[:applied] else 0
        after = self.previous if prefix else self.base
        hits = []
        event = dict(fragments=[])
        for i, point in enumerate(points):
            hit = impact(self.base, point)
            if hit is None:
                continue
            hits.append(hit)
            if i < prefix:
                continue
            before, after = after, self._damage_plan(hits)
            damage.apply(after, hits)
            pieces = fracture.fracture(before, after, self.index)
            # Cada impacto recompõe a planta; o vidro já quebrado continua quebrado.
            kept = {id(pane) for pane in before.panes}
            after.panes = [pane for pane in after.panes if id(pane) in kept]
            if i >= applied:
                event['fragments'].extend(pieces['fragments'])
        remaining = {k: list(v) for k, v in self.static.items()}
        parts, bodies, layers = [], [], []
        for box in after.boxes:
            if 'motion' in box:
                continue
            original = remaining.get(key(box))
            if original:
                original.pop()
                continue
            material = box['material']
            finish = self.materials[material]
            mesh = bake.box_mesh(box, self.layers[material], finish.get('pattern'))
            mesh.vertices.view('u1')[:, 47] = bake.grain_family(finish)
            parts.append(mesh)
            if box.get('solid'):
                bodies.append([*box['center'], *box['size']])
                layers.append(self.layers[material])
        lost = [pair for group in remaining.values() for pair in group]
        panes = {id(pane) for pane in after.panes}
        event.update(hidden=[b for b, _ in lost], removed=[i for _, i in lost if i is not None], bodies=bodies,
                     layers=layers, broken_panes=[i for i, pane in enumerate(self.base.panes) if id(pane) not in panes])
        nav = memoryview(bake.navigation(after))
        slab_end = 12 + 24 * WORD.unpack_from(nav, 4)[0]
        vertices = indices = b''
        if parts:
            mesh = bake.join_meshes(parts)
            vertices, indices = memoryview(mesh.vertices).cast('B'), memoryview(mesh.indices).cast('B')
        self.previous = after
        self.points = points
        event['ms'] = 1000 * (time.perf_counter() - start)
        return json.dumps(event, allow_nan=False).encode(), nav[12:slab_end], nav[slab_end:], vertices, indices


def serve(channel, structure):
    with channel.makefile('rb') as stream:
        while header := stream.read(8):
            count, applied = struct.unpack('<2I', header)
            if not 0 < count <= 12 or applied > count:
                raise ValueError('Histórico de impactos inválido')
            points = POINT.iter_unpack(stream.read(count * POINT.size))
            try:
                blocks = structure.rebuild(points, applied)
            except (KeyError, ValueError) as exc:
                blocks = (json.dumps(dict(error=str(exc))).encode(),)
            for data in blocks:
                channel.sendall(WORD.pack(len(data)))
                channel.sendall(data)


def main():
    parser = argparse.ArgumentParser(prog='./engine/run case', description=__doc__, allow_abbrev=False)
    parser.add_argument('--ocorrencia', default=occurrence.VIG_ID, help='ID da ocorrência (padrão: vig-001)')
    parser.add_argument('--validation', action='store_true')
    parser.add_argument('--weather', choices=('dry', 'rain', 'storm'), default='rain')
    parser.add_argument('--resgate', type=Path, help='Executar resgate automático em diretório novo, com save isolado')
    parser.add_argument('--headless', action='store_true', help='Rodar o resgate sem tela nem servidor gráfico')
    args = parser.parse_args()
    if args.headless and not args.resgate:
        parser.error('--headless requer --resgate')
    try:
        resolved = occurrence.resolve(args.ocorrencia)
        occ_id = resolved['id']
        try:
            bake.require_base(resolved['package'], resolved['index'])
        except ValueError as error:
            prepare = 'build' if resolved['is_legacy'] else f'works occurrence prepare {occ_id}'
            raise ValueError(f'Pacote da ocorrência "{occ_id}" ausente ou de outra versão. '
                             f'Execute ./engine/run {prepare}') from error
        if resolved['is_legacy']:
            plan = house.load(resolved['plan_path'])
            structure = Structure(plan, resolved['index'], resolved['offset'], occurrence_id=occ_id)
        else:
            if not resolved['studio'].is_file():
                raise ValueError(
                    f'Pacote da ocorrência "{occ_id}" ausente ({resolved["studio"].name}). '
                    f'Execute ./engine/run works occurrence prepare {occ_id}'
                )
            doc = editing.Document(resolved['district_path'], neighborhood=True)
            expected_rev = resolved['manifest']['residencia']['revisao']
            if not expected_rev or studio.revision(doc) != expected_rev:
                raise ValueError(
                    f'O bairro mudou após o preparo de "{occ_id}". '
                    f'Execute ./engine/run works occurrence prepare {occ_id}'
                )
            plan = construction.plan(doc, resolved['casa'], [])
            structure = Structure(plan, resolved['index'], resolved['offset'], occurrence_id=occ_id)
        parent, child = socket.socketpair()
        with parent, child:
            fd = child.fileno()
            command = [
                BUILD / 'vigilia-engine', '--case-fd', str(fd),
                '--ocorrencia', str(resolved['manifest_path']),
            ]
            if not resolved['is_legacy']:
                command.extend(('--package', str(resolved['package'])))
            command.extend(('--weather', args.weather))
            env = os.environ.copy()
            if args.validation:
                command.append('--validation')
            if args.headless:
                command.append('--headless')
            if args.resgate:
                directory = args.resgate.resolve()
                directory.mkdir(parents=True)
                env['XDG_DATA_HOME'] = str(directory / 'dados')
                command.extend(('--resgate', directory))
            with subprocess.Popen(command, env=env, pass_fds=(fd,)) as window:
                child.close()
                try:
                    serve(parent, structure)
                finally:
                    parent.close()
                return window.wait()
    except (OSError, ValueError, struct.error) as error:
        sys.exit(f'Ocorrência: {error}')


if __name__ == '__main__':
    sys.exit(main())
