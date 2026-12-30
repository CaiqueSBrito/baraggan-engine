"""Testes da biblioteca de blueprints prontos: cópia, reaproveitamento, recusas e faixas."""
import contextlib
import copy
import io
import json
import re
import shutil
import tempfile
import unittest
from collections import Counter
from pathlib import Path
from unittest import mock

import authoring
import blueprint
import cast
import editing
import library_blueprints as library
import project
import studio as studio_module
import test_change

ITEMS = {'casa/asset/luz': {'kind': 'asset'}, 'casa/asset/lampada': {'kind': 'asset'}}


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
    def test_conjunto_com_ajuste_de_fora_do_conjunto_e_recusado(self):
        entries = json.loads((library.FOLDER / library.SETS).read_text(encoding='utf-8'))
        next(iter(entries.values()))['valores'] = {'nao-existe/pronto': {}}
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'conjuntos.json'
            path.write_text(json.dumps(entries), encoding='utf-8')
            with mock.patch.object(library, 'SETS', str(path)), \
                    self.assertRaisesRegex(ValueError, 'nao-existe/pronto não está no conjunto'):
                library.sets()

    def test_todos_os_prontos_carregam_sem_nomes_do_elenco_nem_marca(self):
        catalog = cast.read()
        names = [entry['name'] for entry in (*catalog['characters'], *catalog['extras']) if 'name' in entry]
        forbidden = [re.compile(rf'\b{re.escape(name)}\b', re.IGNORECASE) for name in names]
        forbidden += [re.compile(r'\bvenn\b', re.IGNORECASE), re.compile(r'\bVIGÍLIA\b')]  # Ficar de vigília é palavra comum.
        ready = library.all_ready()
        self.assertTrue(ready)
        for entry in ready:
            text = json.dumps(entry, ensure_ascii=False)
            for pattern in forbidden:
                self.assertIsNone(pattern.search(text), f'{entry["id"]} cita {pattern.pattern}')


class DataTest(unittest.TestCase):
    """O que o pronto traz em `dados` entra no projeto sem tocar no que já existe."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        entry = library.load('quadro-de-luz') | {'id': 'com-dados', 'dados': {'actions': {
            'gravar': dict(rotulo='Gravar', tecla='1'), 'tocar': dict(rotulo='Tocar', tecla='2')}}}
        entry['graph'] = copy.deepcopy(entry['graph'])
        entry['graph']['nodes'].append({'id': 'pedida', 'type': 'acao.pedida', 'values': {'acao': 'gravar'}})
        (Path(folder.name) / 'com-dados.json').write_text(json.dumps(entry), encoding='utf-8')
        self.addCleanup(setattr, library, 'FOLDER', library.FOLDER)
        library.FOLDER = Path(folder.name)

    def test_brings_only_what_is_missing_and_twice_is_the_same(self):
        mine = dict(rotulo='Gravar', tecla='1')
        d = studio() | {'actions': {'gravar': dict(mine), 'minha': dict(rotulo='Minha', tecla='3')}}
        library.insert(d, ITEMS, 'com-dados', 'casa/asset/luz', {}, {})
        self.assertEqual(d['actions'], {'gravar': mine, 'tocar': dict(rotulo='Tocar', tecla='2'), 'minha': dict(rotulo='Minha', tecla='3')})
        before = copy.deepcopy(d)
        library.insert(d, ITEMS, 'com-dados', 'casa/asset/luz', {}, {})
        self.assertEqual(d, before)

    def test_other_definition_is_refused_and_nothing_changes(self):
        d = studio() | {'actions': {'gravar': dict(rotulo='Outra', tecla='1')}}
        before = copy.deepcopy(d)
        with self.assertRaisesRegex(ValueError, 'já define actions.gravar de outro jeito'):
            library.insert(d, ITEMS, 'com-dados', 'casa/asset/luz', {}, {})
        self.assertEqual(d, before)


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

    def test_texto_compartilha_grafo_e_preserva_edicao_visual(self):
        plan = self._plan('compacto')
        _, entities, _ = studio_module.load(plan)
        owners = [k for k, v in entities.items() if v['kind'] == 'switch'][:2]
        lights = [k for k, v in entities.items() if v['kind'] == 'light'][:2]
        self.assertEqual((len(owners), len(lights)), (2, 2))
        source = plan.parent / 'luz.bp'
        source.write_text(f'''blueprint Interruptor(luz)
  ao iniciar:
    acender(luz)
  ao acionar:
    alternar(luz)
{owners[0]} → Interruptor({lights[0]})
{owners[1]} -> Interruptor({lights[1]})
''', encoding='utf-8')
        preview = ['preview', '--plan', str(plan), '--text', str(source), '--json']
        self._apply(plan, self._terminal(preview))
        data, _, _ = studio_module.load(plan)
        graph = data['graphs']['Interruptor']
        self.assertEqual([n['type'] for n in graph['nodes']],
                         ['evento.inicio', 'luz.acender', 'interruptor.acionado', 'luz.alternar'])
        for owner, light in zip(owners, lights):
            self.assertEqual(data['bindings'][owner], {'graph': 'Interruptor', 'refs': {'luz': light}})
        text = self._terminal(['query', '--plan', str(plan), '--id', 'Interruptor', '--compact'])
        source.write_text(text.replace('luz.alternar', 'luz.apagar'), encoding='utf-8')
        graph['nodes'][-1]['type'] = 'luz.apagar'
        self.assertEqual(json.loads(self._terminal(preview))['data']['graphs']['Interruptor'], graph)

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

    def test_a_set_adds_one_rule_each_and_only_what_is_missing(self):
        plan = self._plan('conjunto')
        house = next(iter(editing.Document(plan, False).buildings))
        wanted = {entry['id']: entry['prontos'] for entry in library.sets()}

        def used(d):
            return Counter(d['origins'][d['bindings'][rule]['graph']]['blueprint'] for rule in d['rules'] if rule in d['bindings'])
        # A planta do projeto já tem as regras da ocorrência (disjuntor, portas, lanterna); elas não contam.
        before = used(json.loads(plan.read_text(encoding='utf-8'))['studio'])
        present, added = set(before), []
        for name in ('@investigacao-basica', '@investigacao-completa'):
            if set(wanted[name]) <= present:  # A ocorrência já traz todas: o conjunto recusa e a planta fica como está.
                err = io.StringIO()
                with contextlib.redirect_stderr(err):
                    self.assertEqual(blueprint.main(['preview', '--plan', str(plan), '--library', name, '--house', house, '--json']), 1)
                self.assertIn('já tem todos', err.getvalue())
                self.assertEqual(used(json.loads(plan.read_text(encoding='utf-8'))['studio']), before)
                continue
            self._apply(plan, self._terminal(['preview', '--plan', str(plan), '--library', name, '--house', house, '--json']))
            d = json.loads(plan.read_text(encoding='utf-8'))['studio']
            added += [ready for ready in wanted[name] if ready not in present]
            present.update(wanted[name])
            self.assertCountEqual(list((used(d) - before).elements()), added)
        doc = editing.Document(plan, False)
        with self.assertRaisesRegex(ValueError, 'já tem todos'):
            studio_module.arrange(doc, copy.deepcopy(studio_module.contents(doc.data)), house, dict(op='blueprint_set', library=name))

    def test_diff_original_e_modificado_depois_de_editar_variavel(self):
        plan = self._plan('diff')
        owner = self._owner(plan)
        self._insert_by_terminal(plan, owner)
        graph = studio_module.load(plan)[0]['bindings'][owner]['graph']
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
