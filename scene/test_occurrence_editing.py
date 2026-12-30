"""Ocorrências criadas e ajustadas no editor: coordenadas, avisos, conflitos, verificação e preparo."""
from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
import os
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import bake
import cast
import casts
import district
import editing
import house
import test_legacy_fixture
import library_blueprints
import neighborhood
import occurrence
import occurrence_check
import occurrence_editing
import occurrence_rules
from occurrence_editing import Desk
import project
import studio
from structure import Invalid
import vehicle
import works


# Regras que toda ocorrência nova cita: os prontos do conjunto de `occurrence_rules.SET`, pelo título,
# com o nome que o estúdio dá à regra ao criá-la.
OCORRENCIA = tuple(studio._rule_id('A', {}, library_blueprints.load(ident)['titulo']).split('/regra/')[1]
                   for ident in next(entry for entry in library_blueprints.sets() if entry['id'] == occurrence_rules.SET)['prontos'])


def write_rules(path, rules):
    """Põe regras desligadas na cena; `rules` diz, por ID, se a regra tem blueprint."""
    data = json.loads(path.read_text(encoding='utf-8'))
    content = data.setdefault('studio', {section: {} for section in studio.SECTIONS})
    content['rules'] = {rule: dict(name='Regra', auto=False) for rule in rules}
    # Um binding sem a regra dele é cena inválida: sai junto com ela, como o editor faz.
    content['bindings'] = {owner: binding for owner, binding in content['bindings'].items()
                           if '/regra/' not in owner or owner in rules}
    content['graphs']['g'] = dict(formato=2, parameters={}, variables={}, edges=[],
                                  nodes=[dict(id='inicio', type='evento.inicio', values={})])
    content['bindings'].update({rule: dict(graph='g', refs={}) for rule, bound in rules.items() if bound})
    path.write_text(json.dumps(data), encoding='utf-8')


def setUpModule():
    test_legacy_fixture.use()


class DeskTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Os GLBs importados pelo bairro e pela planta são grandes: copiados uma vez, e cada teste os linka.
        temp = TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.assets = Path(temp.name)
        for source in (project.DISTRICT, project.PLAN):
            for entry in json.loads(source.read_text(encoding='utf-8')).get('studio', {}).get('imports', {}).values():
                target = cls.assets / entry['file']
                if not target.exists():
                    target.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(source.parent / entry['file'], target)

    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = root = Path(temp.name).resolve()
        self.path = root / 'district.json'
        self.path.write_bytes(project.DISTRICT.read_bytes())
        self.path.with_name('plan.json').write_bytes(project.PLAN.read_bytes())
        shutil.copytree(project.SCENES / 'plantas', root / 'plantas')
        shutil.copytree(self.assets, root, dirs_exist_ok=True, copy_function=os.link)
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
        manifest = occurrence.load(identifier)
        path = occurrence._resolve_scene_path(manifest['local']['bairro'])
        doc = editing.Document(path, neighborhood=True)
        _, layout = neighborhood.houses(doc, manifest['local']['casa'])
        package.with_suffix('.edit.json').write_text(json.dumps(dict(layout=layout)))
        package.with_suffix('.studio').write_bytes(b'')
        package.with_suffix('.estrutura').write_bytes(b'')
        manifest['local']['revisao'] = studio.package_revision(doc)
        self.store(manifest)

    def test_points_are_stored_and_listed_in_world_coordinates(self):
        point = [25.123456789, 1, 2]
        item = self.save(self.draft(vestigios=[dict(id='marca', titulo='M', nota='N', posicao=point, alcance=1.6)]))
        self.assertEqual(self.stored()['vestigios'][0]['posicao'], point)
        self.assertEqual(item['manifest'], self.stored())
        self.assertEqual(item['manifest']['local'], dict(bairro='district.json', casa='B', revisao=''))
        self.assertFalse(item['ready'])
        self.assertEqual(list(self.stored()), [*occurrence.TOP_KEYS, 'regras'])

    def refuse(self, target, manifest, token=None):
        before = {file: file.read_bytes() for file in self.cases.iterdir()}
        reply = self.ask(op='save', manifest=manifest, token=token)
        self.assertIsNone(reply['saved'])
        self.assertEqual([(row['level'], row['target']) for row in reply['problems']], [('error', target)])
        self.assertTrue(reply['problems'][0]['text'])
        self.assertEqual({file: file.read_bytes() for file in self.cases.iterdir()}, before)

    def pickup_eye(self):
        lot = next(row for row in json.loads(self.path.read_bytes())['buildings'] if row['id'] == 'B')
        x, _, z = lot['position']
        cx, cz, *_ = vehicle.body(vehicle.load())
        return [x + cx, 1.48, z + cz]

    def test_refusals_point_at_the_field_and_do_not_touch_the_disk(self):
        incomplete = self.draft()
        incomplete['vestigios'][0]['posicao'] = [1, 2]
        self.refuse('/vestigios/0/posicao', incomplete)
        self.refuse('/vigilia/1', self.draft(vigilia=[[1, 1, 1], [1]]))
        self.refuse('/vestigios', self.draft(vestigios=[]))
        self.refuse('/id', self.draft('../fora'))
        self.refuse('/titulo', self.draft(titulo=''))
        stuck = self.draft()
        stuck['abertura']['olho'] = self.pickup_eye()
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
        manifest['abertura']['olho'] = self.pickup_eye()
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
        homes = [row['id'] for row in house.read_json(self.path)['buildings'] if row['classification'] == 'playable']
        self.assertEqual(reply['places'], [dict(source='district.json', neighborhood=True, houses=homes),
                                           dict(source='plan.json', neighborhood=False, houses=['A'])])
        self.assertEqual([row['id'] for row in reply['casts']], ['', *casts.load()])
        self.assertTrue(all(row['label'] for row in reply['casts']))

    def test_ready_follows_the_district_and_the_plans_without_rereading(self):
        for name, casa in (('prova', 'B'), ('terreno', None)):
            self.save(self.draft(name, casa=casa))
            self.prepare(name)
        # Salvar 'terreno' gravou na cena as regras da casa A: a preparação de 'prova' ficou para trás.
        self.assertEqual([item['stale'] for item in self.ask(op='list')['items']], ['A cena mudou depois do preparo.', ''])
        self.prepare('prova')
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
        self.assertEqual([(row['level'], row['target']) for row in job['problems']], [('notice', '/regras')])
        self.assertFalse(job['failed'], job)
        manifest['vestigios'].append(dict(id='alto', titulo='Alto', nota='N', posicao=[48, 40, -2], alcance=1.6))
        manifest['vigilia'] = [[900, 1, 0]]
        job = self.finish_check(manifest)
        self.assertFalse(job['failed'], job)
        self.assertEqual([(row['level'], row['target']) for row in job['problems']],
                         [('error', '/vestigios/1/posicao'), ('notice', '/regras'), ('notice', '/vigilia/0'), ('notice', '/vigilia/0')])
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

    def test_cited_rules_have_a_strict_form(self):
        good = 'A/regra/trancas'
        for value, field in ((good, 'regras'), ([], 'regras'), (None, 'regras'), ([1], 'regras[0]'),
                             (['trancas'], 'regras[0]'), (['/regra/trancas'], 'regras[0]'), (['A/regra/'], 'regras[0]'),
                             (['A/regra/ trancas'], 'regras[0]'), (['A/light/trancas'], 'regras[0]'),
                             (['A/B/regra/trancas'], 'regras[0]'), ([good, 'A/regra/trancas/x'], 'regras[1]'),
                             ([good, good], 'regras[1]')):
            with self.subTest(value), self.assertRaises(Invalid) as blocked:
                occurrence.validate(self.draft(regras=value))
            self.assertEqual(blocked.exception.detail['field'], field)
        self.assertEqual(occurrence.validate(self.draft(regras=[good, 'B/regra/a noite']))['regras'],
                         [good, 'B/regra/a noite'])
        self.assertNotIn('regras', occurrence.validate(self.draft()))

    def test_cited_rules_must_work_in_the_place(self):
        plan = self.draft(local=dict(planta='plan.json'))
        plan['abertura']['olho'] = [0, 1.7, 0]
        for house_id, path, manifest in (('B', self.path, self.draft()), ('A', self.root / 'plan.json', plan)):
            ready, vacant, lost = (f'{house_id}/regra/{name}' for name in ('pronta', 'vazia', 'perdida'))
            write_rules(path, {ready: True, vacant: False})
            for rules, cause in (([ready, vacant], 'sem blueprint'), ([ready, lost], 'não existe')):
                with self.subTest(path=path.name, cause=cause):
                    self.cases.joinpath('prova.json').unlink(missing_ok=True)
                    broken = dict(manifest, regras=rules)
                    self.refuse('/regras/1', broken)
                    self.assertIn(cause, self.desk.problems[0]['text'])

                    report = occurrence_check.check('prova', broken)
                    self.assertFalse(report['ok'])
                    issue, = (row for row in report['erros'] if row['field'].startswith('regras'))
                    self.assertEqual((issue['field'], issue['entity']), ('regras[1]', 'occurrence/prova'))
                    self.assertIn(cause, issue['cause'])

                    # A regra se perdeu depois de a ocorrência ser gravada.
                    self.store(broken)
                    with self.assertRaisesRegex(Invalid, cause):
                        if path == self.path:
                            with mock.patch.object(occurrence, 'LIBRARY', self.path), \
                                    mock.patch.object(neighborhood, 'build', side_effect=AssertionError('preparou')):
                                occurrence.prepare('prova')
                        else:
                            self.ask(op='prepare', id='prova')
                    self.assertEqual(self.desk.jobs, {})
            with self.subTest(path=path.name, cause=None):
                self.cases.joinpath('prova.json').unlink()
                self.save(dict(manifest, regras=[ready]))
                # Ocorrência nova cita também a regra da casa que ainda falta.
                self.assertEqual(self.stored()['regras'], [ready] + [f"{ready.split('/')[0]}/regra/{name}" for name in OCORRENCIA])
                self.assertFalse([row for row in occurrence_check.check('prova')['erros'] if row['field'].startswith('regras')])

    def test_citing_a_rule_that_is_always_on_is_accepted(self):
        write_rules(self.path, {'B/regra/chuva': True})
        data = json.loads(self.path.read_text(encoding='utf-8'))
        data['studio']['rules']['B/regra/chuva']['auto'] = True
        self.path.write_text(json.dumps(data), encoding='utf-8')
        self.save(self.draft(regras=['B/regra/chuva']))

    def test_window_and_terminal_write_the_same_rules(self):
        write_rules(self.path, {'A/regra/trancas': True, 'B/regra/chuva': True})
        item, file = self.save(self.draft()), self.cases / 'prova.json'
        before, token = file.read_bytes(), item['token']
        cited = dict(item['manifest'], regras=['B/regra/chuva', 'A/regra/trancas'])
        written = []
        for manifest in (cited, item['manifest']):  # Citar e, depois, tirar a última: a chave some.
            start = file.read_bytes()
            saved = self.save(json.loads(json.dumps(manifest, sort_keys=True)), token)  # O editor ordena as chaves.
            window = file.read_bytes()
            file.write_bytes(start)
            error = io.StringIO()
            with mock.patch('sys.stdin', io.StringIO(json.dumps(manifest))), redirect_stdout(io.StringIO()), \
                    redirect_stderr(error):
                code = works.main(['occurrence', 'update', 'prova', '--manifesto', '-', '--token', token])
            self.assertEqual(code, 0, error.getvalue())
            self.assertEqual(file.read_bytes(), window)
            written.append(window)
            token = saved['token']
        self.assertEqual(json.loads(written[0])['regras'], cited['regras'])
        self.assertEqual(written[1], before)

    def play(self, phase, **fields):
        return self.ask(op='play', phase=phase, **fields)['jobs']['play']

    def status_play(self):
        return self.ask(op='status')['jobs']['play']

    def finish_prepare_play(self, process, item):
        job = self.desk.jobs['play']
        job['path'].write_text(json.dumps(dict(phase='ready', id=item['id'], token=item['token'], revision='cena')))
        process.poll.return_value = 0

    def test_play_checks_a_missing_or_out_of_date_package_without_opening_until_authorized(self):
        item = self.save(self.draft())
        for stale in ('ausente', 'vencido'):
            with self.subTest(stale=stale):
                if stale == 'vencido':
                    self.prepare('prova')
                    data = house.read_json(self.path)
                    data['studio']['rules']['B/regra/depois-de-salvar'] = dict(name='Nova regra', auto=False)
                    self.path.write_text(json.dumps(data))
                    item = self.save(dict(item['manifest'], titulo='Salva depois da cena'), item['token'])
                    self.assertIn('mudou', item['stale'])
                else:
                    self.assertIn('Falta preparar', item['stale'])
                with mock.patch.object(occurrence_editing.subprocess, 'Popen') as spawn:
                    preparing, playing = mock.Mock(), mock.Mock()
                    preparing.poll.return_value = playing.poll.return_value = None
                    spawn.side_effect = [preparing, playing]
                    start = dict(id=item['id'], token=item['token'])
                    first = self.play('start', **start)
                    ticket = first['ticket']
                    self.assertEqual(first['state'], 'checking')
                    self.assertEqual(self.play('start', **start)['ticket'], ticket)
                    self.assertEqual(spawn.call_count, 1)
                    self.assertIn('--prepare-only', spawn.call_args.args[0])
                    self.desk.jobs['play']['path'].write_text(json.dumps(dict(phase='preparing')))
                    self.assertEqual(self.status_play()['state'], 'preparing')
                    self.finish_prepare_play(preparing, item)
                    self.assertEqual(self.status_play()['state'], 'ready')
                    self.assertEqual(self.status_play()['state'], 'ready')
                    self.assertEqual(spawn.call_count, 1)
                    self.assertEqual(self.play('launch', ticket=ticket)['state'], 'playing')
                    self.assertIn('--prepared-only', spawn.call_args.args[0])
                    with self.assertRaisesRegex(ValueError, 'já foi usado'):
                        self.play('launch', ticket=ticket)
                    self.assertEqual(spawn.call_count, 2)
                    playing.poll.return_value = 0
                    self.assertEqual(self.status_play()['message'], 'Jogo encerrado.')

    def test_play_cancel_before_and_after_ready_never_opens(self):
        item = self.save(self.draft())
        for ready in (False, True):
            with self.subTest(ready=ready), mock.patch.object(occurrence_editing.subprocess, 'Popen') as spawn:
                process = spawn.return_value
                process.poll.return_value = None
                ticket = self.play('start', id=item['id'], token=item['token'])['ticket']
                if ready:
                    self.finish_prepare_play(process, item)
                    self.assertEqual(self.status_play()['state'], 'ready')
                cancelled = self.play('cancel', ticket=ticket)
                self.assertEqual(cancelled['state'], 'cancelled')
                if not ready:
                    self.assertTrue(cancelled['running'])
                    for action in (dict(op='prepare', id=item['id']), dict(op='export'),
                                   dict(op='play', phase='start', id=item['id'], token='novo')):
                        with self.assertRaisesRegex(ValueError, 'em andamento'):
                            self.ask(**action)
                    self.finish_prepare_play(process, item)
                self.assertEqual(self.status_play()['state'], 'cancelled')
                with self.assertRaisesRegex(ValueError, 'não está pronto'):
                    self.play('launch', ticket=ticket)
                spawn.assert_called_once()

    def test_play_failure_reports_the_reason_and_never_opens(self):
        item = self.save(self.draft())
        with mock.patch.object(occurrence_editing.subprocess, 'Popen') as spawn:
            process = spawn.return_value
            process.poll.return_value = None
            ticket = self.play('start', id=item['id'], token=item['token'])['ticket']
            self.desk.jobs['play']['log'].write_text('Falha na estrutura da cena.\n')
            process.poll.return_value = 1
            task = self.status_play()
            self.assertEqual((task['state'], task['message']), ('failed', 'Falha na estrutura da cena.'))
            with self.assertRaisesRegex(ValueError, 'não está pronto'):
                self.play('launch', ticket=ticket)
            spawn.assert_called_once()


if __name__ == '__main__':
    unittest.main()
