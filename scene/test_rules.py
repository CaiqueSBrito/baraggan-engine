"""Regras da cena e propriedades na autoria: operações, recusas e caminho até o pacote."""
import copy
import json
from pathlib import Path
import shutil
import tempfile
import unittest

import architecture
import change
import construction
import district
import editing
import project
import stage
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
        self.d.pop('properties', None) # As da planta.
        first, = self.arrange('create_rule', name='Trancas à Noite')
        self.assertEqual(first, f'{self.house}/regra/trancas-a-noite')
        self.assertEqual(self.arrange('create_rule', name='trancas a noite'), [first + '-2'])
        self.assertEqual(self.arrange('create_rule'), [f'{self.house}/regra/regra-1'])
        self.assertEqual(self.arrange('create_rule'), [f'{self.house}/regra/regra-2'])
        self.arrange('rule', id=first, name='Trancas', auto=False)
        self.assertEqual(self.d['rules'][first], dict(name='Trancas', auto=False))
        self.arrange('rule', id=first, free=True)
        self.assertEqual(self.d['rules'][first], dict(name='Trancas', auto=False, free=True))
        self.refused('free inválido', 'rule', id=first, free=1)
        self.arrange('rule', id=first, free=False)
        self.assertFalse(self.d['rules'][first]['free'])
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
        self.d.pop('properties', None) # As da planta.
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

    def test_door_is_no_piece_to_edit(self):
        door = self.owner('door')
        self.refused('escolha um modelo', 'remove', id=door)
        self.refused('inválido para duplicação', 'duplicate', id=door)
        self.refused('inexistente para troca de categoria', 'category', id=door, category='tv')
        self.refused('não pode ser marcado como aparelho', 'device', id=door, kind='tv')
        self.refused('reage a Interruptor', 'blueprint', owner=door, library='luz-do-interruptor')
        with self.assertRaisesRegex(ValueError, 'inválido para remoção'):
            studio.validate(self.doc, self.d | dict(removed={door: True}))
        with self.assertRaisesRegex(ValueError, 'modelo não encontrado para prefab'):
            change._preview(self.doc, dict(content=[dict(op='prefab', name='x', house=self.house, selection=[door])]), None)

    def test_engine_table_has_doors_names_and_colliders_and_the_plan_does_not(self):
        self.d.pop('finishes', None)  # O índice abaixo não tem as camadas do atlas.
        self.arrange('property', id=self.owner('asset'), name='molhado', value=1)
        content, source = copy.deepcopy(self.d), copy.deepcopy(self.doc.data)
        items = studio.validate(self.doc, self.d)
        solid, flat = [name for name, item in items.items() if item['kind'] == 'asset' and name not in self.d['instances']][:2]
        local = len(self.house) + 1
        index = dict(layers=[], lamps=[], sound=dict(bodies=[], floors=[], panes=[]), objects=[
            dict(path=solid[local:], batch=0, count=1, body=8, bodies=3),
            dict(path=flat[local:], batch=1, count=1, body=0, bodies=0)])
        data, _, models = stage.prepare(self.doc, self.d, self.house, items, index)

        leaves = list(architecture.leaves(construction.plan(self.doc, self.house, []).doors))
        self.assertGreater(len(leaves), 1)
        self.assertEqual(len(data['doors']), len(leaves))
        for name, (x, z, *_, low, high) in zip(data['doors'], leaves):
            door = data['entities'][name]
            self.assertEqual(door['kind'], 'door')
            for value, body in zip(door['position'], (x, low, z)):
                self.assertAlmostEqual(value, body, delta=.1)
            self.assertAlmostEqual(2*door['half'][1], high-low, delta=.1)
        self.assertEqual(data['entities'][solid]['bodies'], [8, 3])
        self.assertNotIn('bodies', data['entities'][flat])
        self.assertEqual(data['entities'][solid]['name'], Path(items[solid]['resource']).stem)
        placed, resource = next((name, item['resource']) for name, item in self.d['instances'].items()
                                if item['resource'] in self.d['imports'])
        self.assertEqual(data['entities'][placed]['name'], Path(self.d['imports'][resource]['source']).stem)
        # Com a planta ainda em preparo, o pacote aberto pode ter outras portas.
        self.assertNotIn('doors', stage.prepare(self.doc, self.d, self.house, items, index, models, ready=False)[0])

        self.assertEqual((self.d, self.doc.data), (content, source))
        self.doc.publish('apply', self.doc.preview([], studio=self.d, token=studio.revision(self.doc)))
        self.assertEqual(json.loads(self.plan.read_text(encoding='utf-8')), source | dict(studio=content))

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
        before = set(content['rules'])
        rows, content = district.edit(copy.deepcopy(doc.data['buildings']), content,
                                      dict(op='duplicate', id='A', position=[-24, 0]), folder=path.parent)
        twin, = set(content['rules']) - before
        self.assertEqual(content['properties'][twin], {'peso': 2.0})
        content = district.edit(rows, content, dict(op='remove', id='A'), folder=path.parent)[1]
        self.assertEqual((set(content['rules']), list(content['properties'])), ((before - {rule}) | {twin}, [twin]))


if __name__ == '__main__':
    unittest.main()
