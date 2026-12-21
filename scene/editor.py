"""Sessão local do editor Vulkan. A cena e o histórico pertencem a Document, não à janela."""
import argparse
import json
from pathlib import Path
import socket
import struct
import subprocess
import sys

import authoring
import blueprint
import district
import editing
import house
import library
import stage
import studio


BUILD = Path(__file__).resolve().parents[1] / 'build'


def text(value):
    raw = value.encode('utf-8')
    return struct.pack('<I', len(raw)) + raw


def pose(fields):
    return [*fields['position'], fields['yaw'], fields['scale']]


class Session:
    def __init__(self, path, neighborhood, active, index):
        self.path, self.neighborhood = path, neighborhood
        self.index = index
        self.models = self.catalog = None
        self.reload()
        self.houses = list(self.objects)
        if not self.houses or active and active not in self.houses:
            raise ValueError('Casa sem planta compatível com casa.vig. Confira --house e execute ./engine/run build.')
        self.active = self.houses.index(active) if active else 0

    def reload(self):
        document = editing.Document(self.path, self.neighborhood)
        objects = {}
        for key, building in document.buildings.items():
            if house.layout(building) == self.index['layout']:
                rows = authoring.select(document.buildings, house=key, kind='asset')['entities']
                by_id = {e['id']: e for e in rows}
                objects[key] = [by_id[key+'/'+item['path']] for item in self.index['objects']]
        if hasattr(self, 'houses') and objects.keys() != self.objects.keys():
            raise ValueError('A composição das casas mudou. Reabra o editor.')
        # Fixar o histórico que a janela exibe para não desfazer uma publicação concorrente.
        document.stacks
        studio.validate(document, studio.contents(document.data))
        self.document, self.objects = document, objects

    def header(self):
        data = bytearray(text(self.document.path.name))
        data.extend(struct.pack('<I', len(self.houses)))
        for key in self.houses:
            data.extend(text(key))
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
            level = 'Térreo' if room['floor'] == 0 else 'Superior'
            data.extend(text(item['path']) + text(f"{level} / {room['name']}") + text(entity.components['resource']))
            data.extend(struct.pack('<7I5f', item['body'], item['bodies'], item['lamp'],
                                    item['batch'], item['count'], item['vertex'], item['vertices'], *item['pose']))
        data.extend(stage.block(blueprint.catalog()))
        return data

    def resources(self, doc, d, created=(), playable=True):
        items = studio.entities(doc, d)
        data, payload, model_key = stage.prepare(doc, d, self.houses[self.active], items, self.index, self.models)
        data.update(studio=d, created=created, playable=playable)
        if self.catalog != d['imports']:
            data['catalog'] = library.catalog(doc.path, d, studio.originals(doc) if d.get('removed') else items)
        header = stage.block(data)
        self.models, self.catalog = model_key, d['imports']
        return header + struct.pack('<I', len(payload)) + payload

    def snapshot(self):
        stacks = self.document.stacks
        data = bytearray(struct.pack('<3I', self.active, len(stacks['undo']), len(stacks['redo'])))
        for item in self.objects[self.houses[self.active]]:
            data.extend(struct.pack('<5f', *pose(item['components'])))
        data.extend(self.resources(self.document, studio.contents(self.document.data)))
        return data

    def request(self, command, active, rows):
        if command == 'reload':
            self.reload()
            self.active = active
        elif command in ('undo', 'redo'):
            report = self.document.publish(command)
            self.reload()
            if report['changes']:
                key = report['changes'][0]['id'].partition('/')[0]
                if key in self.houses:
                    self.active = self.houses.index(key)
        elif command in ('preview', 'apply', 'arrange', 'restore'):
            body = json.loads(rows.pop())
            d = body['studio']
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
            if command in ('arrange', 'restore'):
                doc = self.document
                if changes and body.get('action', {}).get('op') == 'prefab':
                    doc = doc._candidate(doc._stage(changes)[1])
                created = studio.arrange(doc, d, self.houses[active], body['action']) if command == 'arrange' else []
                return self.resources(doc, d, created, playable=False)
            authoring_changed = d != studio.contents(self.document.data)
            if command == 'preview' and not changes and not authoring_changed:
                return self.resources(self.document, d)
            options = dict(studio=d, token=studio.revision(self.document)) if authoring_changed else {}
            proposal = self.document.preview(changes, **options)
            if command == 'preview':
                doc = self.document._candidate(self.document._stage(changes)[1]) if changes else self.document
                return self.resources(doc, d)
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
    parser.add_argument('--house', help=authoring.OPTIONS['house'][1])
    parser.add_argument('--validation', action='store_true', help='Ativar validação Vulkan')
    args = parser.parse_args()
    try:
        index = house.read_json(BUILD / 'casa.edit.json')
        if index['bytes'] != (BUILD / 'casa.vig').stat().st_size:
            raise ValueError('Índice de edição desatualizado. Execute ./engine/run build.')
        session = Session(args.district or args.plan, args.district is not None, args.house, index)
        parent, child = socket.socketpair()
        with parent, child:
            fd = child.fileno()
            command = [BUILD / 'vigilia-engine', '--editor-fd', str(fd)]
            if args.validation:
                command.append('--validation')
            with subprocess.Popen(command, pass_fds=(fd,)) as window:
                child.close()
                try:
                    session.serve(parent)
                except ConnectionError:
                    # A janela também pode fechar durante a inicialização Vulkan.
                    return window.wait() or 1
                finally:
                    parent.close()
                return window.wait()
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f'Editor: {error}\n')


if __name__ == '__main__':
    sys.exit(main())
