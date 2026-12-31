"""Provas offline das propostas cognitivas revisadas."""
from copy import deepcopy
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import time
import unittest
from unittest.mock import patch

import intelligence_baker as baker
import intelligence_providers as providers
import intelligence_source as source
from structure import Invalid


class IntelligenceBakerTests(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        (self.root / 'projeto.json').write_text(json.dumps({'nome': 'Teste', 'planta': 'casa.json'}), encoding='utf-8')
        environment = patch.dict(os.environ, {'UMBRA_PROJECT': str(self.root)})
        environment.start()
        self.addCleanup(environment.stop)
        rule = {'acao': 'npc.andar', 'objetivo': 'buscar', 'prioridade': 1,
                'condicoes': ['npc.andando'], 'efeitos': [],
                'fatores': {'cautela': {'peso': 0.5, 'curva': 'linear'}}}
        override = deepcopy(rule)
        override['prioridade'] = 5
        self.document = {'formato': source.SOURCE_FORMAT,
                         'perfis': {'comum': {'tracos': {'cautela': 0.2}, 'objetivos': {'buscar': 3},
                                              'regras': {'mover': rule, 'outra': deepcopy(rule)},
                                              'conhecimento': ['fato.um']}},
                         'individuos': {'um': {'perfil': 'comum', 'ajuste': {}},
                                        'dois': {'perfil': 'comum', 'ajuste': {
                                            'tracos': {'cautela': -0.5}, 'regras': {'mover': override},
                                            'conhecimento': []}}}}
        self.grants = {'formato': source.AUTHORIZATION_FORMAT, 'fatos': {'um': ['fato.um']}, 'vozes': {}}
        self.paths = source.source_files()
        self.paths[0].parent.mkdir()
        self.save()
        self.package = self.root / '.umbra' / 'inteligencia.vig'
        self.package.parent.mkdir(exist_ok=True)
        self.package.write_bytes(b'pacote preservado')
        self.initial = tuple(path.read_bytes() for path in self.paths) + (self.package.read_bytes(),)
        self.tariff = baker.Tariff('openai', 'tarifa-teste', 1_000_000, 1_000_000, int(time.time()) + 3600)
        self.calls = []

    def save(self):
        for path, value in zip(self.paths, (self.document, self.grants)):
            path.write_text(json.dumps(value, ensure_ascii=False), encoding='utf-8')

    def prepare(self, *, fields=(('tracos', 'cautela'),), **kwargs):
        options = {'profile': 'comum', 'description': 'Uma orientação de autoria', 'fields': fields,
                   'allowed': {}, 'route': 'openai', 'tariff': self.tariff,
                   'max_cost_microusd': 1_000_000}
        options.update(kwargs)
        return baker.prepare(**options)

    def transport(self, *documents, usage=(10, 8)):
        documents = iter(documents)
        def send(route, body):
            self.calls.append((route, body))
            value = next(documents)
            if isinstance(value, Exception):
                raise value
            text = value if isinstance(value, str) else json.dumps(value)
            envelope = {'model': 'gpt-4.1-mini-2025-04-14', 'status': 'completed',
                        'output': [{'type': 'message', 'role': 'assistant',
                                    'content': [{'type': 'output_text', 'text': text}]}],
                        'usage': dict(zip(('input_tokens', 'output_tokens'), usage))}
            return 200, json.dumps(envelope).encode()
        return send

    def unchanged(self):
        self.assertEqual(tuple(path.read_bytes() for path in self.paths) + (self.package.read_bytes(),), self.initial)

    def test_proposal_diff_and_scope(self):
        plan = self.prepare()
        result = baker.generate(plan, confirmation=plan.confirmation,
                                transport=self.transport({'formato': 1, 'edicoes': {'e0': 0.8}}))
        self.assertTrue(result['ok'])
        proposal = result['proposal']
        self.assertEqual(proposal['diff'], [{'field': ['tracos', 'cautela'], 'before': 0.2, 'after': 0.8}])
        self.assertEqual(proposal['dependents'], ['um'])
        self.assertNotEqual(proposal['after'], proposal['revision'])
        self.assertEqual(proposal['revision'], plan.revision)
        sent = json.dumps(self.calls, ensure_ascii=False, default=str)
        self.assertNotIn('fato.um', sent)
        self.assertNotIn('mover', sent)
        self.assertNotIn('comum', sent)
        self.assertNotIn('Uma orientação de autoria', json.dumps(result['provenance']))
        self.unchanged()

    def test_manual_protection_and_neighbour(self):
        plan = self.prepare(fields=(('regras', 'outra', 'prioridade'),),
                            protected=(('regras', 'mover'),),
                            draft={('regras', 'mover', 'prioridade'): 7})
        result = baker.generate(plan, confirmation=plan.confirmation,
                                transport=self.transport({'formato': 1, 'edicoes': {'e0': 4}}))
        self.assertTrue(result['ok'])
        self.assertEqual(result['proposal']['diff'][0],
                         {'field': ['regras', 'mover', 'prioridade'], 'before': 1, 'after': 7})
        self.assertEqual([item['field'] for item in result['proposal']['diff']],
                         [['regras', 'mover', 'prioridade'], ['regras', 'outra', 'prioridade']])
        self.assertEqual(result['proposal']['dependents'], ['dois', 'um'])
        with self.assertRaises(Invalid):
            self.prepare(fields=(('regras', 'mover', 'prioridade'),), protected=(('regras', 'mover'),))
        calls = len(self.calls)
        with self.assertRaises(Invalid):
            self.prepare(fields=(('regras', 'outra', 'prioridade'),),
                         protected=(('regras', 'mover'),),
                         draft={('regras', 'mover'): deepcopy(self.document['perfis']['comum']['regras']['mover']),
                                ('regras', 'mover', 'prioridade'): 7})
        self.assertEqual(len(self.calls), calls)
        self.unchanged()

    def test_individual_leaf_isolated(self):
        plan = self.prepare(individual='um', fields=(('regras', 'mover', 'prioridade'),))
        result = baker.generate(plan, confirmation=plan.confirmation,
                                transport=self.transport({'formato': 1, 'edicoes': {'e0': 4}}))
        self.assertTrue(result['ok'])
        self.assertEqual(result['proposal']['dependents'], ['um'])
        self.assertEqual(result['proposal']['edits'], [{'field': ['regras', 'mover', 'prioridade'], 'value': 4}])
        self.unchanged()

    def test_current_execution_reaches_the_model_and_returns_without_nulls(self):
        execution = {'alvo': 'lugar/permitido', 'ritmo': 1, 'expressao': None}
        rule = self.document['perfis']['comum']['regras']['outra']
        rule['execucao'] = execution
        self.save()
        allowed = {'acoes': ['npc.andar'], 'objetivos': ['buscar'], 'tracos': ['cautela'], 'alvos': ['lugar/permitido']}
        for field in (('regras', 'outra'), ('regras', 'outra', 'execucao')):
            for conditions, absent in ((['npc.andando'], {'permanencia': None}),
                                       (['npc.andando', 'relogio.entre'], {'horario': None, 'permanencia': None})):
                with self.subTest(field=field, conditions=conditions):
                    whole = len(field) == 2
                    reply = execution | absent | {'ritmo': 2}
                    expected = execution | {'ritmo': 2}
                    if whole:
                        factors = [{'traco': 'cautela', 'peso': 0.5, 'curva': 'linear'}]
                        reply = rule | {'fatores': factors, 'execucao': reply}
                        expected = rule | {'execucao': expected}
                    plan = self.prepare(fields=(field,), allowed=allowed | {'condicoes': conditions})
                    result = baker.generate(plan, confirmation=plan.confirmation,
                                            transport=self.transport({'formato': 1, 'edicoes': {'e0': reply}}))
                    self.assertTrue(result['ok'], result)
                    current = json.loads(self.calls[-1][1]['input'])['fields'][0]['current']
                    self.assertEqual(current['execucao'] if whole else current, execution | absent)
                    self.assertEqual(result['proposal']['edits'], [{'field': list(field), 'value': expected}])

    def test_current_schedule_outside_the_plan_is_omitted_whole(self):
        rule = self.document['perfis']['comum']['regras']['outra']
        rule['condicoes'] = ['relogio.entre']
        rule['execucao'] = {'alvo': 'lugar/permitido', 'ritmo': 1, 'expressao': None,
                            'horario': {'de': '22:00', 'ate': '06:00'}}
        self.save()
        plan = self.prepare(fields=(('regras', 'outra', 'execucao'),), max_attempts=1,
                            allowed={'acoes': ['npc.andar'], 'alvos': ['lugar/permitido']})
        baker.generate(plan, confirmation=plan.confirmation, transport=self.transport('{}'))
        self.assertNotIn('current', json.loads(self.calls[-1][1]['input'])['fields'][0])

    def test_reservation_covers_the_longest_request_of_the_plan(self):
        plan = self.prepare()
        result = baker.generate(plan, confirmation=plan.confirmation,
                                transport=self.transport({'formato': 1, 'edicoes': {'e0': 3}},
                                                         {'formato': 1, 'edicoes': {'e0': 0.4}}))
        self.assertTrue(result['ok'], result)
        first, correction = (len(json.dumps(body, ensure_ascii=False, separators=(',', ':')).encode('utf-8'))
                             for _, body in self.calls)
        self.assertLess(first, correction)
        # A tarifa da prova cobra um microdólar por token; a saída reserva o limite padrão de 1024.
        self.assertEqual(plan.reservation, 2 * correction + 4096 + 1024)
        self.assertGreater(self.prepare(description='Uma orientação de autoria' + ' mais longa' * 50).reservation,
                           plan.reservation)
        self.unchanged()

    def test_reported_usage_above_the_reservation_counts_before_a_retry(self):
        reservation = self.prepare().reservation
        for output in ('not JSON', {'formato': 1, 'edicoes': {'e0': 3}}):
            with self.subTest(output=output):
                self.calls.clear()
                plan = self.prepare(max_cost_microusd=2 * reservation)
                result = baker.generate(plan, confirmation=plan.confirmation,
                                        transport=self.transport(output, {'formato': 1, 'edicoes': {'e0': 0.4}},
                                                                 usage=(reservation, 1)))
                self.assertEqual(result['code'], 'budget_exhausted')
                self.assertEqual(len(self.calls), 1)
                self.assertEqual(result['provenance']['reserved_microusd'], reservation + 1)
                replay = baker.generate(plan, confirmation=plan.confirmation, transport=self.transport())
                self.assertEqual(replay['provenance']['reserved_microusd'], reservation + 1)
        self.unchanged()

    def test_initial_budget_and_retry_budget(self):
        cost = self.prepare().reservation
        plan = self.prepare(max_cost_microusd=cost - 1)
        result = baker.generate(plan, confirmation=plan.confirmation, transport=self.transport())
        self.assertEqual(result['code'], 'budget_exhausted')
        self.assertEqual(len(self.calls), 0)
        plan = self.prepare(max_cost_microusd=cost)
        result = baker.generate(plan, confirmation=plan.confirmation,
                                transport=self.transport({'formato': 1, 'edicoes': {'e0': 3}}))
        self.assertEqual(result['code'], 'budget_exhausted')
        self.assertEqual(result['provenance']['reserved_microusd'], cost)
        self.assertEqual(len(self.calls), 1)
        self.unchanged()

    def test_confirmation_is_unique_per_lot_and_replay_preserves_reservation(self):
        first = self.prepare()
        second = self.prepare()
        self.assertNotEqual(first.confirmation, second.confirmation)
        self.assertEqual((first.profile, first.individual, first.route, first.model),
                         ('comum', None, 'openai', 'gpt-4.1-mini-2025-04-14'))
        self.assertEqual((second.profile, second.individual, second.route, second.model),
                         ('comum', None, 'openai', 'gpt-4.1-mini-2025-04-14'))
        result = baker.generate(first, confirmation=first.confirmation,
                                transport=self.transport({'formato': 1, 'edicoes': {'e0': 0.7}}))
        self.assertTrue(result['ok'])
        self.assertEqual(len(self.calls), 1)
        denied = baker.generate(second, confirmation=first.confirmation, transport=self.transport())
        self.assertEqual(denied['code'], 'confirmation_invalid')
        self.assertEqual(len(self.calls), 1)
        denied = baker.generate(first, confirmation=second.confirmation, transport=self.transport())
        self.assertEqual(denied['code'], 'confirmation_invalid')
        replay = baker.generate(first, confirmation=first.confirmation, transport=self.transport())
        self.assertEqual(replay['code'], 'lot_consumed')
        self.assertEqual(replay['provenance']['reserved_microusd'], result['provenance']['reserved_microusd'])
        self.assertEqual(replay['provenance']['attempts'], result['provenance']['attempts'])
        self.assertEqual(replay['provenance']['usage'], [])
        self.assertEqual(len(self.calls), 1)
        recovered = baker.generate(second, confirmation=second.confirmation,
                                   transport=self.transport({'formato': 1, 'edicoes': {'e0': 0.6}}))
        self.assertTrue(recovered['ok'])
        self.assertEqual(len(self.calls), 2)
        self.unchanged()

    def test_retry_then_recovery_with_new_plan(self):
        plan = self.prepare()
        result = baker.generate(plan, confirmation=plan.confirmation,
                                transport=self.transport({'formato': 1, 'edicoes': {'e0': 3}},
                                                         {'formato': 1, 'edicoes': {'e0': -0.4}}))
        self.assertTrue(result['ok'])
        self.assertEqual(result['provenance']['attempts'], 2)
        self.assertEqual(len(self.calls), 2)
        self.assertEqual(baker.generate(plan, confirmation=plan.confirmation)['code'], 'lot_consumed')
        plan = self.prepare()
        result = baker.generate(plan, confirmation=plan.confirmation,
                                transport=self.transport({'formato': 1, 'edicoes': {'e0': 0.6}}))
        self.assertEqual(result['proposal']['diff'][0]['after'], 0.6)
        self.assertEqual(result['proposal']['dependents'], ['um'])
        self.unchanged()

    def test_invalid_envelope_retries_without_echo(self):
        plan = self.prepare()
        result = baker.generate(plan, confirmation=plan.confirmation,
                                transport=self.transport('not JSON', {'formato': 1, 'edicoes': {'e0': 0.4}}))
        self.assertTrue(result['ok'])
        self.assertEqual(len(self.calls), 2)
        self.assertNotIn('not JSON', json.dumps(self.calls[1], default=str))
        self.assertNotIn('not JSON', json.dumps(result))
        self.unchanged()

    def test_confirmation_and_changed_source_on_error(self):
        plan = self.prepare()
        self.assertEqual(baker.generate(plan, confirmation='errada')['code'], 'confirmation_invalid')
        original = self.paths[0].read_bytes()
        def changed(route, body):
            self.paths[0].write_bytes(original + b' ')
            raise OSError('erro privado')
        result = baker.generate(plan, confirmation=plan.confirmation, transport=changed)
        self.assertEqual(result['code'], 'source_changed')
        self.assertEqual(result['provenance']['attempts'], 1)
        self.paths[0].write_bytes(original)
        self.unchanged()

    def test_ambiguous_transport_does_not_retry(self):
        plan = self.prepare()
        result = baker.generate(plan, confirmation=plan.confirmation,
                                transport=self.transport(OSError('texto privado sintético')))
        self.assertEqual(result['code'], 'provider_transport')
        self.assertEqual(len(self.calls), 1)
        self.assertEqual(result['provenance']['reserved_microusd'], plan.reservation)
        self.assertNotIn('texto privado', json.dumps(result))
        self.unchanged()

    def test_source_changed_during_io(self):
        plan = self.prepare()
        original = self.paths[0].read_bytes()
        def changed(route, body):
            self.paths[0].write_bytes(original + b' ')
            return self.transport({'formato': 1, 'edicoes': {'e0': 0.7}})(route, body)
        result = baker.generate(plan, confirmation=plan.confirmation, transport=changed)
        self.assertEqual(result['code'], 'source_changed')
        self.paths[0].write_bytes(original)
        self.unchanged()

    def test_unallowed_references_and_extra_fields(self):
        examples = [
            ((('regras', 'mover', 'acao'),), {'acoes': ['npc.andar']}, 'npc.falar'),
            ((('regras', 'mover', 'objetivo'),), {'objetivos': ['buscar']}, 'inexistente'),
            ((('conhecimento',),), {'fatos': ['fato.um']}, ['fato.outro']),
            ((('regras', 'mover', 'execucao'),), {'alvos': ['lugar/permitido']},
             {'alvo': 'lugar/negado', 'ritmo': 1, 'expressao': None}),
        ]
        for fields, allowed, value in examples:
            with self.subTest(fields=fields):
                plan = self.prepare(fields=fields, allowed=allowed, max_attempts=1)
                result = baker.generate(plan, confirmation=plan.confirmation,
                                        transport=self.transport({'formato': 1, 'edicoes': {'e0': value}}))
                self.assertEqual(result['code'], 'provider_output_invalid')
        plan = self.prepare(max_attempts=1)
        result = baker.generate(plan, confirmation=plan.confirmation,
                                transport=self.transport({'formato': 1, 'edicoes': {'e0': 0.7, 'e1': 0.2}}))
        self.assertEqual(result['code'], 'provider_output_invalid')
        self.unchanged()


if __name__ == '__main__':
    unittest.main()
