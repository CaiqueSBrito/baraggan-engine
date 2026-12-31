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
import project
from structure import Invalid


PROFILE = 'comum'
CAUTION = ['tracos', 'cautela']
CURIOSITY = ['tracos', 'curiosidade']
ENGINE = Path(__file__).resolve().parents[1]


class IntelligenceAuthoringTests(unittest.TestCase):
    def setUp(self):
        temporary = self.enterContext(TemporaryDirectory())
        self.enterContext(patch.dict(os.environ, UMBRA_PROJECT=temporary))
        root = Path(temporary)
        # Sem vista aberta, os dois adaptadores resolvem o mesmo bairro pelo manifesto.
        (root / 'projeto.json').write_text(json.dumps({'nome': 'Autoria', 'planta': 'plan.json',
                                                      'mundo': 'district.json'}), encoding='utf-8')
        project.SCENES.mkdir()
        plan, district = project.PLAN, project.world_path()
        shutil.copyfile(ENGINE / 'templates' / 'bairro' / 'cenas' / 'plan.json', plan)
        district.write_text('{"format":1,"buildings":[]}', encoding='utf-8')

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
        command = ['profile', 'show'] if op == 'show' else [op]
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
        ceiling = config.input_token_ceiling + 2 * output_limit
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
            plan = studio.request({'op': 'plan', 'profile': PROFILE, 'description': 'Revisar a curiosidade',
                                   'fields': [CURIOSITY], 'draft': [draft], 'allowed': {}, 'route': route,
                                   'max_cost_microusd': ceiling, 'max_attempts': 1,
                                   'max_output_tokens': output_limit})['plan']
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


if __name__ == '__main__':
    unittest.main()
