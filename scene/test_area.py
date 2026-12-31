"""Ocorrência numa área do bairro, sem casa: manifesto, avisos de posição, verificação e dano."""
from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest import mock

import bake
import editing
import test_legacy_fixture
import neighborhood
import occurrence
import occurrence_check
import project
import studio
import terrain_ops
import test_creature
import test_demolition
import works

SCENE = Path(__file__).resolve().parent
SCENERY = [
    dict(id='A', classification='scenery', position=[0, 0, 6], size=[10, 6, 14]),
    dict(id='B', classification='scenery', position=[16, 0, 4], size=[9, 3, 9]),
]


def trace(position, identifier='marca'):
    return dict(id=identifier, titulo='Marca', nota='Nota', posicao=position, alcance=1.6)


def setUpModule():
    test_legacy_fixture.use()


class AreaTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.scenery = self.root / 'cenario.json'
        self.scenery.write_text(json.dumps(dict(format=1, buildings=SCENERY)), encoding='utf-8')
        # Cópia do bairro e da planta: estes testes criam ocorrências, que gravam a cena.
        self.district = self.root / 'district.json'
        self.district.write_bytes((SCENE.parent / 'tests' / 'district.json').read_bytes())
        self.root.joinpath('plan.json').write_bytes(project.PLAN.read_bytes())
        shutil.copytree(project.PLAN.parent / 'plantas', self.root / 'plantas')
        for entry in json.loads(project.PLAN.read_text(encoding='utf-8'))['studio']['imports'].values():
            (self.root / entry['file']).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(project.PLAN.parent / entry['file'], self.root / entry['file'])
        self.source_occurrences = project.OCCURRENCES
        patch = mock.patch.object(project, 'OCCURRENCES', self.root / 'ocorrencias')
        patch.start()
        self.addCleanup(patch.stop)

    def create(self, identifier='area', **fields):
        options = dict(titulo='Terreno', contratante='C', cliente='C', endereco='E', pedido='P', valor=500,
                       olho=[8, 1.6, -2.5], frente=[0, 0, 1], vestigios=[trace([9, 1, 2])], district=self.scenery)
        return occurrence.create(identifier, **options | fields)

    def assertArea(self, identifier, district):
        resolved = occurrence.resolve(identifier)
        self.assertIsNone(resolved['casa'])
        self.assertIsNone(resolved['plan_path'])
        self.assertEqual(resolved['offset'], (0, 0, 0))
        self.assertFalse(resolved['is_legacy'])
        self.assertEqual(resolved['district_path'], Path(district).resolve())
        report = occurrence_check.check(identifier)
        self.assertTrue(report['ok'], report['erros'])

    def test_scenery_only_district_is_a_valid_place(self):
        doc = editing.Document(self.scenery, neighborhood=True)
        neighborhood.check(doc, {})
        self.assertEqual(neighborhood.houses(doc, None)[0], {})
        created = self.create()
        self.assertEqual(created['local'], dict(bairro=str(self.scenery.resolve()), casa=None, revisao=''))
        self.assertEqual(occurrence.load('area'), created)
        self.assertArea('area', self.scenery)

    def test_area_of_a_district_with_houses_walks_past_all_of_them(self):
        district = self.district
        doc = editing.Document(district, neighborhood=True)
        self.assertEqual(list(neighborhood.houses(doc, None)[0]), [row['id'] for row in doc.data['buildings'] if row['classification'] == 'playable'])
        # Um vestígio diante de cada ponta do bairro, a mais de 60 m um do outro.
        self.create(olho=[14, 1.6, -7.8], district=district,
                    vestigios=[trace([-9, 1, -10], 'oeste'), trace([80, 1, -10], 'leste')])
        self.assertArea('area', district)

    def test_scenery_volumes_stop_the_player_and_hide_the_trace(self):
        self.create(vestigios=[trace([0, 1, 6])])
        report = occurrence_check.check('area')
        self.assertEqual([(e['entity'], e['field']) for e in report['erros']], [('vestigio/marca', 'posicao')])

    def test_walk_follows_the_terrain(self):
        world = dict(grid=dict(origin=[0, 0], size=[64, 64], spacing=2, region=32), material='grounds_earth',
                     base=dict(kind='noise', version=1, height=5, seed=7, frequency=.02, amplitude=6), layers=[])
        limit = (4, 4, 60, 12)
        ground = lambda x, z: terrain_ops.sample(world, x, z).height
        relief = occurrence_check._relief(world, limit)
        for x, z in ((4.05, 4.05), (20.95, 7.35), (41.25, 9.75), (59.95, 11.95)):
            i, j = occurrence_check._cell(x, z)
            self.assertAlmostEqual(relief[i - 40][j - 40], ground(x, z), places=4)
        far = (55.05, ground(55.05, 8.05) + 1, 8.05)
        plan = SimpleNamespace(building=SimpleNamespace(entities={}), boxes=[])
        for given, found in ((world, True), (None, False)):
            walk = occurrence_check.Walkspace(plan, [], limit=limit, world=given)
            walk.explore(occurrence_check._cell(6.05, 8.05), ground(6.05, 8.05), 1.6)
            self.assertEqual(walk.reaches(far, 1.5), found)

    def test_start_inside_a_parked_car_is_an_error(self):
        doc = editing.Document(self.district, neighborhood=True)
        car = next(box for box in neighborhood.volumes(doc) if box['size'][0] > 4 and 1 < box['size'][1] < 1.5)
        x, _, z = car['center']
        self.create(olho=[x, 1.6, z], district=self.district)
        report = occurrence_check.check('area')
        self.assertIn('abertura.olho', [e['field'] for e in report['erros']])

    def test_breaker_needs_a_house(self):
        with self.assertRaisesRegex(ValueError, 'quadro de luz sem casa'):
            self.create(disjuntor=[1, 1, 1])
        self.assertFalse((project.OCCURRENCES / 'area.json').exists())

    def test_eye_and_forward_have_no_default_without_a_house(self):
        for field in ('olho', 'frente'):
            with self.subTest(field), self.assertRaisesRegex(ValueError, rf'abertura\.{field}: .* obrigatória'):
                self.create(**{field: None})

    def test_position_outside_the_ground_only_warns(self):
        far = self.create(vestigios=[trace([9, 1, 2]), trace([500, 1, 2], 'longe')])
        self.assertEqual([(n['level'], n['target']) for n in occurrence.position_notices(far)],
                         [('notice', '/vestigios/1/posicao')])

    def test_breaker_outside_the_building_only_warns(self):
        # A casa com a planta principal toma os padrões da VIG-001.
        project.OCCURRENCES.mkdir()
        (project.OCCURRENCES / 'vig-001.json').write_bytes((self.source_occurrences / 'vig-001.json').read_bytes())
        house = self.create(casa='B', olho=[26.95, 1.48, -4.15], disjuntor=[30.1, 1.48, 60], sem_deposito=True,
                            vestigios=[trace([28.53, 1, -.76])], vigilia=[], district=self.district)
        near = dict(house, disjuntor=[30.1, 1.48, 19])
        for manifest, text in ((house, 'terreno'), (near, 'prédio')):
            notice, = occurrence.position_notices(manifest)
            self.assertEqual(notice['target'], '/disjuntor')
            self.assertIn(text, notice['text'])

    def test_draft_is_checked_without_being_saved(self):
        saved = self.create()
        draft = self.root / 'rascunho.json'
        draft.write_text(json.dumps(dict(saved, vestigios=[trace([0, 1, 6])])), encoding='utf-8')
        output = io.StringIO()
        with redirect_stdout(output):
            code = works.main(['occurrence', 'check', 'area', '--manifesto', str(draft), '--json'])
        self.assertEqual(code, 1)
        self.assertFalse(json.loads(output.getvalue())['ok'])
        self.assertTrue(occurrence_check.check('area')['ok'])

    def test_cast_is_allowed_but_the_check_says_it_needs_its_house(self):
        manifest = occurrence.validate(dict(self.create(), elenco='venn'))
        report = occurrence_check.check('area', manifest)
        self.assertIn('elenco', [e['field'] for e in report['erros']])

    def test_area_table_keeps_the_light_settings_of_every_house(self):
        doc = editing.Document(self.district, neighborhood=True)
        content = studio.contents(doc.data)
        lamp = 'B/light/abajur'
        content['finishes'] = dict(B=dict(lights={lamp: dict(power=.1, position=[1, 2, 3])}))
        entities = studio.validate(doc, content)
        index = dict(layers=[], lamps=[], objects=[], absent=[8, 4], sound=dict(bodies=[], floors=[], panes=[]))
        data, _, key = neighborhood.table(doc, content, entities, index, ready=False)
        self.assertEqual((data['entities'][lamp]['power'], data['entities'][lamp]['position']), (.1, [25, 2, 3]))
        self.assertEqual(data['removed'], [[0, 0, 8, 4]])
        self.assertEqual(neighborhood.table(doc, content, entities, index, previous=key, ready=False)[0], data)

    def test_impact_on_an_area_without_houses_changes_nothing(self):
        est = self.root / 'vazio.estrutura'
        est.write_text(json.dumps(bake.structure_data({}, [], {})), encoding='utf-8')
        probe = test_creature.compile_probe(self.root / 'probe-build', test_demolition.PROBE_SOURCES,
                                            ('-iquote', SCENE.parent / 'src'))
        client = test_demolition.ProbeClient(probe)
        self.addCleanup(client.close)
        self.assertTrue(client.load(est)['ok'])
        event = client.rebuild([type('I', (), dict(x=0, y=1, z=-1, pd=5, centimeters=46, creature=0))()], 0)
        self.assertTrue(event['ok'])
        self.assertFalse(any(event[field] for field in ('hidden', 'removed', 'bodies', 'fragments', 'broken_panes')))


if __name__ == '__main__':
    unittest.main()
