"""Regressões do PCG pelo caminho do BAR: protegido, semente de subgrafo, ocupação nova e cerca."""
from contextlib import redirect_stdout
from io import StringIO
import json
from math import cos, hypot, radians, sin
from pathlib import Path
from shutil import copy, copytree
from tempfile import TemporaryDirectory
import unittest

import bar_cli
import project

TEMPLATE = Path(__file__).resolve().parent.parent / 'templates' / 'bairro' / 'cenas'
MODEL = 'mata/capim.glb'


def graph(rect, seed=0, resource=MODEL):
    """Espalhamento mínimo em `rect`."""
    nodes = {
        'area': dict(kind='region', x=0, y=0, args=dict(rect=rect)),
        'points': dict(kind='scatter', x=0, y=0, args=dict(spacing=4., attempts=4, density=.7)),
        'models': dict(kind='resources', x=0, y=0, args=dict(models=[dict(resource=resource, weight=1, radius=.4)])),
        'choose': dict(kind='choose', x=0, y=0, args={}),
        'emit': dict(kind='instances', x=0, y=0, args=dict(solid=False)),
    }
    links = [['area', 'points', 'area'], ['points', 'choose', 'points'], ['models', 'choose', 'models'],
             ['choose', 'emit', 'points']]
    return dict(format=1, seed=seed, runtime=False, params={}, nodes=nodes, links=links, output='emit')


def caller(target):
    return dict(format=1, seed=3, runtime=False, params={},
                nodes={'call': dict(kind='subgraph', x=0, y=0, args=dict(graph=target, params={}))},
                links=[], output='call')


class PcgRegressionTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        folder = Path(temp.name) / 'cenas'
        copytree(TEMPLATE, folder)
        self.path = folder / 'district.json'
        self.bar('world', 'create', '--size', '384x384', '--spawn', '0,-40')

    def call(self, *args):
        out = StringIO()
        with redirect_stdout(out):
            code = bar_cli.main([*args, '--district', str(self.path), '--json', '--verbose'])
        return code, json.loads(out.getvalue())

    def bar(self, *args):
        code, result = self.call(*args)
        self.assertEqual(code, 0, result)
        return result

    def refused(self, *args):
        before = self.path.read_bytes()
        code, result = self.call(*args)
        self.assertEqual(code, 1, result)
        self.assertEqual(self.path.read_bytes(), before)
        return result['error']

    def pcg(self):
        return json.loads(self.path.read_text(encoding='utf-8'))['world']['pcg']

    def of(self, name):
        return {ident: item for ident, item in self.pcg()['results'].items() if item['graph'] == name}

    def put(self, name, value):
        self.bar('pcg', 'graph', '--id', name, '--graph', json.dumps(value))

    def test_brush_density_thins_the_same_circle_and_stroke(self):
        args = ('scatter', 'forest', '--id', 'pincel', '--models', MODEL, '--spacing', '2',
                '--brush-radius', '12', '--path', '[[40,40]]')
        self.bar(*args, '--density', '1')
        full = self.of('pincel')
        self.assertTrue(full)
        for item in full.values():
            x, _, z = item['position']
            self.assertLessEqual(hypot(x-40, z-40), 12)
        self.bar(*args, '--density', '0.4')
        thin = self.of('pincel')
        self.assertTrue(thin)
        self.assertLess(thin.keys(), full.keys())
        for key, item in thin.items():
            self.assertEqual(item['position'], full[key]['position'])
        self.bar(*args, '--density', '0')
        self.assertFalse(self.of('pincel'))
        self.refused(*args, '--density', '1.1')
        self.bar(*args[:-1], '[[40,40],[80,40]]', '--density', '1')
        stroke = self.of('pincel')
        self.assertTrue(any(item['position'][0] > 70 for item in stroke.values()))
        for item in stroke.values():
            x, _, z = item['position']
            self.assertLessEqual(hypot(x-min(80, max(40, x)), z-40), 12)

    def test_brush_keeps_existing_trees_when_crowns_compete(self):
        args = ('scatter', 'forest', '--id', 'pincel', '--models', 'mata/araucaria.glb',
                '--spacing', '3', '--brush-radius', '15', '--path', '[[35,-48],[68,-48]]')
        self.bar(*args, '--density', '0.25')
        sparse = self.of('pincel')
        self.assertTrue(sparse)
        self.bar(*args, '--density', '1')
        dense = self.of('pincel')
        self.assertLess(sparse.keys(), dense.keys())
        for ident, tree in sparse.items():
            self.assertEqual(tree, dense[ident])

    def test_protected_survives_new_candidates_without_blocking_the_graph(self):
        self.bar('scatter', 'objects', '--id', 'g', '--rect', '40,40,80,80', '--models', MODEL, '--density', '1')
        first = self.of('g')
        ident = next(iter(first))
        self.bar('protect', 'selected', '--ids', ident)
        self.bar('pcg', 'seed', '--id', 'g', '--seed', '7')
        second = self.of('g')
        self.assertEqual(second[ident], first[ident])
        self.assertNotEqual(second, first)
        x, _, z = first[ident]['position']
        near = first[ident]['radius']
        for other, item in second.items():
            if other != ident:
                self.assertFalse(abs(item['position'][0]-x) < near and abs(item['position'][2]-z) < near, other)
        # A área deixa de sortear o lugar do protegido: ele continua lá.
        self.bar('scatter', 'objects', '--id', 'g', '--rect', '100,100,120,120', '--models', MODEL)
        self.assertEqual(self.of('g')[ident], first[ident])
        self.assertGreater(len(self.of('g')), 1)
        self.assertIn('protegido', self.refused('pcg', 'remove', '--id', 'g'))

    def test_child_seed_changes_only_callers(self):
        self.put('folha', graph([40., 40., 80., 80.]))
        self.put('chamador', caller('folha'))
        self.put('solto', graph([120., 40., 160., 80.]))
        first, loose = self.of('chamador'), self.of('solto')
        self.assertTrue(first and loose)
        self.bar('pcg', 'seed', '--id', 'folha', '--seed', '42')
        self.assertNotEqual(self.of('chamador'), first)
        self.assertEqual(self.of('solto'), loose)
        self.bar('pcg', 'seed', '--id', 'folha', '--seed', '0')
        self.assertEqual(self.of('chamador'), first)

    def test_road_and_lot_clear_only_the_covered_vegetation(self):
        self.put('g', graph([40., 40., 80., 80.]))
        self.put('solto', graph([120., 40., 160., 80.]))
        first, loose = self.of('g'), self.of('solto')
        result = self.bar('road', 'street', '--path', '[[40,60],[80,60]]', '--mode', 'none')
        left = self.of('g')
        gone = first.keys() - left.keys()
        self.assertEqual(result['resultados'][-1]['world_summary']['pcg_impact']['counts']['removed'], len(gone))
        self.assertTrue(gone, result)
        self.assertTrue(all(abs(first[i]['position'][2]-60) < 8 for i in gone))
        self.assertTrue(all(abs(item['position'][2]-60) > 3 for item in left.values()))
        self.assertEqual(self.of('solto'), loose)
        self.bar('undo')
        self.assertEqual(self.of('g'), first)
        self.bar('redo')
        self.assertEqual(self.of('g'), left)
        self.bar('undo')
        self.bar('district', 'lot', '--at', '140,60')
        self.assertLess(len(self.of('solto')), len(loose))
        self.assertEqual(self.of('g'), first)

    def test_freeing_ground_replants_even_an_empty_graph_and_survives_undo(self):
        self.put('g', graph([56., 56., 64., 64.]))
        first = self.of('g')
        self.assertTrue(first)
        self.bar('water', 'lake', '--id', 'lago', '--at', '60,60', '--radius', '12')
        self.assertEqual(self.of('g'), {})
        self.bar('water', 'remove', '--id', 'lago')
        self.assertEqual(self.of('g'), first)
        self.bar('undo')
        self.assertEqual(self.of('g'), {})
        self.bar('redo')
        self.assertEqual(self.of('g'), first)

    def test_road_removal_restores_only_the_freed_strip(self):
        self.put('g', graph([40., 40., 80., 80.]))
        first = self.of('g')
        self.bar('road', 'street', '--path', '[[40,60],[80,60]]', '--mode', 'none')
        self.assertLess(len(self.of('g')), len(first))
        roads = json.loads(self.path.read_bytes())['buildings']
        road = next(row['id'] for row in roads if row['classification'] == 'street' and row['id'] != 'R1')
        self.bar('district', 'remove', '--id', road)
        self.assertEqual(self.of('g'), first)

    def test_new_road_refuses_to_cover_protected_vegetation(self):
        self.put('g', graph([40., 40., 80., 80.]))
        ident = min(self.of('g'), key=lambda i: abs(self.of('g')[i]['position'][2]-60))
        self.bar('protect', 'selected', '--ids', ident)
        self.assertIn(ident, self.refused('road', 'street', '--path', '[[40,60],[80,60]]', '--mode', 'none'))

    def test_terrain_edit_reseats_generated_objects(self):
        self.put('g', graph([40., 40., 80., 80.]))
        first = self.of('g')
        self.bar('terrain', 'raise', '--at', '60,60', '--radius', '10', '--amount', '3')
        second = self.of('g')
        self.assertEqual(second.keys(), first.keys())
        for ident, item in second.items():
            x, y, z = item['position']
            away = hypot(x-60, z-60)
            if away < 2:
                self.assertGreater(y, first[ident]['position'][1]+2)
            elif away > 14:
                self.assertEqual(item, first[ident])
        self.bar('undo')
        self.assertEqual(self.of('g'), first)
        self.bar('redo')
        self.assertEqual(self.of('g'), second)

    def test_fence_pieces_meet_and_face_their_spans(self):
        result = self.bar('scatter', 'fence', '--id', 'cerca', '--path', '[[40,40],[50,40],[50,47]]', '--model', MODEL,
                          '--length', '2', '--width', '0.2')
        # Cinco peças no primeiro lado, três no segundo; o metro que sobra é vão, no fim do lado.
        self.assertEqual((result['pieces'], result['gap_count']), (8, 1))
        self.assertAlmostEqual(result['gaps'][0]['length'], 1.)
        items = list(self.of('cerca').values())
        self.assertEqual(len(items), 8)
        ends = []
        for item in items:
            x, _, z = item['position']
            dx, dz = cos(radians(item['yaw'])), -sin(radians(item['yaw']))
            ends.append({(round(x-dx, 3), round(z-dz, 3)), (round(x+dx, 3), round(z+dz, 3))})
        corners = [(40+2*k, 40) for k in range(6)] + [(50, 40+2*k) for k in range(4)]
        self.assertEqual(set().union(*ends), set(corners))
        curve = self.bar('scatter', 'fence', '--id', 'curva', '--path', '[[60,60],[75,68],[90,60]]', '--spline', 'true',
                         '--model', MODEL, '--length', '1.5', '--width', '0.2', '--preview')
        self.assertLessEqual(curve['gap_count'], 1)
        crossing = self.bar('scatter', 'fence', '--id', 'cruzada', '--path', '[[100,80],[110,80],[110,90],[105,90],[105,75]]',
                            '--model', MODEL, '--length', '2', '--width', '0.2')
        self.assertLess(len(self.of('cruzada')), crossing['pieces'])
        # Outro espalhamento não invade a faixa das peças já montadas.
        self.put('mato', graph([38., 36., 52., 49.]))
        for item in self.of('mato').values():
            x, _, z = item['position']
            self.assertFalse(40 <= x <= 50 and abs(z-40) < .4, item)

    def test_inspect_and_validate_see_the_whole_fence_piece(self):
        self.bar('scatter', 'fence', '--id', 'cerca', '--path', '[[40,40],[50,40],[50,46]]', '--model', MODEL,
                 '--length', '2', '--width', '0.2')
        # Perto da ponta de uma peça, longe do centro dela.
        end = self.bar('inspect', 'collision', '--rect', '40.05,39.95,40.15,40.05')
        self.assertEqual([item['id'] for item in end['items'] if item['kind'] == 'pcg'],
                         [i for i, item in self.of('cerca').items() if item['position'][0] == 41])
        for ident in self.of('cerca'):
            self.assertFalse(self.bar('inspect', 'collision', '--id', ident)['items'], ident)
        report = self.bar('validate', 'world', '--rect', '36,36,54,50')
        self.assertFalse([issue for issue in report['issues'] if issue['category'] == 'overlap'])
        # Um objeto sobre a ponta continua sendo sobreposição.
        item = dict(self.of('cerca'))
        self.put('toco', dict(graph([39.9, 39.9, 40.4, 40.1]), nodes={
            **graph([39.9, 39.9, 40.4, 40.1])['nodes'],
            'points': dict(kind='grid', x=0, y=0, args=dict(spacing=.1))}))
        self.assertEqual(self.of('cerca'), item)
        self.assertFalse(self.of('toco'), 'a faixa barra o espalhamento na ponta da peça')

    def test_fence_keeps_authorized_clearance(self):
        self.bar('road', 'street', '--path', '[[40,60],[60,60]]', '--mode', 'none')
        args = ('scatter', 'fence', '--path', '[[40,54],[60,54]]', '--model', MODEL, '--length', '2', '--width', '0.2')
        self.bar(*args, '--id', 'livre')
        self.assertEqual(len(self.of('livre')), 10)
        self.bar('undo')
        self.bar('constraint', 'set', '--name', 'recuo', '--rect', '36,44,64,58', '--clearance', '6')
        self.bar(*args, '--id', 'presa')
        self.assertFalse(self.of('presa'))
        self.bar(*args[:3], '[[40,48],[60,48]]', *args[4:], '--id', 'longe')
        self.assertEqual(len(self.of('longe')), 10)

    def test_terrain_edit_drops_only_generated_objects_that_stop_passing_the_slope(self):
        steep = graph([40., 40., 80., 80.])
        steep['nodes']['surface'] = dict(kind='surface', x=0, y=0, args={})
        steep['nodes']['slope'] = dict(kind='slope', x=0, y=0, args={'min': 0., 'max': 10.})
        steep['links'] = [['area', 'points', 'area'], ['points', 'slope', 'points'], ['surface', 'slope', 'surface'],
                          ['slope', 'choose', 'points'], ['models', 'choose', 'models'], ['choose', 'emit', 'points']]
        self.put('g', steep)
        first = self.of('g')
        ident = min(first, key=lambda i: abs(hypot(first[i]['position'][0]-60, first[i]['position'][2]-60)-7))
        self.bar('protect', 'selected', '--ids', ident)
        result = self.bar('terrain', 'raise', '--at', '60,60', '--radius', '12', '--amount', '8')
        second = self.of('g')
        impact = result['resultados'][-1]['world_summary']['pcg_impact']
        self.assertGreater(impact['counts']['unfit'], 0)
        self.assertEqual(len(second), len(first)-impact['counts']['unfit'])
        self.assertEqual(second[ident], first[ident])
        for other, item in second.items():
            if hypot(item['position'][0]-60, item['position'][2]-60) > 16:
                self.assertEqual(item, first[other])
        # O que sobrou é o que o próprio grafo aceitaria no relevo novo.
        self.bar('pcg', 'regenerate', '--id', 'g')
        self.assertLessEqual(second.keys(), self.of('g').keys())

    def test_trunk_reaches_solid_objects_through_subgraphs_and_fits_the_reserved_radius(self):
        value = graph([40., 40., 80., 80.])
        value['nodes']['models']['args']['models'][0]['trunk'] = .3
        self.put('folha', value)
        self.assertTrue(self.of('folha'))
        self.assertTrue(all('trunk' not in item for item in self.of('folha').values()))  # Sem colisão, não há tronco.
        value['nodes']['emit']['args']['solid'] = True
        # Grafo chamado deixa de gerar itens próprios: cada um é conferido enquanto é raiz.
        for name, content in (('folha', value), ('chamador', caller('folha'))):
            self.put(name, content)
            items = self.of(name)
            self.assertTrue(items)
            self.assertEqual({item['trunk'] for item in items.values()}, {.3})
        ident = next(iter(items))
        self.bar('protect', 'selected', '--ids', ident)
        self.bar('pcg', 'seed', '--id', 'chamador', '--seed', '5')
        self.assertEqual(self.of('chamador')[ident]['trunk'], .3)
        for wrong in (0, -.1, .5):
            value['nodes']['models']['args']['models'][0]['trunk'] = wrong
            self.assertIn('tronco', self.refused('pcg', 'graph', '--id', 'outro', '--graph', json.dumps(value)))

    def test_placed_solid_model_occupies_ground(self):
        data = json.loads(self.path.read_text(encoding='utf-8'))
        self.path.with_name('imports').mkdir()
        copy(project.MODELS / MODEL, self.path.with_name('imports') / 'caixa.glb')
        data['studio'] = dict(imports={'caixa': dict(file='imports/caixa.glb', source='teste', category='teste',
                                                     digest='teste')},
                              instances={}, prefabs={}, graphs={}, bindings={})
        self.path.write_text(json.dumps(data), encoding='utf-8')
        self.put('g', graph([50., 50., 70., 70.]))
        first = self.of('g')
        under = [i for i, item in first.items() if hypot(item['position'][0]-60, item['position'][2]-60) < 3]
        x, z = (first[under[0]]['position'][0], first[under[0]]['position'][2]) if under else (60, 60)
        self.bar('run', self.recipe([dict(content=[dict(op='place', house='A', name='caixa', position=[x, 0, z])])]))
        if under:
            self.assertNotIn(under[0], self.of('g'))
        self.bar('pcg', 'seed', '--id', 'g', '--seed', '9')
        for item in self.of('g').values():
            self.assertGreater(hypot(item['position'][0]-x, item['position'][2]-z), item['radius'])
        free = self.bar('find', 'free', '--size', '1x1', '--rect', f'{x-.5},{z-.5},{x+.5},{z+.5}')
        self.assertEqual(free['free'], [])

    def recipe(self, steps):
        file = self.path.with_name('receita.json')
        file.write_text(json.dumps(steps), encoding='utf-8')
        return str(file)


if __name__ == '__main__':
    unittest.main()
