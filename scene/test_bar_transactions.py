import json
import shutil
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

ENGINE = Path(__file__).resolve().parents[1]


class BarTransactions(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        scenes = self.root / 'cenas'
        scenes.mkdir()
        self.scene = scenes / 'district.json'
        self.scene.write_text('{"format":1,"buildings":[]}', encoding='utf-8')
        shutil.copyfile(ENGINE / 'templates' / 'bairro' / 'cenas' / 'plan.json', scenes / 'plan.json')
        (self.root / 'projeto.json').write_text('{"nome":"BAR","planta":"plan.json","bairro":"district.json"}', encoding='utf-8')

    def bar(self, *argv, body=None, code=0):
        process = subprocess.run([sys.executable, ENGINE / 'scene' / 'bar_cli.py', '--project', self.root, *argv, '--json'],
                                 text=True, capture_output=True, input=json.dumps(body) if body is not None else None,
                                 timeout=10)
        self.assertEqual(process.returncode, code, process.stdout or process.stderr)
        return json.loads(process.stdout)

    def create(self):
        return self.bar('world', 'create', '--size', '64x64', '--spacing', '2', '--grid-region', '8')

    def test_world_marker_preview_rejects_another_map_and_concurrent_edits(self):
        from occurrence_editing import template
        (self.root / 'projeto.json').write_text('{"nome":"BAR","planta":"plan.json","mundo":"district.json"}')
        self.create()
        self.bar('region', 'create', '--name', 'norte', '--rect', '-20,10,20,30')
        draft = template([])
        draft.update(titulo='A ponte', local=dict(bairro=self.scene.name, casa=None, area=[-3, 8, 3, 17]),
                     vestigios=[dict(id='pegada', titulo='Pegada', nota='Na lama.', posicao=[0, 0, 10], alcance=1)])
        draft['contrato'].update(contratante='Ivo', cliente='Nora', endereco='Ponte', pedido='Investigue.')
        draft['abertura']['olho'] = [0, 1.7, 9]
        save = ('occurrence', 'save', '--manifest', '-')
        commit = ('occurrence', 'save', '--proposal', '-')
        path = self.root / 'ocorrencias' / f'{draft["id"]}.json'
        before = self.scene.read_bytes()
        self.bar(*save, body=dict(draft, local=dict(planta='plan.json')), code=1)
        preview = self.bar(*save, '--preview', body=draft)
        self.assertFalse(path.exists())
        self.assertEqual(self.scene.read_bytes(), before)
        self.bar('region', 'create', '--name', 'sul', '--rect', '-20,-30,20,-10')
        self.assertEqual(self.bar(*commit, body=preview, code=1)['detail']['code'], 'stale_revision')
        self.assertFalse(path.exists())
        self.bar(*commit, body=self.bar(*save, '--preview', body=draft))
        def markers(region):
            return self.bar('occurrence', 'list', '--region', region)['items']
        self.assertEqual([entry['id'] for entry in markers('norte')], [draft['id']])
        self.assertEqual(markers('sul'), [])
        current = self.bar('occurrence', 'show', '--id', draft['id'])
        update = (*save, '--token', current['token'])
        other = self.bar(*update, '--preview', body=dict(draft, titulo='Outra edição'))
        self.bar(*update, body=dict(draft, titulo='Ponte velha'))
        self.bar(*commit, body=other, code=1)
        self.assertEqual(json.loads(path.read_bytes())['titulo'], 'Ponte velha')

    def test_preview_keeps_resolved_targets_when_selection_changes(self):
        self.create()
        roads = [self.bar('road', 'street', '--mode', 'grade', '--path', json.dumps([[-16, z], [16, z]]))['road']['id']
                 for z in (-12, 12)]
        actor = ('--agent', 'a')
        self.bar('select', 'objects', '--rect', '-8,-15,8,-9', *actor)
        preview = self.bar('protect', 'selected', *actor, '--preview')
        self.assertEqual(preview['ids'], roads[:1])
        self.bar('select', 'objects', '--rect', '-8,9,8,15', *actor)
        before = self.scene.read_bytes()
        self.bar('protect', 'selected', *actor, '--revision', preview['revision'], code=1)
        self.assertEqual(self.scene.read_bytes(), before)
        self.bar('apply', '--proposal', '-', *actor, body=preview)
        spatial = json.loads(self.scene.read_bytes())['studio']['spatial']
        self.assertEqual(spatial['protected'], {roads[0]: True})
        self.assertEqual(self.bar('history')['undo'][0]['author'], 'a')

    def test_batch_reports_water_crossing_without_committing(self):
        self.create()
        road = self.bar('road', 'street', '--mode', 'none', '--path', '[[-22,-12],[22,-12]]')['road']['id']
        before = self.scene.read_bytes()
        preview = self.bar('run', '-', '--preview', body=[
            dict(cmd='water river', id='riacho', path=[[10, -19], [10, -6]], levels=[-.2, -.4])])
        self.assertEqual(self.scene.read_bytes(), before)
        self.assertEqual(sum(f'a via {road} cruza a água' in warning for warning in preview['warnings']), 1)

    def test_budget_and_replayable_proposal_survive_pagination(self):
        steps = [dict(cmd='world create', size='64x64', spacing=2, grid_region=8),
                 dict(cmd='region create', name='oeste', rect='-20,-10,-10,10'),
                 dict(cmd='region create', name='leste', rect='10,-10,20,10')]
        before = self.scene.read_bytes()
        preview = self.bar('run', '-', '--preview', '--limit', '1', '--budget', '{"triangles":100}', body=steps)
        self.assertEqual(self.scene.read_bytes(), before)
        self.assertEqual(len(preview['resultados']), 1)
        self.assertEqual(preview['budget']['total']['exceeded']['triangles']['estimate'], 2048)
        found = self.bar('apply', '--proposal', '-', body=preview)
        self.assertEqual(found['revision'], preview['after'])
        self.assertEqual({row['name'] for row in self.bar('region', 'list')['regions']}, {'oeste', 'leste'})

    def test_snapshot_requires_preview_for_the_same_source_revision_and_name(self):
        self.create()
        self.bar('snapshot', 'create', '--name', 'plano')
        self.bar('snapshot', 'create', '--name', 'mesmo-estado')
        self.bar('terrain', 'raise', '--at', '2,2', '--radius', '1', '--amount', '.5')
        preview = self.bar('snapshot', 'restore', '--name', 'plano', '--preview')
        before = self.scene.read_bytes()
        self.bar('snapshot', 'restore', '--name', 'plano', '--revision', preview['revision'], code=1)
        self.bar('snapshot', 'restore', '--name', 'mesmo-estado', '--proposal', '-', body=preview, code=1)
        self.assertEqual(self.scene.read_bytes(), before)
        self.bar('terrain', 'raise', '--at', '10,10', '--radius', '1', '--amount', '1')
        refused = self.bar('snapshot', 'restore', '--name', 'plano', '--proposal', '-', body=preview, code=1)
        self.assertEqual(refused['detail']['code'], 'stale_revision')
        fresh = self.bar('snapshot', 'restore', '--name', 'plano', '--preview')
        self.bar('snapshot', 'restore', '--name', 'plano', '--proposal', '-', body=fresh)
        point = self.bar('inspect', 'slope', '--at', '2,2')
        self.assertEqual(point['position'][1], 0)

    def test_diff_reports_terrain_border_and_previous_road_region(self):
        self.create()
        road = self.bar('road', 'street', '--mode', 'grade', '--path', '[[-15,-20],[15,-20]]')['road']['id']
        self.bar('snapshot', 'create', '--name', 'antes')
        self.bar('terrain', 'raise', '--at', '0,16', '--radius', '1', '--amount', '2')
        self.bar('road', 'path', '--id', road, '--mode', 'grade', '--path', '[[-15,20],[15,20]]')
        changed = self.bar('diff', '--name', 'antes')['changes']
        brush = next(row for row in changed if row['path'].endswith('/delta/16,24'))
        self.assertEqual(brush['regions']['after']['cells'], [[1, 2], [1, 3], [2, 2], [2, 3]])
        moved = next(row for row in changed if row.get('id') == road and row['path'].startswith('/buildings/'))
        self.assertLess(moved['regions']['before']['window'][1], moved['regions']['after']['window'][1])

    def test_access_sampler_keeps_rounded_point_on_global_cell_border(self):
        import terrain_access

        self.bar('world', 'create', '--size', '384x384', '--spacing', '2', '--height', '3')
        world = json.loads(self.scene.read_bytes())['world']
        x = 13.999999999999986
        sampler = terrain_access._sampler(world, None, [(x, 0), (16, 2)])
        self.assertEqual(sampler(x, 0).height, 3)
        self.assertIsNone(sampler(200, 0))


if __name__ == '__main__':
    unittest.main()
