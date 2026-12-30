"""`campanha.json` como o jogo o lê (occurrence_spec.cpp): casos num mundo só, áreas e recusas.

Compila `campaign_probe.cpp` em pasta temporária, como test_creature.py.
"""
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import test_creature

SOURCES = (*test_creature.SOURCES[:-1], 'src/case/occurrence_spec.cpp', 'tests/native/campaign_probe.cpp')


def occurrence(ident, **place):
    return {
        'formato': 1, 'id': ident, 'rotulo': 'OCORRÊNCIA', 'titulo': ident,
        'contrato': {'contratante': 'A', 'cliente': 'B', 'endereco': 'C', 'pedido': 'D', 'valor': 100,
                     'desconto_dano': 10},
        'relogio': 73800,
        'local': {'bairro': 'mundo.json', 'casa': 'B', 'revisao': 'x'} | place,
        'elenco': '',
        'abertura': {'olho': [10, 1.5, 0], 'frente': [0, 0, 1], 'cabine': False, 'degrau': None, 'aviso': 'E'},
        'kit': {'socorro': 1}, 'deposito': None, 'disjuntor': None, 'vigilia': [],
        'vestigios': [{'id': 'v', 'titulo': 'F', 'nota': 'G', 'posicao': [10, 1, 1], 'alcance': 1}],
    }


class CampaignTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.probe = test_creature.compile_probe(Path(folder.name), SOURCES)

    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / 'campanha.json'

    def load(self, occurrences, points=()):
        self.path.write_text(json.dumps({'formato': 1, 'mundo': 'mundo.json', 'ocorrencias': occurrences}))
        run = subprocess.run([self.probe], input=json.dumps({'arquivo': str(self.path), 'pontos': list(points),
                                                             'alcance': 25}), capture_output=True, text=True)
        if run.returncode:
            raise ValueError(run.stderr.strip())
        return json.loads(run.stdout)

    def test_area_replaces_the_arrival_radius(self):
        first, second = self.load(
            [occurrence('a', area=[100, -5, 120, 5], casas=['VA']), occurrence('b')],
            [[110, 0, 0], [12, 0, 0]])
        self.assertEqual((first['casa'], first['casas']), ('B', ['VA']))
        self.assertEqual(first['cobre'], [True, False])
        self.assertEqual(second['cobre'], [False, True])

    def test_refuses_what_would_be_ambiguous_in_one_world(self):
        for occurrences, cause in (
                ([occurrence('a'), occurrence('a')], 'identificador repetido'),
                ([occurrence('a', area=[5, 0, 1, 2])], 'x0 < x1'),
                ([occurrence('a', casas=['B'])], 'casa repetida')):
            with self.subTest(cause=cause), self.assertRaisesRegex(ValueError, cause):
                self.load(occurrences)


if __name__ == '__main__':
    unittest.main()
