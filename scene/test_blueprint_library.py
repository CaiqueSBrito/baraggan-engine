"""Testes da biblioteca de blueprints prontos: cópia, reaproveitamento, recusas e faixas."""
import contextlib
import copy
import io
import json
import os
import re
import shutil
import subprocess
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
        # View.edit remove os padrões dos jogadores ao receber o rascunho da janela.
        studio_module.trim_players(d)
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

    def test_bar_blueprint_lifecycle(self):
        root = Path(__file__).resolve().parents[2]
        fixture = root / 'engine' / 'templates' / 'exemplo' / 'cenas'
        scenes = self.root / 'cenas'
        scenes.mkdir()
        plan = scenes / 'plan.json'
        shutil.copyfile(fixture / plan.name, plan)
        for entry in json.loads(plan.read_text(encoding='utf-8'))['studio']['imports'].values():
            target = scenes / entry['file']
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(fixture / entry['file'], target)
        project_root = self.root
        (project_root / 'projeto.json').write_text(
            json.dumps({'formato': 1, 'nome': 'Prova blueprint', 'planta': plan.name}), encoding='utf-8')
        owner = self._owner(plan)
        _, entities, _ = studio_module.load(plan)
        house = owner.partition('/')[0]
        npc = next(key for key, value in sorted(entities.items())
                   if key.startswith(house + '/') and value.get('kind') == 'npc')
        refs = {'pessoa': npc, 'lugar_manha': owner, 'lugar_tarde': owner, 'lugar_noite': owner}
        private = project_root / 'private'
        private.mkdir()
        env = os.environ.copy()
        env.update(UMBRA_PROJECT=str(private / 'inexistente'), HOME=str(private),
                   XDG_CACHE_HOME=str(private / 'cache'), XDG_CONFIG_HOME=str(private / 'config'),
                   XDG_DATA_HOME=str(private / 'data'), TMPDIR=str(private))
        count = 0

        def run(args, *, text=None, legacy=False, code=0):
            nonlocal count
            if legacy:
                command = ['./engine/run', '--project', str(project_root), 'blueprint']
            elif count % 2:
                command = ['./engine/run', '--project', str(project_root), 'bar', 'blueprint']
            else:
                command = ['./bar', 'blueprint']
                args = [*args, '--project', str(project_root)]
            count += 1
            result = subprocess.run([*command, *args], cwd=root, env=env, input=text,
                                    text=True, capture_output=True)
            self.assertEqual(result.returncode, code, (command, args, result.stdout, result.stderr))
            return result

        def bar(args, *, text=None):
            result = run([*args, '--json'], text=text)
            self.assertEqual(result.stderr, '')
            body = json.loads(result.stdout)
            self.assertIs(body['ok'], True)
            return result.stdout, body

        def snapshot():
            paths = [plan, plan.parent / '.vigilia-history' / plan.name]
            return {str(path): path.read_bytes() if path.exists() else None for path in paths}

        _, catalog = bar(['catalog'])
        self.assertIn('energia.mudar', catalog['data'])
        _, listing = bar(['library', 'list'])
        self.assertIn('quadro-de-luz', [item['id'] for item in listing['data']])
        legacy_list = json.loads(run(['library', 'list', '--json'], legacy=True).stdout)
        self.assertEqual(listing['data'], legacy_list)
        _, definition = bar(['library', 'show', 'quadro-de-luz'])
        self.assertEqual(definition['id'], 'quadro-de-luz')
        _, query = bar(['query'])
        self.assertIn('graphs', query)
        self.assertIn('bindings', query)
        _, valid = bar(['validate'])
        self.assertTrue(valid['valid'])

        before = snapshot()
        proposal_text, proposal = bar(['preview', '--library', 'quadro-de-luz', '--to', owner,
                                       '--set', 'tempo_aviso=6', '--set', 'aviso_ligou=Nova luz'])
        self.assertEqual(snapshot(), before)
        binding = proposal['data']['bindings'][owner]
        graph = binding['graph']
        self.assertEqual(binding['values']['tempo_aviso'], 6)
        self.assertEqual(binding['values']['aviso_ligou'], 'Nova luz')
        bar(['apply', '--proposal', '-'], text=proposal_text)
        _, after_query = bar(['query', '--id', graph])
        self.assertEqual(after_query['bindings'][owner], binding)
        _, original = bar(['library', 'diff', graph])
        self.assertEqual(original['situacao'], 'original')

        edited = copy.deepcopy(after_query['graphs'][graph])
        edited['variables']['aviso_ligou']['valor'] = 'Outro aviso.'
        graph_file = private / 'grafo.json'
        graph_file.write_text(json.dumps(edited, ensure_ascii=False), encoding='utf-8')
        changed_text, changed = bar(['preview', '--id', graph, '--graph', str(graph_file)])
        self.assertEqual(changed['data']['graphs'][graph], edited)
        bar(['apply', '--proposal', '-'], text=changed_text)
        _, modified = bar(['library', 'diff', graph])
        self.assertEqual(modified['situacao'], 'modificado')

        before_refusal = snapshot()
        refusal = run(['apply', '--proposal', '-', '--json'], text=proposal_text, code=1)
        error = json.loads(refusal.stdout)
        self.assertFalse(error['ok'])
        self.assertEqual(error['detail']['code'], 'stale_revision')
        self.assertEqual(refusal.stderr, '')
        self.assertEqual(snapshot(), before_refusal)

        bar(['undo'])
        _, undone = bar(['library', 'diff', graph])
        self.assertEqual(undone['situacao'], 'original')
        bar(['redo'])
        _, redone = bar(['library', 'diff', graph])
        self.assertEqual(redone['situacao'], 'modificado')

        before_preview = snapshot()
        compact = run(['query', '--id', graph, '--compact']).stdout
        legacy_compact = run(['query', '--id', graph, '--compact'], legacy=True).stdout
        self.assertEqual(compact, legacy_compact)
        no_change = run(['preview', '--text', '-', '--json'], text=compact, code=1)
        self.assertFalse(json.loads(no_change.stdout)['ok'])
        self.assertIn('Nenhuma alteração de autoria', no_change.stdout)
        self.assertEqual(no_change.stderr, '')
        self.assertEqual(snapshot(), before_preview)

        edited['variables']['aviso_ligou']['valor'] = 'Aviso pelo texto.'
        _, roundtrip = bar(['preview', '--text', '-'],
                           text=compact.replace('Outro aviso.', 'Aviso pelo texto.'))
        self.assertEqual(roundtrip['data']['graphs'][graph], edited)
        self.assertEqual(snapshot(), before_preview)

        switch_text = '''blueprint 007(luz)
  ao iniciar:
    acender(luz)
  ao acionar:
    alternar(luz)
'''
        switch_proposal, switch_preview = bar(['preview', '--text', '-'], text=switch_text)
        self.assertIn('007', switch_preview['data']['graphs'])
        self.assertEqual(snapshot(), before_preview)
        bar(['apply', '--proposal', '-'], text=switch_proposal)
        _, switch_query = bar(['query', '--id', '007'])
        switch_graph = switch_query['graphs']['007']
        expected = copy.deepcopy(switch_graph)
        for node in expected['nodes']:
            if node['type'] == 'luz.acender':
                node['type'] = 'luz.apagar'
        self.assertNotEqual(expected, switch_graph)
        before_preview = snapshot()
        _, replaced = bar(['preview', '--id', '007', '--replace', 'luz.acender', 'luz.apagar'])
        self.assertEqual(replaced['data']['graphs']['007'], expected)
        _, unchanged = bar(['query', '--id', '007'])
        self.assertEqual(unchanged['revision'], switch_query['revision'])
        self.assertEqual(unchanged['graphs']['007'], switch_graph)
        self.assertEqual(snapshot(), before_preview)

        ref_args = [part for name, value in refs.items() for part in ('--ref', f'{name}={value}')]
        _, routine = bar(['preview', '--library', 'rotina-do-dia', '--to', npc, *ref_args])
        self.assertEqual(routine['data']['bindings'][npc]['refs'], refs)
        self.assertEqual(snapshot(), before_preview)

        legacy_error = run(['library', 'show', 'inexistente', '--json'], legacy=True, code=1)
        bar_error = run(['library', 'show', 'inexistente', '--json'], code=1)
        self.assertEqual(legacy_error.stdout, '')
        self.assertIn('error', json.loads(legacy_error.stderr))
        self.assertEqual(bar_error.stderr, '')
        self.assertFalse(json.loads(bar_error.stdout)['ok'])
        self.assertEqual(snapshot(), before_preview)
        print(f'blueprint={graph} diff={original["situacao"]}/{modified["situacao"]} '
              f'ajustes={binding["values"]} refs={refs} recusa={error["detail"]["code"]} '
              'replace=007:luz.acender->luz.apagar')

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
