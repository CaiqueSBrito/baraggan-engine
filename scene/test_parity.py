"""Guarda de paridade entre os comandos do editor e os adaptadores de terminal.

Descobre operações, seções e comandos lendo os arquivos-fonte com `ast` (sem importar
`editor`, `species`, `numpy` nem usar `re`) e compara contra os registros reais de CLI.
"""
import argparse
import ast
import json
from pathlib import Path
import unittest

import animation_cli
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
AREAS = ('arrange', 'construction', 'district', 'species', 'cast', 'animation', 'occurrence', 'studio', 'editor')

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
    if name == 'run':
        return (ENGINE_DIR / 'run').read_text(encoding='utf-8')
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


def _discover_editor(read):
    editor_src = read('editor.py')
    discovered = (
        _extract_ops(editor_src, 'request', {'command'}, class_name='Session')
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


if __name__ == '__main__':
    unittest.main()
