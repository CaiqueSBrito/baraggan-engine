"""Provas isoladas do catálogo e da fronteira de conhecimento."""
from copy import deepcopy
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import blueprint
import intelligence_schema as schema
from intelligence_validation import validate_references
from structure import Invalid


class IntelligenceContractsTests(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        (self.root / 'projeto.json').write_text(json.dumps({'nome': 'Teste', 'planta': 'casa.json'}), encoding='utf-8')
        environment = patch.dict(os.environ, {'UMBRA_PROJECT': str(self.root)})
        environment.start()
        self.addCleanup(environment.stop)

    def test_paths_are_separate_and_do_not_create_directories(self):
        source = schema.source_directory()
        package = schema.package_path()
        self.assertEqual(source, self.root / 'inteligencia')
        self.assertEqual(package, self.root / '.umbra' / 'inteligencia.vig')
        self.assertNotEqual(source, package.parent)
        self.assertFalse(source.exists())
        self.assertFalse(package.parent.exists())

    def test_validation_refuses_without_mutation(self):
        source = schema.source_directory() / 'aprovada.json'
        package = schema.package_path()
        source.parent.mkdir()
        package.parent.mkdir()
        source_bytes = b'{"aprovada": true}\n'
        package_bytes = b'pacote anterior\x00'
        source.write_bytes(source_bytes)
        package.write_bytes(package_bytes)
        valid = {'formato': 1, 'acoes': ['npc.andar'], 'condicoes': ['npc.andando'],
                 'efeitos': ['npc.expressao'], 'conhecimento': ['fato.percebido']}
        authorized = {'individuo.um': {'fato.percebido'}, 'individuo.dois': set()}
        validate_references(valid, subject_id='individuo.um', authorized_facts=authorized)
        self.assertIn('veiculo.embarcar', blueprint.catalog())
        self.assertIn('clima.mudar', blueprint.catalog())

        cases = [
            ('individuo.um', valid | {'acoes': ['npc.chamar_ajuda']}, 'capability_unavailable', 'acoes[0]'),
            ('individuo.um', valid | {'acoes': ['veiculo.embarcar']}, 'capability_unavailable', 'acoes[0]'),
            ('individuo.um', valid | {'acoes': ['clima.mudar']}, 'capability_unavailable', 'acoes[0]'),
            ('individuo.um', valid | {'efeitos': ['npc.andar']}, 'capability_wrong_category', 'efeitos[0]'),
            ('individuo.dois', deepcopy(valid), 'knowledge_unauthorized', 'conhecimento[0]'),
            ('individuo.um', valid | {'conhecimento': ['fato.inexistente']}, 'knowledge_unauthorized', 'conhecimento[0]'),
            ('individuo.um', valid | {'authorized_facts': authorized}, 'invalid_intelligence_references', 'referencias'),
            ('individuo.um', valid | {'formato': True}, 'invalid_intelligence_format', 'referencias'),
            ('individuo.um', valid | {'formato': 2}, 'invalid_intelligence_format', 'referencias'),
            ('individuo.um', valid | {'condicoes': 'npc.andando'}, 'invalid_intelligence_references', 'condicoes'),
            ('individuo.um', valid | {'acoes': ['invalido/'],}, 'invalid_value', 'acoes[0]'),
            ('individuo.um', {}, 'invalid_intelligence_references', 'referencias'),
            ('individuo.um', [], 'invalid_intelligence_references', 'referencias'),
        ]
        for subject, proposal, code, field in cases:
            with self.subTest(subject=subject, proposal=proposal):
                before = deepcopy(proposal)
                with self.assertRaises(Invalid) as caught:
                    validate_references(proposal, subject_id=subject, authorized_facts=authorized)
                detail = caught.exception.detail
                self.assertEqual((detail['code'], detail['entity'], detail['field']), (code, subject, field))
                self.assertTrue(detail['fix'])
                self.assertEqual(proposal, before)
                self.assertEqual(source.read_bytes(), source_bytes)
                self.assertEqual(package.read_bytes(), package_bytes)
        validate_references(valid, subject_id='individuo.um', authorized_facts=authorized)

    def test_catalog_is_restricted_immutable_and_checks_native_bindings(self):
        catalog = schema.catalog()
        self.assertEqual(set(catalog), {'npc.andar', 'npc.falar', 'npc.andando', 'pessoa.estado',
                                        'relogio.entre', 'npc.expressao', 'animacao.parametro'})
        with self.assertRaises(TypeError):
            catalog['extra'] = catalog['npc.andar']
        native = blueprint.catalog()
        for replacement in (None, native['npc.andar'] | {'kind': 'value'}):
            with self.subTest(replacement=replacement):
                broken = dict(native)
                if replacement is None:
                    del broken['npc.andar']
                else:
                    broken['npc.andar'] = replacement
                schema.catalog.cache_clear()
                self.addCleanup(schema.catalog.cache_clear)
                with patch.object(blueprint, 'catalog', return_value=broken):
                    with self.assertRaises(Invalid) as caught:
                        schema.catalog()
                self.assertEqual((caught.exception.detail['code'], caught.exception.detail['entity'],
                                  caught.exception.detail['field']),
                                 ('native_binding_invalid', 'npc.andar', 'catalogo'))
        self.assertEqual(set(schema.catalog()), set(catalog))


if __name__ == '__main__':
    unittest.main()
