"""Testes da biblioteca de blueprints prontos: cópia, reaproveitamento, recusas e faixas."""
import contextlib
import copy
import io
import json
import re
import shutil
import tempfile
import unittest
from pathlib import Path

import authoring
import blueprint
import editing
import library_blueprints as library
import project
import studio as studio_module
import test_change

ITEMS = {'casa/asset/luz': {'kind': 'asset'}, 'casa/asset/lampada': {'kind': 'asset'}}
CHARACTERS = Path(__file__).resolve().parent / 'characters.json'


def studio():
    return {'graphs': {}, 'bindings': {}}


class InsertTest(unittest.TestCase):
    def test_mesmo_pronto_em_dois_donos_usa_um_grafo(self):
        d = studio()
        first = library.insert(d, ITEMS, 'quadro-de-luz', 'casa/asset/luz', {}, {})
        second = library.insert(d, ITEMS, 'quadro-de-luz', 'casa/asset/lampada', {}, {})
        self.assertEqual(first, second)
        self.assertEqual(list(d['graphs']), [first])

    def test_copia_editada_gera_outro_grafo(self):
        d = studio()
        first = library.insert(d, ITEMS, 'quadro-de-luz', 'casa/asset/luz', {}, {})
        d['graphs'][first]['variables']['aviso_ligou']['valor'] = 'Outro aviso.'
        second = library.insert(d, ITEMS, 'quadro-de-luz', 'casa/asset/lampada', {}, {})
        self.assertNotEqual(first, second)
        self.assertEqual(len(d['graphs']), 2)

    def test_mudar_so_posicao_nao_conta_como_edicao(self):
        d = studio()
        first = library.insert(d, ITEMS, 'quadro-de-luz', 'casa/asset/luz', {}, {})
        d['graphs'][first]['nodes'][0]['x'] += 500
        second = library.insert(d, ITEMS, 'quadro-de-luz', 'casa/asset/lampada', {}, {})
        self.assertEqual(first, second)

    def test_dono_errado_e_recusado_sem_mudar_o_projeto(self):
        d = studio()
        before = copy.deepcopy(d)
        with self.assertRaisesRegex(ValueError, 'reage a Objeto'):
            library.insert(d, {'casa/switch/botao': {'kind': 'switch'}}, 'quadro-de-luz',
                           'casa/switch/botao', {}, {})
        self.assertEqual(d, before)

    def test_ajuste_fora_da_faixa_e_recusado_citando_o_nome(self):
        d = studio()
        before = copy.deepcopy(d)
        with self.assertRaisesRegex(ValueError, r'Tempo do aviso \(tempo_aviso\): use de 0 a 30 s'):
            library.insert(d, ITEMS, 'quadro-de-luz', 'casa/asset/luz', {}, {'tempo_aviso': 31})
        self.assertEqual(d, before)

    def test_ajuste_desconhecido_e_recusado_citando_o_nome(self):
        d = studio()
        before = copy.deepcopy(d)
        with self.assertRaisesRegex(ValueError, 'nao_existe'):
            library.insert(d, ITEMS, 'quadro-de-luz', 'casa/asset/luz', {}, {'nao_existe': 1})
        self.assertEqual(d, before)


class ReadyTest(unittest.TestCase):
    def test_todos_os_prontos_carregam_sem_nomes_do_elenco_nem_marca(self):
        names = [entry['name'] for entry in json.loads(CHARACTERS.read_text(encoding='utf-8'))['characters']]
        names += [entry['name'] for entry in json.loads(CHARACTERS.read_text(encoding='utf-8'))['extras']
                  if 'name' in entry]
        forbidden = [re.compile(rf'\b{re.escape(name)}\b', re.IGNORECASE) for name in names]
        forbidden += [re.compile(rf'\b{word}\b', re.IGNORECASE) for word in ('vigília', 'vigilia', 'venn')]
        ready = library.all_ready()
        self.assertTrue(ready)
        for entry in ready:
            text = json.dumps(entry, ensure_ascii=False)
            for pattern in forbidden:
                self.assertIsNone(pattern.search(text), f'{entry["id"]} cita {pattern.pattern}')


class ValidateTest(unittest.TestCase):
    def test_valor_fora_da_faixa_no_vinculo_e_recusado(self):
        d = studio()
        library.insert(d, ITEMS, 'quadro-de-luz', 'casa/asset/luz', {}, {'tempo_aviso': 5})
        d['bindings']['casa/asset/luz']['values']['tempo_aviso'] = 99
        with self.assertRaisesRegex(ValueError, r'casa/asset/luz: Tempo do aviso \(tempo_aviso\)'):
            library.validate(d)


class LibraryCopyTest(unittest.TestCase):
    """Cópia do pronto pelo terminal e pela janela: mesmos bytes, desfazer e situação do diff."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def _plan(self, name):
        # Symlinks saem: entities() resolve o caminho e recusa GLB fora da cena. Copia só os usados.
        plan = test_change._workspace(self.root / name)[1]
        imports = plan.parent / 'imports'
        for link in imports.iterdir():
            link.unlink()
        for entry in json.loads(plan.read_text(encoding='utf-8'))['studio'].get('imports', {}).values():
            shutil.copyfile(project.SCENES / entry['file'], plan.parent / entry['file'])
        return plan

    def _owner(self, plan):
        _, entities, _ = studio_module.load(plan)
        return next(key for key in sorted(entities) if entities[key].get('kind') == 'asset')

    def _terminal(self, argv):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(blueprint.main(argv), 0)
        return out.getvalue()

    def _apply(self, plan, proposal):
        proposal_path = plan.parent / 'proposta.json'
        proposal_path.write_text(proposal, encoding='utf-8')
        self._terminal(['apply', '--plan', str(plan), '--proposal', str(proposal_path)])

    def _insert_by_terminal(self, plan, owner, sets=()):
        proposal = self._terminal(['preview', '--plan', str(plan), '--library', 'quadro-de-luz',
                                   '--to', owner, *sets, '--json'])
        self._apply(plan, proposal)

    def _insert_by_window(self, plan, owner, values=None):
        doc = editing.Document(plan, False)
        d = copy.deepcopy(studio_module.contents(doc.data))
        token = studio_module.revision(doc)
        studio_module.arrange(doc, d, authoring._house_of(doc, owner),
                       dict(op='blueprint', owner=owner, library='quadro-de-luz', refs={}, values=values or {}))
        d = json.loads(json.dumps(d, sort_keys=True))
        doc.publish('apply', doc.preview([], studio=d, token=token))

    def test_terminal_e_janela_gravam_os_mesmos_bytes(self):
        terminal, window = self._plan('terminal'), self._plan('janela')
        owner = self._owner(terminal)
        self.assertEqual(owner, self._owner(window))
        self._insert_by_terminal(terminal, owner, ['--set', 'tempo_aviso=6'])
        self._insert_by_window(window, owner, {'tempo_aviso': 6.0})
        self.assertEqual(terminal.read_bytes(), window.read_bytes())

    def test_desfazer_volta_aos_bytes_de_antes(self):
        plan = self._plan('desfazer')
        before = plan.read_bytes()
        self._insert_by_terminal(plan, self._owner(plan))
        self.assertNotEqual(plan.read_bytes(), before)
        self._terminal(['undo', '--plan', str(plan)])
        self.assertEqual(plan.read_bytes(), before)

    def test_diff_original_e_modificado_depois_de_editar_variavel(self):
        plan = self._plan('diff')
        self._insert_by_terminal(plan, self._owner(plan))
        graph = next(iter(studio_module.load(plan)[0]['origins']))
        status = json.loads(self._terminal(['library', 'diff', graph, '--plan', str(plan), '--json']))
        self.assertEqual(status['situacao'], 'original')
        graph_data = studio_module.load(plan)[0]['graphs'][graph]
        graph_data['variables']['aviso_ligou']['valor'] = 'Outro aviso.'
        edited = plan.parent / 'grafo.json'
        edited.write_text(json.dumps(graph_data, ensure_ascii=False), encoding='utf-8')
        self._apply(plan, self._terminal(['preview', '--plan', str(plan), '--id', graph,
                                          '--graph', str(edited), '--json']))
        status = json.loads(self._terminal(['library', 'diff', graph, '--plan', str(plan), '--json']))
        self.assertEqual(status['situacao'], 'modificado')


if __name__ == '__main__':
    unittest.main()
