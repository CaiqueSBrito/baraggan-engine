"""Sessão local do editor Vulkan. A cena e o histórico pertencem a Document, não à janela."""
import argparse
from copy import copy, deepcopy
from dataclasses import dataclass
import fcntl
from itertools import count
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
from uuid import uuid4

from numpy.linalg import LinAlgError

import acoustics
import authoring
import bake
import blueprint
import cast
import construction
import district
import editing
import guide
import house
import library
import library_blueprints
import life
import models
import neighborhood
import occurrence
import pack
import project
import projects
import occurrence_editing
import oven
import pantry
import problems
import species
import stage
import stretch
from structure import key as name_key
import studio


BUILD = Path(__file__).resolve().parents[1] / 'build'
REOPEN_PROJECTS = 75
# O que um arquivo ou modelo inválido provoca nos leitores; nada disso encerra a janela.
FAILURES = (OSError, ValueError, KeyError, IndexError, TypeError, AttributeError, OverflowError, RuntimeError,
            FloatingPointError, struct.error, LinAlgError)
_ELSEWHERE = 'Para isso, abra o bairro inteiro ou outra casa.'


def text(value):
    raw = value.encode('utf-8')
    return struct.pack('<I', len(raw)) + raw


def pose(fields):
    return [*fields['position'], fields['yaw'], fields['scale']]


def compile_shaders():
    if not (BUILD / 'CMakeCache.txt').is_file():
        raise ValueError('Esta engine veio compilada; para mudar os shaders, baixe o código-fonte e execute ./engine/run build.')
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


def read(path):
    """Documento de uma planta ou de um bairro, conforme o conteúdo do arquivo."""
    data = house.read_json(path)
    if not isinstance(data, dict) or not data.keys() & {'buildings', 'rooms'}:
        raise ValueError('o arquivo não é uma planta nem um bairro')
    return editing.Document(path, 'buildings' in data)


def content(doc, plan, d):
    """Identidade da geometria e da luz que um rascunho pede ao pacote."""
    removed = d.get('removed', ())
    if plan is None:
        # Na área não há peças em edição: a pose de cada móvel também está no pacote.
        parts = [entity.describe() for building in doc.buildings.values() for entity in building.entities.values()]
        return editing.digest([parts, sorted(removed)])
    prefix = plan.building.id + '/'
    return house.layout(plan.building), tuple(sorted(name.removeprefix(prefix) for name in removed
                                                     if name.startswith(prefix)))


def generate(doc, plan, d, path, progress):
    """Grava em `path` o pacote de uma casa ou, sem `plan`, o da área do bairro."""
    if plan is None:
        draft = copy(doc)
        draft.data = dict(doc.data, studio=d)
        neighborhood.build(draft, [], path, BUILD / 'libdaylight.so', primary=None, progress=progress)
    else:
        scene = house.read_json(bake.SCENE_DIR / 'scene.json')
        bake.bake(scene, plan, BUILD / 'libdaylight.so', path, removed=d.get('removed', {}),
                  report_path=path.with_suffix('.report.json'), progress=progress)


@dataclass(frozen=True)
class Package:
    key: object
    path: Path
    index: dict


class Packages:
    """Pacotes desta sessão, por conteúdo. Cada um ocupa uns 500 MB."""
    SPARE = 2  # Voltar ao lugar ou ao rascunho anterior não espera de novo.

    def __init__(self, directory, index):
        self.directory, self.numbers = directory, count(1)
        # Preparar uma ocorrência pode trocar casa.vig; a janela segue no pacote com que abriu.
        path = directory / 'partida.vig'
        path.hardlink_to(project.BUILD / 'casa.vig')
        self.house = Package((index['layout'], ()), path, index)
        self.items = {self.house.key: self.house}
        self.pantry = pantry.Pantry(project.BUILD / 'dev' / 'pacotes', BUILD / 'libdaylight.so')
        self.oven = oven.Oven(self._make)

    def get(self, key):
        package = self.items.pop(key, None)
        if package:
            self.items[key] = package
        return package

    def _new(self):
        return self.directory / f'pacote-{next(self.numbers)}.vig'

    def _erase(self, path):
        # Uma geração interrompida também deixa os temporários, que começam com ponto.
        for file in (*self.directory.glob(path.stem + '.*'), *self.directory.glob(f'.{path.stem}.*')):
            file.unlink()

    def _make(self, job):
        name = self.pantry.name(job.key)
        if (stored := self.pantry.find(name)) and (package := self.adopt(job.key, stored)):
            return package
        path = self._new()
        try:
            oven.apart(job, generate, (*job.arguments, path))
            package = Package(job.key, path, house.read_json(path.with_suffix('.edit.json')))
        except BaseException:
            self._erase(path)
            raise
        self.pantry.store(name, path)
        self.items[job.key] = package
        return package

    def adopt(self, key, source):
        """Usa um pacote preparado fora daqui; o vínculo o conserva se um novo preparo o trocar."""
        index = bake.require_base(source, source.with_suffix('.edit.json'))
        path = self._new()
        path.hardlink_to(source)
        if not {'absent', 'lamps', 'sound'} <= index.keys() or index['bytes'] != path.stat().st_size:
            path.unlink()
            return None
        streets = source.with_suffix('.sectors')
        if streets.is_file():
            path.with_suffix('.sectors').hardlink_to(streets)
        self.items[key] = Package(key, path, index)
        return self.items[key]

    def trim(self, used):
        used = {self.house.key, *used}
        # `list` primeiro: as tarefas de geração também acrescentam pacotes.
        for key in [key for key in list(self.items) if key not in used][:-self.SPARE]:
            self._erase(self.items.pop(key).path)


def waiting(job):
    """Etapa e parcela feita de uma geração, para a janela mostrar."""
    return text(job.stage if job else '') + struct.pack('<f', job.share if job else 1.)


class View:
    """Um lugar aberto: uma casa, ou a área do bairro quando `root` é None."""

    def __init__(self, document, root, package, packages, author):
        self.root, self.package, self.packages = root, package, packages
        self.author = author  # A janela só desfaz o que ela gravou; o histórico anterior fica para o terminal.
        # O histórico da janela usa a ordem dos modelos do pacote com que o lugar abriu.
        self.pieces = [] if root is None else [item['path'] for item in package.index['objects']]
        self.known = None  # Peças da planta quando o lugar abriu.
        self.hits = []
        self.pending = None
        self.models = self.catalog = None
        self.load(document)

    def load(self, document):
        houses = district.homes(document.buildings)
        if self.root is not None and self.root not in houses:
            raise ValueError(f'A casa {self.root} não está mais no bairro. {_ELSEWHERE}')
        objects, by_id = [], {}
        if self.root is not None:
            building = document.buildings[self.root]
            by_id = {item.id: dict(item.describe(), revision=editing.revision(building, item))
                     for item in building.entities.values() if item.kind == 'asset'}
            if self.known not in (None, by_id.keys()):
                raise ValueError(f'As peças da planta da casa {self.root} mudaram fora do editor. Use Arquivo > Reabrir do disco.')
            objects = [by_id[f'{self.root}/{path}'] for path in self.pieces]
        # Fixar o histórico que a janela exibe para não desfazer uma publicação concorrente.
        document.stacks
        studio.validate(document, studio.contents(document.data))
        self.document, self.houses, self.objects, self.known, self.hits = document, houses, objects, by_id.keys(), []

    @property
    def active(self):
        return len(self.houses) if self.root is None else self.houses.index(self.root)

    @property
    def source(self):
        return occurrence._relative_to_scene(self.document.path)

    def used(self):
        return {self.package.key, *([self.pending.key] if self.pending else ())}

    def header(self, loaded):
        """Catálogo e peças do lugar; `loaded` é o pacote que a janela já tem."""
        data = bytearray(text('' if self.package.path == loaded else str(self.package.path)) + text(self.source))
        catalog = authoring.execute('catalog')
        fields = catalog['editable']['asset']
        data.extend(struct.pack('<I', len(fields)))
        for field in fields:
            spec = catalog['components'][field]
            data.extend(text(field) + text(spec.get('unit', '')))
            data.extend(struct.pack('<Iff', len(spec.get('axes', 'X')), spec.get('min', 0), spec.get('max', 0)))
        data.extend(struct.pack('<I', len(self.pieces)))
        by_path = {item['path']: item for item in self.package.index['objects']}
        for path in self.pieces:
            item, building = by_path[path], self.document.buildings[self.root]
            entity = building.entities[f'{self.root}/{path}']
            room = building.entities[entity.rooms[0]].components
            level = 'Térreo' if room['floor'] == 0 else f"{room['floor']}º andar"
            data.extend(text(path) + text(f"{level} / {room['name']}") + text(entity.components['resource']))
            data.extend(struct.pack('<7I5f', item['body'], item['bodies'], item['lamp'],
                                    item['batch'], item['count'], item['vertex'], item['vertices'], *item['pose']))
        data.extend(stage.block(blueprint.catalog()))
        data.extend(stage.block(library_blueprints.sets() + library_blueprints.all_ready()))
        return data

    def snapshot(self):
        steps = self.document.own(self.author)
        data = bytearray(struct.pack('<4I', self.active, steps['undo'], steps['redo'], len(self.houses)))
        for name in self.houses:
            data.extend(text(name))
        for item in self.objects:
            data.extend(struct.pack('<5f', *pose(item['components'])))
        data.extend(self.resources(self.document, studio.contents(self.document.data)))
        return data

    def prepare(self, key, doc, plan, d):
        if self.pending and self.pending.key == key and key not in self.packages.items:
            return
        self.leave()
        if key != self.package.key and key not in self.packages.items:
            self.pending = self.packages.oven.order(key, (doc, plan, d), 'vista')

    def leave(self):
        """Desiste da cena que estava sendo refeita."""
        if self.pending:
            self.packages.oven.release(self.pending, 'vista')
            self.pending = None

    def settled(self, *, wait=False, report=False):
        """Se o pacote pedido já pode ser usado. Uma falha só interrompe quem a relata."""
        if self.pending is None:
            return True
        job = self.pending
        if wait:
            job.finished.wait()
        elif not (job.done() and (report or not job.error)):
            return False
        self.pending = None
        if job.error:
            raise job.error
        return True

    def resources(self, doc, d, created=(), playable=True, *, lots=None, hits=None, wait=False, report=False, items=None,
                  moved=()):
        root = self.root
        hits = self.hits if hits is None else hits
        plan = None if root is None else construction.plan(doc, root, hits)
        if items is None:
            items = studio.entities(doc, d)
        key = content(doc, plan, d)
        self.prepare(key, doc, plan, d)
        ready = self.settled(wait=wait, report=report)
        package = self.packages.get(key) if ready and key != self.package.key else self.package
        fresh = package is not self.package
        previous = None if fresh else self.models
        if root is None:
            data, payload, model_key = neighborhood.table(doc, d, items, package.index, None, previous, ready=ready)
        else:
            data, payload, model_key = stage.prepare(doc, d, root, items, package.index, previous, ready=ready)
        if self.catalog != d['imports']:
            data['catalog'] = library.catalog(doc.path, d, items)
        if fresh:
            by_path = {item['path']: item for item in package.index['objects']}
            data.update(package=str(package.path), ranges=[by_path[path] for path in self.pieces])
        draft = dict(d)
        if doc.neighborhood:
            draft['buildings'] = doc.data['buildings'] if lots is None else lots
            data['district'] = neighborhood.sheet(doc)
        if root is None:
            data.update(sheet=None, origin=[0, 0, 0], problems=[])
            if 'npcs' in d:
                # O motor lê a posição dos moradores no próprio rascunho; a local volta por `places`.
                draft.update(npcs=data['studio']['npcs'],
                             places={name: npc['position'] for name, npc in d['npcs'].items()})
        else:
            draft['construction'] = construction.design(construction.source(doc, root)[0])
            origin = doc.buildings[root].entities[root].components['position'] if doc.neighborhood else [0, 0, 0]
            data.update(sheet=construction.sheet(plan), origin=origin,
                        problems=problems.scene(plan, items, root, data.get('district')))
        # `zone` é o nome do cômodo dentro do pacote: o exibido na casa isolada, o ID no bairro.
        data['rooms'] = [dict(id=key, zone=key if root is None else name,
                              name=f'Casa {owner} · {name}' if root is None else name)
                         for key, (owner, name) in studio.rooms(doc).items() if root in (None, owner)]
        if moved:
            # Móveis que andaram com a parede: a janela é dona da pose deles e a grava como passo próprio.
            data['poses'] = [[i, pose(doc.buildings[root].entities[item['id']].components)]
                             for i, item in enumerate(self.objects) if item['id'] in moved]
        data.update(studio=draft, clips=acoustics.clips(), created=created, playable=playable, pending=not ready,
                    source=self.source, movements=cast.movements())
        response = stage.block(data) + struct.pack('<I', len(payload)) + payload
        # Só avançar os caches do protocolo quando a resposta toda estiver pronta.
        self.models, self.catalog, self.package, self.hits = model_key, d['imports'], package, hits
        return response

    def reimport(self, doc, d, action, lots):
        resource = action['name']
        try:
            before = d['imports'][resource]['digest']
            studio.arrange(doc, d, self.root, action)
            items = studio.validate(doc, d)
            if d['imports'][resource]['digest'] != before:
                # A casa ativa será empacotada por stage.prepare. As demais não
                # podem ficar com uma revisão que falhe ao abrir na outra casa.
                affected = {name.partition('/')[0] for name, item in d['instances'].items()
                            if item['resource'] == resource}
                for other in sorted(affected - {self.root}):
                    models.pack(doc.path, d, other)
            return self.resources(doc, d, lots=lots, playable=False, items=items)
        except FAILURES as error:
            raise ValueError(f'Falha ao reimportar {resource}; revisão anterior mantida.\n{error}') from error

    def poses(self, rows):
        changes = []
        for row in rows:
            index, *values = row.split()
            item = self.objects[int(index)]
            # A vista usa float; não arredondar medidas que o autor não tocou.
            fields = pose(item['components'])
            for i, value in enumerate(values):
                if value != b'-':
                    fields[i] = float(value)
            changes.append(dict(id=item['id'], revision=item['revision'],
                                after=dict(position=fields[:3], yaw=fields[3], scale=fields[4])))
        return changes

    def compose(self, lots, changes, layout):
        """Documento com o rascunho por cima do disco: lotes, poses e planta, nesta ordem."""
        doc = self.document
        if lots is not None:
            doc = doc._candidate(dict(doc.data, buildings=lots))
        if changes:
            doc = doc._candidate(self.document._stage(changes, base=doc)[1])
        if layout is not None:
            data = deepcopy(doc.data)
            construction.stage(doc, data, self.root, layout)
            doc = doc._candidate(data)
        return doc

    def edit(self, command, rows):
        body = json.loads(rows.pop())
        root, action, d = self.root, body.get('action', {}), body['studio']
        layout, lots = d.pop('construction', None), d.pop('buildings', None)
        studio.trim_treatments(d)
        studio.trim_ambients(d)
        studio.trim_players(d)
        studio.trim_items(d)
        studio.trim_origins(d)
        # Rua apagada sai da vida; o rascunho manda quando veio, senão vale o disco.
        lot_rows = self.document.data.get('buildings', []) if lots is None else lots
        life.trim(d, [row['id'] for row in lot_rows if row.get('classification') == 'street'])
        for name, position in d.pop('places', {}).items():
            d['npcs'][name]['position'] = position
        original = None if root is None else construction.design(construction.source(self.document, root)[0])
        disk = self.document.data.get('buildings')
        rows_draft = None if lots is None else district.merge(lots, disk, root)
        changes = self.poses(rows)
        # Só o que difere do disco entra na composição e na publicação.
        design = None if layout == original else layout
        lots = None if rows_draft == disk else rows_draft
        draft = self.compose(lots, changes, design)
        if root is None and command in ('construct', 'arrange'):
            raise ValueError('Abra uma casa do bairro para editar as peças e a planta dela.')
        if command == 'construct':
            if action['op'] == 'hit':
                hit = {k: v for k, v in action.items() if k != 'op'}
                return self.resources(draft, d, lots=lots, hits=[*self.hits, hit], playable=False)
            moved = {}
            if action['op'] != 'resetDamage':
                building, before = draft.buildings[root], layout
                layout = construction.edit(before, building, action)
                moved = stretch.furnish(building, before, layout, d)
                for change in changes:
                    if change['id'] in moved:
                        change['after']['position'] = moved[change['id']]
                known = {change['id'] for change in changes}
                changes += [dict(id=key, after=dict(position=position)) for key, position in moved.items()
                            if key not in known]
                if action['op'] == 'remove':
                    studio.release_room(d, action['id'])
                draft = self.compose(lots, changes, None if layout == original else layout)
            return self.resources(draft, d, lots=lots, hits=[], playable=False, moved=moved)
        if command == 'arrange':
            if action['op'] == 'reimport':
                return self.reimport(draft, d, action, lots)
            created = studio.arrange(draft, d, root, action)
            return self.resources(draft, d, created, lots=lots, playable=False)
        if command == 'district':
            if action['op'] == 'remove' and action['id'] == root:
                raise ValueError(f'A casa {root} está aberta. {_ELSEWHERE}')
            opened = next((row for row in draft.data['buildings'] if row['id'] == root), None)
            lots, d = district.edit(rows_draft, d, action, opened, self.document.path.parent)
            draft = self.compose(lots, changes, design)
            items = studio.validate(draft, d)
            neighborhood.check(draft, items)
            return self.resources(draft, d, lots=lots, playable=False, items=items)
        if command == 'restore':
            return self.resources(draft, d, lots=lots, playable=False, hits=[])
        if command == 'show':
            return self.resources(draft, d, lots=lots, playable=False, report=True)
        options = {}
        if design is not None or lots is not None or d != studio.contents(self.document.data):
            options = dict(studio=d, token=studio.revision(self.document), buildings=lots)
            if design is not None:
                options['layout'] = dict(house=root, design=design)
        if changes or options:
            proposal = self.document.preview(changes, **options)
        if command == 'preview':
            return self.resources(draft, d, lots=lots, wait=True)
        if not changes and not options:
            raise ValueError('Nenhuma alteração para salvar')
        if root is not None:
            plan = construction.plan(draft, root, [])
            key = content(draft, plan, d)
            self.prepare(key, draft, plan, d)
            self.settled(wait=True)
            index = self.packages.get(key).index
            studio.validate_finishes(draft, d, studio.entities(draft, d), layers=index['layers'], root=root)
        self.document.publish('apply', proposal, self.author)
        self.load(read(self.document.path))
        return self.snapshot()

    def travel(self, command):
        """Desfaz ou refaz uma publicação desta janela, sem trocar de lugar."""
        verb = 'Desfazer' if command == 'undo' else 'Refazer'
        if not self.document.own(self.author)[command]:
            raise ValueError(f'{verb} só alcança o que foi salvo desde que o editor abriu.')
        entry = self.document.stacks[command][-1]
        if self.root is not None and 'buildings' in entry and not any(
                row['id'] == self.root and row['classification'] == 'playable' for row in entry['buildings']):
            raise ValueError(f'{verb} esta gravação tiraria do bairro a casa {self.root}, que está aberta. {_ELSEWHERE}')
        self.document.publish(command, author=self.author)
        self.load(read(self.document.path))
        return self.snapshot()


class Session:
    """Ordens da janela. O lugar aberto muda por inteiro ou não muda."""

    def __init__(self, directory, index):
        self.packages = Packages(directory, index)
        self.desk = occurrence_editing.Desk(directory)
        self.shelf = species.Shelf(project.CREATURES, project.SCENES, directory, project.BUILD / 'especies')
        self.cast = cast.Shelf()
        self.loading = None  # Geração do próximo lugar.
        self.created = None  # Bairro criado por um `open` ainda em curso.
        self.view = None
        self.author = uuid4().hex

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.cast.close()
        self.packages.oven.close()

    def locate(self, place, wait=False):
        """Monta à parte a vista de um lugar; None enquanto o pacote dele é gerado."""
        path = occurrence._resolve_scene_path(place['source'])
        if not path.is_file():
            raise ValueError('o arquivo não existe')
        document = read(path)
        homes = district.homes(document.buildings)
        root = place['casa'] if 'casa' in place else next(iter(homes), None)
        if root is None and not document.neighborhood:
            raise ValueError('uma planta não tem bairro para abrir inteiro')
        if root is not None and root not in homes:
            raise ValueError(f'casa jogável não encontrada: {root}')
        d = studio.contents(document.data)
        studio.validate(document, d)
        package = self.package(document, root, d, wait)
        return package and View(document, root, package, self.packages, self.author)

    def package(self, document, root, d, wait):
        plan = None
        if root is not None:
            prefix = root + '/'
            pieces = {name.removeprefix(prefix) for name, entity in document.buildings[root].entities.items()
                      if entity.kind == 'asset'}
            if pieces == {item['path'] for item in self.packages.house.index['objects']}:
                return self.packages.house
            plan = construction.plan(document, root, [])
        key = content(document, plan, d)
        if package := self.packages.get(key):
            return package
        if not self.loading or self.loading.key != key:
            prepared = self.desk.prepared(document) if root is None else None
            if prepared and (package := self.packages.adopt(key, prepared)):
                return package
            self.stay()
            self.loading = self.packages.oven.order(key, (document, plan, d), 'abertura', urgent=True)
        job = self.loading
        if wait:
            job.finished.wait()
        elif not job.done():
            return None
        self.loading = None
        if job.error:
            raise job.error
        return job.result

    def stay(self):
        """Desiste do lugar que estava sendo gerado."""
        if self.loading:
            self.packages.oven.release(self.loading, 'abertura')
            self.loading = None

    def enter(self, place, wait=False):
        """Troca a vista e devolve cabeçalho e retrato; None se o pacote ainda não está pronto."""
        view = self.locate(place, wait)
        if view is None:
            return None
        # A janela sobe com casa.vig, o mesmo pacote de partida desta sessão.
        loaded = self.view.package if self.view else self.packages.house
        data = view.header(loaded.path) + view.snapshot()
        if self.view:
            self.view.leave()
        self.stay()
        self.view, self.created = view, None
        return data

    def open(self, place):
        born = None
        if 'new' in place:
            path = occurrence._resolve_scene_path(name_key(place['new'], 'bairro', 'nome') + '.json')
            if path != self.created:
                district.start(path)
                born = self.created = path
            place = dict(source=str(path))
        try:
            data = self.enter(place)
        except FAILURES as error:
            if born:
                born.unlink()
                self.created = None
            raise ValueError(f'Não foi possível abrir {Path(place["source"]).name}: {error}') from error
        return struct.pack('<I', data is not None) + (waiting(self.loading) if data is None else data)

    def request(self, command, active, rows):
        view = self.view
        if command == 'open':
            return self.open(json.loads(rows.pop()))
        if command == 'stay':
            self.stay()
            return b''
        if command == 'occurrence':
            return stage.block(self.desk.request(json.loads(rows.pop())))
        if command == 'species':
            return stage.block(self.shelf.request(json.loads(rows.pop())))
        if command == 'cast':
            return stage.block(self.cast.request(json.loads(rows.pop())))
        if command == 'shaders':
            compile_shaders()
            return b''
        if active != view.active:
            raise ValueError('Só open troca de lugar; a vista pedida não é a que está aberta')
        if command == 'ready':
            job = view.pending
            return struct.pack('<I', job is None or job.done()) + waiting(job)
        if command in ('undo', 'redo'):
            return view.travel(command)
        if command in ('preview', 'apply', 'arrange', 'restore', 'construct', 'show', 'district'):
            return view.edit(command, rows)
        raise ValueError('Comando da janela desconhecido')

    def serve(self, channel, opening):
        # Canal privado herdado pelo processo SDL; logs do jogo não fazem parte do protocolo.
        with channel.makefile('rb') as stream:
            channel.sendall(opening)
            for line in stream:
                command, active, size = line.decode('ascii').split()
                rows = [stream.readline() for _ in range(int(size))]
                try:
                    response = self.request(command, int(active), rows)
                except FAILURES as error:
                    cause, fix = guide.explain(error)
                    response = text(cause) + text(fix)
                else:
                    response = text('') + response
                # O pacote citado na resposta é o da vista ou um dos últimos: continua no disco.
                self.packages.trim({*self.view.used(), *([self.loading.key] if self.loading else ())})
                channel.sendall(response)


def open_editor(place, validation, *, new_path=None):
    pack.ensure()
    index = house.read_json(project.BUILD / 'casa.edit.json')
    if not {'lamps', 'sound'} <= index.keys() or index['bytes'] != (project.BUILD / 'casa.vig').stat().st_size:
        raise ValueError('Índice de edição desatualizado. Execute ./engine/run project build.')
    projects.mark_opened(project.ROOT)
    if new_path:
        district.start(new_path)
    dev_dir = project.BUILD / 'dev'
    dev_dir.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=dev_dir, prefix='planta-') as directory, Session(Path(directory), index) as session:
        opening = session.enter(place)
        if opening is None:
            print('Gerando a cena do lugar; a janela abre em seguida.', file=sys.stderr, flush=True)
            opening = session.enter(place, wait=True)
        return launch(session, opening, validation)


def main():
    parser = argparse.ArgumentParser(prog='./engine/run editor', description='Editar casas, bairros e ocorrências em 3D')
    source = parser.add_mutually_exclusive_group()
    source.add_argument('--plan', type=Path, default=None)
    source.add_argument('--district', type=Path)
    source.add_argument('--new', type=Path, metavar='ARQUIVO', help='Criar um bairro com uma casa jogável e abri-lo')
    parser.add_argument('--projects', action='store_true', help='Abrir a tela de projetos')
    parser.add_argument('--house', help=authoring.OPTIONS['house'][1])
    parser.add_argument('--validation', action='store_true', help='Ativar validação Vulkan')
    args = parser.parse_args()
    try:
        direct = bool(args.plan or args.district or args.new or os.environ.get('UMBRA_PROJECT'))
        if not args.projects and direct:
            place = dict(source=str((args.new or args.district or args.plan or project.PLAN).resolve()))
            if args.house:
                place['casa'] = args.house
            code = open_editor(place, args.validation, new_path=args.new)
        else:
            projects.seed_default()
            chosen = None if args.projects else projects.last_opened()
            if chosen is None:
                chosen = projects.choose(tela='projetos', prepare=projects.prepare_project)
                if chosen is None:
                    return 0
            os.environ['UMBRA_PROJECT'] = chosen
            place = dict(source=str(project.PLAN.resolve()))
            if args.house:
                place['casa'] = args.house
            code = open_editor(place, args.validation)
        while code == REOPEN_PROJECTS:
            chosen = projects.choose(tela='projetos', prepare=projects.prepare_project)
            if chosen is None:
                return 0
            os.environ['UMBRA_PROJECT'] = chosen
            code = open_editor(dict(source=str(project.PLAN.resolve())), args.validation)
        return code
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f'Editor: {error}\n')


def launch(session, opening, validation):
    parent, child = socket.socketpair()
    with parent, child:
        fd = child.fileno()
        command = [BUILD / 'vigilia-engine', '--packages', str(project.BUILD), '--editor-fd', str(fd)]
        if validation:
            command.append('--validation')
        with subprocess.Popen(command, pass_fds=(fd,)) as window:
            child.close()
            try:
                session.serve(parent, opening)
            except ConnectionError:
                return window.wait() or 1
            finally:
                parent.close()
            return window.wait()


if __name__ == '__main__':
    sys.exit(main())
