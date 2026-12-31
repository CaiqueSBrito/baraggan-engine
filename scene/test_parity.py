"""Guarda de paridade entre os comandos do editor e os adaptadores de terminal.

A guarda estrutural descobre despachos nas fontes e compara contra os registros reais de CLI.
A prova de gesto compara o documento candidato do editor com a autoria gravada pelo BAR.
"""
import argparse
import ast
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import animation_cli
import bar_cli
import cast_cli
import change
import pcg_schema
import projects
import species_cli
import vehicle_authoring
import works
from structure import Invalid

SCENE_DIR = Path(__file__).resolve().parent
ENGINE_DIR = SCENE_DIR.parent
AREAS = ('arrange', 'construction', 'district', 'species', 'cast', 'animation', 'occurrence',
         'studio', 'intelligence', 'editor')

EXCEPTIONS = {
    ('editor', 'world-cancel'): 'Só da janela: descarta a proposta de relevo em memória; no terminal a prévia não grava.',
    ('editor', 'world-poll'): 'Só da janela: andamento e entrega da operação de relevo já solicitada.',
    ('editor', 'textures'): 'Só da janela: sonda os arquivos do atlas aberto; o preparo do terminal confere as fontes ao abrir.',
    ('editor', 'world-textures'): 'Só da janela: aplica ao rascunho a mesma atualização de fontes de ./engine/run build --affected.',
    ('editor', 'ready'): 'Só da janela: sonda se a geração em segundo plano do pacote terminou.',
    ('editor', 'stay'): 'Só da janela: cancela a geração em segundo plano do próximo lugar.',
    ('editor', 'show'): 'Só da janela: atualiza a vista 3D e relata erro de geração de pacote.',
    ('editor', 'thumbnail'): 'Só da janela: desenha a miniatura de um modelo no seletor; no terminal, ./engine/run bar catalog resources lista os mesmos modelos.',
    ('editor', 'shaders'): 'Só da janela: recompila shaders Slang para a janela aberta (terminal usa ./engine/run reload shaders).',
    ('editor', 'restore'): 'Só da janela: descarta rascunho em memória e danos simulados; no terminal prévia não grava.',
    ('editor', 'open'): 'Só da janela: troca o lugar aberto na janela (no terminal usa-se --plan/--district; novo bairro entra com district).',
    ('occurrence', 'status'): 'Só da janela: sonda tarefas assíncronas de check/prepare/play; no terminal os comandos são síncronos.',
    ('cast', 'priority'): 'Só da janela: adianta um personagem no preparo em segundo plano dela; no terminal não há preparo ativo.',
    ('cast', 'status'): 'Só da janela: sonda a reconstrução em segundo plano do pacote de elenco; no terminal o comando é síncrono.',
}


def _read_source(name):
    if name == 'run' or name.startswith('src/'):
        return (ENGINE_DIR / name).read_text(encoding='utf-8')
    return (SCENE_DIR / name).read_text(encoding='utf-8')


def _find_func(source, func_name, *, class_name=None):
    tree = ast.parse(source)
    body = tree.body
    if class_name is not None:
        cls = next((node for node in body if isinstance(node, ast.ClassDef) and node.name == class_name), None)
        if cls is None:
            return None
        body = cls.body
    return next((node for node in body if isinstance(node, ast.FunctionDef) and node.name == func_name), None)


def _string_values(node):
    if isinstance(node, ast.Constant) and isinstance(node.value, str):
        return {node.value}
    if isinstance(node, (ast.Tuple, ast.List, ast.Set)):
        return {elt.value for elt in node.elts if isinstance(elt, ast.Constant) and isinstance(elt.value, str)}
    return set()


def _extract_ops(source, func_name, var_names, *, class_name=None):
    func = _find_func(source, func_name, class_name=class_name)
    if func is None:
        return set()
    ops = set()
    for node in ast.walk(func):
        if not isinstance(node, ast.Compare):
            continue
        left = node.left
        for op, right in zip(node.ops, node.comparators):
            if isinstance(op, (ast.Eq, ast.NotEq)):
                if isinstance(left, ast.Name) and left.id in var_names:
                    ops |= _string_values(right)
                elif isinstance(right, ast.Name) and right.id in var_names:
                    ops |= _string_values(left)
            elif isinstance(op, (ast.In, ast.NotIn)):
                if isinstance(left, ast.Name) and left.id in var_names:
                    ops |= _string_values(right)
            left = right
    return ops


def _subcommands(register_fn, root_name):
    parser = argparse.ArgumentParser()
    register_fn(parser.add_subparsers(dest='command', required=True))
    actions = next(a for a in parser._actions if isinstance(a, argparse._SubParsersAction))
    sub = actions.choices[root_name]
    nested = next(a for a in sub._actions if isinstance(a, argparse._SubParsersAction))
    return nested.choices


def _dev_modules(read):
    func = _find_func(read('dev.py'), 'main')
    modules = set()
    for node in ast.walk(func):
        if isinstance(node, ast.For) and isinstance(node.target, ast.Name) and node.target.id == 'module':
            if isinstance(node.iter, (ast.Tuple, ast.List)):
                modules |= {elt.id for elt in node.iter.elts if isinstance(elt, ast.Name)}
    return modules


def _studio_sections_editor(read):
    tree = ast.parse(read('studio.py'))
    sections = set()
    for node in tree.body:
        if isinstance(node, ast.Assign) and any(isinstance(t, ast.Name) and t.id == 'SECTIONS' for t in node.targets):
            sections |= _string_values(node.value)
    entities = _find_func(read('studio.py'), 'entities')
    for node in ast.walk(entities):
        if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Sub) and isinstance(node.right, ast.Set):
            if (isinstance(node.left, ast.Call) and isinstance(node.left.func, ast.Name)
                    and node.left.func.id == 'set' and node.left.args
                    and isinstance(node.left.args[0], ast.Name) and node.left.args[0].id == 'd'):
                sections |= _string_values(node.right)
    validate = _find_func(read('studio.py'), 'validate')
    for node in ast.walk(validate):
        if (isinstance(node, ast.Subscript) and isinstance(node.value, ast.Name) and node.value.id == 'd'
                and isinstance(node.slice, ast.Constant) and isinstance(node.slice.value, str)):
            sections.add(node.slice.value)
        elif (isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute)
                and isinstance(node.func.value, ast.Name) and node.func.value.id == 'd'
                and node.func.attr == 'get' and node.args
                and isinstance(node.args[0], ast.Constant) and isinstance(node.args[0].value, str)):
            sections.add(node.args[0].value)
        elif isinstance(node, ast.Compare):
            left = node.left
            for op, right in zip(node.ops, node.comparators):
                if (isinstance(op, (ast.In, ast.NotIn)) and isinstance(right, ast.Name) and right.id == 'd'
                        and isinstance(left, ast.Constant) and isinstance(left.value, str)):
                    sections.add(left.value)
                left = right
    return sections


def _studio_preview_trimmers(read):
    func = _find_func(read('studio.py'), 'preview')
    trimmers = set()
    for node in ast.walk(func):
        if not isinstance(node, ast.Call):
            continue
        if isinstance(node.func, ast.Name) and node.func.id.startswith('trim_'):
            trimmers.add(node.func.id.removeprefix('trim_'))
        elif (isinstance(node.func, ast.Attribute) and node.func.attr == 'trim'
                and isinstance(node.func.value, ast.Name)):
            trimmers.add(node.func.value.id)
    return trimmers


def _species_cli_ops(read):
    choices = _subcommands(species_cli.register, 'species')
    wrapped = set()
    for sub in choices.values():
        handler = sub.get_default('handler')
        if handler is not None and handler.__closure__:
            wrapped.add(handler.__closure__[0].cell_contents.__name__)
    tree = ast.parse(read('species_cli.py'))
    ops = set()
    for node in tree.body:
        if isinstance(node, ast.FunctionDef) and node.name in wrapped:
            for item in ast.walk(node):
                if isinstance(item, ast.Dict):
                    for key, value in zip(item.keys, item.values):
                        if (isinstance(key, ast.Constant) and key.value == 'op'
                                and isinstance(value, ast.Constant) and isinstance(value.value, str)):
                            ops.add(value.value)
    return ops


def _incident_has_flag(read, flag):
    func = _find_func(read('incident.py'), 'main')
    for node in ast.walk(func):
        if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr == 'add_argument':
            if any(isinstance(arg, ast.Constant) and arg.value == flag for arg in node.args):
                return True
    return False


def _discover_arrange(read):
    discovered = _extract_ops(read('studio.py'), '_arrange', {'op'})
    covered = set(change.CONTENT_SPECS)
    catalog_ops = set(change._catalog()['sections']['content']['operations'])
    assert covered == catalog_ops, f'CONTENT_SPECS diverge do catálogo: {sorted(covered ^ catalog_ops)}'
    return discovered, covered


def _discover_construction(read):
    discovered = _extract_ops(read('construction.py'), 'edit', {'op'}) | _extract_ops(read('partitions.py'), 'edit', {'op'})
    covered = set(works.OPERATIONS) & set(change._catalog()['sections']['construction']['operations'])
    return discovered, covered


def _discover_district(read):
    discovered = _extract_ops(read('district.py'), 'edit', {'op'})
    covered = set(change.DISTRICT_SPECS)
    catalog = change._catalog()['sections']
    catalog_ops = set(catalog['district']['operations'])
    assert covered == catalog_ops, f'DISTRICT_SPECS diverge do catálogo: {sorted(covered ^ catalog_ops)}'
    assert 'district' in change.SHOW_SECTIONS, 'district ausente em SHOW_SECTIONS'
    if 'exterior' in change.STUDIO_SECTIONS and 'exterior' in catalog['studio']['sections']:
        covered.add('exterior')
    return discovered, covered


def _cast_cli_ops(read):
    choices = _subcommands(cast_cli.register, 'cast')
    wrapped = set()
    for sub in choices.values():
        handler = sub.get_default('handler')
        if handler is not None and handler.__closure__:
            wrapped.add(handler.__closure__[0].cell_contents.__name__)
    tree = ast.parse(read('cast_cli.py'))
    ops = set()
    for node in tree.body:
        if isinstance(node, ast.FunctionDef) and node.name in wrapped:
            for item in ast.walk(node):
                if isinstance(item, ast.Dict):
                    for key, value in zip(item.keys, item.values):
                        if (isinstance(key, ast.Constant) and key.value == 'op'
                                and isinstance(value, ast.Constant) and isinstance(value.value, str)):
                            ops.add(value.value)
    return ops


def _discover_cast(read):
    discovered = _extract_ops(read('cast.py'), 'request', {'op'}, class_name='Shelf')
    if 'cast_cli' not in _dev_modules(read):
        return discovered, set()
    return discovered, _cast_cli_ops(read)


def _discover_animation(read):
    tree = ast.parse(read('animation_library.py'))
    mapping = next(node.value for node in tree.body if isinstance(node, ast.Assign)
                   and any(isinstance(target, ast.Name) and target.id == '_OPERATIONS' for target in node.targets))
    discovered = {key.value for key in mapping.keys}
    if 'animation_cli' not in _dev_modules(read):
        return discovered, set()
    return discovered, set(_subcommands(animation_cli.register, 'animation'))


def _discover_species(read):
    discovered = _extract_ops(read('species.py'), 'request', {'op'}, class_name='Shelf')
    if 'species_cli' not in _dev_modules(read):
        return discovered, set()
    return discovered, _species_cli_ops(read)


def _discover_occurrence(read):
    discovered = _extract_ops(read('occurrence_editing.py'), 'request', {'op'}, class_name='Desk')
    parser = works._parser()
    actions = next(a for a in parser._actions if isinstance(a, argparse._SubParsersAction))
    occ_parser = actions.choices['occurrence']
    occ_sub = next(a for a in occ_parser._actions if isinstance(a, argparse._SubParsersAction)).choices
    covered = {name for name in ('list', 'check', 'prepare') if name in occ_sub}
    if {'create', 'update'} <= set(occ_sub):
        covered.add('save')
    run_text = read('run')
    if '== case ]]' in run_text and 'scene/incident.py' in run_text and _incident_has_flag(read, '--ocorrencia'):
        covered.add('play')
    if 'scene/editor.py' in run_text and all(flag in read('editor.py') for flag in ('--campanha', '--inicio', '--continuar-campanha')):
        covered.add('campaign')
    if 'export' in _subcommands(projects.register, 'project'):
        covered.add('export')
    return discovered, covered


def _discover_studio(read):
    discovered = _studio_sections_editor(read)
    catalog = change._catalog()['sections']
    studio_catalog = set(catalog['studio']['sections'])
    covered = set(change.STUDIO_SECTIONS) & studio_catalog
    if 'blueprint' in change.SECTIONS:
        covered |= set(catalog['blueprint']['maps'])
    specs = set(change.CONTENT_SPECS)
    if {'import', 'reimport'} <= specs:
        covered.add('imports')
    if {'prefab', 'instantiate'} <= specs:
        covered.add('prefabs')
    if 'remove' in specs:
        covered.add('removed')
    if 'blueprint' in specs:
        covered.add('origins')
    missing_show = sorted(discovered - set(change.SHOW_SECTIONS))
    assert not missing_show, f'Seções ausentes em SHOW_SECTIONS: {missing_show}'
    trimmers = _studio_preview_trimmers(read)
    missing_trimmers = sorted(trimmers - set(change.STUDIO_TRIMMERS))
    assert not missing_trimmers, f'Aparadores de studio.preview ausentes em STUDIO_TRIMMERS: {missing_trimmers}'
    return discovered, covered


def _cpp_source(read, name):
    return re.sub(r'("(?:\\.|[^"\\])*")|//[^\n]*|/\*.*?\*/', lambda match: match[1] or ' ',
                  read(f'src/editor/{name}'), flags=re.DOTALL)


def _editor_session_ops(read, editor_src):
    ops = _extract_ops(editor_src, 'request', {'command'}, class_name='Session')
    frame = _cpp_source(read, 'editor_frame.cpp')
    space = re.search(r'\bEditor::intelligenceSpace\s*\([^)]*\)\s*\{(.*?)^}', frame,
                            flags=re.DOTALL | re.MULTILINE)
    if space and re.search(r'\brequest\s*\(\s*"intelligence"\s*,\s*house\s*,', space[1]):
        assert 'intelligence' in ops, 'intelligence: Editor::intelligenceSpace envia a ação, mas falta o despacho em Session.request'
    else:
        # O despacho privado de Session não torna o painel acessível na janela.
        ops.discard('intelligence')
    return ops


def _discover_editor(read):
    editor_src = read('editor.py')
    discovered = (
        _editor_session_ops(read, editor_src)
        | _extract_ops(editor_src, 'edit', {'command'}, class_name='View')
        | _extract_ops(editor_src, 'request', {'command'}, class_name='View')
    )
    covered = set()
    modules = _dev_modules(read)
    if 'change' in modules:
        change_sub = _subcommands(change.register, 'change')
        covered |= {name for name in ('preview', 'apply', 'undo', 'redo') if name in change_sub}
        if 'world' in change.SECTIONS and change.WORLD_SPECS:
            if 'preview' in change_sub:
                covered.add('world-preview')
            if 'apply' in change_sub:
                covered.add('world-apply')
            if 'terrain-export' in change_sub:
                covered.add('world-export')
        if 'content' in change.SECTIONS and change.CONTENT_SPECS:
            covered.add('arrange')
        if 'construction' in change.SECTIONS and works.OPERATIONS:
            covered.add('construct')
        if 'district' in change.SECTIONS and change.DISTRICT_SPECS:
            covered.add('district')
    works_actions = next(a for a in works._parser()._actions if isinstance(a, argparse._SubParsersAction))
    if 'occurrence' in works_actions.choices:
        covered.add('occurrence')
    if 'species_cli' in modules and _subcommands(species_cli.register, 'species'):
        covered.add('species')
    if 'cast_cli' in modules and _subcommands(cast_cli.register, 'cast'):
        covered.add('cast')
    if 'animation_cli' in modules and _subcommands(animation_cli.register, 'animation'):
        covered.add('animation')
    if 'vehicle_authoring' in modules and set(_subcommands(vehicle_authoring.register, 'vehicle')) == set(vehicle_authoring.OPERATIONS):
        covered.add('vehicle')
    if 'ai' in bar_cli.REGISTRARS:
        covered.add('intelligence')
    return discovered, covered


def _discover_intelligence(read):
    discovered = set()
    if 'intelligence' in _editor_session_ops(read, read('editor.py')):
        panel = '\n'.join(_cpp_source(read, path.name)
                          for path in sorted((ENGINE_DIR / 'src/editor').glob('intelligence_panel*.cpp')))
        discovered = set(re.findall(r'\{\s*"op"\s*,\s*"([^"]*)"\s*\}', panel))
        assert discovered, 'intelligence: painel ligado sem intents'
        # No terminal, a espera e a interrupção fazem parte de generate.
        cycle = {'generate', 'poll', 'cancel'}
        if discovered & cycle:
            missing = sorted(cycle - discovered)
            assert not missing, f'intelligence: ciclo de geração incompleto no Editor: {missing}'
            discovered.difference_update({'poll', 'cancel'})

    covered = set()
    if 'ai' in bar_cli.REGISTRARS:
        for name, parser in bar_cli._adapter('ai').nodes.items():
            if name.startswith('ai ') and not any(isinstance(action, argparse._SubParsersAction)
                                                  for action in parser._actions):
                op = parser.get_default('op')
                assert isinstance(op, str) and op, f'intelligence: {name} sem operação no BAR'
                covered.add(op)
        assert covered, 'intelligence: ai registrado sem operações no BAR'
    return discovered, covered


DISCOVERERS = {
    'arrange': _discover_arrange,
    'construction': _discover_construction,
    'district': _discover_district,
    'species': _discover_species,
    'cast': _discover_cast,
    'animation': _discover_animation,
    'occurrence': _discover_occurrence,
    'studio': _discover_studio,
    'intelligence': _discover_intelligence,
    'editor': _discover_editor,
}


def _assert_parity(area, discovered, covered):
    assert area in AREAS, f'Área desconhecida: {area}'
    for (exc_area, name), reason in EXCEPTIONS.items():
        assert exc_area in AREAS, f'Área desconhecida em EXCEPTIONS: {(exc_area, name)}'
        assert isinstance(reason, str) and reason.strip(), f'Motivo vazio em EXCEPTIONS para {(exc_area, name)}'
    allowed = {name for (exc_area, name) in EXCEPTIONS if exc_area == area}
    missing = sorted(discovered - covered - allowed)
    stale = sorted(allowed - discovered)
    redundant = sorted(allowed & covered)
    assert not missing, f'{area}: sem cobertura no terminal: {missing}'
    if area == 'intelligence':
        terminal_only = sorted(covered - discovered)
        assert not terminal_only, f'{area}: sem cobertura no Editor: {terminal_only}'
    assert not stale, f'{area}: exceções obsoletas: {stale}'
    assert not redundant, f'{area}: exceções já cobertas no terminal: {redundant}'


def _handler_names(path):
    """Chaves literais de `_HANDLERS` no arquivo, lidas com ast."""
    for node in ast.parse(Path(path).read_text(encoding='utf-8')).body:
        if isinstance(node, ast.Assign) and any(isinstance(t, ast.Name) and t.id == '_HANDLERS' for t in node.targets):
            return {key.value for key in node.value.keys if isinstance(key, ast.Constant)}
    raise AssertionError(f'_HANDLERS ausente em {path}')


def _pcg_graph(links):
    """Grafo mínimo: região -> grade, recursos -> escolha, grade -> escolha, escolha -> instâncias."""
    nodes = {
        'area': dict(kind='region', x=0, y=0, args=dict(rect=[0., 0., 10., 10.])),
        'cells': dict(kind='grid', x=0, y=0, args=dict(spacing=2.)),
        'modelos': dict(kind='resources', x=0, y=0,
                        args=dict(models=[dict(resource='arvore', weight=1., radius=.5)])),
        'escolha': dict(kind='choose', x=0, y=0, args={}),
        'saida': dict(kind='instances', x=0, y=0, args=dict(solid=False)),
    }
    return dict(format=1, seed=1, runtime=False, params={}, nodes=nodes, links=links, output='saida')


class ParityTests(unittest.TestCase):
    def test_exceptions_reference_known_areas_and_reasons(self):
        for (area, name), reason in EXCEPTIONS.items():
            with self.subTest(area=area, name=name):
                self.assertIn(area, AREAS)
                self.assertTrue(reason.strip())

    def test_all_editor_fronts_have_terminal_parity(self):
        for area, discover in DISCOVERERS.items():
            with self.subTest(area=area):
                discovered, covered = discover(_read_source)
                _assert_parity(area, discovered, covered)

    def test_creature_perception_legacy_graph_diagnostic_parity(self):
        import library_blueprints
        import studio
        from editing import Document

        name = 'perception-check'
        modern = library_blueprints.load('criatura-que-ataca')['graph']
        legacy = modern | {
            'nodes': [*modern['nodes'], dict(id='e_jogador', type='alvo.igual', values={}, x=12, y=1024)],
            'edges': [edge for edge in modern['edges'] if edge != ['ev_percebeu.viu_jogador', 'cond_som.teste']] + [
                ['ev_percebeu.alvo', 'e_jogador.a'],
                ['jogador.jogador', 'e_jogador.b'],
                ['e_jogador.resultado', 'cond_som.teste'],
            ],
        }
        live = modern | {'edges': [
            ['ev_percebeu.alvo', 'nome_ataque.alvo'] if edge == ['ev_ataque.criatura', 'nome_ataque.alvo'] else edge
            for edge in modern['edges']
        ]}
        shared = legacy | {'edges': [*legacy['edges'], ['ev_parte.saida', 'cond_som.entrada']]}
        corrected = modern | {'edges': [
            ['ev_percebeu.ponto', 'tocar.em'] if edge == ['ev_percebeu.criatura', 'tocar.em'] else edge
            for edge in modern['edges']
        ]}

        with TemporaryDirectory(prefix='perception-parity-') as directory:
            root = Path(directory).resolve()
            plan = root / 'cenas' / 'plan.json'
            plan.parent.mkdir()
            shutil.copyfile(ENGINE_DIR / 'templates' / 'bairro' / 'cenas' / plan.name, plan)
            (root / 'projeto.json').write_text(
                '{"nome":"Paridade","planta":"plan.json"}', encoding='utf-8')
            isolated = dict(TMPDIR=str(root), UMBRA_CACHE=str(root / 'cache'),
                            UMBRA_CONFIG_DIR=str(root / 'config'), XDG_CACHE_HOME=str(root / 'xdg-cache'),
                            XDG_CONFIG_HOME=str(root / 'xdg-config'), XDG_DATA_HOME=str(root / 'xdg-data'))
            env = dict(os.environ, **isolated, UMBRA_PROJECT=str(root / 'absent'))

            def terminal(*args, body=None, code=0):
                result = subprocess.run(
                    [ENGINE_DIR.parent / 'bar', '--project', root, 'blueprint', *args, '--json'],
                    cwd=ENGINE_DIR.parent, env=env, text=True, capture_output=True, timeout=30,
                    input=json.dumps(body) if body is not None else None)
                self.assertEqual(result.returncode, code, (args, result.stdout, result.stderr))
                return json.loads(result.stdout)

            with patch.dict(os.environ, isolated | dict(UMBRA_PROJECT=str(root))):
                doc = Document(plan)
                data = studio.contents(doc.data)
                revision = studio.revision(doc)
                before = plan.read_bytes()

                def editor_preview(graph):
                    candidate = data | {'graphs': data['graphs'] | {name: graph}}
                    return doc.preview([], studio=candidate, token=revision)

                def terminal_preview(graph, *, code=0):
                    return terminal('preview', '--id', name, '--graph', '-', body=graph, code=code)

                self.assertEqual(terminal_preview(legacy), {'ok': True, **editor_preview(legacy)})
                for graph, endpoint in ((live, 'nome_ataque.alvo'), (shared, 'e_jogador.a')):
                    with self.subTest(endpoint=endpoint):
                        with self.assertRaises(ValueError) as editor_error:
                            editor_preview(graph)
                        result = terminal_preview(graph, code=1)
                        self.assertIs(result['ok'], False)
                        diagnostic = str(editor_error.exception)
                        self.assertEqual(result['error'], diagnostic)
                        self.assertIn(f'Blueprint {name}: ev_percebeu.alvo → {endpoint}', diagnostic)
                        self.assertIn('entidade viva', diagnostic)
                        self.assertEqual(plan.read_bytes(), before)
                        self.assertFalse(doc.history.exists())

                proposal = terminal_preview(corrected)
                self.assertEqual(proposal, {'ok': True, **editor_preview(corrected)})
                self.assertEqual(plan.read_bytes(), before)
                self.assertIs(terminal('apply', '--proposal', '-', body=proposal)['ok'], True)
                self.assertIs(terminal('validate')['valid'], True)
                self.assertEqual(terminal('query', '--id', name)['graphs'], {name: corrected})

    def test_editor_and_terminal_publish_and_refuse_the_same_interview(self):
        from copy import deepcopy

        import authoring
        import project
        import studio
        from editing import Document
        from intelligence_source import source_files

        def editor_preview(doc, npc, dialogue):
            draft = deepcopy(studio.contents(doc.data))
            draft['npcs'][npc].update(dialogue)
            return doc.preview([], studio=draft, token=studio.revision(doc))

        plan = project.PLAN
        with TemporaryDirectory() as directory, patch.dict(os.environ, {'UMBRA_PROJECT': directory}):
            root = Path(directory)
            (root / 'projeto.json').write_text(
                '{"nome": "Paridade", "planta": "janela/plan.json"}', encoding='utf-8')
            paths = [root / 'cenas' / surface / 'district.json' for surface in ('janela', 'terminal')]
            npc_ids = []
            for path in paths:
                path.parent.mkdir(parents=True)
                shutil.copyfile(ENGINE_DIR / 'tests' / 'district.json', path)
                shutil.copyfile(plan, path.with_name('plan.json'))
                proposal = authoring.execute('add', district=path, house='B', category='npc',
                                             name='Ana da sonda', position=[1, 0, 2], yaw=0)
                authoring.execute('apply', district=path, proposal=proposal)
                created, = proposal['created']
                npc_ids.append(created)
            npc, terminal_npc = npc_ids
            self.assertEqual(npc, terminal_npc)
            self.assertFalse(source_files()[0].exists())

            variant = dict(fala='resposta', modo='relato', procedencia='Ouvi de Rui',
                           fonte='B/npc/rui', perfil='morador', confianca_min=0.6)
            question = dict(id='pergunta', title='Luz', text='Não sei.',
                            when=dict(entrevista=dict(fato='luz', variantes=[variant])))
            lines = dict(categories=[dict(name='Relato', lines=[question])],
                         uncategorized=[dict(id='resposta', text='Disseram que ficou acesa.')])
            window, terminal = (Document(path, True) for path in paths)
            files = [*paths, window.history, terminal.history, *(path.with_name('plan.json') for path in paths)]
            before = [path.read_bytes() for path in files]
            window_proposal = editor_preview(window, npc, lines)
            terminal_proposal = authoring.execute('dialogue', district=terminal.path, entity=terminal_npc, lines=lines)
            self.assertEqual([path.read_bytes() for path in files], before)

            window.commit('apply', window_proposal, 'janela')
            authoring.execute('apply', district=terminal.path, proposal=terminal_proposal)
            window, terminal = (Document(path, True) for path in paths)
            self.assertEqual(window.data, terminal.data)
            published = window.data['studio']['npcs'][npc]
            self.assertEqual({field: published[field] for field in lines}, lines)

            saved = [path.read_bytes() for path in files]
            invalid_lines = deepcopy(lines)
            invalid_lines['categories'][0]['lines'][0]['when']['entrevista']['variantes'][0]['fala'] = 'voz-ausente'
            with self.assertRaises(Invalid) as window_error:
                editor_preview(window, npc, invalid_lines)
            with self.assertRaises(Invalid) as terminal_error:
                authoring.execute('dialogue', district=terminal.path, entity=terminal_npc, lines=invalid_lines)
            detail = window_error.exception.detail
            self.assertEqual(detail, terminal_error.exception.detail)
            self.assertEqual(detail['entity'], npc)
            self.assertEqual(detail['field'], 'when.entrevista.variantes[0].fala')
            self.assertEqual([path.read_bytes() for path in files], saved)

    def test_bar_world_gesture_matches_editor_candidate(self):
        from editing import Document
        import studio
        import terrain
        from test_bar_regions import WorldFixture, fingerprint

        fixture = WorldFixture(self)
        previous_project = os.environ.get('UMBRA_PROJECT')
        if previous_project is None:
            self.addCleanup(os.environ.pop, 'UMBRA_PROJECT', None)
        else:
            self.addCleanup(os.environ.__setitem__, 'UMBRA_PROJECT', previous_project)
        os.environ['UMBRA_PROJECT'] = str(fixture.project)

        doc = Document(fixture.world, neighborhood=True)
        before = fingerprint(fixture.world)
        operation = dict(op='stroke', layer='escultura',
                         gesture=dict(tool='raise', path=[[-33, -48]], radius=2, amount=0.5, strength=1, softness=0.5))
        report, candidate = doc.world_preview(operation)
        brush = ('terrain', 'raise', '--radius', '2', '--amount', '0.5', '--at')
        preview = fixture.bar(*brush, '[-33,-48]', '--preview')
        proposal = preview['proposal']
        self.assertEqual(proposal['steps'], [{'world': operation}])
        self.assertEqual(proposal['revision'], report['revision'])
        self.assertEqual(proposal['after'], studio.revision(candidate))
        self.assertEqual(preview['resultados'][0]['world_summary'], report['world_summary'])
        self.assertEqual(fingerprint(fixture.world), before)
        self.assertFalse(doc.history.exists())

        applied = fixture.bar('apply', '--proposal', '-', stdin=json.dumps(proposal), engine=True)
        reopened = Document(fixture.world, neighborhood=True)
        self.assertEqual(applied['revision'], studio.revision(reopened))
        self.assertEqual(reopened.data, candidate.data)
        self.assertEqual(reopened.world['layers'][0]['delta']['31,16'], 0.5)
        self.assertEqual(reopened.world['layers'][1], doc.world['layers'][1])
        self.assertEqual(float(terrain.compose(doc.world, bounds=(31, 16, 31, 16))[0, 0]), 0)
        self.assertEqual(float(terrain.compose(reopened.world, bounds=(31, 16, 31, 16))[0, 0]), 0.5)
        self.assertEqual(float(terrain.compose(reopened.world, bounds=(116, 114, 116, 114))[0, 0]), 0)

        saved = tuple(map(fingerprint, (fixture.world, reopened.history)))
        outside = dict(operation, gesture=dict(operation['gesture'], path=[[99, 0]]))
        with self.assertRaisesRegex(Invalid, 'fora da grade'):
            reopened.world_preview(outside)
        self.assertIn('fora da grade', fixture.bar(*brush, '[99,0]', '--preview', ok=False)['error'])
        stale = fixture.bar('apply', '--proposal', '-', stdin=json.dumps(proposal), engine=True, ok=False)
        self.assertEqual(stale['detail']['code'], 'stale_revision')
        self.assertEqual(tuple(map(fingerprint, (fixture.world, reopened.history))), saved)
        self.assertEqual(Document(fixture.world, neighborhood=True).data, candidate.data)

    def test_biome_rolling_resistance_matches_editor_preview_and_history(self):
        from editing import Document
        import studio
        import terrain_block
        from test_bar_regions import WorldFixture, fingerprint

        fixture = WorldFixture(self)
        before = fingerprint(fixture.world)
        author = ('surface', 'biome', '--surface')
        legacy = dict(id='suelo', source='engine', file='terra-batida', meters=2,
                      opengl=False, dry=.74, wet=.54, step='step_ground')
        soil = dict(legacy, rolling_dry=.035, rolling_wet=.085)
        # Um material legado e outro autorado juntos: a versão anterior não ganha campos por inferência.
        surface = dict(palette=[soil, dict(legacy, id='legado')], base='suelo', rules=[], water=[])
        with patch.dict(os.environ, {'UMBRA_PROJECT': str(fixture.project)}):
            doc = Document(fixture.world, neighborhood=True)
            report, candidate = doc.world_preview(dict(op='biome-set', surface=surface))
            preview = fixture.bar(*author, json.dumps(surface), '--preview')
            proposal = preview['proposal']
            self.assertEqual((proposal['revision'], proposal['after']), (report['revision'], studio.revision(candidate)))
            self.assertEqual(fingerprint(fixture.world), before)
            self.assertFalse(doc.history.exists())

            for malformed, message in (({**legacy, 'rolling_dry': .035}, 'resistência de rodagem incompleta'),
                                       ({**soil, 'rolling_wet': 1.01}, 'rolling_wet')):
                bad = dict(surface, palette=[malformed])
                with self.subTest(rolling=malformed):
                    with self.assertRaisesRegex(Invalid, message):
                        doc.world_preview(dict(op='biome-set', surface=bad))
                    rejected = fixture.bar(*author, json.dumps(bad), '--preview', ok=False)
                    self.assertIn(message, rejected['error'])
                    self.assertEqual(fingerprint(fixture.world), before)
                    self.assertFalse(doc.history.exists())

            fixture.bar('apply', '--proposal', '-', stdin=json.dumps(proposal), engine=True)
            reopened = Document(fixture.world, neighborhood=True)
            self.assertEqual(reopened.data, candidate.data)
            expected = [dict(id='suelo', step='step_ground', dry=.74, wet=.54, rolling_dry=.035, rolling_wet=.085),
                        dict(id='legado', step='step_ground', dry=.74, wet=.54)]
            self.assertEqual(terrain_block.palette(reopened.world), expected)
            fixture.bar('undo', engine=True)
            self.assertEqual(Document(fixture.world, neighborhood=True).world, doc.world)
            fixture.bar('redo', engine=True)
            self.assertEqual(terrain_block.palette(Document(fixture.world, neighborhood=True).world), expected)

    def test_bar_authoring_parity(self):
        from editing import Document
        import studio

        temp = TemporaryDirectory(prefix='bar-authoring-', dir=os.environ.get('TMPDIR', '/var/tmp'))
        self.addCleanup(temp.cleanup)
        root = Path(temp.name).resolve()
        scenes = root / 'cenas'
        scenes.mkdir()
        world = scenes / 'mundo.json'
        world.write_text('{"format":1,"buildings":[]}', encoding='utf-8')
        shutil.copyfile(ENGINE_DIR / 'templates' / 'bairro' / 'cenas' / 'plan.json', scenes / 'plan.json')
        (root / 'projeto.json').write_text(
            '{"nome":"BAR","planta":"plan.json","mundo":"mundo.json"}', encoding='utf-8')

        isolated = dict(TMPDIR=str(root), UMBRA_CACHE=str(root / 'cache'),
                        UMBRA_CONFIG_DIR=str(root / 'config'), XDG_CACHE_HOME=str(root / 'xdg-cache'),
                        XDG_CONFIG_HOME=str(root / 'xdg-config'), XDG_DATA_HOME=str(root / 'xdg-data'))
        # Se a entrada ignorar --project, deve falhar sem consultar o projeto original.
        cli_env = dict(os.environ, **isolated, UMBRA_PROJECT=str(root / 'absent'))

        def bar(*args, engine=False, body=None):
            entry = (ENGINE_DIR / 'run', '--project', root, 'bar') if engine else (
                ENGINE_DIR.parent / 'bar', '--project', root)
            result = subprocess.run([*entry, *args, '--json'], cwd=ENGINE_DIR.parent, env=cli_env,
                                    input=json.dumps(body) if body is not None else None,
                                    text=True, capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0, f'{args}: {result.stdout}\n{result.stderr}')
            response = json.loads(result.stdout)
            self.assertIs(response['ok'], True, (args, response))
            return response

        bar('world', 'create', '--size', '16x16', '--spacing', '1', '--grid-region', '8')
        catalog = bar('catalog')['commands']
        self.assertEqual(bar('catalog', engine=True)['commands'], catalog)
        for command in ('terrain smooth', 'terrain ramp', 'terrain noise-brush', 'terrain sample', 'terrain estimate',
                        'world spawn', 'world enable', 'layer add', 'occurrence parking'):
            with self.subTest(command=command):
                self.assertIn(command, catalog)
                self.assertTrue(catalog[command].strip())
                words = command.split()
                help_data = bar(*words, '--help')
                self.assertEqual(help_data, dict(ok=True, command=command, help=catalog[command]))
                self.assertEqual(bar('help', *words, engine=True), help_data)

        # A receita usa os comandos públicos; os gestos do Editor não vêm da proposta BAR.
        gestures = [
            (dict(cmd='terrain ramp', path=[[-6, -5], [-3, -5]], heights=[0, 3], radius=1.5, softness=.25),
             dict(op='stroke', layer='escultura',
                  gesture=dict(tool='ramp', path=[[-6, -5], [-3, -5]], heights=[0, 3],
                               radius=1.5, strength=1, softness=.25))),
            (dict(cmd='terrain smooth', at=[-3, -5], radius=1.5, strength=.75),
             dict(op='stroke', layer='escultura',
                  gesture=dict(tool='smooth', path=[[-3, -5]], radius=1.5, strength=.75, softness=.5))),
            (dict(cmd='terrain noise-brush', at=[5, -4], radius=1.5, seed=42, frequency=.13, amplitude=1),
             dict(op='stroke', layer='escultura',
                  gesture=dict(tool='noise', path=[[5, -4]], radius=1.5, strength=1, softness=.5,
                               seed=42, frequency=.13, amplitude=1))),
            (dict(cmd='world spawn', at=[4, 4]), dict(op='spawn', xz=[4, 4])),
            (dict(cmd='layer add', layer='detalhe'), dict(op='finish-add', layer='detalhe')),
            (dict(cmd='world enable', enabled=False), dict(op='enable', enabled=False)),
        ]
        with patch.dict(os.environ, isolated | dict(UMBRA_PROJECT=str(root))):
            doc = Document(world, neighborhood=True)
            before = world.read_bytes(), doc.history.read_bytes()
            preview = bar('run', '-', '--preview', body=[step for step, _ in gestures])
            proposal = preview['proposal']
            self.assertEqual(proposal['revision'], studio.revision(doc))
            self.assertEqual(proposal['steps'], [dict(world=operation) for _, operation in gestures])
            self.assertEqual(len(preview['resultados']), len(gestures))
            candidate = doc
            for (step, operation), result in zip(gestures, preview['resultados']):
                report, candidate = candidate.world_preview(operation)
                self.assertEqual(result['world_summary'], report['world_summary'], step['cmd'])
            self.assertEqual((world.read_bytes(), doc.history.read_bytes()), before)

            revision = studio.revision(candidate)
            self.assertEqual(proposal['after'], revision)
            applied = bar('apply', '--proposal', '-', engine=True, body=proposal)
            reopened = Document(world, neighborhood=True)
            self.assertEqual(reopened.data, candidate.data)
            self.assertEqual(studio.revision(reopened), revision)
            self.assertEqual(applied['revision'], revision)

    def test_vehicle_editor_and_terminal_share_preview_and_undo(self):
        from copy import deepcopy
        from editor import Session
        import struct
        from test_legacy_fixture import SOURCE

        with TemporaryDirectory(prefix='vehicle-parity-') as directory:
            root = Path(directory).resolve()
            session_dir = root / 'session'
            session_dir.mkdir()
            scenes = root / 'cenas'
            scenes.mkdir()
            models = root / 'modelos'
            models.mkdir()
            shutil.copyfile(ENGINE_DIR / 'templates' / 'bairro' / 'cenas' / 'plan.json',
                            scenes / 'plan.json')
            (root / 'projeto.json').write_text(
                json.dumps(dict(nome='Paridade', planta='plan.json', veiculo='modelos/veiculo.json')),
                encoding='utf-8')
            source_path = SOURCE / json.loads((SOURCE / 'projeto.json').read_bytes())['veiculo']
            definition = json.loads(source_path.read_bytes())
            source_model = source_path.parent / definition['modelo']
            model = models / source_model.name
            definition['modelo'] = model.name
            ficha = models / 'veiculo.json'
            ficha.write_text(json.dumps(definition, ensure_ascii=False), encoding='utf-8')
            shutil.copyfile(source_model, model)
            before = ficha.read_bytes(), model.read_bytes()
            history = root / '.umbra' / 'veiculos'
            isolated = dict(TMPDIR=str(root), UMBRA_CACHE=str(root / 'cache'),
                            UMBRA_CONFIG_DIR=str(root / 'config'), XDG_CACHE_HOME=str(root / 'xdg-cache'),
                            XDG_CONFIG_HOME=str(root / 'xdg-config'), XDG_DATA_HOME=str(root / 'xdg-data'))
            cli_env = dict(os.environ, **isolated, UMBRA_PROJECT=str(root / 'absent'))

            def terminal(op, *args):
                result = subprocess.run(
                    ['./engine/run', '--project', str(root), 'vehicle', op, *args, '--json'],
                    cwd=ENGINE_DIR.parent, env=cli_env, text=True, capture_output=True, timeout=20)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                return json.loads(result.stdout)

            with patch.dict(os.environ, isolated | dict(UMBRA_PROJECT=str(root))), \
                    Session(session_dir, progressive=True) as session:
                def window(request):
                    frame = session.request('vehicle', 0, [json.dumps(request)])
                    self.assertGreaterEqual(len(frame), 4)
                    self.assertEqual(struct.unpack('<I', frame[:4])[0], len(frame) - 4)
                    return json.loads(frame[4:])

                first = window(dict(op='show'))
                self.assertEqual(first, terminal('show'))
                identity = first['definition']['conducao']['id']
                self.assertTrue(identity)
                revision = first['revision']
                inspected = window(dict(op='inspect', revision=revision, file=str(model)))
                self.assertEqual(inspected, terminal('inspect', '--revision', revision, '--file', str(model)))
                self.assertTrue(inspected['materials'])
                self.assertIn(first['definition']['vidro'][0], inspected['materials'])
                self.assertIn(first['definition']['partes'][0]['no'], inspected['pivots'])

                proposal = deepcopy(first['definition'])
                proposal['conducao']['final_drive'] *= 1.1
                proposal_path = root / 'proposta.json'
                proposal_path.write_text(json.dumps(proposal), encoding='utf-8')
                preview = window(dict(op='preview', revision=revision, definition=proposal))
                self.assertEqual(preview, terminal('preview', '--revision', revision,
                                                   '--definition', str(proposal_path)))
                self.assertEqual(preview['definition'], proposal)
                self.assertEqual(preview['trial']['wheelbase'], first['trial']['wheelbase'])
                self.assertEqual(preview['pivots'], first['pivots'])
                self.assertTrue(all(after < before_speed for after, before_speed in
                                    zip(preview['trial']['kmh'], first['trial']['kmh'])))
                self.assertEqual((ficha.read_bytes(), model.read_bytes()), before)
                self.assertFalse(history.exists())

                applied = window(dict(op='apply', revision=revision, definition=proposal))
                self.assertNotEqual(applied['revision'], revision)
                published = terminal('show')
                self.assertEqual(published, applied)
                self.assertEqual(published['definition'], proposal)
                self.assertEqual(published['definition']['conducao']['id'], identity)
                undone = terminal('undo', '--revision', applied['revision'])
                self.assertEqual(undone['revision'], revision)
                restored = window(dict(op='show'))
                self.assertEqual(restored['revision'], revision)
                self.assertEqual(restored['definition'], first['definition'])
                self.assertEqual(model.read_bytes(), before[1])

    def test_bar_complete_catalog_parity(self):
        import importlib
        import bar_snap
        import blueprint
        import intelligence_cli
        import live
        from test_bar_regions import ROOT, WorldFixture

        def paths(parser, prefix=''):
            for action in parser._actions:
                if isinstance(action, argparse._SubParsersAction):
                    for name, child in action.choices.items():
                        path = f'{prefix} {name}'.strip()
                        yield path
                        yield from paths(child, path)

        parser = argparse.ArgumentParser()
        registrars = parser.add_subparsers()
        for register in (live.register, vehicle_authoring.register, animation_cli.register, intelligence_cli.register):
            register(registrars)
        expected = set(paths(parser))
        expected.add('blueprint')
        expected.update(paths(blueprint._parser(), 'blueprint'))

        parser = argparse.ArgumentParser()
        change.register(parser.add_subparsers())
        legacy = {
            'change terrain-new': 'Atendido por world create.',
            'change terrain-estimate': 'Atendido por terrain estimate.',
            'change terrain-sample': 'Atendido por terrain sample.',
            'change terrain-export': 'Atendido por terrain export.',
        }
        change_paths = set(paths(parser)) - {'change'}
        self.assertLessEqual(set(legacy), change_paths)
        change_paths -= legacy.keys()
        expected.update(change_paths)
        expected.update(name.removeprefix('change ') for name in change_paths if name != 'change catalog')
        expected.update(bar_snap._COMMANDS)
        for path in sorted(SCENE_DIR.glob('bar_cmd_*.py')):
            expected.update(importlib.import_module(path.stem).COMMANDS)
        expected.update(('catalog', 'catalog resources', 'run'))

        fixture = WorldFixture(self)
        fixture.env['UMBRA_PROJECT'] = str(fixture.root / 'absent')
        project = str(fixture.project)
        entries = (
            (str(ROOT / 'bar'), '--project', project),
            (str(ROOT / 'bar'), f'--project={project}'),
            (str(ROOT / 'bar'),),
            (str(ENGINE_DIR / 'run'), '--project', project, 'bar'),
            (str(ENGINE_DIR / 'run'), f'--project={project}', 'bar'),
            (str(ENGINE_DIR / 'run'), 'bar'),
        )

        def response(entry, args, *, ok=True, stdin=None):
            result = fixture.run(*entry, *args, '--json', stdin=stdin)
            self.assertEqual(result.stderr, '', fixture.diagnostic(result))
            return fixture.response(result, ok=ok)

        catalogs = []
        for entry in (entries[0], entries[3]):
            catalog = response(entry, ('catalog',))['commands']
            self.assertSetEqual(set(catalog), expected)
            catalogs.append(catalog)
            root_help = response(entry, ('--help',))
            self.assertIsNone(root_help['command'])
            self.assertIn('catalog', root_help['help'])
            for command, flag in (('vehicle', 'show'), ('vehicle apply', '--revision'),
                                  ('animation set', '--trim'), ('blueprint library', 'list'),
                                  ('blueprint library show', 'ID'), ('live act walk', '--to')):
                help_data = response(entry, (*command.split(), '--help'))
                self.assertEqual(help_data['command'], command)
                self.assertIn(flag, help_data['help'])
            refused = response(entry, ('vehicle', 'apply', '--unknown'), ok=False)
            self.assertIn('--revision', refused['error'])
            before = fixture.world.read_bytes()
            refused = response(entry, ('run', '-'), ok=False,
                               stdin=json.dumps({'steps': [{'cmd': 'vehicle apply'}]}))
            self.assertIn('receita', refused['error'].lower())
            self.assertEqual(fixture.world.read_bytes(), before)
        self.assertEqual(catalogs[0], catalogs[1])

        for entry, suffix in ((entries[0], ()), (entries[1], ()),
                              (entries[2], ('--project', project)),
                              (entries[2], (f'--project={project}',)),
                              (entries[3], ()), (entries[4], ()),
                              (entries[5], ('--project', project)),
                              (entries[5], (f'--project={project}',))):
            with self.subTest(entry=entry, suffix=suffix):
                result = response(entry, ('vehicle', 'show', *suffix))
                self.assertIsNone(result['definition'])

        groups = {name.split()[0] for name in expected}
        print(f'BAR catálogo: {len(expected)} nomes, {len(groups)} grupos')

    def test_bar_live_argparse_parity(self):
        import live
        from test_bar_regions import ROOT, WorldFixture

        def paths(parser, prefix=''):
            for action in parser._actions:
                if isinstance(action, argparse._SubParsersAction):
                    for name, child in action.choices.items():
                        path = f'{prefix} {name}'.strip()
                        yield path
                        yield from paths(child, path)

        parser = argparse.ArgumentParser()
        live.register(parser.add_subparsers(required=True))
        expected = set(paths(parser))
        fixture = WorldFixture(self)
        fixture.env['UMBRA_PROJECT'] = str(fixture.root / 'absent')
        project = str(fixture.project)
        entries = (
            (ROOT / 'bar', '--project', project),
            (ROOT / 'bar', f'--project={project}'),
            (ENGINE_DIR / 'run', '--project', project, 'bar'),
            (ENGINE_DIR / 'run', 'bar', '--project', project),
            (ENGINE_DIR / 'run', f'--project={project}', 'bar'),
            (ENGINE_DIR / 'run', 'bar', f'--project={project}'),
        )
        for entry in (entries[0], entries[2]):
            with self.subTest(entry=entry, step='catalog'):
                commands = fixture.response(fixture.run(*entry, 'catalog', '--json'))['commands']
                self.assertSetEqual({name for name in commands if name.split()[0] == 'live'}, expected)
                for command, flag in (('live drive', '--seconds'), ('live animation', '--npc'),
                                      ('live act walk', '--to')):
                    help_data = fixture.response(fixture.run(*entry, *command.split(), '--help', '--json'))
                    self.assertEqual(help_data['command'], command)
                    self.assertIn(f'./bar {command}', help_data['help'])
                    self.assertIn(flag, help_data['help'])

        for entry in entries:
            with self.subTest(entry=entry, step='project'):
                # O projeto herdado não existe; só a seleção certa chega ao runtime sem sessão.
                offline = fixture.response(fixture.run(*entry, 'live', 'status', '--json'), ok=False)
                self.assertIn('Sem janela de desenvolvimento', offline['error'])
        for entry in (entries[0], entries[2]):
            for args, flag in ((('drive', '--seconds', '1', '--throt', '.5'), '--throt'),
                               (('animation',), '--npc'),
                               (('act', 'walk', '--to', '1'), '--to')):
                with self.subTest(entry=entry, args=args):
                    refused = fixture.response(fixture.run(*entry, 'live', *args, '--json'), ok=False)
                    self.assertIn(flag, refused['error'])
                    self.assertNotIn('Sem janela de desenvolvimento', refused['error'])

    def test_bar_region_and_benchmark_catalog_parity(self):
        from test_bar_regions import WorldFixture

        fixture = WorldFixture(self)
        catalog = fixture.bar('catalog')['commands']
        self.assertEqual(fixture.bar('catalog', engine=True)['commands'], catalog)
        for command in ('region dependencies', 'region inspect', 'region rebuild', 'bench streaming', 'bench world',
                        'bench startup', 'region list'):
            with self.subTest(command=command):
                self.assertIn(command, catalog)
                words = command.split()
                help_data = fixture.bar(*words, '--help')
                self.assertEqual(help_data, dict(ok=True, command=command, help=catalog[command]))
                self.assertEqual(fixture.bar('help', *words, engine=True), help_data)

    def test_world_handlers_match_terminal_catalog(self):
        operations = change._catalog_section('world')['operations']
        handlers = {*_handler_names(SCENE_DIR / 'terrain_ops.py'), *_handler_names(SCENE_DIR / 'pcg_ops.py')}
        self.assertSetEqual(handlers, set(operations))
        for name, spec in operations.items():
            with self.subTest(operation=name):
                self.assertFalse(set(spec['required']) & set(spec['optional']))

    def test_pcg_graph_links_are_typed(self):
        world = dict(id='mundo', grid=dict(origin=[0., 0.], size=[20., 20.], spacing=2., region=5))
        catalog = json.loads(json.dumps(change._catalog_section('world')['pcg_catalog']))
        self.assertEqual(catalog, pcg_schema.CATALOG)
        good = [['area', 'cells', 'area'], ['cells', 'escolha', 'points'], ['modelos', 'escolha', 'models'],
                ['escolha', 'saida', 'points']]
        orders = pcg_schema.validate_graphs(world, {'casa': _pcg_graph(good)})
        self.assertEqual(orders['casa'][-1], 'saida')
        swapped = [['area', 'cells', 'area'], ['cells', 'escolha', 'models'], ['modelos', 'escolha', 'points'],
                   ['escolha', 'saida', 'points']]
        with self.assertRaises(Invalid):
            pcg_schema.validate_graphs(world, {'casa': _pcg_graph(swapped)})

    def test_creatures_section_is_covered_in_studio_and_change(self):
        discovered, covered = _discover_studio(_read_source)
        self.assertIn('creatures', discovered)
        self.assertIn('creatures', covered)
        self.assertIn('creatures', change.SHOW_SECTIONS)


@unittest.skipUnless(
    os.environ.get('UMBRA_PROJECT') and os.environ.get('VIGILIA_TEST_ANIMATION_NPC'),
    'Exige fixture isolada com live pausado e percurso de animação executado',
)
class AnimationLiveParityTests(unittest.TestCase):
    def test_snapshot_and_unknown_npc(self):
        import live
        import subprocess

        npc = os.environ['VIGILIA_TEST_ANIMATION_NPC']
        status = live.request('status')
        self.assertIs(status['paused'], True)
        tick = status['tick']
        events = live.request('events')['events']
        snapshot = live.request('animation', npc=npc)

        def cli(actor):
            return subprocess.run(
                [str(ENGINE_DIR / 'run'), 'live', 'animation', '--npc', actor, '--json'],
                capture_output=True, text=True, encoding='utf-8', timeout=60,
            )

        result = cli(npc)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout), snapshot)
        self.assertEqual(snapshot['controller'], 'percurso')
        self.assertTrue(any(state['id'] == 'marcha' and state['active'] for state in snapshot['states']))
        self.assertEqual(snapshot['parameters']['aceno']['type'], 'bool')
        self.assertIsInstance(snapshot['parameters']['aceno']['value'], bool)
        self.assertTrue(any(layer['id'] == 'saudar' for layer in snapshot['layers']))
        markers = [event for event in snapshot['events']
                   if event['kind'] == 'marker' and event['marker'] == 'saudacao'
                   and event['source'] == 'saudar' and event['layer']]
        self.assertEqual(len(markers), 1)
        self.assertIs(snapshot['paused'], True)
        self.assertEqual(snapshot['tick'], tick)
        if snapshot['pose_status'] == 'evaluated':
            self.assertEqual(len(snapshot['pose']['feet']), 3)
            self.assertIn('left', snapshot['contacts'])
            self.assertIn('right', snapshot['contacts'])
            self.assertIn('feet', snapshot['ik'])
        else:
            self.assertIn(snapshot['pose_status'], ('absent', 'reused'))
            self.assertIsNone(snapshot['pose'])
            self.assertIsNone(snapshot['contacts'])
            self.assertIsNone(snapshot['ik'])

        unknown = f'{npc}/nao-existe-10c'
        refused = cli(unknown)
        self.assertEqual(refused.returncode, 1, refused.stderr)
        error = json.loads(refused.stderr)
        self.assertIs(error['ok'], False)
        self.assertIn('NPC inexistente', error['error'])
        self.assertIn(unknown, error['error'])

        self.assertEqual(live.request('animation', npc=npc), snapshot)
        status_after = live.request('status')
        self.assertIs(status_after['paused'], True)
        self.assertEqual(status_after['tick'], tick)
        self.assertEqual(live.request('events')['events'], events)


class ParityGuardTests(unittest.TestCase):
    def _reader_with(self, filename, transform):
        def reader(name):
            text = _read_source(name)
            return transform(text) if name == filename else text
        return reader

    def test_injected_operations_fail_naming_the_item(self):
        cases = [
            ('arrange', 'studio.py',
             "if op == 'create_light':",
             "if op == 'teleporte_ficticio':\n        return []\n    if op == 'create_light':",
             'teleporte_ficticio'),
            ('construction', 'construction.py',
             "if op == 'room':",
             "if op == 'telhado_ficticio':\n        return result\n    if op == 'room':",
             'telhado_ficticio'),
            ('district', 'district.py',
             "if op == 'create':",
             "if op == 'lote_ficticio':\n        return buildings, content\n    if op == 'create':",
             'lote_ficticio'),
            ('species', 'species.py',
             "if op == 'list':",
             "if op == 'clonar_ficticio':\n            return {}\n        if op == 'list':",
             'clonar_ficticio'),
            ('cast', 'cast.py',
             "if op == 'list':",
             "if op == 'exportar_ficticio':\n            return {}\n        if op == 'list':",
             'exportar_ficticio'),
            ('animation', 'animation_library.py',
             "'inspect': _inspect,",
             "'inspecionar_ficticio': _inspect, 'inspect': _inspect,",
             'inspecionar_ficticio'),
            ('occurrence', 'occurrence_editing.py',
             "if op == 'save':",
             "if op == 'arquivar_ficticio':\n            return {}\n        if op == 'save':",
             'arquivar_ficticio'),
            ('studio', 'studio.py',
             "'ambients', 'players', 'life'",
             "'ambients', 'players', 'life', 'clima_ficticio'",
             'clima_ficticio'),
            ('editor', 'editor.py',
             "if command == 'stay':",
             "if command == 'gravar_video_ficticio':\n            return b''\n        if command == 'stay':",
             'gravar_video_ficticio'),
        ]
        for area, filename, target, replacement, expected in cases:
            with self.subTest(area=area, expected=expected):
                source = _read_source(filename)
                self.assertIn(target, source)
                reader = self._reader_with(filename, lambda text, t=target, r=replacement: text.replace(t, r, 1))
                with self.assertRaises(AssertionError) as failure:
                    discovered, covered = DISCOVERERS[area](reader)
                    _assert_parity(area, discovered, covered)
                self.assertIn(expected, str(failure.exception))

    def test_stale_exception_is_reported(self):
        target = "        if command == 'stay':\n            self.stay()\n            return b''\n"
        source = _read_source('editor.py')
        self.assertIn(target, source)
        reader = self._reader_with('editor.py', lambda text: text.replace(target, '', 1))
        with self.assertRaises(AssertionError) as failure:
            discovered, covered = DISCOVERERS['editor'](reader)
            _assert_parity('editor', discovered, covered)
        self.assertIn('stay', str(failure.exception))


class ClimateLaunchParity(unittest.TestCase):
    def test_terminal_and_active_project_share_index_but_external_package_does_not(self):
        import os
        import launch
        import climate_assets as assets
        import pack
        import animation_controller_prepare
        import project
        from unittest import mock

        def run(arguments):
            with self.assertRaises(SystemExit) as exit:
                launch.main(arguments)
            self.assertEqual(exit.exception.code, 0)

        key = 'BARAGGAN_CLIMATE_MANIFEST'
        with TemporaryDirectory() as directory:
            index = Path(directory) / 'panoramas.json'
            other = str(Path(directory) / 'other')
            with (mock.patch.dict(os.environ, {key: 'herdado'}),
                  mock.patch.object(assets, 'manifest_path', return_value=index) as manifest,
                  mock.patch.object(launch, 'WINDOWS', False),
                  mock.patch.object(launch.os, 'execve', side_effect=SystemExit(0)) as execute,
                  mock.patch.object(pack, 'ensure'),
                  mock.patch.object(animation_controller_prepare, 'ensure'),
                  mock.patch.object(project, 'world_path', return_value=None),
                  mock.patch.object(project, 'BUILD', Path(directory), create=True)):
                run(['--headless'])
                env = execute.call_args.args[2]
                self.assertEqual(env, assets.runtime_env())
                self.assertEqual(env[key], str(index))

                for arguments in (['--packages', other, '--headless'],
                                  [f'--packages={other}', '--headless'],
                                  ['--jogo', other, '--headless']):
                    manifest.reset_mock()
                    run(arguments)
                    self.assertNotIn(key, execute.call_args.args[2])
                    manifest.assert_not_called()

                manifest.return_value = None
                run(['--headless'])
                self.assertNotIn(key, execute.call_args.args[2])
                self.assertNotIn(key, assets.runtime_env())


if __name__ == '__main__':
    unittest.main()
