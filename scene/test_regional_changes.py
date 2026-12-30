"""Gesto de mundo incremental: cancelar, borda de região, gravar, reabrir, desfazer, refazer e PCG."""
from contextlib import redirect_stdout
from io import StringIO
import json
from math import hypot
from pathlib import Path
from shutil import copytree
from tempfile import TemporaryDirectory
import unittest

import bar_cli
import editing
import regional_changes
import studio
from structure import Invalid

TEMPLATE = Path(__file__).resolve().parent.parent / 'templates' / 'bairro' / 'cenas'
MODEL = 'mata/capim.glb'


def raising(x, z, radius=4., amount=2., tool='raise'):
    return dict(op='stroke', layer='escultura',
                gesture=dict(tool=tool, path=[[x, z]], radius=radius, strength=1., softness=.5, amount=amount))


def scatter(rect, slope=None):
    nodes = {
        'area': dict(kind='region', x=0, y=0, args=dict(rect=rect)),
        'points': dict(kind='scatter', x=0, y=0, args=dict(spacing=4., attempts=4, density=.7)),
        'models': dict(kind='resources', x=0, y=0, args=dict(models=[dict(resource=MODEL, weight=1, radius=.4)])),
        'choose': dict(kind='choose', x=0, y=0, args={}),
        'emit': dict(kind='instances', x=0, y=0, args=dict(solid=False)),
    }
    links = [['area', 'points', 'area'], ['points', 'choose', 'points'], ['models', 'choose', 'models'],
             ['choose', 'emit', 'points']]
    if slope is not None:
        nodes['slope'] = dict(kind='slope', x=0, y=0, args=dict(min=0., max=slope))
        nodes['ground'] = dict(kind='surface', x=0, y=0, args={})
        nodes['seat'] = dict(kind='project', x=0, y=0, args={})
        links[1:2] = [['points', 'slope', 'points'], ['ground', 'slope', 'surface'], ['slope', 'seat', 'points'],
                      ['ground', 'seat', 'surface'], ['seat', 'choose', 'points']]
    return dict(format=1, seed=0, runtime=False, params={}, nodes=nodes, links=links, output='emit')


class RegionalChangeTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        folder = Path(temp.name) / 'cenas'
        copytree(TEMPLATE, folder)
        self.path = folder / 'district.json'
        # Regiões de 64 m a partir de -192: x = 0 é uma borda.
        with redirect_stdout(StringIO()):
            code = bar_cli.main(['world', 'create', '--size', '384x384', '--spawn', '0,-40', '--grid-region', '32', '--spacing', '2',
                                 '--district', str(self.path), '--json'])
        self.assertEqual(code, 0)
        self.doc = editing.Document(self.path, neighborhood=True)

    def apply(self, doc, operation):
        proposal, _ = doc.world_preview(operation)
        return doc.commit('apply', proposal, 'teste')[1]

    def journal(self):
        return json.loads(self.doc.history.read_text(encoding='utf-8'))

    def test_cancelled_preview_leaves_source_history_and_document_untouched(self):
        source, history = self.path.read_bytes(), self.doc.history.read_bytes()
        world = self.doc.world
        _, draft = self.doc.world_preview(raising(30, 100))
        self.assertNotEqual(draft.world, world)
        self.assertIs(self.doc.world, world)
        self.assertEqual(self.path.read_bytes(), source)
        self.assertEqual(self.doc.history.read_bytes(), history)

    def test_dirty_regions_cross_a_border_only_when_the_brush_does(self):
        proposal, inside = self.doc.world_preview(raising(32, 100))
        self.assertEqual(regional_changes.regions(self.doc, inside), {(3, 4)})
        self.assertEqual({tuple(r) for r in proposal['world_summary']['regions']}, {(3, 4)})
        _, border = self.doc.world_preview(raising(0, 100))
        self.assertEqual(regional_changes.regions(self.doc, border), {(2, 4), (3, 4)})
        self.assertTrue(any(x0 <= 0 <= x1 and z0 <= 100 <= z1
                            for x0, z0, x1, z1 in regional_changes.rects(self.doc, border)))
        _, mask = self.doc.world_preview(dict(op='mask-paint', layer='escultura', value=0.,
                                              gesture=dict(path=[[32, 100]], radius=4., strength=1., softness=0.)))
        self.assertEqual(regional_changes.regions(self.doc, mask), {(3, 4)})
        _, spawn = self.doc.world_preview(dict(op='spawn', xz=[0, -44]))
        self.assertEqual(regional_changes.regions(self.doc, spawn), set())
        _, off = self.doc.world_preview(dict(op='enable', enabled=False))
        self.assertIsNone(regional_changes.regions(self.doc, off))

    def test_save_reopen_undo_and_redo_keep_exact_bytes_and_store_only_changed_samples(self):
        start = self.path.read_bytes()
        first = self.apply(self.doc, raising(0, 100))
        one = self.path.read_bytes()
        self.assertEqual(one.decode(), json.dumps(first.data, ensure_ascii=False, indent=2) + '\n')
        reopened = editing.Document(self.path, neighborhood=True)
        self.assertEqual(reopened.data, first.data)
        self.assertEqual(studio.revision(reopened), studio.revision(first))
        second = self.apply(first, raising(100, 100))
        two = self.path.read_bytes()
        entry = self.journal()['undo'][-1]
        self.assertNotIn('data', entry)
        old, new = (doc.world['layers'][0]['delta'] for doc in (first, second))
        self.assertEqual(set(entry['world_change']['values']), set(new) - set(old))
        _, undone = second.commit('undo', author='teste')
        self.assertEqual(self.path.read_bytes(), one)
        self.assertEqual(regional_changes.regions(second, undone), regional_changes.regions(first, second))
        _, redone = undone.commit('redo', author='teste')
        self.assertEqual(self.path.read_bytes(), two)
        self.assertEqual(redone.world, second.world)
        editing.Document(self.path, neighborhood=True).publish('undo')
        editing.Document(self.path, neighborhood=True).publish('undo')
        self.assertEqual(self.path.read_bytes(), start)

    def test_stale_document_cannot_overwrite_a_newer_save(self):
        stale, _ = self.doc.world_preview(raising(30, 100))
        self.apply(editing.Document(self.path, neighborhood=True), raising(100, 100))
        saved = self.path.read_bytes()
        with self.assertRaises(Invalid):
            self.doc.commit('apply', stale)
        self.assertEqual(self.path.read_bytes(), saved)

    def test_interrupted_save_and_previous_journal_format_keep_the_old_cursor(self):
        first = self.apply(self.doc, raising(30, 100))
        one, stacks = self.path.read_bytes(), first.stacks
        self.apply(first, raising(100, 100))
        # Histórico gravado, fonte ainda antiga: vale a pilha anterior.
        self.path.write_bytes(one)
        self.assertEqual(editing.Document(self.path, neighborhood=True).stacks, stacks)
        first.history.write_text(json.dumps(dict(before='', old={'undo': [], 'redo': []}, new=stacks)),
                                 encoding='utf-8')
        legacy = editing.Document(self.path, neighborhood=True)
        self.assertEqual(legacy.stacks, stacks)
        legacy.publish('undo')
        self.assertEqual(editing.Document(self.path, neighborhood=True).world, self.doc.world)

    def test_terminal_batch_and_authoring_save_store_deltas(self):
        start = self.path.read_bytes()
        with redirect_stdout(StringIO()):
            code = bar_cli.main(['terrain', 'raise', '--at', '30,100', '--radius', '4', '--amount', '2',
                                 '--district', str(self.path), '--json'])
        self.assertEqual(code, 0)
        entry = self.journal()['undo'][-1]
        self.assertNotIn('state', entry)
        self.assertLess(len(json.dumps(entry)), 4000)
        editing.Document(self.path, neighborhood=True).publish('undo')
        self.assertEqual(self.path.read_bytes(), start)
        doc = editing.Document(self.path, neighborhood=True)
        draft = dict(studio.contents(doc.data), players=dict(ana=dict(name='Ana', walk=1.9)))
        doc.publish('apply', doc.preview([], studio=draft, token=studio.revision(doc)))
        saved = self.path.read_bytes()
        self.assertNotIn('data', self.journal()['undo'][-1])
        editing.Document(self.path, neighborhood=True).publish('undo')
        self.assertEqual(self.path.read_bytes(), start)
        editing.Document(self.path, neighborhood=True).publish('redo')
        self.assertEqual(self.path.read_bytes(), saved)

    def test_relief_returns_vegetation_it_had_removed_with_the_same_ids(self):
        doc = self.apply(self.doc, dict(op='graph-set', id='encosta', graph=scatter([40., 40., 80., 80.], slope=20.)))
        planted = doc.world['pcg']['results']
        ids = sorted(planted)
        # Os dois mais perto do centro do gesto, na encosta que ele cria.
        manual, excluded = sorted(ids, key=lambda ident: hypot(planted[ident]['position'][0]-64,
                                                               planted[ident]['position'][2]-60))[:2]
        doc = self.apply(doc, dict(op='bake', ids=[manual]))
        doc = self.apply(doc, dict(op='exclude', id=excluded))
        before = doc.world['pcg']
        steep = self.apply(doc, raising(60, 60, radius=8., amount=8.))
        lost = before['results'].keys() - steep.world['pcg']['results'].keys()
        self.assertTrue(lost)
        # Outro gesto, não o desfazer: o solo volta a admitir os pontos.
        flat = self.apply(steep, raising(60, 60, radius=8., amount=8., tool='lower'))
        now = flat.world['pcg']
        self.assertEqual(now['results'].keys(), before['results'].keys())
        self.assertEqual(now['manual'], before['manual'])
        self.assertNotIn(excluded, now['results'])
        self.assertEqual(regional_changes.pcg_changes(steep, flat) - lost - set(before['results']), set())
        _, undone = flat.commit('undo', author='teste')
        self.assertEqual(undone.world['pcg'], steep.world['pcg'])
        _, redone = undone.commit('redo', author='teste')
        self.assertEqual(redone.world['pcg'], now)

    def test_flattening_plants_what_generation_refused_only_inside_the_declared_area(self):
        graph = dict(op='graph-set', id='encosta', graph=scatter([40., 40., 60., 80.], slope=20.))
        # O que a geração inteira sorteia no chão plano é a referência.
        reference = self.doc.world_preview(graph)[1].world['pcg']['results']
        doc = self.apply(self.doc, raising(60, 60, radius=12., amount=12.))
        doc = self.apply(doc, graph)
        before = doc.world['pcg']['results']
        flat = self.apply(doc, raising(60, 60, radius=12., amount=12., tool='lower'))
        after = flat.world['pcg']['results']
        self.assertTrue(after.keys() - before.keys())
        self.assertEqual(after, reference)
        _, undone = flat.commit('undo', author='teste')
        self.assertEqual(undone.world['pcg']['results'], before)

    def test_stroke_reseats_only_covered_vegetation_and_keeps_manual_objects(self):
        doc = self.apply(self.doc, dict(op='graph-set', id='perto', graph=scatter([40., 40., 80., 80.])))
        doc = self.apply(doc, dict(op='graph-set', id='longe', graph=scatter([120., 40., 160., 80.])))
        results = doc.world['pcg']['results']
        near = [ident for ident, item in results.items() if item['graph'] == 'perto']
        near.sort(key=lambda ident: hypot(results[ident]['position'][0]-60, results[ident]['position'][2]-60))
        manual = near[0]
        x, _, z = results[manual]['position']
        doc = self.apply(doc, dict(op='bake', ids=[manual]))
        before = doc.world['pcg']
        after = self.apply(doc, raising(x, z, radius=10., amount=3.))
        now = after.world['pcg']
        self.assertEqual(now['manual'], before['manual'])
        changed = regional_changes.pcg_changes(doc, after)
        self.assertTrue(changed)
        for ident, item in before['results'].items():
            px, py, pz = item['position']
            if hypot(px-x, pz-z) < 6:
                self.assertGreater(now['results'][ident]['position'][1], py, ident)
            elif hypot(px-x, pz-z) > 14:
                self.assertEqual(now['results'][ident], item, ident)
        self.assertEqual(set(self.journal()['undo'][-1]['world_change']['pcg_delta']['results']), changed)
        self.assertTrue(regional_changes.pcg_regions(doc, after))
        _, undone = after.commit('undo', author='teste')
        self.assertEqual(undone.world['pcg'], before)


if __name__ == '__main__':
    unittest.main()
