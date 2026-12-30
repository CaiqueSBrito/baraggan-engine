"""CLI de ocorrências (`works occurrence show/update`): token, gravação pelo Desk e recusas."""
from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import district
import editing
import test_legacy_fixture
import occurrence
import occurrence_editing
import occurrence_rules
import project
from test_occurrence_editing import OCORRENCIA, write_rules
import works


SCENE_DIR = Path(__file__).resolve().parent
ENGINE_RUN = SCENE_DIR.parents[0] / 'run'


def setUpModule():
    test_legacy_fixture.use()


class OccurrenceCliTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.source_district = project.DISTRICT.read_bytes()
        self.source_plan = project.PLAN.read_bytes()
        self.source_plantas = project.PLAN.parent / 'plantas'
        self.root = self._prepare_root(Path(temp.name).resolve() / 'cli')
        self.cases = self.root / 'ocorrencias'
        self._patch_occurrence(self.root)
        self.desk = occurrence_editing.Desk(self.cases)
        self.initial = self._draft()
        reply = self.desk.request(dict(op='save', manifest=deepcopy(self.initial), token=None))
        self.assertEqual(reply['saved'], 'prova', reply['problems'])

    def _prepare_root(self, root):
        root.mkdir(parents=True, exist_ok=True)
        (root / 'district.json').write_bytes(self.source_district)
        (root / 'plan.json').write_bytes(self.source_plan)
        shutil.copytree(self.source_plantas, root / 'plantas')
        for source in (self.source_plan, self.source_district):
            for entry in json.loads(source).get('studio', {}).get('imports', {}).values():
                (root / entry['file']).parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(project.PLAN.parent / entry['file'], root / entry['file'])
        (root / 'ocorrencias').mkdir()
        return root

    def _patch_occurrence(self, root):
        patches = []
        for owner, name, value in ((project, 'SCENES', root), (project, 'OCCURRENCES', root / 'ocorrencias'),
                                   (project, 'PLAN', root / 'plan.json'),
                                   (project, 'BUILD', root)):
            patch = mock.patch.object(owner, name, value)
            patch.start()
            patches.append(patch)
            self.addCleanup(patch.stop)
        return patches

    def _draft(self, identifier='prova', casa='B', **fields):
        manifest = deepcopy(occurrence_editing.template([]))
        manifest.update(id=identifier, rotulo='PROVA', titulo='Prova')
        manifest['local'] = dict(bairro='district.json', casa=casa, revisao='')
        manifest['contrato'].update(contratante='Ana', cliente='Reis', endereco='Rua A, 1', pedido='Verifique.')
        manifest['abertura']['olho'] = [24, 1.7, 0]
        manifest['vestigios'] = [dict(id='marca', titulo='Marca', nota='Recente.', posicao=[25, 1, 2], alcance=1.6)]
        manifest.update(fields)
        return manifest

    def test_first_occurrence_of_a_new_project(self):
        create = ['occurrence', 'create', 'primeira', '--titulo', 'T', '--contratante', 'C', '--cliente', 'X',
                  '--endereco', 'E', '--pedido', 'P', '--valor', '100', '--vestigio', 'v|V|nota|1,1,1', '--json']
        eye = ['--olho', '1,1.7,1', '--frente', '0,0,1']
        for template, place in (('casa', dict(planta='plan.json')),
                                ('bairro', dict(bairro='district.json', casa='A', revisao=''))):
            with self.subTest(template=template):
                root = self.root / template
                shutil.copytree(SCENE_DIR.parent / 'templates' / template, root)
                house = ['--casa', 'A'] if template == 'bairro' else []

                def run(*extra):
                    done = subprocess.run([sys.executable, 'works.py', *create, *house, *extra], cwd=SCENE_DIR,
                                          env=dict(os.environ, UMBRA_PROJECT=str(root)), capture_output=True, text=True)
                    return done.returncode, json.loads(done.stdout or done.stderr)

                code, refusal = run()  # Sem a VIG-001 não há abertura para herdar.
                self.assertEqual((code != 0, refusal['error']['field']), (True, 'abertura.olho'))
                code, _ = run(*eye)
                self.assertEqual(code, 0)
                saved = json.loads((root / 'ocorrencias' / 'primeira.json').read_text(encoding='utf-8'))
                self.assertEqual(saved['local'], place)

    def _run_cli(self, argv, stdin_text=None):
        stdout, stderr = io.StringIO(), io.StringIO()
        if stdin_text is None:
            with redirect_stdout(stdout), redirect_stderr(stderr):
                code = works.main(argv)
        else:
            with mock.patch.object(sys, 'stdin', io.StringIO(stdin_text)), \
                    redirect_stdout(stdout), redirect_stderr(stderr):
                code = works.main(argv)
        return code, stdout.getvalue(), stderr.getvalue()

    def _write_temp(self, name, content):
        path = self.root / name
        path.write_text(content, encoding='utf-8')
        return str(path)

    def _snapshot(self):
        return {path: path.read_bytes() for path in sorted(self.cases.iterdir())}

    def _assert_error(self, code, stderr, expected_entity=None, expected_field=None):
        self.assertEqual(code, 1)
        payload = json.loads(stderr)
        error = payload['error']
        for key in ('entity', 'field', 'cause', 'fix'):
            self.assertIsInstance(error.get(key), str)
            self.assertTrue(error[key], f'campo error.{key} vazio: {payload}')
        if expected_entity is not None:
            self.assertEqual(error['entity'], expected_entity)
        if expected_field is not None:
            self.assertEqual(error['field'], expected_field)
        return error

    def test_create_cites_rules_of_the_place(self):
        rest = ['--titulo', 'T', '--contratante', 'C', '--cliente', 'X', '--endereco', 'E', '--pedido', 'P',
                '--valor', '100', '--frente', '0,0,1', '--vestigio', 'v|V|nota|1,1,1', '--json']
        district_place = ['--district', str(self.root / 'district.json'), '--casa', 'B', '--olho', '24,1.7,0']
        for house, scene, place in (('B', 'district.json', district_place),
                                    ('A', 'plan.json', ['--olho', '0,1.7,0'])):
            rules = [f'{house}/regra/{name}' for name in ('trancas', 'chuva')]
            write_rules(self.root / scene, dict.fromkeys(rules, True))
            with self.subTest(scene), mock.patch.object(project, 'district_path', return_value=None):
                before = self._snapshot()
                code, _, stderr = self._run_cli(['occurrence', 'create', f'com-{house.lower()}', *place, *rest,
                                                 '--regra', rules[0], '--regra', f'{house}/regra/perdida'])
                self._assert_error(code, stderr, f'occurrence/com-{house.lower()}', 'regras[1]')
                self.assertEqual(self._snapshot(), before)
                code, _, stderr = self._run_cli(['occurrence', 'create', f'com-{house.lower()}', *place, *rest,
                                                 '--regra', rules[0], '--regra', rules[1]])
                self.assertEqual(code, 0, stderr)
                self.assertEqual(occurrence.load(f'com-{house.lower()}')['regras'], rules + [f'{house}/regra/{name}' for name in OCORRENCIA])
                doc = editing.Document(self.root / scene, neighborhood=scene == 'district.json')
                self.assertEqual(occurrence_rules.notice(occurrence.load(f'com-{house.lower()}'), doc), '')
        code, _, stderr = self._run_cli(['occurrence', 'create', 'sem-regra', *district_place, *rest])
        self.assertEqual(code, 0, stderr)
        self.assertEqual(occurrence.load('sem-regra')['regras'], [f'B/regra/{name}' for name in OCORRENCIA])

    def test_upgrade_adds_the_rules_the_place_lacks_once(self):
        # A cena não tem a regra de disjuntor da casa B, e a ocorrência foi gravada sem a lista de regras.
        write_rules(self.root / 'district.json', {'A/regra/trancas': True})
        manifest_path, scene = self.cases / 'prova.json', self.root / 'district.json'
        stored = json.loads(manifest_path.read_text(encoding='utf-8'))
        stored.pop('regras', None)
        manifest_path.write_text(json.dumps(stored, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')

        code, stdout, stderr = self._run_cli(['occurrence', 'upgrade', 'prova', '--apply', '--json'])
        self.assertEqual(code, 0, stderr)
        cited = json.loads(stdout)['citadas']
        self.assertTrue(cited)
        rules = json.loads(scene.read_text(encoding='utf-8'))['studio']['rules']
        self.assertTrue(all(rules[rule]['auto'] is False for rule in cited))
        self.assertEqual(json.loads(manifest_path.read_text(encoding='utf-8'))['regras'], cited)
        scene_bytes, manifest_bytes = scene.read_bytes(), manifest_path.read_bytes()

        code, stdout, stderr = self._run_cli(['occurrence', 'upgrade', 'prova', '--apply', '--json'])
        self.assertEqual(code, 0, stderr)
        self.assertEqual(json.loads(stdout)['citadas'], [])
        self.assertEqual((scene.read_bytes(), manifest_path.read_bytes()), (scene_bytes, manifest_bytes))

    def test_show_preserves_fields_and_returns_editor_token(self):
        expected_show = occurrence.show('prova')
        listed = next(item for item in self.desk.request(dict(op='list'))['items'] if item['id'] == 'prova')
        with mock.patch.object(occurrence, 'load_file', wraps=occurrence.load_file) as mock_load_file:
            code, stdout, stderr = self._run_cli(['occurrence', 'show', 'prova', '--json'])
        self.assertEqual(code, 0, stderr)
        self.assertEqual(mock_load_file.call_count, 1)
        payload = json.loads(stdout)
        self.assertEqual(payload['token'], listed['token'])
        self.assertEqual({k: v for k, v in payload.items() if k != 'token'}, expected_show)

    def test_update_matches_editor_bytes_supports_stdin_and_preserves_revision(self):
        # Grava uma revisão sintética para provar que ela é preservada quando o local não muda.
        manifest_path = self.cases / 'prova.json'
        stored = json.loads(manifest_path.read_text(encoding='utf-8'))
        stored['local']['revisao'] = 'rev-sintetica-123'
        manifest_path.write_text(json.dumps(stored, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
        initial_bytes = manifest_path.read_bytes()

        code, stdout, stderr = self._run_cli(['occurrence', 'show', 'prova', '--json'])
        self.assertEqual(code, 0, stderr)
        token = json.loads(stdout)['token']

        first = deepcopy(stored)
        first['titulo'] = 'Título atualizado'
        first['contrato']['valor'] = 450
        first_file = self._write_temp('first.json', json.dumps(first, ensure_ascii=False))

        code, stdout, stderr = self._run_cli(
            ['occurrence', 'update', 'prova', '--manifesto', first_file, '--token', token, '--json']
        )
        self.assertEqual(code, 0, stderr)
        reply_first = json.loads(stdout)
        self.assertEqual(reply_first['id'], 'prova')
        self.assertEqual(reply_first['manifesto']['titulo'], 'Título atualizado')
        self.assertEqual(reply_first['manifesto']['contrato']['valor'], 450)
        self.assertEqual(reply_first['manifesto']['local']['revisao'], 'rev-sintetica-123')
        self.assertEqual(reply_first['avisos'], [])
        self.assertTrue(re.fullmatch(r'[0-9a-f]{64}', reply_first['token']))
        cli_first_bytes = manifest_path.read_bytes()

        # Segunda atualização via stdin com o novo token devolvido.
        second = deepcopy(reply_first['manifesto'])
        second['titulo'] = 'Título via stdin'
        second['contrato']['valor'] = 600
        code, stdout, stderr = self._run_cli(
            ['occurrence', 'update', 'prova', '--manifesto', '-', '--token', reply_first['token'], '--json'],
            stdin_text=json.dumps(second, ensure_ascii=False),
        )
        self.assertEqual(code, 0, stderr)
        reply_second = json.loads(stdout)
        self.assertEqual(reply_second['manifesto']['titulo'], 'Título via stdin')
        self.assertEqual(reply_second['manifesto']['contrato']['valor'], 600)
        self.assertEqual(reply_second['manifesto']['local']['revisao'], 'rev-sintetica-123')
        cli_second_bytes = manifest_path.read_bytes()

        # Repete exatamente as mesmas edições usando Desk.request({'op': 'save', ...}) em outra pasta temporária.
        editor_root = self._prepare_root(self.root.parent / 'editor')
        editor_manifest_path = editor_root / 'ocorrencias' / 'prova.json'
        editor_manifest_path.write_bytes(initial_bytes)
        with mock.patch.object(project, 'SCENES', editor_root), \
                mock.patch.object(project, 'OCCURRENCES', editor_root / 'ocorrencias'), \
                mock.patch.object(project, 'PLAN', editor_root / 'plan.json'), \
                mock.patch.object(project, 'BUILD', editor_root):
            editor_desk = occurrence_editing.Desk(editor_root / 'ocorrencias')
            editor_first = editor_desk.request(dict(op='save', manifest=first, token=token))
            self.assertEqual(editor_first['saved'], 'prova', editor_first['problems'])
            self.assertEqual(cli_first_bytes, editor_manifest_path.read_bytes())
            next_token = next(item['token'] for item in editor_first['items'] if item['id'] == 'prova')
            editor_second = editor_desk.request(dict(op='save', manifest=second, token=next_token))
            self.assertEqual(editor_second['saved'], 'prova', editor_second['problems'])
            self.assertEqual(cli_second_bytes, editor_manifest_path.read_bytes())

    def _show_manifest(self):
        code, stdout, stderr = self._run_cli(['occurrence', 'show', 'prova', '--json'])
        self.assertEqual(code, 0, stderr)
        payload = json.loads(stdout)
        return payload['token'], {k: v for k, v in payload.items() if k not in ('arquivos', 'token')}

    def test_stale_token_refused_without_touching_disk(self):
        old_token, manifest = self._show_manifest()

        updated = deepcopy(manifest)
        updated['titulo'] = 'Primeira troca'
        updated_file = self._write_temp('updated.json', json.dumps(updated, ensure_ascii=False))
        code, stdout, stderr = self._run_cli(
            ['occurrence', 'update', 'prova', '--manifesto', updated_file, '--token', old_token, '--json']
        )
        self.assertEqual(code, 0, stderr)
        before = self._snapshot()

        retry = deepcopy(updated)
        retry['titulo'] = 'Segunda troca com token velho'
        retry_file = self._write_temp('retry.json', json.dumps(retry, ensure_ascii=False))
        code, stdout, stderr = self._run_cli(
            ['occurrence', 'update', 'prova', '--manifesto', retry_file, '--token', old_token, '--json']
        )
        self._assert_error(code, stderr, expected_entity='occurrence/prova')
        self.assertEqual(self._snapshot(), before)

    def test_missing_id_and_mismatched_id_refused_without_touching_disk(self):
        token, manifest = self._show_manifest()
        before = self._snapshot()

        missing = deepcopy(manifest)
        missing['id'] = 'nao-existe'
        missing_file = self._write_temp('missing.json', json.dumps(missing, ensure_ascii=False))
        code, stdout, stderr = self._run_cli(
            ['occurrence', 'update', 'nao-existe', '--manifesto', missing_file, '--token', 'abc', '--json']
        )
        self._assert_error(code, stderr, expected_entity='occurrence/nao-existe')
        self.assertEqual(self._snapshot(), before)

        other = deepcopy(manifest)
        other['id'] = 'outro'
        other_file = self._write_temp('other.json', json.dumps(other, ensure_ascii=False))
        code, stdout, stderr = self._run_cli(
            ['occurrence', 'update', 'prova', '--manifesto', other_file, '--token', token, '--json']
        )
        self._assert_error(code, stderr, expected_entity='occurrence/prova', expected_field='id')
        self.assertEqual(self._snapshot(), before)

    def test_invalid_json_file_and_stdin_refused_without_touching_disk(self):
        code, stdout, stderr = self._run_cli(['occurrence', 'show', 'prova', '--json'])
        self.assertEqual(code, 0, stderr)
        token = json.loads(stdout)['token']
        before = self._snapshot()

        broken_file = self._write_temp('broken.json', '{quebrado')
        code, stdout, stderr = self._run_cli(
            ['occurrence', 'update', 'prova', '--manifesto', broken_file, '--token', token, '--json']
        )
        self._assert_error(code, stderr, expected_entity='occurrence/prova', expected_field='manifesto')
        self.assertEqual(self._snapshot(), before)

        code, stdout, stderr = self._run_cli(
            ['occurrence', 'update', 'prova', '--manifesto', '-', '--token', token, '--json'],
            stdin_text='{quebrado',
        )
        self._assert_error(code, stderr, expected_entity='occurrence/prova', expected_field='manifesto')
        self.assertEqual(self._snapshot(), before)

    def test_out_of_range_fields_refused_without_touching_disk(self):
        token, manifest = self._show_manifest()
        before = self._snapshot()

        cases = [
            ('contrato.valor', ('contrato', 'valor'), 0),
            ('contrato.desconto_dano', ('contrato', 'desconto_dano'), 101),
            ('relogio', ('relogio',), 90000),
        ]
        for expected_field, path, value in cases:
            with self.subTest(field=expected_field):
                bad = deepcopy(manifest)
                target = bad
                for key in path[:-1]:
                    target = target[key]
                target[path[-1]] = value
                bad_file = self._write_temp(f'bad_{expected_field.replace(".", "_")}.json',
                                            json.dumps(bad, ensure_ascii=False))
                code, stdout, stderr = self._run_cli(
                    ['occurrence', 'update', 'prova', '--manifesto', bad_file, '--token', token, '--json']
                )
                self._assert_error(code, stderr, expected_entity='occurrence/prova', expected_field=expected_field)
                self.assertEqual(self._snapshot(), before)

    def test_engine_run_show_and_import_without_numpy(self):
        env = dict(os.environ, PYTHONDONTWRITEBYTECODE='1')
        proc = subprocess.run(
            [str(ENGINE_RUN), 'works', 'occurrence', 'show', 'vig-001', '--json'],
            cwd=SCENE_DIR.parents[1], env=env, capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        payload = json.loads(proc.stdout)
        self.assertEqual(payload['id'], 'vig-001')
        self.assertIn('arquivos', payload)
        self.assertIsInstance(payload['token'], str)
        self.assertRegex(payload['token'], r'^[0-9a-f]{64}$')

        import_proc = subprocess.run(
            [sys.executable, '-c', "import sys; sys.modules['numpy'] = None; import works, occurrence_editing"],
            cwd=SCENE_DIR, env=env, capture_output=True, text=True, check=False,
        )
        self.assertEqual(import_proc.returncode, 0, import_proc.stderr)


if __name__ == '__main__':
    unittest.main()
