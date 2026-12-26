"""Regras da cena e propriedades na autoria: operações, recusas e caminho até o pacote."""
import copy
import json
from pathlib import Path
import shutil
import tempfile
import unittest

import change
import district
import editing
import project
import studio
import test_change


class RulesTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.plan = self._plan('janela')
        self.doc = editing.Document(self.plan, False)
        self.d = copy.deepcopy(studio.contents(self.doc.data))
        self.house = next(iter(self.doc.buildings))

    def _plan(self, name):
        plan = test_change._workspace(self.root / name)[1]
        for link in (plan.parent / 'imports').iterdir():
            link.unlink()
        for entry in json.loads(plan.read_text(encoding='utf-8'))['studio'].get('imports', {}).values():
            shutil.copyfile(project.SCENES / entry['file'], plan.parent / entry['file'])
        return plan

    def arrange(self, op, **fields):
        return studio.arrange(self.doc, self.d, self.house, dict(op=op, **fields))

    def owner(self, kind):
        items = studio.entities(self.doc, self.d)
        return next(name for name in sorted(items) if items[name]['kind'] == kind)

    def refused(self, message, op, **fields):
        before = copy.deepcopy(self.d)
        with self.assertRaisesRegex(ValueError, message):
            self.arrange(op, **fields)
        self.assertEqual(self.d, before)

    def test_rule_is_created_renamed_turned_off_and_removed(self):
        first, = self.arrange('create_rule', name='Trancas à Noite')
        self.assertEqual(first, f'{self.house}/regra/trancas-a-noite')
        self.assertEqual(self.arrange('create_rule', name='trancas a noite'), [first + '-2'])
        self.assertEqual(self.arrange('create_rule'), [f'{self.house}/regra/regra-1'])
        self.assertEqual(self.arrange('create_rule'), [f'{self.house}/regra/regra-2'])
        self.arrange('rule', id=first, name='Trancas', auto=False)
        self.assertEqual(self.d['rules'][first], dict(name='Trancas', auto=False))
        items = studio.validate(self.doc, self.d)
        self.assertEqual(items[first], dict(kind='regra', name='Trancas'))
        self.refused('informe o nome', 'rule', id=first, name=' ')
        self.refused('escolha uma regra', 'rule', id=self.owner('asset'), auto=True)

        self.d['graphs']['g'] = dict(formato=2, edges=[], parameters={}, variables={}, nodes=[
            dict(id='inicio', type='evento.inicio', values={})])
        self.d['bindings'][first] = dict(graph='g', refs={})
        self.arrange('property', id=first, name='peso', value=2)
        studio.validate(self.doc, self.d)
        for owner in list(self.d['rules']):
            self.arrange('remove', id=owner)
        self.assertNotIn(first, self.d['bindings'])
        self.assertFalse({'rules', 'properties'} & self.d.keys())

    def test_rule_refuses_a_blueprint_that_needs_an_object(self):
        rule, = self.arrange('create_rule')
        self.refused('reage a Interruptor', 'blueprint', owner=rule, library='luz-do-interruptor')

    def test_property_follows_the_entity(self):
        owner = self.owner('asset')
        self.arrange('property', id=owner, name='molhado', value=3)
        self.assertEqual(self.d['properties'], {owner: {'molhado': 3.0}})
        twin, = self.arrange('duplicate', id=owner)
        self.assertEqual(self.d['properties'][twin], {'molhado': 3.0})
        self.arrange('remove', id=twin)
        self.assertEqual(self.d['properties'], {owner: {'molhado': 3.0}})
        self.arrange('property', id=owner, name='molhado', value=0)
        self.assertNotIn('properties', self.d)
        self.refused('escolha uma entidade', 'property', id=f'{self.house}/asset/nada', name='x', value=1)
        self.refused('número finito', 'property', id=owner, name='x', value=float('nan'))
        self.d['properties'] = {f'{self.house}/asset/nada': {'x': 1}}
        with self.assertRaisesRegex(ValueError, 'entidade inexistente'):
            studio.validate(self.doc, self.d)

    def test_ready_switch_light_is_put_on_a_switch(self):
        switch, light = self.owner('switch'), self.owner('light')
        self.d['bindings'].pop(switch, None)
        self.arrange('blueprint', owner=switch, library='luz-do-interruptor', refs={'luz': light})
        studio.validate(self.doc, self.d)
        self.assertEqual(self.d['bindings'][switch], dict(graph='Luz do interruptor', refs={'luz': light}))

    def test_terminal_writes_the_same_bytes_as_the_window(self):
        owner, rule = self.owner('asset'), f'{self.house}/regra/chuva'
        operations = [dict(op='create_rule', name='Chuva'), dict(op='rule', id=rule, auto=False),
                      dict(op='property', id=owner, name='molhado', value=1)]
        token = studio.revision(self.doc)
        for operation in operations:
            self.arrange(**operation)
        # A janela recebe o rascunho em JSON, com as chaves em ordem.
        self.doc.publish('apply', self.doc.preview([], studio=json.loads(json.dumps(self.d, sort_keys=True)), token=token))

        plan = self._plan('terminal')
        operations[0]['house'] = self.house
        doc = editing.Document(plan, False)
        doc.publish('apply', json.loads(json.dumps(change._preview(doc, dict(content=operations), None))))
        self.assertEqual(plan.read_bytes(), self.plan.read_bytes())

    def test_house_carries_its_rules_when_copied_and_removed(self):
        path = test_change._workspace(self.root / 'bairro')[0]
        doc = editing.Document(path, neighborhood=True)
        content = copy.deepcopy(studio.contents(doc.data))
        rule, = studio.arrange(doc, content, 'A', dict(op='create_rule', name='Chuva'))
        studio.arrange(doc, content, 'A', dict(op='property', id=rule, name='peso', value=2))
        rows, content = district.edit(copy.deepcopy(doc.data['buildings']), content,
                                      dict(op='duplicate', id='A', position=[-24, 0]), folder=path.parent)
        twin = next(name for name in content['rules'] if name != rule)
        self.assertEqual(content['properties'][twin], {'peso': 2.0})
        content = district.edit(rows, content, dict(op='remove', id='A'), folder=path.parent)[1]
        self.assertEqual((list(content['rules']), list(content['properties'])), ([twin], [twin]))


if __name__ == '__main__':
    unittest.main()
