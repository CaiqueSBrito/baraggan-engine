import copy
import json
import subprocess
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest import mock

import blueprint
import cast
import test_footing
from test_creature import ENGINE, compile_probe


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

    def test_unknown_gesture_is_rejected(self):
        graph = npc_graph('npc.gesto', {'npc': 'npc', 'gesto': 'Dançar'}, {'npc': 'npc'})
        d = self.base(graph=graph, binding={'graph': 'casa/grafo/npc', 'refs': {'npc': 'casa/npc/ana'}})
        with self.assertRaisesRegex(ValueError, 'gesto inexistente: Dançar'):
            blueprint.validate(d, self.entities())
        graph['nodes'][-1]['values']['gesto'] = 'Acenar'
        blueprint.validate(d, self.entities())

    def test_lost_movement_state_is_told_without_closing_the_scene(self):
        graph = npc_graph('npc.movimento', {'npc': 'npc', 'estado': 'Normal'}, {'npc': 'npc'})
        d = self.base(graph=graph, binding={'graph': 'casa/grafo/npc', 'refs': {'npc': 'casa/npc/ana'}})
        d['npcs']['casa/npc/ana']['name'] = 'Celina'
        d['motion'] = {'casa/npc/ana': {'movement': 'm1'}}
        node = graph['nodes'][-1]
        table = dict(cast.read(), movements={'m1': {'name': 'M', 'states': [{'name': 'Cansado', 'styles': ['Old']}]}})
        with mock.patch.object(cast, 'read', return_value=table):
            for state, lost in (('Normal', 0), ('Cansado', 0), ('Bêbado', 1)):
                node['values']['estado'] = state
                blueprint.validate(d, self.entities())
                self.assertEqual(len(blueprint.lost_states(d)), lost, state)
            self.assertIn('Celina não tem o movimento Bêbado', *blueprint.lost_states(d).values())
        node['values']['estado'] = '   '
        with self.assertRaisesRegex(ValueError, 'estado de movimento vazio'):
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

    def test_fall_node_is_accepted(self):
        graph = npc_graph('npc.derrubar', {'npc': 'npc', 'direcao': 30, 'forca': 120}, {'npc': 'npc'})
        d = self.base(graph=graph, binding={'graph': 'casa/grafo/npc', 'refs': {'npc': 'casa/npc/ana'}})
        blueprint.validate(d, self.entities())

    def test_fall_force_outside_range_is_rejected(self):
        for force in (-1, 300.5):
            with self.subTest(force=force):
                graph = npc_graph('npc.derrubar', {'npc': 'npc', 'direcao': 0, 'forca': force}, {'npc': 'npc'})
                d = self.base(graph=graph, binding={'graph': 'casa/grafo/npc', 'refs': {'npc': 'casa/npc/ana'}})
                with self.assertRaisesRegex(ValueError, 'força de queda fora de 0 a 300 N·s'):
                    blueprint.validate(d, self.entities())

    def test_fall_literal_must_be_a_number(self):
        graph = npc_graph('npc.derrubar', {'npc': 'npc', 'direcao': 0, 'forca': 'forte'}, {'npc': 'npc'})
        d = self.base(graph=graph, binding={'graph': 'casa/grafo/npc', 'refs': {'npc': 'casa/npc/ana'}})
        with self.assertRaises(ValueError):
            blueprint.validate(d, self.entities())

    def test_reference_from_other_house_is_rejected(self):
        d = self.base()
        binding = copy.deepcopy(d['bindings']['casa/npc/ana'])
        binding['refs']['npc'] = 'outra/npc/beto'
        d['bindings']['casa/npc/ana'] = binding
        with self.assertRaisesRegex(ValueError, 'mesma residência'):
            blueprint.validate(d, self.entities())


    def with_graph(self, graph):
        return self.base(graph=graph, binding={'graph': 'casa/grafo/npc', 'refs': {'npc': 'casa/npc/ana'}})

    def test_mark_node_is_accepted(self):
        values = {'npc': 'npc', 'tipo': 'Ferida', 'parte': 'Tronco'}
        blueprint.validate(self.with_graph(npc_graph('npc.marcar', values, {'npc': 'npc'})), self.entities())
        full = dict(values, lado='Frente', altura=.5, raio=.06, forca=1, idade=0)
        blueprint.validate(self.with_graph(npc_graph('npc.marcar', full, {'npc': 'npc'})), self.entities())

    def test_unknown_mark_kind_is_rejected(self):
        graph = npc_graph('npc.marcar', {'npc': 'npc', 'tipo': 'Pus', 'parte': 'Tronco'}, {'npc': 'npc'})
        with self.assertRaisesRegex(ValueError, 'tipo de marca inexistente: Pus'):
            blueprint.validate(self.with_graph(graph), self.entities())

    def test_mark_radius_outside_range_is_rejected(self):
        graph = npc_graph('npc.marcar', {'npc': 'npc', 'tipo': 'Ferida', 'parte': 'Tronco', 'raio': 1}, {'npc': 'npc'})
        with self.assertRaises(ValueError):
            blueprint.validate(self.with_graph(graph), self.entities())

    def test_clear_marks_accepts_no_kind_and_refuses_unknown_kind(self):
        graph = npc_graph('npc.limpar_marcas', {'npc': 'npc'}, {'npc': 'npc'})
        blueprint.validate(self.with_graph(graph), self.entities())
        graph = npc_graph('npc.limpar_marcas', {'npc': 'npc', 'tipo': 'Pus'}, {'npc': 'npc'})
        with self.assertRaisesRegex(ValueError, 'tipo de marca inexistente: Pus'):
            blueprint.validate(self.with_graph(graph), self.entities())


class BlueprintTargets(unittest.TestCase):
    """Tipo alvo, regras da cena, faixas, opções e variáveis de partida, só no validador."""
    ENTITIES = {'casa/npc/ana': {'kind': 'npc'}, 'casa/asset/movel': {'kind': 'asset'}, 'casa/light/luz': {'kind': 'light'},
                'casa/sound/chuva': {'kind': 'sound'}, 'casa/regra/a': {'kind': 'regra'}, 'casa/regra/b': {'kind': 'regra'},
                'casa/wall/sala/south/door': {'kind': 'door'}}

    def check(self, nodes, edges=(), refs=None, owner='casa/regra/a', **extra):
        """Valida um grafo de {id: (tipo, valores[, campos])} vinculado a `owner`, com `refs` = {nome: (tipo, ID)}."""
        refs = refs or {}
        graph = {'formato': 2, 'edges': [edge.split() for edge in edges],
                 'nodes': [{'id': key, 'type': node[0], 'values': node[1], **(node[2] if len(node) > 2 else {})}
                           for key, node in nodes.items()],
                 'parameters': {name: kind for name, (kind, _) in refs.items()}, 'variables': extra.pop('variables', {})}
        blueprint.validate({'graphs': {'g': graph, **extra.pop('graphs', {})}, 'npcs': {},
                            'bindings': {owner: {'graph': 'g', 'refs': {name: item for name, (_, item) in refs.items()}}}},
                           self.ENTITIES)

    def test_target_wire_enters_any_reference_pin(self):
        asked = ('acao.pedida', {'acao': 'interact'})
        self.check({'e': asked, 'parar': ('npc.parar', {}), 'luz': ('luz.acender', {}), 'ligar': ('objeto.ligar', {})},
                   ['e.saida parar.entrada', 'e.alvo parar.npc', 'parar.saida luz.entrada', 'e.alvo luz.luz',
                    'luz.saida ligar.entrada', 'e.alvo ligar.objeto'])
        with self.assertRaisesRegex(ValueError, 'tipos incompatíveis: alvo não liga a text'):
            self.check({'e': asked, 'dica': ('tela.dica', {})}, ['e.saida dica.entrada', 'e.alvo dica.texto'])

    def test_target_pin_takes_a_parameter_of_any_type(self):
        nodes = {'e': ('evento.inicio', {}), 'esconder': ('alvo.mostrar', {'alvo': 'quem', 'visivel': False})}
        for kind, item in (('npc', 'casa/npc/ana'), ('light', 'casa/light/luz'), ('alvo', 'casa/sound/chuva'),
                           ('alvo', 'casa/regra/b')):
            self.check(nodes, ['e.saida esconder.entrada'], {'quem': (kind, item)})
        with self.assertRaisesRegex(ValueError, 'parâmetro inexistente ou de tipo errado: quem'):
            self.check({'e': ('evento.inicio', {}), 'parar': ('npc.parar', {'npc': 'quem'})}, ['e.saida parar.entrada'],
                       {'quem': ('alvo', 'casa/npc/ana')})

    def test_door_is_a_target_but_never_an_owner(self):
        door = 'casa/wall/sala/south/door'
        start = {'e': ('evento.inicio', {})}
        self.check({**start, 'prazo': ('alvo.prazo', {'alvo': 'quem', 'nome': 'x', 'segundos': 1})}, ['e.saida prazo.entrada'],
                   {'quem': ('alvo', door)})
        with self.assertRaisesRegex(ValueError, 'uma porta não tem blueprint próprio; use uma regra da cena'):
            self.check(start, owner=door)
        with self.assertRaisesRegex(ValueError, 'entidade do tipo lugar'):
            self.check({**start, 'mover': ('alvo.mover', {'alvo': 'quem', 'para': 'la'})}, ['e.saida mover.entrada'],
                       {'quem': ('npc', 'casa/npc/ana'), 'la': ('lugar', door)})

    def test_ranges_options_and_operations(self):
        def deadline(seconds):
            self.check({'e': ('acao.pedida', {'acao': 'interact'}), 'prazo': ('alvo.prazo', {'nome': 'x', 'segundos': seconds})},
                       ['e.saida prazo.entrada', 'e.alvo prazo.alvo'])
        deadline(0)
        with self.assertRaisesRegex(ValueError, r'nó prazo: segundos fora de 0 a 3.1536e\+07'):
            deadline(-1)
        with self.assertRaisesRegex(ValueError, 'nó e: acao não aceita "voar"; veja as opções em blueprint catalog'):
            self.check({'e': ('acao.pedida', {'acao': 'voar'})})
        self.check({'e': ('evento.inicio', {}), 'c': ('valor.calcular', {'a': 1, 'b': 2}, {'operacao': 'vezes'})})
        with self.assertRaisesRegex(ValueError, 'operação inválida: esperado uma de menos vezes dividido menor maior'):
            self.check({'e': ('evento.inicio', {}), 'c': ('valor.calcular', {'a': 1, 'b': 2}, {'operacao': 'mais'})})

    def test_rule_only_takes_events_without_owner(self):
        self.check({'e': ('acao.pedida', {'acao': 'interact'})})
        with self.assertRaisesRegex(ValueError, 'uma regra da cena só aceita eventos sem dono; o grafo tem objeto.acionado'):
            self.check({'e': ('objeto.acionado', {})})

    def test_shared_variable_must_be_equal_in_every_graph(self):
        def shared(value, **more):
            return {'total': {'tipo': 'number', 'valor': value, 'ajustavel': False, 'escopo': 'partida', **more}}
        def other(value):
            return {'h': {'formato': 2, 'nodes': [], 'edges': [], 'parameters': {}, 'variables': shared(value)}}
        nodes = {'e': ('evento.inicio', {})}
        self.check(nodes, variables=shared(1), graphs=other(1))
        with self.assertRaisesRegex(ValueError, 'Blueprint h: a variável de partida total difere da de g'):
            self.check(nodes, variables=shared(1), graphs=other(2))
        with self.assertRaisesRegex(ValueError, 'variável de partida não pode ser ajustável'):
            self.check(nodes, variables=shared(1, ajustavel=True))

    def test_loop_output_feeds_its_own_body(self):
        self.check({'e': ('evento.inicio', {}), 'cada': ('fluxo.para_cada', {'grupo': 'x'}),
                    'mudar': ('alvo.mover', {'para': 'la'})},
                   ['e.saida cada.entrada', 'cada.corpo mudar.entrada', 'cada.alvo mudar.alvo'],
                   {'la': ('lugar', 'casa/asset/movel')})
        with self.assertRaisesRegex(ValueError, 'ciclo de valores: a → b → a'):
            self.check({'e': ('evento.inicio', {}), 'a': ('valor.somar', {'b': 1}), 'b': ('valor.somar', {'b': 1})},
                       ['a.resultado b.a', 'b.resultado a.a'])

    def test_every_domain_is_listed_for_both_languages(self):
        blueprints = ENGINE / 'src/blueprint'
        listed = {line.split('"')[1].removeprefix('nodes/') for line in (blueprints / 'nodes.inc').read_text(encoding='utf-8').splitlines()
                  if line.startswith('#include')}
        # nodes.inc também cita, sob __has_include, os domínios que ainda não têm arquivo.
        self.assertLessEqual({path.name for path in (blueprints / 'nodes').glob('*.inc')}, listed)


# Banco de prova compilado com a mesma base do footing, trocando só a sonda.
SOURCES = tuple(s for s in test_footing.SOURCES if s != 'tests/native/footing_probe.cpp') + ('tests/native/blueprint_probe.cpp',)
NPC = 'casa/npc/ana'
FERIDA = dict(kind='Ferida', part='Tronco', side='Frente', along=.5, radius=.06, amount=1, age=0)
MARCA = dict(tipo='Ferida', parte='Tronco', lado='Frente', altura=.5, raio=.06, forca=1, idade=0)


def marcar(**values):
    return ('npc.marcar', values)


def chain(*steps):
    """Evento de início seguido dos nós (tipo, valores) em cadeia, todos sobre o NPC `npc`."""
    nodes = [{'id': 'evento', 'type': 'evento.inicio', 'values': {}}]
    edges = []
    previous = 'evento'
    for index, (node_type, values) in enumerate(steps):
        ident = f'n{index}'
        nodes.append({'id': ident, 'type': node_type, 'values': dict(values, npc='npc')})
        edges.append([f'{previous}.saida', f'{ident}.entrada'])
        previous = ident
    return {'formato': 2, 'nodes': nodes, 'edges': edges, 'parameters': {'npc': 'npc'}, 'variables': {}}


def casa(graph, marks=()):
    """Casa com o NPC `ana` ligado ao grafo e com as marcas da planta."""
    return {
        'graphs': {'casa/grafo/npc': graph},
        'bindings': {NPC: {'graph': 'casa/grafo/npc', 'refs': {'npc': NPC}}},
        'npcs': {NPC: {'position': [0, 0, 0], 'marks': list(marks)}},
    }


class BlueprintMarks(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = TemporaryDirectory()
        cls.probe = compile_probe(Path(cls.tmp.name) / 'agora', SOURCES, ('-iquote', ENGINE / 'src'))

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_probe(self, dados, restaurar=None):
        entrada = dict(dados=dados, passos=[dict(quadros=1)])
        if restaurar is not None:
            entrada['restaurar'] = restaurar
        shown = subprocess.run([str(self.probe)], input=json.dumps(entrada), capture_output=True, text=True)
        if shown.returncode:
            self.fail(shown.stderr)
        return json.loads(shown.stdout)

    def same(self, actual, expected):
        """Lista de marcas igual à esperada, com tolerância para o float da máquina."""
        self.assertEqual(len(actual), len(expected))
        for got, want in zip(actual, expected):
            self.assertEqual(set(got), set(want))
            for key, value in want.items():
                if isinstance(value, float):
                    self.assertAlmostEqual(got[key], value, places=5)
                else:
                    self.assertEqual(got[key], value)

    def run_world(self, dados, passos, mundo):
        """Roda a sonda com energia e tela da cena, passos de acionamento ou de quadros."""
        entrada = dict(dados=dados, passos=passos, mundo=mundo)
        shown = subprocess.run([str(self.probe)], input=json.dumps(entrada), capture_output=True, text=True)
        if shown.returncode:
            self.fail(shown.stderr)
        return json.loads(shown.stdout)

    @staticmethod
    def quadro_dados(graph, tempo=None):
        """Casa com o objeto `casa/asset/quadro` ligado ao grafo `quadro`."""
        binding = {'graph': 'quadro', 'refs': {}}
        if tempo is not None:
            binding['values'] = {'tempo_aviso': tempo}
        return {'graphs': {'quadro': graph}, 'bindings': {'casa/asset/quadro': binding}, 'npcs': {}}

    def test_quadro_de_luz_corta_e_religa_a_energia_com_aviso(self):
        graph = json.loads((ENGINE / 'blueprints' / 'quadro-de-luz.json').read_text(encoding='utf-8'))['graph']
        dados = self.quadro_dados(graph, tempo=7)
        acionar = dict(acionar='casa/asset/quadro')
        mundo = dict(energia=True, tela=True)

        cortou = self.run_world(dados, [acionar], mundo)
        self.assertIsNone(cortou['erro'])
        self.assertFalse(cortou['energia'])
        self.assertEqual(cortou['avisos'], [['Energia desligada.', 7.]])
        self.assertIsNone(cortou['parada'])

        religou = self.run_world(dados, [acionar, acionar], mundo)
        self.assertIsNone(religou['erro'])
        self.assertTrue(religou['energia'])
        self.assertEqual(religou['avisos'], [['Energia desligada.', 7.], ['Energia ligada.', 7.]])

    def test_energia_ausente_na_cena_para_o_quadro_sem_aviso(self):
        graph = {
            'formato': 2,
            'nodes': [
                {'id': 'acionado', 'type': 'objeto.acionado', 'values': {}},
                {'id': 'trocar', 'type': 'energia.mudar', 'values': {'ligada': True}},
            ],
            'edges': [['acionado.saida', 'trocar.entrada']],
            'parameters': {},
            'variables': {},
        }
        out = self.run_world(self.quadro_dados(graph), [dict(acionar='casa/asset/quadro')], dict(tela=True))
        self.assertEqual(
            out['erro'],
            'Blueprint quadro, objeto casa/asset/quadro, nó trocar: energia.mudar: '
            'esta cena não tem energia. Remova o nó ou abra uma cena com energia.',
        )
        self.assertIsNone(out['energia'])
        self.assertEqual(out['avisos'], [])
        self.assertEqual(out['parada'], dict(grafo='quadro', no='trocar', objeto='casa/asset/quadro'))

    def test_start_event_marks_and_survives_save_restore(self):
        out = self.run_probe(casa(chain(marcar(**MARCA))))
        self.assertIsNone(out['erro'])
        self.assertEqual(out['antes'], [[]])
        self.same(out['depois'][0], [FERIDA])
        self.assertEqual(out['recarregadas'], out['depois'])

    def test_mark_on_same_place_replaces(self):
        out = self.run_probe(casa(chain(marcar(**MARCA), marcar(**dict(MARCA, forca=.5)))))
        self.assertIsNone(out['erro'])
        self.assertEqual(len(out['depois'][0]), 1)
        self.assertAlmostEqual(out['depois'][0][0]['amount'], .5, places=5)
        self.assertEqual(out['recarregadas'], out['depois'])

    def test_clear_takes_plant_mark_and_survives_save_restore(self):
        out = self.run_probe(casa(chain(('npc.limpar_marcas', {})), marks=[FERIDA]))
        self.assertIsNone(out['erro'])
        self.same(out['antes'][0], [FERIDA])
        self.assertEqual(out['depois'], [[]])
        self.assertEqual(out['recarregadas'], [[]])

    def test_ninth_mark_drops_the_oldest(self):
        steps = [marcar(**dict(MARCA, altura=round(.1 * i, 1))) for i in range(9)]
        out = self.run_probe(casa(chain(*steps)))
        self.assertIsNone(out['erro'])
        alongs = [mark['along'] for mark in out['depois'][0]]
        self.assertEqual(len(alongs), 8)
        for got, want in zip(alongs, [round(.1 * i, 1) for i in range(1, 9)]):
            self.assertAlmostEqual(got, want, places=5)
        self.assertEqual(out['recarregadas'], out['depois'])

    def test_restore_refuses_unknown_mark_kind(self):
        first = self.run_probe(casa(chain(marcar(**MARCA))))
        saved = copy.deepcopy(first['salvo'])
        saved['npcs'][NPC]['marcas'][0]['kind'] = 'Pus'
        out = self.run_probe(casa(chain(marcar(**MARCA))), restaurar=saved)
        self.assertIn('marcas', out['erro_restauracao'])
        self.assertNotIn('recarregadas', out)


if __name__ == '__main__':
    unittest.main()
