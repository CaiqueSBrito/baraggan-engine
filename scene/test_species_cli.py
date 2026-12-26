"""Testes do adaptador de terminal `./engine/run species ...`."""
from contextlib import ExitStack, redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import actors
import dev
import project
import species
from test_species import armed, note, part, sense, skill

SCENE_DIR = Path(__file__).resolve().parent
RUN = SCENE_DIR.parent / 'run'


class SpeciesCliTests(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.cli_dir = self.root / 'cli'
        self.cli_dir.mkdir()
        self.env = os.environ | {'PYTHONDONTWRITEBYTECODE': '1'}
        for module, attr, value in (
            (project, 'CREATURES', self.cli_dir / 'criaturas'),
            (project, 'SCENES', self.cli_dir / 'cenas'),
            (project, 'BUILD', self.cli_dir),
        ):
            patcher = mock.patch.object(module, attr, value)
            patcher.start()
            self.addCleanup(patcher.stop)

    def invoke(self, *args, stdin=None):
        stdout, stderr = io.StringIO(), io.StringIO()
        argv = ['dev.py', 'species', *args, '--json']
        with ExitStack() as stack:
            stack.enter_context(mock.patch.object(sys, 'argv', argv))
            if stdin is not None:
                stack.enter_context(mock.patch.object(sys, 'stdin', io.StringIO(stdin)))
            stack.enter_context(redirect_stdout(stdout))
            stack.enter_context(redirect_stderr(stderr))
            code = dev.main()
        return code, stdout.getvalue(), stderr.getvalue()

    def ok(self, *args, stdin=None):
        code, stdout, stderr = self.invoke(*args, stdin=stdin)
        self.assertEqual(code, 0, f'stdout={stdout}\nstderr={stderr}')
        return json.loads(stdout)

    def fail(self, *args, stdin=None):
        code, stdout, stderr = self.invoke(*args, stdin=stdin)
        self.assertNotEqual(code, 0, f'esperava erro, mas stdout={stdout}')
        payload = json.loads(stderr)
        self.assertIs(payload.get('ok'), False)
        self.assertTrue(payload.get('error'))
        detail = payload.get('detail')
        self.assertIsInstance(detail, dict)
        self.assertTrue(detail.get('cause'))
        self.assertTrue(detail.get('fix'))
        return detail

    def write_json(self, name, value):
        path = self.root / name
        path.write_text(json.dumps(value, ensure_ascii=False), encoding='utf-8')
        return path

    def complete_species_steps(self, value):
        """Aplica as edições de uma espécie completa a partir da ficha de `new` e do GLB importado."""
        value = deepcopy(value)
        value['base'].update(origem='Porões úmidos', classe='simbiotico', inteligencia=2,
                             vinculo=dict(aceitos='Ratos', efeito='Divide o calor', morre_junto=False))
        value['corpo'].update(tipo='corpo', partes=[
            part('tronco', 'Tronco', bones=['Raiz']),
            part('braco', 'Braço', bones=['Braço'])])
        value['movimento'].update(deslocamentos=dict(chao=dict(velocidade=1.0),
                                                     fresta=dict(velocidade=.5, folga=.1)))
        value['movimento']['clipes'].update(alerta='Acenar', ataque='Acenar')
        value['mente'].update(sentidos=[sense('vibracao', 'tronco')],
                              memoria=dict(guarda=['som', 'lugar'], segundos=4.0),
                              rotina=[dict(acao='rondar', segundos=9.0)],
                              comportamentos=[dict(quando='ameaca', fazer='esconder', ritmo=1.2),
                                              dict(quando='som', fazer='investigar_som', ritmo=.8)])
        value['corpo']['partes'][0]['dependem'] = [dict(tipo='sentido', alvo='vibracao', efeito='para', fator=0.0)]
        value['habilidades'] = [skill(
            'bote', 'Bote', partes=['braco'], sentido='vibracao', aquisicao=note('sentido:vibracao'),
            processamento=note('abrigo'), execucao=note('parte:braco'), custo=note('expoe_parte'),
            limitacao=note('ruido_forte'), evidencia=note('marca'))]
        value['mundo'] = dict(ecologia='Come mofo.', vulnerabilidade=note('bote:ruido_forte'),
                              contramedidas=[dict(id='tambor', nome='Tambor', explora='vulnerabilidade')],
                              assinatura='Riscos no rodapé', consequencia='Os ratos voltam.')
        value['habilidades'][0]['contramedida'] = note('tambor')
        return value

    def test_full_flow_and_byte_parity_with_editor(self):
        self.assertEqual(self.ok('list'), dict(itens=[], erros=[]))

        created = self.ok('new', 'Rastejador do porão')
        self.assertIsNone(created['token'])
        self.assertFalse((self.cli_dir / 'criaturas').exists())

        glb = armed(self.root / 'corpo.glb')
        imported = self.ok('import', '--species', '-', '--target', 'modelo', '--file', str(glb),
                           stdin=json.dumps(created['especie'], ensure_ascii=False))
        resource = imported['especie']['corpo']['modelo']['recurso']
        self.assertTrue((self.cli_dir / 'cenas' / resource).is_file())

        value = self.complete_species_steps(imported['especie'])
        ident = value['id']
        card = self.write_json('ficha.json', value)

        saved = self.ok('save', '--species', str(card))
        self.assertEqual(saved['salva'], ident)
        opened = self.ok('show', ident)
        self.assertEqual(opened['especie'], value)
        self.assertEqual(opened['token'], saved['token'])
        self.assertEqual(opened['analise'], saved['analise'])

        preview_from_file = self.ok('mesh', '--species', str(card))
        preview_from_id = self.ok('mesh', '--id', ident, '--clip', 'Acenar')
        self.assertTrue(Path(preview_from_file['arquivo']).is_file())
        self.assertTrue(Path(preview_from_id['arquivo']).is_file())
        self.assertEqual(Path(preview_from_file['arquivo']).parent, self.cli_dir / 'dev' / 'especies')
        self.assertEqual(Path(preview_from_id['arquivo']).parent, self.cli_dir / 'dev' / 'especies')

        checked_file = self.ok('check', '--species', str(card))
        checked_id = self.ok('check', '--id', ident)
        self.assertFalse(any(w['bloqueia'] for w in checked_file['analise']['avisos']))
        self.assertEqual(checked_file['analise'], checked_id['analise'])

        published = self.ok('publish', ident, '--token', saved['token'])
        self.assertEqual(published['publicada'], ident)
        package = self.cli_dir / 'especies' / f'{ident}.vig'
        self.assertTrue(package.is_file())
        self.assertGreater(package.stat().st_size, 0)
        listed = self.ok('list')
        self.assertEqual({item['id']: item['estado'] for item in listed['itens']}, {ident: 'publicada'})

        # Mesmo fluxo direto em species.Shelf, para conferir paridade byte a byte.
        editor_dir = self.root / 'editor'
        editor_dir.mkdir()
        shelf = species.Shelf(editor_dir / 'criaturas', editor_dir / 'cenas', editor_dir / 'dev' / 'especies', editor_dir / 'pacotes')
        ed_created = shelf.request({'op': 'new', 'nome': 'Rastejador do porão'})
        ed_imported = shelf.request({'op': 'import', 'especie': ed_created['especie'],
                                     'alvo': 'modelo', 'arquivo': str(glb)})
        ed_value = self.complete_species_steps(ed_imported['especie'])
        ed_saved = shelf.request({'op': 'save', 'especie': ed_value, 'token': None})
        shelf.request({'op': 'publish', 'id': ident, 'token': ed_saved['token']})

        self.assertEqual((self.cli_dir / 'criaturas' / f'{ident}.json').read_bytes(),
                         (editor_dir / 'criaturas' / f'{ident}.json').read_bytes())
        self.assertEqual((self.cli_dir / 'cenas' / resource).read_bytes(),
                         (editor_dir / 'cenas' / resource).read_bytes())

    def test_stale_or_missing_token_is_refused(self):
        value = self.ok('new', 'Velha')['especie']
        ident = value['id']
        card = self.write_json('velha.json', value)
        first = self.ok('save', '--species', str(card))['token']

        value['nome'] = 'Nova'
        card = self.write_json('velha.json', value)
        self.ok('save', '--species', str(card), '--token', first)
        disk_path = self.cli_dir / 'criaturas' / f'{ident}.json'
        before = disk_path.read_bytes()

        for expected_field, args in (
            ('token', ('save', '--species', str(card), '--token', first)),
            ('token', ('save', '--species', str(card))),
            ('species', ('publish', ident, '--token', first)),
        ):
            with self.subTest(args=args):
                detail = self.fail(*args)
                self.assertEqual(detail['field'], expected_field)
                self.assertIn('mudou no disco', detail['cause'])
                self.assertEqual(disk_path.read_bytes(), before)

    def test_missing_or_invalid_id_is_refused(self):
        for expected_field, expected_cause, args in (
            ('id', 'não existe', ('show', 'nao-existe')),
            ('id', 'inválido', ('show', '../fora')),
            ('species', 'não existe', ('publish', 'nao-existe', '--token', 'x')),
        ):
            with self.subTest(args=args):
                detail = self.fail(*args)
                self.assertEqual(detail['field'], expected_field)
                self.assertIn(expected_cause, detail['cause'])

    def test_invalid_json_file_and_stdin_are_refused(self):
        saved_value = self.ok('new', 'Intacta')['especie']
        saved_card = self.write_json('intacta.json', saved_value)
        self.ok('save', '--species', str(saved_card))
        disk_path = self.cli_dir / 'criaturas' / f'{saved_value["id"]}.json'
        before = disk_path.read_bytes()

        broken = self.root / 'quebrado.json'
        broken.write_text('{nao e json', encoding='utf-8')
        glb = armed(self.root / 'alvo.glb')

        cases = (
            (('check', '--species', str(broken)), None),
            (('check', '--species', '-'), '{nao e json'),
            (('save', '--species', str(broken)), None),
            (('save', '--species', '-'), '{nao e json'),
            (('import', '--species', str(broken), '--target', 'modelo', '--file', str(glb)), None),
            (('import', '--species', '-', '--target', 'modelo', '--file', str(glb)), '{nao e json'),
        )
        for args, stdin in cases:
            with self.subTest(args=args, stdin=stdin is not None):
                detail = self.fail(*args, stdin=stdin)
                self.assertEqual(detail['field'], 'species')
                self.assertEqual(disk_path.read_bytes(), before)

    def test_schema_analysis_and_mesh_errors_point_to_fields(self):
        value = self.ok('new', 'Erros')['especie']
        ident = value['id']
        card = self.write_json('erros.json', value)
        self.ok('save', '--species', str(card))
        disk_path = self.cli_dir / 'criaturas' / f'{ident}.json'
        before = disk_path.read_bytes()

        def mutate_life(v):
            v['corpo']['vida'] = 1e39

        def mutate_class(v):
            v['base']['classe'] = 'invalida'

        def mutate_extra(v):
            v['extra'] = 1

        for expected_field, mutate in (
            ('/corpo/vida', mutate_life),
            ('/base/classe', mutate_class),
            ('/', mutate_extra),
        ):
            bad = deepcopy(value)
            mutate(bad)
            bad_card = self.write_json('bad.json', bad)
            for op in ('save', 'check'):
                with self.subTest(op=op, field=expected_field):
                    detail = self.fail(op, '--species', str(bad_card))
                    self.assertEqual(detail['field'], expected_field)
                    self.assertEqual(disk_path.read_bytes(), before)

        # Erros de análise: salvam em rascunho mas bloqueiam o publish.
        glb = armed(self.root / 'corpo.glb')
        base_created = self.ok('new', 'Bloqueada')['especie']
        imported = self.ok('import', '--species', '-', '--target', 'modelo', '--file', str(glb),
                           stdin=json.dumps(base_created, ensure_ascii=False))['especie']
        complete = self.complete_species_steps(imported)
        b_id = complete['id']
        b_path = self.cli_dir / 'criaturas' / f'{b_id}.json'
        package = self.cli_dir / 'especies' / f'{b_id}.vig'

        def bad_angle(v):
            v['mente']['sentidos'][0]['angulo'] = 400.0

        def bad_life(v):
            v['corpo']['vida'] = -1.0

        token = None
        for expected_text, mutate in (
            ('Ângulo', bad_angle),
            ('Vida', bad_life),
        ):
            broken = deepcopy(complete)
            mutate(broken)
            b_card = self.write_json('bloqueada.json', broken)
            save_args = ('save', '--species', str(b_card)) if token is None else \
                ('save', '--species', str(b_card), '--token', token)
            token = self.ok(*save_args)['token']
            b_before = b_path.read_bytes()
            with self.subTest(publish_text=expected_text):
                detail = self.fail('publish', b_id, '--token', token)
                self.assertEqual(detail['field'], 'species')
                self.assertIn(expected_text, detail['cause'])
                self.assertEqual(b_path.read_bytes(), b_before)
                self.assertFalse(package.exists())

        # Erro de escala na prévia de malha.
        detail = self.fail('mesh', '--species', str(self.write_json('mesh.json', complete)), '--scale', '0')
        self.assertEqual(detail['field'], 'resource')
        self.assertIn('escala', detail['cause'].lower())

    def test_readonly_cli_subprocess(self):
        listed_run = subprocess.run([str(RUN), 'species', 'list', '--json'],
                                    capture_output=True, text=True, env=self.env, timeout=120)
        self.assertEqual(listed_run.returncode, 0, listed_run.stderr)
        listed = json.loads(listed_run.stdout)
        self.assertIn('vig-001', {item['id'] for item in listed['itens']})

        show_run = subprocess.run([str(RUN), 'species', 'show', 'vig-001', '--json'],
                                  capture_output=True, text=True, env=self.env, timeout=120)
        self.assertEqual(show_run.returncode, 0, show_run.stderr)
        shown = json.loads(show_run.stdout)
        self.assertEqual(shown['especie']['id'], 'vig-001')

    def test_imports_without_numpy(self):
        code = "import sys; sys.modules['numpy'] = None; import species_cli"
        run = subprocess.run([sys.executable, '-c', code], cwd=SCENE_DIR,
                             capture_output=True, text=True, env=self.env, timeout=120)
        self.assertEqual(run.returncode, 0, run.stderr)


if __name__ == '__main__':
    unittest.main()
