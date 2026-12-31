"""Provas offline da consulta e do impacto de fontes cognitivas."""
from copy import deepcopy
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import intelligence_source as source
from intelligence_studio import Library, catalog
from structure import Invalid


class IntelligenceStudioTests(unittest.TestCase):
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
                'fatores': {'cautela': {'peso': 0.5, 'curva': 'linear'}},
                'execucao': {'alvo': 'bairro/lugar/praca', 'ritmo': 1, 'expressao': None}}
        speech = deepcopy(rule)
        speech.update(acao='npc.falar', execucao={'alvo': 'fala.local', 'ritmo': None, 'expressao': None})
        perception = deepcopy(rule)
        perception['execucao']['alvo'] = {'percepcao': 'pedido_ajuda', 'validade': 5}
        profile = {'tracos': {'cautela': 0.2}, 'objetivos': {'buscar': 3},
                   'regras': {'mover': rule, 'falar': speech, 'ouvir': perception}, 'conhecimento': []}
        self.document = {'formato': source.SOURCE_FORMAT, 'perfis': {'comum': profile, 'vazio': deepcopy(profile)},
                         'individuos': {'um': {'perfil': 'comum', 'ajuste': {}},
                                        'dois': {'perfil': 'comum', 'ajuste': {'tracos': {'cautela': -0.5}}}}}
        self.grants = {'formato': source.AUTHORIZATION_FORMAT, 'fatos': {}, 'vozes': {}}

    def encoded(self):
        return tuple(json.dumps(item).encode('utf-8') for item in (self.document, self.grants))

    def test_disk_listing_inspection_and_links_without_writes(self):
        paths = source.source_files()
        paths[0].parent.mkdir()
        original = self.encoded()
        for path, data in zip(paths, original):
            path.write_bytes(data)
        library = Library()
        self.assertEqual(library.list_profiles(),
                         [{'id': 'comum', 'individuals': ['dois', 'um'], 'rules': 3, 'incomplete': []},
                          {'id': 'vazio', 'individuals': [], 'rules': 3, 'incomplete': []}])
        shown = library.show_profile('comum', individual='dois')
        self.assertEqual(shown['effective']['tracos']['cautela'], -0.5)
        shown['base']['tracos']['cautela'] = 1
        self.assertEqual(library.show_profile('comum')['base']['tracos']['cautela'], 0.2)
        for profile, individual, code in [('vazio', 'um', 'intelligence_individual_not_bound'),
                                          ('ausente', None, 'intelligence_profile_not_found')]:
            with self.subTest(profile=profile), self.assertRaises(Invalid) as caught:
                library.show_profile(profile, individual=individual)
            self.assertEqual(caught.exception.detail['code'], code)
        refs = library.references('comum', individual='um')
        self.assertIn({'rule': 'ouvir', 'kind': 'perception', 'id': 'pedido_ajuda'}, refs['rules'])
        self.assertEqual(library.missing_links('comum', individual='um', places=set(), lines={'outra.fala'}),
                         [{'rule': 'falar', 'kind': 'line', 'id': 'fala.local'},
                          {'rule': 'mover', 'kind': 'place', 'id': 'bairro/lugar/praca'}])
        self.assertEqual(library.missing_links('comum', individual='um', places={'bairro/lugar/praca'},
                                               lines={'fala.local'}), [])
        self.assertEqual([item['id'] for item in catalog()], sorted(item['id'] for item in catalog()))
        self.assertEqual(tuple(path.read_bytes() for path in paths), original)
        self.assertFalse((self.root / '.umbra').exists())

    def test_individual_line_override_uses_selected_links(self):
        speech = deepcopy(self.document['perfis']['comum']['regras']['falar'])
        speech['execucao']['alvo'] = 'fala.propria'
        self.document['individuos']['dois']['ajuste']['regras'] = {'falar': speech}
        library = Library(self.encoded())
        self.assertEqual(library.missing_links('comum', individual='dois',
                                               places={'bairro/lugar/praca'}, lines={'fala.local'}),
                         [{'rule': 'falar', 'kind': 'line', 'id': 'fala.propria'}])
        self.assertEqual(library.missing_links('comum', individual='um',
                                               places={'bairro/lugar/praca'}, lines={'fala.local'}), [])

    def test_shared_trait_impact_and_masked_override(self):
        before = Library(self.encoded())
        self.document['perfis']['comum']['tracos']['cautela'] = 0.7
        result = before.compare(Library(self.encoded()))
        self.assertEqual(result['affected']['profiles'], ['comum'])
        self.assertEqual(result['affected']['individuals'], ['um'])
        self.assertEqual(result['affected']['rules'], [{'individual': 'um', 'rule': name}
                                                        for name in ('falar', 'mover', 'ouvir')])
        self.assertEqual(result['regenerate'], ['inteligencia'])
        self.assertEqual(result['diff'][0]['field'], ['perfis.json', 'perfis', 'comum', 'tracos', 'cautela'])

    def test_unbound_profile_and_unused_grant_do_not_rebuild(self):
        before = Library(self.encoded())
        self.document['perfis']['vazio']['tracos']['cautela'] = 0.7
        self.grants['fatos']['um'] = ['fato.nao_usado']
        result = before.compare(Library(self.encoded()))
        self.assertEqual(result['affected'], {'profiles': ['vazio'], 'individuals': [], 'rules': []})
        self.assertEqual(result['regenerate'], [])
        formatted = tuple(json.dumps(item, indent=2, sort_keys=True).encode('utf-8')
                          for item in (self.document, self.grants))
        result = Library(self.encoded()).compare(Library(formatted))
        self.assertEqual(result, {'diff': [], 'affected': {'profiles': [], 'individuals': [], 'rules': []},
                                  'regenerate': []})

    def test_voice_and_numeric_revision_impact(self):
        before = Library(self.encoded())
        self.grants['vozes']['um'] = ['jogador']
        result = before.compare(Library(self.encoded()))
        self.assertEqual(result['affected']['individuals'], ['um'])
        self.assertEqual(result['affected']['rules'], [{'individual': 'um', 'rule': 'ouvir'}])
        self.assertEqual(result['regenerate'], ['inteligencia'])
        self.grants['vozes'].clear()
        self.document['perfis']['comum']['tracos']['cautela'] = 0
        zero = Library(self.encoded())
        self.document['perfis']['comum']['tracos']['cautela'] = -0.0
        result = zero.compare(Library(self.encoded()))
        self.assertEqual(result['affected']['individuals'], ['um'])
        self.assertEqual(result['regenerate'], ['inteligencia'])
        negative_zero = Library(self.encoded())
        self.document['perfis']['comum']['tracos']['cautela'] = 0.0
        self.assertEqual(negative_zero.compare(Library(self.encoded()))['affected']['individuals'], ['um'])


if __name__ == '__main__':
    unittest.main()
