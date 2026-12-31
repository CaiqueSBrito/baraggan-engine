"""Integral de precipitação e vestígios agrupados, sem pacote de mundo ou renderizador."""
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import occurrence
import project
from structure import Invalid
import test_campaign
import test_creature

SOURCES = (*test_campaign.SOURCES[:-1], 'src/world/weather.cpp', 'tests/native/climate_trace_probe.cpp')
MAX_WASH = 1e12 / 60
OVERFLOW_MARKER = 'dose-fora-do-double'


def manifest(ident):
    return test_campaign.occurrence(ident, revisao='rev-sintetica-clima')


class ClimateTraceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.probe = test_creature.compile_probe(Path(folder.name), SOURCES)

    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        root = Path(folder.name)
        (root / 'projeto.json').write_text('{"nome":"Prova de clima","planta":"planta.json"}', encoding='utf-8')
        self.enterContext(mock.patch.dict(os.environ, UMBRA_PROJECT=str(root)))
        self.path = project.BUILD / 'campanha.json'
        self.path.parent.mkdir()

    def run_probe(self, *args):
        return subprocess.run([self.probe, *args], capture_output=True, text=True, encoding='utf-8', timeout=20)

    def write_campaign(self, *manifests, overflow=False):
        payload = json.dumps({'formato': 1, 'mundo': 'mundo.json', 'ocorrencias': manifests}, allow_nan=False)
        if overflow:
            # Token numérico JSON válido: o Python lê infinito e o nativo recusa na leitura.
            payload = payload.replace(json.dumps(OVERFLOW_MARKER), '1e999')
        self.path.write_text(payload, encoding='utf-8')
        return json.loads(payload)['ocorrencias']

    def test_precipitation_dose(self):
        run = self.run_probe('dose')
        self.assertEqual(run.returncode, 0, run.stderr)

    def test_grouped_sources_match_in_manifest_order(self):
        legacy = manifest('z-legado')
        source = legacy['vestigios'][0]
        wet = source | {'id': 'z-marca', 'grupo': 'sinal', 'lavagem': 2}
        dry = source | {'id': 'a-abrigo', 'grupo': 'sinal'}
        loose = source | {'id': 'sozinha'}
        second_wet = wet | {'id': 'rastro', 'lavagem': 2.75}
        long_group = 'g' * 32
        at_limit = wet | {'id': 'limite', 'grupo': long_group, 'lavagem': MAX_WASH}
        other_dry = dry | {'id': 'parede', 'grupo': long_group}
        raw = self.write_campaign(
            legacy,
            manifest('b-lavavel') | {'vestigios': [wet, dry]},
            manifest('c-seca') | {'vestigios': [dry, wet]},
            manifest('a-multiplos') | {'vestigios': [second_wet, loose, dry, wet, at_limit, other_dry]},
        )

        python_rows = []
        for item in raw:
            traces = occurrence.validate(item, expected_id=item['id'])['vestigios']
            for original, trace in zip(item['vestigios'], traces, strict=True):
                self.assertEqual(original.keys() & {'grupo', 'lavagem'}, trace.keys() & {'grupo', 'lavagem'})
                if 'lavagem' in trace:
                    self.assertIs(type(trace['lavagem']), float)
            python_rows.append([[trace['id'], trace.get('grupo'), trace.get('lavagem')] for trace in traces])

        wet_row, dry_row = ['z-marca', 'sinal', 2.0], ['a-abrigo', 'sinal', None]
        self.assertEqual(python_rows, [
            [['v', None, None]],
            [wet_row, dry_row],
            [dry_row, wet_row],
            [['rastro', 'sinal', 2.75], ['sozinha', None, None], dry_row, wet_row,
             ['limite', long_group, MAX_WASH], ['parede', long_group, None]],
        ])
        run = self.run_probe('manifesto', self.path)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(json.loads(run.stdout), python_rows)

    def test_both_readers_reject_invalid_groups_and_doses(self):
        base = manifest('recusa')
        source = base['vestigios'][0]
        dry = source | {'id': 'seca', 'grupo': 'sinal'}
        wet = source | {'grupo': 'sinal', 'lavagem': 2}
        unrelated = dry | {'grupo': 'outro'}
        alternative = 'o grupo precisa de pelo menos uma alternativa não lavável'
        cases = [
            ('grupo vazio', [source | {'grupo': ''}], 'grupo', 'texto inválido', 'texto não pode estar vazio'),
            ('grupo lixo', [source | {'grupo': 'Sinal/?'}], 'grupo', 'grupo de vestígio inválido', 'use de 1 a 32'),
            ('grupo longo', [source | {'grupo': 'g' * 33}], 'grupo', 'grupo de vestígio inválido', 'use de 1 a 32'),
            ('lavagem sem grupo', [source | {'lavagem': 2}, dry], 'lavagem', 'lavagem exige grupo', 'exige grupo'),
            ('sem alternativa', [wet], 'lavagem', alternative, alternative),
            ('múltiplas laváveis', [wet, wet | {'id': 'outra', 'lavagem': 1}, unrelated],
             'lavagem', alternative, alternative),
        ]
        for label, value, native_cause in (
            ('booleano', True, 'esperado um número positivo'),
            ('texto numérico', '2.5', 'esperado um número positivo'),
            ('zero', 0, 'valor deve ser positivo'),
            ('negativo', -1, 'valor deve ser positivo'),
            ('acima do limite', MAX_WASH + 1, 'até 1.e12/60'),
            ('não finito', OVERFLOW_MARKER, None),
        ):
            cases.append((label, [wet | {'lavagem': value}, dry], 'lavagem', 'dose de lavagem inválida', native_cause))

        for label, traces, key, python_cause, native_cause in cases:
            with self.subTest(case=label):
                overflow = native_cause is None
                (raw,) = self.write_campaign(base | {'vestigios': traces}, overflow=overflow)
                field = f'vestigios[0].{key}'
                with self.assertRaises(Invalid) as invalid:
                    occurrence.validate(raw)
                self.assertEqual(invalid.exception.detail['field'], field)
                self.assertIn(python_cause, invalid.exception.detail['cause'])

                run = self.run_probe('manifesto', self.path)
                self.assertNotEqual(run.returncode, 0, run.stdout)
                if overflow:
                    self.assertIn('JSON inválido:', run.stderr)
                    self.assertIn('1e999', run.stderr)
                else:
                    self.assertIn(f'{field}:', run.stderr)
                    self.assertIn(native_cause, run.stderr)


if __name__ == '__main__':
    unittest.main()
