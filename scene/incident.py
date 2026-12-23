"""Lança uma ocorrência e converte contatos em deltas do pacote da casa."""
import argparse
from collections import defaultdict
from copy import copy
from dataclasses import replace
from itertools import chain
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import time
from types import SimpleNamespace

import architecture
import bake
import damage
import editing
import fracture
import house
import live
import neighborhood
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
    # `plan` e `point` estão nas coordenadas do pacote.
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
    """Estrutura das casas do pacote. Cada uma guarda o próprio dano."""

    def __init__(self, plans, index):
        # Casas em coordenadas do pacote e na ordem em que ele foi montado.
        self.base = plans
        self.index = index
        self.layers = fracture._layers(self.index)
        self.materials = house.read_json(SCENE / 'scene.json')['materials'] | architecture.MATERIALS
        # Mesma ordem de bake: folhas e quatro objetos interativos precedem os sólidos;
        # apenas as caixas sem movimento ocupam o início da tabela de lotes.
        self.static = defaultdict(list)
        batch, body = 0, sum(len(plan.doors) for plan in plans.values()) + 4
        for plan in plans.values():
            for box in plan.boxes:
                solid = box.get('solid')
                if 'motion' not in box:
                    self.static[key(box)].append((batch, body if solid else None))
                    batch += 1
                if solid:
                    body += 1
        self.previous = self.base
        self.points = ()

    def _impact(self, point):
        for name, plan in self.base.items():
            hit = impact(plan, point)
            if hit:
                return name, hit
        return None

    def _damage_plan(self, name, hits):
        # O recorte substitui caixas, sem alterar seus dados. Preserve a identidade
        # entre a lista da planta e as entidades, mas isole listas e registros de dano.
        plan = self.base[name]
        building = copy(plan.building)
        building.entities = {}
        targets = {hit['id'] for hit in hits}
        for identifier, entity in plan.building.entities.items():
            components = entity.components
            if identifier in targets:
                damage_state = components['damage']
                components = dict(components, damage=dict(damage_state, hits=damage_state['hits'].copy()))
            building.entities[identifier] = replace(entity, boxes=entity.boxes.copy(), components=components)
        return replace(plan, building=building, boxes=plan.boxes.copy())

    def rebuild(self, points, applied):
        # Uma fratura por impacto, inclusive no F9: os índices persistidos identificam
        # a ordem de criação, não a diferença entre a planta inteira e o último rombo.
        start = time.perf_counter()
        points = tuple(points)
        prefix = applied if applied and self.points == points[:applied] else 0
        plans = dict(self.previous if prefix else self.base)
        hits = defaultdict(list)
        event = dict(fragments=[])
        for i, point in enumerate(points):
            found = self._impact(point)
            if found is None:
                continue
            name, hit = found
            hits[name].append(hit)
            if i < prefix:
                continue
            before, after = plans[name], self._damage_plan(name, hits[name])
            damage.apply(after, hits[name])
            pieces = fracture.fracture(before, after, self.index)
            # Cada impacto recompõe a planta; o vidro já quebrado continua quebrado.
            kept = {id(pane) for pane in before.panes}
            after.panes = [pane for pane in after.panes if id(pane) in kept]
            plans[name] = after
            if i >= applied:
                event['fragments'].extend(pieces['fragments'])
        remaining = {k: list(v) for k, v in self.static.items()}
        parts, bodies, layers = [], [], []
        for box in chain.from_iterable(plan.boxes for plan in plans.values()):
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
        panes = {id(pane) for plan in plans.values() for pane in plan.panes}
        glass = chain.from_iterable(plan.panes for plan in self.base.values())
        event.update(hidden=[b for b, _ in lost], removed=[i for _, i in lost if i is not None], bodies=bodies,
                     layers=layers, broken_panes=[i for i, pane in enumerate(glass) if id(pane) not in panes])
        entities = dict(chain.from_iterable(plan.building.entities.items() for plan in plans.values()))
        nav = memoryview(bake.navigation(SimpleNamespace(building=SimpleNamespace(entities=entities))))
        slab_end = 12 + 24 * WORD.unpack_from(nav, 4)[0]
        vertices = indices = b''
        if parts:
            mesh = bake.join_meshes(parts)
            vertices, indices = memoryview(mesh.vertices).cast('B'), memoryview(mesh.indices).cast('B')
        self.previous = plans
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
    parser.add_argument('--dlss', choices=live.UPSCALE, help='Reconstrução DLSS desta partida')
    parser.add_argument('--resgate', type=Path, help='Executar resgate automático em diretório novo, com save isolado')
    parser.add_argument('--headless', action='store_true', help='Rodar o resgate sem tela nem servidor gráfico')
    parser.add_argument('--live-fd', type=int, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.headless and not args.resgate and args.live_fd is None:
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
            plans, layout = {plan.building.id: plan}, house.layout(plan.building)
            update = 'build --affected'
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
            plans, layout = neighborhood.houses(doc, resolved['casa'])
            update = f'works occurrence prepare {occ_id}'
        index = house.read_json(resolved['index'])
        if layout != index['layout']:
            raise ValueError(f'A planta mudou. Atualize o pacote com ./engine/run {update}')
        structure = Structure(plans, index)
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
            if args.dlss:
                command.extend(('--dlss', args.dlss))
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
            channels = [fd]
            if args.live_fd is not None:
                channels.append(args.live_fd)
                command.extend(('--live-fd', str(args.live_fd)))
            with subprocess.Popen(command, env=env, pass_fds=channels) as window:
                child.close()
                if args.live_fd is not None:
                    os.close(args.live_fd)
                try:
                    serve(parent, structure)
                finally:
                    parent.close()
                return window.wait()
    except (OSError, ValueError, struct.error) as error:
        sys.exit(f'Ocorrência: {error}')


if __name__ == '__main__':
    sys.exit(main())
