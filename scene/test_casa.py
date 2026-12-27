"""Domínio casa (venn/domains/casa.cpp) e os blueprints prontos dele, na sala sintética de `targets_probe.cpp`, com a
demolição e o Jolt de verdade e sem GPU. A sala tem uma parede de madeira em x = 0, a única que `casa.estrutura` descreve.

Cada `play` é uma execução do jogo. Rodar: `python3 -m unittest test_casa`. Compila com a build existente (ver
test_ragdoll.compile_probe).
"""
import json
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

import bake
import test_ragdoll
import test_targets
from test_blueprint_machine import graph, warn
from test_creature import ENGINE
from test_targets import ANA, BOX, DOOR, PICTURE, RUG, SWITCH, TABLE, scene

PHYSICS = ('venn/rubble.cpp', 'venn/solids.cpp')
SOURCES = (*(s for s in test_targets.SOURCES if s != 'scene/targets_probe.cpp'), *PHYSICS, 'venn/domains/casa.cpp', 'venn/ruins.cpp',
           'venn/demolition.cpp', 'venn/dust.cpp', 'scene/casa_probe.cpp')
WALL = 5  # Corpo da parede em x = 0, de z = -3 a z = 1.
EYE = [-2, 1.6, 0]
AT_DOOR = (('ficar', [[-1.2, 0, 1.45], [0, 1.2, 1.45]]),)
AT_WALL = (('ficar', [[-1.2, 0, -1], [0, 1.4, -1]]),)


def ready(name, **changes):
    """Grafo do pronto, com os ajustes de `changes`."""
    made = json.loads((ENGINE / f'blueprints/{name}.json').read_text(encoding='utf-8'))['graph']
    for key, value in changes.items():
        made['variables'][key]['valor'] = value
    return made


def rules(**all_rules):
    """Cena com as regras {nome: grafo ou (grafo, refs)}."""
    return scene({f'A/regra/{key}': value if isinstance(value, tuple) else (value, {}) for key, value in all_rules.items()})


def event(node, *outs, text='{a}'):
    """Regra que avisa o alvo e o número ou o sim e não de um evento da casa."""
    nodes = {'evento': (node, {}), 'nome': ('alvo.nome', {}), 'texto': ('valor.texto', {'modelo': text}),
             'se': ('fluxo.condicao', {}), 'sim': ('tela.avisar', {'segundos': 1}), 'nao': warn('não')}
    return graph(nodes, 'evento.saida se.entrada', f'evento.{outs[0]} nome.alvo', f'evento.{outs[1]} se.teste', 'nome.nome texto.a',
                 'texto.texto sim.texto', 'se.verdadeiro sim.entrada', 'se.falso nao.entrada')


# Quem bate: a ferramenta do autor, que avisa a estrutura do ponto que acertou.
HAMMER = graph({'pedida': ('acao.pedida', {'acao': 'hammer'}), 'mira': ('mira.superficie', {'alcance': 3}),
                'bater': ('evento.emitir', {'nome': 'golpe_na_estrutura'})}, 'pedida.saida bater.entrada', 'mira.ponto bater.alvo')


class Walls(test_targets.Bench):
    """A sala com a estrutura da parede de madeira, para quem prova a casa junto com outros domínios."""
    SOURCES = SOURCES

    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.folder = Path(folder.name)
        cls.probe = test_ragdoll.compile_probe(cls.folder, cls.SOURCES, PHYSICS, ('-iquote', ENGINE / 'venn', '-Wl,--wrap=_Znwm'))
        cls.package = cls.folder / 'casa.vig'
        cls.package.write_bytes(b'sala')
        wood = dict(name='madeira', layer=0, meters=1., family=0, pattern=1)
        structure = dict(
            magic='EST1', version=1, package_bytes=4, package_digest=bake.structure_digest(4, b'sala'), materials=[wood],
            houses=[dict(id='A', foundation=0, panes=[], boxes=[
                dict(c=[0, -.06, 0], s=[10, .12, 6], m=0), dict(c=[0, 1.42, -1], s=[.2, 2.84, 4], m=0, solid=True, core=True)],
                entities=[dict(id='A/foundation', kind='foundation', boxes=[]),
                          dict(id='A/floor', kind='floor', boxes=[0], supports=[0], core=1, floor=0, thickness=.12),
                          dict(id='A/wall/meio', kind='wall', boxes=[1], supports=[0], core=0, floor=0, thickness=.2, a=[0, -3], b=[0, 1])])],
            static=[[0, 0, 0, -1], [0, 1, 1, WALL]])
        cls.package.with_suffix('.estrutura').write_text(json.dumps(structure), encoding='utf-8')

    def setUp(self):
        self.file = self.folder / 'livre.json'
        self.file.unlink(missing_ok=True)

    def run_probe(self, steps, cena=None, **extra):
        cena = cena or scene()
        cena['layers'] = ['procedural: madeira']
        cena['sound']['layers'] = [1]
        done = super().run_probe(steps, cena, **{'pacote': str(self.package), **extra})
        done.stdout = done.stdout.rstrip().rpartition('\n')[2]  # Antes vêm as linhas de Ruins.
        return done

    def near_enough(self, one):
        """Sem o último dígito: a pedra que ainda cai volta do arquivo com o arredondamento da rotação."""
        if isinstance(one, float):
            return round(one, 6)
        if isinstance(one, list):
            return [self.near_enough(part) for part in one]
        return {key: self.near_enough(part) for key, part in one.items()} if isinstance(one, dict) else one

    def kept(self, before, look, cena):
        """O que `look` diz depois de `before`; carregar noutra execução tem de dizer o mesmo e gravar a mesma casa."""
        done = self.play(*before, ('salvar', str(self.file)), look, ('partida', 0), cena=cena)
        again = self.play(('carregar', str(self.file)), look, ('partida', 0), cena=cena)
        self.assertEqual((done[-3], again[0]), ('', ''))
        self.assertEqual(again[1], done[-2])
        self.assertEqual(self.near_enough(again[2]['mundo']['casa']), self.near_enough(done[-1]['mundo']['casa']))
        return done[-2]

    def broken(self, change, cause, cena):
        """O arquivo com `change` feito na parte da casa é recusado com `cause`, e a partida não muda."""
        saved = json.loads(self.file.read_text(encoding='utf-8'))
        change(saved['mundo']['casa'])
        other = self.file.with_name('outra.json')
        other.write_text(json.dumps(saved), encoding='utf-8')
        before, answer, after = self.play(('quadros', 2), ('partida', 0), ('carregar', str(other)), ('partida', 0), cena=cena)
        self.assertIn(cause, answer)
        self.assertEqual(after, before)


class House(Walls):
    # Portas.

    def test_locked_door_refuses_the_player_and_the_npcs(self):
        cena = rules(tranca=ready('porta-tranca'))
        locked, used, still, crosses, shown, free, opened, state = self.play(
            *AT_DOOR, ('apertar', 'lock'), ('usar', 0), ('quadros', 5), ('porta', DOOR), ('alcanca', [ANA, [3, 0, 0]]), ('avisos', 0),
            ('apertar', 'lock'), ('usar', 0), ('porta', DOOR), cena=cena)
        self.assertEqual((locked, used, free, opened), ('regra', '[E] Abrir porta', 'regra', '[E] Abrir porta'))
        self.assertEqual(still, dict(aberta=False, encostada=True, trancada=True, vedada=False))
        self.assertFalse(crosses)
        self.assertEqual(shown, ['Porta trancada.', 'A porta está trancada. Destranque antes de abrir.'])
        self.assertEqual((state['aberta'], state['trancada']), (True, False))

    def test_open_door_is_not_locked_nor_sealed(self):
        cena = rules(tranca=ready('porta-tranca'), vedacao=ready('porta-vedacao'))
        *_, shown = self.play(('abrir', 0), ('ficar', [[-1.2, 0, 1.45], [-.4, 1.2, 1]]),
                              ('apertar', 'lock'), ('apertar', 'seal'), ('avisos', 0), cena=cena)
        self.assertEqual(shown, ['A porta está aberta. Encoste antes de trancar.', 'A porta está aberta. Encoste antes de vedar.'])

    def test_sealing_ends_when_the_door_opens(self):
        cena = rules(vedacao=ready('porta-vedacao'))
        _, sealed, opened, shown = self.play(*AT_DOOR, ('apertar', 'seal'), ('porta', DOOR), ('abrir', 0), ('porta', DOOR), ('avisos', 0), cena=cena)
        self.assertEqual((sealed['vedada'], opened['vedada'], opened['aberta']), (True, False, True))
        self.assertEqual(shown, ['Fresta vedada. A fita sai quando a porta abrir.'])

    def test_door_events_tell_which_door_and_how(self):
        cena = rules(evento=event('porta.mudou', 'porta', 'aberta'))
        *_, shown = self.play(*AT_DOOR, ('usar', 0), ('quadros', 90), ('ficar', [[-1.2, 0, 1.45], [-.4, 1.2, 1]]),
                              ('usar', 0), ('quadros', 90), ('avisos', 0), cena=cena)
        self.assertEqual(shown, ['porta', 'não'])

    def test_door_state_comes_back_from_the_file(self):
        cena = rules(tranca=ready('porta-tranca'), vedacao=ready('porta-vedacao'))
        state = self.kept([*AT_DOOR, ('apertar', 'lock'), ('apertar', 'seal'), ('quadros', 2)], ('porta', DOOR), cena)
        self.assertEqual(state, dict(aberta=False, encostada=True, trancada=True, vedada=True))
        self.broken(lambda house: house.update(trancadas=['A/wall/outra/door']), 'a porta "A/wall/outra/door" da partida salva não existe mais', cena)
        # Uma partida nova depois dela começa destrancada.
        self.assertFalse(self.play(*AT_DOOR, ('apertar', 'lock'), ('apertar', 'lock'), ('porta', DOOR), cena=cena)[-1]['trancada'])

    # Arraste.

    def dragging(self, speed=.6):
        cena = rules(arrasto=ready('movel-arrastavel'))
        cena['studio']['properties'] = {BOX: {'arrastavel': speed}}
        return cena

    BY_BOX = (('ficar', [[-3, 0, 0], [-3, .5, 1]]),)

    def test_any_object_with_the_property_follows_at_its_speed(self):
        hint, taken, place, back, after, body = self.play(
            *self.BY_BOX, ('dica', 0), ('apertar', 'drag'), ('andar', [-1, 60]), ('lugar', BOX), ('soltar', 0), ('quadros', 2), ('lugar', BOX),
            ('andar', [-1, 30]), ('lugar', BOX), ('corpo', BOX), cena=self.dragging())
        self.assertEqual((hint, taken), ('[G] Segure para arrastar', 'regra'))
        self.near(place, [-3, 0, .4], .02)  # 0,6 m/s por um segundo.
        self.near(back, place)
        self.near(after, place)
        self.near(body[:2], [place[0], place[2]])

    def test_dragged_piece_stops_at_the_wall_and_is_drawn_where_it_is(self):
        place, drawn = self.play(*self.BY_BOX, ('apertar', 'drag'), ('desenhos', 0), ('andar', [1, 400]), ('lugar', BOX), ('desenhos', 0),
                                 cena=self.dragging(3))[-2:]
        self.near(place, [-3, 0, 2.6], .03)  # O caixote tem 80 cm, e a parede está em z = 3.
        self.near(drawn[-1][1], place)

    def test_object_without_the_property_stays(self):
        cena = rules(arrasto=ready('movel-arrastavel'))
        self.assertEqual(self.play(*self.BY_BOX, ('dica', 0), ('apertar', 'drag'), cena=cena), ['', 'nada'])

    def test_drag_in_the_middle_comes_back_and_ends_with_the_key_up(self):
        cena = self.dragging()
        place = self.kept([*self.BY_BOX, ('apertar', 'drag'), ('andar', [-1, 30])], ('lugar', BOX), cena)
        self.near(place, [-3, 0, .7], .02)
        held, late, free = self.play(('carregar', str(self.file)), ('jogador', 0), ('quadros', 3), ('lugar', BOX), ('jogador', 0), cena=cena)[1:]
        self.assertEqual((held['arrasta'], free['arrasta']), (13, -1))
        self.near(late, place)
        self.broken(lambda house: house['arrasto'].update(movel='A/instance/outra'), 'o móvel "A/instance/outra" da partida salva não existe', cena)

    def test_scene_moving_or_hiding_the_dragged_piece_takes_it_from_the_hands(self):
        cena = self.dragging()
        held = [*self.BY_BOX, ('apertar', 'drag'), ('andar', [-1, 30])]
        *_, place, player, drawn, body = self.play(*held, ('desenhos', 0), ('mover', [BOX, [3, 0, .8]]), ('andar', [-1, 30]), ('lugar', BOX), ('jogador', 0),
                                                   ('desenhos', 0), ('corpo', BOX), cena=cena)
        self.near(place, [3, 0, .8])
        self.near(body[:2], [3, .8])
        self.near(drawn[-1][1], place)
        self.assertEqual(player['arrasta'], -1)
        drawn = self.play(*held, ('desenhos', 0), ('mostrar', [BOX, False]), ('andar', [-1, 30]), ('soltar', 0), ('quadros', 3), ('desenhos', 0), cena=cena)[-1]
        self.assertEqual({one[3] for one in drawn}, {0})
        # Escondida no arquivo, ela não reaparece por estar nas mãos na hora de carregar.
        self.play(('quadros', 1), ('mostrar', [BOX, False]), ('salvar', str(self.file)), cena=cena)
        drawn = self.play(*held, ('carregar', str(self.file)), ('quadros', 3), ('desenhos', 0), cena=cena)[-1]
        self.assertEqual(drawn[-1][3], 0)

    def test_house_table_keeps_its_own_speed_and_obeys_a_rule(self):
        at_table = (('ficar', [[-3, 0, -.9], [-3, .5, -2]]),)
        place = self.play(*at_table, ('agarrar', [-1, 60]), ('lugar', TABLE))[-1]
        self.near(place, [-3, 0, -2 + .73], .02)
        before, after = self.play(('ficar', [[4.3, 0, -.9], [4.3, .6, -2]]), ('agarrar', [-1, 1]), ('jogador', 0), ('agarrar', [-1, 60]),
                                  ('jogador', 0))  # A poltrona.
        self.assertAlmostEqual(after['pes'][2] - before['pes'][2], .54, delta=.02)
        cena = self.dragging()
        cena['studio']['properties'] = {TABLE: {'arrastavel': .3}}
        place = self.play(*at_table, ('apertar', 'drag'), ('andar', [-1, 60]), ('lugar', TABLE), cena=cena)[-1]
        self.near(place, [-3, 0, -2 + .3], .02)

    # Exame.

    def test_examined_object_shows_its_note_until_the_player_returns(self):
        cena = scene(box_graph=ready('examinar-objeto', nota='Um caixote pesado.'))
        cena['studio']['bindings'][BOX]['refs'] = {}
        used, _, near, _, done = self.play(*self.BY_BOX, ('usar', 0), ('jogador', 0), ('quadros', 30), ('jogador', 0), ('voltar', 0), ('jogador', 0),
                                           ('quadros', 30), ('jogador', 0), cena=cena)
        self.assertEqual((used, near['nota'], done['nota']), ('[E] Acionar', 'Um caixote pesado.', None))
        self.assertGreater(near['zoom'], 2.8)
        self.assertEqual(done['zoom'], 1)
        seen = self.kept([*self.BY_BOX, ('usar', 0), ('quadros', 8)], ('jogador', 0), cena)
        self.assertEqual(seen['nota'], 'Um caixote pesado.')
        self.assertTrue(1 < seen['zoom'] < 2.8)

    # Golpe, escombro e desabamento.

    def test_blow_away_from_the_structure_does_nothing(self):
        cena = rules(marreta=HAMMER, parede=ready('estrutura-danificada'))
        *_, house, failure = self.play(*self.BY_BOX, ('olhar', [-3, .5, 1]), ('mover', [BOX, [-3, 0, 1]]), ('apertar', 'hammer'), ('quadros', 2),
                                       ('casa', WALL), ('falha', 0), cena=cena)
        self.assertEqual((house['pedras'], failure), (0, ''))

    def test_closing_the_house_gives_the_wall_back(self):
        cena = rules(marreta=HAMMER, parede=ready('estrutura-danificada'))
        first, _, last = self.play(('casa', WALL), *AT_WALL, ('apertar', 'hammer'), ('quadros', 30), ('fechar_casa', 0), ('casa', WALL), cena=cena)
        self.assertEqual(last, first)

    def test_package_of_another_house_stops_the_blueprint_with_the_cause(self):
        cena = rules(marreta=HAMMER, parede=ready('estrutura-danificada'))
        other = self.folder / 'outra.vig'
        other.write_bytes(b'nada')
        failure = self.play(*AT_WALL, ('apertar', 'hammer'), ('quadros', 1), ('falha', 0), cena=cena, pacote=str(other))[-1]
        self.assertIn('casa.golpear', failure)
        self.assertIn('casa.estrutura', failure)

    # Assento.

    def test_shelter_takes_the_player_in_and_out(self):
        cena = rules(abrigo=(ready('veiculo-abrigo'), {'assento': BOX, 'saida': PICTURE}))
        hint, came, inside, walked, sweep, left, out = self.play(
            *self.BY_BOX, ('dica', 0), ('apertar', 'cab'), ('quadros', 2), ('jogador', 0), ('andar', [1, 60]), ('jogador', 0), ('dica', 0),
            ('apertar', 'cab'), ('quadros', 2), ('jogador', 0), cena=cena)
        self.assertEqual((hint, came, sweep, left), ('[E] Entrar', 'regra', '[E] Sair', 'regra'))
        self.assertTrue(inside['sentado'])
        self.near(inside['olho'], [-3, 1.48, 1])
        self.near(walked['olho'], inside['olho'])
        self.assertFalse(out['sentado'])
        self.near(out['pes'], [-2, 0, -2.5])
        seen = self.kept([*self.BY_BOX, ('apertar', 'cab'), ('quadros', 2)], ('jogador', 0), cena)
        self.assertTrue(seen['sentado'])
        # Mirando numa porta, a tecla abre a porta, mesmo com o assento ao alcance.
        cena['studio']['graphs']['A/regra/abrigo']['variables']['alcance']['valor'] = 5
        used, door, there = self.play(*AT_DOOR, ('apertar', 'cab'), ('porta', DOOR), ('jogador', 0), cena=cena)
        self.assertEqual((used, door['aberta'], there['sentado']), ('casa', True, False))
        cena['studio']['graphs']['A/regra/abrigo']['variables']['alcance']['valor'] = 2.5
        far = self.play(('ficar', [[3, 0, 0], [4, 1, 0]]), ('apertar', 'cab'), ('jogador', 0), cena=cena)
        self.assertEqual((far[0], far[1]['sentado']), ('nada', False))

    def test_each_shelter_lets_the_player_out_by_its_own_exit(self):
        cena = rules(a_outro=(ready('veiculo-abrigo', alcance=.5), {'assento': RUG, 'saida': RUG}),
                     abrigo=(ready('veiculo-abrigo'), {'assento': BOX, 'saida': PICTURE}))
        _, inside, _, out, failure = self.play(*self.BY_BOX, ('apertar', 'cab'), ('quadros', 2), ('jogador', 0), ('apertar', 'cab'), ('quadros', 2),
                                               ('jogador', 0), ('falha', 0), cena=cena)
        self.assertTrue(inside['sentado'])
        self.near(inside['pes'], [-3, 0, 1])
        self.assertEqual((out['sentado'], failure), (False, ''))
        self.near(out['pes'], [-2, 0, -2.5])

    # Custo.

    def test_idle_house_does_not_allocate(self):
        for name, cena in (('sem regra', scene()), ('com portas, arraste e escombro', rules(
                tranca=ready('porta-tranca'), arrasto=ready('movel-arrastavel'), marreta=HAMMER, parede=ready('estrutura-danificada')))):
            with self.subTest(name):
                *_, cost = self.play(*AT_WALL, ('apertar', 'hammer'), ('quadros', 300), ('custo', 1000), cena=cena)
                self.assertEqual(cost['alocacoes'], 0, cost)
                self.assertLess(cost['dominio_us'], 50)

    # Erros claros.

    def test_wrong_target_and_missing_house_say_what_to_do(self):
        start = ('evento.inicio', {})
        for node, values, cause in (
                ('porta.trancar', {'porta': 'coisa', 'trancada': True}, 'porta.trancar: o alvo não é uma porta. Escolha uma porta.'),
                ('movel.segurar', {'movel': 'coisa', 'velocidade': 1}, 'só uma peça da Biblioteca com colisão se arrasta')):
            cena = rules(erro=(graph({'inicio': start, 'fazer': (node, values)}, 'inicio.saida fazer.entrada', parameters={'coisa': 'alvo'}),
                               {'coisa': PICTURE}))
            with self.subTest(node):
                self.assertIn(cause, self.play(('quadros', 1), ('falha', 0), cena=cena)[-1])
        failure = self.play(('fechar_casa', 0), *AT_DOOR, ('apertar', 'lock'), ('quadros', 1), ('falha', 0), cena=rules(tranca=ready('porta-tranca')))[-1]
        self.assertIn('esta cena não tem portas, móveis nem estrutura. Remova o nó ou abra uma cena com casa.', failure)


if __name__ == '__main__':
    unittest.main()
