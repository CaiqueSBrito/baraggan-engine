"""Contrato público do manual offline, sem carregar a engine."""

import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest


CLI = Path(__file__).resolve().with_name('tutorials.py')
BLUEPRINTS = CLI.parents[1] / 'blueprints'


class TutorialTests(unittest.TestCase):
    def invoke(self, *args, cwd=None, script=CLI):
        return subprocess.run([sys.executable, str(script), *args], cwd=cwd,
                              capture_output=True, encoding='utf-8', check=False)

    def success(self, *args, **kwargs):
        run = self.invoke(*args, **kwargs)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(run.stderr, '')
        return run.stdout

    def error(self, code, message, *args, **kwargs):
        run = self.invoke(*args, **kwargs)
        self.assertEqual(run.returncode, code, run.stderr)
        self.assertEqual(run.stdout, '')
        self.assertIn(message, run.stderr)
        self.assertNotIn('Traceback', run.stderr)

    def test_catalog_and_library_coverage(self):
        catalog = json.loads(self.success('--json'))
        ids = [entry['id'] for entry in catalog]
        self.assertEqual(ids[0], 'primeiros-passos')
        self.assertEqual(len(ids), len(set(ids)))
        for entry in catalog:
            with self.subTest(id=entry['id']):
                self.assertEqual(set(entry), {'id', 'group', 'title', 'steps', 'result', 'commands'})
                self.assertIsNotNone(re.fullmatch(r'[a-z0-9]+(?:-[a-z0-9]+)*', entry['id']))
                for field in ('group', 'title', 'result'):
                    self.assertIsInstance(entry[field], str)
                    self.assertTrue(entry[field].strip())
                self.assertIsInstance(entry['steps'], list)
                self.assertTrue(entry['steps'])
                for step in entry['steps']:
                    self.assertIsInstance(step, str)
                    self.assertTrue(step.strip())
                self.assertIsInstance(entry['commands'], list)
                for command in entry['commands']:
                    self.assertIsInstance(command, str)
                    self.assertTrue(command.startswith('./engine/run '))
                    self.assertTrue(command.removeprefix('./engine/run ').strip())
        sets_path = BLUEPRINTS / 'conjuntos.json'
        sets = json.loads(sets_path.read_text(encoding='utf-8'))
        ready_ids = {json.loads(path.read_text(encoding='utf-8'))['id']
                     for path in BLUEPRINTS.glob('*.json') if path != sets_path}
        self.assertEqual((ready_ids | {f'conjunto-{key}' for key in sets}) - set(ids), set())

    def test_human_index_and_detail(self):
        detail = json.loads(self.success('primeiros-passos', '--json'))
        catalog = json.loads(self.success('--json'))
        self.assertEqual(detail, catalog[0])
        index = self.success()
        for entry in catalog:
            self.assertIn(entry['group'], index)
            self.assertIn(f"{entry['id']} — {entry['title']}", index)
        self.assertIn('--search', index)
        page = self.success('primeiros-passos')
        self.assertIn(detail['title'], page)
        self.assertIn(detail['group'], page)
        for number, step in enumerate(detail['steps'], 1):
            self.assertIn(f'{number}. {step}\n', page)
        self.assertIn('Pagamento recebido: 500', page)
        for command in detail['commands']:
            self.assertIn(command, page)

    def test_accent_case_and_distributed_terms_keep_catalog_order(self):
        catalog = json.loads(self.success('--json'))
        by_id = {entry['id']: entry for entry in catalog}
        raw = self.success('--json', '--search', '  PaGaMéNTO   RECÉBIDO  prImeIros-passos ')
        self.assertIn('Ocorrência', raw)
        self.assertEqual(json.loads(raw), [by_id['primeiros-passos']])
        raw = self.success('--json', '--search', 'camera VIGILANCIA')
        matches = json.loads(raw)
        self.assertIn(by_id['camera-de-vigilancia'], matches)
        self.assertGreater(len(matches), 1)
        self.assertEqual(matches, [entry for entry in catalog if entry in matches])
        self.assertIn('camera-de-vigilancia — Câmera de vigilância',
                      self.success('--search', 'camera VIGILANCIA'))

    def test_match_in_command_and_empty_search_results(self):
        with tempfile.TemporaryDirectory() as directory:
            script = Path(shutil.copy(CLI, directory))
            entry = dict(id='item', group='Ações', title='Consulta', steps=['Abra a cena.'],
                         result='A cena aparece.', commands=['./engine/run project show'])
            script.with_name('tutorials.json').write_text(json.dumps([entry]), encoding='utf-8')
            self.assertEqual(json.loads(self.success('--search', 'ACOES show', '--json', script=script)), [entry])
        self.assertEqual(json.loads(self.success('--search', 'zz-manual-sem-correspondencia-zz', '--json')), [])
        self.assertIn('Nenhuma tarefa', self.success('--search', 'zz-manual-sem-correspondencia-zz'))

    def test_errors_and_exact_id(self):
        self.error(1, 'ID de tutorial desconhecido', 'Primeiros-passos', '--json')
        self.error(1, 'ID de tutorial desconhecido', 'id-inexistente')
        self.error(2, 'não os dois', 'primeiros-passos', '--search', 'casa')
        self.error(2, 'texto não vazio', '--search', ' \t ', '--json')
        self.error(2, 'Argumentos inválidos', '--search')
        self.error(2, 'Argumentos inválidos', '--opcao-inexistente')

    def test_catalog_is_relative_to_script_not_cwd(self):
        with tempfile.TemporaryDirectory() as directory:
            Path(directory, 'tutorials.json').write_text('[]', encoding='utf-8')
            entry = json.loads(self.success('primeiros-passos', '--json', cwd=directory))
            self.assertEqual(entry['id'], 'primeiros-passos')

    def test_help_without_catalog_and_catalog_errors(self):
        with tempfile.TemporaryDirectory() as directory:
            script = Path(shutil.copy(CLI, directory))
            for option in ('-h', '--help'):
                usage = self.success(option, script=script)
                self.assertIn('opções:', usage)
                self.assertIn('--search TEXTO', usage)
            self.error(1, 'catálogo do manual', '--json', script=script)
            neighbor = script.with_name('tutorials.json')
            for payload in (b'\xff', b'{'):
                with self.subTest(payload=payload):
                    neighbor.write_bytes(payload)
                    self.error(1, 'catálogo do manual', 'primeiros-passos', script=script)


if __name__ == '__main__':
    unittest.main()
