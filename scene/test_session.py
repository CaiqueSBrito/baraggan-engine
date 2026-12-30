"""Sessão do editor pelo socket: abrir lugares, bairro em rascunho e ocorrências com ou sem casa.

`Window` lê os bytes na ordem de `Editor::enter`, `snapshot` e `resources`, e escreve como `Editor::request`.
"""
from copy import deepcopy
import json
from pathlib import Path
import socket
import struct
from tempfile import TemporaryDirectory
import threading
import time
import unittest
from unittest import mock

import bake
import district
import editing
import editor
import house
import library
import neighborhood
import neighborhood_check
import occurrence
import occurrence_editing
import oven
import project
import studio
import unity_finishes

SCENE = Path(__file__).resolve().parent
RESERVED = ['vidro', 'linho', 'atlas de evidências',
            'microdetalhe de madeira', 'microdetalhe de cal', 'microdetalhe de tecido']
MATERIALS = sorted(house.read_json(SCENE / 'scene.json')['materials'] | bake.architecture.MATERIALS)


def package(output, plans, layout, prefixed, *, write_studio=True, **extra):
    """Pacote com índice coerente e sem geometria: o preparo real levaria minutos."""
    objects = []
    for root, plan in plans.items():
        for spec in plan.assets:
            n = len(objects)
            objects.append(dict(path=spec['id'] if prefixed else spec['id'].removeprefix(root+'/'), body=n, bodies=1,
                                lamp=False, batch=n, count=1, vertex=3*n, vertices=3,
                                pose=[*map(float, spec['position']), spec.get('yaw', 0), spec.get('scale', 1)]))
    zones = sum(len(plan.zones) for plan in plans.values())
    layers = RESERVED + [f'procedural: {name}' for name in MATERIALS]
    layers += [''] * (unity_finishes.NATIVE_LAYER_LIMIT - len(layers))
    layers.extend(unity_finishes.catalog_names())
    index = dict(objects=objects, bytes=bake.HEADER.size, layout=layout, lamps=[], rooms={}, layers=layers,
                 sound=dict(bodies=[6]*(len(objects)+4), floors=[6]*zones, panes=[]), **extra)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(bake.MAGIC.ljust(bake.HEADER.size, b'\0'))
    output.with_suffix('.edit.json').write_text(json.dumps(index))
    if write_studio:
        output.with_suffix('.studio').write_bytes(b'')
    output.with_suffix('.estrutura').write_bytes(b'')


def bake_house(_scene, plan, _library, output, removed=(), report_path=None, progress=None, concealed=()):
    package(output, {plan.building.id: plan}, house.layout(plan.building), False)


def bake_area(source, _impacts, output, _library, primary='A', progress=None, *, for_editor=False):
    doc = source if isinstance(source, editing.Document) else editing.Document(source, neighborhood=True)
    plans, layout = neighborhood.houses(doc, primary)
    package(output, plans, layout, True, write_studio=not for_editor, **(dict(absent=[0, 4]) if primary is None else {}))
    if doc.world and doc.world['enabled']:
        # O caminho regional lê o sol, os triângulos e o atlas do VG10, mesmo nesta sessão isolada.
        from test_regional import package as regional_package
        index = house.read_json(output.with_suffix('.edit.json'))
        base = regional_package(output.parent, len(index['sound']['bodies']), output.name)
        index['bytes'] = output.stat().st_size
        index['layers'].extend(name for name in base.index['layers'] if name not in index['layers'])
        output.with_suffix('.edit.json').write_text(json.dumps(index))


def together(job, make, arguments):
    """No lugar de `oven.apart`: os preparos simulados não chegam a outro processo."""
    def progress(stage, share):
        job.stage, job.share = stage, share
    progress('Preparo simulado', .5)
    make(*arguments, progress)


class Window:
    """O lado C++ do canal."""

    def __init__(self, session, place):
        opening = session.enter(place) or session.enter(place, wait=True)
        self.channel, server = socket.socketpair()
        self.stream = self.channel.makefile('rb')

        def serve():
            with server:
                session.serve(server, opening)
        self.thread = threading.Thread(target=serve, daemon=True)
        self.thread.start()
        self.load(str(session.view.package.path))
        self.pieces = []
        self.enter()

    def close(self):
        self.stream.close()
        self.channel.close()
        self.thread.join(10)

    def integer(self):
        return struct.unpack('<I', self.stream.read(4))[0]

    def text(self):
        return self.stream.read(self.integer()).decode()

    def load(self, path):
        assert Path(path).is_file(), path
        self.loaded = path

    def enter(self):
        package = self.text()
        if package:
            self.load(package)
        self.source = self.text()
        self.fields = {}
        for _ in range(self.integer()):
            name, _unit = self.text(), self.text()
            self.fields[name] = self.integer()
            self.stream.read(8)
        assert sum(self.fields.values()) == 5
        self.pieces = []
        for _ in range(self.integer()):
            path, _room, _resource = self.text(), self.text(), self.text()
            numbers = struct.unpack('<7I5f', self.stream.read(48))
            assert numbers[4] and numbers[6]
            self.pieces.append(dict(path=path, baked=list(numbers[7:])))
        json.loads(self.text())
        self.header = json.loads(self.text())
        self.snapshot(True)

    def snapshot(self, fresh):
        self.house, self.undos, self.redos = self.integer(), self.integer(), self.integer()
        self.houses = [self.text() for _ in range(self.integer())]
        assert self.house <= len(self.houses) and not (self.area and self.pieces)
        for piece in self.pieces:
            piece['saved'] = struct.unpack('<5f', self.stream.read(20))
            piece['pose'] = list(piece['saved'])
        self.resources()
        self.saved = deepcopy(self.draft)

    @property
    def area(self):
        return self.house >= len(self.houses)

    def resources(self):
        data = json.loads(self.text())
        if 'package' in data:
            self.load(data['package'])
            assert [row['path'] for row in data['ranges']] == [piece['path'] for piece in self.pieces]
        self.payload = self.stream.read(self.integer())
        self.regional = data.get('regional')
        self.terrain_report = data.get('terrain_report')
        if self.regional is not None:
            self.delta = self.stream.read(self.integer())
            assert len(self.delta) >= self.regional['sectors']
        if 'height_grid' in data:
            grid = data['height_grid']
            size = self.integer()
            assert size == (grid['nx'] + 1) * (grid['nz'] + 1) * neighborhood_check.SAMPLE_BYTES[grid['format']]
            while size:
                chunk = self.stream.read(min(size, 65536))
                if not chunk:
                    raise EOFError('Bloco de terreno incompleto')
                size -= len(chunk)
        self.pending, self.source, self.origin = data['pending'], data['source'], data['origin']
        self.sheet, self.entities, self.problems = data['sheet'], data['entities'], data['problems']
        self.lots = data.get('district')
        self.removed, self.created = data['removed'], data['created']
        assert len(self.origin) == 3 and data['layers'] is not None and data['clips'] and 'playable' in data
        self.draft = data['studio']
        for index, values in data.get('poses', ()):
            self.pieces[index]['pose'] = list(values)

    def send(self, command, operation=None):
        drafts = command in ('preview', 'apply', 'arrange', 'restore', 'construct', 'show', 'district')
        rows = []
        if drafts:
            rows = [f'{i} ' + ' '.join('-' if a == b else repr(a) for a, b in zip(piece['pose'], piece['saved']))
                    for i, piece in enumerate(self.pieces) if piece['pose'] != list(piece['saved'])]
            body = dict(studio=self.draft, **({} if operation is None else dict(action=operation)))
        elif operation is not None:
            body = operation
        if drafts or operation is not None:
            rows.append(json.dumps(body, ensure_ascii=False, sort_keys=True))
        self.channel.sendall(f'{command} {self.house} {len(rows)}\n'.encode() + ''.join(f'{row}\n' for row in rows).encode())
        return self.text()

    def progress(self):
        self.stage, self.share = self.text(), struct.unpack('<f', self.stream.read(4))[0]

    def request(self, command, operation=None):
        """Texto do erro, ou vazio; as respostas seguem para os campos da janela."""
        if status := self.send(command, operation):
            self.fix = self.text()
            return status
        if command == 'ready':
            self.ready = bool(self.integer())
            self.progress()
        elif command == 'open':
            self.opened = bool(self.integer())
            if self.opened:
                self.enter()
            else:
                self.progress()
        elif command == 'stay':
            pass
        elif command == 'occurrence':
            self.reply = json.loads(self.text())
        elif command in ('preview', 'arrange', 'restore', 'construct', 'show', 'district'):
            self.resources()
        else:
            self.snapshot(command != 'apply')
        return ''

    def terrain(self, command, operation=None):
        error = self.send(command, dict(action=operation) if operation else None)
        if error:
            raise ValueError(error, self.text())
        for _ in range(500):
            if error := self.send('world-poll'):
                raise ValueError(error, self.text())
            state = self.integer()
            if state == 0:
                self.progress()
                time.sleep(.01)
                continue
            if state == 1:
                if command == 'world-apply':
                    self.snapshot(True)
                else:
                    self.resources()
            return state
        raise TimeoutError(command)

    def piece(self, path):
        return next(piece for piece in self.pieces if piece['path'] == path)

    def visit(self, place):
        """Repete `open` como `Editor::depart` até o pacote ficar pronto; devolve quantas vezes esperou."""
        for turn in range(400):
            if status := self.request('open', place):
                raise ValueError(status)
            if self.opened:
                return turn
            if 'new' in place:
                place = dict(source=place['new'] + '.json')
            time.sleep(.01)
        raise TimeoutError(place)

    def settle(self):
        for _ in range(400):
            self.request('ready')
            if self.ready:
                return self.request('show')
            time.sleep(.01)
        raise TimeoutError('luz')


class Case(unittest.TestCase):
    def start(self, scene, place):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.build = Path(temp.name) / 'build'
        self.gate = threading.Event()
        self.gate.set()
        self.built = []

        def gated(kind, make):
            def run(*args, **options):
                self.gate.wait(20)
                self.built.append(kind)
                return make(*args, **options)
            return run
        for owner, name, value in (
                (editor, 'BUILD', self.build), (project, 'BUILD', self.build),
                (bake, 'BUILD_DIR', self.build / 'dev'),
                (oven, 'apart', together), (library, 'catalog', lambda *_: {}), (bake, 'bake', gated('casa', bake_house)),
                (neighborhood, 'build', gated('area', bake_area))):
            patch = mock.patch.object(owner, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        plan = house.load(project.PLAN)
        package(self.build / 'casa.vig', {'A': plan}, house.layout(plan.building), False)
        (self.build / 'libdaylight.so').touch()
        self.scene, self.work = scene, self.build / 'sessao'
        self.work.mkdir()
        self.session = editor.Session(self.work)
        self.addCleanup(self.session.__exit__)
        self.addCleanup(self.gate.set)
        self.window = Window(self.session, place)
        self.addCleanup(self.window.close)
        return self.window


class PlacesTests(Case):
    """Os arquivos do projeto, só para leitura."""

    def test_one_session_opens_the_places_of_every_occurrence_and_an_area(self):
        files = [project.PLAN, project.WORLD]
        world = project.WORLD.relative_to(project.SCENES).as_posix()
        before = [file.read_bytes() for file in files]
        window = self.start(project.SCENES, editor.starting_place())
        self.assertTrue(window.area)
        self.assertEqual(window.source, world)
        self.assertEqual(window.origin, [0, 0, 0])
        self.assertEqual(window.draft['buildings'], house.read_json(project.WORLD)['buildings'])
        self.assertEqual(window.request('occurrence', dict(op='list')), '')
        items = {item['id']: item['manifest']['local'] for item in window.reply['items']}
        self.assertLessEqual({'vig-001', 'vig-002', 'vig-003'}, items.keys())
        for name in ('vig-001', 'vig-002', 'vig-003'):
            local = items[name]
            self.assertEqual(local['bairro'], world)
            place = dict(source=world, casa=local['casa'])
            with self.subTest(name):
                window.visit(place)
                self.assertEqual(window.source, place['source'])
                self.assertEqual(window.houses[window.house], place.get('casa', 'A'))
                self.assertEqual(len(window.pieces), len(self.session.view.package.index['objects']))
                self.assertEqual(window.settle(), '')
                self.assertFalse(window.pending)
        # Bairro com casa, área do mesmo bairro e volta à casa.
        window.visit(dict(source=world, casa='B'))
        self.assertEqual(window.origin, [24, 0, 0])
        lamp = window.entities['B/light/abajur']['position']
        window.visit(dict(source=world, casa=None))
        self.assertTrue(window.area)
        self.assertIsNone(window.sheet)
        self.assertEqual((window.origin, window.problems), ([0, 0, 0], []))
        self.assertAlmostEqual(window.entities['B/light/abajur']['position'][0], lamp[0]+24)
        self.assertIn('VA/npc/npc-001', window.entities)
        self.assertIn('A/npc/mara', window.entities)
        self.assertIn('absent', self.session.view.package.index)
        window.visit(dict(source=world, casa='B'))
        self.assertEqual(window.houses[window.house], 'B')
        self.assertEqual(window.draft['buildings'], house.read_json(project.WORLD)['buildings'])
        self.assertEqual(window.visit(dict(source=world, casa=None)), 0)  # Pacote reaproveitado.
        window.visit(dict(source='plan.json'))
        self.assertEqual((window.source, window.houses, window.origin), ('plan.json', ['A'], [0, 0, 0]))
        self.assertIsNone(window.lots)
        self.assertNotIn('buildings', window.draft)
        self.assertEqual([file.read_bytes() for file in files], before)

    def test_residents_of_the_area_stand_in_the_world_and_the_draft_keeps_the_local_place(self):
        window = self.start(project.SCENES, dict(source='vila-alta.json', casa=None))
        original = house.read_json(project.SCENES / 'vila-alta.json')['studio']['npcs']
        self.assertEqual(window.draft['places'], {name: npc['position'] for name, npc in original.items()})
        self.assertEqual(window.request('district', dict(op='place', id='A', position=[10, 0])), '')
        for name, npc in original.items():
            self.assertAlmostEqual(window.draft['npcs'][name]['position'][0], npc['position'][0]+10)
            self.assertEqual(window.draft['places'][name], npc['position'])


class SessionTests(Case):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.source_district = (SCENE.parent / 'tests' / 'district.json').read_bytes()
        self.enterContext(mock.patch.object(project, 'world_path', return_value=None))
        self.path = self.root / 'district.json'
        self.path.write_bytes(self.source_district)
        plan = house.read_json(project.PLAN)
        # A planta do pacote sintético não tem as remoções nem os modelos do projeto.
        plan.pop('studio', None)
        self.root.joinpath('plan.json').write_text(json.dumps(plan))
        self.cases = self.root / 'ocorrencias'
        self.cases.mkdir()
        for owner, name, value in ((project, 'SCENES', self.root), (project, 'OCCURRENCES', self.cases),
                                   (project, 'PLAN', self.root / 'plan.json')):
            patch = mock.patch.object(owner, name, value)
            patch.start()
            self.addCleanup(patch.stop)

    def open(self, **place):
        return self.start(self.root, place or dict(source='district.json', casa='B'))

    def manifest(self, identifier='area', local=None, **fields):
        self.assertEqual(self.window.request('occurrence', dict(op='list')), '')
        result = deepcopy(self.window.reply['template'])
        result.update(id=identifier, rotulo='TERRENO', titulo='Terreno',
                      local=local or dict(bairro='district.json', casa=None, revisao=''))
        result['contrato'].update(contratante='Ana', cliente='Reis', endereco='Rua A, 1', pedido='Verifique.')
        result['abertura']['olho'] = [60, 1.6, -4]
        result['vestigios'] = [dict(id='marca', titulo='Marca', nota='Recente.', posicao=[60, 1, -3], alcance=1.6)]
        result.update(fields)
        return result

    def test_other_orders_answer_while_a_place_is_generated(self):
        window = self.open()
        view = self.session.view
        self.gate.clear()
        self.assertEqual(window.request('open', dict(source='district.json', casa=None)), '')
        self.assertFalse(window.opened)
        self.assertIs(self.session.view, view)
        self.assertEqual(window.request('occurrence', dict(op='status')), '')
        # A vista atual gera a própria luz em outra tarefa, sem trocar a de quem está abrindo.
        self.assertEqual(window.request('construct', dict(op='room', name='Depósito', floor=0, rect=[8, 0, 10, 2])), '')
        self.assertTrue(window.pending)
        self.assertFalse(window.request('open', dict(source='district.json', casa=None)))
        self.assertFalse(window.opened)
        self.gate.set()
        window.settle()
        self.assertFalse(window.pending)
        window.visit(dict(source='district.json', casa=None))
        self.assertTrue(window.area)
        self.assertEqual(sorted(self.built), ['area', 'casa'])

    def test_terrain_can_cancel_during_bake_and_save_the_next_stroke(self):
        window = self.open(source='district.json', casa=None)
        before = self.path.read_bytes()
        world = dict(format=1, id='solo', enabled=True, material='grounds_earth', spawn=[0, -40],
                     grid=dict(origin=[-128, -128], size=[256, 256], spacing=2, region=32),
                     base=dict(kind='flat', height=0),
                     layers=[dict(id='escultura', stage='sculpt', enabled=True, delta={})])
        create = dict(op='create', world=world)
        initial = window.loaded
        self.gate.clear()
        self.assertEqual(window.send('world-preview', dict(action=create)), '')
        for _ in range(300):
            self.assertEqual(window.send('world-poll'), '')
            self.assertEqual(window.integer(), 0)
            window.progress()
            if window.share > 0:
                break
            time.sleep(.01)
        self.assertGreater(window.share, 0)
        self.assertEqual(window.terrain('world-cancel'), 2)
        self.assertEqual(window.loaded, initial)
        self.assertEqual(self.path.read_bytes(), before)
        self.gate.set()
        self.assertEqual(window.terrain('world-preview', create), 1)
        self.assertNotEqual(window.loaded, initial)
        self.assertEqual(self.path.read_bytes(), before)
        self.assertEqual(window.terrain('world-apply'), 1)
        saved = self.path.read_bytes()
        self.assertEqual(json.loads(saved)['world'], world)
        stroke = dict(op='stroke', layer='escultura', gesture=dict(
            tool='raise', path=[[-64, -64]], radius=5, amount=2, strength=1, softness=.5))
        with self.assertRaisesRegex(ValueError, 'camada'):
            window.terrain('world-preview', dict(stroke, layer='inexistente'))
        base = window.loaded
        # A escultura fica em X=0, mas a sombra da elevação alcança X=1.
        near = dict(stroke, gesture=dict(stroke['gesture'], path=[[-72, -96]], radius=3))
        self.assertEqual(window.terrain('world-preview', near), 1)
        self.assertEqual(window.terrain_report['regions'], [[0, 0], [1, 0]])
        self.assertEqual(window.terrain('world-cancel'), 1)
        self.assertEqual(window.terrain('world-preview', stroke), 1)
        self.assertEqual(window.loaded, base)
        self.assertEqual({tuple(cut['region']) for cut in window.regional['terrain']}, {(0, 0), (1, 0), (0, 1), (1, 1)})
        self.assertEqual(window.terrain('world-cancel'), 1)
        self.assertEqual(self.path.read_bytes(), saved)
        self.assertEqual(window.terrain('world-preview', stroke), 1)
        self.assertEqual(window.terrain('world-apply'), 1)
        self.assertEqual(house.read_json(self.path)['world']['layers'][0]['delta']['32,32'], 2)
        self.assertEqual(window.delta, b'')
        self.assertEqual(window.request('undo'), '')
        self.assertEqual(self.path.read_bytes(), saved)
        self.assertEqual(window.request('redo'), '')
        self.assertEqual(window.loaded, base)
        self.assertEqual(house.read_json(self.path)['world']['layers'][0]['delta']['32,32'], 2)

    def test_giving_up_an_arrival_stops_its_bake(self):
        window = self.open()
        self.gate.clear()
        area = dict(source='district.json', casa=None)
        self.assertEqual(window.request('open', area), '')
        self.assertFalse(window.opened)
        self.assertTrue(window.stage)
        self.assertEqual(window.request('stay'), '')
        self.assertIsNone(self.session.loading)
        self.assertEqual(self.session.packages.oven.jobs, [])
        self.gate.set()
        window.visit(area)
        self.assertTrue(window.area)

    def test_failed_open_keeps_the_session(self):
        window = self.open()
        window.request('arrange', dict(op='create_light', position=[1, 2, 3]))
        view = self.session.view
        kept = {name: getattr(view, name) for name in ('models', 'catalog', 'hits', 'package', 'pending', 'document')}
        self.root.joinpath('quebrado.json').write_text('{"format": 1, "buildings": []}')
        self.root.joinpath('outro.json').write_text('[1]')
        with mock.patch.object(neighborhood, 'build', side_effect=RuntimeError('sem memória')):
            for place in (dict(source='quebrado.json'), dict(source='outro.json'), dict(source='nenhum.json'),
                          dict(source='district.json', casa='Z'), dict(source='plan.json', casa=None),
                          dict(source='district.json', casa=None), dict(new='district')):
                with self.subTest(place), self.assertRaisesRegex(ValueError, 'district|outro|quebrado|nenhum|plan'):
                    window.visit(place)
                self.assertIs(self.session.view, view)
                self.assertEqual({name: getattr(view, name) for name in kept}, kept)
        draft = deepcopy(window.draft)
        self.assertEqual(window.request('restore'), '')
        self.assertEqual(window.draft, draft)

    def test_new_district_opens_and_a_failed_one_leaves_no_file(self):
        window = self.open()
        self.gate.clear()
        with mock.patch.object(project, 'PLAN', self.root / 'plan.json'):
            self.assertEqual(window.visit(dict(new='vila')), 0)
            self.assertEqual((window.source, window.houses), ('vila.json', ['A']))
            with mock.patch.object(editor.View, 'snapshot', side_effect=ValueError('quebrou')):
                self.assertIn('quebrou', window.request('open', dict(new='outra')))
            self.assertFalse(self.root.joinpath('outra.json').exists())
            self.assertIn('já existe', window.request('open', dict(new='vila')))
            self.assertIn('nome', window.request('open', dict(new='../fora')))
        self.assertEqual(window.source, 'vila.json')

    def test_plan_with_other_pieces_generates_its_own_package(self):
        plan = house.read_json(self.root / 'plan.json')
        plan['rooms']['Sala']['assets'] = [item for item in plan['rooms']['Sala']['assets'] if item['id'] != 'sewing']
        self.root.joinpath('outra.json').write_text(json.dumps(plan))
        window = self.open()
        amount = len(window.pieces)
        self.assertGreater(window.visit(dict(source='outra.json')), 0)
        self.assertEqual(len(window.pieces), amount-1)
        self.assertEqual(window.loaded, str(self.session.view.package.path))
        self.assertFalse(window.pending)
        window.visit(dict(source='district.json', casa='A'))
        self.assertEqual((window.loaded, len(window.pieces)), (str(self.work / 'partida.vig'), amount))

    def test_reopening_the_same_place_reads_the_disk_and_takes_new_pieces(self):
        window = self.open()
        self.assertEqual(window.request('construct', dict(op='room', name='Depósito', floor=0, rect=[8, 0, 10, 2])), '')
        path = self.root / 'plan.json'
        plan = house.read_json(path)
        sewing = next(item for item in plan['rooms']['Sala']['assets'] if item['id'] == 'sewing')
        coffee = next(item for item in plan['rooms']['Sala']['assets'] if item['id'] == 'coffee')
        original, amount = path.read_bytes(), len(window.pieces)
        place = dict(source='district.json', casa='B')
        # Mudou só a pose: o pacote já carregado serve e o rascunho anterior some.
        coffee['yaw'] = coffee.get('yaw', 0) + 10
        path.write_text(json.dumps(plan))
        self.assertEqual(window.visit(place), 0)
        self.assertEqual(window.settle(), '')
        self.assertAlmostEqual(window.piece('room/sala/asset/coffee')['saved'][3], coffee['yaw'], 4)
        self.assertNotIn('Depósito', window.draft['construction']['rooms'])
        # Mudaram as peças: salvar é recusado, e reabrir gera o pacote da planta nova.
        plan['rooms']['Sala']['assets'].remove(sewing)
        path.write_text(json.dumps(plan))
        self.assertGreater(window.visit(place), 0)
        self.assertEqual((window.houses[window.house], len(window.pieces)), ('B', amount-1))
        path.write_bytes(original)
        window.visit(place)
        self.assertEqual(len(window.pieces), amount)
        self.assertIn('desconhecido', window.request('reload'))

    def test_unchanged_place_reopens_without_a_new_bake(self):
        window = self.open()
        area = dict(source='district.json', casa=None)
        window.visit(area)
        window.close()
        self.session.__exit__()
        self.built.clear()
        work = self.build / 'outra'
        work.mkdir()
        session = editor.Session(work)
        self.addCleanup(session.__exit__)
        again = Window(session, dict(source='plan.json'))
        self.addCleanup(again.close)
        again.visit(area)
        self.assertTrue(again.area)
        self.assertEqual(self.built, [])

    def test_only_useful_packages_stay_on_disk(self):
        window = self.open(source='district.json', casa=None)
        for x in range(26, 31):
            self.assertEqual(window.request('district', dict(op='place', id='B', position=[x, 0])), '')
            self.assertTrue(window.pending)
            self.assertEqual(window.settle(), '')
            self.assertFalse(window.pending)
        self.assertLessEqual(len(list(self.work.glob('*.vig'))), 4)
        self.assertTrue(Path(window.loaded).is_file())

    def test_draft_district_publishes_only_on_apply_and_undoes_to_the_same_bytes(self):
        window = self.open()
        before = self.path.read_bytes()
        self.assertEqual(window.request('district', dict(op='place', id='B', position=[25, 0])), '')
        self.assertEqual(window.origin, [25, 0, 0])
        self.assertEqual(window.request('construct', dict(op='room', name='Depósito', floor=0, rect=[8, 0, 10, 2])), '')
        window.piece('room/sala/asset/coffee')['pose'][3] = 23.
        self.assertEqual(window.request('arrange', dict(op='create_light', position=[1, 2, 3])), '')
        self.assertEqual(window.request('district', dict(op='create', position=[96, 6], size=[10, 6, 12])), '')
        self.assertEqual(self.path.read_bytes(), before)
        row = next(row for row in window.draft['buildings'] if row['id'] == 'B')
        self.assertEqual(row, dict(id='B', classification='playable', position=[25, 0, 0], plan='plan.json'))
        self.assertEqual(window.request('apply'), '')
        self.assertEqual((window.undos, window.origin), (1, [25, 0, 0]))
        stored = {row['id']: row for row in house.read_json(self.path)['buildings']}
        self.assertEqual(stored['B']['overrides'], {'room/sala/asset/coffee': dict(yaw=23)})
        self.assertIn('Depósito', stored['B']['construction']['rooms'])
        self.assertEqual(stored['I']['size'], [10, 6, 12])
        self.assertEqual(list(stored['I']), ['id', 'classification', 'position', 'size', 'kind'])
        after = self.path.read_bytes()
        self.assertEqual(window.request('undo'), '')
        self.assertEqual(self.path.read_bytes(), before)
        self.assertEqual((window.undos, window.redos, window.houses[window.house]), (0, 1, 'B'))
        self.assertEqual(window.request('redo'), '')
        self.assertEqual(house.read_json(self.path), json.loads(after))
        self.assertEqual(self.path.read_bytes(), after)

    def test_undo_stops_at_what_this_window_saved(self):
        def move(x):
            doc = editing.Document(self.path, neighborhood=True)
            rows, content = district.edit(doc.data['buildings'], studio.contents(doc.data),
                                          dict(op='place', id='B', position=[x, 0]), folder=self.path.parent)
            doc.publish('apply', doc.preview([], studio=content, token=studio.revision(doc), buildings=rows))

        move(25)
        window = self.open()
        before = self.path.read_bytes()
        self.assertEqual((window.undos, window.redos), (0, 0))
        self.assertIn('desde que o editor abriu', window.request('undo'))
        self.assertEqual(self.path.read_bytes(), before)
        # Uma peça movida grava só transformações, sem conteúdo de autoria.
        window.piece('room/sala/asset/coffee')['pose'][3] = 23.
        self.assertEqual(window.request('apply'), '')
        self.assertEqual(window.request('undo'), '')
        self.assertEqual((window.undos, window.redos), (0, 1))
        self.assertEqual(self.path.read_bytes(), before)
        self.assertIn('desde que o editor abriu', window.request('undo'))
        self.assertEqual(window.request('redo'), '')
        # Uma gravação de fora, por cima, também não é desta janela.
        move(26)
        window.visit(dict(source='district.json', casa='B'))
        self.assertEqual((window.undos, window.redos), (0, 0))

    def test_new_empty_house_opens_and_takes_its_first_light(self):
        window = self.open()
        self.assertEqual(window.request('district', dict(op='house', position=[-24, 0])), '')
        self.assertEqual(window.request('apply'), '')
        window.visit(dict(source='district.json', casa='I'))
        self.assertEqual((window.houses[window.house], window.pieces, window.area), ('I', [], False))
        self.assertEqual(list(window.draft['construction']['rooms']), ['Frente', 'Fundos'])
        self.assertEqual(window.request('arrange', dict(op='create_light', position=[1, 2, 3])), '')
        self.assertEqual(window.request('apply'), '')
        self.assertTrue(any(name.startswith('I/') for name in house.read_json(self.path)['studio']['lights']))

    def test_step_from_before_saving_does_not_bring_back_the_old_content_of_the_open_house(self):
        window = self.open()
        old = deepcopy(window.draft)
        window.piece('room/sala/asset/coffee')['pose'][3] = 23.
        self.assertEqual(window.request('construct', dict(op='room', name='Depósito', floor=0, rect=[8, 0, 10, 2])), '')
        self.assertEqual(window.request('apply'), '')
        window.draft = old  # Ctrl+Z da planta depois de salvar; a pose continua como foi salva.
        self.assertEqual(window.request('restore'), '')
        self.assertEqual(window.request('apply'), '')
        row = next(row for row in house.read_json(self.path)['buildings'] if row['id'] == 'B')
        self.assertEqual(row['overrides'], {'room/sala/asset/coffee': dict(yaw=23)})
        self.assertNotIn('construction', row)

    def test_stretched_room_brings_its_furniture_and_saves_with_it(self):
        window = self.open()
        before, disk = {p['path']: list(p['pose']) for p in window.pieces}, self.path.read_bytes()
        west = next(row for row in window.sheet['rooms'] if row['id'] == 'B/room/sala')['rect'][0]
        stretch = dict(op='stretch', id='B/wall/sala/west', line=west-.25)
        self.assertEqual(window.request('construct', stretch), '')
        room = next(row for row in window.sheet['rooms'] if row['id'] == 'B/room/sala')
        self.assertAlmostEqual(room['rect'][0], west-.25)
        carried = {p['path'] for p in window.pieces if p['pose'] != before[p['path']]}
        self.assertTrue(carried)
        # O segundo arraste parte de onde o primeiro deixou os móveis.
        self.assertEqual(window.request('construct', dict(stretch, line=west-.51)), '')
        for p in window.pieces:
            shift = -.51 if p['path'] in carried else 0
            self.assertAlmostEqual(p['pose'][0], before[p['path']][0]+shift, 5, p['path'])
        self.assertEqual(window.request('apply'), '')
        row = next(row for row in house.read_json(self.path)['buildings'] if row['id'] == 'B')
        self.assertEqual(set(row['overrides']), carried)
        self.assertEqual(window.request('undo'), '')
        self.assertEqual(self.path.read_bytes(), disk)

    def test_copy_of_the_open_house_takes_what_was_not_saved(self):
        window = self.open()
        self.assertEqual(window.request('construct', dict(op='room', name='Depósito', floor=0, rect=[8, 0, 10, 2])), '')
        window.piece('room/sala/asset/coffee')['pose'][3] = 23.
        self.assertEqual(window.request('arrange', dict(op='create_light', position=[1, 2, 3])), '')
        light, = window.created
        self.assertEqual(window.request('district', dict(op='duplicate', id='B', position=[-24, 0])), '')
        self.assertEqual(window.request('apply'), '')
        stored = house.read_json(self.path)
        rows = {row['id']: row for row in stored['buildings']}
        for field in ('overrides', 'construction'):
            self.assertEqual(rows['I'][field], rows['B'][field])
        self.assertEqual(stored['studio']['lights'][light.replace('B/', 'I/')], stored['studio']['lights'][light])

    def test_open_house_cannot_leave_the_district(self):
        window = self.open(source='district.json', casa=None)
        self.assertEqual(window.request('district', dict(op='duplicate', id='A', position=[-24, 0])), '')
        self.assertEqual(window.request('apply'), '')
        window.visit(dict(source='district.json', casa='I'))
        before = self.path.read_bytes()
        for command, operation in (('district', dict(op='remove', id='I')), ('undo', None)):
            self.assertIn('aberta', window.request(command, operation))
            self.assertIn('bairro inteiro', window.fix)
        self.assertEqual(self.path.read_bytes(), before)
        window.visit(dict(source='district.json', casa=None))
        self.assertEqual(window.request('undo'), '')
        self.assertTrue(window.area)
        self.assertEqual(self.path.read_bytes(), self.source_district)
        # Sem nenhuma casa o bairro continua válido, e a área segue aberta.
        for name in 'AB':
            self.assertEqual(window.request('district', dict(op='remove', id=name)), '')
        self.assertEqual((window.request('apply'), window.houses, window.area), ('', [], True))
        self.assertEqual(window.request('preview'), '')
        self.assertFalse(window.pending)
        window.visit(dict(source='plan.json'))
        window.visit(dict(source='district.json'))
        self.assertTrue(window.area)

    def test_occurrence_without_a_house_is_created_saved_and_reopened(self):
        window = self.open()
        self.assertEqual(window.request('occurrence', dict(op='save', manifest=self.manifest(), token=None)), '')
        self.assertEqual((window.reply['saved'], window.reply['problems']), ('area', []))
        item, = window.reply['items']
        self.assertEqual(item['manifest']['local'], dict(bairro='district.json', casa=None, revisao=''))
        self.assertEqual(item['manifest']['vestigios'][0]['posicao'], [60, 1, -3])
        self.assertFalse(item['ready'])
        window.visit(dict(source=item['manifest']['local']['bairro'], casa=item['manifest']['local']['casa']))
        self.assertTrue(window.area)
        # O pacote de uma ocorrência preparada para o mesmo bairro serve à vista, sem gerar outro.
        prepared = occurrence.package_root() / 'area' / 'casa.vig'
        bake_area(self.path, [], prepared, None, primary=None)
        stored = json.loads(self.cases.joinpath('area.json').read_text())
        stored['local']['revisao'] = studio.package_revision(editing.Document(self.path, neighborhood=True))
        self.cases.joinpath('area.json').write_text(json.dumps(stored))
        self.session.packages.items = {self.session.packages.house.key: self.session.packages.house}
        self.built.clear()
        window.visit(dict(source='plan.json'))
        self.assertEqual(window.visit(dict(source='district.json', casa=None)), 0)
        self.assertEqual(self.built, [])
        self.assertTrue(Path(window.loaded).samefile(prepared))
        self.assertEqual(window.request('occurrence', dict(op='list')), '')
        self.assertTrue(window.reply['items'][0]['ready'], window.reply['items'][0]['stale'])

    def test_running_preparation_survives_open(self):
        window = self.open()
        self.assertEqual(window.request('occurrence', dict(op='save', manifest=self.manifest(), token=None)), '')
        tools, done = self.root / 'tools', self.root / 'pronto'
        tools.mkdir()
        tools.joinpath('works.py').write_text(
            f'import pathlib, time\nwhile not pathlib.Path({str(done)!r}).exists(): time.sleep(.01)\n')
        self.addCleanup(done.touch)
        with mock.patch.object(occurrence_editing, 'SCENE', tools):
            self.assertEqual(window.request('occurrence', dict(op='prepare', id='area')), '')
        window.visit(dict(source='plan.json'))
        self.assertEqual(window.request('occurrence', dict(op='status')), '')
        self.assertEqual(window.reply['jobs']['prepare'], dict(id='area', running=True, failed=False, message=''))
        self.assertIn('em andamento', window.request('occurrence', dict(op='prepare', id='area')))
        done.touch()
        self.session.desk.jobs['prepare']['process'].wait(10)
        self.assertEqual(window.request('occurrence', dict(op='status')), '')
        self.assertFalse(window.reply['jobs']['prepare']['running'])


if __name__ == '__main__':
    unittest.main()
