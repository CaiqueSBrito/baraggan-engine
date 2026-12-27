"""Toda recusa que o editor alcança diz como resolver."""
import ast
from pathlib import Path
import unittest

import guide
from structure import Invalid


HERE = Path(__file__).parent
# Repasse do texto de outra falha, que `explain` lê pela causa dela.
RELAYS = {'Falha ao reimportar §; revisão anterior mantida.\n§', 'Não foi possível abrir §: §', '§: §', '§ Use Preparar.'}


def reachable(start):
    """Módulos desta pasta que `start` carrega, direta ou indiretamente."""
    names, seen, queue = {path.stem for path in HERE.glob('*.py')}, {}, [start]
    while queue:
        name = queue.pop()
        if name in seen:
            continue
        seen[name] = tree = ast.parse((HERE / f'{name}.py').read_text(encoding='utf-8'))
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                queue += [alias.name for alias in node.names if alias.name in names]
            elif isinstance(node, ast.ImportFrom) and node.module in names:
                queue.append(node.module)
    return seen


def rendered(node, known):
    """Texto de uma mensagem do código, com `§` no lugar do que só se sabe na hora."""
    if isinstance(node, ast.Constant):
        return str(node.value)
    if isinstance(node, ast.JoinedStr):
        return ''.join(rendered(part, known) for part in node.values)
    if isinstance(node, ast.FormattedValue):
        return rendered(node.value, known) if isinstance(node.value, ast.Name) else '§'
    if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Add):
        return rendered(node.left, known) + rendered(node.right, known)
    if isinstance(node, ast.IfExp):
        return rendered(node.body, known)
    return known.get(node.id, '§') if isinstance(node, ast.Name) else '§'


def messages():
    """(módulo, linha, texto) de cada recusa sem correção à parte."""
    for name, tree in reachable('editor').items():
        known = {node.targets[0].id: str(node.value.value) for node in tree.body if isinstance(node, ast.Assign)
                 and isinstance(node.targets[0], ast.Name) and isinstance(node.value, ast.Constant)}
        for node in ast.walk(tree):
            if not isinstance(node, ast.Call) or not isinstance(node.func, ast.Name) or not node.args:
                continue
            if node.func.id in ('ValueError', 'RuntimeError'):
                yield name, node.lineno, rendered(node.args[0], known)
            elif node.func.id == '_fail' and name == 'species_schema':  # Só monta "caminho: mensagem".
                yield name, node.lineno, f'§: {rendered(node.args[1], known)}'


class GuideTest(unittest.TestCase):
    def test_every_refusal_the_editor_reaches_says_how_to_solve_it(self):
        lost, read = [], 0
        for module, line, text in messages():
            if text == '§' or text in RELAYS:
                continue
            read += 1
            if not guide.ordered(text) and not guide.specific(text, module):
                lost.append(f'{module}.py:{line}: {text}')
        self.assertGreater(read, 400)
        self.assertEqual(lost, [], 'Escreva a correção na mensagem ("causa. Correção.") ou em guide.py')

    def test_message_with_its_own_fix_is_only_split(self):
        self.assertEqual(guide.split('Esta luz pertence à planta. Para apagá-la, use potência 0.'),
                         ('Esta luz pertence à planta.', 'Para apagá-la, use potência 0.'))
        self.assertEqual(guide.split('A planta mudou. Atualize o pacote.'), ('A planta mudou.', 'Atualize o pacote.'))
        self.assertEqual(guide.split('porta sem blueprint; use uma regra da cena'),
                         ('porta sem blueprint', 'Use uma regra da cena'))
        self.assertEqual(guide.split('Escolha a classe.'), ('Escolha a classe.', ''))

    def test_wrapped_refusal_keeps_the_fix_of_its_cause(self):
        try:
            try:
                raise Invalid('casa', 'nome', 'nome repetido', 'Escolha outro nome')
            except Invalid as error:
                raise ValueError(f'Não foi possível abrir x.json: {error}') from error
        except ValueError as error:
            self.assertEqual(guide.explain(error),
                             ('Não foi possível abrir x.json: casa · nome: nome repetido.', 'Escolha outro nome.'))

    def test_system_and_internal_failures_become_sentences(self):
        try:
            open('/nao/existe.json', encoding='utf-8')
        except OSError as error:
            cause, fix = guide.explain(error)
        self.assertEqual(cause, 'O arquivo existe.json não existe.')
        self.assertTrue(fix)
        self.assertIn('defeito da engine', guide.explain(KeyError('npcs'))[1])


if __name__ == '__main__':
    unittest.main()
