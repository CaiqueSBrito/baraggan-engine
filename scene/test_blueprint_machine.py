"""Regras, alvos, eventos e save versão 2 da máquina de blueprints, num mundo falso.

Rodar: `python3 -m unittest test_blueprint_machine`. Compila com a build existente (ver test_creature.compile_probe).
"""
import copy
import json
import subprocess
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

from test_blueprint import SOURCES
from test_creature import ENGINE, compile_probe


def graph(nodes, *edges, parameters=None, variables=None):
    """Grafo de `nodes` = {id: (tipo, valores[, campos])} e ligações 'a.saida b.entrada'."""
    return {
        'formato': 2,
        'nodes': [{'id': key, 'type': node[0], 'values': node[1], **(node[2] if len(node) > 2 else {})}
                  for key, node in nodes.items()],
        'edges': [edge.split() for edge in edges],
        'parameters': parameters or {},
        'variables': variables or {},
    }


def scene(rules, refs=None, **extra):
    """Cena só de regras: {id: grafo}. Regra citada em `off` nasce desligada."""
    off = extra.pop('off', ())
    return {
        'graphs': {f'g-{key}': g for key, g in rules.items()},
        'bindings': {key: {'graph': f'g-{key}', 'refs': (refs or {}).get(key, {})} for key in rules},
        'rules': {key: {'auto': key not in off} for key in rules},
        **extra,
    }


def warn(text):
    return ('tela.avisar', {'texto': text, 'segundos': 1})


def on_action(text, priority=0, group='caixa', **more):
    values = {'acao': 'pegar', 'prioridade': priority, **more}
    if group:
        values['grupo'] = group
    return graph({'pedida': ('acao.pedida', values), 'avisar': warn(text)}, 'pedida.saida avisar.entrada')


def each_box(waiting):
    """Avisa o nome de cada caixa, da mais perto à mais longe, com espera no meio, e depois `fim`."""
    return graph({
        'inicio': ('evento.inicio', {}),
        'cada': ('fluxo.para_cada', {'grupo': 'caixa'}),
        'esperar': ('fluxo.esperar', {'segundos': waiting}),
        'nome': ('alvo.nome', {}),
        'avisar': ('tela.avisar', {'segundos': 1}),
        'fim': warn('fim'),
    }, 'inicio.saida cada.entrada', 'cada.corpo esperar.entrada', 'cada.alvo nome.alvo', 'nome.nome avisar.texto',
        'esperar.saida avisar.entrada', 'cada.fim fim.entrada')


def deadline(clocked):
    """Prazo de 1 s para `quem`, que avisa o nome dele ao vencer."""
    return graph({'inicio': ('evento.inicio', {}), 'prazo': ('alvo.prazo', {
        'alvo': 'quem', 'nome': 'secar', 'segundos': 1, 'pelo_relogio': clocked}),
        'venceu': ('alvo.venceu', {'nome': 'secar'}), 'nome': ('alvo.nome', {}),
        'avisar': ('tela.avisar', {'segundos': 1})}, 'inicio.saida prazo.entrada', 'venceu.saida avisar.entrada',
        'venceu.alvo nome.alvo', 'nome.nome avisar.texto', parameters={'quem': 'alvo'})


def at_hour(second):
    return scene({'r/1': graph({'chegou': ('relogio.chegou', {'hora': second}), 'avisar': warn('chegou')},
                               'chegou.saida avisar.entrada')})


DAY = 86400
CLOCK_LOST = ('este blueprint espera pelo relógio, e esta cena não tem relógio. '
              'Desligue pelo_relogio ou abra uma cena com relógio.')


def world(**extra):
    return {'tela': True, 'acoes': ['pegar', 'usar'], 'alvos': {
        'a': {'lugar': [1, 0, 0], 'grupos': ['caixa']},
        'b': {'lugar': [2, 0, 0], 'grupos': ['caixa']},
        'c': {'lugar': [3, 0, 0], 'grupos': ['caixa']},
        'mesa': {'lugar': [5, 0, 0]},
    }, **extra}


class BlueprintMachine(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        sources = ['tests/native/blueprint_probe_park.cpp' if s == 'src/blueprint/nodes/energia.cpp' else s for s in SOURCES]
        cls.probe = compile_probe(Path(folder.name) / 'agora', sources, ('-iquote', ENGINE / 'src'))

    def play(self, data, steps=(), mundo=None, **extra):
        shown = subprocess.run([str(self.probe)], capture_output=True, text=True, input=json.dumps(
            {'dados': data, 'passos': list(steps), 'mundo': mundo or world(), **extra}))
        if shown.returncode:
            self.fail(shown.stderr)
        out = json.loads(shown.stdout)
        out['textos'] = [text for text, _ in out['avisos']]
        return out

    # Prioridade e passagem de ação.

    def test_highest_priority_rule_takes_the_action(self):
        data = scene({'r/1': on_action('baixa', 1), 'r/2': on_action('alta', 5)})
        out = self.play(data, [{'mirar': 'a'}, {'pedir': 'pegar'}, {'pedir': 'usar'}])
        self.assertEqual((out['erro'], out['textos'], out['pedidos']), (None, ['alta'], [True, False]))

    def test_passed_action_goes_to_the_next_rule(self):
        passing = graph({'pedida': ('acao.pedida', {'acao': 'pegar', 'prioridade': 5}), 'passar': ('acao.passar', {})},
                        'pedida.saida passar.entrada')
        out = self.play(scene({'r/1': on_action('baixa', 1), 'r/2': passing}), [{'mirar': 'a'}, {'pedir': 'pegar'}])
        self.assertEqual((out['textos'], out['pedidos']), (['baixa'], [True]))
        out = self.play(scene({'r/2': passing}), [{'pedir': 'pegar'}])
        self.assertEqual(out['pedidos'], [False])

    def test_action_needs_the_group_within_reach_and_early_is_only_above_100(self):
        data = scene({'r/1': on_action('normal'), 'r/2': on_action('antes', 101)})
        far = {'mirar': 'a', 'metros': 2.3}
        out = self.play(data, [far, {'pedir': 'pegar'}, {'mirar': 'mesa'}, {'pedir': 'pegar'}, {'mirar': 'a'},
                               {'pedir': 'pegar'}, {'pedir': 'pegar', 'antes': True}])
        self.assertEqual((out['pedidos'], out['textos']), ([False, False, True, True], ['normal', 'antes']))

    def test_passing_after_a_wait_stops_the_blueprint(self):
        late = graph({'pedida': ('acao.pedida', {'acao': 'pegar'}), 'esperar': ('fluxo.esperar', {'segundos': 0}),
                      'passar': ('acao.passar', {})}, 'pedida.saida esperar.entrada', 'esperar.saida passar.entrada')
        out = self.play(scene({'r/1': late}), [{'pedir': 'pegar'}, {'quadros': 3}])
        self.assertIn('acao.passar: a ação já foi aceita', out['erro'])

    def test_owner_is_who_uses_the_blueprint_and_a_rule_has_none(self):
        owner = graph({'inicio': ('evento.inicio', {}), 'dono': ('alvo.dono', {}), 'nome': ('alvo.nome', {}),
                       'avisar': ('tela.avisar', {'segundos': 1})},
                      'inicio.saida avisar.entrada', 'dono.dono nome.alvo', 'nome.nome avisar.texto')
        data = {'graphs': {'g': owner}, 'bindings': {key: {'graph': 'g', 'refs': {}} for key in ('a', 'b')}}
        out = self.play(data, [{'quadros': 1}])
        self.assertEqual((out['erro'], out['textos']), (None, ['a', 'b']))
        out = self.play(scene({'r/1': owner}), [{'quadros': 1}])
        self.assertIn('alvo.dono: este blueprint é de uma regra da cena, que não tem dono.', out['erro'])
        self.assertEqual(out['textos'], [])

    def test_holding_completes_or_is_interrupted(self):
        holding = graph({
            'pedida': ('acao.pedida', {'acao': 'pegar'}),
            'segurar': ('acao.segurar', {'acao': 'pegar', 'segundos': .5}),
            'sim': warn('completa'), 'nao': warn('interrompida'),
        }, 'pedida.saida segurar.entrada', 'pedida.alvo segurar.alvo', 'segurar.completa sim.entrada',
            'segurar.interrompida nao.entrada')
        data = scene({'r/1': holding})
        begin = [{'mirar': 'a'}, {'segurar': 'pegar'}, {'pedir': 'pegar'}, {'quadros': 10}]
        self.assertEqual(self.play(data, begin + [{'quadros': 40}])['textos'], ['completa'])
        self.assertEqual(self.play(data, begin + [{'segurar': None}, {'quadros': 2}])['textos'], ['interrompida'])
        away = [{'mirar': None}, {'mudar': 'a', 'lugar': [9, 0, 0]}, {'quadros': 2}]
        self.assertEqual(self.play(data, begin + away)['textos'], ['interrompida'])
        # Ao carregar, a contagem volta ao começo.
        out = self.play(data, begin + [{'quadros': 15}], passos_depois=[{'quadros': 10}])
        self.assertEqual(out['textos'], [])
        out = self.play(data, begin + [{'quadros': 15}], passos_depois=[{'quadros': 40}])
        self.assertEqual((out['erro_depois'], out['textos']), (None, ['completa']))

    # Eventos por nome.

    def heard(self):
        return graph({
            'ouvir': ('evento.recebido', {'nome': 'queda'}),
            'esperar': ('fluxo.esperar', {'segundos': .1}),
            'texto': ('valor.texto', {'modelo': 'n{n}'}),
            'avisar': ('tela.avisar', {'segundos': 1}),
        }, 'ouvir.saida esperar.entrada', 'ouvir.valor texto.n', 'texto.texto avisar.texto', 'esperar.saida avisar.entrada')

    def test_eight_facts_wait_and_the_ninth_stops_the_blueprint(self):
        data = scene({'r/1': self.heard()})
        out = self.play(data, [{'emitir': 'queda', 'vezes': 9}, {'quadros': 120}])  # Um corre e oito esperam.
        self.assertEqual((out['erro'], out['textos']), (None, [f'n{i}' for i in range(1, 10)]))
        out = self.play(data, [{'emitir': 'queda', 'vezes': 10}, {'quadros': 120}])
        self.assertIn('evento.recebido: mais de 8 eventos esperando. Diminua a espera deste blueprint.', out['erro'])
        self.assertEqual(out['parada'], {'grafo': 'g-r/1', 'no': 'ouvir', 'objeto': 'r/1'})

    def test_waiting_facts_survive_the_save(self):
        out = self.play(scene({'r/1': self.heard()}), [{'emitir': 'queda', 'vezes': 5}, {'quadros': 1}],
                        passos_depois=[{'quadros': 120}])
        self.assertEqual((out['erro_depois'], out['textos']), (None, [f'n{i}' for i in range(1, 6)]))

    def test_too_many_facts_in_a_frame_stop_a_listener(self):
        out = self.play(scene({'r/1': self.heard()}), [{'emitir': 'outra', 'vezes': 257}, {'quadros': 1}])
        self.assertIn('mais de 256 eventos, ou de 64 KiB de texto, num quadro', out['erro'])

    def test_emitted_event_carries_target_and_value(self):
        emit = graph({'pedida': ('acao.pedida', {'acao': 'pegar'}), 'emitir': ('evento.emitir', {'nome': 'oi', 'valor': 2.5})},
                     'pedida.saida emitir.entrada', 'pedida.alvo emitir.alvo')
        hear = graph({'ouvir': ('evento.recebido', {'nome': 'oi'}), 'nome': ('alvo.nome', {}),
                      'texto': ('valor.texto', {'modelo': '{a}: {n}'}), 'dica': ('tela.dica', {})},
                     'ouvir.saida dica.entrada', 'ouvir.alvo nome.alvo', 'nome.nome texto.a', 'ouvir.valor texto.n',
                     'texto.texto dica.texto')
        out = self.play(scene({'r/1': emit, 'r/2': hear}), [{'mirar': 'b'}, {'pedir': 'pegar'}])
        self.assertEqual((out['erro'], out['dica']), (None, 'b: 2,5'))

    def test_entering_an_area_repeats_only_after_leaving(self):
        area = graph({'entrou': ('evento.entrou', {'centro': 'centro', 'raio': 1.5, 'grupo': 'caixa'}),
                      'nome': ('alvo.nome', {}), 'avisar': ('tela.avisar', {'segundos': 1})},
                     'entrou.saida avisar.entrada', 'entrou.quem nome.alvo', 'nome.nome avisar.texto',
                     parameters={'centro': 'alvo'})
        data = scene({'r/1': area}, {'r/1': {'centro': 'mesa'}})
        near, far = {'mudar': 'a', 'lugar': [5, 0, 1]}, {'mudar': 'a', 'lugar': [0, 0, 0]}
        frame = {'quadros': 2}
        out = self.play(data, [frame, near, frame, far, frame, near, frame], passos_depois=[frame, far, frame, near, frame])
        self.assertEqual((out['erro'], out['erro_depois'], out['textos']), (None, None, ['a'] * 3))

    # Alvos.

    def test_loop_saved_in_the_middle_ends_the_same(self):
        data = scene({'r/1': each_box(.5)})
        whole = self.play(data, [{'quadros': 200}])
        self.assertEqual(whole['textos'], ['a', 'b', 'c', 'fim'])
        half = self.play(data, [{'quadros': 50}], passos_depois=[{'quadros': 150}])
        self.assertIn('voltas', half['salvo']['objetos']['r/1'])
        self.assertEqual((half['erro_depois'], half['textos']), (None, whole['textos']))
        # O que sumiu no meio da lista é pulado.
        gone = self.play(data, [{'quadros': 50}, {'mudar': 'c', 'some': True}, {'quadros': 150}])
        self.assertEqual((gone['erro'], gone['textos']), (None, ['a', 'b', 'fim']))

    def test_wired_target_that_is_not_an_npc_stops_the_walk(self):
        walk = graph({'pedida': ('acao.pedida', {'acao': 'pegar'}), 'andar': ('npc.andar', {'destino': 'destino'})},
                     'pedida.saida andar.entrada', 'pedida.alvo andar.npc', parameters={'destino': 'lugar'})
        data = scene({'r/1': walk}, {'r/1': {'destino': 'r/porta'}}, lugares={'r/porta': [0, 0, 0]})
        out = self.play(data, [{'mirar': 'mesa'}, {'pedir': 'pegar'}, {'quadros': 1}])
        self.assertIn('npc.andar: o alvo mesa não é um NPC.', out['erro'])
        out = self.play(data, [{'pedir': 'pegar'}, {'quadros': 1}])
        self.assertIn('npc.andar: o alvo está vazio.', out['erro'])

    def test_light_is_chosen_by_wire(self):
        light = graph({'pedida': ('acao.pedida', {'acao': 'pegar'}), 'alternar': ('luz.alternar', {})},
                      'pedida.saida alternar.entrada', 'pedida.alvo alternar.luz')
        mundo = world()
        mundo['alvos']['l2'] = {'tipo': 'luz'}
        out = self.play(scene({'r/1': light}), [{'mirar': 'l2'}, {'pedir': 'pegar'}], mundo, luzes=['l1', 'l2'])
        self.assertEqual((out['erro'], out['luzes']), (None, [[1, 2]]))

    def test_scene_without_targets_stops_with_the_cause(self):
        out = self.play(scene({'r/1': each_box(0)}), [{'quadros': 1}], {'tela': True})
        self.assertIn('fluxo.para_cada: esta cena não tem alvos.', out['erro'])

    def test_property_is_a_group_and_only_changes_are_saved(self):
        mark = graph({'pedida': ('acao.pedida', {'acao': 'pegar'}), 'gravar': ('alvo.gravar', {'nome': 'molhado', 'valor': 2})},
                     'pedida.saida gravar.entrada', 'pedida.alvo gravar.alvo')
        clean = graph({'pedida': ('acao.pedida', {'acao': 'usar', 'grupo': 'molhado'}),
                       'gravar': ('alvo.gravar', {'nome': 'molhado', 'valor': 0})},
                      'pedida.saida gravar.entrada', 'pedida.alvo gravar.alvo')
        data = scene({'r/1': mark, 'r/2': clean}, properties={'b': {'molhado': 1}})
        self.assertNotIn('alvos', self.play(data)['salvo'])
        steps = [{'mirar': 'a'}, {'pedir': 'usar'}, {'pedir': 'pegar'}, {'mirar': 'b'}, {'pedir': 'usar'}]
        out = self.play(data, steps, passos_depois=[{'pedir': 'usar'}, {'mirar': 'a'}, {'pedir': 'usar'}])
        self.assertEqual(out['salvo']['alvos'], {'a': {'molhado': 2}, 'b': {'molhado': 0}})
        self.assertEqual(out['pedidos'], [False, True, True, False, True])

    def test_refused_show_and_move_stop_with_the_cause(self):
        cause = 'a peça faz parte da casa.'
        mundo = world()
        mundo['alvos']['a']['preso'] = cause
        for node, values, places in (('alvo.mostrar', {'visivel': False}, {}), ('alvo.mover', {'para': 'onde'}, {'onde': 'mesa'})):
            with self.subTest(node):
                change = graph({'pedida': ('acao.pedida', {'acao': 'pegar'}), 'mudar': (node, values)},
                               'pedida.saida mudar.entrada', 'pedida.alvo mudar.alvo', parameters=dict.fromkeys(places, 'alvo'))
                data = scene({'r/1': change}, {'r/1': places})
                out = self.play(data, [{'mirar': 'a'}, {'pedir': 'pegar'}, {'quadros': 1}], mundo)
                self.assertEqual(out['erro'], f'Blueprint g-r/1, objeto r/1, nó mudar: {node}: {cause}')
                self.assertIsNone(self.play(data, [{'mirar': 'b'}, {'pedir': 'pegar'}, {'quadros': 1}], mundo)['erro'])

    def test_moved_npc_stops_walking(self):
        ana = 'r/npc/ana'
        move = graph({'pedida': ('acao.pedida', {'acao': 'pegar'}), 'mover': ('alvo.mover', {'alvo': 'quem', 'para': 'onde'})},
                     'pedida.saida mover.entrada', parameters={'quem': 'alvo', 'onde': 'alvo'})
        data = scene({'r/1': move}, {'r/1': {'quem': ana, 'onde': 'mesa'}}, npcs={ana: {'position': [0, 0, 0]}})
        mundo = world()
        mundo['alvos'][ana] = {'tipo': 'npc'}
        walking = self.play(data, mundo=mundo)['salvo']
        walking['npcs'] = {ana: {'pes': [0, 0, 0], 'giro': 0, 'andando': True, 'pose': '', 'pose_segundos': 0, 'dono': 'r/1',
                                 'lugar': 'r/porta', 'destino': [3, 0, 0],
                                 'rota': {'pontos': [[3, 0, 0, False]], 'proximo': 0, 'espera': 0}}}
        # A sonda não tem navegação: quem continua andando para o dono da rota.
        out = self.play(data, mundo=mundo, restaurar=walking, passos_depois=[{'quadros': 1}])
        self.assertIn('npc.andar sem suporte do host', out['erro_depois'])
        out = self.play(data, mundo=mundo, restaurar=walking, passos_depois=[{'pedir': 'pegar'}, {'quadros': 2}])
        self.assertEqual((out['pedidos'], out['erro_depois']), ([True], None))

    def test_deadline_restarts_is_saved_and_follows_the_clock(self):
        refs = {'r/1': {'quem': 'mesa'}}
        data = scene({'r/1': deadline(False)}, refs)
        self.assertEqual(self.play(data, [{'quadros': 30}])['textos'], [])
        out = self.play(data, [{'quadros': 30}], passos_depois=[{'quadros': 40}])
        self.assertEqual((out['erro_depois'], out['textos']), (None, ['mesa']))
        clocked = scene({'r/1': deadline(True)}, refs)
        self.assertEqual(self.play(clocked, [{'quadros': 10}], world(relogio=10))['textos'], ['mesa'])
        self.assertIn('alvo.prazo: esta cena não tem relógio.', self.play(clocked, [{'quadros': 1}])['erro'])

    # Relógio.

    def test_losing_the_clock_stops_who_waits_for_it(self):
        lose = [{'quadros': 2}, {'relogio': None}, {'quadros': 1}]
        waiting = graph({'inicio': ('evento.inicio', {}), 'fim': warn('fim'),
                         'esperar': ('fluxo.esperar', {'segundos': 10, 'pelo_relogio': True})},
                        'inicio.saida esperar.entrada', 'esperar.saida fim.entrada')
        out = self.play(scene({'r/1': waiting}), lose, world(relogio=1))
        self.assertEqual(out['erro'], f'Blueprint g-r/1, objeto r/1, nó inicio: evento.inicio: {CLOCK_LOST}')
        # Para quem ouve aquele prazo, e não o primeiro que ouve algum.
        other = graph({'venceu': ('alvo.venceu', {'nome': 'outro'}), 'avisar': warn('outro')}, 'venceu.saida avisar.entrada')
        data = scene({'r/0': other, 'r/1': deadline(True)}, {'r/1': {'quem': 'mesa'}})
        out = self.play(data, lose, world(relogio=1))
        self.assertEqual(out['erro'], f'Blueprint g-r/1, objeto r/1, nó venceu: alvo.venceu: {CLOCK_LOST}')
        self.assertNotIn('prazos', out['salvo'])
        out = self.play(at_hour(60), lose, world(relogio=1))
        self.assertEqual(out['erro'], 'Blueprint g-r/1, objeto r/1, nó chegou: relogio.chegou: esta cena não tem relógio. '
                                      'Tire este nó ou abra uma cena com relógio.')

    def test_hour_comes_once_a_day_across_midnight(self):
        def heard(second, start, *steps, **extra):
            out = self.play(at_hour(second), steps, world(relogio=600, inicio=start), **extra)  # 10 s por quadro.
            self.assertIsNone(out['erro'])
            return out['textos']
        jump, frame = {'relogio': {'pula': DAY}}, {'quadros': 1}
        self.assertEqual(heard(0, DAY - 45, {'quadros': 4}), [])
        self.assertEqual(heard(0, DAY - 45, {'quadros': 20}), ['chegou'])
        self.assertEqual(heard(60, DAY - 45, {'quadros': 10}), [])
        self.assertEqual(heard(60, DAY - 45, {'quadros': 20}), ['chegou'])
        self.assertEqual(heard(3600, 0, frame, {'relogio': {'pula': 2 * DAY}}, {'quadros': 5}), ['chegou'])
        self.assertEqual(heard(3600, 0, frame, jump, frame, jump, frame), ['chegou'] * 2)
        self.assertEqual(heard(3600, 0, frame, passos_depois=[jump, frame]), ['chegou'])

    def test_hour_does_not_come_by_starting_on_it_or_by_setting_the_time(self):
        out = self.play(at_hour(3600), [{'quadros': 5}], world(relogio=1, inicio=3600))
        self.assertEqual((out['erro'], out['textos']), (None, []))
        late = [{'quadros': 2}, {'relogio': {'inicio': 7200}}, {'quadros': 2}]
        self.assertEqual(self.play(at_hour(3600), late, world(relogio=1))['textos'], [])
        late += [{'relogio': {'pula': DAY}}, {'quadros': 1}]
        self.assertEqual(self.play(at_hour(3600), late, world(relogio=1))['textos'], ['chegou'])

    def test_hour_is_skipped_while_the_last_one_still_runs(self):
        slow = graph({'chegou': ('relogio.chegou', {'hora': 3600}), 'esperar': ('fluxo.esperar', {'segundos': .5}),
                      'avisar': warn('chegou')}, 'chegou.saida esperar.entrada', 'esperar.saida avisar.entrada')
        jump = [{'relogio': {'pula': DAY}}, {'quadros': 1}]
        out = self.play(scene({'r/1': slow}), [{'quadros': 1}, *jump, *jump, {'quadros': 90}], world(relogio=1))
        self.assertEqual((out['erro'], out['textos']), (None, ['chegou']))

    # Nó que espera um sistema.

    def waiting(self):
        return scene({'r/1': graph({
            'inicio': ('evento.inicio', {}), 'pedir': ('energia.mudar', {'ligada': True}), 'fim': warn('respondido'),
        }, 'inicio.saida pedir.entrada', 'pedir.saida fim.entrada')})

    def test_parked_node_follows_only_its_own_ticket(self):
        answer = {'responder': 0}
        out = self.play(self.waiting(), [{'quadros': 5}, answer, answer], passos_depois=[{'quadros': 5}])
        self.assertEqual((out['erro'], out['pedidos'], out['textos']), (None, [True, False], ['respondido']))

    def test_loaded_game_asks_again_and_refuses_the_old_ticket(self):
        out = self.play(self.waiting(), [{'quadros': 5}],
                        passos_depois=[{'quadros': 2}, {'responder': 0}, {'responder': 1}])
        self.assertEqual((out['erro_depois'], out['pedidos'], out['textos']), (None, [False, True], ['respondido']))

    def test_answer_or_output_the_node_does_not_have_stops_the_blueprint(self):
        for wrong in ({'saida': 256}, {'valor': 1}):
            out = self.play(self.waiting(), [{'quadros': 1}, {'responder': 0, **wrong}, {'quadros': 1}])
            self.assertIn('energia.mudar: o sistema respondeu por uma saída que o nó não tem', out['erro'])
        ask = graph({'inicio': ('evento.inicio', {}), 'ligada': ('energia.ligada', {}), 'se': ('fluxo.condicao', {})},
                    'inicio.saida se.entrada', 'ligada.resultado se.teste')
        out = self.play(scene({'r/1': ask}), [{'quadros': 1}], world(energia=True))
        self.assertIn('o nó escreveu numa saída que não tem', out['erro'])

    # Estado da partida e save.

    def test_aim_and_clock_continue_across_the_save(self):
        looked = graph({'mudou': ('mira.mudou', {'alcance': 3}), 'se': ('fluxo.condicao', {}),
                        'entrou': warn('entrou'), 'saiu': warn('saiu')},
                       'mudou.saida se.entrada', 'mudou.achou se.teste', 'se.verdadeiro entrou.entrada', 'se.falso saiu.entrada')
        look, away, frame = {'mirar': 'a'}, {'mirar': None}, {'quadros': 1}
        data = scene({'r/1': looked})
        self.assertEqual(self.play(data, [look, frame], passos_depois=[frame, away, frame])['textos'], ['entrou', 'saiu'])
        self.assertEqual(self.play(data, [look, frame], passos_depois=[away, frame])['textos'], ['entrou', 'saiu'])
        clocked = scene({'r/1': graph({'inicio': ('evento.inicio', {}), 'fim': warn('fim'),
                                       'esperar': ('fluxo.esperar', {'segundos': 10, 'pelo_relogio': True})},
                                      'inicio.saida esperar.entrada', 'esperar.saida fim.entrada')})
        mundo = world(relogio=60)  # Um segundo de relógio por quadro: a espera acaba no 11º.
        self.assertEqual(self.play(clocked, [{'quadros': 5}], mundo, passos_depois=[{'quadros': 5}])['textos'], [])
        self.assertEqual(self.play(clocked, [{'quadros': 5}], mundo, passos_depois=[{'quadros': 6}])['textos'], ['fim'])

    def test_save_keeps_the_clock_only_for_who_counts_on_it(self):
        def wait(clocked):
            return graph({'inicio': ('evento.inicio', {}), 'esperar': ('fluxo.esperar', {'segundos': 9, 'pelo_relogio': clocked})},
                         'inicio.saida esperar.entrada')

        def every(clocked):
            return graph({'bate': ('evento.intervalo', {'segundos': 9, 'pelo_relogio': clocked}), 'avisar': warn('bate')},
                         'bate.saida avisar.entrada')
        for name, make in (('espera', wait), ('intervalo', every), ('prazo', deadline)):
            refs = {'r/1': {'quem': 'mesa'}} if make is deadline else {}
            for clocked in (False, True):
                with self.subTest(name, clocked=clocked):
                    out = self.play(scene({'r/1': make(clocked)}, refs), [{'quadros': 3}], world(relogio=1))
                    self.assertEqual((out['erro'], 'relogio' in out['salvo']), (None, clocked))
        self.assertIn('relogio', self.play(at_hour(3600), [{'quadros': 3}], world(relogio=1))['salvo'])

    def test_rule_that_passed_the_action_cannot_hold_it(self):
        both = graph({'pedida': ('acao.pedida', {'acao': 'pegar'}), 'seq': ('fluxo.sequencia', {}), 'passar': ('acao.passar', {}),
                      'segurar': ('acao.segurar', {'acao': 'pegar', 'segundos': 1})}, 'pedida.saida seq.entrada',
                     'seq.1 passar.entrada', 'seq.2 segurar.entrada')
        out = self.play(scene({'r/1': both}), [{'pedir': 'pegar'}, {'quadros': 1}])
        self.assertIn('acao.segurar: esta regra passou a ação adiante', out['erro'])

    def test_unknown_npc_used_only_by_a_value_is_refused(self):
        ask = graph({'inicio': ('evento.inicio', {}), 'andando': ('npc.andando', {'npc': 'quem'}), 'se': ('fluxo.condicao', {})},
                    'inicio.saida se.entrada', 'andando.resultado se.teste', parameters={'quem': 'npc'})
        with self.assertRaisesRegex(AssertionError, 'NPC desconhecido: r/ninguem'):
            self.play(scene({'r/1': ask}, {'r/1': {'quem': 'r/ninguem'}}), [{'quadros': 1}])

    def test_shared_variable_is_the_same_in_every_blueprint(self):
        shared = {'total': {'tipo': 'number', 'valor': 0, 'ajustavel': False, 'escopo': 'partida'}}
        add = graph({'pedida': ('acao.pedida', {'acao': 'pegar'}), 'ler': ('variavel.ler', {}, {'variavel': 'total'}),
                     'somar': ('valor.somar', {'b': 1}), 'gravar': ('variavel.gravar', {}, {'variavel': 'total'})},
                    'pedida.saida gravar.entrada', 'ler.valor somar.a', 'somar.resultado gravar.valor', variables=shared)
        show = graph({'pedida': ('acao.pedida', {'acao': 'usar'}), 'ler': ('variavel.ler', {}, {'variavel': 'total'}),
                      'texto': ('valor.texto', {'modelo': '{n}'}), 'avisar': ('tela.avisar', {'segundos': 1})},
                     'pedida.saida avisar.entrada', 'ler.valor texto.n', 'texto.texto avisar.texto', variables=shared)
        out = self.play(scene({'r/1': add, 'r/2': show}), [{'pedir': 'pegar'}, {'pedir': 'pegar'}, {'pedir': 'usar'}],
                        passos_depois=[{'pedir': 'pegar'}, {'pedir': 'usar'}])
        self.assertEqual(out['textos'], ['2', '3'])

    def test_new_rule_opens_an_old_game_already_started(self):
        start = graph({'inicio': ('evento.inicio', {}), 'avisar': warn('começou')}, 'inicio.saida avisar.entrada')
        old = scene({'r/1': on_action('velha')})
        new = scene({'r/1': on_action('velha'), 'r/2': start, 'r/3': on_action('nova', 2)})
        out = self.play(old, [{'quadros': 5}], dados_depois=new, passos_depois=[{'quadros': 5}, {'mirar': 'a'}, {'pedir': 'pegar'}])
        self.assertNotIn('erro_restauracao', out)
        self.assertEqual((out['erro_depois'], out['textos']), (None, ['nova']))
        # Uma partida nova na mesma cena começa a regra.
        self.assertEqual(self.play(new, [{'quadros': 5}])['textos'], ['começou'])
        # A regra tirada da cena não impede a partida de abrir.
        out = self.play(new, [{'quadros': 5}], dados_depois=old)
        self.assertNotIn('erro_restauracao', out)

    def test_version_1_save_still_opens(self):
        data = {'graphs': {'g': graph({'acionado': ('objeto.acionado', {}), 'esperar': ('fluxo.esperar', {'segundos': 1}),
                                       'avisar': warn('fim')}, 'acionado.saida esperar.entrada', 'esperar.saida avisar.entrada')},
                'bindings': {'casa/asset/a': {'graph': 'g', 'refs': {}}}}
        steps = [{'acionar': 'casa/asset/a'}, {'quadros': 30}]
        now = self.play(data, steps)['salvo']
        self.assertEqual(now['versao'], 3)
        previous = self.play(data, restaurar=now | {'versao': 2}, passos_depois=[{'quadros': 40}])
        self.assertEqual(previous['textos'], ['fim'])
        future = self.play(data, restaurar=now | {'versao': 4})
        self.assertIn('versão desconhecida', future['erro_restauracao'])
        # A versão 1 só não tem os campos novos.
        old = {'versao': 1, 'objetos': {'casa/asset/a': {key: now['objetos']['casa/asset/a'][key] for key in (
            'grafo', 'impressao', 'iniciado', 'parado', 'variaveis', 'fios', 'uma_vez')}}}
        out = self.play(data, restaurar=old, passos_depois=[{'quadros': 40}])
        self.assertNotIn('erro_restauracao', out)
        self.assertEqual(out['textos'], ['fim'])
        broken = copy.deepcopy(old)
        broken['objetos']['casa/asset/a']['fios']['acionado']['pilha'] = ['sumiu']
        self.assertIn('nó desconhecido: sumiu', self.play(data, restaurar=broken)['erro_restauracao'])

    def test_npc_movement_node_and_save(self):
        npc_id = 'casa/npc/celina'
        def make_data(estado, movimentos=('Cansado',), wired=False):
            nodes = {
                'inicio': ('evento.inicio', {}),
                'mover': ('npc.movimento', {'npc': 'npc'} if wired else {'npc': 'npc', 'estado': estado}),
            }
            edges = ['inicio.saida mover.entrada']
            if wired:
                nodes['txt'] = ('valor.texto', {'modelo': estado})
                edges.append('txt.texto mover.estado')
            return {
                'graphs': {'g': graph(nodes, *edges, parameters={'npc': 'npc'})},
                'bindings': {npc_id: {'graph': 'g', 'refs': {'npc': npc_id}}},
                'npcs': {npc_id: {'name': 'Celina', 'position': [0, 0, 0], 'movimentos': list(movimentos)}},
            }

        # Estado válido atualiza movimentos e é salvo/restaurado.
        out = self.play(make_data('Cansado'), [{'quadros': 1}])
        self.assertIsNone(out['erro'])
        self.assertIsNone(out['erro_depois'])
        self.assertEqual(out['movimentos'][npc_id], 'Cansado')
        self.assertEqual(out['movimentos_depois'][npc_id], 'Cansado')
        self.assertEqual(out['salvo']['npcs'][npc_id]['movimento'], 'Cansado')

        # Normal limpa movimentos e omite "movimento" do save.
        out_norm = self.play(make_data('Normal'), [{'quadros': 1}])
        self.assertIsNone(out_norm['erro'])
        self.assertEqual(out_norm['movimentos'][npc_id], '')
        self.assertNotIn('movimento', out_norm['salvo']['npcs'][npc_id])

        # Estado inexistente (literal e por fio) para com erro e parada no nó.
        for wired in (False, True):
            with self.subTest(wired=wired):
                bad = self.play(make_data('Bêbado', wired=wired), [{'quadros': 1}])
                self.assertIn('Celina não tem o movimento Bêbado.', bad['erro'])
                self.assertEqual(bad['parada'], {'grafo': 'g', 'no': 'mover', 'objeto': npc_id})

        # Salvo antigo sem "movimento" abre normalmente.
        old_save = copy.deepcopy(out['salvo'])
        old_save['npcs'][npc_id].pop('movimento')
        reopened = self.play(make_data('Cansado'), restaurar=old_save)
        self.assertNotIn('erro_restauracao', reopened)
        self.assertEqual(reopened['movimentos_depois'][npc_id], '')

        # Salvo com estado que o NPC não tem mais falha na restauração.
        stale = self.play(make_data('Cansado'), restaurar=out['salvo'], dados_depois=make_data('Cansado', movimentos=()))
        self.assertIn('Celina não tem o movimento Cansado.', stale['erro_restauracao'])

    def test_rule_turned_off_runs_only_when_cited(self):
        data = scene({'r/1': on_action('citada')}, off=('r/1',))
        steps = [{'mirar': 'a'}, {'pedir': 'pegar'}]
        self.assertEqual(self.play(data, steps)['pedidos'], [False])
        self.assertEqual(self.play(data, steps, citadas=['r/1'])['textos'], ['citada'])

    def test_literal_out_of_range_is_refused_and_by_wire_stops(self):
        data = scene({'r/1': on_action('x', alcance=1001)})
        with self.assertRaisesRegex(AssertionError, 'alcance fora de 0 a 1000'):
            self.play(data)
        wired = graph({'pedida': ('acao.pedida', {'acao': 'pegar'}), 'soma': ('valor.somar', {'a': -5, 'b': 1}),
                       'prazo': ('alvo.prazo', {'nome': 'x'})}, 'pedida.saida prazo.entrada', 'pedida.alvo prazo.alvo',
                      'soma.resultado prazo.segundos')
        out = self.play(scene({'r/1': wired}), [{'mirar': 'a'}, {'pedir': 'pegar'}, {'quadros': 1}])
        self.assertIn('alvo.prazo: segundos fora de 0 a 3.1536e+07.', out['erro'])

    # Custo.

    def test_64_idle_rules_fit_the_frame_and_do_not_allocate(self):
        rule = graph({
            'pedida': ('acao.pedida', {'acao': 'pegar', 'grupo': 'caixa'}),
            'mudou': ('mira.mudou', {'alcance': 3, 'grupo': 'marcado'}),
            'entrou': ('evento.entrou', {'centro': 'centro', 'raio': 4, 'grupo': 'caixa'}),
            'ouvir': ('evento.recebido', {'nome': 'queda'}),
            'inicio': ('evento.inicio', {}), 'esperar': ('fluxo.esperar', {'segundos': 1e6}),
            'intervalo': ('evento.intervalo', {'segundos': 1e6}), 'chegou': ('relogio.chegou', {'hora': 3600}),
            'nada': ('valor.nao', {'a': True}), 'se': ('fluxo.condicao', {}),
        }, 'pedida.saida se.entrada', 'mudou.saida se.entrada', 'entrou.saida se.entrada', 'ouvir.saida se.entrada',
            'intervalo.saida se.entrada', 'chegou.saida se.entrada', 'nada.resultado se.teste', 'inicio.saida esperar.entrada',
            parameters={'centro': 'alvo'})
        ids = [f'r/{i}' for i in range(64)]
        data = scene(dict.fromkeys(ids, rule), dict.fromkeys(ids, {'centro': 'mesa'}), properties={'a': {'marcado': 1}})
        out = self.play(data, [{'mirar': 'a'}, {'quadros': 2}], world(relogio=1), custo=2000)
        self.assertIsNone(out['erro'])
        cost = out['custo']
        self.assertEqual(cost['alocacoes'], 0)
        self.assertLessEqual(cost['mediana'], .10, cost)
        self.assertLessEqual(cost['p99'], .25, cost)


if __name__ == '__main__':
    unittest.main()
