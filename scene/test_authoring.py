from contextlib import redirect_stderr, redirect_stdout
import io
import json
from math import sqrt
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import authoring
import dev
import district
import house
import project
from structure import Invalid
import studio
import tutorials


NEIGHBORHOOD = project.DISTRICT


class ChangeCliTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.plan = self.root / 'plan.json'
        template = Path(dev.ENGINE) / 'templates' / 'casa' / 'cenas' / 'plan.json'
        self.plan.write_bytes(template.read_bytes())

    def cli(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        with patch.object(sys, 'argv', ['dev.py', 'change', *argv, '--json']), redirect_stdout(out), redirect_stderr(err):
            code = dev.main()
        self.assertEqual((out if code else err).getvalue(), '')
        return code, json.loads((err if code else out).getvalue())

    def test_operation_catalog_example_round_trips_through_compact_preview_and_apply(self):
        code, entry = self.cli('catalog', '--section', 'content', '--op', 'create_light')
        self.assertEqual(code, 0)
        self.assertEqual(set(entry['fields']), {'house', 'position'})
        self.assertEqual(entry['fields']['position'], dict(type='array', required=False, axes='XYZ', unit='m'))
        changes, proposal = self.root / 'light.json', self.root / 'proposal.json'
        changes.write_text(json.dumps(entry['example']), encoding='utf-8')
        before = self.plan.read_bytes()
        source = ['--plan', str(self.plan)]
        cli = ['preview', *source, '--changes', str(changes), '--output', str(proposal), '--summary']
        code, summary = self.cli(*cli)
        self.assertEqual(code, 0, summary)
        self.assertEqual(set(summary), {'ok', 'proposal', 'revision', 'affected', 'created', 'warnings'})
        self.assertEqual(summary['proposal'], str(proposal))
        self.assertEqual(self.plan.read_bytes(), before)
        owner, = summary['created']
        self.assertIn(owner, summary['affected'])
        original = proposal.read_bytes()
        code, refusal = self.cli(*cli)
        self.assertEqual((code, refusal['detail']['code']), (1, 'output_exists'))
        self.assertEqual(proposal.read_bytes(), original)
        code, receipt = self.cli('apply', *source, '--proposal', str(proposal))
        self.assertEqual(code, 0, receipt)
        self.assertIn(owner, studio.contents(house.read_json(self.plan))['lights'])
        code, receipt = self.cli('undo', *source)
        self.assertEqual(code, 0, receipt)
        self.assertEqual(self.plan.read_bytes(), before)

    def test_district_preview_summary_identifies_new_lot(self):
        path, changes, proposal = (self.root / name for name in ('district.json', 'lot.json', 'proposal.json'))
        path.write_text(json.dumps(dict(format=1, buildings=[
            dict(id='A', classification='playable', position=[0, 0, 0], plan='plan.json')
        ])), encoding='utf-8')
        code, entry = self.cli('catalog', '--section', 'district', '--op', 'create')
        self.assertEqual(code, 0, entry)
        changes.write_text(json.dumps(entry['example']), encoding='utf-8')
        code, summary = self.cli('preview', '--district', str(path), '--changes', str(changes),
                                 '--output', str(proposal), '--summary')
        self.assertEqual(code, 0, summary)
        lot, = summary['created']
        self.assertIn(lot, summary['affected'])
        self.assertNotIn(lot, {row['id'] for row in house.read_json(path)['buildings']})

    def test_catalog_scope_and_action_errors_have_stable_codes(self):
        for argv, error in (
            (['--section', 'district', '--op', 'create_light'], 'unknown_operation'),
            (['--op', 'create_light'], 'invalid_arguments'),
        ):
            code, result = self.cli('catalog', *argv)
            self.assertEqual((code, result['detail']['code']), (1, error))
        changes = self.root / 'missing-field.json'
        changes.write_text('{"content":[{"op":"create_light"}]}', encoding='utf-8')
        cli = ['preview', '--plan', str(self.plan), '--changes', str(changes)]
        code, result = self.cli(*cli, '--summary')
        self.assertEqual((code, result['detail']['field']), (1, 'output'))
        code, result = self.cli(*cli)
        detail = result['detail']
        self.assertEqual((code, detail['code'], detail['path']), (1, 'missing_field', 'content[0].house'))
        self.assertEqual(detail['target'], dict(entity='create_light', field='house'))
        code, result = self.cli(*cli, '--revision', 'antiga')
        self.assertEqual((code, result['detail']['code']), (1, 'stale_revision'))


class AuthoringTests(unittest.TestCase):
    def test_compact_query_filters_and_pages_in_id_order(self):
        opts = dict(district=NEIGHBORHOOD, house='A', room='Cozinha', kind='wall', fields='id,name', limit=1)
        first = authoring.execute('query', **opts)
        self.assertGreater(first['total'], 1)
        second = authoring.execute('query', **opts, skip=first['next_offset'])
        a, b = first['entities'][0], second['entities'][0]
        self.assertEqual(set(a), {'id', 'name'})
        self.assertLess(a['id'], b['id'])
        self.assertNotIn('dependencies', second)
        match = authoring.execute('query', **opts, name='SÓUTH')
        self.assertEqual(match['entities'], [dict(id='A/wall/cozinha/south', name='south')])
        self.assertIsNone(match['next_offset'])
        empty = authoring.execute('query', **opts, skip=first['total'])
        self.assertEqual((empty['entities'], empty['next_offset']), ([], None))

    def test_query_cli_returns_field_error_and_accepts_offset(self):
        def run(*args):
            out, err = io.StringIO(), io.StringIO()
            argv = ['scene', 'query', '--plan', str(project.PLAN), '--json', *args]
            with patch.object(sys, 'argv', argv), redirect_stdout(out), redirect_stderr(err):
                code = authoring.main()
            return code, json.loads((out if code == 0 else err).getvalue())

        code, page = run('--kind', 'wall', '--fields', 'id', '--offset', '1', '--limit', '1')
        self.assertEqual((code, page['offset'], page['next_offset']), (0, 1, 2))
        for options, field in ((('--fields', 'id,id'), 'fields'), (('--limit', '0'), 'limit'),
                               (('--offset', '-1'), 'offset')):
            code, result = run(*options)
            self.assertEqual((code, result['error']['code'], result['error']['field']), (1, 'invalid_value', field))

    def test_help_search_returns_bounded_index_and_id_opens_full_entry(self):
        out = io.StringIO()
        with redirect_stdout(out):
            code = tutorials.main(['--search', 'luz', '--ids-only', '--limit', '1', '--json'])
        self.assertEqual(code, 0)
        row, = json.loads(out.getvalue())
        self.assertEqual(set(row), {'id', 'title'})
        out = io.StringIO()
        with redirect_stdout(out):
            code = tutorials.main([row['id'], '--json'])
        self.assertEqual(code, 0)
        self.assertTrue(json.loads(out.getvalue())['steps'])
        with redirect_stderr(io.StringIO()):
            self.assertEqual(tutorials.main(['--search', 'luz', '--limit', '0']), 2)

    def test_same_plan_does_not_share_damage_or_supports(self):
        buildings = district.load(NEIGHBORHOOD)
        a = buildings['A'].entities['A/wall/cozinha/south'].components
        b = buildings['B'].entities['B/wall/cozinha/south'].components
        a['damage']['hits'].append({'pd': 2})
        self.assertEqual(b['damage']['hits'], [])
        b['damage']['hits'].append({'pd': 4})
        self.assertEqual(a['damage']['hits'], [{'pd': 2}])
        b['supports'] = a['supports']
        with self.assertRaises(Invalid) as error:
            buildings['B'].validate()
        self.assertEqual(error.exception.detail['entity'], 'B/wall/cozinha/south')
        self.assertEqual(error.exception.detail['field'], 'supports')

    def test_scenery_needs_a_plan_to_become_playable(self):
        data = house.read_json(Path(__file__).resolve().parents[1] / 'tests' / 'district.json')
        shell = next(b for b in data['buildings'] if b['id'] == 'C')
        with TemporaryDirectory() as temp:
            path = Path(temp) / 'neighborhood.json'
            data['buildings'] = [shell]
            path.write_text(json.dumps(data))
            row = authoring.execute('validate', district=path)['buildings'][0]
            self.assertEqual((row['damage'], row['supports']), (0, 0))
            shell['classification'] = 'playable'
            path.write_text(json.dumps(data))
            with self.assertRaises(Invalid) as error:
                authoring.execute('validate', district=path)
            self.assertEqual(error.exception.detail['field'], 'plan')
            del shell['size']
            shell['plan'] = 'house.json'
            (path.parent / shell['plan']).write_bytes(project.PLAN.read_bytes())
            path.write_text(json.dumps(data))
            wall = authoring.execute('query', district=path, entity='C/wall/cozinha/south')['entities'][0]
            self.assertIn('C/room/cozinha/floor', wall['components']['supports'])
            self.assertEqual(wall['components']['damage']['hits'], [])

    def test_reordering_renaming_and_replacing_a_model_preserve_identity(self):
        data = house.read_json(project.PLAN)
        rooms = data['rooms']
        living = rooms.pop('Sala')
        rooms['Estar'] = living
        living['assets'].reverse()
        sofa = next(item for item in living['assets'] if item['id'] == 'sofa')
        sofa['file'] = 'Furniture/LivingRoom/armchair.glb'
        changed = house.build(data).building.entities
        self.assertEqual(changed.keys(), house.build(house.read_json(project.PLAN)).building.entities.keys())
        self.assertEqual(changed['A/room/sala/asset/sofa'].components['resource'], sofa['file'])
        shared = changed['A/wall/sala/east/entrada']
        self.assertCountEqual(shared.rooms, ('A/room/entrada', 'A/room/sala'))
        self.assertNotIn(shared.id, changed['A/room/sala/ceiling'].components['supports'])

    def test_detached_cycle_is_not_a_foundation(self):
        building = house.load(project.PLAN).building
        floor = building.entities['A/room/cozinha/floor']
        floor.components['supports'] = ['A/room/cozinha/ceiling']
        with self.assertRaises(Invalid) as error:
            building.validate()
        self.assertEqual(error.exception.detail['field'], 'supports')
        self.assertEqual(error.exception.detail['entity'], floor.id)

    def test_fixture_crossing_shared_door_is_rejected(self):
        data = house.read_json(project.PLAN)
        data['rooms']['Entrada e jantar']['boxes'].append(
            dict(center=[2.49, 1, 3.25], size=[.1, 2, .9], solid=True, material='sage'))
        with self.assertRaises(Invalid) as error:
            house.build(data)
        self.assertEqual(error.exception.detail['entity'], 'A/wall/sala/east/entrada/door')
        self.assertIn('A/room/entrada/fixtures', error.exception.detail['cause'])

    def test_rotated_model_near_door_only_blocks_in_one_orientation(self):
        building = house.load(project.PLAN).building
        door = 'A/wall/entrada/north/door'
        opening = building.entities[door].components['opening']
        x, _, z = opening['center']
        # As duas orientações têm a mesma caixa alinhada aos eixos da casa.
        shape = (x + opening['size'][0]/2 + .2, z - .25, .45, .04, sqrt(.5))
        building.check_footprint('bench', (*shape, sqrt(.5), 0, 1))
        with self.assertRaises(Invalid) as error:
            building.check_footprint('bench', (*shape, -sqrt(.5), 0, 1))
        self.assertEqual(error.exception.detail['entity'], door)
