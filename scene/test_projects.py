"""Testes do módulo de projetos, modelos, cadastro, protocolo e terminal."""
from datetime import datetime, timedelta, timezone
import io
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest import mock

import dev
import editing
import projects
from structure import Invalid
import studio

REPO_ROOT = Path(__file__).resolve().parents[2]
SCENE_DIR = Path(__file__).resolve().parent
EMPTY_PLAN = REPO_ROOT / 'projeto' / 'cenas' / 'plantas' / 'vazia.json'
FORBIDDEN_TERMS = ('VIGÍLIA', 'Venn', 'Daren', 'Mara', 'Lia', 'Nilo', 'Bane')


def _assert_invalid(test_case, callable_obj, *args, expected_field=None, **kwargs):
    with test_case.assertRaises(Invalid) as caught:
        callable_obj(*args, **kwargs)
    detail = caught.exception.detail
    test_case.assertIn('field', detail)
    test_case.assertIn('cause', detail)
    test_case.assertIn('fix', detail)
    test_case.assertTrue(detail['cause'])
    test_case.assertTrue(detail['fix'])
    if expected_field is not None:
        test_case.assertEqual(detail['field'], expected_field)
    return detail


def _send_and_recv(sock, reader, payload):
    sock.sendall((json.dumps(payload, ensure_ascii=False) + '\n').encode('utf-8'))
    line = reader.readline()
    assert line, 'servidor fechou o socket inesperadamente'
    return json.loads(line)


class ProjectsTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.config_home = self.root / 'config'
        self.env_patch = mock.patch.dict(os.environ, {'XDG_CONFIG_HOME': str(self.config_home)})
        self.env_patch.start()

    def tearDown(self):
        self.env_patch.stop()
        self.tmp.cleanup()

    def _config_file(self):
        return self.config_home / 'vigilia' / 'projetos.json'

    def _run_dev(self, *argv):
        out = io.StringIO()
        err = io.StringIO()
        with mock.patch.object(sys, 'argv', ['dev.py', *argv]), \
                mock.patch.object(sys, 'stdout', out), \
                mock.patch.object(sys, 'stderr', err):
            code = dev.main()
        return code, out.getvalue(), err.getvalue()

    def test_templates_and_creation(self):
        templates = projects.list_templates()
        self.assertEqual([t['id'] for t in templates], ['casa', 'bairro', 'exemplo'])
        for tpl in templates:
            self.assertTrue(tpl['capa'])
            self.assertTrue(Path(tpl['capa']).is_file())
            self.assertEqual(Path(tpl['capa']).read_bytes()[:8], b'\x89PNG\r\n\x1a\n')

        empty_bytes = EMPTY_PLAN.read_bytes()
        for tpl_id, expect_district in (('casa', False), ('bairro', True), ('exemplo', False)):
            with self.subTest(template=tpl_id):
                nome = f'Meu {tpl_id}'
                dest = self.root / nome
                desc = projects.create(nome, self.root, tpl_id)
                self.assertEqual(desc['formato'], 1)
                self.assertEqual(desc['nome'], nome)
                self.assertEqual(desc['descricao'], '')
                self.assertEqual(desc['pasta'], str(dest.resolve()))
                self.assertEqual(desc['planta'], 'plan.json')
                self.assertEqual(desc['bairro'] is not None, expect_district)
                self.assertFalse((dest / 'capa.png').exists())

                self.assertEqual((dest / '.gitignore').read_text(encoding='utf-8').splitlines(), ['.umbra/', 'exportado/'])
                self.assertEqual((dest / 'cenas' / 'plan.json').read_bytes(),
                                 (projects.TEMPLATES / tpl_id / 'cenas' / 'plan.json').read_bytes())
                self.assertEqual((dest / 'cenas' / 'plantas' / 'vazia.json').read_bytes(), empty_bytes)
                for dirname in ('ocorrencias', 'criaturas', 'modelos', 'vozes'):
                    folder = dest / dirname
                    self.assertTrue(folder.is_dir())
                    self.assertEqual(list(folder.iterdir()), [])

                manifest = json.loads((dest / 'projeto.json').read_text(encoding='utf-8'))
                self.assertEqual(manifest['formato'], 1)
                self.assertEqual(manifest['nome'], nome)

                plan = json.loads((dest / 'cenas' / 'plan.json').read_text(encoding='utf-8'))
                cited = {Path(item['file']).name for item in plan.get('studio', {}).get('imports', {}).values()}
                self.assertEqual(cited, {p.name for p in dest.rglob('*.glb')})
                self.assertEqual(bool(cited), tpl_id == 'exemplo')

                for file_path in dest.rglob('*'):
                    if file_path.is_file() and file_path.suffix != '.glb':
                        content = file_path.read_text(encoding='utf-8')
                        self.assertNotIn('/home/', content)
                        for term in FORBIDDEN_TERMS:
                            self.assertNotIn(term, content, f'{term} encontrado em {file_path}')

                for tpl_file in (projects.TEMPLATES / tpl_id).rglob('*'):
                    if tpl_file.is_file() and tpl_file.suffix not in ('.png', '.glb'):
                        content = tpl_file.read_text(encoding='utf-8')
                        for term in FORBIDDEN_TERMS:
                            self.assertNotIn(term, content, f'{term} encontrado em {tpl_file}')

                if expect_district:
                    doc = editing.Document(dest / 'cenas' / 'district.json', True)
                else:
                    doc = editing.Document(dest / 'cenas' / 'plan.json', False)
                studio.validate(doc, studio.contents(doc.data))

        # Nome com espaços nas pontas remove os espaços ao montar a pasta.
        trimmed = projects.create('  Casa Nova  ', self.root, 'casa')
        self.assertEqual(trimmed['pasta'], str((self.root / 'Casa Nova').resolve()))
        self.assertEqual(trimmed['nome'], 'Casa Nova')

        # Capa em .umbra/capa.png e contagens (sem contar cenas/plantas/vazia.json).
        proj = self.root / 'Meu casa'
        cover = proj / '.umbra' / 'capa.png'
        cover.parent.mkdir(parents=True, exist_ok=True)
        cover.write_bytes(b'\x89PNG\r\n\x1a\n')
        (proj / 'cenas' / 'extra_casa.json').write_text('{"rooms": {}}', encoding='utf-8')
        (proj / 'cenas' / 'extra_bairro.json').write_text('{"buildings": []}', encoding='utf-8')
        (proj / 'cenas' / 'ignorado.json').write_text('{"outro": 1}', encoding='utf-8')
        (proj / 'ocorrencias' / 'oc1.json').write_text('{}', encoding='utf-8')
        (proj / 'ocorrencias' / 'oc2.json').write_text('{}', encoding='utf-8')
        (proj / 'ocorrencias' / 'notas.txt').write_text('ignorar', encoding='utf-8')

        desc = projects.describe(proj)
        self.assertEqual(desc['capa'], str(cover.resolve()))
        self.assertEqual(desc['casas'], 2)
        self.assertEqual(desc['bairros'], 1)
        self.assertEqual(desc['ocorrencias'], 2)

    def test_existing_repo_project_and_empty_target_dir(self):
        repo_desc = projects.describe(REPO_ROOT / 'projeto')
        self.assertEqual(repo_desc['formato'], 1)
        self.assertEqual(repo_desc['planta'], 'plan.json')

        empty_dir = self.root / 'Vazia Ok'
        empty_dir.mkdir()
        desc = projects.create('Vazia Ok', self.root, 'casa')
        self.assertEqual(desc['nome'], 'Vazia Ok')
        self.assertEqual(desc['pasta'], str(empty_dir.resolve()))
        self.assertTrue((empty_dir / 'projeto.json').is_file())

    def test_refusals(self):
        for bad_name in ('', '   ', 'a/b', 'a\\b', '.', '..'):
            with self.subTest(bad_name=bad_name):
                _assert_invalid(
                    self, projects.create, bad_name, self.root / 'bad-name', 'casa',
                    expected_field='nome',
                )

        base_non_empty = self.root / 'base-nao-vazia'
        non_empty = base_non_empty / 'Teste'
        non_empty.mkdir(parents=True)
        existing_file = non_empty / 'arquivo.txt'
        existing_file.write_text('oi', encoding='utf-8')
        _assert_invalid(self, projects.create, 'Teste', base_non_empty, 'casa', expected_field='pasta')
        self.assertEqual(existing_file.read_text(encoding='utf-8'), 'oi')

        base_target_file = self.root / 'base-alvo-arquivo'
        base_target_file.mkdir()
        (base_target_file / 'Teste').write_text('x', encoding='utf-8')
        _assert_invalid(self, projects.create, 'Teste', base_target_file, 'casa', expected_field='pasta')

        base_as_file = self.root / 'base-arquivo'
        base_as_file.write_text('x', encoding='utf-8')
        _assert_invalid(self, projects.create, 'Teste', base_as_file, 'casa', expected_field='pasta')

        _assert_invalid(
            self, projects.create, 'Teste', self.root / 'tpl-ruim', 'inexistente',
            expected_field='modelo',
        )

        if os.geteuid() != 0:
            readonly_parent = self.root / 'somente-leitura'
            readonly_parent.mkdir()
            readonly_parent.chmod(0o555)
            try:
                _assert_invalid(
                    self, projects.create, 'Teste', readonly_parent, 'casa',
                    expected_field='pasta',
                )
            finally:
                readonly_parent.chmod(0o755)

        # describe()
        _assert_invalid(self, projects.describe, self.root / 'nao-existe', expected_field='pasta')

        no_manifest = self.root / 'sem-manifesto'
        no_manifest.mkdir()
        _assert_invalid(self, projects.describe, no_manifest, expected_field='projeto.json')

        def make_bad_project(slug, manifest_text, create_plan=True):
            folder = self.root / slug
            (folder / 'cenas').mkdir(parents=True, exist_ok=True)
            (folder / 'projeto.json').write_text(manifest_text, encoding='utf-8')
            if create_plan:
                (folder / 'cenas' / 'plan.json').write_text('{"rooms": {}}', encoding='utf-8')
            return folder

        bad_json = make_bad_project('json-quebrado', '{invalido')
        _assert_invalid(self, projects.describe, bad_json, expected_field='projeto.json')

        newer = make_bad_project('fmt-2', json.dumps({'formato': 2, 'nome': 'X', 'planta': 'plan.json'}))
        detail = _assert_invalid(self, projects.describe, newer, expected_field='formato')
        self.assertIn('atualize a engine', f"{detail['cause']} {detail['fix']}".lower())

        fmt_zero = make_bad_project('fmt-0', json.dumps({'formato': 0, 'nome': 'X', 'planta': 'plan.json'}))
        _assert_invalid(self, projects.describe, fmt_zero, expected_field='formato')

        fmt_bool = make_bad_project('fmt-bool', json.dumps({'formato': True, 'nome': 'X', 'planta': 'plan.json'}))
        _assert_invalid(self, projects.describe, fmt_bool, expected_field='formato')

        no_plan = make_bad_project(
            'sem-planta', json.dumps({'formato': 1, 'nome': 'X', 'planta': 'sumida.json'}),
            create_plan=False,
        )
        _assert_invalid(self, projects.describe, no_plan, expected_field='planta')

        escape_plan = make_bad_project(
            'planta-fora', json.dumps({'formato': 1, 'nome': 'X', 'planta': '../projeto.json'}),
        )
        _assert_invalid(self, projects.describe, escape_plan, expected_field='planta')

        bad_district = make_bad_project(
            'bairro-sumido',
            json.dumps({'formato': 1, 'nome': 'X', 'planta': 'plan.json', 'bairro': 'nao.json'}),
        )
        _assert_invalid(self, projects.describe, bad_district, expected_field='bairro')

        unknown_field = make_bad_project(
            'campo-desconhecido',
            json.dumps({'formato': 1, 'nome': 'X', 'planta': 'plan.json', 'extra': 123}),
        )
        _assert_invalid(self, projects.describe, unknown_field, expected_field='extra')

        without_district = make_bad_project(
            'sem-bairro',
            json.dumps({'formato': 1, 'nome': 'Sem Bairro', 'planta': 'plan.json'}),
        )
        self.assertIsNone(projects.describe(without_district)['bairro'])

    def test_create_is_atomic_on_failure(self):
        parent = self.root / 'atomico'
        parent.mkdir()
        target = parent / 'Atomico'
        real_describe = projects.describe
        calls = 0

        def failing_describe(path):
            nonlocal calls
            calls += 1
            if calls == 2:
                raise RuntimeError('falha simulada no meio da criação')
            return real_describe(path)

        with mock.patch.object(projects, 'describe', side_effect=failing_describe):
            with self.assertRaises(RuntimeError):
                projects.create('Atomico', parent, 'casa')

        self.assertFalse(target.exists())
        self.assertEqual(list(parent.glob('.Atomico.tmp-*')), [])
        self.assertEqual(list(parent.iterdir()), [])
        self.assertFalse(self._config_file().exists())

    def test_missing_invalid_locate_and_merge(self):
        proj_a = self.root / 'Projeto A'
        moved_a = self.root / 'proj-a-movido'
        projects.create('Projeto A', self.root, 'casa', register=True, opened=True)
        projects.set_favorite(proj_a, True)

        state_before = projects.list_state()
        original_opened = state_before['projetos'][0]['ultima_abertura']
        self.assertIsNotNone(original_opened)

        shutil.move(str(proj_a), str(moved_a))
        state_missing = projects.list_state()
        self.assertEqual(len(state_missing['projetos']), 1)
        item = state_missing['projetos'][0]
        self.assertEqual(item['estado'], 'sumido')
        self.assertTrue(item['motivo'])
        _assert_invalid(self, projects.open_project, item['id'])

        # Corrompe projeto.json no local movido e verifica estado inválido.
        manifest_path = moved_a / 'projeto.json'
        good_manifest = manifest_path.read_text(encoding='utf-8')
        manifest_path.write_text('{corrompido', encoding='utf-8')

        # Projeto B registrado e depois corrompido.
        proj_b = self.root / 'Projeto B'
        projects.create('Projeto B', self.root, 'casa', register=True, opened=False)
        (proj_b / 'projeto.json').write_text('{ruim', encoding='utf-8')
        state_invalid = projects.list_state()
        by_id = {p['id']: p for p in state_invalid['projetos']}
        self.assertEqual(by_id[str(proj_b.resolve())]['estado'], 'invalido')
        self.assertTrue(by_id[str(proj_b.resolve())]['motivo'])

        # Restaura manifesto de A e localiza -> preserva favorito e última abertura.
        manifest_path.write_text(good_manifest, encoding='utf-8')
        projects.locate_project(item['id'], moved_a)
        state_restored = projects.list_state()
        restored = next(p for p in state_restored['projetos'] if p['pasta'] == str(moved_a.resolve()))
        self.assertEqual(restored['estado'], 'ok')
        self.assertTrue(restored['favorito'])
        self.assertEqual(restored['ultima_abertura'], original_opened)

        # locate_project para uma pasta já registrada em outra entrada mescla sem duplicar.
        proj_c = self.root / 'Projeto C'
        projects.create('Projeto C', self.root, 'casa', register=True, opened=False)
        projects.locate_project(str(proj_c.resolve()), moved_a)
        merged = projects.list_state()['projetos']
        paths = [p['pasta'] for p in merged]
        self.assertEqual(paths.count(str(moved_a.resolve())), 1)

    def test_forget_keeps_files_and_accepts_missing(self):
        proj = self.root / 'Esquecer'
        projects.create('Esquecer', self.root, 'casa')
        removed = projects.forget_project(proj)
        self.assertEqual(removed, str(proj.resolve()))
        self.assertTrue((proj / 'projeto.json').is_file())
        self.assertEqual(projects.list_state()['projetos'], [])

        # Projeto já apagado do disco pode ser esquecido pelo texto da pasta.
        projects.add_project(proj)
        shutil.rmtree(proj)
        removed_missing = projects.forget_project(proj)
        self.assertEqual(removed_missing, str(proj.resolve()))
        self.assertEqual(projects.list_state()['projetos'], [])

    def test_corrupted_registry_recovery(self):
        cfg = self._config_file()
        cfg.parent.mkdir(parents=True, exist_ok=True)
        garbage = b'{nao-e-json-\xff\xfe'
        cfg.write_bytes(garbage)

        state = projects.list_state()
        self.assertEqual(state['projetos'], [])
        self.assertIsNotNone(state['aviso'])
        backups = sorted(cfg.parent.glob('projetos.corrompido*.json'))
        self.assertEqual(len(backups), 1)
        self.assertEqual(backups[0].read_bytes(), garbage)

        # Gravação seguinte persiste JSON válido.
        projects.create('Recuperado', self.root, 'casa')
        persisted = json.loads(cfg.read_text(encoding='utf-8'))
        self.assertEqual(len(persisted['projetos']), 1)
        self.assertIsNone(projects.list_state()['aviso'])

    def test_format_opened(self):
        tz = timezone(timedelta(hours=-3))
        now = datetime(2026, 6, 15, 18, 30, tzinfo=tz)
        self.assertEqual(projects.format_opened(None, now=now), 'Nunca aberto')
        self.assertEqual(projects.format_opened('', now=now), 'Nunca aberto')
        self.assertEqual(projects.format_opened('data-invalida', now=now), 'data-invalida')
        self.assertEqual(
            projects.format_opened(datetime(2026, 6, 15, 9, 5, tzinfo=tz).isoformat(), now=now),
            'hoje, 09:05',
        )
        self.assertEqual(
            projects.format_opened(datetime(2026, 6, 14, 23, 59, tzinfo=tz).isoformat(), now=now),
            'ontem',
        )
        self.assertEqual(
            projects.format_opened(datetime(2026, 3, 4, 12, 0, tzinfo=tz).isoformat(), now=now),
            '4 mar',
        )
        self.assertEqual(
            projects.format_opened(datetime(2025, 12, 25, 8, 0, tzinfo=tz).isoformat(), now=now),
            '25 dez 2025',
        )

    def test_socket_protocol_full_conversation(self):
        proj = self.root / 'Socket'
        moved = self.root / 'via-socket-movido'
        projects.create('Socket', self.root, 'casa', register=False)

        server, client = socket.socketpair()
        outcome = {}

        def run_server():
            try:
                outcome['result'] = projects.serve(server, tela='projetos')
            finally:
                server.close()

        thread = threading.Thread(target=run_server, daemon=True)
        thread.start()
        try:
            with client.makefile('r', encoding='utf-8', newline='\n') as reader:
                r = _send_and_recv(client, reader, {'op': 'estado'})
                self.assertEqual(r['tela'], 'projetos')
                self.assertIsNone(r['erro'])
                self.assertIsNone(r['aberto'])
                self.assertEqual(r['projetos'], [])

                r = _send_and_recv(client, reader, {
                    'op': 'criar', 'nome': '   ', 'pasta': str(self.root / 'nao'), 'modelo': 'casa',
                })
                self.assertEqual(r['erro']['campo'], 'nome')
                self.assertIsNone(r['aberto'])

                r = _send_and_recv(client, reader, {'op': 'adicionar', 'pasta': str(proj)})
                self.assertIsNone(r['erro'])
                self.assertEqual(len(r['projetos']), 1)
                proj_id = r['projetos'][0]['id']

                r = _send_and_recv(client, reader, {'op': 'favorito', 'id': proj_id, 'valor': True})
                self.assertTrue(r['projetos'][0]['favorito'])

                r = _send_and_recv(client, reader, {'op': 'preferencia', 'abrir_ultimo': True})
                self.assertTrue(r['preferencias']['abrir_ultimo'])

                shutil.move(str(proj), str(moved))
                r = _send_and_recv(client, reader, {'op': 'localizar', 'id': proj_id, 'pasta': str(moved)})
                self.assertIsNone(r['erro'])
                self.assertEqual(r['projetos'][0]['pasta'], str(moved.resolve()))
                self.assertTrue(r['projetos'][0]['favorito'])
                new_id = r['projetos'][0]['id']

                r = _send_and_recv(client, reader, {'op': 'esquecer', 'id': new_id})
                self.assertIsNone(r['erro'])
                self.assertEqual(r['projetos'], [])

                r = _send_and_recv(client, reader, {'op': 'adicionar', 'pasta': str(moved)})
                self.assertEqual(len(r['projetos']), 1)
                readded_id = r['projetos'][0]['id']

                r = _send_and_recv(client, reader, {'op': 'abrir', 'id': readded_id})
                self.assertEqual(r['aberto'], str(moved.resolve()))
        finally:
            client.close()
            thread.join(timeout=5)
        self.assertEqual(outcome['result'], str(moved.resolve()))

    def test_socket_close_without_opening_and_novo_tela(self):
        server, client = socket.socketpair()
        outcome = {}

        def run_server():
            try:
                outcome['result'] = projects.serve(server, tela='novo')
            finally:
                server.close()

        thread = threading.Thread(target=run_server, daemon=True)
        thread.start()
        try:
            with client.makefile('r', encoding='utf-8', newline='\n') as reader:
                r = _send_and_recv(client, reader, {'op': 'estado'})
                self.assertEqual(r['tela'], 'novo')
                self.assertIsNone(r['aberto'])
        finally:
            client.close()
            thread.join(timeout=5)
        self.assertIsNone(outcome['result'])

    def test_socket_reports_corrupted_registry_once(self):
        cfg = self._config_file()
        cfg.parent.mkdir(parents=True, exist_ok=True)
        cfg.write_text('{lixo', encoding='utf-8')

        server, client = socket.socketpair()
        thread = threading.Thread(target=lambda: (projects.serve(server, tela='projetos'), server.close()), daemon=True)
        thread.start()
        try:
            with client.makefile('r', encoding='utf-8', newline='\n') as reader:
                first = _send_and_recv(client, reader, {'op': 'estado'})
                self.assertIsNotNone(first['erro'])
                self.assertEqual(first['erro']['campo'], 'cadastro')
                second = _send_and_recv(client, reader, {'op': 'estado'})
                self.assertIsNone(second['erro'])
        finally:
            client.close()
            thread.join(timeout=5)

    def test_socket_create_uses_parent_dir(self):
        base = self.root / 'projetos-socket'
        base.mkdir()
        server, client = socket.socketpair()
        outcome = {}

        def run_server():
            try:
                outcome['result'] = projects.serve(server, tela='novo')
            finally:
                server.close()

        thread = threading.Thread(target=run_server, daemon=True)
        thread.start()
        try:
            with client.makefile('r', encoding='utf-8', newline='\n') as reader:
                r = _send_and_recv(client, reader, {
                    'op': 'criar', 'nome': 'Novo Socket', 'pasta': str(base), 'modelo': 'casa',
                })
                expected = str((base / 'Novo Socket').resolve())
                self.assertIsNone(r['erro'])
                self.assertEqual(r['aberto'], expected)
                self.assertTrue((base / 'Novo Socket' / 'projeto.json').is_file())
        finally:
            client.close()
            thread.join(timeout=5)
        self.assertEqual(outcome['result'], expected)

    def test_cli_commands(self):
        base = self.root / 'cli-base'
        casa_dir = base / 'Casa de Teste'
        bairro_dir = base / 'Bairro de Teste'

        code, out, err = self._run_dev(
            'project', 'new', '--name', 'Casa de Teste', '--dir', str(base), '--template', 'casa', '--json',
        )
        self.assertEqual(code, 0, err)
        created = json.loads(out)
        self.assertTrue(created['ok'])
        self.assertEqual(created['projeto']['nome'], 'Casa de Teste')
        self.assertEqual(created['projeto']['pasta'], str(casa_dir.resolve()))

        code, out, err = self._run_dev(
            'project', 'new', '--name', 'Bairro de Teste', '--dir', str(base), '--template', 'bairro', '--json',
        )
        self.assertEqual(code, 0, err)
        created_b = json.loads(out)
        self.assertTrue(created_b['ok'])
        self.assertEqual(created_b['projeto']['nome'], 'Bairro de Teste')
        self.assertEqual(created_b['projeto']['pasta'], str(bairro_dir.resolve()))

        code, out, err = self._run_dev('project', 'list', '--json')
        self.assertEqual(code, 0, err)
        listed = json.loads(out)
        self.assertTrue(listed['ok'])
        self.assertEqual(len(listed['projetos']), 2)
        self.assertEqual(
            {p['pasta'] for p in listed['projetos']},
            {str(casa_dir.resolve()), str(bairro_dir.resolve())},
        )

        code, out, err = self._run_dev('project', 'forget', str(casa_dir), '--json')
        self.assertEqual(code, 0, err)
        self.assertTrue(json.loads(out)['ok'])
        self.assertTrue((casa_dir / 'projeto.json').is_file())

        code, out, err = self._run_dev('project', 'add', str(casa_dir), '--json')
        self.assertEqual(code, 0, err)
        self.assertTrue(json.loads(out)['ok'])

        code, out, err = self._run_dev(
            'project', 'new', '--name', 'a/b', '--dir', str(self.root / 'bad'), '--json',
        )
        self.assertEqual(code, 1)
        payload = json.loads(err)
        self.assertFalse(payload['ok'])
        self.assertEqual(payload['detail']['field'], 'nome')

    def test_seed_default_mark_opened_and_last_opened(self):
        sample = self.root / 'Exemplo'
        projects.create('Exemplo', self.root, 'casa', register=False)
        # Sem registro prévio, seed_default cadastra o exemplo.
        self.assertFalse(self._config_file().exists())
        self.assertTrue(projects.seed_default(sample))
        state = projects.list_state()
        self.assertEqual([p['pasta'] for p in state['projetos']], [str(sample.resolve())])
        self.assertIsNone(state['projetos'][0]['ultima_abertura'])

        # Depois que o usuário esquece, seed_default não recadastra.
        projects.forget_project(sample)
        self.assertFalse(projects.seed_default(sample))
        self.assertEqual(projects.list_state()['projetos'], [])

        # Com pasta ausente, não falha.
        self._config_file().unlink()
        self.assertFalse(projects.seed_default(self.root / 'inexistente'))
        self.assertFalse(self._config_file().exists())

        # mark_opened e last_opened respeitam abrir_ultimo.
        other = self.root / 'Outro'
        projects.create('Outro', self.root, 'casa', register=True, opened=False)
        projects.add_project(sample)
        self.assertIsNone(projects.last_opened())
        projects.set_preference(True)
        self.assertIsNone(projects.last_opened())
        projects.mark_opened(sample)
        self.assertEqual(projects.last_opened(), str(sample.resolve()))
        projects.set_preference(False)
        self.assertIsNone(projects.last_opened())

    def test_socket_prepare_progress_error_and_cancel(self):
        proj = self.root / 'Preparo'
        projects.create('Preparo', self.root, 'casa', register=True, opened=False)
        proj_id = str(proj.resolve())

        def fake_progress(folder, name, channel):
            projects._send_line(channel, {
                'preparando': {'nome': name, 'pasta': folder, 'etapa': 'Calculando a luz', 'progresso': 0.5}
            })
            return {'ok': True}

        server, client = socket.socketpair()
        outcome = {}
        thread = threading.Thread(
            target=lambda: (outcome.setdefault('res', projects.serve(server, prepare=fake_progress)), server.close()),
            daemon=True,
        )
        thread.start()
        try:
            with client.makefile('r', encoding='utf-8', newline='\n') as reader:
                client.sendall((json.dumps({'op': 'abrir', 'id': proj_id}) + '\n').encode('utf-8'))
                first = json.loads(reader.readline())
                second = json.loads(reader.readline())
                final = json.loads(reader.readline())
                self.assertEqual(first['preparando']['etapa'], 'Verificando pacotes')
                self.assertIsNone(first['preparando']['progresso'])
                self.assertEqual(second['preparando']['etapa'], 'Calculando a luz')
                self.assertEqual(second['preparando']['progresso'], 0.5)
                self.assertEqual(final['aberto'], proj_id)
        finally:
            client.close()
            thread.join(timeout=5)
        self.assertEqual(outcome['res'], proj_id)

        # Erro no preparo volta à lista com preparando: null, aberto: null e erro.campo == 'pacotes'.
        proj2 = self.root / 'ErroPreparo'
        projects.create('ErroPreparo', self.root, 'casa', register=True, opened=False)
        proj2_id = str(proj2.resolve())

        def fake_fail(_folder, _name, _channel):
            return {'erro': {'campo': 'pacotes', 'causa': 'falha simulada', 'correcao': 'Tente de novo.'}}

        server, client = socket.socketpair()
        outcome = {}
        thread = threading.Thread(
            target=lambda: (outcome.setdefault('res', projects.serve(server, prepare=fake_fail)), server.close()),
            daemon=True,
        )
        thread.start()
        try:
            with client.makefile('r', encoding='utf-8', newline='\n') as reader:
                client.sendall((json.dumps({'op': 'abrir', 'id': proj2_id}) + '\n').encode('utf-8'))
                msg1 = json.loads(reader.readline())
                msg2 = json.loads(reader.readline())
                self.assertIn('preparando', msg1)
                self.assertIsNone(msg2['preparando'])
                self.assertIsNone(msg2['aberto'])
                self.assertEqual(msg2['erro']['campo'], 'pacotes')
                self.assertEqual(msg2['erro']['causa'], 'falha simulada')
        finally:
            client.close()
            thread.join(timeout=5)
        self.assertIsNone(outcome['res'])
        # Erro no preparo não grava ultima_abertura.
        row2 = next(p for p in projects.list_state()['projetos'] if p['id'] == proj2_id)
        self.assertIsNone(row2['ultima_abertura'])

        # Cancelamento durante preparo real em subprocesso limpa .build-* sem deixar pacote parcial.
        slow_script = self.root / 'slow_pack.py'
        slow_script.write_text(
            'import json, os, pathlib, signal, sys, time\n'
            'build = pathlib.Path(os.environ["UMBRA_PROJECT"]) / ".umbra"\n'
            'staging = build / ".build-cancel-test"\n'
            'staging.mkdir(parents=True, exist_ok=True)\n'
            '(staging / "parcial.vig").write_bytes(b"xx")\n'
            'print(json.dumps({"etapa": "Esperando", "progresso": 0.1}), flush=True)\n'
            'signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))\n'
            'time.sleep(30)\n',
            encoding='utf-8',
        )
        fake_engine = self.root / 'fake_engine'
        (fake_engine / 'scene').mkdir(parents=True)
        shutil.copy2(slow_script, fake_engine / 'scene' / 'pack.py')

        server, client = socket.socketpair()
        outcome = {}
        with mock.patch.object(projects, 'ENGINE', fake_engine):
            thread = threading.Thread(
                target=lambda: (outcome.setdefault('res', projects.serve(server, prepare=projects.prepare_project)), server.close()),
                daemon=True,
            )
            thread.start()
            try:
                with client.makefile('r', encoding='utf-8', newline='\n') as reader:
                    client.sendall((json.dumps({'op': 'abrir', 'id': proj2_id}) + '\n').encode('utf-8'))
                    first = json.loads(reader.readline())
                    second = json.loads(reader.readline())
                    self.assertIn('preparando', first)
                    self.assertEqual(second['preparando']['etapa'], 'Esperando')
                    client.sendall((json.dumps({'op': 'cancelar'}) + '\n').encode('utf-8'))
                    cancelled = json.loads(reader.readline())
                    self.assertIsNone(cancelled['preparando'])
                    self.assertIsNone(cancelled['aberto'])
                    self.assertIsNone(cancelled['erro'])
            finally:
                client.close()
                thread.join(timeout=5)
        self.assertEqual(list((proj2 / '.umbra').glob('.build-*')), [])

    def test_editor_reopen_projects_loop(self):
        import editor

        proj_a = self.root / 'ProjA'
        proj_b = self.root / 'ProjB'
        projects.create('ProjA', self.root, 'casa', register=True, opened=False)
        projects.create('ProjB', self.root, 'casa', register=True, opened=False)
        opened = []

        def fake_open(place, _validation, *, new_path=None):
            opened.append(os.environ.get('UMBRA_PROJECT'))
            projects.mark_opened(os.environ['UMBRA_PROJECT'])
            return editor.REOPEN_PROJECTS if len(opened) == 1 else 0

        choices = iter([str(proj_a.resolve()), str(proj_b.resolve())])
        with mock.patch.object(editor, 'open_editor', side_effect=fake_open), \
                mock.patch.object(projects, 'choose', side_effect=lambda **_kw: next(choices)), \
                mock.patch.object(sys, 'argv', ['editor.py', '--projects']), \
                mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop('UMBRA_PROJECT', None)
            code = editor.main()
        self.assertEqual(code, 0)
        self.assertEqual(opened, [str(proj_a.resolve()), str(proj_b.resolve())])
        by_id = {p['id']: p for p in projects.list_state()['projetos']}
        self.assertIsNotNone(by_id[str(proj_b.resolve())]['ultima_abertura'])

    def test_import_without_numpy(self):
        proc = subprocess.run(
            [sys.executable, '-c', "import sys; sys.modules['numpy'] = None; import projects, dev"],
            cwd=SCENE_DIR,
            capture_output=True,
            text=True,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)


if __name__ == '__main__':
    unittest.main()
