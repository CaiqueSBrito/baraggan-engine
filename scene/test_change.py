from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import importlib.util
import io
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import acoustics
import blueprint
import cast
import change
import dev
import district
import editing
import furniture
import house
import life
import occurrence
import project
import scenery
import streets
import studio
import test_session
import works
from structure import Invalid

WALL = 'B/wall/cozinha/south'
WALL_PATH = 'wall/cozinha/south'
GRAPH = 'cozinha-teste-B'
TRIGGER = f'{WALL}/switch'
BINDING = dict(graph=GRAPH, refs={'luz': f'{WALL}/light'})
GRAPH_BODY = dict(
    formato=2, parameters={'luz': 'light'}, variables={},
    nodes=[dict(id='pressed', type='interruptor.acionado', values={}),
           dict(id='toggle', type='luz.alternar', values={'luz': 'luz'})],
    edges=[['pressed.saida', 'toggle.entrada']],
)
FALAS = {'categories': [{'name': 'Geral', 'lines': [{'text': 'Olá.'}]}]}
HAS_NUMPY = importlib.util.find_spec('numpy') is not None
NEEDS_NUMPY = unittest.skipUnless(HAS_NUMPY, 'NumPy ausente neste python3')


def _workspace(root: Path) -> tuple[Path, Path]:
    """Copia a planta e os lotes, sem as edições de Studio da partida."""
    root.mkdir(parents=True, exist_ok=True)
    d_path, p_path = root / 'district.json', root / 'plan.json'
    d_path.write_bytes((Path(__file__).resolve().parents[1] / 'tests' / 'district.json').read_bytes())
    p_path.write_bytes(project.PLAN.read_bytes())
    imports_dir = root / 'imports'
    imports_dir.mkdir()
    for glb in (project.SCENES / 'imports').glob('*.glb'):
        (imports_dir / glb.name).symlink_to(glb)
    return d_path, p_path


def _vila_workspace(root: Path) -> Path:
    """Copia vila-alta.json, plan.json e plantas/vazia.json para `root`, com imports/ real."""
    root.mkdir(parents=True, exist_ok=True)
    v_path = root / 'vila-alta.json'
    v_path.write_bytes((project.SCENES / 'vila-alta.json').read_bytes())
    (root / 'plan.json').write_bytes(project.PLAN.read_bytes())
    (root / 'plantas').mkdir()
    (root / 'plantas' / 'vazia.json').write_bytes(project.EMPTY_PLAN.read_bytes())
    imports_dir = root / 'imports'
    imports_dir.mkdir()
    for glb in (project.SCENES / 'imports').glob('*.glb'):
        (imports_dir / glb.name).symlink_to(glb)
    return v_path


def _editor_district_apply(path: Path, actions: list[dict]):
    doc = editing.Document(path, neighborhood=True)
    disk = doc.data['buildings']
    rows, d, token = deepcopy(disk), deepcopy(studio.contents(doc.data)), studio.revision(doc)
    for action in actions:
        rows, d = district.edit(rows, d, action, folder=path.parent)
    merged = district.merge(rows, disk, None)
    lots = None if merged == disk else merged
    lot_rows = disk if lots is None else lots
    life.trim(d, [row['id'] for row in lot_rows if row.get('classification') == 'street'])
    doc.publish('apply', doc.preview([], studio=d, token=token, buildings=lots))


def _run_cli(argv):
    out, err = io.StringIO(), io.StringIO()
    with patch.object(sys, 'argv', ['dev.py', *argv]), redirect_stdout(out), redirect_stderr(err):
        code = dev.main()
    return code, out.getvalue(), err.getvalue()


def _asset(path: Path):
    doc = editing.Document(path, neighborhood=True)
    e = next(e for e in doc.buildings['B'].entities.values() if e.kind == 'asset')
    return e.id, e.components['resource']


def _apply(path: Path, payload: dict):
    doc = editing.Document(path, neighborhood=True)
    prop = change._preview(doc, payload, None)
    doc.publish('apply', prop)
    return prop


def _editor_apply(path: Path, fn, *, via_preview=False):
    doc = editing.Document(path, neighborhood=True)
    d, token = deepcopy(studio.contents(doc.data)), studio.revision(doc)
    fn(doc, d, 'B')
    if via_preview:
        studio.apply(path, True, studio.preview(path, True, d, token))
    else:
        doc.publish('apply', doc.preview([], studio=d, token=token))


def changes(binding=BINDING, clearance=0.24):
    return dict(
        construction=dict(house='B', actions=[
            dict(op='opening', id=WALL, opening='door', center=0.0, width=1.2, reverse=False),
            dict(op='switch', id=WALL, clearance=clearance),
        ]),
        blueprint=dict(graphs={GRAPH: GRAPH_BODY}, bindings={TRIGGER: binding}),
        content=[dict(op='add', house='B', name='Vizinha', position=[0.0, 0.0, 12.0], yaw=0, category='npc')],
    )


class ChangeTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path, self.plan = _workspace(Path(temp.name))

    def document(self):
        return editing.Document(self.path, neighborhood=True)

    def snapshot(self):
        return json.loads(self.path.read_text()), json.loads(self.plan.read_text())

    def test_one_proposal_applies_and_undo_redo_restores_json(self):
        before = self.snapshot()
        proposal = change._preview(self.document(), changes(), None)
        self.document().publish('apply', proposal)
        applied = self.snapshot()
        self.assertNotEqual(applied, before)
        doc = self.document()
        self.assertEqual(works._layout(doc, 'B')['walls'][WALL_PATH]['entrySwitchClearance'], 0.24)
        self.assertIn(GRAPH, doc.data.get('studio', {}).get('graphs', {}) or {})
        self.assertIn(TRIGGER, doc.data.get('studio', {}).get('bindings', {}) or {})
        self.document().publish('undo')
        self.assertEqual(self.snapshot(), before)
        self.document().publish('redo')
        self.assertEqual(self.snapshot(), applied)

    def test_category_content_applies_and_undo_restores(self):
        added = _apply(self.path, dict(content=[dict(op='add', house='B', name='Caixa', position=[0.0, 0.0, 12.0], yaw=0)]))
        obj, = added['created'][0]['created']
        before = self.snapshot()
        _apply(self.path, dict(content=[dict(op='category', entity=obj, category='tv')]))
        self.assertEqual(studio.contents(self.document().data)['devices'][obj], 'tv')
        self.document().publish('undo')
        self.assertEqual(self.snapshot(), before)

    def test_invalid_binding_refuses_everything_and_keeps_files(self):
        before = self.snapshot()
        with self.assertRaises(Invalid):
            change._preview(self.document(), changes(binding=dict(graph='nao-existe', refs={})), None)
        self.assertEqual(self.snapshot(), before)

    def test_stale_proposal_is_refused_without_partial_write(self):
        stale = change._preview(self.document(), changes(), None)
        _apply(self.path, changes(clearance=0.30))
        saved = self.snapshot()
        with self.assertRaises(Invalid) as blocked:
            self.document().publish('apply', stale)
        self.assertEqual(blocked.exception.detail['field'], 'revision')
        self.assertEqual(self.snapshot(), saved)

    def test_invalid_plant_operation_points_to_its_index(self):
        before = self.snapshot()
        value = changes()
        value['construction']['actions'][1]['clearance'] = 'x'
        with self.assertRaises(Invalid) as blocked:
            change._preview(self.document(), value, None)
        self.assertEqual(blocked.exception.detail['field'], 'actions[1]')
        self.assertEqual(self.snapshot(), before)


class ParityTests(unittest.TestCase):
    """Paridade byte a byte entre `change` e o caminho real do editor para as 14 operações."""

    def _pair(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        return root, _workspace(root / 'terminal')[0], _workspace(root / 'editor')[0]

    def _assert_parity(self, t_path, e_path, payload, editor_fn, *, via_preview=False):
        before = t_path.read_bytes()
        self.assertEqual(e_path.read_bytes(), before)
        doc = editing.Document(t_path, neighborhood=True)
        proposal = change._preview(doc, payload, None)
        self.assertEqual(t_path.read_bytes(), before)
        doc.publish('apply', proposal)
        _editor_apply(e_path, editor_fn, via_preview=via_preview)
        after = t_path.read_bytes()
        self.assertEqual(after, e_path.read_bytes())
        editing.Document(t_path, neighborhood=True).publish('undo')
        self.assertEqual(t_path.read_bytes(), before)
        editing.Document(t_path, neighborhood=True).publish('redo')
        self.assertEqual(t_path.read_bytes(), after)

    def _seed(self, t_path, e_path, term_op, edit_op):
        prop = _apply(t_path, dict(content=[term_op]))
        _editor_apply(e_path, lambda doc, d, root: studio.arrange(doc, d, root, edit_op))
        self.assertEqual(t_path.read_bytes(), e_path.read_bytes())
        return prop['created'][0]['created']

    def test_content_parity(self):
        def add_npc_editor(yaw):
            def run(doc, d, root):
                cid = studio.arrange(doc, d, root, dict(op='create_object', name='Vizinha', position=[0.0, 0.0, 12.0], yaw=yaw))[0]
                studio.arrange(doc, d, root, dict(op='category', id=cid, category='npc'))
            return run

        def seed_obj(t, e):
            return self._seed(t, e, dict(op='create_object', house='B', name='Item', position=[0.0, 0.0, 12.0], yaw=0.0),
                              dict(op='create_object', name='Item', position=[0.0, 0.0, 12.0], yaw=0.0))[0]

        def seed_npc(t, e):
            cid = _apply(t, dict(content=[dict(op='add', house='B', name='Vizinha', position=[0.0, 0.0, 12.0], yaw=0.0, category='npc')]))['created'][0]['created'][0]
            _editor_apply(e, add_npc_editor(0.0))
            self.assertEqual(t.read_bytes(), e.read_bytes())
            return cid

        def seed_prefab(t, e):
            asset, _ = _asset(t)
            return self._seed(t, e, dict(op='prefab', house='B', name='Conjunto', selection=[asset]),
                              dict(op='prefab', name='Conjunto', selection=[asset]))

        def arrange_op(op):
            return lambda doc, d, root: studio.arrange(doc, d, root, op)

        cases = [
            ('create_light', None, lambda _ctx: (
                dict(op='create_light', house='B', position=[1.0, 2.0, 3.0]),
                arrange_op(dict(op='create_light', position=[1.0, 2.0, 3.0])))),
            ('create_sound', None, lambda _ctx: (
                dict(op='create_sound', house='B', position=[1.0, 1.5, 2.0], clip=acoustics.DEFAULT_CLIP),
                arrange_op(dict(op='create_sound', position=[1.0, 1.5, 2.0], clip=acoustics.DEFAULT_CLIP)))),
            ('create_object', None, lambda _ctx: (
                dict(op='create_object', house='B', name='Caixote', position=[0.5, 0.0, 1.0], yaw=45.0),
                arrange_op(dict(op='create_object', name='Caixote', position=[0.5, 0.0, 1.0], yaw=45.0)))),
            ('add', None, lambda _ctx: (
                dict(op='add', house='B', name='Vizinha', position=[0.0, 0.0, 12.0], yaw=15.0, category='npc'),
                add_npc_editor(15.0))),
            ('dialogue', seed_npc, lambda npc: (
                dict(op='dialogue', house='B', entity=npc, lines=FALAS),
                lambda _doc, d, _root: d['npcs'][npc].__setitem__('categories', deepcopy(FALAS['categories'])))),
            ('device', seed_obj, lambda obj: (
                dict(op='device', house='B', id=obj, kind='tv'),
                arrange_op(dict(op='device', id=obj, kind='tv')))),
            ('category', seed_obj, lambda obj: (
                dict(op='category', house='B', id=obj, category='amplificador'),
                arrange_op(dict(op='category', id=obj, category='amplificador')))),
            ('duplicate', lambda t, _e: _asset(t)[0], lambda asset: (
                dict(op='duplicate', house='B', id=asset, offset=[0.2, 0.0, 0.3]),
                arrange_op(dict(op='duplicate', id=asset, offset=[0.2, 0.0, 0.3])))),
            ('remove', seed_obj, lambda obj: (
                dict(op='remove', house='B', id=obj),
                arrange_op(dict(op='remove', id=obj)))),
            ('prefab', lambda t, _e: _asset(t)[0], lambda asset: (
                dict(op='prefab', house='B', name='Conjunto', selection=[asset]),
                arrange_op(dict(op='prefab', name='Conjunto', selection=[asset])))),
            ('instantiate', seed_prefab, lambda _ctx: (
                dict(op='instantiate', house='B', name='Conjunto', position=[1.0, 0.0, 2.0]),
                arrange_op(dict(op='instantiate', name='Conjunto', position=[1.0, 0.0, 2.0])))),
            ('place', lambda t, _e: _asset(t)[1], lambda res: (
                dict(op='place', house='B', name=res, position=[0.5, 0.0, 1.5]),
                arrange_op(dict(op='place', name=res, position=[0.5, 0.0, 1.5])))),
        ]
        for name, setup, build in cases:
            with self.subTest(op=name):
                _, t_path, e_path = self._pair()
                ctx = setup(t_path, e_path) if setup else None
                term_op, edit_fn = build(ctx)
                self._assert_parity(t_path, e_path, dict(content=[term_op]), edit_fn)

    @NEEDS_NUMPY
    def test_import_and_reimport_parity(self):
        glbs = sorted((project.SCENES / 'imports').glob('*.glb'), key=lambda p: p.stat().st_size)[:2]
        if len(glbs) < 2:
            self.skipTest('Menos de dois GLBs disponíveis em projeto/cenas/imports')
        root, t_path, e_path = self._pair()
        shared = root / 'shared'
        shared.mkdir()
        source = shared / 'modelo.glb'
        source.write_bytes(glbs[0].read_bytes())
        self._assert_parity(
            t_path, e_path,
            dict(content=[dict(op='import', name='peca-teste', source=str(source), category='mobilia')]),
            lambda doc, d, r: studio.arrange(doc, d, r, dict(op='import', name='peca-teste', source=str(source), category='mobilia')),
        )
        source.write_bytes(glbs[1].read_bytes())
        self._assert_parity(
            t_path, e_path,
            dict(content=[dict(op='reimport', name='peca-teste')]),
            lambda doc, d, r: studio.arrange(doc, d, r, dict(op='reimport', name='peca-teste')),
        )
        for folder in (t_path.parent / 'imports', e_path.parent / 'imports'):
            self.assertFalse(folder.is_symlink())

    def test_studio_parity(self):
        gesture = blueprint.gestures()[-1]

        def seed_player(t, e):
            payload = dict(studio=dict(players=dict(ana=dict(name='Ana', walk=1.9))))
            _apply(t, payload)
            _editor_apply(e, lambda _doc, d, _r: d.__setitem__('players', deepcopy(payload['studio']['players'])),
                          via_preview=True)
            self.assertEqual(t.read_bytes(), e.read_bytes())

        def seed_npc(t, e):
            item = dict(op='add', house='B', name='Vizinha', position=[0.0, 0.0, 12.0], yaw=0.0, category='npc')
            npc = _apply(t, dict(content=[item]))['created'][0]['created'][0]

            def run(doc, d, root):
                cid = studio.arrange(doc, d, root, dict(op='create_object', name='Vizinha', position=[0.0, 0.0, 12.0], yaw=0.0))[0]
                studio.arrange(doc, d, root, dict(op='category', id=cid, category='npc'))

            _editor_apply(e, run, via_preview=True)
            self.assertEqual(t.read_bytes(), e.read_bytes())
            return npc

        def seed_instance(t, e):
            _, resource = _asset(t)
            inst = self._seed(t, e, dict(op='place', house='B', name=resource, position=[0.0, 0.0, 0.5]),
                              dict(op='place', name=resource, position=[0.0, 0.0, 0.5]))[0]
            return inst

        cases = [
            ('players_create_trimmed', None, lambda _ctx: (
                dict(studio=dict(players=dict(ana=dict(name='Ana', eye=1.78, plays=False, walk=1.9)))),
                lambda _doc, d, _r: d.__setitem__('players', dict(ana=dict(name='Ana', eye=1.78, plays=False, walk=1.9))))),
            ('players_plays_true', seed_player, lambda _ctx: (
                dict(studio=dict(players=dict(ana=dict(plays=True)))),
                lambda _doc, d, _r: d['players']['ana'].__setitem__('plays', True))),
            ('items_create', None, lambda _ctx: (
                dict(studio=dict(items=dict(bigorna=dict(nome='Bigorna', modelo='espingarda', maximo=3)))),
                lambda _doc, d, _r: d.setdefault('items', {}).__setitem__('bigorna', dict(nome='Bigorna', modelo='espingarda', maximo=3)))),
            ('treatments_trimmed', None, lambda _ctx: (
                dict(studio=dict(treatments=dict(bandagem=dict(segundos=[1, 2], estoque=6)))),
                lambda _doc, d, _r: d.__setitem__('treatments', dict(bandagem=dict(segundos=[1, 2], estoque=6))))),
            ('npc_gesture', seed_npc, lambda npc: (
                dict(studio=dict(npcs={npc: dict(gesture=gesture)})),
                lambda _doc, d, _r: d['npcs'][npc].__setitem__('gesture', gesture))),
            ('instance_grip', seed_instance, lambda inst: (
                dict(studio=dict(instances={inst: dict(grip=[0.1, 0.2, 0.3])})),
                lambda _doc, d, _r: d['instances'][inst].__setitem__('grip', [0.1, 0.2, 0.3]))),
            ('life_trimmed', None, lambda _ctx: (
                dict(studio=dict(life=dict(
                    people=12, cars=4, seed=0,
                    streets={'R1': dict(people=1.0, flow='dupla'), 'R-apagada': dict(cars=2)},
                ))),
                lambda _doc, d, _r: d.__setitem__('life', dict(
                    people=12, cars=4, seed=0,
                    streets={'R1': dict(people=1.0, flow='dupla'), 'R-apagada': dict(cars=2)},
                )))),
        ]
        for name, setup, build in cases:
            with self.subTest(case=name):
                _, t_path, e_path = self._pair()
                ctx = setup(t_path, e_path) if setup else None
                payload, edit_fn = build(ctx)
                self._assert_parity(t_path, e_path, payload, edit_fn, via_preview=True)
                if name == 'players_create_trimmed':
                    self.assertEqual(house.read_json(t_path)['studio']['players'], dict(ana=dict(name='Ana', walk=1.9)))
                elif name == 'items_create':
                    self.assertEqual(house.read_json(t_path)['studio']['items']['bigorna'],
                                     dict(nome='Bigorna', modelo='espingarda', maximo=3))
                elif name == 'treatments_trimmed':
                    self.assertEqual(house.read_json(t_path)['studio']['treatments'], dict(bandagem=dict(segundos=[1, 2])))
                elif name == 'life_trimmed':
                    self.assertEqual(house.read_json(t_path)['studio']['life'],
                                     dict(people=12, cars=4, streets={'R1': dict(flow='dupla')}))


class DistrictChangeTests(unittest.TestCase):
    """Paridade byte a byte, composição em proposta única e recusas de `district` em `change`."""

    def _vila_pair(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        return root, _vila_workspace(root / 'terminal'), _vila_workspace(root / 'editor')

    def _assert_district_parity(self, t_path, e_path, actions, expected_created=None):
        before = t_path.read_bytes()
        self.assertEqual(e_path.read_bytes(), before)
        doc = editing.Document(t_path, neighborhood=True)
        proposal = change._preview(doc, dict(district=dict(actions=actions)), None)
        self.assertEqual(t_path.read_bytes(), before)
        if expected_created is not None:
            self.assertEqual(proposal['created'], expected_created)
        doc.publish('apply', proposal)
        _editor_district_apply(e_path, actions)
        after = t_path.read_bytes()
        self.assertEqual(after, e_path.read_bytes())
        editing.Document(t_path, neighborhood=True).publish('undo')
        self.assertEqual(t_path.read_bytes(), before)
        editing.Document(t_path, neighborhood=True).publish('redo')
        self.assertEqual(t_path.read_bytes(), after)
        return proposal

    def test_district_operations_parity_on_vila_alta(self):
        street_create = [dict(op='street', path=[[260, -40], [290, -25], [320, -25]], kind='residencial')]

        def seed_street(t, e):
            _apply(t, dict(district=dict(actions=street_create)))
            _editor_district_apply(e, street_create)
            self.assertEqual(t.read_bytes(), e.read_bytes())

        def seed_street_with_life(t, e):
            seed_street(t, e)
            life_payload = dict(studio=dict(life=dict(streets=dict(R20=dict(flow='dupla')))))
            _apply(t, life_payload)
            e_doc = editing.Document(e, neighborhood=True)
            d, token = deepcopy(studio.contents(e_doc.data)), studio.revision(e_doc)
            d.setdefault('life', {})['streets'] = dict(R20=dict(flow='dupla'))
            e_doc.publish('apply', e_doc.preview([], studio=d, token=token))
            self.assertEqual(t.read_bytes(), e.read_bytes())

        cases = [
            ('street', None, street_create, [dict(op='street', created=['R20'])]),
            ('fields_street', seed_street,
             [dict(op='fields', id='R20', fields=dict(kind='avenida', width=16))],
             [dict(op='fields', created=[])]),
            ('path', seed_street,
             [dict(op='path', id='R20', path=[[260, -40], [295, -20], [330, -20]])],
             [dict(op='path', created=[])]),
            ('create_and_fields', None,
             [dict(op='create', position=[280, 10], size=[10, 6, 12], kind='comercio'),
              dict(op='fields', id='C', fields=dict(angle=25, color='paint_ochre'))],
             [dict(op='create', created=['C']), dict(op='fields', created=[])]),
            ('house', None,
             [dict(op='house', position=[310, 20])],
             [dict(op='house', created=['C'])]),
            ('duplicate_house', None,
             [dict(op='duplicate', id='A', position=[270, 50])],
             [dict(op='duplicate', created=['C'])]),
            ('place', None,
             [dict(op='place', id='C196', position=[290, 50])],
             [dict(op='place', created=[])]),
            ('remove_lot', None,
             [dict(op='remove', id='C196')],
             [dict(op='remove', created=[])]),
            ('remove_street_trims_life', seed_street_with_life,
             [dict(op='remove', id='R20')],
             [dict(op='remove', created=[])]),
        ]
        for name, setup, actions, expected in cases:
            with self.subTest(op=name):
                _, t_path, e_path = self._vila_pair()
                if setup:
                    setup(t_path, e_path)
                self._assert_district_parity(t_path, e_path, actions, expected)
                if name == 'duplicate_house':
                    saved = studio.contents(editing.Document(t_path, neighborhood=True).data)
                    self.assertIn('C/light/luz-001', saved['lights'])
                    self.assertIn('C/npc/npc-001', saved['npcs'])
                    self.assertIn('C', saved['finishes'])
                elif name == 'remove_street_trims_life':
                    saved = studio.contents(editing.Document(t_path, neighborhood=True).data)
                    self.assertNotIn('R20', saved.get('life', {}).get('streets', {}))

    def test_single_proposal_composition_and_one_undo(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        path = _vila_workspace(Path(temp.name))
        cases = [
            ('house_light_studio', dict(
                district=dict(actions=[dict(op='house', position=[310, 20])]),
                content=[dict(op='create_light', house='C', position=[1.0, 2.0, 2.0])],
                studio=dict(lights={'C/light/luz-001': dict(power=9.0)}),
            ), lambda doc, prop: (
                self.assertEqual(prop['created'], [dict(op='house', created=['C']),
                                                   dict(op='create_light', created=['C/light/luz-001'])]),
                self.assertEqual(prop['operations']['district'], ['house']),
                self.assertIn('C', doc.buildings),
                self.assertEqual(studio.contents(doc.data)['lights']['C/light/luz-001']['power'], 9.0),
            )),
            ('house_construction_content', dict(
                district=dict(actions=[dict(op='house', position=[310, 20])]),
                construction=dict(house='C', actions=[dict(op='room', name='Anexo', floor=0, rect=[8.0, 0, 11.0, 4])]),
                content=[dict(op='create_light', house='C', position=[9.5, 2.0, 2.0])],
            ), lambda doc, prop: (
                self.assertIn('Anexo', works._layout(doc, 'C')['rooms']),
                self.assertIn('C/light/luz-001', studio.contents(doc.data)['lights']),
            )),
            ('street_and_life', dict(
                district=dict(actions=[dict(op='street', path=[[260, -40], [290, -25], [320, -25]], kind='residencial')]),
                studio=dict(life=dict(streets=dict(R20=dict(flow='dupla')))),
            ), lambda doc, prop: (
                self.assertIn('R20', doc.buildings),
                self.assertEqual(studio.contents(doc.data)['life']['streets']['R20'], dict(flow='dupla')),
            )),
        ]
        for name, payload, check in cases:
            with self.subTest(case=name):
                before = path.read_bytes()
                doc = editing.Document(path, neighborhood=True)
                proposal = change._preview(doc, payload, None)
                self.assertEqual(path.read_bytes(), before)
                doc.publish('apply', proposal)
                check(editing.Document(path, neighborhood=True), proposal)
                editing.Document(path, neighborhood=True).publish('undo')
                self.assertEqual(path.read_bytes(), before)

    def test_canopy_is_bounded_and_matches_between_editor_and_terminal(self):
        with TemporaryDirectory() as folder:
            window, terminal = (_vila_workspace(Path(folder) / name) for name in ('janela', 'terminal'))
            rows = json.loads(window.read_text(encoding='utf-8'))['buildings']
            for kind in ('street', 'scenery'):
                target = next(row['id'] for row in rows if row['classification'] == kind)

                def saved():
                    data = json.loads(terminal.read_text(encoding='utf-8'))
                    return next(row for row in data['buildings'] if row['id'] == target)

                with self.subTest(kind):
                    start = json.loads(terminal.read_text(encoding='utf-8'))
                    action = dict(op='fields', id=target, fields=dict(canopy=.5))
                    _editor_district_apply(window, [action])
                    _apply(terminal, dict(district=dict(actions=[action])))
                    self.assertEqual(window.read_bytes(), terminal.read_bytes())
                    self.assertEqual(saved()['canopy'], .5)
                    before = terminal.read_bytes()
                    for wrong in (.1, 2.5, True, '1'):
                        refused = dict(op='fields', id=target, fields=dict(canopy=wrong))
                        with self.assertRaises(ValueError):
                            _editor_district_apply(window, [refused])
                        with self.assertRaises(ValueError):
                            _apply(terminal, dict(district=dict(actions=[refused])))
                    self.assertEqual((window.read_bytes(), terminal.read_bytes()), (before, before))
                    plain = dict(op='fields', id=target, fields=dict(canopy=1))
                    _editor_district_apply(window, [plain])
                    _apply(terminal, dict(district=dict(actions=[plain])))
                    self.assertEqual(window.read_bytes(), terminal.read_bytes())
                    self.assertEqual(json.loads(terminal.read_text(encoding='utf-8')), start)

    def test_removing_last_lot_leaves_reopenable_empty_world(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        path = Path(temp.name) / 'district.json'
        lot = dict(id='S1', classification='scenery', position=[0, 0, 0], size=[10, 6, 12], kind='casa')
        # Uma linha por lote, como o editor grava: a escrita conserva esse formato e precisa aceitar zero linhas.
        path.write_text(f'{{\n  "format": {district.FORMAT},\n  "buildings": [\n    {json.dumps(lot)}\n  ]\n}}\n', encoding='utf-8')
        self.assertEqual(list(district.load(path)), ['S1'])
        _apply(path, dict(district=dict(actions=[dict(op='remove', id='S1')])))
        self.assertEqual(house.read_json(path)['buildings'], [])
        reopened = editing.Document(path, neighborhood=True)
        self.assertEqual((reopened.data['buildings'], reopened.buildings), ([], {}))

    def test_district_refusals_keep_file(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        path = _vila_workspace(root / 'vila')
        plan_path = root / 'vila' / 'plan.json'
        before_vila = path.read_bytes()
        before_plan = plan_path.read_bytes()

        cases = [
            ('plan_source', plan_path, False, dict(district=dict(actions=[dict(op='house', position=[10, 10])])),
             lambda d: (d['entity'] == 'district' and d['field'] == 'source'), before_plan),
            ('exterior_op', path, True, dict(district=dict(actions=[dict(op='exterior', fields=dict(view=200))])),
             lambda d: (d['entity'] == 'district' and d['field'] == 'actions[0]' and 'studio.exterior' in d['fix']), before_vila),
            ('street_over_house', path, True, dict(district=dict(actions=[dict(op='street', path=[[-10, 4], [20, 4]])])),
             lambda d: (d['entity'] == 'A' and d['field'] == 'position'), before_vila),
            ('missing_id', path, True, dict(district=dict(actions=[dict(op='remove', id='INEXISTENTE')])),
             lambda d: (d['entity'] == 'district' and d['field'] == 'actions[0]' and 'INEXISTENTE' in d['cause']), before_vila),
            ('bad_path', path, True, dict(district=dict(actions=[dict(op='street', path=[[260, -40]])])),
             lambda d: (d['entity'] == 'district' and d['field'] == 'actions[0]'), before_vila),
            ('second_action_fails', path, True, dict(district=dict(actions=[
                dict(op='house', position=[310, 20]),
                dict(op='remove', id='Z'),
            ])), lambda d: d['field'] == 'actions[1]', before_vila),
            ('fields_not_dict', path, True, dict(district=dict(actions=[dict(op='fields', id='C196', fields=[])])),
             lambda d: d['field'] == 'actions[0]', before_vila),
            ('id_not_str', path, True, dict(district=dict(actions=[dict(op='remove', id=['A'])])),
             lambda d: d['field'] == 'actions[0]', before_vila),
            ('empty_section', path, True, dict(district=[]),
             lambda d: (d['entity'] == 'change' and d['field'] == 'changes'), before_vila),
            ('malformed_section', path, True, dict(district=['x']),
             lambda d: (d['entity'] == 'district' and d['field'] == 'district'), before_vila),
            ('unknown_field', path, True, dict(district=dict(actions=[dict(op='house', position=[310, 20], extra=1)])),
             lambda d: d['field'] == 'actions[0]', before_vila),
            ('missing_field', path, True, dict(district=dict(actions=[dict(op='place', id='C196')])),
             lambda d: d['field'] == 'actions[0]', before_vila),
        ]
        for name, target, is_district, payload, check, before in cases:
            with self.subTest(case=name):
                doc = editing.Document(target, neighborhood=is_district)
                with self.assertRaises(Invalid) as blocked:
                    change._preview(doc, payload, None)
                detail = blocked.exception.detail
                self.assertTrue(all(detail[k] for k in ('entity', 'field', 'cause', 'fix')))
                self.assertTrue(check(detail), f'{name}: detail inesperado {detail}')
                self.assertEqual(target.read_bytes(), before)


class EditorWindowParityTests(test_session.Case):
    """Paridade ponta a ponta entre `Window.request('arrange'/'district', ...)` + `apply` e `change`."""

    def test_empty_object_on_open_ground_saves_undoes_and_matches_change(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        t_path, _ = _workspace(Path(temp.name) / 'terminal')
        e_dir = (Path(temp.name) / 'editor').resolve()
        e_path, _ = _workspace(e_dir)
        cases = e_dir / 'occurrences'
        cases.mkdir()
        for owner, name, value in ((project, 'SCENES', e_dir), (project, 'OCCURRENCES', cases),
                                   (project, 'PLAN', e_dir / 'plan.json')):
            p = patch.object(owner, name, value)
            p.start()
            self.addCleanup(p.stop)
        before = e_path.read_bytes()
        window = self.start(e_dir, dict(source='district.json', casa='B'))
        # No quintal e em terreno aberto, longe da casa: nenhum dos dois tem piso de cômodo embaixo.
        spots = [[-6.0, 0.0, 18.0], [1.0, 0.0, -40.0]]
        made = {}
        for spot in spots:
            empty = deepcopy(window.draft)
            self.assertEqual(window.request('arrange', dict(op='create_object', position=spot, yaw=90.0)), '')
            name, = window.created
            made[name] = spot
            self.assertEqual(window.entities[name]['kind'], 'object')
            # Desfazer e refazer antes de salvar: a janela devolve o rascunho do outro lado do passo.
            placed, window.draft = deepcopy(window.draft), empty
            self.assertEqual(window.request('restore'), '')
            self.assertNotIn(name, window.entities)
            window.draft = placed
            self.assertEqual(window.request('restore'), '')
            self.assertIn(name, window.entities)
        self.assertEqual(e_path.read_bytes(), before)
        self.assertEqual(window.request('apply'), '')
        _, items, _ = studio.load(e_path, neighborhood=True)
        self.assertEqual({name: items[name]['position'] for name in made}, made)

        _apply(t_path, dict(content=[dict(op='create_object', house='B', position=spot, yaw=90.0) for spot in spots]))
        self.assertEqual(json.loads(t_path.read_bytes()), json.loads(e_path.read_bytes()))
        self.assertEqual(window.request('undo'), '')
        self.assertEqual(e_path.read_bytes(), before)
        editing.Document(t_path, neighborhood=True).publish('undo')
        self.assertEqual(t_path.read_bytes(), before)

    def test_window_arrange_matches_change_apply(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        t_path, _ = _workspace(Path(temp.name) / 'terminal')
        e_dir = (Path(temp.name) / 'editor').resolve()
        e_path, _ = _workspace(e_dir)
        cases = e_dir / 'occurrences'
        cases.mkdir()
        for owner, name, value in ((project, 'SCENES', e_dir), (project, 'OCCURRENCES', cases),
                                   (project, 'PLAN', e_dir / 'plan.json')):
            p = patch.object(owner, name, value)
            p.start()
            self.addCleanup(p.stop)
        before = e_path.read_bytes()
        window = self.start(e_dir, dict(source='district.json', casa='B'))
        self.assertEqual(self.session.view.document.path.resolve(), e_path.resolve())
        self.assertEqual(window.request('arrange', dict(op='create_light', position=[1.0, 2.0, 3.0])), '')
        self.assertEqual(window.request('apply'), '')
        _apply(t_path, dict(content=[dict(op='create_light', house='B', position=[1.0, 2.0, 3.0])]))
        # Window.send ordena chaves JSON; compara dados no apply e bytes exatos no undo.
        self.assertEqual(json.loads(t_path.read_bytes()), json.loads(e_path.read_bytes()))
        self.assertEqual(window.request('undo'), '')
        self.assertEqual(e_path.read_bytes(), before)

    def test_window_district_matches_change_apply(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        t_path, _ = _workspace(Path(temp.name) / 'terminal')
        e_dir = (Path(temp.name) / 'editor').resolve()
        e_path, _ = _workspace(e_dir)
        cases = e_dir / 'occurrences'
        cases.mkdir()
        for owner, name, value in ((project, 'SCENES', e_dir), (project, 'OCCURRENCES', cases),
                                   (project, 'PLAN', e_dir / 'plan.json')):
            p = patch.object(owner, name, value)
            p.start()
            self.addCleanup(p.stop)
        action = dict(op='street', path=[[200, -60], [225.981, -45], [245, -45]], kind='residencial')
        before = e_path.read_bytes()
        window = self.start(e_dir, dict(source='district.json', casa=None))
        self.assertEqual(self.session.view.document.path.resolve(), e_path.resolve())
        self.assertEqual(window.request('district', action), '')
        self.assertEqual(window.request('apply'), '')
        _apply(t_path, dict(district=dict(actions=[action])))
        self.assertEqual(t_path.read_bytes(), e_path.read_bytes())
        self.assertEqual(window.request('undo'), '')
        self.assertEqual(e_path.read_bytes(), before)


class StudioPatchTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path, self.plan = _workspace(Path(temp.name))
        self.asset, self.resource = _asset(self.path)
        self.planted_light = next(e.id for e in self.doc().buildings['B'].entities.values() if e.kind == 'light')
        seed = _apply(self.path, dict(content=[
            dict(op='add', house='B', name='Vizinha', position=[0.0, 0.0, 12.0], yaw=0.0, category='npc'),
            dict(op='create_light', house='B', position=[1.0, 2.0, 3.0]),
            dict(op='create_sound', house='B', position=[1.0, 1.0, 2.0]),
            dict(op='create_object', house='B', name='Mesa', position=[0.5, 0.0, 1.0], yaw=0.0),
            dict(op='place', house='B', name=self.resource, position=[0.0, 0.0, 0.5]),
        ]))
        self.npc, self.light, self.sound, self.obj, self.inst = (row['created'][0] for row in seed['created'])

    def doc(self):
        return editing.Document(self.path, neighborhood=True)

    def test_exterior_budget(self):
        before = self.path.read_bytes()
        for mib in (32, 63, 64.5, 1025, True, '64'):
            with self.subTest(mib=mib), self.assertRaises(Invalid) as blocked:
                change._preview(self.doc(), dict(studio=dict(exterior=dict(budget=mib))), None)
            self.assertEqual(str(blocked.exception),
                             'exterior · exterior.budget: orçamento inválido. Use um número inteiro de 64 a 1024 MiB')
        self.assertEqual(self.path.read_bytes(), before)
        for mib in (64, 1024):
            _apply(self.path, dict(studio=dict(exterior=dict(budget=mib))))
            self.assertEqual(studio.contents(self.doc().data)['exterior']['budget'], mib)

    def test_studio_sections_patch_prune_and_undo(self):
        mark = dict(kind=blueprint.mark_kinds()[0], part=blueprint.body_parts()[0], side=blueprint.body_sides()[0],
                    along=0.5, radius=0.05, amount=0.6, age=0.2)
        clip = sorted(acoustics.clips())[0]
        cases = [
            ('finishes',
             dict(finishes=dict(B=dict(
                 materials={'procedural: parquet': dict(roughness=0.45)},
                 decals=[dict(position=[0.0, 0.0, 1.0], normal=[0.0, 1.0, 0.0], radius=0.3, color=[0.2, 0.2, 0.2], opacity=0.5, slip=0.1)],
                 lights={self.planted_light: dict(power=12.0)},
                 exterior=dict(wetness=0.4, haze=0.5, haze_color=[1.0, 1.0, 0.7]), distances=dict(facade=120.0)))),
             dict(finishes=dict(B=dict(
                 materials={'procedural: parquet': dict(roughness=None)}, decals=None,
                 lights={self.planted_light: dict(power=None)}, exterior=dict(wetness=None, haze=None, haze_color=None), distances=dict(facade=None)))),
             lambda d: self.assertEqual(d['finishes']['B']['distances']['facade'], 120.0),
             lambda d: self.assertNotIn('finishes', d)),
            ('ambients',
             dict(ambients={'B/sala': dict(fog=1.0, low=0.0, reverb=1.4)}),
             dict(ambients=None),
             lambda d: self.assertEqual(house.read_json(self.path)['studio']['ambients'], {'B/sala': dict(reverb=1.4)}),
             lambda d: self.assertNotIn('ambients', d)),
            ('exterior',
             dict(exterior=dict(view=200.0, detail=1.25, budget=256,
                                atmosphere=dict(haze_start=24, haze_color=[1.0, 1.0, 0.72], bloom=.45))),
             dict(exterior=dict(atmosphere=None)),
             lambda d: self.assertEqual(d['exterior']['atmosphere'], dict(haze_start=24, haze_color=[1.0, 1.0, 0.72], bloom=.45)),
             lambda d: self.assertEqual(d['exterior'], dict(view=200.0, detail=1.25, budget=256))),
            ('acoustics',
             dict(acoustics={self.asset: 'metal'}),
             dict(acoustics={self.asset: None}),
             lambda d: self.assertEqual(d['acoustics'][self.asset], 'metal'),
             lambda d: self.assertNotIn('acoustics', d)),
            ('npcs',
             dict(npcs={self.npc: dict(pose=blueprint.poses()[0], speed=1.2, mood=blueprint.moods()[0],
                                      gesture=blueprint.gestures()[-1], mood_amount=0.5, marks=[mark])}),
             dict(npcs={self.npc: dict(speed=None, gesture=None)}),
             lambda d: (self.assertEqual(d['npcs'][self.npc]['speed'], 1.2),
                        self.assertEqual(d['npcs'][self.npc]['gesture'], blueprint.gestures()[-1])),
             lambda d: (self.assertNotIn('speed', d['npcs'][self.npc]),
                        self.assertNotIn('gesture', d['npcs'][self.npc]))),
            ('lights',
             dict(lights={self.light: dict(power=5.0, color=[1.0, 0.8, 0.6], angle=60.0, direction=[0.0, -1.0, 0.0])}),
             dict(lights={self.light: dict(angle=None, direction=None)}),
             lambda d: self.assertEqual(d['lights'][self.light]['angle'], 60.0),
             lambda d: self.assertNotIn('angle', d['lights'][self.light])),
            ('sounds',
             dict(sounds={self.sound: dict(volume=0.7, range=12.0, clip=clip)}),
             dict(sounds={self.sound: dict(range=8.0)}),
             lambda d: self.assertEqual(d['sounds'][self.sound]['clip'], clip),
             lambda d: self.assertEqual(d['sounds'][self.sound]['range'], 8.0)),
            ('objects',
             dict(objects={self.obj: dict(name='Mesa Nova', yaw=30.0)}),
             dict(objects={self.obj: dict(yaw=0.0)}),
             lambda d: self.assertEqual(d['objects'][self.obj]['name'], 'Mesa Nova'),
             lambda d: self.assertEqual(d['objects'][self.obj]['yaw'], 0.0)),
            ('instances',
             dict(instances={self.inst: dict(solid=False, grip=[0.1, 0.2, 0.3], light=dict(offset=[0.0, 0.5, 0.0], power=2.0))}),
             dict(instances=None),
             lambda d: (self.assertFalse(d['instances'][self.inst]['solid']),
                        self.assertEqual(d['instances'][self.inst]['grip'], [0.1, 0.2, 0.3])),
             lambda d: (self.assertEqual(d['instances'], {}), studio.entities(self.doc(), d))),
            ('devices',
             dict(devices={self.asset: 'tv'}),
             dict(devices={self.asset: None}),
             lambda d: self.assertEqual(d['devices'][self.asset], 'tv'),
             lambda d: self.assertNotIn('devices', d)),
            ('players',
             dict(players=dict(ana=dict(name='Ana', eye=1.78, view='terceira', plays=False,
                                        carries=list(blueprint.gear()), starts=['kit_amostras'], walk=1.9))),
             dict(players=dict(ana=None)),
             lambda d: self.assertEqual(house.read_json(self.path)['studio']['players'], dict(ana=dict(name='Ana', walk=1.9))),
             lambda d: self.assertNotIn('players', d)),
            ('items',
             dict(items=dict(bigorna=dict(nome='Bigorna', modelo='espingarda', maximo=3))),
             dict(items=dict(bigorna=None)),
             lambda d: self.assertEqual(house.read_json(self.path)['studio']['items']['bigorna'],
                                        dict(nome='Bigorna', modelo='espingarda', maximo=3)),
             lambda d: self.assertNotIn('items', d)),
            ('treatments',
             dict(treatments=dict(torniquete=dict(nome='Garrote'), repouso=dict(segundos=[5, 9]))),
             dict(treatments=dict(torniquete=dict(nome=None))),
             lambda d: self.assertEqual(house.read_json(self.path)['studio']['treatments'], dict(torniquete=dict(nome='Garrote'))),
             lambda d: self.assertNotIn('treatments', d)),
            ('life',
             dict(life=dict(people=12, seed=0, streets=dict(R1=dict(people=1.0, flow='dupla')))),
             dict(life=dict(people=0, streets=dict(R1=dict(flow='auto')))),
             lambda d: self.assertEqual(house.read_json(self.path)['studio']['life'],
                                        dict(people=12, streets=dict(R1=dict(flow='dupla')))),
             lambda d: self.assertNotIn('life', d)),
        ]
        if HAS_NUMPY:
            import motion_base
            owner = cast.read()['characters'][0]['id']
            style = motion_base.styles()[0]['id']
            cases.append(('motion',
                          dict(motion={owner: dict(styles=dict(walk=[style]))}),
                          dict(motion={owner: dict(styles=dict(walk=None))}),
                          lambda d, o=owner, s=style: self.assertEqual(d['motion'][o]['styles']['walk'], [s]),
                          lambda d: self.assertNotIn('motion', d)))
        for name, apply_patch, clear_patch, check_apply, check_clear in cases:
            with self.subTest(section=name):
                before = self.path.read_bytes()
                _apply(self.path, dict(studio=apply_patch))
                check_apply(studio.contents(self.doc().data))
                _apply(self.path, dict(studio=clear_patch))
                check_clear(studio.contents(self.doc().data))
                self.doc().publish('undo')
                self.doc().publish('undo')
                self.assertEqual(self.path.read_bytes(), before)

    def test_studio_refusals_keep_file(self):
        before = self.path.read_bytes()
        cases = [
            ('finishes', dict(finishes=dict(B=dict(materials={'procedural: parquet': dict(roughness=2)}))), None),
            ('finishes_empty_explicit', dict(finishes={'Z': {}}), None),
            ('ambients', dict(ambients={'B/sala': dict(fog=5)}), None),
            ('exterior', dict(exterior=dict(view=10)), None),
            ('district_atmosphere', dict(exterior=dict(atmosphere=dict(haze_start=201))), ('exterior', 'exterior.atmosphere.haze_start')),
            ('district_bloom', dict(exterior=dict(atmosphere=dict(bloom=1.01))), ('exterior', 'exterior.atmosphere.bloom')),
            ('acoustics', dict(acoustics={self.asset: 'borracha'}), None),
            ('npcs', dict(npcs={self.npc: dict(speed=5)}), None),
            ('npcs_gesture', dict(npcs={self.npc: dict(gesture='Dançar')}), (self.npc, 'npc.gesture')),
            ('lights', dict(lights={self.light: dict(power=-1)}), None),
            ('sounds', dict(sounds={self.sound: dict(volume=2)}), None),
            ('objects', dict(objects={self.obj: dict(name='   ')}), None),
            ('instances', dict(instances={self.inst: dict(scale=999)}), None),
            ('instances_grip_vec', dict(instances={self.inst: dict(grip=[0.1, 0.2])}), (self.inst, 'grip')),
            ('instances_grip_range', dict(instances={self.inst: dict(grip=[4, 0, 0])}), None),
            ('devices', dict(devices={self.asset: 'geladeira'}), None),
            ('players_reserved', dict(players={cast.usual()['id']: dict(name='Corpo')}), (cast.usual()['id'], 'players')),
            ('items_modelo', dict(items=dict(bigorna=dict(nome='Bigorna', modelo='mara'))), ('bigorna', 'items.modelo')),
            ('items_maximo_zero', dict(items=dict(bigorna=dict(nome='Bigorna', maximo=0))), ('bigorna', 'items.maximo')),
            ('items_visivel', dict(items=dict(bigorna=dict(nome='Bigorna', visivel=0))), ('bigorna', 'items.visivel')),
            ('items_lanterna', dict(items=dict(lanterna=dict(nome='Lanterna'))), ('lanterna', 'items')),
            ('treatments_id', dict(treatments=dict(sutura=dict(estoque=1))), ('sutura', 'treatments')),
            ('treatments_segundos', dict(treatments=dict(bandagem=dict(segundos=[1]))), ('bandagem', 'treatments.segundos')),
            ('treatments_zero', dict(treatments=dict(bandagem=dict(segundos=[0, 1]))), ('bandagem', 'treatments.segundos')),
            ('treatments_estoque', dict(treatments=dict(compressao=dict(estoque=2))), ('compressao', 'treatments.estoque')),
            ('players_two_plays', dict(players=dict(ana=dict(name='Ana', plays=True),
                                                    bruno=dict(name='Bruno', plays=True))), ('bruno', 'players.plays')),
            ('players_eye', dict(players=dict(ana=dict(name='Ana', eye=3))), ('ana', 'players.eye')),
            ('players_view', dict(players=dict(ana=dict(name='Ana', view='lado'))), ('ana', 'players.view')),
            ('players_carries', dict(players=dict(ana=dict(name='Ana', model='mara'))), ('ana', 'players.carries')),
            ('life_people', dict(life=dict(people=99)), ('bairro', 'life.people')),
            ('life_flow', dict(life=dict(streets={'R1': dict(flow='x')})), ('R1', 'flow')),
            ('life_street_bad_type', dict(life=dict(streets={'R1': 'x'})), ('R1', 'life.streets')),
        ]
        if HAS_NUMPY:
            cases.append(('motion', dict(motion={'*': dict(depth=1.0)}), None))
        for name, patch_data, expected in cases:
            with self.subTest(case=name):
                with self.assertRaises(Invalid) as blocked:
                    change._preview(self.doc(), dict(studio=patch_data), None)
                if expected is not None:
                    self.assertEqual((blocked.exception.detail['entity'], blocked.exception.detail['field']), expected)
                self.assertEqual(self.path.read_bytes(), before)
        # Em --plan (sem chave buildings), _trim_life não falha e remove ruas inexistentes.
        plan_doc = editing.Document(project.PLAN, neighborhood=False)
        plan_prop = change._preview(plan_doc, dict(studio=dict(life=dict(people=6, streets={'R-apagada': dict(cars=2)}))), None)
        self.assertEqual(plan_prop['data']['life'], dict(people=6))
        with self.assertRaises(Invalid) as unknown:
            change._preview(self.doc(), dict(studio=dict(desconhecida={})), None)
        for section in change.STUDIO_SECTIONS:
            self.assertIn(section, unknown.exception.detail['fix'])
        with self.assertRaises(Invalid) as stale:
            change._preview(self.doc(), dict(studio=dict(exterior=dict(view=200.0))), 'revisao-antiga')
        self.assertEqual(stale.exception.detail['field'], 'revision')
        self.assertEqual(self.path.read_bytes(), before)


class OrderAndEdgeCaseTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path, self.plan = _workspace(Path(temp.name))

    def doc(self):
        return editing.Document(self.path, neighborhood=True)

    def test_single_proposal_content_before_studio_with_one_undo(self):
        before = self.path.read_bytes()
        payload = dict(
            content=[
                dict(op='create_object', house='B', name='Banco', position=[0.0, 0.0, 12.0], yaw=0.0),
                dict(op='create_light', house='B', position=[1.0, 2.0, 3.0]),
                dict(op='create_sound', house='B', position=[1.0, 1.0, 2.0]),
                dict(op='add', house='B', name='Vizinha', position=[0.0, 0.0, 12.5], yaw=0.0, category='npc'),
                dict(op='dialogue', house='B', entity='B/npc/npc-001', lines=FALAS),
            ],
            studio=dict(
                finishes=dict(B=dict(materials={'procedural: parquet': dict(roughness=0.4)})),
                ambients={'B/sala': dict(reverb=1.3)},
                lights={'B/light/luz-001': dict(power=7.5)},
            ),
        )
        proposal = change._preview(self.doc(), payload, None)
        self.assertEqual(self.path.read_bytes(), before)
        self.doc().publish('apply', proposal)
        after = self.path.read_bytes()
        saved = studio.contents(self.doc().data)
        self.assertEqual(saved['lights']['B/light/luz-001']['power'], 7.5)
        self.assertEqual(saved['npcs']['B/npc/npc-001']['categories'], FALAS['categories'])
        self.assertEqual(saved['ambients']['B/sala'], dict(reverb=1.3))
        self.assertEqual(saved['finishes']['B']['materials']['procedural: parquet'], dict(roughness=0.4))
        self.doc().publish('undo')
        self.assertEqual(self.path.read_bytes(), before)
        self.doc().publish('redo')
        self.assertEqual(json.loads(self.path.read_bytes()), json.loads(after))

    def test_full_canonical_order_single_proposal(self):
        before = self.path.read_bytes()
        asset, _ = _asset(self.path)
        new_yaw = self.doc().buildings['B'].entities[asset].components['yaw'] + 10.0
        payload = dict(
            construction=dict(house='B', actions=[
                dict(op='room', name='Deposito', floor=0, rect=[8, 0, 10, 2]),
                dict(op='opening', id=WALL, opening='door', center=0.0, width=1.2, reverse=False),
                dict(op='switch', id=WALL, clearance=0.24),
            ]),
            content=[dict(op='create_light', house='B', position=[9.0, 2.0, 1.0])],
            studio=dict(ambients={'B/comodo-1': dict(reverb=1.5)}),
            blueprint=dict(graphs={GRAPH: GRAPH_BODY}, bindings={TRIGGER: dict(graph=GRAPH, refs={'luz': 'B/light/luz-001'})}),
            scene=[dict(id=asset, after=dict(yaw=new_yaw))],
        )
        proposal = change._preview(self.doc(), payload, None)
        self.assertEqual(self.path.read_bytes(), before)
        self.doc().publish('apply', proposal)
        after = self.path.read_bytes()
        updated = self.doc()
        self.assertIn('Deposito', works._layout(updated, 'B')['rooms'])
        self.assertEqual(studio.contents(updated.data)['ambients']['B/comodo-1'], dict(reverb=1.5))
        self.assertEqual(studio.contents(updated.data)['bindings'][TRIGGER]['refs']['luz'], 'B/light/luz-001')
        self.assertAlmostEqual(updated.buildings['B'].entities[asset].components['yaw'], new_yaw)
        self.doc().publish('undo')
        self.assertEqual(self.path.read_bytes(), before)
        self.doc().publish('redo')
        self.assertEqual(json.loads(self.path.read_bytes()), json.loads(after))

    def test_content_edge_cases_and_legacy_format(self):
        before = self.path.read_bytes()
        bad_items = [
            dict(op='create_light', house='C', position=[0.0, 1.0, 0.0]),
            dict(op='create_light', house='Z', position=[0.0, 1.0, 0.0]),
            dict(op='import', name='', source='a.glb', category='mobilia'),
            dict(op='reimport', name='inexistente'),
            dict(op='instantiate', house='B', name='inexistente', position=[0.0, 0.0, 0.0]),
            dict(op='prefab', house='B', name='p', selection=[]),
            dict(op='prefab', house='B', name='p', selection=['B/asset/inexistente']),
            dict(op='place', house='B', name='modelo', position=[0.0, 1.0]),
            dict(op='device', house='B', entity='B/object/x', id='B/object/y', kind='tv'),
        ]
        for item in bad_items:
            with self.subTest(item=item):
                with self.assertRaises(Invalid):
                    change._preview(self.doc(), dict(content=[item]), None)
                self.assertEqual(self.path.read_bytes(), before)
        # create_object sem name e com name vazio continuam aceitos.
        for extra in ({}, dict(name='')):
            prop = change._preview(self.doc(), dict(content=[dict(op='create_object', house='B', **extra)]), None)
            self.assertTrue(prop['created'][0]['created'])
        # Formato antigo (entity sem house) continua aceito para duplicate, category e remove.
        asset, _ = _asset(self.path)
        clone, = _apply(self.path, dict(content=[dict(op='duplicate', entity=asset, offset=[0.1, 0.0, 0.0])]))['created'][0]['created']
        _apply(self.path, dict(content=[dict(op='category', entity=clone, category='tv')]))
        self.assertEqual(studio.contents(self.doc().data)['devices'][clone], 'tv')
        _apply(self.path, dict(content=[dict(op='remove', entity=clone)]))
        self.assertNotIn(clone, studio.contents(self.doc().data)['instances'])


class CatalogShowAndCliTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.path, _ = _workspace(self.root)

    def doc(self):
        return editing.Document(self.path, neighborhood=True)

    def test_catalog_matches_source_tables(self):
        cat = change._catalog()
        self.assertTrue(cat['ok'])
        self.assertEqual(cat['order'], list(change.SECTIONS))
        self.assertEqual(cat['order'][0], 'district')
        dist = cat['sections']['district']
        self.assertEqual(tuple(dist['operations']), change.DISTRICT_OPS)
        self.assertNotIn('exterior', dist['operations'])
        self.assertEqual(dist['streets']['kinds'], streets.KINDS)
        self.assertEqual(dist['streets']['floors'], streets.FLOORS)
        self.assertEqual(dist['streets']['toggles'], streets.TOGGLES)
        self.assertEqual(dist['streets']['counts'], list(streets.COUNTS))
        self.assertEqual(dist['streets']['max_length'], dict(max=streets._LONGEST, unit='m'))
        self.assertEqual(list(dist['streets']['fields']), list(streets.FIELDS))
        for key, (lo, hi) in streets.RANGES.items():
            entry = dist['streets']['fields'][key]
            self.assertEqual((entry['min'], entry['max']), (lo, hi))
        self.assertEqual(set(dist['streets']['defaults']), {'', *streets.KINDS})
        self.assertEqual(set(dist['streets']['furniture']), set(furniture.SIZE))
        self.assertEqual(dist['scenery']['kinds'], scenery.KINDS)
        self.assertEqual(dist['scenery']['colors'], scenery.COLORS)
        self.assertEqual(set(dist['scenery']['least']), set(scenery.LEAST))
        self.assertEqual(list(dist['scenery']['fields']), list(district._SCENERY))
        # Números soltos omitidos não aparecem repetidos no catálogo.
        self.assertNotIn('min', dist['scenery']['fields']['angle'])
        self.assertNotIn('values', dist['scenery']['fields']['turn'])
        self.assertNotIn('min', dist['streets']['fields']['color'])
        self.assertNotIn('max_length', dist['streets']['fields']['name'])
        self.assertNotIn('min_points', dist['streets']['fields']['path'])
        self.assertEqual(cat['sections']['construction']['operations'].keys(), works.OPERATIONS.keys())
        self.assertEqual(tuple(cat['sections']['content']['operations']), change.CONTENT_OPS)
        for op_spec in cat['sections']['content']['operations'].values():
            self.assertEqual(set(op_spec), {'required', 'optional', 'house', 'target'})
        st = cat['sections']['studio']['sections']
        self.assertIn('poda', cat['sections']['studio']['patch'])
        self.assertEqual(set(st), set(change.STUDIO_SECTIONS))
        self.assertEqual(set(st['finishes']['materials']['fields']), set(studio._MATERIAL_FIELDS))
        self.assertEqual(set(st['finishes']['decals']['fields']), set(studio._DECAL_FIELDS))
        self.assertEqual(set(st['finishes']['lights']), set(studio._LIGHT_FIELDS))
        self.assertEqual(set(st['finishes']['exterior']), set(studio._EXTERIOR_FIELDS))
        self.assertEqual(set(st['finishes']['distances']), set(studio._DISTANCE_FIELDS))
        # Limites soltos repetidos à mão não constam no catálogo.
        self.assertNotIn('max_layers', st['finishes']['materials'])
        self.assertNotIn('max_items', st['finishes']['decals'])
        self.assertNotIn('max_per_house', st['lights'])
        self.assertNotIn('max_per_house', st['sounds'])
        self.assertEqual(st['npcs']['fields']['voice_actor'], dict(type='int'))
        for key, (default, lo, hi) in studio.AMBIENT_RANGE.items():
            self.assertEqual(st['ambients']['fields'][key], dict(default=default, min=lo, max=hi))
        for key, (default, lo, hi) in studio.EXTERIOR_RANGE.items():
            self.assertEqual((st['exterior'][key]['default'], st['exterior'][key]['min'], st['exterior'][key]['max']), (default, lo, hi))
        self.assertEqual(st['devices']['values'], list(studio.DEVICE_KINDS))
        self.assertEqual(st['acoustics']['values'], list(acoustics.MATERIALS))
        self.assertEqual(st['npcs']['fields']['gesture'], dict(values=list(blueprint.gestures())))
        self.assertEqual((st['npcs']['fields']['speed']['min'], st['npcs']['fields']['speed']['max']), studio.NPC_SPEED)
        self.assertEqual((st['npcs']['fields']['marks']['ranges']['radius']['min'],
                          st['npcs']['fields']['marks']['ranges']['radius']['max']), blueprint.MARK_RANGE['radius'])
        self.assertEqual(st['instances']['fields']['grip'], dict(type='vec3', unit='m'))
        self.assertNotIn('min', st['instances']['fields']['grip'])
        self.assertNotIn('max', st['instances']['fields']['grip'])
        self.assertEqual((st['instances']['fields']['scale']['min'], st['instances']['fields']['scale']['max']),
                         (editing.MIN_SCALE, editing.MAX_SCALE))
        self.assertEqual(st['instances']['fields']['yaw']['max'], editing.MAX_YAW)
        players = st['players']
        defaults = studio._player_defaults()
        self.assertTrue(players['trimmed_defaults'])
        self.assertEqual(players['id_pattern'], studio.PLAYER_ID.pattern)
        self.assertEqual(set(players['fields']), set(studio.PLAYER_FIELDS))
        self.assertEqual(players['fields']['model'], dict(values=sorted(studio._player_models()), default=studio._player_body()))
        self.assertEqual(players['fields']['view'], dict(type='string', default=defaults['view']))
        self.assertNotIn('values', players['fields']['view'])
        self.assertEqual(players['fields']['carries'], dict(type='list', values=list(blueprint.gear()), default=list(defaults['carries'])))
        self.assertEqual(players['fields']['starts'], dict(type='list', values=list(studio.COUNTED_GEAR), default=list(defaults['starts'])))
        self.assertEqual(players['fields']['plays'], dict(type='bool', default=defaults['plays']))
        for key, (default, lo, hi) in studio.PLAYER_RANGE.items():
            entry = players['fields'][key]
            self.assertEqual((entry['default'], entry['min'], entry['max']), (default, lo, hi))
        items_cat = st['items']
        self.assertEqual(items_cat['id_pattern'], studio.ITEM_ID.pattern)
        self.assertEqual(set(items_cat['fields']), set(studio.ITEM_FIELDS))
        self.assertEqual(items_cat['fields']['modelo'], dict(values=sorted(studio.item_models())))
        self.assertEqual(items_cat['fields']['maximo'], dict(min=1, max=999))
        self.assertEqual(items_cat['fields']['visivel'], dict(type='bool', default=True))
        life_cat = st['life']
        self.assertTrue(life_cat['trimmed_defaults'])
        for key, (default, lo, hi) in life.RANGE.items():
            entry = life_cat['fields'][key]
            self.assertEqual((entry['default'], entry['min'], entry['max']), (default, lo, hi))
            self.assertEqual(entry.get('type') == 'int', key in life.WHOLE)
        for key, default in life.HOURS.items():
            entry = life_cat['fields'][key]
            self.assertEqual(entry, dict(type='list', length=len(default), default=list(default)))
            self.assertNotIn('min', entry)
            self.assertNotIn('max', entry)
        for key, (default, lo, hi) in life.STREET.items():
            entry = life_cat['fields']['streets']['fields'][key]
            self.assertEqual((entry['default'], entry['min'], entry['max']), (default, lo, hi))
        self.assertEqual(life_cat['fields']['streets']['fields']['flow'],
                         dict(values=list(life.FLOWS), default=life._STREET['flow']))
        self.assertEqual(cat['units']['time'], 'h')
        json.dumps(cat, allow_nan=False)

    def test_show_table_and_errors(self):
        _apply(self.path, dict(studio=dict(
            ambients={'B/sala': dict(reverb=1.4)},
            players=dict(ana=dict(name='Ana', walk=1.9)),
            items=dict(bigorna=dict(nome='Bigorna', maximo=3)),
            life=dict(people=12, streets=dict(R1=dict(flow='dupla'))),
        )))
        doc = self.doc()
        token = studio.revision(doc)
        asset_id, _ = _asset(self.path)
        for section, entity, check in (
            ('district', None, lambda r: self.assertTrue({'A', 'B', 'R1'} <= set(r['data']))),
            ('district', 'R1', lambda r: self.assertEqual((r['entity'], r['data']['id']), ('R1', 'R1'))),
            ('ambients', None, lambda r: self.assertEqual(r['data'], {'B/sala': dict(reverb=1.4)})),
            ('ambients', 'B/sala', lambda r: self.assertEqual((r['entity'], r['data']), ('B/sala', dict(reverb=1.4)))),
            ('players', None, lambda r: self.assertEqual(r['data'], dict(ana=dict(name='Ana', walk=1.9)))),
            ('items', None, lambda r: self.assertEqual(r['data']['bigorna'], dict(nome='Bigorna', maximo=3))),
            ('items', 'bigorna', lambda r: self.assertEqual((r['entity'], r['data']), ('bigorna', dict(nome='Bigorna', maximo=3)))),
            ('players', 'ana', lambda r: self.assertEqual((r['entity'], r['data']), ('ana', dict(name='Ana', walk=1.9)))),
            ('life', None, lambda r: self.assertEqual(r['data'], dict(people=12, streets=dict(R1=dict(flow='dupla'))))),
            ('construction', None, lambda r: self.assertIn('B', r['data'])),
            ('construction', 'B', lambda r: self.assertEqual(r['entity'], 'B')),
            ('scene', asset_id, lambda r: self.assertEqual(r['entity'], asset_id)),
            ('studio', None, lambda r: self.assertEqual(r['data'], studio.contents(doc.data))),
            ('studio', 'B/sala', lambda r: self.assertIn('ambients', r['data'])),
            ('blueprint', None, lambda r: self.assertEqual(set(r['data']), {'graphs', 'bindings'})),
        ):
            with self.subTest(section=section, entity=entity):
                result = change._show(doc, section, entity)
                self.assertEqual((result['ok'], result['revision']), (True, token))
                check(result)
        for section, entity in (('desconhecida', None), ('district', 'Z'), ('ambients', 'B/inexistente'), ('players', 'inexistente'), ('items', 'inexistente'),
                                ('construction', 'C'), ('scene', 'B/asset/inexistente'),
                                ('studio', 'nao-existe'), ('blueprint', 'nao-existe')):
            with self.subTest(bad=(section, entity)):
                with self.assertRaises(Invalid):
                    change._show(doc, section, entity)
        plan_doc = editing.Document(project.PLAN, neighborhood=False)
        with self.assertRaises(Invalid) as blocked:
            change._show(plan_doc, 'district')
        self.assertEqual((blocked.exception.detail['entity'], blocked.exception.detail['field']), ('district', 'source'))

    def test_cli_json_roundtrip_and_errors(self):
        code, out, err = _run_cli(['change', 'catalog', '--json'])
        self.assertEqual((code, err), (0, ''))
        self.assertTrue(json.loads(out)['ok'])
        code, out, err = _run_cli(['change', 'show', '--district', str(self.path), '--section', 'ambients', '--json'])
        self.assertEqual((code, err), (0, ''))
        self.assertEqual(json.loads(out)['revision'], studio.revision(self.doc()))

        code, out, err = _run_cli(['change', 'show', '--district', str(self.path), '--section', 'district', '--entity', 'R1', '--json'])
        self.assertEqual((code, err), (0, ''))
        shown = json.loads(out)
        self.assertTrue(shown['ok'])
        self.assertEqual((shown['entity'], shown['data']['id']), ('R1', 'R1'))

        before = self.path.read_bytes()
        changes_file, proposal_file = self.root / 'changes.json', self.root / 'proposal.json'
        changes_file.write_text(json.dumps(dict(
            district=dict(actions=[dict(op='street', path=[[200, -60], [225.981, -45], [245, -45]], kind='residencial')]),
            studio=dict(ambients={'B/sala': dict(reverb=1.5)}),
        )))
        code, out, err = _run_cli(['change', 'preview', '--district', str(self.path), '--changes', str(changes_file), '--json'])
        self.assertEqual((code, err), (0, ''))
        proposal_file.write_text(out)
        self.assertEqual(self.path.read_bytes(), before)
        code, out, err = _run_cli(['change', 'apply', '--district', str(self.path), '--proposal', str(proposal_file), '--json'])
        self.assertEqual((code, err), (0, ''))
        receipt = json.loads(out)
        self.assertTrue(receipt['ok'])
        self.assertIn('district', receipt['affected'])
        code, out, err = _run_cli(['change', 'undo', '--district', str(self.path), '--json'])
        self.assertEqual((code, err), (0, ''))
        self.assertTrue(json.loads(out)['ok'])
        self.assertEqual(self.path.read_bytes(), before)

        bad_file = self.root / 'bad.json'
        for argv, payload, expected in (
            (['change', 'show', '--district', str(self.path), '--section', 'desconhecida', '--json'], None, None),
            (['change', 'preview', '--plan', str(self.root / 'plan.json'), '--changes', str(bad_file), '--json'],
             dict(district=dict(actions=[dict(op='house', position=[10, 10])])), ('district', 'source')),
            (['change', 'preview', '--district', str(self.path), '--changes', str(bad_file), '--json'], dict(studio=dict(desconhecida={})), None),
            (['change', 'preview', '--district', str(self.path), '--changes', str(bad_file), '--json'], dict(studio=dict(ambients={'B/sala': dict(fog=5)})), None),
            (['change', 'preview', '--district', str(self.path), '--changes', str(bad_file), '--json'],
             dict(studio=dict(players=dict(ana=dict(name='Ana', eye=3)))), ('ana', 'players.eye')),
            (['change', 'preview', '--district', str(self.path), '--changes', str(bad_file), '--json'],
             dict(studio=dict(life=dict(people=99))), ('bairro', 'life.people')),
        ):
            with self.subTest(argv=argv, payload=payload):
                if payload is not None:
                    bad_file.write_text(json.dumps(payload))
                code, out, err = _run_cli(argv)
                self.assertEqual((code, out), (1, ''))
                body = json.loads(err)
                self.assertFalse(body['ok'])
                if expected is not None:
                    self.assertEqual((body['detail']['entity'], body['detail']['field']), expected)
                self.assertTrue(all(body['detail'][k] for k in ('entity', 'field', 'cause', 'fix')))


if __name__ == '__main__':
    unittest.main()
