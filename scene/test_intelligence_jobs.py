"""Provas offline de confirmação e reserva dos lotes de inteligência."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
from threading import Event
import unittest
from unittest.mock import patch

from intelligence_baker import Tariff
from intelligence_jobs import Lots
import intelligence_providers as providers
from intelligence_schema import package_path
import intelligence_source as source
from structure import Invalid


class IntelligenceJobsTests(unittest.TestCase):
    route = 'openai'
    output_limit = 64
    valid_output = '{"formato": 1, "edicoes": {"e0": 0.8}}'

    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        (root / 'projeto.json').write_text(json.dumps({'nome': 'Teste', 'planta': 'casa.json'}), encoding='utf-8')
        previous_root = os.environ.get('UMBRA_PROJECT')
        if previous_root is None:
            self.addCleanup(os.environ.pop, 'UMBRA_PROJECT', None)
        else:
            self.addCleanup(os.environ.__setitem__, 'UMBRA_PROJECT', previous_root)
        os.environ['UMBRA_PROJECT'] = str(root)

        profiles, authorizations = source.source_files()
        profiles.parent.mkdir()
        rule = {'acao': 'npc.andar', 'objetivo': 'buscar', 'prioridade': 1,
                'condicoes': ['npc.andando'], 'efeitos': [],
                'fatores': {'cautela': {'peso': 0.5, 'curva': 'linear'}}}
        document = {'formato': source.SOURCE_FORMAT,
                    'perfis': {'comum': {'tracos': {'cautela': 0.2}, 'objetivos': {'buscar': 3},
                                         'regras': {'mover': rule}, 'conhecimento': ['fato.um']}},
                    'individuos': {'um': {'perfil': 'comum', 'ajuste': {}}}}
        grants = {'formato': source.AUTHORIZATION_FORMAT, 'fatos': {'um': ['fato.um']}, 'vozes': {}}
        for path, value in ((profiles, document), (authorizations, grants)):
            path.write_text(json.dumps(value), encoding='utf-8')
        package = package_path()
        package.parent.mkdir()
        package.write_bytes(b'pacote preservado')
        snapshot = {path: path.read_bytes() for path in (profiles, authorizations, package)}
        self.addCleanup(self.assert_files_unchanged, snapshot)

        self.tariff = Tariff(self.route, 'tarifa-teste', 1_000_000, 2_000_000, 4_102_444_800)
        self.reservation = providers.ROUTES[self.route].input_token_ceiling + 2 * self.output_limit
        self.posts = []
        offline = patch.object(providers, '_transport', side_effect=AssertionError('Transporte real proibido'))
        offline.start()
        self.addCleanup(offline.stop)

    def assert_files_unchanged(self, snapshot):
        for path, expected in snapshot.items():
            self.assertEqual(path.read_bytes(), expected, str(path))

    def make_lots(self, *outputs, before_first_reply=None):
        replies = iter(outputs)

        def send(route, body):
            self.posts.append((route, body))
            if before_first_reply is not None and len(self.posts) == 1:
                before_first_reply()
            envelope = {'model': providers.ROUTES[self.route].model, 'status': 'completed',
                        'output': [{'type': 'message', 'role': 'assistant',
                                    'content': [{'type': 'output_text', 'text': next(replies)}]}],
                        'usage': {'input_tokens': 10, 'output_tokens': 8}}
            return 200, json.dumps(envelope).encode('utf-8')

        lots = Lots(tariff=lambda _route: self.tariff, transport=send)
        self.addCleanup(lots.close)
        return lots

    def plan(self, lots, guard=lambda: None, *, ceiling=None):
        options = {'profile': 'comum', 'description': 'Revisar a cautela', 'fields': (('tracos', 'cautela'),),
                   'allowed': {}, 'route': self.route, 'max_attempts': 2, 'max_output_tokens': self.output_limit,
                   'max_cost_microusd': 2 * self.reservation if ceiling is None else ceiling}
        return lots.plan(options, guard)

    def assert_confirmation_refused(self, lots, token):
        with self.assertRaises(Invalid) as raised:
            lots.generate(token)
        self.assertEqual(raised.exception.detail['code'], 'confirmation_invalid')

    def assert_finished(self, lots, plan, *, state, code, attempts):
        status = lots.wait()
        job = status['job']
        self.assertEqual(job['state'], state, job)
        result = job['result']
        self.assertEqual(result['code'], code)
        self.assertEqual(result['ok'], code == 'ok')
        if code != 'ok':
            self.assertNotIn('proposal', result)
        provenance = result['provenance']
        self.assertEqual(provenance['attempts'], attempts)
        self.assertEqual(provenance['reserved_microusd'], attempts * self.reservation)
        self.assertEqual(provenance['ceiling_microusd'], plan['ceiling'])
        self.assertEqual(len(self.posts), attempts)
        self.assert_confirmation_refused(lots, plan['token'])
        for _ in range(2):
            self.assertEqual(lots.poll(), status)
        self.assertEqual(len(self.posts), attempts)
        return result

    @contextmanager
    def active_post(self, guard):
        entered, release = Event(), Event()

        def pause_reply():
            entered.set()
            if not release.wait(5):
                raise TimeoutError('A resposta local não foi liberada')

        # Sem a interrupção, o texto inválido permite uma correção, que seria válida.
        lots = self.make_lots('not JSON', self.valid_output, before_first_reply=pause_reply)
        plan = self.plan(lots, guard)
        try:
            lots.generate(plan['token'])
            self.assertTrue(entered.wait(5), 'O primeiro POST não começou')
            self.assertEqual(lots.poll()['job']['state'], 'running')
            yield lots, plan
        finally:
            release.set()

    def test_plan_reserves_without_post_and_confirmation_is_single_use(self):
        lots = self.make_lots(self.valid_output)
        plan = self.plan(lots)
        self.assertEqual(plan['reservation'], self.reservation)
        self.assertEqual(plan['max_reserved'], 2 * self.reservation)
        self.assertEqual(len(self.posts), 0)
        self.assert_confirmation_refused(lots, 'outro-token')
        self.assertEqual(len(self.posts), 0)

        lots.generate(plan['token'])
        result = self.assert_finished(lots, plan, state='completed', code='ok', attempts=1)
        self.assertEqual(result['proposal']['diff'],
                         [{'field': ['tracos', 'cautela'], 'before': 0.2, 'after': 0.8}])

    def test_cancel_during_post_preserves_reservation_without_correction(self):
        with self.active_post(lambda: None) as (lots, plan):
            lots.cancel()
        self.assert_finished(lots, plan, state='cancelled', code='cancelled', attempts=1)

    def test_stale_guard_during_post_preserves_reservation_without_correction(self):
        stale = Event()
        with self.active_post(lambda: 'source_changed' if stale.is_set() else None) as (lots, plan):
            stale.set()
        self.assert_finished(lots, plan, state='failed', code='source_changed', attempts=1)

    def test_budget_below_first_reservation_blocks_post(self):
        lots = self.make_lots()
        plan = self.plan(lots, ceiling=self.reservation - 1)
        self.assertEqual(plan['max_reserved'], 0)
        lots.generate(plan['token'])
        self.assert_finished(lots, plan, state='failed', code='budget_exhausted', attempts=0)

    def test_residual_budget_below_reservation_blocks_correction(self):
        # O resultado é inválido apesar do uso medido baixo; a reserva não é devolvida.
        lots = self.make_lots('{"formato": 1, "edicoes": {"e0": 3}}', self.valid_output)
        plan = self.plan(lots, ceiling=2 * self.reservation - 1)
        self.assertEqual(plan['max_reserved'], self.reservation)
        lots.generate(plan['token'])
        result = self.assert_finished(lots, plan, state='failed', code='budget_exhausted', attempts=1)
        self.assertEqual(result['provenance']['usage'], [{'input_tokens': 10, 'output_tokens': 8}])


if __name__ == '__main__':
    unittest.main()
