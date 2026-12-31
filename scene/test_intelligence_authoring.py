"""Provas CPU de autoria cognitiva pelo BAR e pela ponte do Editor."""
from contextlib import contextmanager
from copy import deepcopy
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch
from uuid import UUID

import bar_argparse
import editor
import intelligence_baker as baker
import intelligence_cli
import intelligence_document
from intelligence_jobs import Lots
import intelligence_providers as providers
import intelligence_schema
import intelligence_source
import intelligence_studio
import intelligence_trial
import project
from structure import Invalid


PROFILE = 'comum'
CAUTION = ['tracos', 'cautela']
CURIOSITY = ['tracos', 'curiosidade']
ENGINE = Path(__file__).resolve().parents[1]


def write_project(root):
    # Sem vista aberta, os dois adaptadores resolvem o mesmo bairro pelo manifesto.
    (root / 'projeto.json').write_text(json.dumps({'nome': 'Autoria', 'planta': 'plan.json',
                                                  'mundo': 'district.json'}), encoding='utf-8')
    project.SCENES.mkdir()
    plan, district = project.PLAN, project.world_path()
    shutil.copyfile(ENGINE / 'templates' / 'bairro' / 'cenas' / 'plan.json', plan)
    district.write_text('{"format":1,"buildings":[]}', encoding='utf-8')
    return plan, district


class FirstProfileTests(unittest.TestCase):
    @contextmanager
    def surface(self, name):
        """Projeto novo sem a pasta `inteligencia`, operado pelo serviço ou pelo terminal."""
        with TemporaryDirectory() as temporary, patch.dict(os.environ, UMBRA_PROJECT=temporary):
            write_project(Path(temporary))
            studio = intelligence_studio.Studio()
            adapter = bar_argparse.Adapter(intelligence_cli.register)

            def service(op, **fields):
                return studio.request({'op': op, **fields})

            def terminal(op, **fields):
                command = ['profile', op] if op in ('list', 'create', 'duplicate', 'rename', 'delete') else [op]
                options = [text for field, value in fields.items() for text in (f'--{field}', value)]
                return adapter.execute(['ai', *command, *options], as_json=True)

            try:
                yield {'serviço': service, 'terminal': terminal}[name]
            finally:
                studio.close()

    def write_source(self, profile, individuals):
        profiles, grants = intelligence_source.source_files()
        profiles.parent.mkdir()
        profiles.write_text(json.dumps({'formato': intelligence_source.SOURCE_FORMAT, 'perfis': {PROFILE: profile},
                                        'individuos': individuals}), encoding='utf-8')
        grants.write_text(json.dumps({'formato': intelligence_source.AUTHORIZATION_FORMAT,
                                      'fatos': {}, 'vozes': {}}), encoding='utf-8')
        return profiles

    def assert_refused(self, code, request, op, **fields):
        path = intelligence_source.source_files()[0]
        before = path.read_bytes()
        with self.assertRaises(Invalid) as caught:
            request(op, **fields)
        self.assertEqual(caught.exception.detail['code'], code)
        self.assertEqual(path.read_bytes(), before)
        return caught.exception.detail

    def test_empty_project_lists_and_checks_without_files(self):
        for name in ('serviço', 'terminal'):
            with self.subTest(surface=name), self.surface(name) as request:
                self.assertEqual(request('list')['profiles'], [])
                self.assertEqual(request('check')['status'], 'absent')
                self.assertFalse(intelligence_source.source_files()[0].parent.exists())

    def test_first_profile_from_each_surface(self):
        for name in ('serviço', 'terminal'):
            with self.subTest(surface=name), self.surface(name) as request:
                self.assertEqual(request('create', profile='mara')['profile'], 'mara')
                for path in intelligence_source.source_files():
                    self.assertTrue(path.is_file(), path.name)
                listed = [{'id': 'mara', 'individuals': [], 'rules': 0, 'incomplete': []}]
                self.assertEqual(request('list')['profiles'], listed)
                self.assertEqual(request('undo')['history'], {'undo': 0, 'redo': 1})
                self.assertEqual(request('list')['profiles'], [])
                self.assertEqual(request('redo')['history'], {'undo': 1, 'redo': 0})
                self.assertEqual(request('list')['profiles'], listed)

    def test_rename_duplicate_and_delete(self):
        profile = {'tracos': {'cautela': 0.2}, 'objetivos': {}, 'regras': {}, 'conhecimento': []}
        for name in ('serviço', 'terminal'):
            with self.subTest(surface=name), self.surface(name) as request:
                path = self.write_source(profile, {'herdeiro': {'perfil': PROFILE, 'ajuste': {}}})
                self.assertEqual(request('rename', profile=PROFILE, name='mara')['profile'], 'mara')
                renamed = {'id': 'mara', 'individuals': ['herdeiro'], 'rules': 0, 'incomplete': []}
                self.assertEqual(request('list')['profiles'], [renamed])
                self.assertEqual(request('duplicate', profile='mara', name='copia')['profile'], 'copia')
                self.assertEqual(request('list')['profiles'],
                                 [{'id': 'copia', 'individuals': [], 'rules': 0, 'incomplete': []}, renamed])
                self.assertEqual(json.loads(path.read_bytes())['perfis'], {'copia': profile, 'mara': profile})
                self.assert_refused('intelligence_profile_exists', request, 'create', profile='mara')
                detail = self.assert_refused('intelligence_profile_bound', request, 'delete', profile='mara')
                self.assertIn('herdeiro', detail['cause'])
                request('delete', profile='copia')
                self.assertEqual(request('list')['profiles'], [renamed])

    def test_null_removes_a_field(self):
        with self.surface('serviço') as request:
            path = self.write_source({'tracos': {'cautela': 0.2, 'curiosidade': 0.1}, 'objetivos': {},
                                      'regras': {}, 'conhecimento': []}, {})
            removal = [{'field': CAUTION, 'value': None}]
            request('apply', proposal=request('edit', profile=PROFILE, changes=removal)['proposal'])
            applied = path.read_bytes()
            self.assertEqual(json.loads(applied)['perfis'][PROFILE]['tracos'], {'curiosidade': 0.1})
            with self.assertRaises(Invalid):
                request('edit', profile=PROFILE, changes=removal)
            self.assertEqual(path.read_bytes(), applied)


class IntelligenceAuthoringTests(unittest.TestCase):
    def setUp(self):
        temporary = self.enterContext(TemporaryDirectory())
        self.enterContext(patch.dict(os.environ, UMBRA_PROJECT=temporary))
        plan, district = write_project(Path(temporary))

        rule = {'acao': 'npc.andar', 'objetivo': 'buscar', 'prioridade': 1,
                'condicoes': ['npc.andando'], 'efeitos': ['npc.expressao'],
                'fatores': {'cautela': {'peso': 0.5, 'curva': 'linear'}}}
        profile = {'tracos': {'cautela': 0.2, 'curiosidade': 0.1}, 'objetivos': {'buscar': 3},
                   'regras': {'mover': rule}, 'conhecimento': []}
        profiles = {'formato': intelligence_source.SOURCE_FORMAT, 'perfis': {PROFILE: profile},
                    'individuos': {'herdeiro': {'perfil': PROFILE, 'ajuste': {}},
                                   'ajustado': {'perfil': PROFILE, 'ajuste': {'tracos': {'cautela': 0.8}}}}}
        grants = {'formato': intelligence_source.AUTHORIZATION_FORMAT, 'fatos': {}, 'vozes': {}}
        self.profiles, self.grants = intelligence_source.source_files()
        self.profiles.parent.mkdir()
        # A formatação não canônica permite distinguir desfazer dos mesmos valores reserializados.
        self.original = (json.dumps(profiles, indent=2).replace('\n', '\r\n') + '\r\n').encode()
        self.profiles.write_bytes(self.original)
        self.grants.write_bytes((json.dumps(grants) + '\n').encode())
        package = intelligence_schema.package_path()
        package.parent.mkdir()
        package.write_bytes(b'pacote intocado\x00')
        self.fixed = {path: path.read_bytes() for path in (self.grants, package, plan, district)}
        self.journal = intelligence_document.Document().history_path
        self.protection = self.journal.with_name('protecao.json')
        self.adapter = bar_argparse.Adapter(intelligence_cli.register)

    def bar(self, op, **fields):
        command = ['profile', op] if op in ('list', 'show') else [op]
        return self.adapter.execute(['ai', *command, '--request', json.dumps(fields)], as_json=True)

    def bar_process(self, op, *, code=None, **fields):
        env = os.environ.copy()
        for key in ('OPENAI_API_KEY', 'OPENROUTER_API_KEY'):
            env.pop(key, None)
        process = subprocess.run(
            [sys.executable, str(ENGINE / 'scene' / 'bar_cli.py'), '--project', str(project.ROOT),
             'ai', op, '--request', json.dumps(fields), '--json'],
            env=env, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=10)
        self.assertEqual(process.returncode, 0 if code is None else 1,
                         (op, process.stdout, process.stderr))
        result = json.loads(process.stdout)
        self.assertIs(result['ok'], code is None, result)
        if code is not None:
            self.assertEqual((result.get('detail') or {}).get('code'), code, result)
        return result

    def test_bench_refuses_invalid_population_and_warmup_before_preparation(self):
        scenario = dict(format=1, start=dict(eye=[0, 1.6, 0], forward=[1, 0, 0]), ticks=2, seed=0, inputs=[])
        before = self.snapshot()
        for field, args in (
            ('population', ['--scenario', json.dumps(scenario), '--population', '0']),
            ('warmup_ticks', ['--request', json.dumps(dict(scenario=scenario, population=1, warmup_ticks=2))]),
        ):
            with self.subTest(field=field):
                process = subprocess.run([str(ENGINE.parent / 'bar'), '--project', str(project.ROOT),
                                          '--json', 'ai', 'bench', *args], cwd=project.ROOT,
                                         capture_output=True, text=True, timeout=10)
                self.assertEqual(process.returncode, 1, process.stderr)
                detail = json.loads(process.stdout)['detail']
                self.assertEqual((detail['code'], detail['field']), ('intelligence_trial_failed', field))
                self.assertEqual(self.snapshot(), before)
                self.assertFalse((project.BUILD / 'dev').exists())

    @contextmanager
    def window(self, author='janela'):
        session = SimpleNamespace(view=None, terrain_work=None, author=author, intelligence=None)

        def request(op, **fields):
            frame = editor.Session.request(session, 'intelligence', 0, [json.dumps(dict(op=op, **fields))])
            return json.loads(frame[4:])

        try:
            yield request
        finally:
            if session.intelligence is not None:
                session.intelligence.close()

    def snapshot(self):
        return {path: path.read_bytes() if path.exists() else None
                for path in (self.profiles, *self.fixed, self.journal, self.protection)}

    def assert_source(self, profiles):
        self.assertEqual(self.profiles.read_bytes(), profiles)
        for path, expected in self.fixed.items():
            self.assertEqual(path.read_bytes(), expected, path.name)

    def assert_cursor(self, request, *, undo, redo):
        self.assertEqual(request('history')['history'], {'undo': undo, 'redo': redo})

    def assert_report(self, actual, expected):
        self.assertTrue(actual['ok'], actual)
        for key in ('diff', 'affected', 'regenerate', 'revision'):
            self.assertEqual(actual[key], expected[key], key)

    @staticmethod
    def change(field, before, after):
        return {'field': ['perfis.json', 'perfis', PROFILE, *field], 'before': before, 'after': after}

    def preview(self, request, revision, *changes):
        preview = request('edit', profile=PROFILE, revision=revision,
                          changes=[{'field': field, 'value': value} for field, value in changes])
        self.assertTrue(preview['ok'], preview)
        return preview

    def assert_effective_caution(self, request, inherited):
        for individual, expected in [('herdeiro', inherited), ('ajustado', 0.8)]:
            shown = request('show', profile=PROFILE, individual=individual)
            self.assertEqual(shown['effective']['tracos'], {'cautela': expected, 'curiosidade': 0.1}, individual)

    def exercise_partial_selection(self, select_in_window):
        initial = self.snapshot()
        with self.window() as window:
            shown = window('show', profile=PROFILE)
            self.assertTrue(shown['ok'], shown)
            self.assertEqual(self.bar('show', profile=PROFILE), shown)
            revision = shown['revision']
            changes = (CAUTION, 0.4), (CURIOSITY, 0.6)
            preview = self.preview(self.bar, revision, *changes)
            self.assert_report(self.preview(window, revision, *changes), preview)
            caution = self.change(CAUTION, 0.2, 0.4)
            self.assertCountEqual(preview['diff'], [caution, self.change(CURIOSITY, 0.1, 0.6)])
            self.assertEqual(preview['affected']['individuals'], ['ajustado', 'herdeiro'])

            select, apply = (window, self.bar) if select_in_window else (self.bar, window)
            selection = select('select', proposal=preview['proposal'], fields=[CAUTION])
            self.assert_report(selection, {
                'diff': [caution], 'revision': revision, 'regenerate': ['inteligencia'],
                'affected': {'profiles': [PROFILE], 'individuals': ['herdeiro'],
                             'rules': [{'individual': 'herdeiro', 'rule': 'mover'}]},
            })
            proposal = selection['proposal']
            self.assert_report(apply('compare', proposal=proposal), selection)
            self.assertEqual(self.snapshot(), initial)
            self.assert_report(apply('apply', proposal=proposal), selection)

        applied = self.profiles.read_bytes()
        expected = json.loads(self.original)
        expected['perfis'][PROFILE]['tracos']['cautela'] = 0.4
        self.assertEqual(json.loads(applied), expected)
        self.assert_source(applied)

        with self.window() as reopened:
            self.assert_effective_caution(reopened, 0.4)
            self.assert_cursor(reopened, undo=1, redo=0)
            revision = reopened('show', profile=PROFILE)['revision']
            self.assertEqual(reopened('undo', revision=revision)['history'], {'undo': 0, 'redo': 1})
            self.assert_source(self.original)
            self.assert_effective_caution(reopened, 0.2)
            self.assert_cursor(self.bar, undo=0, redo=1)
            revision = reopened('show', profile=PROFILE)['revision']
            self.assertEqual(reopened('redo', revision=revision)['history'], {'undo': 1, 'redo': 0})
            self.assert_source(applied)
        with self.window() as reopened:
            self.assert_effective_caution(reopened, 0.4)
            self.assert_cursor(reopened, undo=1, redo=0)

    def test_applies_window_selection_in_bar_and_reopens_history(self):
        self.exercise_partial_selection(select_in_window=True)

    def test_applies_bar_selection_in_window_and_reopens_history(self):
        self.exercise_partial_selection(select_in_window=False)

    def test_reopens_confirmed_generated_receipt_and_applies_only_draft(self):
        build = project.BUILD

        def artifact_files():
            return {path for path in build.rglob('*') if path.is_file()}

        initial, initial_files = self.snapshot(), artifact_files()
        route, output_limit = 'openai', 64
        config = providers.ROUTES[route]
        tariff = baker.Tariff(route, 'tarifa-teste', 1_000_000, 2_000_000, 4_102_444_800)
        posts = []
        offline = self.enterContext(patch.object(
            providers, '_transport', side_effect=AssertionError('Transporte real proibido')))

        def send(destination, body):
            posts.append((destination, body))
            envelope = {
                'model': config.model, 'status': 'completed',
                'output': [{'type': 'message', 'role': 'assistant',
                            'content': [{'type': 'output_text',
                                         'text': '{"formato": 1, "edicoes": {"e0": 0.8}}'}]}],
                'usage': {'input_tokens': 10, 'output_tokens': 8},
            }
            return 200, json.dumps(envelope).encode('utf-8')

        draft = {'field': CAUTION, 'value': 0.45}
        generated_edit = {'field': CURIOSITY, 'value': 0.8}
        studio = intelligence_studio.Studio(lots=Lots(tariff=lambda _route: tariff, transport=send))
        try:
            options = {'op': 'plan', 'profile': PROFILE, 'description': 'Revisar a curiosidade',
                       'fields': [CURIOSITY], 'draft': [draft], 'allowed': {}, 'route': route,
                       'max_attempts': 1, 'max_output_tokens': output_limit}
            ceiling = studio.request(options | {'max_cost_microusd': 1})['plan']['reservation']
            plan = studio.request(options | {'max_cost_microusd': ceiling})['plan']
            self.assertIn(tuple(CAUTION), plan['protected'])
            self.assertEqual(posts, [])
            self.assertEqual(self.snapshot(), initial)
            self.assertEqual(artifact_files(), initial_files)
            studio.request({'op': 'generate', 'token': plan['token']})
            job = studio.wait()['job']
            self.assertEqual(job['state'], 'completed', job)
            proposal = job['result']['proposal']
        finally:
            studio.close()

        self.assertEqual(proposal['kind'], 'generated')
        self.assertCountEqual(proposal['changes'], [dict(draft, origin='draft'),
                                                    dict(generated_edit, origin='generated')])
        receipt_id = proposal['receipt']
        parsed = UUID(receipt_id)
        self.assertEqual((parsed.hex, parsed.version), (receipt_id, 4))
        receipt = self.journal.parent / 'propostas' / f'{receipt_id}.json'
        issued_files = initial_files | {receipt}
        self.assertNotIn(receipt, initial_files)
        self.assertEqual(artifact_files(), issued_files)
        receipt_state = (receipt.read_bytes(), receipt.stat().st_mtime_ns)

        def assert_intact(snapshot, files):
            self.assertEqual(self.snapshot(), snapshot)
            self.assertEqual(artifact_files(), files)
            self.assertEqual((receipt.read_bytes(), receipt.stat().st_mtime_ns), receipt_state)

        self.assertEqual(len(posts), 1)
        destination, body = posts[0]
        self.assertEqual(destination, route)
        self.assertEqual([entry['field'] for entry in json.loads(body['input'])['fields']], [CURIOSITY])
        assert_intact(initial, issued_files)

        caution = self.change(CAUTION, 0.2, 0.45)
        compared = self.bar_process('compare', proposal=proposal)
        self.assertCountEqual(compared['diff'], [caution, self.change(CURIOSITY, 0.1, 0.8)])
        selection = self.bar_process('select', proposal=proposal, fields=[CAUTION])
        self.assertEqual(selection['diff'], [caution])
        selected = selection['proposal']
        self.assertEqual(selected['receipt'], receipt_id)
        self.assertEqual(selected['changes'], [dict(draft, origin='draft')])
        with self.window() as reopened:
            self.assert_report(reopened('select', proposal=proposal, fields=[CAUTION]), selection)
        assert_intact(initial, issued_files)

        alternate_id = ('1' if receipt_id[0] == '0' else '0') + receipt_id[1:]
        different_value = dict(generated_edit, value=0.7)
        snapshot = initial[self.profiles], initial[self.grants]
        forged_candidate = baker.compose(snapshot, profile=PROFILE, draft=[draft],
                                         edits=[different_value], protected=[CAUTION])
        # Trocar só a origem mantém o mesmo candidato; para outro valor, o novo digest é válido.
        attempts = {
            'separator': proposal | {'receipt': f'./{receipt_id}'},
            'missing': proposal | {'receipt': alternate_id},
            'origin': proposal | {'changes': [dict(draft, origin='draft'),
                                              dict(generated_edit, origin='draft')]},
            'value': proposal | {'changes': [dict(draft, origin='draft'),
                                             dict(different_value, origin='generated')],
                                 'after': baker.revision((forged_candidate, snapshot[1]))},
        }
        for reason, forged in attempts.items():
            with self.subTest(reason=reason):
                self.bar_process('apply', code='invalid_intelligence_proposal_receipt', proposal=forged)
                assert_intact(initial, issued_files)

        applied = self.bar_process('apply', proposal=selected)
        self.assert_report(applied, selection)
        self.assertEqual(applied['history'], {'undo': 1, 'redo': 0})
        saved = self.snapshot()
        expected = json.loads(initial[self.profiles])
        expected['perfis'][PROFILE]['tracos']['cautela'] = 0.45
        self.assertEqual(json.loads(saved[self.profiles]), expected)
        self.assertIsNotNone(saved[self.journal])
        self.assertEqual(saved, initial | {self.profiles: saved[self.profiles], self.journal: saved[self.journal]})
        with self.window() as reopened:
            self.assert_effective_caution(reopened, 0.45)
            self.assert_cursor(reopened, undo=1, redo=0)
        assert_intact(saved, issued_files | {self.journal})

        self.bar_process('apply', code='stale_revision', proposal=proposal)
        assert_intact(saved, issued_files | {self.journal})
        self.assertEqual(len(posts), 1)
        offline.assert_not_called()

    def test_rules_without_execution_are_named_in_list_and_publication(self):
        document = json.loads(self.original)
        rules = document['perfis'][PROFILE]['regras']
        rules['aguardar'] = rules['mover']
        document['perfis']['vazio'] = {'tracos': {}, 'objetivos': {}, 'regras': {}, 'conhecimento': []}
        self.profiles.write_text(json.dumps(document), encoding='utf-8')
        self.assertEqual({row['id']: (row['rules'], row['incomplete']) for row in self.bar('list')['profiles']},
                         {PROFILE: (2, ['aguardar', 'mover']), 'vazio': (0, [])})
        self.assertEqual(self.bar('bake')['incomplete'], {PROFILE: ['aguardar', 'mover']})

    def test_routes_tell_only_whether_the_key_is_present(self):
        fake = 'chave-falsa-da-prova'
        config = Path(self.enterContext(TemporaryDirectory()))
        tariffs = config / 'baraggan' / 'inteligencia-tarifas.json'
        tariffs.parent.mkdir()
        tariffs.write_text(json.dumps({'formato': 1, 'rotas': {'openai': {
            'revision': 'prova', 'input_per_million': 1, 'output_per_million': 1, 'expires_at': 4_102_444_800}}}),
            encoding='utf-8')
        self.enterContext(patch.dict(os.environ, XDG_CONFIG_HOME=str(config), OPENROUTER_API_KEY=fake, OPENAI_API_KEY=''))
        process = subprocess.run([sys.executable, str(ENGINE / 'scene' / 'bar_cli.py'), '--project', str(project.ROOT),
                                  'ai', 'routes', '--json'], stdin=subprocess.DEVNULL, capture_output=True, text=True,
                                 timeout=10)
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertNotIn(fake, process.stdout + process.stderr)
        self.assertEqual(json.loads(process.stdout)['routes'], [
            {'id': 'openrouter', 'model': providers.ROUTES['openrouter'].model, 'variable': 'OPENROUTER_API_KEY',
             'key': True, 'tariff': False},
            {'id': 'openai', 'model': providers.ROUTES['openai'].model, 'variable': 'OPENAI_API_KEY',
             'key': False, 'tariff': True}])

    def test_estimate_keeps_the_pending_plan(self):
        tariff = baker.Tariff('openai', 'tarifa-teste', 1_000_000, 2_000_000, 4_102_444_800)
        posts = []

        def send(route, _body):
            posts.append(route)
            text = '{"formato": 1, "edicoes": {"e0": 0.8}}'
            return 200, json.dumps({'model': providers.ROUTES[route].model, 'status': 'completed', 'output': [
                {'type': 'message', 'role': 'assistant', 'content': [{'type': 'output_text', 'text': text}]}]}).encode()

        studio = intelligence_studio.Studio(lots=Lots(tariff=lambda _route: tariff, transport=send))
        self.addCleanup(studio.close)
        options = {'profile': PROFILE, 'description': 'Revisar a cautela', 'fields': [CAUTION], 'allowed': {},
                   'route': 'openai', 'max_attempts': 2, 'max_output_tokens': 64}
        plan = studio.request({'op': 'plan', 'max_cost_microusd': 1_000_000, **options})['plan']
        self.assertEqual(studio.request({'op': 'estimate', **options})['estimate'],
                         {'attempt': plan['reservation'], 'maximum': 2 * plan['reservation'], 'max_attempts': 2,
                          'model': plan['model']})
        studio.request({'op': 'estimate', **options, 'fields': [CURIOSITY]})
        with self.assertRaises(Invalid):
            studio.request({'op': 'estimate', **options, 'fields': [['tracos', 'cautela', 'extra']]})
        self.assertEqual(posts, [])
        studio.request({'op': 'generate', 'token': plan['token']})
        job = studio.wait()['job']
        self.assertEqual(job['state'], 'completed', job)
        self.assertEqual([change['field'] for change in job['result']['proposal']['changes']], [CAUTION])
        self.assertEqual(posts, ['openai'])

    @contextmanager
    def native_tool(self, response, status=0):
        """Ferramenta nativa de mentira, que devolve sempre a mesma resposta."""
        with TemporaryDirectory() as folder, patch.object(intelligence_trial.editor, 'BUILD', Path(folder)):
            (Path(folder) / 'resposta.json').write_text(json.dumps(response), encoding='utf-8')
            tool = Path(folder) / intelligence_trial.host.ENGINE_EXE
            tool.write_text(f'#!/bin/sh\ncat >/dev/null\ncat "$(dirname "$0")/resposta.json"\nexit {status}\n',
                            encoding='utf-8')
            tool.chmod(0o755)
            yield

    def test_failed_trial_explains_the_cause_and_the_fix(self):
        refusal = {'format': 1, 'ok': False, 'code': 'intelligence_trial_start'}
        cases = [(refusal | {'reason': 'A câmera está fora da cena.'}, 'intelligence_trial_start',
                  'A câmera está fora da cena.', 'Ponha a câmera sobre um piso livre e ensaie de novo'),
                 (refusal | {'code': 'intelligence_trial_failed'}, 'intelligence_trial_failed',
                  'ensaio nativo recusado', intelligence_trial._FIX)]
        cases += [(refusal | {'reason': reason}, 'intelligence_trial_failed', 'relatório nativo inválido',
                   intelligence_trial._FIX)
                  for reason in (f'Falta {project.ROOT}/cena.json', 'ã' * 201, '', 7)]
        for response, code, cause, fix in cases:
            with self.subTest(response=response), self.native_tool(response, status=1), self.window() as window:
                started = window('explain', individual='herdeiro', trace={'format': 1})
                self.assertEqual(started['trial']['state'], 'running')
                deadline = time.monotonic() + 10
                while (trial := window('poll', task='trial')['trial'])['state'] == 'running':
                    self.assertLess(time.monotonic(), deadline)
                    time.sleep(0.01)
                self.assertEqual(trial, {'state': 'failed', 'op': 'explain', 'code': code, 'cause': cause, 'fix': fix})
        with self.window() as window:
            refused = window('show')
            self.assertEqual((refused['ok'], refused['cause'], refused['fix']),
                             (False, 'faltam: profile', 'Revise a solicitação'))

    def test_trial_notes_and_start_hour_are_checked(self):
        for op in ('simulate', 'bench'):
            report = {'format': 1, 'ok': True, 'trace': {'format': 1}}
            for notes, valid in ((None, True), ([], True), (['O veículo fica parado.', 'Sem criaturas.'], True),
                                 (['igual', 'igual'], False), ([str(n) for n in range(17)], False),
                                 ('texto', False), ([''], False), ([{}], False)):
                response = report if notes is None else report | {'notes': notes}
                with self.subTest(op=op, notes=notes), self.native_tool(response):
                    if valid:
                        self.assertEqual(intelligence_trial._call({'format': 1, 'op': op}), response)
                    else:
                        with self.assertRaises(Invalid):
                            intelligence_trial._call({'format': 1, 'op': op})
        start = {'eye': [0, 1.6, 0], 'forward': [1, 0, 0]}
        scenario = {'format': 1, 'start': start, 'ticks': 1, 'seed': 0, 'inputs': []}
        for hour in (0, 23.5):
            self.assertEqual(intelligence_trial._scenario(scenario | {'start': start | {'hour': hour}})['start']['hour'], hour)
        for hour in (True, None, '7', -0.1, 24):
            with self.subTest(hour=hour), self.assertRaises(Invalid) as caught:
                intelligence_trial._scenario(scenario | {'start': start | {'hour': hour}})
            self.assertEqual(caught.exception.detail['field'], 'scenario.start.hour')

    def seed_redo(self, window):
        # Uma recusa não pode apagar nem reescrever um diário com refazimento disponível.
        revision = window('show', profile=PROFILE)['revision']
        proposal = self.preview(self.bar, revision, (CURIOSITY, 0.3))['proposal']
        self.assertEqual(self.bar('apply', proposal=proposal)['history'], {'undo': 1, 'redo': 0})
        revision = window('show', profile=PROFILE)['revision']
        self.assertEqual(window('undo', revision=revision)['history'], {'undo': 0, 'redo': 1})
        self.assert_source(self.original)

    def assert_refused(self, window, code, op, proposal):
        before = self.snapshot()
        with self.assertRaises(Invalid) as caught:
            self.bar(op, proposal=proposal)
        self.assertEqual(caught.exception.detail['code'], code)
        self.assertEqual(self.snapshot(), before, f'BAR: {op}')
        refused = window(op, proposal=proposal)
        self.assertFalse(refused['ok'], refused)
        self.assertEqual(refused['code'], code)
        self.assertEqual(self.snapshot(), before, f'Editor: {op}')
        self.assert_cursor(self.bar, undo=0, redo=1)

    def test_grant_byte_change_rejects_reviewed_proposal_in_both_surfaces(self):
        with self.window() as window:
            self.seed_redo(window)
            revision = window('show', profile=PROFILE)['revision']
            preview = self.preview(window, revision, (CAUTION, 0.4))
            proposal = preview['proposal']
            self.assert_report(self.bar('compare', proposal=proposal), preview)
            before = self.snapshot()
            changed = self.fixed[self.grants] + b'\n'
            self.grants.write_bytes(changed)
            self.assert_refused(window, 'stale_revision', 'apply', proposal)
            self.assertEqual(self.snapshot(), before | {self.grants: changed})

    def test_scene_is_reread_only_when_its_files_change(self):
        plan, district = project.PLAN, project.world_path()
        row = {'id': 'A', 'classification': 'playable', 'position': [0, 0, 0], 'plan': 'plan.json'}
        district.write_text(json.dumps({'format': 1, 'buildings': [row]}), encoding='utf-8')
        house = json.loads(plan.read_bytes())
        document = intelligence_studio.editing.Document
        studio = intelligence_studio.Studio()
        self.addCleanup(studio.close)
        with patch.object(intelligence_studio.editing, 'Document', side_effect=document) as read:
            def edit():
                return studio.request({'op': 'edit', 'profile': PROFILE, 'changes': [{'field': CAUTION, 'value': 0.4}]})

            preview = edit()
            self.assertEqual(studio.request({'op': 'show', 'profile': PROFILE})['revision'], preview['revision'])
            self.assertEqual(read.call_count, 1)
            for path, changed in ((district, {'format': 1, 'buildings': [row | {'position': [1, 0, 0]}]}),
                                  (plan, house | {'facade': 'sage'})):
                with self.subTest(file=path.name):
                    reads = read.call_count
                    path.write_text(json.dumps(changed), encoding='utf-8')
                    with self.assertRaises(Invalid) as caught:
                        studio.request({'op': 'apply', 'proposal': preview['proposal']})
                    self.assertEqual(caught.exception.detail['code'], 'stale_revision')
                    current = edit()
                    self.assertNotEqual(current['revision'], preview['revision'])
                    self.assertEqual(read.call_count, reads + 1)
                    preview = current
            valid = district.read_bytes()
            district.write_text('{}', encoding='utf-8')
            for _ in range(2):
                with self.assertRaises(Invalid):
                    studio.request({'op': 'list'})
            district.write_bytes(valid)
            self.assertEqual(studio.request({'op': 'list'})['revision'], preview['revision'])
        self.assertEqual(self.profiles.read_bytes(), self.original)

    def test_another_authors_protection_requires_a_fresh_preview(self):
        with self.window() as window:
            self.seed_redo(window)
            revision = window('show', profile=PROFILE)['revision']
            preview = self.preview(window, revision, (CAUTION, 0.4))
            before = self.snapshot()
            with self.window(author='colega') as colleague:
                protected = colleague('protect', profile=PROFILE, field=CURIOSITY,
                                      enabled=True, revision=revision)
                self.assertTrue(protected['ok'], protected)
            persisted = self.snapshot()
            self.assertEqual(persisted | {self.protection: before[self.protection]}, before)
            self.assert_refused(window, 'stale_revision', 'apply', preview['proposal'])

            current = self.bar('show', profile=PROFILE)
            self.assertEqual(current['protected'], [CURIOSITY])
            self.assertNotEqual(current['revision'], revision)
            fresh = self.preview(window, current['revision'], (CAUTION, 0.4))
            self.assert_report(self.bar('compare', proposal=fresh['proposal']), fresh)
            self.assert_report(fresh, preview | {'revision': current['revision']})
            self.assertEqual(self.snapshot(), persisted)

    def test_after_from_a_different_valid_proposal_is_refused(self):
        with self.window() as window:
            self.seed_redo(window)
            revision = window('show', profile=PROFILE)['revision']
            preview = self.preview(window, revision, (CAUTION, 0.4))
            other = self.preview(self.bar, revision, (CURIOSITY, 0.6))
            self.assert_report(self.bar('compare', proposal=preview['proposal']), preview)
            forged = preview['proposal'] | {'after': other['proposal']['after']}
            for op in ('compare', 'apply'):
                self.assert_refused(window, 'invalid_intelligence_request', op, forged)
        studio = intelligence_studio.Studio()
        self.addCleanup(studio.close)
        for fields, cause in (({'profile': PROFILE}, 'faltam: revision'),
                              ({'profile': PROFILE, 'revision': revision, 'foo': 1, 'bar': 1}, 'não valem em bind: bar, foo'),
                              ({'foo': 1}, 'faltam: profile, revision; não valem em bind: foo')):
            with self.subTest(cause=cause), self.assertRaises(Invalid) as caught:
                studio.request({'op': 'bind', 'individual': 'herdeiro', **fields})
            detail = caught.exception.detail
            self.assertEqual((detail['code'], detail['field'], detail['cause']),
                             ('invalid_intelligence_request', 'action', cause))


if __name__ == '__main__':
    unittest.main()
