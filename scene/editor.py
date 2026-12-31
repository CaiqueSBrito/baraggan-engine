"""Sessão local do editor Vulkan. A cena e o histórico pertencem a Document, não à janela."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, contextmanager
from copy import copy, deepcopy
from dataclasses import dataclass
from itertools import chain, count
import json
import math
import os
from pathlib import Path
import select
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Event
import time
from uuid import uuid4

from numpy.linalg import LinAlgError

import acoustics
import authoring
import bake
import bar_cmd_space
import blueprint
import cast
import construction
import district
import editing
import guide
from host import DAYLIGHT, ENGINE_EXE, lock_file, unlock_file
import house
import ipc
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
import regional_changes
from pantry import content, plan_signatures
import polygons
import problems
import sectors
import species
import stage
import stretch
import world_delta
import world_sources
from structure import Invalid, key as name_key
import studio


BUILD = Path(__file__).resolve().parents[1] / 'build'
REOPEN_PROJECTS = 75
PREVIEW = 'previa'  # Chave (PREVIEW, conteúdo) do pacote parcial: só existe na sessão.
PREVIEW_RADIUS = 96.  # Teto da prévia: o que passa disso chega com a cena completa.
# O que um arquivo ou modelo inválido provoca nos leitores; nada disso encerra a janela.
FAILURES = (OSError, ValueError, KeyError, IndexError, TypeError, AttributeError, OverflowError, RuntimeError,
            FloatingPointError, struct.error, LinAlgError)
_ELSEWHERE = 'Para isso, abra o bairro inteiro ou outra casa.'
_TERRAIN_PENDING = 'Há uma prévia de relevo pendente. Salvar ou Cancelar relevo antes desta ação.'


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
        lock_file(lock)
        try:
            result = subprocess.run(['cmake', '--build', BUILD, '--parallel', '1', '--target', 'shaders'],
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, encoding='utf-8', errors='replace')
        finally:
            unlock_file(lock)
    if result.returncode:
        lines = result.stdout.strip().splitlines()
        first_error = next((i for i, line in enumerate(lines) if ': error' in line or line.startswith('error')), 0)
        diagnostic = '\n'.join(lines[first_error:])
        raise ValueError(f'Falha ao compilar shaders Slang (CMake: {result.returncode}); '
                         f'shaders em uso preservados.\n{diagnostic}')


def is_world(path):
    """Se `path` é o mundo único do projeto."""
    return path.resolve() == project.world_path()


def starting_place(source=None, house_id=None):
    """Lugar pedido ao abrir a janela. No mundo único, sem casa escolhida, é o mundo inteiro."""
    source = Path(source or project.world_path() or project.PLAN).resolve()
    place = dict(source=str(source))
    if house_id:
        place['casa'] = house_id
    elif is_world(source):
        place['casa'] = None
    return place


def campaign_command(validation=False, *, resume=False, start=None):
    """Motor na campanha de teste: saves e preferências isolados em .umbra, sem tocar nos de verdade.

    `resume` continua a partida guardada lá; `start` é (x, z, rumo em graus) no mundo."""
    import native_module
    if project.world_path() is None:
        raise ValueError('Só um projeto com mundo tem campanha de teste.')
    if resume and start:
        raise ValueError('Continuar a campanha e escolher o início não valem juntos.')
    command = [BUILD / ENGINE_EXE, *native_module.arguments(), '--packages', project.BUILD, '--sem-painel',
               '--package', project.BUILD / 'casa.vig', '--dados', project.BUILD / 'campanha-teste']
    if resume:
        command.append('--continuar')
    if start:
        command += ['--inicio', *map(str, start)]
    if validation:
        command.append('--validation')
    return command


def play_campaign(validation=False, **options):
    """Prepara o mundo salvo e joga a campanha de teste; devolve o código de saída do motor."""
    import climate_assets
    command = campaign_command(validation, **options)
    env = climate_assets.runtime_env()
    if not options.get('resume') and project.WORLD.is_file():
        needed = pack.stale()
        if 'casa' in needed and house.read_json(project.WORLD).get('world', {}).get('enabled'):
            import progressive_play
            return progressive_play.play(command, options.get('start'), env, needed)
    pack.ensure()
    from animation_controller_prepare import ensure
    ensure()
    return subprocess.run(command, env=env).returncode


def read(path):
    """Documento de uma planta ou de um bairro, conforme o conteúdo do arquivo."""
    data = house.read_json(path)
    if not isinstance(data, dict) or not data.keys() & {'buildings', 'rooms'}:
        raise ValueError('o arquivo não é uma planta nem um bairro')
    return editing.Document(path, 'buildings' in data)


def generate(doc, plan, d, path, progress):
    """Grava em `path` o pacote de uma casa ou, sem `plan`, o da área do bairro."""
    if plan is None:
        draft = copy(doc)
        draft.data = dict(doc.data, studio=d)
        neighborhood.build(draft, [], path, BUILD / DAYLIGHT, primary=None, progress=progress, for_editor=True)
        if draft.world and draft.world['enabled']:
            snapshot = dict(path=str(doc.path), data=draft.data, plans=plan_signatures(doc))
            path.with_suffix('.source.json').write_bytes(stage.block(snapshot)[4:])
    else:
        scene = house.read_json(bake.SCENE_DIR / 'scene.json')
        bake.bake(scene, plan, BUILD / DAYLIGHT, path, removed=d.get('removed', {}),
                  concealed=bar_cmd_space.concealed(d), report_path=path.with_suffix('.report.json'), progress=progress)


def visible_region(doc):
    """[x, z, raio] do que a câmera enquadra ao abrir o mundo (`Editor::overview`): as construções, ou as ruas.
    Se elas passam de `PREVIEW_RADIUS`, fica a vizinhança da mais próxima do meio do quadro."""
    outdoors = doc.outdoors
    boxes = [*outdoors.lots.values(), *outdoors.scenery.values()]
    if not boxes:
        boxes = [polygons.box([p for quad in road.line.band(-road.edge, road.edge) for p in quad])
                 for road in outdoors.streets]
    if not boxes:
        spawn = doc.world['spawn']
        return [spawn[0], spawn[-1], 40.]
    x0, z0 = min(box[0] for box in boxes), min(box[1] for box in boxes)
    x1, z1 = max(box[2] for box in boxes), max(box[3] for box in boxes)
    x, z = (x0+x1)/2, (z0+z1)/2
    radius = math.hypot(x1-x0, z1-z0)/2 + 16.  # A margem cobre o entorno imediato.
    if radius > PREVIEW_RADIUS:
        x0, z0, x1, z1 = min(boxes, key=lambda box: math.hypot((box[0]+box[2])/2 - x, (box[1]+box[3])/2 - z))
        x, z, radius = (x0+x1)/2, (z0+z1)/2, PREVIEW_RADIUS
    return [x, z, radius]


def generate_preview(doc, d, region, path, progress):
    """Só no filho de preparo: a região visível, com luz provisória, para o pacote temporário da sessão."""
    os.environ['BARAGGAN_PREVIEW_REGION'] = json.dumps(region)
    generate(doc, None, d, path, progress)


def publish(progress):
    """Só no filho de preparo: publica a cena completa do projeto, a mesma que o jogo abre."""
    pack.build(progress=progress, quiet=True, editor=True)


@contextmanager
def publication_lock():
    """A mesma trava do publicador: o que se lê dentro dela é de uma única geração."""
    with (project.BUILD / '.build.lock').open('a') as lock:
        lock_file(lock)
        try:
            yield
        finally:
            unlock_file(lock)


@dataclass(frozen=True)
class Package:
    key: object
    path: Path
    index: dict
    opening: tuple | None = None
    fields: dict | None = None
    partial: bool = False  # Só a região visível, para a sessão: nunca vai à despensa nem à publicação.


class Packages:
    """Pacotes desta sessão, por conteúdo. Cada um ocupa uns 500 MB."""
    SPARE = 2  # Voltar ao lugar ou ao rascunho anterior não espera de novo.

    def __init__(self, directory, *, publication=True):
        self.directory, self.numbers = directory, count(1)
        self.items, self.house = {}, None
        if publication:
            with publication_lock():
                self._link()
        self.pantry = pantry.Pantry(project.BUILD / 'dev' / 'pacotes', BUILD / DAYLIGHT)
        self.oven = oven.Oven(self._make)

    def _link(self):
        """Fixa nesta sessão a publicação atual do projeto; chame sob `publication_lock`."""
        path = self._new()
        # Uma publicação pode trocar só o estúdio: toda a geração vem junta.
        for suffix in ('.vig', '.edit.json', '.sectors', '.texhi', '.estrutura', '.studio'):
            source = project.BUILD / ('casa' + suffix)
            if source.is_file():
                path.with_suffix(suffix).hardlink_to(source)
        index = house.read_json(path.with_suffix('.edit.json'))
        if not {'lamps', 'sound'} <= index.keys() or index['bytes'] != path.stat().st_size:
            raise ValueError('Índice de edição desatualizado. Execute ./engine/run project build.')
        unseen = (tuple(index['concealed']),) if 'concealed' in index else ()
        # A publicação inclui a sobreposição regional. Não a confunda com uma base sem ela.
        key = 'partida' if project.world_path() else (index['layout'], (), *unseen)
        self.house = self.items[key] = Package(key, path, index)

    def complete(self, job):
        """Publica a cena completa; devolve o pacote dela e o documento que representa."""
        while True:
            if job.halted:
                projects._cleanup_staging(project.ROOT)
                raise ValueError('Preparo cancelado.')
            doc = read(project.world_path())
            try:
                oven.apart(job, publish, ())
            except guide.Refused as error:
                if job.halted:
                    projects._cleanup_staging(project.ROOT)
                    raise
                if doc._fresh() and not error.told[0].startswith('O mundo mudou durante o preparo.'):
                    raise
                continue
            if job.halted:
                projects._cleanup_staging(project.ROOT)
                raise ValueError('Preparo cancelado.')
            with publication_lock():
                if not pack.world_current():
                    continue
                self._link()
                built = doc._candidate(house.read_json(project.BUILD / 'dev' / 'mundo-base.json'))
                return self.house, built

    def stored(self, doc):
        """A base completa deste documento, se a despensa a guarda."""
        key = content(doc, None, studio.contents(doc.data))
        source = self.pantry.find(self.pantry.name(key, regional=True))
        return source and self.adopt(key, source)

    def published(self, doc):
        """A sobreposição da partida só vale para o documento que a gerou."""
        if self.house is None:
            return None
        path = self.house.path.with_suffix('.studio')
        if not (path.is_file() and pack.world_current() and doc._fresh() and path.samefile(project.BUILD / 'casa.studio')):
            return None
        with path.open('rb') as file:
            table = json.loads(world_delta.block(file))
            offset = file.tell()
            meta = table.get('regional')
            fields = {}
            if meta and (housing := meta.get('housing')) and housing.get('fields'):
                file.seek(struct.unpack('<I', file.read(4))[0], 1)
                size, = struct.unpack('<I', file.read(4))
                start = file.tell()
                order = housing['order'] or [None]
                for item in housing['fields']:
                    if item['offset'] < meta['sectors'] or item['offset'] + item['bytes'] > size:
                        raise ValueError('Campo de luz regional truncado')
                    file.seek(start + item['offset'])
                    field = file.read(item['bytes'])
                    if len(field) != item['bytes']:
                        raise ValueError('Campo de luz regional truncado')
                    fields[order[item['volume']]] = field
        return table, dict(path=str(path), offset=offset), fields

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

    def _make_preview(self, job):
        """Uma base completa já pronta dispensa a prévia; sem ela, gere só a região visível."""
        doc, d, region = job.arguments
        if 'abertura' in job.owners:
            key = job.key[1]
            source = self.pantry.find(self.pantry.name(key, regional=True))
            if source and (package := self.adopt(key, source)):
                return package
            if package := self._reopen(doc, job):
                return package
        path = self._new()
        try:
            oven.apart(job, generate_preview, (doc, d, region, path))
            package = Package(job.key, path, house.read_json(path.with_suffix('.edit.json')), partial=True)
        except BaseException:
            self._erase(path)
            raise
        self.items[job.key] = package
        return package

    def _make(self, job):
        if job.key[0] == PREVIEW:
            return self._make_preview(job)
        doc, plan, _ = job.arguments
        name = self.pantry.name(job.key, regional=bool(plan is None and doc.world and doc.world['enabled']))
        if (stored := self.pantry.find(name)) and (package := self.adopt(job.key, stored)):
            return package
        if plan is None and doc.world and doc.world['enabled'] and 'abertura' in job.owners:
            package = self._reopen(doc, job)
            if package:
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

    def _reopen(self, doc, job):
        """A base servida na última sessão ainda vale? Reaplique só as diferenças do documento salvo."""
        def check():
            if job.halted:
                raise ValueError('Abertura cancelada.')
        for snapshot in self.pantry.directory.glob('*/pacote.source.json'):
            check()
            try:
                saved = house.read_json(snapshot)
                if saved['path'] != str(doc.path):
                    continue
                before = doc._candidate(saved['data'])
                current = plan_signatures(before)
                changed = {name for name, token in current.items() if saved['plans'].get(name) != token}
                key = content(before, None, studio.contents(before.data), plans=saved['plans'])
            except (OSError, ValueError, KeyError, TypeError):
                continue
            if self.pantry.name(key, regional=True) != snapshot.parent.name:
                continue
            source = self.pantry.find(snapshot.parent.name)
            if source is None:
                continue
            job.stage = 'Atualizando regiões do mundo'
            base = self.get(key) or self.adopt(key, source)
            if base:
                primary = occurrence.primary(doc) if base.index.get('primary') is not None else None
                change = world_delta.prepare(before, doc, base, check, primary=primary, changed_plans=changed)
                if change is not None:
                    return Package(base.key, base.path, base.index, change)

    def adopt(self, key, source):
        """Usa um pacote preparado fora daqui; o vínculo o conserva se um novo preparo o trocar."""
        index = bake.require_base(source, source.with_suffix('.edit.json'))
        path = self._new()
        path.hardlink_to(source)
        if not {'absent', 'lamps', 'sound'} <= index.keys() or index['bytes'] != path.stat().st_size:
            path.unlink()
            return None
        for suffix in ('.sectors','.texhi','.estrutura'):
            derived = source.with_suffix(suffix)
            if derived.is_file():
                path.with_suffix(suffix).hardlink_to(derived)
        self.items[key] = Package(key, path, index)
        return self.items[key]

    def trim(self, used):
        used = {*([self.house.key] if self.house else ()), *used}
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
        self.cancel_preview = None
        self.partial_world = None
        self.drawn = None
        self.texture_probe = self.texture_attempt = None
        self.patched = False
        self.base = None  # Geração da cena completa, enquanto a vista mostra a prévia.
        self.models = self.catalog = None
        self.plant_models = None
        self.delivered_height_grid = None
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
        self.terrain_proposal = None  # Uma recarga invalida a prévia de relevo.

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

    def _check_cancel(self):
        if self.cancel_preview is not None and self.cancel_preview.is_set():
            self.leave()
            raise ValueError('Prévia cancelada.')

    def settled(self, *, wait=False, report=False):
        """Se o pacote pedido já pode ser usado. Uma falha só interrompe quem a relata."""
        if self.pending is None:
            return True
        job = self.pending
        if wait and self.cancel_preview is not None:
            while not job.finished.wait(.1):
                self._check_cancel()
        elif wait:
            job.finished.wait()
        elif not (job.done() and (report or not job.error)):
            return False
        self.pending = None
        if job.error:
            raise job.error
        return True

    def resources(self, doc, d, created=(), playable=True, *, lots=None, hits=None, wait=False, report=False, items=None,
                  moved=(), world_report=None):
        root = self.root
        hits = self.hits if hits is None else hits
        plan = None if root is None else construction.plan(doc, root, hits)
        if items is None:
            items = studio.entities(doc, d)
        self._check_cancel()
        package, fresh, ready = self.package, False, True
        change = package.opening
        published, drawn = None, self.drawn
        partial = root is None and package.partial
        if (job := self.base) and report and job.done() and job.error:
            self.base = None
            raise job.error
        if root is None:
            current = copy(doc)
            current.data = dict(doc.data, studio=d)
            if partial and job and job.done() and not job.error:
                # A cena completa chegou: troque a prévia e reaplique o rascunho sobre ela.
                package, drawn = job.result
                partial, fresh, change = False, True, None
                if (self.document._fresh() and dict(current.data, studio=None) == dict(drawn.data, studio=None)
                        and d == studio.contents(drawn.data)):
                    if published := self.packages.published(self.document):
                        drawn = None
            if partial:
                if self.partial_world is not None and self.partial_world != doc.world:
                    region = tuple(package.index['preview']['region'])
                    key = (PREVIEW, content(current, None, d))
                    updated = self.packages.get(key)
                    if updated is None:
                        self._check_cancel()
                        self.leave()
                        self.pending = self.packages.oven.order(key, (current, d, region), 'vista', urgent=True)
                        self.settled(wait=True)
                        updated = self.packages.get(key)
                    fresh = updated.path != package.path
                    package = updated
                change, ready = None, False
            elif published:
                pass
            elif drawn is None and package is self.packages.house:
                published = self.packages.published(doc)
                if published is None:
                    raise ValueError('O mundo mudou durante a abertura. Reabra o projeto.')
            elif drawn is not None and not self.pending:
                self.terrain_stage, self.terrain_share = 'Atualizando regiões', .45
                primary = occurrence.primary(current) if package.index.get('primary') is not None else None
                change = world_delta.prepare(drawn, current, package, self._check_cancel, world_report,
                                             primary=primary)
            elif drawn is None and change is None and package.index.get('source_stamps'):
                # O cache guarda a base imutável; a primeira resposta pode já precisar de texturas novas.
                change = world_delta.prepare(current, current, package, self._check_cancel,
                                             primary=package.index.get('primary'))
        if published:
            table, location, fields = published
            package = Package(package.key, package.path, package.index, fields=fields)
        elif change is not None:
            meta, binary, index = change
            fields = world_delta.light_fields(meta, binary, package.fields)
            # Não prenda uma pincelada ou a malha de um bairro inteiro por causa de um volume.
            package = Package(package.key, package.path, index,
                              fields={k: bytes(v) if isinstance(v, memoryview) else v for k, v in fields.items()})
        elif not partial:
            key = content(doc, plan, d)
            self.prepare(key, doc, plan, d)
            ready = self.settled(wait=wait, report=report)
            if ready and (key != package.key or self.patched):
                package, fresh = self.packages.get(key), True
        self._check_cancel()
        if self.cancel_preview is not None:
            self.terrain_stage, self.terrain_share = 'Preparando a vista', .99
        previous = None if fresh else self.models
        if root is None:
            data, payload, model_key = neighborhood.table(doc, d, items, package.index, package.index.get('primary'),
                                                          previous, ready=ready,
                                                          packed=table if published else None)
        else:
            packed = None
            if previous is None and ready and package is self.packages.house and doc is self.document:
                packed = pack.prepared_studio(doc)
            data, payload, model_key = stage.prepare(doc, d, root, items, package.index, previous,
                                                     ready=ready, packed=packed)
        if self.catalog != d['imports']:
            data['catalog'] = library.catalog(doc.path, d, items)
            if root is None and is_world(doc.path):
                if self.plant_models is None:
                    self.plant_models = [file.relative_to(project.MODELS).as_posix()
                                         for file in project.MODELS.rglob('*.glb') if file.is_file()]
                # Só os nomes: a janela pede a miniatura de cada modelo quando ele aparece no seletor.
                data['plant_models'] = library.choices(d['imports'], self.plant_models)
        if fresh:
            by_path = {item['path']: item for item in package.index['objects']}
            data.update(package=str(package.path), ranges=[by_path[path] for path in self.pieces])
        draft = dict(d)
        if doc.neighborhood:
            draft['buildings'] = doc.data['buildings'] if lots is None else lots
            data['district'] = dict(neighborhood.sheet(doc), world=is_world(doc.path))
        if root is None:
            data.update(sheet=None, origin=[0, 0, 0], problems=[])
            # O rascunho abaixo só guarda instâncias autoradas. As geradas
            # também precisam aparecer no Studio sem virar edições manuais.
            for ident in data['studio']['instances']:
                if ident not in d['instances']:
                    data['entities'][ident]['placed'] = True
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
        data.update(studio=draft, clips=acoustics.clips(), created=created, playable=playable,
                    pending=not ready and not partial, source=self.source, movements=cast.movements())
        if partial:
            data.update(partial=True, base='preparando' if self.base else 'falhou')
            data['district']['preview'] = package.index['preview']['region']
        elif job and not (job.done() and not job.error) and self.base:
            data['base'] = 'preparando'
        extra = b''
        if root is None:
            import terrain_block
            import terrain_grid
            # O bloco de alturas é anexado após os modelos; o JSON leva só o resumo do relevo.
            self._check_cancel()
            initial = self.drawn is None or fresh
            if change is not None:
                if self.drawn is None:
                    # A primeira grade já vem completa e atual; não aplique recortes antes de ela existir.
                    meta = dict(meta, terrain=[])
                    meta.pop('strips', None)
                    meta.pop('layout', None)
                    meta.pop('palette', None)
                    binary = memoryview(binary)[:world_delta.prefix_size(meta)]
                data['regional'] = meta
                extra = struct.pack('<I', len(binary)) + binary
            if published:
                data.update(published=location, height_grid=table['height_grid'])
                if 'regional' in table:
                    data['regional'] = table['regional']
            elif initial and 'housing' in package.index:
                if change is None:
                    data['regional'] = dict(sectors=0, removed=[], terrain=[])
                    extra = struct.pack('<I', 0)
                data['regional'].setdefault('housing', package.index['housing'])
            if not published and (change is None or self.drawn is None):
                within = sectors.Region(*data['district']['preview']) if partial else None
                extra += terrain_block.attach(data, doc.world, check_cancel=self._check_cancel, within=within)
                terrain_block.attach_profiles(data, doc)
            world = doc.world
            data['terrain_info'] = {} if world is None else dict(
                id=world['id'], enabled=world['enabled'], grid=world['grid'], material=world['material'],
                spawn=world['spawn'], layers=[layer['id'] for layer in world['layers']],
                estimate=terrain_grid.estimate(world['grid']),
                layer_info=[dict(id=layer['id'], stage=layer['stage'], enabled=layer['enabled'],
                                 **({'mask': layer['mask']} if 'mask' in layer else {}))
                            for layer in world['layers']])
            if world is not None:
                import pcg_schema
                data['terrain_info'].update(pcg=world.get('pcg', {}), pcg_catalog=pcg_schema.CATALOG)
                if world['enabled']:
                    import terrain_access
                    data['terrain_info'].update(infrastructure=world.get('infrastructure', {}),
                                                proposals=terrain_access.defaults(doc))
                from change import biome_preset
                try:
                    data['terrain_info']['preset'] = biome_preset()
                except (OSError, ValueError) as error:
                    data['terrain_info']['preset_error'] = str(error)
                if world['enabled'] and 'surface' in world:
                    data['terrain_info']['surface'] = world['surface']
                    data['terrain_info']['atlas'] = neighborhood.terrain_budget(doc, d, world)
                else:
                    data['terrain_info']['atlas'] = neighborhood.terrain_capacity(doc, d)
        if world_report is not None:
            # A luz e as coberturas podem alcançar vizinhas além da estimativa da operação.
            if change is not None:
                world_report = dict(world_report, regions=[cut['region'] for cut in meta['terrain']])
            data['terrain_report'] = world_report
        response = stage.block(data)
        if not published:
            response += struct.pack('<I', len(payload)) + payload + extra
        # Só avançar os caches do protocolo quando a resposta toda estiver pronta.
        if 'height_grid' in data:
            self.delivered_height_grid = data['height_grid']
        if root is None and self.package.partial and not package.partial:
            self.base, self.drawn = None, drawn
        if root is None and ready:
            self.drawn = current
            self.texture_probe = self.texture_attempt = None
            self.patched = bool(published) or (change is not None and (
                self.patched or bool(binary) or bool(meta['removed']) or 'exterior' in meta or 'housing' in meta))
        self.models, self.catalog, self.package, self.hits = model_key, d['imports'], package, hits
        self.partial_world = doc.world if package.partial else None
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
            world = editing.follow_lots(self.document, doc)
            if world is not None:
                doc = doc._candidate(dict(doc.data, world=world), trusted=True)
        if changes:
            doc = doc._candidate(self.document._stage(changes, base=doc)[1])
        if layout is not None:
            data = deepcopy(doc.data)
            construction.stage(doc, data, self.root, layout)
            doc = doc._candidate(data)
        return doc

    def _import_operation(self, action):
        if self.document.world is None:
            raise ValueError('Importar alturas exige um mundo. Crie o mundo antes.')
        import terrain_ops
        return terrain_ops.import_operation(self.document.world, action['input'], action['spec'], action.get('confirm_loss'))

    def edit(self, command, rows):
        if self.terrain_proposal is not None:
            raise ValueError(_TERRAIN_PENDING)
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
        _, document = self.document.commit('apply', proposal, self.author)
        self.load(document)
        return self.snapshot()

    def _await_base(self):
        """O relevo recompõe regiões sobre a base completa: espere-a, cancelável, sem gerar outra."""
        if self.root is not None or not self.package.partial:
            return
        job = self.base
        if job is None:
            raise ValueError('A cena completa não foi preparada. Use Arquivo > Reabrir do disco para tentar novamente.')
        while not job.finished.wait(.1):
            self._check_cancel()
            self.terrain_stage, self.terrain_share = 'Concluindo o restante do mundo', job.share
        if job.error:
            raise job.error

    def world_edit(self, command, rows):
        """Prévia, salvamento e cancelamento do relevo do bairro; só o apply grava."""
        if self.root is not None:
            raise ValueError('O relevo se edita com o bairro inteiro aberto; saia da casa.')
        if not self.document.neighborhood:
            raise ValueError('Uma planta não tem relevo; abra um bairro.')
        if command == 'world-preview':
            op = json.loads(rows.pop())['action']
            job = self.base
            local_stroke = (op.get('op') == 'stroke' and self.package.partial
                            and not (job and job.done() and not job.error))
            if not local_stroke:
                self._await_base()
            if op.get('op') == 'import' and 'input' in op:
                op = self._import_operation(op)
            if op.get('op') == 'plant':
                import bar_cmd_pcg
                graphs = self.document.world.get('pcg', {}).get('graphs', {})
                number = 1
                while f'pincel-{number}' in graphs:
                    number += 1
                params = {k: v for k, v in op.items() if k != 'op'}
                params['id'] = f'pincel-{number}'
                op = bar_cmd_pcg.execute(self.document, 'scatter forest', params)['steps'][0]['world']
            proposal, candidate = self.document.world_preview(op)
            if local_stroke:
                import terrain_grid
                affected = regional_changes.regions(self.document, candidate, proposal['world_summary'])
                grid = candidate.world['grid']
                nx, nz = terrain_grid.validate_grid(grid)
                ox, oz = grid['origin']
                spacing = grid['spacing']
                region = sectors.Region(*self.package.index['preview']['region'])
                delivered = set(region.cells(grid['region'] * spacing,
                                             (ox, oz, ox + nx * spacing, oz + nz * spacing), (ox, oz)))
                if affected is None or not affected <= delivered:
                    raise ValueError('A pincelada alcança uma região ainda não preparada. Aguarde a cena completa ou pinte mais perto.')
            self._check_cancel()
            response = self.resources(candidate, studio.contents(candidate.data), playable=False, wait=True,
                                      world_report=proposal['world_summary'])
            self.terrain_proposal = proposal
            return response
        if command == 'world-apply':
            if self.terrain_proposal is None:
                raise ValueError('Não há prévia de relevo para salvar. Gere a prévia antes.')
            _, document = self.document.commit('apply', self.terrain_proposal, self.author)
            self.load(document)
            return self.snapshot()
        response = self.resources(self.document, studio.contents(self.document.data), wait=True)
        self.terrain_proposal = None
        return response

    def world_export(self, rows):
        """Exporta o relevo do bairro para um arquivo novo; não altera o mundo nem o histórico."""
        if self.root is not None:
            raise ValueError('O relevo se exporta com o bairro inteiro aberto; saia da casa.')
        if not self.document.neighborhood:
            raise ValueError('Uma planta não tem relevo; abra um bairro.')
        if self.document.world is None:
            raise ValueError('Sem mundo: nada para exportar.')
        if self.terrain_proposal is not None:
            raise ValueError(_TERRAIN_PENDING)
        import change
        action = json.loads(rows.pop())['action']
        change.export_terrain(self.document.world, action['spec'], Path(action['output']), action['confirm_loss'])
        return self.resources(self.document, studio.contents(self.document.data), wait=True)

    def travel(self, command):
        """Desfaz ou refaz uma publicação desta janela, sem trocar de lugar."""
        if self.terrain_proposal is not None:
            raise ValueError(_TERRAIN_PENDING)
        verb = 'Desfazer' if command == 'undo' else 'Refazer'
        if not self.document.own(self.author)[command]:
            raise ValueError(f'{verb} só alcança o que foi salvo desde que o editor abriu.')
        entry = self.document.stacks[command][-1]
        if self.root is not None and editing.removes_home(entry, self.root):
            raise ValueError(f'{verb} esta gravação tiraria do bairro a casa {self.root}, que está aberta. {_ELSEWHERE}')
        _, document = self.document.commit(command, author=self.author)
        self.load(document)
        return self.snapshot()


class Session:
    """Ordens da janela. O lugar aberto muda por inteiro ou não muda."""

    def __init__(self, directory, *, progressive=False):
        """`progressive`: a cena completa do mundo ainda não foi publicada; abra pela prévia e conclua à parte."""
        self.packages = Packages(directory, publication=not progressive)
        self.progressive, self.final = progressive, None
        self.background = oven.Oven(self.packages.complete) if progressive else None
        self.desk = occurrence_editing.Desk(directory)
        self.shelf = species.Shelf(project.CREATURES, project.SCENES, directory, project.BUILD / 'especies')
        self.cast = cast.Shelf()
        self.loading = None  # Geração do próximo lugar.
        self.terrain_worker = ThreadPoolExecutor(max_workers=1, thread_name_prefix='relevo')
        self.terrain_work = None
        self.created = None  # Bairro criado por um `open` ainda em curso.
        self.view = None
        self.author = uuid4().hex
        self.intelligence = None
        self.trial_executor = None
        self.trial = None

    def __enter__(self):
        return self

    def __exit__(self, *_):
        Session._close_intelligence(self)
        if self.terrain_work:
            candidate, _ = self.terrain_work
            if candidate.cancel_preview is not None:
                candidate.cancel_preview.set()
        if self.background:
            # Antes do relevo: a tarefa dele pode estar esperando a cena completa, que fecha como cancelada.
            if self.final and not self.final.done():
                self.background.release(self.final, 'sessao')
            self.background.close()
        # A tarefa de relevo ainda pode estar esperando o gerador de pacotes.
        self.terrain_worker.shutdown()
        self.cast.close()
        self.packages.oven.close()

    def locate(self, place, wait=False):
        """Monta à parte a vista de um lugar; None enquanto o pacote dele é gerado."""
        path = occurrence._resolve_scene_path(place['source'])
        if not path.is_file():
            raise ValueError('o arquivo não existe')
        # A vista fixa as próprias pilhas de histórico, não as da consulta de ocorrências.
        document = copy(self.desk.world_document()) if is_world(path) else read(path)
        homes = district.homes(document.buildings)
        root = place['casa'] if 'casa' in place else None if is_world(path) else next(iter(homes), None)
        if root is None and not document.neighborhood:
            raise ValueError('uma planta não tem bairro para abrir inteiro')
        if root is not None and root not in homes:
            raise ValueError(f'casa jogável não encontrada: {root}')
        d = studio.contents(document.data)
        studio.validate(document, d)
        package = self.package(document, root, d, wait)
        return package and View(document, root, package, self.packages, self.author)

    def unconcluded(self):
        """A cena completa do mundo ainda não saiu nesta sessão."""
        return self.progressive and not (self.final and self.final.done() and not self.final.error)

    def conclude(self):
        """Pede a cena completa em segundo plano; depois de uma falha, pede de novo."""
        if self.unconcluded() and (self.final is None or self.final.done()):
            self.final = self.background.order('cena', (), 'sessao')

    def package(self, document, root, d, wait):
        area = root is None and is_world(document.path) and document.world and document.world['enabled']
        if self.view is None and area and self.packages.house and 'housing' in self.packages.house.index:
            return self.packages.house
        plan = None
        if root is not None:
            prefix = root + '/'
            pieces = {name.removeprefix(prefix) for name, entity in document.buildings[root].entities.items()
                      if entity.kind == 'asset'}
            if not project.world_path() and pieces == {item['path'] for item in self.packages.house.index['objects']}:
                return self.packages.house
            plan = construction.plan(document, root, [])
        key = content(document, plan, d)
        if package := self.packages.get(key):
            return package
        order, arguments = key, (document, plan, d)
        if area and self.unconcluded():
            order, arguments = (PREVIEW, key), (document, d, visible_region(document))
            if package := self.packages.get(order):
                return package
        if not self.loading or self.loading.key != order:
            prepared = self.desk.prepared(document) if root is None else None
            if prepared and (package := self.packages.adopt(key, prepared)):
                return package
            self.stay()
            self.loading = self.packages.oven.order(order, arguments, 'abertura', urgent=True)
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
        self.conclude()
        if self.unconcluded():
            view.base = self.final
        # A primeira vista já foi escolhida antes de criar o renderizador.
        loaded = self.view.package if self.view else view.package
        data = view.header(None if self.view and self.view.patched else loaded.path) + view.snapshot()
        if self.view:
            Session._close_intelligence(self)
            self.view.leave()
        self.stay()
        self.view, self.created = view, None
        return data

    def open(self, place):
        born = None
        if 'new' in place:
            path = occurrence._resolve_scene_path(name_key(place['new'], 'bairro', 'nome') + '.json')
            if path != self.created:
                if place.get('empty') is True:
                    path = district.start_empty(place['new'])
                else:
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

    def _poll_terrain(self):
        """0: trabalhando; 1: resposta completa; 2: cancelada, sem trocar os caches da janela."""
        if not self.terrain_work:
            raise ValueError('Não há trabalho de relevo em curso.')
        candidate, future = self.terrain_work
        stop = candidate.cancel_preview
        if not future.done():
            job = candidate.pending
            if job:
                return struct.pack('<I', 0) + waiting(job)
            return struct.pack('<I', 0) + text(candidate.terrain_stage) + struct.pack('<f', candidate.terrain_share)
        self.terrain_work = None
        if stop is not None and stop.is_set():
            return struct.pack('<I', 2)
        response = future.result()
        candidate.cancel_preview = None
        self.view = candidate
        return struct.pack('<I', 1) + response

    def _close_intelligence(self):
        trial = getattr(self, 'trial', None)
        if trial is not None:
            trial[1].cancel()
        executor = getattr(self, 'trial_executor', None)
        if executor is not None:
            executor.shutdown(wait=True, cancel_futures=True)
        self.trial = None
        self.trial_executor = None
        if getattr(self, 'intelligence', None) is not None:
            self.intelligence.close()
            self.intelligence = None

    def _intelligence(self, action, scene):
        import intelligence_studio
        import intelligence_trial

        if not scene.is_relative_to(Path(project.ROOT).resolve()):
            raise Invalid('inteligencia', 'scene', 'cena fora do projeto', 'Abra uma cena do projeto',
                          code='invalid_intelligence_request')
        if getattr(self, 'intelligence', None) is not None and self.intelligence.scene != scene:
            Session._close_intelligence(self)
        if getattr(self, 'intelligence', None) is None:
            self.intelligence = intelligence_studio.Studio(author=self.author, scene=scene)
        op = action.get('op') if isinstance(action, dict) else None
        if op == 'poll' and action.get('task') == 'trial' and set(action) == {'op', 'task'}:
            trial = getattr(self, 'trial', None)
            if trial is None:
                raise Invalid('inteligencia', 'trial', 'ensaio ausente', 'Inicie um ensaio',
                              code='invalid_intelligence_request')
            future, _, trial_op = trial
            if not future.done():
                return {'ok': True, 'trial': {'state': 'running', 'op': trial_op}}
            self.trial = None
            try:
                report = future.result()['report']
            except Invalid as error:
                return {'ok': True, 'trial': {'state': 'failed', 'op': trial_op,
                                              **{name: error.detail[name] for name in ('code', 'cause', 'fix')}}}
            return {'ok': True, 'trial': {'state': 'completed', 'op': trial_op, 'report': report}}
        if op in ('simulate', 'explain', 'replay', 'bench'):
            if getattr(self, 'trial', None) is not None:
                raise Invalid('inteligencia', 'trial', 'ensaio pendente', 'Consulte o ensaio',
                              code='invalid_intelligence_request')
            if getattr(self, 'trial_executor', None) is None:
                self.trial_executor = ThreadPoolExecutor(max_workers=1, thread_name_prefix='ensaio')
            control = intelligence_trial.TrialControl()
            future = self.trial_executor.submit(self.intelligence.request, action, trial_control=control)
            self.trial = (future, control, op)
            return {'ok': True, 'trial': {'state': 'running', 'op': op}}
        return self.intelligence.request(action)

    def request(self, command, active, rows):
        view = self.view
        if command == 'world-poll':
            return self._poll_terrain()
        if self.terrain_work:
            candidate, _ = self.terrain_work
            if command == 'world-cancel' and candidate.cancel_preview is not None:
                candidate.cancel_preview.set()
                return b''
            raise ValueError('Aguarde a conclusão do trabalho de relevo.')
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
        if command == 'vehicle':
            import vehicle_authoring
            return stage.block(vehicle_authoring.request(json.loads(rows.pop())))
        if command == 'animation':
            import animation_library
            return stage.block(animation_library.request(json.loads(rows.pop())))
        if command == 'intelligence':
            action = json.loads(rows.pop())
            try:
                scene = Path(view.document.path if view is not None else (project.world_path() or project.PLAN)).resolve()
                return stage.block(Session._intelligence(self, action, scene))
            except Invalid as error:
                return stage.block(dict(ok=False, **{name: error.detail[name] for name in ('code', 'cause', 'fix')}))
        if command == 'shaders':
            compile_shaders()
            return b''
        if command == 'thumbnail':
            try:
                picture = library.thumbnail(json.loads(rows.pop())['resource'])
            except FAILURES as error:
                picture = guide.explain(error)[0]  # O seletor mostra o motivo no lugar da imagem.
            return stage.block(picture)
        if active != view.active:
            raise ValueError('Só open troca de lugar; a vista pedida não é a que está aberta')
        if command == 'textures':
            if view.package.partial:
                return struct.pack('<I', 0)
            # Esperar duas leituras iguais evita abrir uma imagem no meio da gravação.
            changed = world_sources.changes(view.package.index.get('source_stamps', {}))
            ready = bool(changed) and changed == view.texture_probe and changed != view.texture_attempt
            view.texture_probe = changed
            if ready:
                # Uma fonte inválida só volta a ser tentada quando o arquivo mudar de novo.
                view.texture_attempt = changed
            return struct.pack('<I', ready)
        if command == 'world-textures':
            if (view.root is not None or view.pending or self.loading or view.terrain_proposal is not None
                    or view.package.partial):
                raise ValueError('Conclua a prévia e abra o mundo para atualizar as texturas.')
            candidate = copy(view)
            candidate.terrain_stage, candidate.terrain_share = 'Atualizando materiais', 0.
            self.terrain_work = candidate, self.terrain_worker.submit(candidate.edit, 'show', rows)
            return b''
        if command == 'world-export':
            return view.world_export(rows)
        if command == 'ready':
            job = view.pending or view.base
            return struct.pack('<I', job is None or job.done()) + waiting(job)
        if command in ('world-preview', 'world-apply', 'world-cancel'):
            if view.pending or self.loading:
                raise ValueError('Aguarde a geração da cena antes de editar o relevo.')
            if command == 'world-preview' and view.terrain_proposal is not None:
                raise ValueError(_TERRAIN_PENDING)
            # O rascunho só substitui a vista ativa quando a janela recolhe o resultado.
            candidate = copy(view)
            candidate.terrain_stage = {'world-preview': 'Validando relevo', 'world-apply': 'Salvando relevo',
                                       'world-cancel': 'Restaurando relevo'}[command]
            candidate.terrain_share = 0.
            if command == 'world-preview':
                candidate.cancel_preview = Event()
            self.terrain_work = candidate, self.terrain_worker.submit(candidate.world_edit, command, rows)
            return b''
        if command in ('undo', 'redo'):
            return view.travel(command)
        if command in ('preview', 'apply', 'arrange', 'restore', 'construct', 'show', 'district'):
            return view.edit(command, rows)
        raise ValueError('Comando da janela desconhecido')

    def serve(self, channel, opening):
        # Canal privado herdado pelo processo SDL; logs do jogo não fazem parte do protocolo.
        with channel.makefile('rb') as stream:
            try:
                channel.sendall(opening)
                first = stream.readline()
            except ConnectionError:
                return  # A janela saiu enquanto carregava a cena; o código de saída dela diz se foi falha.
            for line in chain((first,), stream):
                if not line.endswith(b'\n'):
                    return
                command, active, size = line.decode('ascii').split()
                rows = []
                for _ in range(int(size)):
                    row = stream.readline()
                    if not row.endswith(b'\n'):
                        return
                    rows.append(row)
                try:
                    response = self.request(command, int(active), rows)
                except FAILURES as error:
                    cause, fix = guide.explain(error)
                    response = text(cause) + text(fix)
                else:
                    channel.sendall(text(''))
                # A tarefa de relevo pode estar usando outro pacote durante a troca.
                if not self.terrain_work:
                    self.packages.trim({*self.view.used(), *([self.loading.key] if self.loading else ())})
                channel.sendall(response)
                del response


class Stopped(Exception):
    """A janela saiu antes da edição: de volta aos projetos (`reopen`) ou fechada, com a última tentativa `failed`."""

    def __init__(self, reopen, failed=False):
        super().__init__()
        self.reopen, self.failed = reopen, failed


class Waiting:
    """Conversa com a janela enquanto o projeto é preparado: linhas JSON, antes do protocolo de `Session.serve`."""

    def __init__(self, channel):
        self.channel, self.shown, self.failed = channel, None, False
        self.name, self.folder = project.name(), str(project.ROOT)

    def _send(self, line):
        try:
            projects.send_line(self.channel, line)
        except ConnectionError:
            raise Stopped(False, self.failed) from None

    def show(self, stage, share=None):
        line = dict(preparando=dict(nome=self.name, pasta=self.folder, etapa=stage, progresso=share))
        if line != self.shown:
            self._send(line)
            self.shown = line

    def poll(self, timeout=None):
        """Próxima ordem da janela, ou None no fim do prazo. Cancelar e fechar interrompem a abertura."""
        if not select.select([self.channel], [], [], timeout)[0]:
            return None
        line = bytearray()
        try:
            # Um byte por vez: o que vier depois da linha já pertence a `Session.serve`.
            while (byte := self.channel.recv(1)) != b'\n':
                if not byte:
                    raise Stopped(False, self.failed)
                line += byte
        except ConnectionError:
            raise Stopped(False, self.failed) from None
        order = json.loads(line)['op']
        if order == 'cancelar':
            raise Stopped(True)
        return order

    def expect(self, order):
        while self.poll() != order:
            pass

    def ready(self, path):
        self._send(dict(pronto=str(path)))
        self.expect('abrir')

    def fail(self, error):
        """Mostra a falha e volta quando a janela pedir outra tentativa."""
        cause, fix = guide.explain(error)
        print(f'Editor: {cause}', file=sys.stderr, flush=True)
        self.failed, self.shown = True, None
        self._send(dict(falha=dict(nome=self.name, causa=cause, correcao=fix)))
        self.expect('tentar')
        self.failed = False


def ready_packages(waiting):
    """Só libere a edição com a publicação integral, inclusive na primeira abertura."""
    if pack.stale():
        # Em outro processo: a janela pode desistir no meio.
        outcome = projects.prepare_project(waiting.folder, waiting.name, waiting.channel)
        if outcome in ('cancelado', 'fechado'):
            raise Stopped(outcome == 'cancelado')
        if error := outcome.get('erro'):
            raise guide.Refused(error['causa'], error['correcao'])
        return True
    return False


def ready_scene(session, place, waiting):
    """Cabeçalho e retrato do lugar; a janela acompanha a geração e pode desistir dela."""
    while (opening := session.enter(place)) is None:
        while not session.loading.done():
            waiting.show(session.loading.stage or 'Gerando a cena do lugar', session.loading.share)
            waiting.poll(.05)
    return opening


def attend(channel, place, new_path, mark):
    """Prepara o projeto à vista da janela, com nova tentativa a cada falha, e atende a edição."""
    waiting = Waiting(channel)
    while True:
        waiting.show('Verificando pacotes')
        with ExitStack() as stack:
            try:
                rebuilt = ready_packages(waiting)
                projects.mark_opened(project.ROOT)
                if new_path:
                    district.start(new_path)
                    new_path = None  # Uma nova tentativa abre o bairro já criado.
                dev_dir = project.BUILD / 'dev'
                dev_dir.mkdir(parents=True, exist_ok=True)
                directory = stack.enter_context(TemporaryDirectory(dir=dev_dir, prefix='planta-'))
                session = stack.enter_context(Session(Path(directory)))
                if not rebuilt:
                    pack.refresh_campaign(session.desk.world_document() if project.world_path() else None)
                mark('pacotes prontos')
                opening = ready_scene(session, place, waiting)
                mark('cena pronta')
            except FAILURES as error:
                failure = error
            else:
                waiting.ready(session.view.package.path)
                session.serve(channel, opening)
                return
        waiting.fail(failure)


def open_editor(place, validation, *, new_path=None):
    """Abre a janela na hora e prepara o projeto com ela à vista; devolve o código de saída."""
    import climate_assets
    import native_module
    started = time.monotonic()

    def mark(step):
        print(f'[abertura] {step}: {time.monotonic() - started:.2f} s', file=sys.stderr, flush=True)

    command = [BUILD / ENGINE_EXE, *native_module.arguments(), '--packages', str(project.BUILD)]
    if validation:
        command.append('--validation')
    channel, window = ipc.launch_channel(command, '--editor-fd', env=climate_assets.runtime_env())
    mark('janela lançada')
    reopen = failed = False
    try:
        with channel:
            attend(channel, place, new_path, mark)
    except Stopped as stop:
        reopen, failed = stop.reopen, stop.failed
    except ConnectionError:
        failed = True
    finally:
        status = ipc.finish_window(window)
    return REOPEN_PROJECTS if reopen else status or int(failed)


def main():
    oven.limit_workers()
    parser = argparse.ArgumentParser(prog='./engine/run editor', description='Editar casas, bairros e ocorrências em 3D')
    source = parser.add_mutually_exclusive_group()
    source.add_argument('--plan', type=Path, default=None)
    source.add_argument('--district', type=Path)
    source.add_argument('--new', type=Path, metavar='ARQUIVO', help='Criar um bairro com uma casa jogável e abri-lo')
    parser.add_argument('--projects', action='store_true', help='Abrir a tela de projetos')
    parser.add_argument('--house', help=authoring.OPTIONS['house'][1])
    parser.add_argument('--validation', action='store_true', help='Ativar validação Vulkan')
    test = parser.add_mutually_exclusive_group()
    test.add_argument('--campanha', action='store_true',
                      help='Jogar o mundo salvo na campanha de teste isolada, sem abrir o editor')
    test.add_argument('--continuar-campanha', action='store_true', help='Continuar a partida da campanha de teste')
    parser.add_argument('--inicio', type=float, nargs=3, metavar=('X', 'Z', 'GRAUS'),
                        help='Com --campanha: começar neste ponto do mundo, virado para o rumo')
    args = parser.parse_args()
    try:
        if args.inicio and not args.campanha:
            parser.error('--inicio vale só com --campanha')
        if args.campanha or args.continuar_campanha:
            return play_campaign(args.validation, resume=args.continuar_campanha, start=args.inicio)
        direct = bool(args.plan or args.district or args.new or os.environ.get('UMBRA_PROJECT'))
        if not args.projects and direct:
            place = starting_place(args.new or args.district or args.plan, args.house)
            code = open_editor(place, args.validation, new_path=args.new)
        else:
            projects.seed_default()
            chosen = None if args.projects else projects.last_opened()
            if chosen is None:
                chosen = projects.choose(tela='projetos')
                if chosen is None:
                    return 0
            os.environ['UMBRA_PROJECT'] = chosen
            code = open_editor(starting_place(house_id=args.house), args.validation)
        while code == REOPEN_PROJECTS:
            chosen = projects.choose(tela='projetos')
            if chosen is None:
                return 0
            os.environ['UMBRA_PROJECT'] = chosen
            code = open_editor(starting_place(), args.validation)
        return code
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f'Editor: {error}\n')


if __name__ == '__main__':
    sys.exit(main())
