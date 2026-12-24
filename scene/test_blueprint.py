import copy
import unittest

import blueprint


def npc_graph(node_type, values, parameters):
    return {
        'formato': 2,
        'nodes': [
            {'id': 'evento', 'type': 'npc.acionado', 'values': {}},
            {'id': 'acao', 'type': node_type, 'values': values},
        ],
        'edges': [['evento.saida', 'acao.entrada']],
        'parameters': parameters,
        'variables': {},
    }


class BlueprintNpcTest(unittest.TestCase):
    def base(self, graph=None, binding=None, entities=None):
        return {
            'graphs': {
                'casa/grafo/npc': graph or npc_graph(
                    'npc.andar',
                    {'npc': 'npc', 'destino': 'destino'},
                    {'npc': 'npc', 'destino': 'lugar'},
                ),
            },
            'bindings': {
                'casa/npc/ana': binding or {
                    'graph': 'casa/grafo/npc',
                    'refs': {'npc': 'casa/npc/ana', 'destino': 'casa/asset/movel'},
                },
            },
            'npcs': {
                'casa/npc/ana': {
                    'categories': [{'name': 'Geral', 'lines': [{'id': 'oi', 'text': 'Oi.'}]}],
                },
            },
        }

    def entities(self):
        return {
            'casa/npc/ana': {'kind': 'npc'},
            'casa/asset/movel': {'kind': 'asset'},
            'casa/light/luz': {'kind': 'light'},
            'outra/npc/beto': {'kind': 'npc'},
        }

    def test_npc_nodes_are_accepted(self):
        blueprint.validate(self.base(), self.entities())
        graph = npc_graph(
            'npc.falar',
            {'npc': 'npc', 'fala': 'oi'},
            {'npc': 'npc'},
        )
        d = self.base(graph=graph, binding={
            'graph': 'casa/grafo/npc',
            'refs': {'npc': 'casa/npc/ana'},
        })
        blueprint.validate(d, self.entities())

    def test_trigger_target_must_be_npc(self):
        entities = self.entities()
        entities['casa/npc/ana']['kind'] = 'asset'
        with self.assertRaisesRegex(ValueError, 'npc'):
            blueprint.validate(self.base(), entities)

    def test_unknown_pose_is_rejected(self):
        graph = npc_graph(
            'npc.animar',
            {'npc': 'npc', 'pose': 'Voando'},
            {'npc': 'npc'},
        )
        d = self.base(graph=graph, binding={
            'graph': 'casa/grafo/npc',
            'refs': {'npc': 'casa/npc/ana'},
        })
        with self.assertRaisesRegex(ValueError, 'pose inexistente: Voando'):
            blueprint.validate(d, self.entities())

    def test_unknown_mood_is_rejected(self):
        graph = npc_graph('npc.expressao', {'npc': 'npc', 'humor': 'Fúria'}, {'npc': 'npc'})
        d = self.base(graph=graph, binding={'graph': 'casa/grafo/npc', 'refs': {'npc': 'casa/npc/ana'}})
        with self.assertRaisesRegex(ValueError, 'expressão inexistente: Fúria'):
            blueprint.validate(d, self.entities())
        graph['nodes'][-1]['values']['humor'] = 'Raiva'
        blueprint.validate(d, self.entities())

    def test_unknown_speech_is_rejected(self):
        graph = npc_graph(
            'npc.falar',
            {'npc': 'npc', 'fala': 'Tchau'},
            {'npc': 'npc'},
        )
        d = self.base(graph=graph, binding={
            'graph': 'casa/grafo/npc',
            'refs': {'npc': 'casa/npc/ana'},
        })
        with self.assertRaisesRegex(ValueError, 'fala inexistente para casa/npc/ana: Tchau'):
            blueprint.validate(d, self.entities())

    def test_map_without_npc_nodes_remains_valid(self):
        d = {
            'graphs': {
                'casa/grafo/luz': {
                    'formato': 2,
                    'nodes': [
                        {'id': 'inicio', 'type': 'evento.inicio', 'values': {}},
                        {'id': 'acender', 'type': 'luz.acender', 'values': {'luz': 'luz'}},
                    ],
                    'edges': [['inicio.saida', 'acender.entrada']],
                    'parameters': {'luz': 'light'},
                    'variables': {},
                },
            },
            'bindings': {
                'casa/light/luz': {'graph': 'casa/grafo/luz', 'refs': {'luz': 'casa/light/luz'}},
            },
        }
        blueprint.validate(d, self.entities())

    def test_reference_from_other_house_is_rejected(self):
        d = self.base()
        binding = copy.deepcopy(d['bindings']['casa/npc/ana'])
        binding['refs']['npc'] = 'outra/npc/beto'
        d['bindings']['casa/npc/ana'] = binding
        with self.assertRaisesRegex(ValueError, 'mesma residência'):
            blueprint.validate(d, self.entities())


if __name__ == '__main__':
    unittest.main()
