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
import change
import dev
import district
import editing
import house
import occurrence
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
    """Copia district.json e plan.json para `root`, com imports/ real e symlinks por .glb."""
    root.mkdir(parents=True, exist_ok=True)
    d_path, p_path = root / 'district.json', root / 'plan.json'
    d_path.write_bytes(district.DEFAULT_PLAN.with_name('district.json').read_bytes())
    p_path.write_bytes(district.DEFAULT_PLAN.read_bytes())
    imports_dir = root / 'imports'
    imports_dir.mkdir()
    for glb in (change.works.SCENE_DIR / 'imports').glob('*.glb'):
        (imports_dir / glb.name).symlink_to(glb)
    return d_path, p_path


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


def _editor_apply(path: Path, fn):
    doc = editing.Document(path, neighborhood=True)
    d, token = deepcopy(studio.contents(doc.data)), studio.revision(doc)
    fn(doc, d, 'B')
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

    def _assert_parity(self, t_path, e_path, payload, editor_fn):
        before = t_path.read_bytes()
        self.assertEqual(e_path.read_bytes(), before)
        doc = editing.Document(t_path, neighborhood=True)
        proposal = change._preview(doc, payload, None)
        self.assertEqual(t_path.read_bytes(), before)
        doc.publish('apply', proposal)
        _editor_apply(e_path, editor_fn)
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
        glbs = sorted((change.works.SCENE_DIR / 'imports').glob('*.glb'), key=lambda p: p.stat().st_size)[:2]
        if len(glbs) < 2:
            self.skipTest('Menos de dois GLBs disponíveis em engine/scene/imports')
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


class EditorWindowParityTests(test_session.Case):
    """Paridade ponta a ponta entre `Window.request('arrange', ...)` + `apply` e `change`."""

    def test_window_arrange_matches_change_apply(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        t_path, _ = _workspace(Path(temp.name) / 'terminal')
        e_dir = (Path(temp.name) / 'editor').resolve()
        e_path, _ = _workspace(e_dir)
        cases = e_dir / 'occurrences'
        cases.mkdir()
        for owner, name, value in ((occurrence, 'SCENE_DIR', e_dir), (occurrence, 'OCCURRENCES_DIR', cases),
                                   (occurrence, 'VIG_PLAN', e_dir / 'plan.json')):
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
                 exterior=dict(wetness=0.4), distances=dict(facade=120.0)))),
             dict(finishes=dict(B=dict(
                 materials={'procedural: parquet': dict(roughness=None)}, decals=None,
                 lights={self.planted_light: dict(power=None)}, exterior=dict(wetness=None), distances=dict(facade=None)))),
             lambda d: self.assertEqual(d['finishes']['B']['distances']['facade'], 120.0),
             lambda d: self.assertNotIn('finishes', d)),
            ('ambients',
             dict(ambients={'B/sala': dict(fog=1.0, low=0.0, reverb=1.4)}),
             dict(ambients=None),
             lambda d: self.assertEqual(house.read_json(self.path)['studio']['ambients'], {'B/sala': dict(reverb=1.4)}),
             lambda d: self.assertNotIn('ambients', d)),
            ('exterior',
             dict(exterior=dict(view=200.0, detail=1.25, budget=256)),
             dict(exterior=None),
             lambda d: self.assertEqual(d['exterior']['budget'], 256),
             lambda d: self.assertNotIn('exterior', d)),
            ('acoustics',
             dict(acoustics={self.asset: 'metal'}),
             dict(acoustics={self.asset: None}),
             lambda d: self.assertEqual(d['acoustics'][self.asset], 'metal'),
             lambda d: self.assertNotIn('acoustics', d)),
            ('npcs',
             dict(npcs={self.npc: dict(pose=blueprint.poses()[0], speed=1.2, mood=blueprint.moods()[0], mood_amount=0.5, marks=[mark])}),
             dict(npcs={self.npc: dict(speed=None)}),
             lambda d: self.assertEqual(d['npcs'][self.npc]['speed'], 1.2),
             lambda d: self.assertNotIn('speed', d['npcs'][self.npc])),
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
             dict(instances={self.inst: dict(solid=False, light=dict(offset=[0.0, 0.5, 0.0], power=2.0))}),
             dict(instances=None),
             lambda d: self.assertFalse(d['instances'][self.inst]['solid']),
             lambda d: (self.assertEqual(d['instances'], {}), studio.entities(self.doc(), d))),
            ('devices',
             dict(devices={self.asset: 'tv'}),
             dict(devices={self.asset: None}),
             lambda d: self.assertEqual(d['devices'][self.asset], 'tv'),
             lambda d: self.assertNotIn('devices', d)),
        ]
        if HAS_NUMPY:
            import motion_base
            owner = json.loads(motion_base.CATALOG.read_text(encoding='utf-8'))['characters'][0]['id']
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
            ('finishes', dict(finishes=dict(B=dict(materials={'procedural: parquet': dict(roughness=2)})))),
            ('finishes_empty_explicit', dict(finishes={'Z': {}})),
            ('ambients', dict(ambients={'B/sala': dict(fog=5)})),
            ('exterior', dict(exterior=dict(view=10))),
            ('acoustics', dict(acoustics={self.asset: 'borracha'})),
            ('npcs', dict(npcs={self.npc: dict(speed=5)})),
            ('lights', dict(lights={self.light: dict(power=-1)})),
            ('sounds', dict(sounds={self.sound: dict(volume=2)})),
            ('objects', dict(objects={self.obj: dict(name='   ')})),
            ('instances', dict(instances={self.inst: dict(scale=999)})),
            ('devices', dict(devices={self.asset: 'geladeira'})),
        ]
        if HAS_NUMPY:
            cases.append(('motion', dict(motion={'*': dict(depth=1.0)})))
        for name, patch_data in cases:
            with self.subTest(case=name):
                with self.assertRaises(Invalid):
                    change._preview(self.doc(), dict(studio=patch_data), None)
                self.assertEqual(self.path.read_bytes(), before)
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
        self.assertEqual((st['npcs']['fields']['speed']['min'], st['npcs']['fields']['speed']['max']), studio.NPC_SPEED)
        self.assertEqual((st['npcs']['fields']['marks']['ranges']['radius']['min'],
                          st['npcs']['fields']['marks']['ranges']['radius']['max']), blueprint.MARK_RANGE['radius'])
        self.assertEqual((st['instances']['fields']['scale']['min'], st['instances']['fields']['scale']['max']),
                         (editing.MIN_SCALE, editing.MAX_SCALE))
        self.assertEqual(st['instances']['fields']['yaw']['max'], editing.MAX_YAW)
        json.dumps(cat, allow_nan=False)

    def test_show_table_and_errors(self):
        _apply(self.path, dict(studio=dict(ambients={'B/sala': dict(reverb=1.4)})))
        doc = self.doc()
        token = studio.revision(doc)
        asset_id, _ = _asset(self.path)
        for section, entity, check in (
            ('ambients', None, lambda r: self.assertEqual(r['data'], {'B/sala': dict(reverb=1.4)})),
            ('ambients', 'B/sala', lambda r: self.assertEqual((r['entity'], r['data']), ('B/sala', dict(reverb=1.4)))),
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
        for section, entity in (('desconhecida', None), ('ambients', 'B/inexistente'), ('construction', 'C'),
                                ('scene', 'B/asset/inexistente'), ('studio', 'nao-existe'), ('blueprint', 'nao-existe')):
            with self.subTest(bad=(section, entity)):
                with self.assertRaises(Invalid):
                    change._show(doc, section, entity)

    def test_cli_json_roundtrip_and_errors(self):
        code, out, err = _run_cli(['change', 'catalog', '--json'])
        self.assertEqual((code, err), (0, ''))
        self.assertTrue(json.loads(out)['ok'])
        code, out, err = _run_cli(['change', 'show', '--district', str(self.path), '--section', 'ambients', '--json'])
        self.assertEqual((code, err), (0, ''))
        self.assertEqual(json.loads(out)['revision'], studio.revision(self.doc()))

        before = self.path.read_bytes()
        changes_file, proposal_file = self.root / 'changes.json', self.root / 'proposal.json'
        changes_file.write_text(json.dumps(dict(studio=dict(ambients={'B/sala': dict(reverb=1.5)}))))
        code, out, err = _run_cli(['change', 'preview', '--district', str(self.path), '--changes', str(changes_file), '--json'])
        self.assertEqual((code, err), (0, ''))
        proposal_file.write_text(out)
        self.assertEqual(self.path.read_bytes(), before)
        for argv in (['change', 'apply', '--district', str(self.path), '--proposal', str(proposal_file), '--json'],
                     ['change', 'undo', '--district', str(self.path), '--json']):
            code, out, err = _run_cli(argv)
            self.assertEqual((code, err), (0, ''))
            self.assertTrue(json.loads(out)['ok'])
        self.assertEqual(self.path.read_bytes(), before)

        bad_file = self.root / 'bad.json'
        for argv, payload in (
            (['change', 'show', '--district', str(self.path), '--section', 'desconhecida', '--json'], None),
            (['change', 'preview', '--district', str(self.path), '--changes', str(bad_file), '--json'], dict(studio=dict(desconhecida={}))),
            (['change', 'preview', '--district', str(self.path), '--changes', str(bad_file), '--json'], dict(studio=dict(ambients={'B/sala': dict(fog=5)}))),
        ):
            with self.subTest(argv=argv, payload=payload):
                if payload is not None:
                    bad_file.write_text(json.dumps(payload))
                code, out, err = _run_cli(argv)
                self.assertEqual((code, out), (1, ''))
                body = json.loads(err)
                self.assertFalse(body['ok'])
                self.assertTrue(all(body['detail'][k] for k in ('entity', 'field', 'cause', 'fix')))


if __name__ == '__main__':
    unittest.main()
