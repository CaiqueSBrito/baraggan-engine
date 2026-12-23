"""Sessão local do editor Vulkan. A cena e o histórico pertencem a Document, não à janela."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from copy import deepcopy
import fcntl
import json
from pathlib import Path
import socket
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

from numpy.linalg import LinAlgError

import acoustics
import authoring
import bake
import blueprint
import construction
import district
import editing
import house
import library
import models
import neighborhood
import occurrence_editing
import stage
import studio


BUILD = Path(__file__).resolve().parents[1] / 'build'


def text(value):
    raw = value.encode('utf-8')
    return struct.pack('<I', len(raw)) + raw


def pose(fields):
    return [*fields['position'], fields['yaw'], fields['scale']]


def compile_shaders():
    dev = BUILD / 'dev'
    dev.mkdir(parents=True, exist_ok=True)
    with (dev / 'build.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        result = subprocess.run(['cmake', '--build', BUILD, '--parallel', '1', '--target', 'shaders'],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, encoding='utf-8', errors='replace')
    if result.returncode:
        lines = result.stdout.strip().splitlines()
        first_error = next((i for i, line in enumerate(lines) if ': error' in line or line.startswith('error')), 0)
        diagnostic = '\n'.join(lines[first_error:])
        raise ValueError(f'Falha ao compilar shaders Slang (CMake: {result.returncode}); '
                         f'shaders em uso preservados.\n{diagnostic}')


class Session:
    def __init__(self, path, neighborhood, active, index, directory):
        self.path, self.neighborhood = path, neighborhood
        self.base = self.index = index
        self.current = (index['layout'], ())
        self.package = directory / 'casa.vig'
        # Preparar uma ocorrência pode trocar casa.vig; a janela segue no pacote com que abriu.
        self.source = directory / 'partida.vig'
        self.source.hardlink_to(BUILD / 'casa.vig')
        self.desk = occurrence_editing.Desk(directory)
        self.hits = []
        self.worker = ThreadPoolExecutor(max_workers=1, thread_name_prefix='iluminacao')
        self.pending = None
        self.models = self.catalog = None
        self.houses, self.active = [], 0
        self.reload()
        if not self.houses or active and active not in self.houses:
            raise ValueError('Casa sem planta compatível com casa.vig. Confira --house e execute ./engine/run build.')
        self.active = self.houses.index(active) if active else 0

    def reload(self):
        document = editing.Document(self.path, self.neighborhood)
        objects = {}
        for key, building in document.buildings.items():
            if building.entities[key].components['classification'] == 'playable':
                rows = authoring.select(document.buildings, house=key, kind='asset')['entities']
                by_id = {e['id']: e for e in rows}
                if by_id.keys() != {key+'/'+item['path'] for item in self.base['objects']}:
                    raise ValueError(f'{key}: os modelos da planta não correspondem ao pacote. Recompile a cena.')
                objects[key] = [by_id[key+'/'+item['path']] for item in self.base['objects']]
        # Fixar o histórico que a janela exibe para não desfazer uma publicação concorrente.
        document.stacks
        studio.validate(document, studio.contents(document.data))
        self.hits = []
        self.document, self.objects = document, objects
        # O bairro pode ganhar ou perder casas; a vista segue na mesma, se ela ainda existir.
        root = self.houses[self.active] if self.houses else None
        self.houses = list(objects)
        self.active = self.houses.index(root) if root in objects else 0

    def header(self):
        data = bytearray(text(self.document.path.name))
        catalog = authoring.execute('catalog')
        fields = catalog['editable']['asset']
        data.extend(struct.pack('<I', len(fields)))
        for field in fields:
            spec = catalog['components'][field]
            data.extend(text(field) + text(spec.get('unit', '')))
            data.extend(struct.pack('<Iff', len(spec.get('axes', 'X')), spec.get('min', 0), spec.get('max', 0)))
        data.extend(struct.pack('<I', len(self.index['objects'])))
        building = self.document.buildings[self.houses[self.active]]
        for item in self.index['objects']:
            entity = building.entities[building.id+'/'+item['path']]
            room = building.entities[entity.rooms[0]].components
            level = 'Térreo' if room['floor'] == 0 else f"{room['floor']}º andar"
            data.extend(text(item['path']) + text(f"{level} / {room['name']}") + text(entity.components['resource']))
            data.extend(struct.pack('<7I5f', item['body'], item['bodies'], item['lamp'],
                                    item['batch'], item['count'], item['vertex'], item['vertices'], *item['pose']))
        data.extend(stage.block(blueprint.catalog()))
        return data

    def prepare(self, plan, d):
        key = (house.layout(plan.building), tuple(sorted(d.get('removed', ()))))
        if self.pending and self.pending[0] == key:
            return
        if self.pending:
            self.pending[1].cancel()
            self.pending = None
        if key == self.current or key == (self.base['layout'], ()):
            return
        self.pending = key, self.worker.submit(self.generate, plan, d)

    def generate(self, plan, d):
        scene = house.read_json(bake.SCENE_DIR / 'scene.json')
        bake.bake(scene, plan, BUILD / 'libdaylight.so', self.package, removed=d.get('removed', {}),
                  report_path=self.package.with_suffix('.report.json'))
        index = house.read_json(self.package.with_suffix('.edit.json'))
        # O histórico da janela usa a ordem dos modelos do pacote de partida.
        by_path = {item['path']: item for item in index['objects']}
        index['objects'] = [by_path[item['path']] for item in self.base['objects']]
        return index

    def package_for(self, plan, d):
        self.prepare(plan, d)
        if self.pending:
            key, job = self.pending
            try:
                index = job.result()
            except Exception:
                self.pending = None
                raise
            return index, self.package, key
        if self.current != (self.base['layout'], ()) and house.layout(plan.building) == self.base['layout'] and not d.get('removed'):
            return self.base, self.source, (self.base['layout'], ())
        return self.index, None, self.current

    def resources(self, doc, d, created=(), playable=True, *, hits=None, render=True, items=None):
        root = self.houses[self.active]
        hits = self.hits if hits is None else hits
        plan = construction.plan(doc, root, hits)
        if items is None:
            items = studio.entities(doc, d)
        self.prepare(plan, d)
        # Sem geometria a refazer, a resposta já sai completa.
        render = render or self.pending is None
        if render:
            index, path, key = self.package_for(plan, d)
        else:
            index, path, key = self.index, None, self.current
        data, payload, model_key = stage.prepare(doc, d, root, items, index, None if path else self.models, ready=render)
        if self.catalog != d['imports']:
            data['catalog'] = library.catalog(doc.path, d, items)
        if path:
            data.update(package=str(path), ranges=index['objects'])
        data.update(studio=dict(d, construction=construction.design(construction.source(doc, root)[0])),
                    sheet=construction.sheet(plan), clips=acoustics.clips(),
                    created=created, playable=playable, pending=not render)
        if self.neighborhood:
            data['district'] = neighborhood.sheet(doc)
        response = stage.block(data) + struct.pack('<I', len(payload)) + payload
        # Só avançar os caches do protocolo quando a resposta toda estiver pronta.
        if path:
            self.pending = None
        self.models, self.catalog = model_key, d['imports']
        self.index, self.hits, self.current = index, hits, key
        return response

    def reimport(self, doc, d, root, action):
        resource = action['name']
        try:
            before = d['imports'][resource]['digest']
            studio.arrange(doc, d, root, action)
            items = studio.validate(doc, d)
            if d['imports'][resource]['digest'] != before:
                # A casa ativa será empacotada por stage.prepare. As demais não
                # podem ficar com uma revisão que falhe ao abrir na outra casa.
                affected = {name.partition('/')[0] for name, item in d['instances'].items()
                            if item['resource'] == resource}
                for other in sorted(affected - {root}):
                    models.pack(doc.path, d, other)
            return self.resources(doc, d, playable=False, items=items)
        except (OSError, ValueError, KeyError, IndexError, TypeError, AttributeError, OverflowError,
                RuntimeError, FloatingPointError, struct.error, LinAlgError) as error:
            raise ValueError(f'Falha ao reimportar {resource}; revisão anterior mantida.\n{error}') from error

    def snapshot(self):
        stacks = self.document.stacks
        data = bytearray(struct.pack('<4I', self.active, len(stacks['undo']), len(stacks['redo']), len(self.houses)))
        for key in self.houses:
            data.extend(text(key))
        for item in self.objects[self.houses[self.active]]:
            data.extend(struct.pack('<5f', *pose(item['components'])))
        data.extend(self.resources(self.document, studio.contents(self.document.data)))
        return data

    def request(self, command, active, rows):
        if command == 'reload':
            self.active = active
            self.reload()
        elif command in ('undo', 'redo'):
            report = self.document.publish(command)
            self.reload()
            if report['changes']:
                key = report['changes'][0]['id'].partition('/')[0]
                if key in self.houses:
                    self.active = self.houses.index(key)
            elif 'construction' in report:
                self.active = self.houses.index(report['construction']['house'])
        elif command == 'district':
            doc = self.document
            buildings, d = district.edit(doc.data['buildings'], studio.contents(doc.data), json.loads(rows.pop()))
            proposal = doc.preview([], studio=d, token=studio.revision(doc), buildings=buildings)
            doc.publish('apply', proposal)
            self.reload()
        elif command == 'occurrence':
            return stage.block(self.desk.request(self.document, self.neighborhood, self.houses[active],
                                                 json.loads(rows.pop())))
        elif command == 'ready':
            return struct.pack('<I', self.pending is None or self.pending[1].done())
        elif command == 'shaders':
            compile_shaders()
            return b''
        elif command in ('preview', 'apply', 'arrange', 'restore', 'construct', 'show'):
            body = json.loads(rows.pop())
            root = self.houses[active]
            original = construction.design(construction.source(self.document, root)[0])
            d = body['studio']
            layout = d.pop('construction')
            action = body.get('action', {})
            changes = []
            current = self.objects[self.houses[self.active]]
            for row in rows:
                index, *values = row.split()
                item = current[int(index)]
                # A vista usa float; não arredondar medidas que o autor não tocou.
                fields = pose(item['components'])
                for i, value in enumerate(values):
                    if value != b'-':
                        fields[i] = float(value)
                changes.append(dict(id=item['id'], revision=item['revision'],
                                    after=dict(position=fields[:3], yaw=fields[3], scale=fields[4])))
            doc = self.document
            if changes:
                doc = doc._candidate(doc._stage(changes)[1])
            def candidate(design):
                if design == original:
                    return doc
                data = deepcopy(doc.data)
                construction.stage(doc, data, root, design)
                return doc._candidate(data)
            draft = candidate(layout)
            if command == 'construct':
                if action['op'] == 'hit':
                    hit = {k: v for k, v in action.items() if k != 'op'}
                    return self.resources(draft, d, hits=[*self.hits, hit], render=False, playable=False)
                if action['op'] != 'resetDamage':
                    layout = construction.edit(layout, draft.buildings[root], action)
                    draft = candidate(layout)
                return self.resources(draft, d, hits=[], render=False, playable=False)
            if command == 'arrange':
                if action['op'] == 'reimport':
                    return self.reimport(draft, d, root, action)
                created = studio.arrange(draft, d, root, action)
                return self.resources(draft, d, created, render=False, playable=False)
            if command in ('restore', 'show'):
                return self.resources(draft, d, playable=False, hits=[] if command == 'restore' else self.hits,
                                      render=not body.get('defer', False))
            options = {}
            if layout != original or d != studio.contents(self.document.data):
                options = dict(studio=d, token=studio.revision(self.document))
                if layout != original:
                    options['layout'] = dict(house=root, design=layout)
            if changes or options:
                proposal = self.document.preview(changes, **options)
            if command == 'preview':
                return self.resources(draft, d)
            if not changes and not options:
                raise ValueError('Nenhuma alteração para salvar')
            self.prepare(construction.plan(draft, root, []), d)
            index = self.pending[1].result() if self.pending else self.base if layout != original else self.index
            studio.validate_finishes(draft, d, studio.entities(draft, d), layers=index['layers'], root=root)
            self.document.publish('apply', proposal)
            self.reload()
        else:
            raise ValueError('Comando da janela desconhecido')
        return self.snapshot()

    def serve(self, channel):
        # Canal privado herdado pelo processo SDL; logs do jogo não fazem parte do protocolo.
        with channel.makefile('rb') as stream:
            channel.sendall(self.header() + self.snapshot())
            for line in stream:
                command, active, count = line.decode('ascii').split()
                rows = [stream.readline() for _ in range(int(count))]
                try:
                    response = self.request(command, int(active), rows)
                except (OSError, ValueError, OverflowError, KeyError, IndexError) as error:
                    channel.sendall(text(str(error)))
                else:
                    channel.sendall(text('') + response)


def main():
    parser = argparse.ArgumentParser(prog='./engine/run editor', description='Editar a Casa dos Venn em 3D')
    source = parser.add_mutually_exclusive_group()
    source.add_argument('--plan', type=Path, default=district.DEFAULT_PLAN)
    source.add_argument('--district', type=Path)
    source.add_argument('--new', type=Path, metavar='ARQUIVO', help='Criar um bairro com uma casa jogável e abri-lo')
    parser.add_argument('--house', help=authoring.OPTIONS['house'][1])
    parser.add_argument('--validation', action='store_true', help='Ativar validação Vulkan')
    args = parser.parse_args()
    try:
        index = house.read_json(BUILD / 'casa.edit.json')
        if not {'lamps', 'sound'} <= index.keys() or index['bytes'] != (BUILD / 'casa.vig').stat().st_size:
            raise ValueError('Índice de edição desatualizado. Execute ./engine/run build.')
        if args.new:
            district.start(args.new)
            args.district = args.new
        (BUILD / 'dev').mkdir(exist_ok=True)
        with TemporaryDirectory(dir=BUILD / 'dev', prefix='planta-') as directory:
            session = Session(args.district or args.plan, args.district is not None, args.house, index, Path(directory))
            with session.worker:
                return launch(session, args.validation)
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f'Editor: {error}\n')


def launch(session, validation):
    parent, child = socket.socketpair()
    with parent, child:
        fd = child.fileno()
        command = [BUILD / 'vigilia-engine', '--editor-fd', str(fd)]
        if validation:
            command.append('--validation')
        with subprocess.Popen(command, pass_fds=(fd,)) as window:
            child.close()
            try:
                session.serve(parent)
            except ConnectionError:
                return window.wait() or 1
            finally:
                parent.close()
            return window.wait()


if __name__ == '__main__':
    sys.exit(main())
