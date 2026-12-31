"""Provas da fonte manual e do isolamento de concessões."""
from copy import deepcopy
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import blueprint
import intelligence_source as source
from structure import Invalid


class IntelligenceSourceTests(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        (self.root / 'projeto.json').write_text(json.dumps({'nome': 'Teste', 'planta': 'casa.json'}), encoding='utf-8')
        environment = patch.dict(os.environ, {'UMBRA_PROJECT': str(self.root)})
        environment.start()
        self.addCleanup(environment.stop)
        self.rule = {'acao': 'npc.andar', 'objetivo': 'buscar', 'prioridade': 1,
                     'condicoes': ['npc.andando'], 'efeitos': ['npc.expressao'],
                     'fatores': {'cautela': {'peso': 0.5, 'curva': 'linear'}}}
        profile = {'tracos': {'cautela': 0.2}, 'objetivos': {'buscar': 3},
                   'regras': {'mover': deepcopy(self.rule)}, 'conhecimento': ['fato.um']}
        changed_rule = deepcopy(self.rule)
        changed_rule['prioridade'] = 5
        self.document = {'formato': source.SOURCE_FORMAT, 'perfis': {'comum': profile},
                         'individuos': {'um': {'perfil': 'comum', 'ajuste': {}},
                                        'dois': {'perfil': 'comum', 'ajuste': {
                                            'tracos': {'cautela': -0.5},
                                            'regras': {'mover': changed_rule}, 'conhecimento': []}}}}
        self.grants = {'formato': source.AUTHORIZATION_FORMAT, 'fatos': {'um': ['fato.um']}, 'vozes': {}}

    def encoded(self):
        return tuple(json.dumps(item).encode('utf-8') for item in (self.document, self.grants))

    def assert_invalid(self, code=None, entity=None):
        with self.assertRaises(Invalid) as caught:
            source.validate_source(self.encoded())
        if code is not None:
            self.assertEqual(caught.exception.detail['code'], code)
        if entity is not None:
            self.assertEqual(caught.exception.detail['entity'], entity)

    def test_shared_profile_and_individual_authorization_without_writes(self):
        paths = source.source_files()
        self.assertEqual(paths, (self.root / 'inteligencia' / 'perfis.json',
                                 self.root / 'inteligencia' / 'autorizacoes.json'))
        paths[0].parent.mkdir()
        original = self.encoded()
        for path, data in zip(paths, original):
            path.write_bytes(data)
        profiles, individuals = source.validate_source(source.read_source(paths))
        before = deepcopy(profiles['comum'])
        effective = source.effective_profile(profiles['comum'], individuals['dois']['ajuste'])
        self.assertEqual(effective['conhecimento'], [])
        self.assertEqual(effective['tracos']['cautela'], -0.5)
        self.assertEqual(effective['regras']['mover']['prioridade'], 5)
        self.assertEqual(profiles['comum'], before)
        self.assertEqual(individuals['um']['ajuste'], {})
        del self.document['individuos']['dois']['ajuste']['conhecimento']
        self.assert_invalid('knowledge_unauthorized', 'dois')
        self.document['individuos']['dois']['ajuste']['conhecimento'] = ['fato.outro']
        self.assert_invalid('knowledge_unauthorized', 'dois')
        self.assertEqual(tuple(path.read_bytes() for path in paths), original)
        self.assertFalse((self.root / '.umbra').exists())

    def test_native_execution_and_isolated_grants(self):
        subject = 'bairro/npc/morador'
        self.document['individuos'][subject] = self.document['individuos'].pop('um')
        self.grants['fatos'][subject] = self.grants['fatos'].pop('um')
        rule = self.document['perfis']['comum']['regras']['mover']
        rule['execucao'] = {'alvo': 'bairro/lugar/praca', 'ritmo': 1.5, 'expressao': blueprint.moods()[0]}
        speech = deepcopy(rule)
        speech.update(acao='npc.falar', efeitos=[],
                      execucao={'alvo': 'fala.local', 'ritmo': None, 'expressao': None})
        self.document['perfis']['comum']['regras']['falar'] = speech
        profiles, individuals = source.validate_source(self.encoded())
        self.assertEqual(profiles['comum']['regras']['mover']['execucao'], rule['execucao'])
        self.assertEqual(profiles['comum']['regras']['falar']['execucao'], speech['execucao'])
        self.assertIn(subject, individuals)
        del self.document['individuos']['dois']['ajuste']['conhecimento']
        self.assert_invalid('knowledge_unauthorized', 'dois')

    def test_execution_validation_and_versions(self):
        rule = self.document['perfis']['comum']['regras']['mover']
        execution = {'alvo': 'bairro/lugar/praca', 'ritmo': 1, 'expressao': blueprint.moods()[0]}
        rule['execucao'] = execution
        for field, value in (('alvo', 'bairro/../lugar'), ('alvo', 'bairro//lugar'),
                             ('alvo', 'bairro\\lugar'), ('alvo', 'bairro/\x7f'),
                             ('alvo', 'bairro/\ud800'), ('ritmo', 0.24), ('ritmo', 3.01),
                             ('ritmo', True), ('expressao', 'expressao.inexistente')):
            with self.subTest(field=field, value=value):
                previous = execution[field]
                execution[field] = value
                self.assert_invalid()
                execution[field] = previous
        clock, hours = ['npc.andando', 'relogio.entre'], {'de': '22:00', 'ate': '06:00'}
        rule['condicoes'] = clock
        rule['execucao'] = execution | {'horario': hours, 'permanencia': 5}
        source.validate_source(self.encoded())
        speech = {'alvo': 'fala.local', 'ritmo': None, 'expressao': None, 'permanencia': 5}
        for name, changes in (
            ('horário sem condição', {'condicoes': ['npc.andando'], 'execucao': execution | {'horario': hours}}),
            ('condição sem horário', {'condicoes': clock, 'execucao': execution}),
            ('24:00', {'condicoes': clock, 'execucao': execution | {'horario': hours | {'ate': '24:00'}}}),
            ('permanência zero', {'condicoes': ['npc.andando'], 'execucao': execution | {'permanencia': 0}}),
            ('permanência na fala', {'acao': 'npc.falar', 'condicoes': ['npc.andando'], 'efeitos': [],
                                     'execucao': speech}),
        ):
            with self.subTest(timing=name):
                self.document['perfis']['comum']['regras']['mover'] = rule | changes
                self.assert_invalid('invalid_intelligence_source', 'comum')
        self.document['perfis']['comum']['regras']['mover'] = rule
        rule.update(condicoes=['npc.andando'], execucao=execution)
        rule['efeitos'] = []
        self.assert_invalid()
        rule['efeitos'] = ['npc.expressao']
        execution['expressao'] = None
        self.assert_invalid()
        execution['expressao'] = blueprint.moods()[0]
        self.document['formato'] = 1
        self.assert_invalid()
        del rule['execucao']
        source.validate_source(self.encoded())
        self.document['formato'] = source.SOURCE_FORMAT + 1
        self.assert_invalid()
        self.document['formato'] = source.SOURCE_FORMAT
        self.grants['formato'] = source.AUTHORIZATION_FORMAT + 1
        self.assert_invalid()

    def test_perceptive_target_and_individual_voices(self):
        rule = self.document['perfis']['comum']['regras']['mover']
        rule['execucao'] = {'alvo': {'percepcao': 'pedido_ajuda', 'validade': 5},
                            'ritmo': 1, 'expressao': blueprint.moods()[0]}
        self.grants['vozes'] = {'um': ['jogador', 'bairro/npc/voz']}
        profiles, individuals = source.validate_source(self.encoded())
        self.assertEqual(profiles['comum']['regras']['mover']['execucao']['alvo'], rule['execucao']['alvo'])
        self.assertEqual(individuals['um']['vozes'], ['bairro/npc/voz', 'jogador'])
        self.assertEqual(individuals['dois']['vozes'], [])
        self.assertNotIn('vozes', profiles['comum'])
        for version in (1, 2):
            with self.subTest(version=version):
                self.document['formato'] = version
                self.assert_invalid('invalid_intelligence_source')
        self.document['formato'] = 3
        target = rule['execucao']['alvo']
        for invalid in (True, 0, 31):
            with self.subTest(validade=invalid):
                target['validade'] = invalid
                self.assert_invalid('invalid_intelligence_source')
        target['validade'] = 5
        for invalid in ({'percepcao': 'outro', 'validade': 5},
                        {'percepcao': 'pedido_ajuda'}, {'percepcao': 'pedido_ajuda', 'validade': 5, 'extra': 1}):
            with self.subTest(alvo=invalid):
                rule['execucao']['alvo'] = invalid
                self.assert_invalid('invalid_intelligence_source')
        rule['execucao']['alvo'] = target
        for invalid in (['jogador', 'jogador'], ['um'], ['bairro//invalido']):
            with self.subTest(vozes=invalid):
                self.grants['vozes'] = {'um': invalid}
                self.assert_invalid('invalid_intelligence_source')
        self.grants['vozes'] = {'ausente': ['jogador']}
        self.assert_invalid('invalid_intelligence_source', 'autorizacoes.json')
        self.grants = {'formato': 1, 'fatos': {'um': ['fato.um']}}
        _, individuals = source.validate_source(self.encoded())
        self.assertEqual(individuals['um']['vozes'], [])
        self.assertEqual(individuals['dois']['vozes'], [])

    def test_unbound_profile_is_validated(self):
        extra = deepcopy(self.document['perfis']['comum'])
        self.document['perfis']['extra'] = extra
        extra['regras']['mover']['acao'] = 'clima.mudar'
        self.assert_invalid('capability_unavailable', 'extra')
        extra['regras']['mover']['acao'] = 'npc.andar'
        extra['regras']['mover']['objetivo'] = 'ausente'
        self.assert_invalid('invalid_intelligence_source', 'extra')
        extra['regras']['mover']['objetivo'] = 'buscar'
        extra['regras']['mover']['fatores']['ausente'] = {'peso': 0, 'curva': 'linear'}
        self.assert_invalid('invalid_intelligence_source', 'extra')

    def test_invalid_adjustment_and_unbound_grant(self):
        self.document['individuos']['dois']['ajuste']['tracos'] = []
        self.assert_invalid('invalid_intelligence_source', 'dois')
        self.document['individuos']['dois']['ajuste']['tracos'] = {}
        self.grants['fatos']['ausente'] = []
        self.assert_invalid('invalid_intelligence_source', 'autorizacoes.json')

    def test_strict_json_and_numbers(self):
        valid = self.encoded()
        for bad in (b'{"formato":1,"formato":1}', b'{"x":NaN}', b'\xff'):
            with self.subTest(bad=bad), self.assertRaises(Invalid):
                source.validate_source((bad, valid[1]))
        rule = self.document['perfis']['comum']['regras']['mover']
        for value in (True, 32768, -32769, 10 ** 400):
            with self.subTest(value=value):
                rule['prioridade'] = value
                self.assert_invalid('invalid_intelligence_source', 'comum')
        rule['prioridade'] = 1
        self.document['perfis']['comum']['tracos']['cautela'] = True
        self.assert_invalid('invalid_intelligence_source', 'comum')


if __name__ == '__main__':
    unittest.main()
