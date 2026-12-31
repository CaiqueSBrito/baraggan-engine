"""Os prontos que cruzam domínios, com todos os sistemas de src/blueprint/domains abertos juntos como no jogo (`dominios_probe.cpp`).

A sala é a de test_casa, com a parede de madeira que se rompe, e a criatura é a de test_criaturas_blueprint. Cada `play` é
uma execução do jogo. Rodar: `python3 -m unittest test_dominios`. Compila com a build existente (ver test_ragdoll.compile_probe).
"""
import copy
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import library_blueprints
import test_casa
import test_caso_blueprint
import test_criaturas_blueprint
import test_intelligence_memory as memory
import test_itens
import test_pessoas
import test_targets
from test_blueprint_machine import graph
from test_casa import WALL
from test_caso_blueprint import LINES, clue
from test_targets import ANA, BOX, DOOR, PICTURE, RUG, TABLE

SOURCES = tuple(dict.fromkeys(source for test in (test_casa, test_itens, test_pessoas, test_caso_blueprint, test_criaturas_blueprint)
                              for source in test.SOURCES if not source.startswith('tests/native/'))) + (
                                  'src/blueprint/domains/veiculo.cpp',
                                  'tests/native/dominios_probe.cpp')
ASIDE = [3, 0, -.5]  # O caixote fora do caminho: o jogador só vai para onde cabe.
BEAST, RUI, REFUGE, YARD = 'criatura/fera', test_pessoas.RUI, test_pessoas.REFUGE, test_pessoas.YARD
AT_ANA, OVER_ANA = ('ir', [[-1.5, 0, 1], [-1.5, 1.1, 2.3]]), ('ir', [[-1.5, 0, 1], [-1.5, .2, 2.3]])
AT_WALL = ('ir', [[-1.2, 0, -1], [0, 1.4, -1]])
AT_BOX, AT_PICTURE = ('ir', [[-2, 0, .2], [-3, .5, 1]]), ('ir', [[-2, 0, -1.2], [-2, 1.2, -2.5]])
FAR = ('ir', [[4, 0, -1], [4.9, 1.6, -1]])  # No outro lado da parede.
SHOWN, FAILED = ('avisos', 0), ('falha', 0)
HOUR = 3600


def heard(*names):
    """Regra que avisa o nome de cada evento e de quem ele fala."""
    nodes, edges = {}, []
    for i, name in enumerate(names):
        nodes |= {f'e{i}': ('evento.recebido', {'nome': name}), f'n{i}': ('alvo.nome', {}), f't{i}': ('valor.texto', {'modelo': name + ' {a}'}),
                  f'v{i}': ('tela.avisar', {'segundos': 1})}
        edges += [f'e{i}.saida v{i}.entrada', f'e{i}.alvo n{i}.alvo', f'n{i}.nome t{i}.a', f't{i}.texto v{i}.texto']
    return graph(nodes, *edges)


def world(*names, values=None, refs=None, owners=None, properties=None, beast=None, species=None, device='tv', rules=None, layout=None):
    """Ana e Rui na sala, com os prontos `names`. `values`: ajustes por pronto; `refs`: por pronto; `owners`: quem usa os que
    são de um objeto ou NPC; `beast`: onde a fera começa, solta; `layout`: outras posições de peças da cena."""
    made = {name: library_blueprints.load(name) for name in names}
    owners = owners or {}
    cena = test_pessoas.cast(properties=properties, **{name: (copy.deepcopy(one['graph']), (refs or {}).get(name, {}))
                                                       for name, one in made.items() if name not in owners}, **(rules or {}))
    studio = cena['studio']
    for name, owner in owners.items():
        studio['graphs'][owner] = copy.deepcopy(made[name]['graph'])
        studio['bindings'][owner] = dict(graph=owner, refs=(refs or {}).get(name, {}))
    for name, changes in (values or {}).items():
        studio['bindings'][owners.get(name, f'A/regra/{name}')]['values'] = changes
    studio['items'] = {key: item for one in made.values() for key, item in one['dados'].get('items', {}).items()}
    studio['npcs'][ANA]['categories'] = LINES
    cena['layers'], cena['sound']['layers'], cena['devices'][0]['kind'] = ['procedural: madeira'], [1], device
    for key, at in (layout or {}).items():
        cena['entities'][key]['position'] = at
    if beast:
        cena['creatures'] = {'fera': dict(especie='fera-teste', posicao=beast, direcao=0)}
        cena['species'] = {'fera-teste': species or tame()}
    return cena


# Avisa a que distância do jogador o tiro pegou, em metros.
ACROSS = graph({'e': ('golpe.acertou', {}), 'eu': ('jogador.quem', {}), 'd': ('alvo.distancia', {}), 't': ('valor.texto', {'modelo': '{n}'}),
                'v': ('tela.avisar', {'segundos': 1})}, 'e.saida v.entrada', 'eu.jogador d.a', 'e.ponto d.b', 'd.metros t.n', 't.texto v.texto')


def tame(**body):
    """A fera do teste sem vontade própria: só faz o que as regras mandam."""
    made = copy.deepcopy(test_criaturas_blueprint.test_species())
    for key in ('comportamentos', 'rotina'):
        for part in made.values():
            if isinstance(part, dict) and key in part:
                part[key] = []
    made['corpo'].update(body)
    return made


def indoors(*names, **options):
    """A cena de test_itens, só com Ana, na sala com a parede de madeira."""
    cena = test_itens.ready(*names, **options)
    cena['layers'], cena['sound']['layers'] = ['procedural: madeira'], [1]
    return cena


class Scene(test_casa.Walls):
    SOURCES = SOURCES

    def run_probe(self, steps, cena=None, **extra):
        return super().run_probe(steps, cena or world(), **{'arquivo': str(self.file), **extra})

    def play(self, *steps, **options):
        """A falha de qualquer regra reprova."""
        *out, failure = super().play(*steps, FAILED, **options)
        self.assertEqual(failure, '')
        return out

    def both(self, before, after, **options):
        """Respostas de `after` sem parar, que precisam ser as de quem salva, fecha, abre e segue."""
        self.assertEqual(self.play(*before, ('salvar', str(self.file)), **options)[-1], '')
        opened, *again = self.play(('carregar', str(self.file)), *after, **options)
        straight = self.play(*before, SHOWN, ('sons', 0), *after, **options)[-len(again):]
        self.assertEqual((opened, again), ('', straight))
        return again


    def test_boarding_without_a_vehicle_follows_the_refusal_wire(self):
        rule = graph({'e': ('evento.inicio', {}), 'car': ('veiculo.embarcar', {}),
                      'v': ('tela.avisar', {'segundos': 1})},
                     'e.saida car.entrada', 'car.recusado v.entrada', 'car.motivo v.texto')
        notices = self.play(('quadros', 2), SHOWN, cena=world(rules={'entrar': rule}))[-1]
        self.assertEqual(notices, ['Esta cena não tem veículo dirigível.'])

    def test_take_all_the_equipment(self):
        def depot(**values):
            return indoors('inventario-e-deposito', 'retirar-equipamento', properties={BOX: {'deposito': 1}}, values=values | {'retirar-equipamento': {
                'alcance': 2.5, 'aviso_armadilha': ' Leve a armadilha.'} | values.get('retirar-equipamento', {})})
        cena = depot()
        start, press = ('quadros', 2), ('apertar', 'supply')
        away, _, told, *_ = self.play(start, ('mover', ['jogador', [3, 0, 0]]), press, ('avisos', 0), cena=cena)
        self.assertEqual(told, ['Vá até o depósito para retirar o equipamento.'])
        _, told, hand = self.play(start, press, ('avisos', 0), ('itens', 0), cena=cena)
        self.assertEqual(told, ['Equipamento retirado. Leve a armadilha.'])
        self.assertEqual(self.play(start, press, ('avisos', 0), cena=indoors('retirar-equipamento'))[-1], ['Este lugar não tem depósito.'])
        self.assertEqual([hand['quantos'][one] for one in ('camera', 'sensor', 'armadilha', 'uv')],
                         [{'mao': 2}, {'mao': 2}, {'mao': 1}, {'deposito': 1}])
        _, told, same = self.both([start, press], [press, ('avisos', 0), ('itens', 0)], cena=cena)
        self.assertEqual((told, same), (['Não há mais nada a retirar.'], hand))
        # Uma só vez: o que o jogador guardou depois fica no depósito.
        once = depot(**{'inventario-e-deposito': {'estoque_municao': 12}, 'retirar-equipamento': {'uma_vez': True}})
        *_, told, after = self.both([start, press, ('passar', ['camera', 'mao', 'deposito', 1])], [press, ('avisos', 0), ('itens', 0)], cena=once)
        self.assertEqual((told, after['quantos']['camera'], after['quantos']['municao']),
                         (['Não há mais nada a retirar.'], {'mao': 1, 'deposito': 1}, {'mao': 12}))

    TAPE = test_itens.look([-3, .5, 1])

    def test_recorder(self):
        cena = indoors('gravador', device='gravador')
        noise = ('ruido', [[-2, 1, 1], .9])
        record = [self.TAPE, ('apertar', 'interact'), ('painel', 0), ('tecla', test_itens.ONE), ('quadros', 5), noise, ('quadros', 60)]
        opened, panel, _ = self.play(*record, cena=cena)
        self.assertEqual((opened, panel), ('regra', 'aparelho'))
        self.assertEqual(self.play(*record, ('avisos', 0), cena=cena)[-1], ['Fita gravando.'])
        # Parar, tocar e arquivar, com a fita que gravava quando a partida foi salva.
        rest = [('apertar', 'interact'), ('tecla', test_itens.FOUR), ('quadros', 2), ('avisos', 0), ('tecla', test_itens.TWO), ('quadros', 2), ('avisos', 0),
                ('tecla', test_itens.FIVE), ('quadros', 2), ('avisos', 0), ('tecla', test_itens.ESCAPE), ('painel', 0)]
        out = self.both([*record, ('tecla', test_itens.ESCAPE)], rest, cena=cena)
        self.assertEqual([one for one in out if isinstance(one, list)], [['Fita parada.'], ['Fita tocando.'], ['Fita arquivada.']])
        self.assertEqual(out[-1], '')
        # Fita vazia não toca; longe, a tecla fica livre.
        self.assertEqual(self.play(self.TAPE, ('apertar', 'interact'), ('tecla', test_itens.TWO), ('quadros', 5), ('avisos', 0), cena=cena)[-1], [])
        self.assertEqual(self.play(test_itens.look([-3, .5, 1], (2, 1.45)), ('apertar', 'interact'), cena=cena), [''])

    def test_recorder_the_player_carries(self):
        rest = graph({'p': ('acao.pedida', {'acao': 'collect'}), 's': ('mira.superficie', {'alcance': 5}), 'a': ('aparelho.apoiar', {})},
                     'p.saida a.entrada', 's.ponto a.em')
        cena = indoors('gravador', rules={'A/regra/apoia': (rest, {})})
        use, floor = ('apertar', 'interact'), test_itens.look([-1.2, 0, -1])
        opened = [use, ('painel', 0), ('tecla', test_itens.ESCAPE)]
        self.assertEqual(self.play(floor, *opened[:2], cena=cena), ['', ''])
        held = [('dar', ['gravador', 'mao', 1]), ('quadros', 1), floor]
        self.assertEqual(self.play(*held, *opened, cena=cena)[-3:], ['regra', 'aparelho', True])
        # Apoiado, ele é um alvo da cena e deixa de contar na mão.
        out = self.both([*held, ('apertar', 'collect')], [*opened, ('itens', 0), test_itens.look([-3, 1, -2]), use], cena=cena)
        self.assertEqual((out[0], out[1], out[-1]), ('regra', 'aparelho', ''))
        self.assertNotIn('mao', out[3]['quantos'].get('gravador', {}))

    def test_television(self):
        cena = indoors('televisao')
        use = [self.TAPE, ('apertar', 'interact'), ('painel', 0), ('tecla', test_itens.ESCAPE)]
        self.assertEqual(self.both([*use, ('ligar', [BOX, True]), ('quadros', 2)], [*use, ('aparelho', BOX)], cena=cena),
                         ['regra', 'aparelho', True, dict(ligado=True, energia=True, nas_maos=False)])
        self.assertEqual(self.play(('energia', False), *use[:-1], ('avisos', 0), cena=cena), ['regra', '', ['A TV está sem energia.']])
        cena = indoors('televisao', values={'televisao': {'aviso': ''}})
        self.assertEqual(self.play(('energia', False), *use[:-1], cena=cena), ['regra', 'aparelho'])

    def test_amplifier(self):
        cena = indoors('amplificador', device='amplificador')
        switch, use = ('apertar', 'feedback'), ('apertar', 'interact')
        on, off = self.play(self.TAPE, switch, ('avisos', 0), switch, ('avisos', 0), cena=cena)[1::2]
        self.assertEqual((on, off), (['Caixa ligada.'], ['Caixa desligada.']))
        self.assertEqual(self.play(self.TAPE, ('energia', False), switch, ('avisos', 0), cena=cena)[-1], ['A caixa está sem energia.'])
        took = [self.TAPE, use, ('avisos', 0), ('aparelho', BOX)]
        out = self.play(*took, cena=cena)
        self.assertEqual((out[1], out[2]['nas_maos']), (['Caixa nas mãos. Mire onde apoiar e use a mesma tecla.'], True))
        _, refused, _, told, at, now = self.both(took, [test_itens.look([-2.5, 9, .5]), use, ('avisos', 0), test_itens.look([-1.2, 0, -1]), use, ('avisos', 0),
                                                       ('lugar', BOX), ('aparelho', BOX)], cena=cena)
        self.assertEqual((refused, told), (['Não há onde apoiar aqui. Mire no piso ou num móvel perto.'], ['Caixa apoiada.']))
        self.near(at, [-1.2, 0, -1], .02)
        self.assertFalse(now['nas_maos'])
        # Numa parede, ela desce até o piso em frente. A tecla do som diz por que não serve, e desligada a de uso não a levanta.
        wall, told, at = self.play(*took, AT_WALL, use, ('avisos', 0), ('lugar', BOX), cena=cena)[-3:]
        self.assertEqual((wall, told), ('regra', ['Caixa apoiada.']))
        self.near(at, [-.34, 0, -1], .03)
        told = {'aviso_apoie': 'Apoie antes.', 'aviso_perto': 'Longe.', 'angulo': 360}
        cena = indoors('amplificador', device='amplificador', values={'amplificador': told})
        behind = test_itens.look([-1, .5, -1])
        self.assertEqual(self.play(*took, ('avisos', 0), switch, ('avisos', 0), cena=cena)[-1], ['Apoie antes.'])
        self.assertEqual(self.play(behind, switch, ('avisos', 0), ('ir', [[4, 0, -1], [4.9, 1.6, -1]]), switch, ('avisos', 0), cena=cena)[1::2],
                         [['Caixa ligada.'], ['Longe.']])
        cena = indoors('amplificador', device='amplificador', values={'amplificador': {'tecla_levanta': False}})
        self.assertEqual(self.play(self.TAPE, use, ('aparelho', BOX), cena=cena)[-1]['nas_maos'], False)

    # Itens e aparelhos que escrevem no caderno.

    def notes(self, *steps, **options):
        """Tipo e texto do que está no caderno depois de `steps`."""
        return [(one['tipo'], one['texto']) for one in self.play(*steps, ('campo', 'registros'), **options)[-1] or []]

    def test_photo_goes_to_the_album(self):
        shoot = [('quadros', 2), ('apertar', 'photo'), ('apertar', 'fire'), ('quadros', 4), SHOWN, ('fotos', 0)]
        self.assertEqual(self.play(*shoot, cena=world('foto')), ['regra', 'painel', ['Foto tirada.'], 1])

    def test_a_photo_still_on_the_way_stays_out_of_the_loaded_match(self):
        load = graph({'t': ('foto.tirada', {}), 'g': ('caderno.foto', {}), 'c': ('partida.carregar', {})}, 't.saida g.entrada', 'g.saida c.entrada')
        shoot = [('apertar', 'photo'), ('apertar', 'fire')]
        cena = world('foto', rules={'carrega': load})
        self.assertEqual(self.play(('quadros', 2), ('salvar', str(self.file)), *shoot, ('quadros', 6), ('fotos', 0), cena=cena)[-1], 0)

    def test_the_key_that_opens_a_panel_closes_it_even_when_changed(self):
        cena = world('saude-do-jogador', 'inventario-e-deposito', 'camera-de-vigilancia', 'monitor', 'caderno',
                     properties={TABLE: {'deposito': 1}})
        opened = [('quadros', 2), ('ir', [[-1.4, 0, .3], [-.1, 1.4, .3]]), ('apertar', 'install'), ('apertar', 'install'), ('quadros', 5)]
        for action in ('clinic', 'inventory', 'monitor', 'notebook'):
            for changed in ({}, {action: dict(rotulo='Painel', tecla='U')}):
                cena['studio']['actions'] = changed
                shown, _, closed = self.play(*opened, ('apertar', action), ('painel', 0), ('apertar', action), ('painel', 0), cena=cena)[-3:]
                self.assertEqual((bool(shown), closed), (True, ''), action)

    def test_tips_follow_the_key_the_project_chose(self):
        cena = world('socorro', 'carregar-e-abrigar', 'movel-arrastavel', 'veiculo-abrigo', 'auto-resgate',
                     properties={PICTURE: {'arrastavel': 1}, BOX: {'veiculo': 1}, YARD: {'saida_do_veiculo': 1}})
        cena['studio']['actions'] = {'rescue': dict(rotulo='Socorrer', tecla='U'), 'carry': dict(rotulo='Carregar', tecla='P'),
                                     'settle': dict(rotulo='Acomodar', tecla='Y'), 'cab': dict(rotulo='Entrar', tecla='O')}
        tip = ('dica', 0)
        out = self.play(('mudar', [ANA, 'critica', 'queda']), ('soterrar', [ANA, True]), OVER_ANA, tip, ('soterrar', [ANA, False]), AT_BOX, OVER_ANA, tip,
                        ('mudar', [ANA, 'estavel', 'queda']), ('quadros', 3), tip, ('apertar', 'carry'), ('quadros', 2), tip, ('apertar', 'settle'),
                        AT_BOX, ('quadros', 3), tip, ('apertar', 'cab'), ('quadros', 3), tip, ('apertar', 'cab'), AT_PICTURE, ('quadros', 3), tip,
                        ('avisar', ['desabou', [-2, 0, -1.2]]), ('quadros', 3), tip, cena=cena)
        self.assertEqual([one for one in out if one not in ('regra', '')],
                         ['Segure [U] para tirar Ana dos escombros', 'Segure [U] para socorrer Ana', '[P] Carregar Ana', '[Y] Acomodar onde mira',
                          '[O] Entrar', '[O] Sair', '[G] Segure para arrastar', 'Soterrado! Segure [U] para se libertar: 30 s'])

    def test_vehicle_seats_the_player_and_leaves_by_the_nearest_exit(self):
        cena = world('veiculo-abrigo', properties={BOX: {'veiculo': 1}, RUG: {'saida_do_veiculo': 1}, PICTURE: {'saida_do_veiculo': 1}})
        enter, tip, player = ('apertar', 'cab'), ('dica', 0), ('jogador', 0)
        first, came, second, inside = self.play(AT_BOX, ('quadros', 2), tip, enter, ('quadros', 30), tip, player, cena=cena)
        self.assertEqual((first, came, second, inside['sentado']), ('[E] Entrar', 'regra', '[E] Sair', True))
        self.near(inside['olho'], [-3, 1.48, 1])
        left, out = self.both([AT_BOX, enter, ('quadros', 2)], [enter, ('quadros', 2), player], cena=cena)
        self.assertEqual((left, out['sentado']), ('regra', False))
        self.near(out['pes'], [-2, 0, -2.5])
        # O canto antigo contém um sólido. A recusa mantém o jogador onde estava.
        before, refused, after = self.play(player, ('mover', ['jogador', [4.6, 0, 2.6]]), player, cena=cena)
        self.assertIn('não há espaço', refused)
        self.assertEqual(before, after)
        # Longe do assento E de ambas as saídas: a regra permite entrar por qualquer uma delas.
        moved, far, _, still = self.play(('mover', ['jogador', [4, 0, 1]]), player, enter, player, cena=cena)
        self.assertEqual(moved, '')
        self.near(far['pes'], [4, 0, 1])
        self.near(still['pes'], far['pes'])
        self.assertFalse(still['sentado'])

    def test_devices_note_who_they_register_during_the_chosen_hours(self):
        wall = ('ir', [[-1.4, 0, .3], [-.1, 1.4, .3]])
        gone = ('mover', [RUI, [4, 0, 2]])
        # A partida da sala começa à meia-noite.
        for name, item, seen in (('camera-de-vigilancia', 'camera', 'Câmera: Ana no quadro.'),
                                 ('sensor-de-movimento', 'sensor', 'Sensor: Ana se moveu.')):
            for hours, noted in ({}, True), ({'anotar_de': 6 * HOUR}, False):
                with self.subTest(name, **hours):
                    cena = world(name, values={name: {'grupo': 'npc', **hours}})
                    fix = [gone, ('quadros', 2), wall, ('apertar', 'install'), ('apertar', 'install'), ('mover', [ANA, [-2, 0, 1.8]]), ('quadros', 30),
                           ('andar', [ANA, [-2, 0, .9], 1]), ('quadros', 150)]
                    self.assertIn(seen, self.play(*fix, SHOWN, cena=cena)[-1])
                    self.assertEqual(self.notes(*fix, cena=cena), [('nota', seen)] if noted else [])

    def test_monitor_shows_the_camera_beside_the_other_panels(self):
        cena = world('camera-de-vigilancia', 'monitor', 'caderno')
        out = self.play(('quadros', 2), ('ir', [[-1.4, 0, .3], [-.1, 1.4, .3]]), ('apertar', 'install'), ('apertar', 'install'), ('quadros', 5),
                        ('apertar', 'monitor'), ('painel', 0), ('apertar', 'notebook'), ('painel', 0), ('tecla', 41), ('painel', 0), ('apertar', 'notebook'),
                        ('painel', 0), cena=cena)
        self.assertEqual(out[2:], ['regra', 'monitor', 'painel', 'monitor', True, '', 'regra', 'caderno'])

    def test_samples_with_the_same_name_are_two_records(self):
        cena = world('amostra', properties={BOX: {'amostra': 1}, PICTURE: {'amostra': 1}}, rules={'ouve': heard('registrado')})
        for piece in (BOX, PICTURE):
            cena['entities'][piece]['name'] = 'pote'
        out = self.play(('empunhar', 'kit_amostras'), AT_BOX, ('apertar', 'collect'), AT_PICTURE, ('apertar', 'collect'), ('quadros', 3), SHOWN, cena=cena)
        self.assertEqual(sorted(out[-1]), ['Amostra guardada: pote.'] * 2 + ['registrado pote'] * 2)
        self.assertEqual(self.notes(('empunhar', 'kit_amostras'), AT_BOX, ('apertar', 'collect'), AT_PICTURE, ('apertar', 'collect'), cena=cena),
                         [('amostra', 'pote')] * 2)

    def test_ultraviolet_marks_are_proof_once_and_end_the_match(self):
        cena = world('luz-ultravioleta', 'desfecho-por-vestigios', properties={PICTURE: {'marca_uv': 1}, BOX: {'marca_uv': 1}})
        lit = [('quadros', 2), ('empunhar', 'uv'), AT_PICTURE, ('quadros', 40)]
        marks, _, none, result = self.both(lit, [('destaques', 0), AT_BOX, ('quadros', 40), ('empunhar', ''), ('quadros', 15), ('destaques', 0),
                                         ('campo', 'resultado')], cena=cena)
        self.assertEqual((marks, none, result), ([PICTURE], [], dict(tipo='sucesso', motivo='As provas bastam.')))
        self.assertEqual(self.notes(*lit, ('quadros', 40), cena=cena), [('prova', 'quadro')])
        self.assertEqual(self.notes(('quadros', 2), AT_PICTURE, ('quadros', 40), cena=cena), [])

    def test_clues_by_property_register_one_at_a_time_and_the_second_ends_the_match(self):
        cena = world('vestigios-do-lugar', 'desfecho-por-vestigios', properties={BOX: {'vestigio': 1}, PICTURE: {'vestigio': 1}})
        collect = ('apertar', 'collect')
        out = self.play(AT_BOX, collect, ('campo', 'registros'), collect, ('campo', 'registros'), ('campo', 'resultado'), AT_PICTURE, collect,
                        ('campo', 'resultado'), cena=cena)
        self.assertEqual([len(out[1]), len(out[3]), out[4], out[6]], [1, 1, {}, dict(tipo='sucesso', motivo='As provas bastam.')])

    def test_flashlight(self):
        cena = world('lanterna')
        self.assertEqual(self.both([('apertar', 'flashlight')], [('lanterna', 0), ('apertar', 'flashlight'), ('lanterna', 0), ('sons', 0)],
                                   cena=cena), [True, 'regra', False, ['field_switch']])
        self.assertEqual(self.play(('apertar', 'flashlight'), ('lanterna', 0), ('avisos', 0), cena=cena, leva=[]),
                         ['regra', False, ['Você não leva lanterna.']])

    # Aparelhos e foto, com o que cada um mostra e guarda.

    def placed(self, name, item, *setup):
        """Empunha, recusa longe de tudo e fixa na parede de onde se vê Ana."""
        cena = indoors(name, values={name: {'grupo': 'npc'}})
        stand = ('mover', [ANA, [-2.5, 0, 1.8]])
        far = test_itens.look([-4.9, 1.6, 2], (-1, 0))
        wall = test_itens.look([-.1, 1.4, .3], (-1.4, .3))
        press = ('apertar', 'install')
        out = self.play(('quadros', 2), far, press, ('avisos', 0), press, ('avisos', 0), wall, press, ('avisos', 0), ('itens', 0), cena=cena)
        self.assertEqual((out[0], out[2], out[4]), ('regra', 'regra', 'regra'))
        self.assertEqual(out[3], ['Mire numa parede ou móvel mais perto.'])
        self.assertEqual((list(out[-1]['colocados']), out[-1]['quantos'][item]), (['colocado/1'], {'mao': 1}))
        return cena, [stand, ('quadros', 2), press, wall, press, ('avisos', 0)], out[1] + out[5], ('olhar', out[-1]['colocados']['colocado/1']['lugar'])

    def test_camera(self):
        cena, fix, told, at = self.placed('camera-de-vigilancia', 'camera')
        self.assertEqual(told, ['Câmera na mão. Mire numa superfície e use a mesma tecla.', 'Câmera fixada.'])
        see, _, left, hand = self.both(fix, [('quadros', 150), ('avisos', 0), at, ('apertar', 'install'), ('avisos', 0), ('itens', 0)], cena=cena)
        self.assertEqual(set(see), {'Câmera: Ana no quadro.'})
        self.assertEqual((left, hand['quantos']['camera'], hand['colocados']), (['Câmera recolhida.'], {'mao': 2}, {}))
        self.assertEqual(self.play(*fix, ('mover', [ANA, [2, 0, 0]]), ('quadros', 150), ('avisos', 0), cena=cena)[-1], [])

    def test_monitor(self):
        _, fix, _, _ = self.placed('camera-de-vigilancia', 'camera')
        watch = indoors('camera-de-vigilancia', 'monitor')
        shown = [('apertar', 'monitor'), ('painel', 0), ('apertar', 'monitor'), ('painel', 0)]
        before = [*fix, ('quadros', 5)]
        self.assertEqual(self.both(before, shown, cena=watch), ['regra', 'monitor', 'painel', ''])
        # O quadro gravado, com quem aparece nele, volta com a partida.
        filmed = self.play(*before, ('partida', 0), cena=watch)[-1]['mundo']['itens']['cameras']
        self.assertEqual([one['nome'] for one in filmed['cameras'][0]['quadros']], ['Ana'])
        self.assertEqual(self.play(('carregar', str(self.file)), ('partida', 0), cena=watch)[-1]['mundo']['itens']['cameras'], filmed)

    def test_motion_sensor(self):
        cena, fix, told, at = self.placed('sensor-de-movimento', 'sensor')
        self.assertEqual(told, ['Sensor na mão. Mire numa superfície e use a mesma tecla.', 'Sensor fixado.'])
        still, moved, _, left = self.both(fix, [('quadros', 90), ('avisos', 0), ('andar', [ANA, [-1.5, 0, 1.4], 1]), ('avisos', 0),
                                               at, ('apertar', 'install'), ('avisos', 0)], cena=cena)
        self.assertEqual((still, moved, left), ([], ['Sensor: Ana se moveu.'], ['Sensor recolhido.']))

    def test_photo_mode(self):
        shoot = [('apertar', 'photo'), ('painel', 0), ('apertar', 'fire'), ('quadros', 3), ('avisos', 0), ('foto', 0), ('apertar', 'photo'),
                 ('painel', 0), ('apertar', 'fire'), ('avisos', 0)]
        self.assertEqual(self.both([('quadros', 2)], shoot, cena=indoors('foto')),
                         ['regra', 'visor', 'painel', ['Foto tirada.'], [1024, 576, 1024 * 576 * 4], 'painel', '', '', []])

    def test_sample(self):
        cena = indoors('amostra', properties={BOX: {'amostra': 1}, PICTURE: {'amostra': 1}}, items={'amostra': dict(nome='Amostra', maximo=1)})
        collect, kit = ('apertar', 'collect'), ('empunhar', 'kit_amostras')
        self.assertEqual(self.play(AT_BOX, collect, ('avisos', 0), cena=cena)[-1], ['Empunhe o kit de amostras para recolher isto.'])
        got = [kit, AT_BOX, collect]
        self.assertEqual(self.play(*got, ('avisos', 0), ('sons', 0), cena=cena)[-2:], [['Amostra guardada: caixote.'], ['field_sample']])
        aim, now, _, told, there = self.both(got, [('mira', 0), ('itens', 0), test_itens.look([-2, 1.6, -2.5]), collect, ('avisos', 0), ('mira', 0)],
                                             cena=cena)
        self.assertNotEqual(aim['alvo'], BOX)
        self.assertEqual((now['quantos']['amostra'], told, there['alvo']), ({'mao': 1}, ['Suas mãos estão cheias.'], PICTURE))

    def test_ultraviolet(self):
        cena = indoors('luz-ultravioleta', properties={PICTURE: {'marca_uv': 1}, BOX: {'marca_uv': 1}})
        lit = [('quadros', 2), ('empunhar', 'uv'), test_itens.look([-2, 1.6, -2.5]), ('quadros', 15)]
        marks = ('destaques', 0)
        found, _, none = self.both(lit, [('quadros', 15), marks, ('empunhar', ''), ('quadros', 15), marks], cena=cena)
        self.assertEqual((found, none), ([PICTURE], []))
        self.assertEqual(self.play(*lit, test_itens.look([-2, 1.6, 9]), ('quadros', 15), marks, cena=cena)[-1], [])

    def test_weapons_tell_the_scene_what_they_hit(self):
        def told(name):
            return graph({'e': ('evento.recebido', {'nome': name}), 'n': ('alvo.nome', {}),
                          't': ('valor.texto', {'modelo': name + ' {a} {n}'}), 'v': ('tela.avisar', {'segundos': 1})},
                         'e.saida v.entrada', 'e.alvo n.alvo', 'n.nome t.a', 'e.valor t.n', 't.texto v.texto')
        # As duas armas ouvem o mesmo golpe, e só a empunhada o anuncia.
        cena = indoors('arma-de-fogo', 'ferramenta-de-golpe', rules={f'A/regra/{one}': (told(one), {})
                                                                  for one in ('golpe_na_pessoa', 'golpe_na_estrutura')})
        person, wall = test_itens.look([-1.5, 1.2, 2.3], (-1.5, .6)), test_itens.look([-.1, 1.4, 0], (-1.4, 0))
        for draw, many in (('shotgun', 9), ('hammer', 0)):
            with self.subTest(draw):
                out = self.play(('quadros', 2), ('apertar', draw), person, ('apertar', 'fire'), ('quadros', 2), ('avisos', 0),
                                wall, ('apertar', 'fire'), ('quadros', 2), ('avisos', 0), cena=cena)
                self.assertEqual((out[2], out[4]), ([f'golpe_na_pessoa Ana {many}'], [f'golpe_na_estrutura ponto {many or 1}']))

    # Armas, golpes e ferimentos.

    GUN = {'arma-de-fogo': {'capacidade': 6, 'municao_inicial': 8}}
    DRAW = [('quadros', 2), ('apertar', 'shotgun')]
    FIRE, RELOAD = ('apertar', 'fire'), ('apertar', 'reload')

    def test_gun_spends_and_reloads(self):
        options = dict(cena=world('arma-de-fogo', values=self.GUN, rules={'ouve': test_itens.told_hits()}))
        aim, count = ('ir', [[-1.5, 0, .6], [-1.5, 1.2, 2.3]]), ('itens', 0)
        *_, told, clips, now = self.play(*self.DRAW, aim, self.FIRE, SHOWN, ('sons', 0), count, **options)
        self.assertEqual((told, clips), (['Ana com 9', 'Tronco'], ['tiro']))
        self.assertEqual((now['empunhado'], now['quantos']['municao']), ('espingarda', {'mao': 8, 'arma': 5}))
        empty = [*self.DRAW, aim, *[self.FIRE] * 6]
        self.assertEqual(self.play(*empty, SHOWN, ('sons', 0), self.FIRE, SHOWN, ('sons', 0), **options)[-2:],
                         [['A arma está vazia. Recarregue.'], ['trigger_click']])
        # No meio da recarga ela não atira; no fim dela, a munição passou.
        _, early, told, now = self.both([*empty, self.RELOAD, ('quadros', 40)], [self.FIRE, count, ('quadros', 100), SHOWN, count], **options)
        self.assertEqual((early['quantos']['municao'], told, now['quantos']['municao']), ({'mao': 8}, ['Aguarde o fim da recarga.', 'Na arma: 6.'], {'mao': 2, 'arma': 6}))

    def test_a_tired_player_misses_more(self):
        # Sem abertura, os nove projéteis vão juntos: o que muda é a mira.
        def miss(*before):
            out = []
            for wait in range(0, 60, 7):
                cena = world('arma-de-fogo', values={'arma-de-fogo': {'projeteis': 1, 'abertura': 0, 'tremor': 5}}, rules={'ouve': ACROSS})
                shown = self.play(*before, *self.DRAW, ('ir', [[-4.4, 0, -1], [0, 1.6, -1]]), ('quadros', wait), self.FIRE, SHOWN, cena=cena)[-1]
                out += [abs(float(one.replace(',', '.')) - 4.3) for one in shown if one[0].isdigit()]
            return max(out)
        self.assertGreater(miss(('cansar', 0)), miss() + .02)

    def test_gun_refusals_and_steady_aim(self):
        options = dict(cena=world('arma-de-fogo', values=self.GUN))
        self.assertEqual(self.play(*self.DRAW, self.RELOAD, SHOWN, **options)[-1], ['A arma já está cheia.'])
        dry = world('arma-de-fogo', values={'arma-de-fogo': dict(municao_na_arma=0, municao_inicial=0, guardar_ao_repetir=False, aviso_na_mao='Na mão.')})
        self.assertEqual(self.play(*self.DRAW, self.RELOAD, SHOWN, cena=dry)[-1], ['Na mão.', 'Não há munição para recarregar.'])
        *_, told, now = self.play(*self.DRAW, ('avisos', 0), self.DRAW[-1], SHOWN, ('itens', 0), cena=dry)
        self.assertEqual((told, now['empunhado']), (['Na mão.'], 'espingarda'))
        self.assertEqual(self.play(('quadros', 2), self.FIRE, **options), [''])  # Sem ela na mão, a tecla fica livre.
        self.assertEqual(self.play(*self.DRAW, SHOWN, cena=world('arma-de-fogo', values={'arma-de-fogo': {'comeca_com': 0}}))[-1], ['Você não tem uma arma.'])
        # A mira é mantida; só a respiração presa se esgota. Outra pressão baixa a arma.
        *_, aiming, held, spent, steady, _, lowered = self.play(
            *self.DRAW, ('apertar', 'brace'), ('firme', 0), ('quadros', 480), ('respirar', 1),
            ('respirar', 479), ('firme', 0), ('apertar', 'brace'), ('firme', 0), **options)
        self.assertEqual((aiming, held, spent, steady, lowered), (True, True, False, True, False))

    def test_the_wound_tells_a_shot_from_a_blow(self):
        cena = world('arma-de-fogo', 'ferramenta-de-golpe', 'ferimento-de-pessoa', 'luto-e-desconfianca')
        aim = ('ir', [[-1.5, 0, 1], [-1.5, 1.2, 2.3]])
        for draw, cause, suspicion in (('shotgun', 'tiro', 1), ('hammer', 'golpe', 0)):
            with self.subTest(draw):
                hits = [step for _ in range(3) for step in (aim, self.FIRE, ('quadros', 90))]
                out = self.play(('mudar', [ANA, 'saudavel', '']), ('mover', [RUI, [-3.2, 0, 1.6]]), ('quadros', 2), ('apertar', draw), aim, self.FIRE,
                                ('quadros', 5), ('pessoa', ANA), ('mudar', [ANA, 'critica', cause]), ('ir', [[-1.5, 0, 1], [-1.5, .15, 2.3]]), self.FIRE,
                                ('quadros', 30), ('pessoa', ANA), ('propriedade', [RUI, 'desconfianca']), cena=cena)
                first, second = [one for one in out if isinstance(one, dict)]
                self.assertEqual((first['estado'], first['causa']), ('ferida', cause))
                self.assertEqual((second['estado'], second['causa'], out[-1]), ('morta', cause, suspicion))

    def test_blow_opens_the_wall_and_the_rubble_leaves_by_hand(self):
        cena = world('ferramenta-de-golpe', 'estrutura-danificada', 'retirar-escombro', rules={'evento': test_casa.event('casa.golpeada', 'quem', 'abriu')})
        hit = [('quadros', 2), ('apertar', 'hammer'), AT_WALL, self.FIRE, ('quadros', 3)]
        *_, before = self.play(AT_WALL, ('casa', WALL), cena=cena)
        *_, struck, fallen, texts = self.play(*hit, ('casa', WALL), ('quadros', 300), ('casa', WALL), SHOWN, cena=cena)
        self.assertEqual((before['parede'], before['pedras'], struck['parede']), (False, 0, True))
        self.assertGreater(struck['pedras'], 0)
        self.assertEqual(fallen['paradas'], fallen['pedras'])
        self.assertEqual(sorted(texts), ['O golpe abriu a estrutura da casa.', 'bane'])
        stone = fallen['primeira']
        *_, asked, left, again = self.play(*hit, ('quadros', 300), ('olho', [stone[0], stone[1] + 1, stone[2]]), ('olhar', stone), ('apertar', 'clear-rubble'),
                                           ('casa', WALL), ('olhar', [stone[0], 9, stone[2]]), ('apertar', 'clear-rubble'), cena=cena)
        self.assertEqual((asked, left['pedras']), ('regra', fallen['pedras'] - 1))
        self.assertNotEqual(again, 'regra')

    def test_breach_and_rubble_come_back_from_the_file(self):
        cena = world('ferramenta-de-golpe', 'estrutura-danificada')
        hit = [('quadros', 2), ('apertar', 'hammer'), AT_WALL, self.FIRE]
        for wait in (20, 300):  # Com as pedras no ar e paradas.
            with self.subTest(wait):
                house = self.kept([*hit, ('quadros', wait)], ('casa', WALL), cena)
                self.assertGreater(house['pedras'], 0)
        # O golpe seguinte continua do que o arquivo trouxe, e a parede inteira volta com uma partida sem golpes.
        more = self.play(('carregar', str(self.file)), ('olhar', [0, 1.4, -2.4]), self.FIRE, ('quadros', 3), ('casa', WALL), cena=cena)
        self.assertGreater(more[-1]['pedras'], house['pedras'])
        whole = self.file.with_name('inteira.json')
        *_, answer, back = self.play(('quadros', 1), ('salvar', str(whole)), *hit, ('quadros', 9), ('carregar', str(whole)), ('casa', WALL), cena=cena)
        self.assertEqual((answer, back['pedras'], back['parede']), ('', 0, False))

    def test_support_gives_way_after_the_warning(self):
        support = 'A/switch/parede'
        cena = world('ferramenta-de-golpe', 'estrutura-danificada', 'apoio-que-cede', properties={support: {'apoio': 1}},
                     values={'estrutura-danificada': {'raio': .2}, 'apoio-que-cede': {'espera': 1}}, layout={support: [-.11, 1.4, -.6]},
                     rules={'queda': heard('desabou')})
        hit = [('quadros', 2), ('apertar', 'hammer'), AT_WALL, self.FIRE]
        warned, small, early, large, texts = self.play(*hit, ('quadros', 30), SHOWN, ('casa', WALL), ('quadros', 24), ('casa', WALL), ('quadros', 18),
                                                       ('casa', WALL), SHOWN, cena=cena)[2:]
        self.assertEqual(warned, ['O golpe abriu a estrutura da casa.', 'O apoio estalou! Afaste-se.'])
        self.assertEqual(early['pedras'], small['pedras'])
        self.assertGreater(large['pedras'], small['pedras'])
        self.assertIn('desabou interruptor', texts)
        # A espera e o golpe já dado voltam do arquivo, e o apoio cai no mesmo ponto.
        self.kept([*hit, ('quadros', 33)], ('casa', WALL), cena)
        self.assertGreater(self.play(('carregar', str(self.file)), ('quadros', 60), ('casa', WALL), cena=cena)[-1]['pedras'], small['pedras'])

    def test_who_hears_the_blow_turns_to_it(self):
        cena = world('ferramenta-de-golpe', 'estrutura-danificada', 'reacao-a-ameaca')
        *_, before, _, after = self.play(('quadros', 2), ('apertar', 'hammer'), AT_WALL, ('pessoa', RUI), self.FIRE, ('quadros', 120), ('pessoa', RUI), cena=cena)
        self.assertGreater(abs(before['giro'] - after['giro']), .1)

    def test_only_a_breach_near_something_essential_costs_the_house(self):
        cena = world('ferramenta-de-golpe', 'estrutura-danificada', 'casa-habitavel', properties={PICTURE: {'essencial': 1}},
                     values={'casa-habitavel': {'tempo_limpeza': 600}}, layout={PICTURE: [.4, 1.2, -1.2]})
        hit = [('quadros', 2), ('apertar', 'hammer'), AT_WALL, self.FIRE, ('quadros', 5)]
        lost = 'A casa não está mais habitável: quadro se perdeu.'
        *_, told, _, again = self.play(*hit, SHOWN, ('olhar', [0, 1.1, -1.2]), self.FIRE, ('quadros', 5), SHOWN, cena=cena)
        self.assertEqual((told.count(lost), again.count(lost)), (1, 0))
        cena = world('casa-habitavel', values={'casa-habitavel': {'tempo_limpeza': 600}})
        dusty, clean = self.play(('soterrar', [ANA, True]), ('soterrar', [ANA, False]), ('avisar', ['desabou', ANA]), ('partida', 0), ('relogio', 700),
                                 ('partida', 0), cena=cena)
        self.assertTrue(dusty['mundo']['pessoas']['gente'][ANA]['po'])
        self.assertNotIn(ANA, clean['mundo'].get('pessoas', {}).get('gente', {}))

    # Socorro e saúde.

    HURT = [('mudar', [ANA, 'critica', 'queda']), OVER_ANA]

    def rescued(self, frames, **changes):
        cena = world('socorro', values={'socorro': changes})
        return self.play(('soterrar', [ANA, True]), OVER_ANA, ('dica', 0), ('segurar', 'rescue'), ('quadros', frames), ('pessoa', ANA), SHOWN, cena=cena)

    def test_digging_takes_the_time_the_author_chose(self):
        tip, pressed, person, _ = self.rescued(29 * 60)
        self.assertEqual((tip, pressed, person['soterrada']), ('Segure [E] para tirar Ana dos escombros', 'regra', True))
        *_, person, warned = self.rescued(31 * 60)
        self.assertEqual((person['soterrada'], warned), (False, ['Ana saiu dos escombros.']))
        self.assertFalse(self.rescued(6 * 60, tempo_escombros=5)[2]['soterrada'])

    def test_two_stages_stabilize_and_spend_the_material(self):
        cena = world('ferimento-de-pessoa', 'socorro', values={'socorro': {'bandagens': 2, 'antissepticos': 1}})
        rescue = ('segurar', 'rescue')
        out = self.play(('quadros', 2), *self.HURT, rescue, ('quadros', 150), ('soltar', 0), rescue, ('quadros', 190), ('pessoa', ANA), ('quadros', 190),
                        ('pessoa', ANA), ('dica', 0), SHOWN, ('itens', 0), ('soltar', 0), ('mudar', [ANA, 'critica', 'queda']), rescue, ('quadros', 400), SHOWN,
                        cena=cena)
        self.assertEqual([one['estado'] for one in (out[2], out[3])], ['critica', 'estavel'])
        self.assertEqual(out[4:6], ['', ['Ana está em estado crítico.', 'Socorro interrompido. Segure a ação até o fim.',
                                         'Sangramento contido. Continue segurando para fazer o curativo.', 'Ana está estável.']])
        self.assertEqual(out[6]['quantos'].get('bandagem'), {'mao': 1})
        self.assertNotIn('antisseptico', out[6]['quantos'])
        self.assertIn('Falta um antisséptico.', out[-1])

    def test_rescue_goes_on_after_loading(self):
        cena = world('socorro', values={'socorro': {'tempo_escombros': 4}})
        # A tecla volta a ser segurada depois de carregar: o que já cavou fica no arquivo com o fio.
        now, _, later = self.both([('soterrar', [ANA, True]), OVER_ANA, ('segurar', 'rescue'), ('quadros', 120), ('soltar', 0)],
                                  [('pessoa', ANA), ('segurar', 'rescue'), ('quadros', 250), ('pessoa', ANA)], cena=cena)
        self.assertEqual((now['soterrada'], later['soterrada']), (True, False))

    def test_the_tip_follows_what_is_left_to_do(self):
        cena = world('socorro', 'carregar-e-abrigar', values={'socorro': {'tempo_escombros': 1}})
        tip = ('dica', 0)
        out = self.play(('mudar', [ANA, 'critica', 'queda']), ('soterrar', [ANA, True]), OVER_ANA, tip, ('segurar', 'rescue'), ('quadros', 80), tip, ('soltar', 0),
                        ('quadros', 2), ('mudar', [ANA, 'estavel', 'queda']), ('quadros', 2), tip, ('apertar', 'carry'), ('quadros', 2), tip, cena=cena)
        self.assertEqual([one for one in out if one != 'regra'],
                         ['Segure [E] para tirar Ana dos escombros', 'Segure [E] para socorrer Ana', '[Shift+E] Carregar Ana', '[G] Acomodar onde mira'])

    def test_difficulty_weighs_the_blow_and_the_key_opens_the_treatment(self):
        blow = ('avisar', ['golpe_no_jogador', RUI, 1])
        lives = [self.play(('quadros', 2), blow, ('saude', 0), cena=world('saude-do-jogador', 'guia-e-dificuldade', values={
            'guia-e-dificuldade': {'perguntar': False, 'nivel': level}}))[-1]['vida'] for level in (0, 1, 2)]
        for got, want in zip(lives, (79.75, 73, 66.25)):
            self.assertAlmostEqual(got, want, delta=.5)
        cena = world('saude-do-jogador')
        out = self.play(blow, ('apertar', 'clinic'), ('painel', 0), ('tecla', 8), ('quadros', 240), ('tecla', 31), ('quadros', 600), ('saude', 0),
                        ('apertar', 'clinic'), ('painel', 0), SHOWN, cena=cena)
        self.assertEqual((out[0], out[1], out[-3], out[-2]), ('regra', 'saude', 'painel', ''))
        self.assertIn('Você está ferido. O sangue e a dor pioram sem cuidado.', out[-1])

    def test_a_wound_bleeds_until_it_is_bandaged_and_comes_back_from_the_file(self):
        blow = ('avisar', ['golpe_no_jogador', RUI, 1])
        now, later = self.both([blow], [('saude', 0), ('relogio', 120), ('saude', 0)], cena=world('saude-do-jogador'))
        self.assertEqual((now['sangramento'], now['feridas']), (1, 1))
        self.assertLess(later['vida'], now['vida'] - 1)
        treat = [blow, ('apertar', 'clinic'), ('tecla', 8), ('quadros', 240), ('tecla', 31), ('quadros', 90), ('saude', 0)]
        quick = world('saude-do-jogador')
        quick['studio']['treatments'] = dict(bandagem=dict(segundos=[.5, .5]))
        self.assertEqual([self.play(*treat, cena=cena)[-1]['sangramento'] for cena in (world('saude-do-jogador'), quick)], [1, 0])

    def test_defeat_passes_the_hours_and_wakes_up_elsewhere(self):
        cena = world('carregar-e-abrigar', 'derrota-e-recuperacao', 'auto-resgate', properties={YARD: {'recuperacao': 1}},
                     values={'derrota-e-recuperacao': {'horas_desacordado': 5}})
        fall = [('ir', [[-3, 0, 0], [0, 1.6, 0]]), ('ferir', [80, 0, 0]), ('avisar', ['desabou', [-3, 0, .8]]), ('quadros', 60)]
        before = [('hora', 0), ('dica', 0), ('saude', 0)]
        slept, tip, down, woke, clear, up, at, told = self.both(fall, [*before, ('quadros', 360), *before, ('lugar', 'jogador'), SHOWN], cena=cena)
        self.assertAlmostEqual(woke - slept, 5, delta=.1)
        self.assertEqual((tip, down['preso'], clear, up['preso'], up['feridas']), ('', True, '', False, 0))
        self.near([at[0], at[2]], [-4.4, 0], .05)
        self.assertEqual(told, ['Você acordou. As feridas foram tratadas.'])

    def test_buried_person_is_not_carried(self):
        person, told = self.play(('quadros', 2), ('soterrar', [ANA, True]), OVER_ANA, ('apertar', 'carry'), ('quadros', 2), ('lugar', ANA), SHOWN,
                                 cena=world('carregar-e-abrigar'))[-2:]
        self.near(person, [-1.5, 0, 2.3], .05)
        self.assertEqual(told, ['Não dá para carregar agora. Tire a pessoa dos escombros ou acomode quem já está no ombro.'])

    def test_leaving_and_coming_back(self):
        cena = world('sair-e-voltar', 'derrota-e-recuperacao', properties={REFUGE: {'casa_do_jogador': 1}, YARD: {'volta_ao_lugar': 1}},
                     values={'derrota-e-recuperacao': {'acorda_em_casa': True, 'espera': 0}})
        leave = [('apertar', 'leave'), ('quadros', 2)]
        now, later = self.both(leave, [('lugar', 'jogador'), *leave, ('lugar', 'jogador')], cena=cena)[::2]
        self.near([now[0], now[2]], [-.8, -2.4], .05)
        self.near([later[0], later[2]], [-4.4, 0], .05)
        self.assertEqual(self.play(*leave, ('dica', 0), *leave, ('dica', 0), cena=cena)[1::2], ['[F7] Voltar', ''])
        # Quem acorda em casa também volta pela mesma tecla.
        out = self.play(('ferir', [100, 0, 0]), ('quadros', 5), ('dica', 0), *leave, ('lugar', 'jogador'), cena=cena)
        self.assertEqual(out[0], '[F7] Voltar')
        self.near([out[-1][0], out[-1][2]], [-4.4, 0], .05)

    def test_evacuation_unlocks_and_opens_the_way_out(self):
        cena = world('evacuacao', 'porta-tranca', properties={DOOR: {'saida': 1}, YARD: {'reuniao': 1}}, layout={YARD: [3, 0, 0]})
        out = self.play(('ir', [[-1.2, 0, 1.45], [0, 1.2, 1.45]]), ('apertar', 'lock'), ('porta', DOOR), AT_ANA, ('apertar', 'evacuate'), ('quadros', 700),
                        ('porta', DOOR), ('pessoa', ANA), ('pessoa', RUI), cena=cena)
        self.assertEqual((out[1]['trancada'], out[3]['trancada'], out[3]['aberta']), (True, False, True))
        self.assertTrue(any(one['lugar'][0] > 2 for one in out[4:6]), out[4:6])

    # Conversa e desfecho.

    TOPIC = [('tecla', 30), ('quadros', 600)]
    TALK = ('apertar', 'talk')

    def test_any_npc_talks_by_topics_and_the_account_is_kept(self):
        cena = world('conversa-por-assuntos')
        out = self.play(AT_ANA, ('dica', 0), self.TALK, ('painel', 0), *self.TOPIC, ('campo', 'registros'), ('campo', 'ouvidos'), *self.TOPIC,
                        ('tecla', 41), ('painel', 0), ('campo', 'registros'), cena=cena)
        self.assertEqual(out[:4], ['[E] Conversar', 'regra', 'conversa', True])
        self.assertEqual([(one['tipo'], one['texto']) for one in out[4]], [('relato', 'Ana: Ouvi passos no forro.')])
        self.assertEqual((out[5], out[8], len(out[9])), ({ANA: ['noite']}, '', 1))
        # Quem não anda não conversa: a tecla fica livre para o socorro.
        self.assertEqual(self.play(*self.HURT, self.TALK, ('painel', 0), cena=cena), ['', ''])

    def test_cognitive_interviews_finish_before_recording_and_survive_reload(self):
        direct, reported = 'Vi a luz apagar.', 'Disseram que a luz ficou acesa.'
        unknown, fallback = 'Ainda não ouvi falar disso.', 'Não posso afirmar.'
        title = 'A luz do corredor'
        help_call = graph({'called': ('evento.recebido', {'nome': 'pedido'}),
                           'caller': ('jogador.quem', {}), 'help': ('som.pedir_ajuda', {'intensidade': .9})},
                          'called.saida help.entrada', 'caller.jogador help.de')
        relay, refs = memory.mutation('repassar', 'ia.informar', {'emissor': ANA, 'destinatario': RUI}, alcance=4)
        next(node for node in relay['nodes'] if node['id'] == 'pressed').update(
            type='evento.recebido', values={'nome': 'repassar'})
        cena = world('conversa-por-assuntos', 'caderno',
                     rules={'pedido': help_call, 'relatar': (relay, refs), 'efeito': heard('relatado')})
        for npc, responses in (
            (ANA, [(dict(fala='resposta-ana', modo='direta', perfil='morador', procedencia='Eu estava no corredor'), direct)]),
            (RUI, [(dict(fala='resposta-rui', modo='relato', fonte=ANA, procedencia='Ouvi da Ana'), reported),
                   (dict(fala='resposta-rui-sem-relato', modo='desconhece', procedencia='Não ouvi ninguém'), unknown)]),
        ):
            question = dict(id='noite', title=title, text=fallback,
                            when={'entrevista': dict(fato=memory.FACT, variantes=[rule for rule, _ in responses])})
            cena['studio']['npcs'][npc].update(
                categories=[dict(name='Depoimento', lines=[question])],
                uncategorized=[dict(id=rule['fala'], text=text) for rule, text in responses])

        at_rui = ('ir', [[-3.5, 0, -1], [-3.5, 1.1, .2]])
        choose, finish = self.TOPIC
        close, panel = ('tecla', 41), ('painel', 0)
        records, heard_topics, flags = (('campo', field) for field in ('registros', 'ouvidos', 'depoimentos_confirmados'))
        notebook = ('campo', 'caderno')
        history = (records, heard_topics, flags, notebook, SHOWN)
        empty = ({}, {}, {}, [], [])

        def ask(npc):
            return (AT_ANA if npc == ANA else at_rui), ('mira', 0), self.TALK, panel, choose, ('pessoa', npc)

        def complete(npc):
            return *ask(npc), finish, ('pessoa', npc), close

        def check_answer(out, npc, text, stage):
            aim, opened, page, chosen, person, *rest = out
            self.assertEqual((aim['alvo'], opened, page, chosen, person['fala']),
                             (npc, 'regra', 'conversa', True, text), stage)
            return rest

        def check_completed(out, npc, text, stage):
            silent, closed, *rest = check_answer(out, npc, text, stage)
            self.assertEqual((silent['fala'], closed), ('', True), stage)
            return rest

        def take_history(out):
            entries, topics, confirmed, book, notices, *rest = out
            return (entries, topics, confirmed, book['depoimentos'], notices), rest

        def account(name, provenance, response):
            return f'{name} · {title}\nProcedência declarada: {provenance}\n{response}'

        with TemporaryDirectory() as directory:
            root = Path(directory)
            mid, done = str(root / 'durante.json'), str(root / 'concluida.json')
            plain = dict(cena=cena, arquivo=done, jogador=memory.PLAYER)
            out = self.play(*complete(ANA), *complete(RUI), records, **plain)
            out = check_completed(out, ANA, fallback, 'Ana sem pacote')
            entries, = check_completed(out, RUI, fallback, 'Rui sem pacote')
            self.assertEqual([(entry['tipo'], entry['texto']) for entry in entries],
                             [('relato', account(name, 'Fonte não declarada', fallback)) for name in ('Ana', 'Rui')])

            profiles = memory.profiles_document()
            people = profiles['individuos']
            profiles['individuos'] = {ANA: people[memory.WITNESS], RUI: people[memory.LISTENER]}
            grants = memory.grants_document()
            for field in ('fatos', 'vozes'):
                grants[field] = {ANA: grants[field][memory.WITNESS]}
            grants['memoria'][memory.FACT].update(validade=300, relatos=[[ANA, RUI]])
            memory.write_json(root / 'projeto.json', {'nome': 'Sonda de entrevistas', 'planta': 'casa.json'})
            with patch.dict(os.environ, {'UMBRA_PROJECT': str(root)}):
                profile_path, grants_path = memory.intelligence_source.source_files()
                profile_path.parent.mkdir()
                memory.write_json(profile_path, profiles)
                memory.write_json(grants_path, grants)
                published = memory.intelligence_compiler.compile_project()
            self.assertEqual(published['status'], 'published', published)
            options = dict(plain, diretorio_inteligencia=str(Path(published['arquivo']).parent))

            # Antes da transmissão, só Ana pode responder pelo que percebeu.
            out = self.play(AT_ANA, ('avisar', ['pedido', ANA]), ('quadros', 2),
                            *ask(ANA), close, *ask(RUI), close, *history,
                            AT_ANA, ('avisar', ['repassar', ANA]), SHOWN,
                            *ask(ANA), *history, close, finish, *history,
                            *ask(ANA), ('salvar', mid), finish, ('pessoa', ANA), *history, **options)
            closed, *out = check_answer(out, ANA, direct, 'Ana antes de repassar')
            self.assertIs(closed, True)
            closed, *out = check_answer(out, RUI, unknown, 'Rui antes de ouvir Ana')
            self.assertIs(closed, True)
            state, (relayed, *out) = take_history(out)
            self.assertEqual(state, empty, 'perguntas interrompidas antes de repassar')
            self.assertEqual(relayed, ['repassar:feito'])
            state, (closed, *out) = take_history(check_answer(out, ANA, direct, 'Ana depois de repassar'))
            self.assertEqual((state, closed), (empty, True), 'fala em curso')
            state, out = take_history(out)
            self.assertEqual(state, empty, 'fala interrompida depois de repassar')
            saved, silent, *out = check_answer(out, ANA, direct, 'Ana na hora do save')
            self.assertEqual((saved, silent['fala']), ('', ''))
            (entries, topics, confirmed, book, notices), rest = take_history(out)
            ana_account = account('Ana', 'Eu estava no corredor', direct)
            self.assertEqual(([(entry['tipo'], entry['texto']) for entry in entries], topics, len(confirmed), book, notices, rest),
                             ([('relato', ana_account)], {ANA: ['noite']}, 1, [ana_account], ['relatado Ana'], []))

            # O processo novo carrega a memória, mas não termina a entrevista salva pela metade.
            loaded, silent, page, *out = self.play(
                ('carregar', mid), ('pessoa', ANA), panel, finish, *history,
                *complete(ANA), *complete(RUI), *history, ('apertar', 'notebook'), panel, ('salvar', done), **options)
            self.assertEqual((loaded, silent['fala'], page), ('', '', ''), 'reabertura da fala incompleta')
            state, out = take_history(out)
            self.assertEqual(state, empty, 'nenhuma concessão automática depois de carregar')
            out = check_completed(out, ANA, direct, 'Ana ouvida até o fim')
            out = check_completed(out, RUI, reported, 'Rui depois de ouvir Ana')
            (entries, topics, confirmed, book, notices), rest = take_history(out)
            accounts = [ana_account, account('Rui', 'Ouvi da Ana', reported)]
            self.assertEqual([(entry['tipo'], entry['texto']) for entry in entries], [('relato', text) for text in accounts])
            self.assertEqual((topics, len(confirmed), book, notices, rest),
                             ({ANA: ['noite'], RUI: ['noite']}, 2, accounts, ['relatado Ana', 'relatado Rui'],
                              ['regra', 'caderno', '']))

            loaded, *out = self.play(('carregar', done), *history, *complete(ANA), *complete(RUI), *history, **options)
            state, out = take_history(out)
            retained = (entries, topics, confirmed, accounts, [])
            self.assertEqual((loaded, state), ('', retained), 'save concluído reaberto')
            out = check_completed(out, ANA, direct, 'Ana perguntada novamente')
            out = check_completed(out, RUI, reported, 'Rui perguntado novamente')
            self.assertEqual(take_history(out), (retained, []), 'nenhuma concessão repetida')

    def test_restricted_topic_waits_for_the_record(self):
        cena = world('conversa-por-assuntos',
                     values={'conversa-por-assuntos': dict(assunto_restrito='noite', registro_exigido='quadro')})
        cena['studio']['graphs'][PICTURE] = clue('Quadro torto.', identificador='quadro')
        cena['studio']['bindings'][PICTURE] = dict(graph=PICTURE, refs={})
        cena['studio']['npcs'][RUI]['categories'] = [dict(name='Rua', lines=[dict(id='rua', title='A rua', text='A rua está vazia.')])]
        at_rui = ('ir', [[-3.5, 0, -1], [-3.5, 1.1, .2]])
        first = [AT_ANA, self.TALK, *self.TOPIC, ('campo', 'ouvidos'), ('tecla', 41)]
        second = [at_rui, self.TALK, ('painel', 0), *self.TOPIC, ('campo', 'ouvidos'), ('tecla', 41)]
        out = self.play(*first, *second, AT_PICTURE, ('apertar', 'collect'), *first, *second, cena=cena)
        self.assertEqual([one for one in out if isinstance(one, dict)], [
            {ANA: ['O sótão']}, {ANA: ['O sótão'], RUI: ['rua']},
            {ANA: ['O sótão', 'noite'], RUI: ['rua']}, {ANA: ['O sótão', 'noite'], RUI: ['rua']},
        ])
        self.assertEqual(out.count('conversa'), 2)

    def test_conversa_v1_vinculada_a_tomas_no_exemplo(self):
        exemplo = json.loads((test_caso_blueprint.ENGINE / 'templates/exemplo/cenas/plan.json').read_text(encoding='utf-8'))['studio']
        who = 'A/npc/npc-001'
        cena = world()
        linked = exemplo['bindings'][who]
        name = linked['graph']
        cena['studio']['graphs'][name] = exemplo['graphs'][name]
        cena['studio']['bindings'][who] = linked
        # A sala do banco tem uma parede no fundo; só a posição muda.
        npc = dict(exemplo['npcs'][who], position=[1.7, 0, 1.9])
        cena['studio']['npcs'][who] = npc
        cena['entities'][who] = dict(npc, kind='npc')
        at_tomas = ('ir', [[1.7, 0, .6], [1.7, 1.15, 1.9]])
        out = self.play(at_tomas, self.TALK, ('painel', 0), *self.TOPIC,
                        ('campo', 'registros'), ('tecla', 41), ('painel', 0), cena=cena)
        self.assertEqual(out[:3], ['regra', 'conversa', True])
        self.assertEqual(out[3][0]['texto'], 'Tomás: Acordo e as coisas estão fora do lugar. Moro sozinho.')
        self.assertEqual(out[4:], [True, ''])

    def test_abas_vazias_usam_as_condicoes_e_nao_o_nome(self):
        conditions = {
            'Imagens de arquivo': [{'requires_photo': True}, {'requires_photo': True, 'terms': ['neve']}],
            'Achados': [{'terms': ['neve']}],
            'Provas': [{'terms': ['neve']}, {'requires_photo': True}],
            'Foto': [{'terms': []}],
        }
        tabs = [dict(name=name, lines=[dict(id=f'aba-{i}-{j}', title=f'Pergunta {j}', text='Resposta.', when=when)
                                      for j, when in enumerate(rows)])
                for i, (name, rows) in enumerate(conditions.items())]
        # Esconda todos os assuntos para exercitar o texto da aba antes do filtro de visibilidade.
        nodes = {'inicio': ('evento.recebido', {'nome': 'ocultar_assuntos'})}
        edges, previous = [], 'inicio'
        for tab in tabs:
            for line in tab['lines']:
                key = line['id']
                nodes[key] = ('conversa.liberar', {'assunto': key, 'liberado': False})
                edges.extend((f'{previous}.saida {key}.entrada', f'inicio.alvo {key}.npc'))
                previous = key
        cena = world('conversa-por-assuntos', values={'conversa-por-assuntos': dict(secoes=True)},
                     rules={'ocultar': graph(nodes, *edges)})
        cena['studio']['npcs'][ANA]['categories'] = tabs
        out = self.play(('avisar', ['ocultar_assuntos', ANA]), AT_ANA, self.TALK, ('entrevista', 0),
                        *((step, data) for _ in tabs[1:] for step, data in (('tecla', 79), ('entrevista', 0))), cena=cena)
        taken = [line for page in out if isinstance(page, str) for line in page.splitlines() if line.strip().startswith('Nenhum')]
        self.assertEqual([line.strip() for line in taken], [
            'Nenhuma fotografia para mostrar.', 'Nenhum vestígio ou amostra para apresentar.',
            'Nenhuma pergunta disponível.', 'Nenhuma pergunta disponível.',
        ])

    def test_rule_hides_a_topic_of_the_npc_it_cites(self):
        hide = graph({'pedido': ('evento.recebido', {'nome': 'esconder'}),
                      'some': ('conversa.liberar', {'npc': 'quem', 'assunto': 'noite', 'liberado': False})},
                     'pedido.saida some.entrada', parameters={'quem': 'npc'})
        cena = world('conversa-por-assuntos', rules={'esconder': (hide, {'quem': ANA})})
        *_, records = self.play(('avisar', ['esconder', ANA]), AT_ANA, self.TALK, *self.TOPIC, ('campo', 'registros'), cena=cena)
        self.assertEqual([one['texto'] for one in records], ['Ana: Ninguém sobe lá.'])

    def test_speech_goes_on_after_loading(self):
        cena = world('conversa-por-assuntos')
        now, later = self.both([AT_ANA, self.TALK, ('tecla', 30), ('quadros', 5)], [('campo', 'registros'), ('quadros', 600), ('campo', 'registros')], cena=cena)
        self.assertEqual((now, len(later)), ({}, 1))

    def test_npc_without_topics_stops_with_the_cause(self):
        cena = world('conversa-por-assuntos')
        cena['studio']['npcs'][ANA]['categories'] = []
        *_, failure = test_targets.Bench.play(self, AT_ANA, self.TALK, ('quadros', 3), FAILED, cena=cena)
        self.assertIn('conversa.abrir: Ana não tem assuntos. Dê um título às falas', failure)

    def test_sectioned_conversation_opens_speaking_switches_tabs_and_closes_with_talk(self):
        cena = world('conversa-por-assuntos',
                     values={'conversa-por-assuntos': dict(secoes=True, falar_ao_abrir=True, registrar=False)})
        out = self.play(AT_ANA, self.TALK, ('painel', 0), ('campo', 'ouvidos'),
                        ('tecla', 79), ('tecla', 30), ('campo', 'ouvidos'),
                        ('tecla', 8), ('painel', 0), ('quadros', 600), ('campo', 'registros'), cena=cena)
        self.assertEqual((out[0], out[1], out[2]), ('regra', 'conversa', {ANA: ['noite']}))
        self.assertEqual((out[3], out[4], set(out[5][ANA])), (True, True, {'O sótão', 'noite'}))
        self.assertEqual((out[6], out[7], out[8]), (True, '', {}))

    def test_the_outcome_counts_who_lived(self):
        cena = world('desfecho-por-ameaca', values={'desfecho-por-ameaca': dict(todos=2, minimo=1)})
        end, result, die = ('avisar', ['ameaca_eliminada', ANA]), ('campo', 'resultado'), lambda who: ('mudar', [who, 'morta', 'criatura'])
        for steps, want in (([end], 'sucesso'), ([die(ANA), end], 'parcial'), ([die(ANA), die(RUI)], 'fracasso'),
                            ([('avisar', ['escapou', ANA]), end], 'fracasso'), ([die(ANA)], None)):
            with self.subTest(want, steps=len(steps)):
                self.assertEqual(self.play(*steps, ('quadros', 3), result, cena=cena)[-1].get('tipo'), want)

    def test_host_death_fails_with_custom_notice_and_stops_watch(self):
        cena = world('desfecho-por-ameaca', 'vigilia', properties={BOX: {'vigilia': 1}},
                     values={'desfecho-por-ameaca': dict(todos=2, minimo=1, aviso_fracasso='Sem sucesso.')})
        out = self.play(AT_BOX, ('apertar', 'watch'), ('hora', 0), ('quadros', 600), ('hora', 0),
                        ('avisar', ['hospedeiro_morto', ANA]), ('quadros', 3), ('campo', 'resultado'),
                        ('hora', 0), ('quadros', 600), ('hora', 0), SHOWN, cena=cena)
        _, t0, t1, res, t2, t3, shown = out
        self.assertGreater(t1 - t0, 0.15)
        self.assertEqual(res['tipo'], 'fracasso')
        self.assertAlmostEqual(t3 - t2, 120 / 3600, delta=0.005)
        self.assertIn('Sem sucesso.', shown)

    def test_report_writes_how_each_one_is(self):
        cena = world('relatorio')
        for state, word in (('ferida', 'ferida'), ('critica', 'crítica'), ('estavel', 'estável'), ('morta', 'morta')):
            lines = self.play(('mudar', [ANA, state, 'queda']), ('quadros', 3), ('campo', 'relatorio'), cena=cena)[-1]
            self.assertEqual(lines, [dict(titulo='Ana', texto=f'Estado: {word}')])

    def test_the_host_opens_receives_and_speaks(self):
        cena = world('bater-e-ser-recebido', properties={DOOR: {'porta_de_visita': 1}, ANA: {'recebe_visitas': 1}},
                     values={'bater-e-ser-recebido': dict(fala='A noite', som='field_strike')})
        knock = [('quadros', 2), ('porta', DOOR), ('ir', [[1.2, 0, 1.45], [0, 1.2, 1.45]]), self.TALK, ('quadros', 60)]
        out = self.play(*knock, ('porta', DOOR), ('sons', 0), ('quadros', 60), ('porta', DOOR), ('ir', [[-1.2, 0, 1.45], [-3, 1.6, -2]]), ('quadros', 3),
                        ('pessoa', ANA), ('quadros', 117), ('porta', DOOR), cena=cena)
        self.assertEqual([one['trancada'] for one in (out[0], out[2], out[4])], [True, True, False])
        self.assertEqual((out[1], out[3], out[4]['aberta'], out[6]['aberta'], out[5]['fala']), ('regra', ['field_strike'], True, False, 'Ouvi passos no forro.'))

    # Criaturas com o resto da cena.

    PARTS = [[0, [-.3, .8, -.3], [.3, 1.2, .3]], [1, [-.3, 0, -.3], [.3, .5, .3]], [2, [-.3, .5, -.3], [.3, .8, .3]]]  # Cabeça, pata e núcleo.

    def test_a_shot_tears_the_part_it_hits_and_the_beast_flees(self):
        cena = lambda dano: world('arma-de-fogo', 'criatura-que-morre', 'criatura-que-ataca', 'criatura-que-foge', beast=[-3, 0, -1.2], properties={YARD: {'refugio': 1}}, layout={BOX: ASIDE},
                     refs={'criatura-que-foge': {'saida': YARD}}, values={'criatura-que-morre': {'dano_projetil': dano}}, rules={'ouve': heard('escapou', 'ameaca_eliminada')})
        shoot = [*self.DRAW, ('ir', [[-3, 0, 1.6], [-3, .25, -1.2]]), self.FIRE, ('quadros', 3)]
        out = self.play(*shoot, ('criatura', 'fera'), ('quadros', 240), ('criatura', 'fera'), SHOWN, cena=cena(.3), caixas=self.PARTS)
        self.assertEqual((out[2]['perdidas'], out[2]['viva']), (['pata'], True))
        self.assertFalse(out[3]['visivel'])
        self.assertEqual(out[4], ['Fera perdeu uma parte.', 'escapou Fera'])
        self.assertEqual(self.play(*self.DRAW, ('ir', [[-3, 0, 1.6], [-3, .65, -1.2]]), self.FIRE, self.FIRE, ('quadros', 3), SHOWN, cena=cena(1), caixas=self.PARTS)[-1][-2:],
                         ['Fera morreu.', 'ameaca_eliminada Fera'])

    def test_an_attack_wounds_whoever_it_hits(self):
        spec = test_criaturas_blueprint.test_species()
        rules = ('criatura-que-ataca', 'saude-do-jogador', 'ferimento-de-pessoa')
        cena = world(*rules, beast=[-3, 0, -1.2], species=spec, layout={BOX: ASIDE}, values={'criatura-que-ataca': {'som_percebeu': 'field_strike'}})
        *_, health, clips, told = self.play(('mover', [RUI, [4, 0, 2]]), ('mover', [ANA, [4, 0, -2]]), ('ir', [[-3, 0, .6], [-3, 1, -1.2]]), ('quadros', 150), ('saude', 0), ('sons', 0), SHOWN, cena=cena)
        self.assertLess(health['vida'], 90)
        self.assertGreater(health['feridas'], 0)
        self.assertIn('field_strike', clips)
        self.assertIn('Fera vai atacar!', told)
        ana = self.play(FAR, ('quadros', 420), ('pessoa', ANA), cena=world(*rules, beast=[-1.6, 0, .9], species=spec))[-1]
        self.assertEqual(ana['causa'], 'criatura')

    def test_the_trap_holds_the_beast_and_a_person_only_springs_it(self):
        cena = world('armadilha', beast=[-1.5, 0, -2.2], values={'armadilha': {'tempo_presa': 5}},
                     rules={'chamar': (graph({'e': ('acao.pedida', {'acao': 'evacuate'}), 'ir': ('criatura.ir', {'criatura': 'c', 'modo': 'investigar', 'para': 'p'})},
                                             'e.saida ir.entrada', parameters=dict(c='alvo', p='alvo')), dict(c=BEAST, p=REFUGE))}, layout={REFUGE: [-1.5, 0, 2]})
        arm = [('quadros', 2), ('ir', [[-2.6, 0, -.4], [-1.5, 0, -.4]]), ('apertar', 'seal'), SHOWN, ('ir', [[-4.2, 0, 0], [-4.9, 1.6, 0]]), ('apertar', 'evacuate')]
        out = self.play(*arm, ('quadros', 150), ('criatura', 'fera'), ('quadros', 120), ('criatura', 'fera'), ('quadros', 420), ('criatura', 'fera'), SHOWN, cena=cena)
        held, still, free = out[3:6]
        self.assertEqual((out[1], out[6]), (['Armadilha armada.'], ['A armadilha pegou: Fera.']))
        self.near(held['pes'], still['pes'], .02)
        self.assertGreater(free['pes'][2], held['pes'][2] + .5)
        cena = world('armadilha', values={'armadilha': {'grupo': 'npc'}})
        press, walk = ('apertar', 'seal'), lambda z: ('andar', [ANA, [-1.5, 0, z], 1])
        arm = [('quadros', 2), ('ir', [[-2, 0, 0], [-1.5, 0, .5]]), press, SHOWN]
        far, near, again, _, left, now = self.both(arm, [walk(1.6), SHOWN, walk(.8), SHOWN, walk(2.3), walk(.8), SHOWN, press, SHOWN, ('itens', 0)], cena=cena)
        self.assertEqual((far, near, again, left), ([], ['A armadilha pegou: Ana.'], [], ['Armadilha recolhida.']))
        self.assertEqual((now['quantos']['armadilha'], now['colocados']), ({'mao': 1}, {}))
        only = ('ir', [[-2, 0, 0], [-2.5, 0, .5]])
        self.assertEqual(self.play(*arm, only, press, cena=cena)[-1], '')  # Só havia uma: a tecla fica livre.
        cena = world('armadilha', values={'armadilha': {'so_parede': True, 'aviso_longe': 'Mire numa parede.', 'aviso_sem': 'Sem armadilha.'}})
        wall = ('ir', [[-1.4, 0, .3], [-.1, 1.4, .3]])
        self.assertEqual(self.play(*arm, wall, press, SHOWN, only, wall, ('ir', [[-1.4, 0, 1.5], [-.1, 1.4, 1.5]]), press, SHOWN, cena=cena)[1::2][:3],
                         [['Mire numa parede.'], ['Armadilha armada.'], ['Sem armadilha.']])

    def test_a_device_registers_one_at_a_time_in_the_order_of_its_groups_and_within_its_hours(self):
        fix = [('mover', [ANA, [-2, 0, 1.8]]), ('mover', [RUI, [-2.6, 0, 1.8]]), ('quadros', 2), ('ir', [[-1.4, 0, .3], [-.1, 1.4, .3]]),
               ('apertar', 'install'), SHOWN, ('apertar', 'install'), ('quadros', 30), SHOWN]
        def seen(**values):
            return self.play(*fix, cena=world('camera-de-vigilancia', values={'camera-de-vigilancia': values}))[-1]
        self.assertEqual(len(seen(grupo='npc')), 2)  # O aviso de que fixou e um registro, com dois no quadro.
        self.assertEqual(seen(grupo='criatura,jogador,npc')[1:], ['Câmera: bane no quadro.'])
        # A partida começa à meia-noite; o turno pode atravessá-la.
        self.assertEqual(len(seen(grupo='npc', vigiar_de=21 * HOUR, vigiar_ate=6 * HOUR)), 2)
        self.assertEqual(seen(grupo='npc', vigiar_de=6 * HOUR, vigiar_ate=21 * HOUR), ['Câmera fixada.'])

    def test_a_device_that_does_not_come_to_the_hand_alone_waits_for_it(self):
        cena = world('camera-de-vigilancia', values={'camera-de-vigilancia': {'empunhar_sozinho': False, 'angulo_recolher': 54}})
        wall, beside = ('ir', [[-1.4, 0, .3], [-.1, 1.4, .3]]), ('ir', [[-1.4, 0, .3], [-.1, 1.4, .8]])
        install = ('apertar', 'install')
        out = self.play(('quadros', 2), wall, install, ('empunhar', 'camera'), install, ('empunhar', ''), install, ('itens', 0),
                        ('empunhar', 'camera'), beside, install, ('itens', 0), cena=cena)
        kept, taken = [one for one in out if isinstance(one, dict)]
        self.assertEqual((len(kept['colocados']), taken['colocados'], taken['quantos']['camera']), (1, {}, {'mao': 2}))
        self.assertEqual([one for one in out if one in ('', 'regra')].count('regra'), 2)

    def test_a_change_of_form_in_sight_is_noted(self):
        feed = (graph({'e': ('acao.pedida', {'acao': 'evacuate'}), 'dar': ('criatura.alimentar', {'criatura': 'c', 'alimento': 'carne', 'quantidade': 1})},
                      'e.saida dar.entrada', parameters=dict(c='alvo')), dict(c=BEAST))
        cena = world('criatura-que-muda', beast=[-3, 0, -1.2], rules={'dar': feed}, layout={BOX: ASIDE})
        for look, noted in (([-3, .6, -1.2], [('nota', 'Fera mudou de forma.')]), ([-3, 1.6, 3], [])):
            self.assertEqual(self.notes(('ir', [[-3, 0, 1.2], look]), ('apertar', 'evacuate'), ('quadros', 60), cena=cena), noted)
        # Salva no meio da mudança, ela termina e é anotada na partida carregada.
        half = [('ir', [[-3, 0, 1.2], [-3, .6, -1.2]]), ('apertar', 'evacuate'), ('quadros', 10)]
        self.assertEqual(len(self.both(half, [('quadros', 50), ('campo', 'registros')], cena=cena)[-1]), 1)

    HOSTED = {'criatura-com-hospedeiro': dict(criatura=BEAST, hospedeiro=ANA, alimento=REFUGE)}

    def test_the_guest_eats_at_the_hour_and_comes_back(self):
        cena = world('criatura-com-hospedeiro', 'criatura-que-muda', beast=[-3, 0, -1.2], refs=self.HOSTED,
                     values={'criatura-com-hospedeiro': dict(hora_fome=2 * HOUR, nome_alimento='carne')})
        beast = ('criatura', 'fera')
        inside = self.play(('quadros', 5), beast, cena=cena)[-1]
        self.assertEqual((inside['hospedada'], inside['visivel']), (True, False))
        # Salvo no caminho da comida, ela come e volta do mesmo jeito.
        out, back = self.both([('quadros', 5), ('relogio', 2 * HOUR), ('quadros', 40)], [beast, ('quadros', 700), beast], cena=cena)
        self.assertEqual((out['hospedada'], out['visivel'], back['hospedada'], back['viva']), (False, True, True, True))

    def test_the_guest_dies_with_the_host_only_while_inside(self):
        die, beast = ('mudar', [ANA, 'morta', 'tiro']), ('criatura', 'fera')
        cena = lambda **more: world('criatura-com-hospedeiro', 'criatura-que-morre', beast=[-3, 0, -1.2], refs=self.HOSTED,
                                    values={'criatura-com-hospedeiro': dict(hora_fome=2 * HOUR, **more)}, rules={'ouve': heard('ameaca_eliminada')})
        dead, told = self.play(('quadros', 5), die, ('quadros', 5), beast, SHOWN, cena=cena())
        self.assertEqual((dead['viva'], told), (False, ['Fera morreu.', 'ameaca_eliminada Fera']))
        self.assertTrue(self.play(('quadros', 5), ('relogio', 2 * HOUR), ('quadros', 30), die, ('quadros', 5), beast, cena=cena())[-1]['viva'])

    def test_enough_sound_for_long_enough_expels_the_beast(self):
        def cena():
            return world('criatura-com-hospedeiro', 'som-que-expulsa', 'amplificador', beast=[-3, 0, -1.2], device='amplificador', layout={BOX: [-2.2, 0, 2]},
                         refs={**self.HOSTED, 'som-que-expulsa': dict(criatura=BEAST, hospedeiro=ANA, aparelho=BOX)},
                         values={'som-que-expulsa': dict(tempo_som=2)})
        on, beast = ('ligar', [BOX, True]), ('criatura', 'fera')
        still, out, told = self.play(('quadros', 5), on, ('quadros', 90), beast, ('quadros', 60), beast, SHOWN, cena=cena())
        self.assertEqual((still['hospedada'], out['hospedada'], out['exposta']), (True, False, 'nucleo'))
        self.assertEqual(told, ['A criatura foi expulsa!'])
        # Desligado no meio, sem energia ou de longe, a conta não chega ao fim.
        for cut in (('ligar', [BOX, False]), ('energia', False), ('mover', [ANA, [4, 0, -2]])):
            with self.subTest(cut[0]):
                self.assertTrue(self.play(('quadros', 5), on, ('quadros', 60), cut, ('quadros', 200), beast, cena=cena())[-1]['hospedada'])

    def test_a_noise_calls_the_beast_and_a_sealed_gap_stops_it(self):
        spec = test_criaturas_blueprint.test_species()
        spec['corpo']['modelo'].update(altura=.1, raio=.05)
        spec['movimento']['deslocamentos']['fresta'] = dict(velocidade=2.2, folga=.01)
        cena = world(beast=[2.5, 0, 1.45], species=spec)
        call = lambda *before: self.play(('ir', [[-4.6, 0, -2], [-4.9, 1.6, -2]]), ('mover', [ANA, [-4.6, 0, 0]]), *before,
                                         *[step for _ in range(8) for step in (('ruido', [[-1.5, .1, 1.45], 1]), ('quadros', 30))], ('criatura', 'fera'), cena=cena)[-1]['pes']
        self.assertLess(call()[0], -.3)
        self.assertGreater(call(('vedar', [DOOR, True]))[0], .1)

    def test_a_flickering_sense_is_one_perception(self):
        # Pela quina da caixa, a criatura vê e deixa de ver o que está em cima dela a cada quadro.
        sees = graph({'e': ('criatura.percebeu', {}), 'n': ('alvo.nome', {}), 'v': ('tela.avisar', {'segundos': 1})},
                     'e.saida v.entrada', 'e.alvo n.alvo', 'n.nome v.texto')
        spec = tame()
        spec['mente']['rotina'] = [dict(acao='alimentar', segundos=60.)]
        cena = world(beast=[-3, 0, -1.2], species=spec, properties={BOX: {'alimento': 1}}, rules={'ve': sees})
        self.assertLess(self.play(FAR, ('quadros', 240), SHOWN, cena=cena)[-1].count('caixote'), 3)

    def test_a_beast_looks_for_what_the_scene_calls_food(self):
        spec = tame()
        spec['mente']['rotina'] = [dict(acao='alimentar', segundos=60.)]
        told = graph({'e': ('criatura.fez', {'o_que': 'quer comer'}), 'n': ('alvo.nome', {}), 'v': ('tela.avisar', {'segundos': 1})},
                     'e.saida v.entrada', 'e.alvo n.alvo', 'n.nome v.texto')
        for food, want in ({PICTURE: {'alimento': 1}}, ['quadro']), ({}, []):
            cena = world(beast=[-3, 0, -1.2], species=spec, properties=food, rules={'fome': told})
            self.assertEqual(self.play(FAR, ('quadros', 300), SHOWN, cena=cena)[-1], want)
