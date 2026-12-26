"""Ocorrências criadas e ajustadas no editor: coordenadas, avisos, conflitos, verificação e preparo."""
from copy import deepcopy
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import bake
import cast
import district
import editing
import house
import occurrence
import occurrence_editing
from occurrence_editing import Desk
import project
import studio
from structure import Invalid


class DeskTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = root = Path(temp.name).resolve()
        self.path = root / 'district.json'
        self.path.write_bytes(project.DISTRICT.read_bytes())
        self.path.with_name('plan.json').write_bytes(project.PLAN.read_bytes())
        self.cases = root / 'ocorrencias'
        self.cases.mkdir()
        for owner, name, value in ((project, 'SCENES', root), (project, 'OCCURRENCES', self.cases),
                                   (project, 'PLAN', root / 'plan.json'),
                                   (project, 'BUILD', root)):
            patch = mock.patch.object(owner, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        self.desk = Desk(root)

    def ask(self, **action):
        # O canal só transporta JSON.
        return json.loads(json.dumps(self.desk.request(action)))

    def draft(self, identifier='prova', casa='B', **fields):
        manifest = deepcopy(self.ask(op='list')['template'])
        manifest.update(id=identifier, rotulo='PROVA', titulo='Prova')
        manifest['local'] = dict(bairro='district.json', casa=casa, revisao='')
        manifest['contrato'].update(contratante='Ana', cliente='Reis', endereco='Rua A, 1', pedido='Verifique.')
        manifest['abertura']['olho'] = [24, 1.7, 0]
        manifest['vestigios'] = [dict(id='marca', titulo='Marca', nota='Recente.', posicao=[25, 1, 2], alcance=1.6)]
        manifest.update(fields)
        return manifest

    def save(self, manifest, token=None):
        reply = self.ask(op='save', manifest=manifest, token=token)
        self.assertEqual(reply['saved'], manifest['id'], reply['problems'])
        return next(item for item in reply['items'] if item['id'] == manifest['id'])

    def stored(self, identifier='prova'):
        return json.loads((self.cases / f'{identifier}.json').read_text())

    def store(self, manifest):
        (self.cases / f'{manifest["id"]}.json').write_text(json.dumps(manifest))

    def prepare(self, identifier):
        """Deixa a ocorrência como o preparo a deixa, sem gerar geometria."""
        package = occurrence.package_root() / identifier / 'casa.vig'
        package.parent.mkdir(parents=True, exist_ok=True)
        package.write_bytes(bake.MAGIC.ljust(bake.HEADER.size, b'\0'))
        package.with_suffix('.edit.json').write_text('{}')
        package.with_suffix('.studio').write_bytes(b'')
        manifest = occurrence.load(identifier)
        path = occurrence._resolve_scene_path(manifest['local']['bairro'])
        manifest['local']['revisao'] = studio.revision(editing.Document(path, neighborhood=True))
        self.store(manifest)

    def test_points_are_stored_and_listed_in_world_coordinates(self):
        point = [25.123456789, 1, 2]
        item = self.save(self.draft(vestigios=[dict(id='marca', titulo='M', nota='N', posicao=point, alcance=1.6)]))
        self.assertEqual(self.stored()['vestigios'][0]['posicao'], point)
        self.assertEqual(item['manifest'], self.stored())
        self.assertEqual(item['manifest']['local'], dict(bairro='district.json', casa='B', revisao=''))
        self.assertFalse(item['ready'])
        self.assertEqual(list(self.stored()), list(occurrence.TOP_KEYS))

    def refuse(self, target, manifest, token=None):
        before = {file: file.read_bytes() for file in self.cases.iterdir()}
        reply = self.ask(op='save', manifest=manifest, token=token)
        self.assertIsNone(reply['saved'])
        self.assertEqual([(row['level'], row['target']) for row in reply['problems']], [('error', target)])
        self.assertTrue(reply['problems'][0]['text'])
        self.assertEqual({file: file.read_bytes() for file in self.cases.iterdir()}, before)

    def test_refusals_point_at_the_field_and_do_not_touch_the_disk(self):
        incomplete = self.draft()
        incomplete['vestigios'][0]['posicao'] = [1, 2]
        self.refuse('/vestigios/0/posicao', incomplete)
        self.refuse('/vigilia/1', self.draft(vigilia=[[1, 1, 1], [1]]))
        self.refuse('/vestigios', self.draft(vestigios=[]))
        self.refuse('/id', self.draft('../fora'))
        self.refuse('/titulo', self.draft(titulo=''))
        stuck = self.draft()
        stuck['abertura']['olho'] = [27.4, 1.48, -5.2]  # Dentro da picape, diante da casa B.
        self.refuse('/abertura/olho', stuck)
        self.refuse('/disjuntor', self.draft(casa=None, disjuntor=[24, 1.5, 3]))
        self.refuse('/local/casa', self.draft(casa='Z'))
        self.refuse('/local/bairro', self.draft(local=dict(bairro='nenhum.json', casa=None, revisao='')))
        self.path.with_name('outra.json').write_bytes(self.path.with_name('plan.json').read_bytes())
        self.refuse('/local/planta', self.draft(local=dict(planta='outra.json')))
        missing = self.draft()
        del missing['local']
        self.refuse('/local', missing)

    def test_distant_points_only_warn(self):
        manifest = self.draft(disjuntor=[24, 30, 3])
        manifest['vestigios'][0]['posicao'] = [900, 1, 2]
        reply = self.ask(op='save', manifest=manifest, token=None)
        self.assertEqual(reply['saved'], 'prova')
        self.assertEqual({(row['level'], row['target']) for row in reply['problems']},
                         {('notice', '/vestigios/0/posicao'), ('notice', '/disjuntor')})

    def test_start_over_the_pickup_is_free_without_a_house(self):
        manifest = self.draft(casa=None)
        manifest['abertura']['olho'] = [27.4, 1.48, -5.2]
        self.save(manifest)

    def test_refuses_to_overwrite_other_work(self):
        item = self.save(self.draft())
        self.refuse('/id', self.draft())
        self.store(dict(self.stored(), titulo='Escrito por fora'))
        self.refuse('', item['manifest'], item['token'])
        changed = self.stored()
        changed['local']['casa'] = 'A'
        self.store(dict(changed, titulo='Prova'))  # O lugar também faz parte do que se protege.
        self.refuse('', item['manifest'], item['token'])
        self.cases.joinpath('prova.json').unlink()
        self.refuse('', item['manifest'], item['token'])

    def test_prepare_does_not_invalidate_an_open_draft(self):
        item = self.save(self.draft())
        self.prepare('prova')
        revision = self.stored()['local']['revisao']
        self.assertTrue(revision)
        saved = self.save(dict(item['manifest'], titulo='Outro título'), item['token'])
        self.assertEqual(self.stored()['local']['revisao'], revision)
        self.assertTrue(saved['ready'], saved['stale'])

    def test_moving_to_another_place_drops_the_revision(self):
        self.path.with_name('outro.json').write_bytes(self.path.read_bytes())
        for local in (dict(casa='A'), dict(casa=None), dict(bairro='outro.json')):
            with self.subTest(local):
                self.cases.joinpath('prova.json').unlink(missing_ok=True)
                self.save(self.draft())
                self.prepare('prova')
                item, = self.ask(op='list')['items']
                manifest = item['manifest']
                manifest['local'].update(local)  # O rascunho ainda traz a revisão do lugar antigo.
                moved = self.save(manifest, item['token'])
                self.assertEqual(self.stored()['local'], dict(dict(bairro='district.json', casa='B'), **local, revisao=''))
                self.assertFalse(moved['ready'])

    def test_lists_every_occurrence_and_names_broken_files(self):
        self.save(self.draft())
        self.save(self.draft('terreno', casa=None))
        plan = self.draft('casa', local=dict(planta='plan.json'))
        plan['abertura']['olho'] = [0, 1.7, 0]
        self.save(plan)
        lost = self.draft('perdida')
        lost['local']['bairro'] = 'sumiu.json'
        self.store(lost)
        (self.cases / 'quebrada.json').write_text('{}')
        reply = self.ask(op='list')
        self.assertEqual([item['id'] for item in reply['items']], ['casa', 'perdida', 'prova', 'terreno'])
        self.assertIn('sumiu.json', reply['items'][1]['stale'])
        self.assertEqual(reply['ids'], ['casa', 'perdida', 'prova', 'quebrada', 'terreno'])
        self.assertIn('quebrada.json', reply['errors'][0]['message'])
        self.assertEqual(reply['places'], [dict(source='district.json', neighborhood=True, houses=['A', 'B']),
                                           dict(source='plan.json', neighborhood=False, houses=['A'])])
        self.assertEqual([row['id'] for row in reply['casts']], list(occurrence.CAST_RULES))
        self.assertTrue(all(row['label'] for row in reply['casts']))

    def test_ready_follows_the_district_and_the_plans_without_rereading(self):
        for name, casa in (('prova', 'B'), ('terreno', None)):
            self.save(self.draft(name, casa=casa))
            self.prepare(name)
        self.assertEqual([item['stale'] for item in self.ask(op='list')['items']], ['', ''])
        with mock.patch.object(occurrence_editing.editing, 'Document', side_effect=AssertionError('releu')), \
                mock.patch.object(Desk, '_place', side_effect=AssertionError('releu')):
            self.assertTrue(all(item['ready'] for item in self.ask(op='list')['items']))
        plan = house.read_json(self.path.with_name('plan.json'))
        plan['rooms']['Sala']['assets'][0]['yaw'] = 45
        self.path.with_name('plan.json').write_text(json.dumps(plan))
        self.assertEqual({item['stale'] for item in self.ask(op='list')['items']}, {'A cena mudou depois do preparo.'})

    def finish_check(self, manifest):
        self.ask(op='check', manifest=manifest)
        process = self.desk.jobs['check']['process']
        if process:
            process.wait(60)
        return self.ask(op='status')['jobs']['check']

    def test_check_of_a_draft_points_at_the_manifest(self):
        # O verificador é outro processo, na pasta real da cena.
        manifest = self.draft('rascunho', casa=None, local=dict(bairro=str(self.path), casa=None, revisao=''))
        manifest['abertura']['olho'] = [48, 1.6, -3]
        manifest['vestigios'][0]['posicao'] = [48, 1, -2]
        job = self.finish_check(manifest)
        self.assertEqual(job, dict(id='rascunho', running=False, failed=False, message='', problems=[]))
        manifest['vestigios'].append(dict(id='alto', titulo='Alto', nota='N', posicao=[48, 40, -2], alcance=1.6))
        manifest['vigilia'] = [[900, 1, 0]]
        job = self.finish_check(manifest)
        self.assertFalse(job['failed'], job)
        self.assertEqual([(row['level'], row['target']) for row in job['problems']],
                         [('error', '/vestigios/1/posicao'), ('notice', '/vigilia/0'), ('notice', '/vigilia/0')])
        self.assertEqual(self.ask(op='list')['problems'], job['problems'])
        self.assertEqual(list(self.cases.iterdir()), [])

    def test_check_of_an_incomplete_draft_reports_the_field(self):
        job = self.finish_check(self.draft(''))
        self.assertEqual((job['running'], job['failed'], [row['target'] for row in job['problems']]), (False, False, ['/id']))

    def test_broken_check_is_a_failure(self):
        tools = self.root / 'tools'
        tools.mkdir()
        tools.joinpath('works.py').write_text('raise SystemExit("sem numpy")\n')
        with mock.patch.object(occurrence_editing, 'SCENE', tools):
            job = self.finish_check(self.draft())
        self.assertEqual((job['failed'], job['message']), (True, 'sem numpy'))
        self.assertNotIn('problems', job)

    def test_chosen_player_must_exist_in_the_place(self):
        data = json.loads(self.path.read_text(encoding='utf-8'))
        data.setdefault('studio', {})['players'] = {'ana': {'name': 'Ana'}}
        self.path.write_text(json.dumps(data), encoding='utf-8')
        doc = editing.Document(self.path, neighborhood=True)
        occurrence._check_player_place(self.draft(jogador='ana'), doc, 'occurrence/prova')
        occurrence._check_player_place(self.draft(jogador=cast.usual()['id']), doc, 'occurrence/prova')
        with self.assertRaises(Invalid) as blocked:
            occurrence._check_player_place(self.draft(jogador='bruno'), doc, 'occurrence/prova')
        self.assertEqual(blocked.exception.detail['field'], 'jogador')
        self.assertIn('bruno', blocked.exception.detail['cause'])

    def test_refuses_to_play_before_preparing(self):
        self.save(self.draft())
        with self.assertRaisesRegex(ValueError, 'Preparar'):
            self.ask(op='play', id='prova')
        self.assertEqual(self.desk.jobs, {})


if __name__ == '__main__':
    unittest.main()
