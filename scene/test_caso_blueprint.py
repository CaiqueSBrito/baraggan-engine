"""Domínio caso (src/blueprint/domains/caso*.cpp) e os blueprints prontos dele, na sala sintética de `targets_probe.cpp`, sem GPU.

Cada `play` é uma execução do jogo: salvar numa e carregar noutra é fechar e abrir. Rodar:
`python3 -m unittest test_caso_blueprint`. Compila com a build existente (ver test_creature.compile_probe).
"""
import copy
import json
import os
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

import library_blueprints
import test_targets
from test_blueprint_machine import graph, warn
from test_creature import ENGINE, compile_probe
from test_targets import ANA, BOX, PICTURE, being

IMGUI = 'build/_deps/imgui-src/'
SOURCES = (*(s for s in test_targets.SOURCES if s != 'tests/native/targets_probe.cpp'), 'src/blueprint/domains/caso.cpp', 'src/blueprint/domains/caso_partida.cpp',
           'src/ui/notebook.cpp', 'src/ui/tutorial.cpp', 'src/gameplay/player_actions.cpp',
           *(f'{IMGUI}{name}.cpp' for name in ('imgui', 'imgui_draw', 'imgui_tables', 'imgui_widgets', 'misc/cpp/imgui_stdlib')),
           'tests/native/caso_probe.cpp')
AT_BOX, AT_PICTURE = ('ficar', [[-2, 0, .2], [-3, .5, 1]]), ('ficar', [[-2, 0, -1.2], [-2, 1.4, -2.5]])
AT_ANA, AWAY = ('ficar', [[-1.5, 0, 1], [-1.5, 1.1, 2.3]]), ('ficar', [[-2, 0, 0], [-4.9, 1.6, 0]])
COLLECT, TALK, SAVE, LOAD = (('apertar', name) for name in ('collect', 'talk', 'save', 'load'))
LINES = [dict(name='Rotina', lines=[dict(id='noite', title='A noite', text='Ouvi passos no forro.'), dict(text='Oi.')]),
         dict(name='Família', lines=[dict(title='O sótão', text='Ninguém sobe lá.')])]


def ready(name, **changes):
    """Grafo do pronto, com os ajustes de `changes`."""
    made = copy.deepcopy(library_blueprints.load(name)['graph'])
    for key, value in changes.items():
        made['variables'][key]['valor'] = value
    return made


def cast(*names, objects=None, ana=None, properties=None, actions=None, **made):
    """A sala com os prontos `names` e as regras `made`; `objects`, {objeto: grafo}; `ana`, o blueprint dela."""
    made = {name: ready(name) for name in names} | made
    result = copy.deepcopy(test_targets.scene({f'A/regra/{key}': (value, {}) for key, value in made.items()}))
    studio = result['studio']
    studio['npcs'][ANA]['categories'] = LINES
    for owner, value in {**(objects or {}), **({ANA: ana} if ana else {})}.items():
        studio['graphs'][owner] = value
        studio['bindings'][owner] = dict(graph=owner, refs={})
    if properties:
        studio['properties'] = properties
    if actions:
        studio['actions'] = actions
    return result


def clue(text, **changes):
    return ready('vestigio', texto=text, **changes)


CLUES = {BOX: clue('Marca de garra na caixa.'), PICTURE: clue('Quadro torto.', identificador='quadro')}


# O bastante do desfecho-por-ameaca, que pergunta quem viveu e por isso é provado em test_dominios.
OVER = graph({'venceu': ('evento.recebido', {'nome': 'ameaca_eliminada'}), 'sucesso': ('partida.encerrar', {'resultado': 'sucesso', 'motivo': 'Fim.'}),
              'perdeu': ('evento.recebido', {'nome': 'escapou'}), 'fracasso': ('partida.encerrar', {'resultado': 'fracasso', 'motivo': 'Fim.'})},
             'venceu.saida sucesso.entrada', 'perdeu.saida fracasso.entrada')


class Story(test_targets.Bench):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.folder = Path(folder.name)
        cls.probe = compile_probe(cls.folder / 'agora', SOURCES, ('-iquote', ENGINE / 'src'))

    def setUp(self):
        self.file = self.folder / 'livre.json'
        self.file.unlink(missing_ok=True)

    def play(self, *steps, cena, **extra):
        """Como no jogo, a partida tem arquivo; a falha de qualquer regra reprova, salvo se `falha` foi perguntada."""
        asked = any(step[0] == 'esperar_falha' for step in steps)
        *out, failure = super().play(*steps, ('falha', 0), cena=cena, arquivo=str(self.file), **extra)
        if not asked:
            self.assertEqual(failure, '')
        return out

    def kept(self, before, look, cena, after=()):
        """O que `look` diz antes e depois de `after`, igual para quem fechou e abriu no meio e para quem não."""
        now, saved, *_, later = self.play(*before, look, ('salvar', str(self.file)), *after, look, cena=cena)[len(self.play(*before, cena=cena)):]
        again, *_, end = self.play(('carregar', str(self.file)), look, *after, look, cena=cena)[1:]
        self.assertEqual((saved, again, end), ('', now, later))
        return now, later

    # Vestígio, caderno e desfecho.

    def test_costs_nothing_without_rules(self):
        self.assertEqual(self.play(('quadros', 5), ('alocacoes', 1000), cena=cast())[-1], 0)

    def test_clue_enters_the_notebook_once(self):
        cena = cast('caderno', objects=CLUES)
        out = self.play(AT_BOX, ('dica', 0), COLLECT, ('dica', 0), COLLECT, ('avisos', 0), ('campo', 'registros'), ('caderno', 'evidencias'),
                        ('apertar', 'notebook'), ('aberto', 'caderno'), ('apertar', 'notebook'), ('aberto', 'caderno'), cena=cena)
        self.assertEqual(out[:5], ['[O] Registrar vestígio', True, '', True, ['Vestígio registrado no caderno.', 'Este vestígio já está no caderno.']])
        self.assertEqual([(one['tipo'], one['texto']) for one in out[5]], [('prova', 'Marca de garra na caixa.')])
        self.assertEqual(out[6:], [['Marca de garra na caixa.'], True, True, 'painel', False])

    def test_clue_hint_follows_the_changed_key(self):
        cena = cast(objects=CLUES, actions={'collect': dict(rotulo='Recolher', tecla='U')})
        self.assertEqual(self.play(AT_BOX, ('dica', 0), cena=cena), ['[U] Registrar vestígio'])

    def test_two_objects_with_the_factory_text_are_two_clues(self):
        cena = cast('desfecho-por-vestigios', objects=dict.fromkeys(CLUES, ready('vestigio')))
        *_, result = self.play(AT_BOX, COLLECT, AT_PICTURE, COLLECT, ('campo', 'resultado'), cena=cena)
        self.assertEqual(result, dict(tipo='sucesso', motivo='As provas bastam.'))

    def test_enough_clues_end_the_match_even_across_a_save(self):
        cena = cast('desfecho-por-vestigios', objects=CLUES)
        now, later = self.kept([AT_BOX, COLLECT], ('campo', 'resultado'), cena, after=[COLLECT, AT_PICTURE, COLLECT])
        self.assertEqual((now, later['tipo']), ({}, 'sucesso'))
        self.assertEqual(self.play(AT_BOX, COLLECT, ('campo', 'resultado'), cena=cast(objects=CLUES))[-1], {})

    def test_record_without_text_stops_the_rule_with_the_cause(self):
        out = self.play(AT_BOX, COLLECT, ('esperar_falha', 0), cena=cast(objects={BOX: clue('')}))
        self.assertIn('caderno.registrar: o registro precisa de texto. Preencha o texto.', out[-1])

    # Pagamento.

    PAID = [('avisar', 'ameaca_eliminada'), AT_ANA]

    def paying(self, *more, rota=None, **changes):
        return cast(*more, fim=OVER, **({'rota': rota} if rota else {}), pagamento=ready('pagamento', **changes), properties={ANA: {'pagador': 1}})

    def test_receipt_pays_once_and_only_after_the_result(self):
        cena = self.paying(valor=750)
        out = self.play(AT_ANA, TALK, self.PAID[0], TALK, TALK, ('avisos', 0), ('campo', 'recibos'), cena=cena)
        self.assertEqual(out[0:3], [False, True, False])
        self.assertEqual(out[3][-1], 'Pagamento recebido: 750.')
        self.assertEqual(out[4], {'pagamento': 750})

    def test_receipt_survives_closing_without_saving_again(self):
        cena = self.paying('salvar-e-carregar')
        # Gravou antes de receber, recebeu e fechou: o recibo já está no arquivo.
        self.play(*self.PAID, SAVE, TALK, cena=cena)
        self.assertEqual(json.loads(self.file.read_text())['mundo']['caso']['recibos'], {'pagamento': 500})
        out = self.play(LOAD, AT_ANA, TALK, ('campo', 'recibos'), cena=cena)
        self.assertEqual(out[1:], [False, {'pagamento': 500}])
        # Voltar ao último salvamento na mesma execução também não paga de novo.
        self.file.unlink()
        again = self.play(*self.PAID, SAVE, TALK, LOAD, AT_ANA, TALK, ('campo', 'recibos'), cena=cena)
        self.assertEqual(again[-2:], [False, {'pagamento': 500}])

    def test_who_waits_for_the_payment_goes_on_even_when_it_is_repeated(self):
        cena = self.paying('salvar-e-carregar', rota=ready('rota-guiada', evento_1='ameaca_eliminada'))
        out = self.play(('quadros', 2), *self.PAID, SAVE, ('campo', 'objetivo'), TALK, LOAD, AT_ANA, TALK, ('caso', 0), cena=cena)
        self.assertEqual(out[1]['texto'], 'Receba o pagamento.')
        self.assertNotIn('objetivo', out[-1])

    def test_receipt_does_not_touch_the_file_of_another_match(self):
        cena = self.paying('salvar-e-carregar')
        self.play(SAVE, cena=cena)
        before = self.file.read_bytes()
        self.assertEqual(self.play(*self.PAID, TALK, ('campo', 'recibos'), cena=cena)[-1], {'pagamento': 500})
        self.assertEqual(self.file.read_bytes(), before)

    def test_unwritable_receipt_pays_nothing(self):
        cena = self.paying('salvar-e-carregar')
        self.play(*self.PAID, SAVE, cena=cena)
        self.file.write_bytes(self.file.read_bytes()[:-40])
        out = self.play(*self.PAID, TALK, ('avisos', 0), ('campo', 'recibos'), cena=cena)
        self.assertIn('Não foi possível gravar o recibo, e nada foi pago', out[-2][-1])
        self.assertEqual(out[-1], {})

    def test_damage_takes_the_discount(self):
        damage = graph({'desabou': ('evento.recebido', {'nome': 'desabou'}), 'sim': ('valor.nao', {'a': False}),
                        'gravar': ('variavel.gravar', {}, {'variavel': 'danificada'})}, 'desabou.saida gravar.entrada', 'sim.resultado gravar.valor',
                       variables={'danificada': dict(tipo='bool', valor=False, ajustavel=False, escopo='partida')})
        cena = cast(fim=OVER, pagamento=ready('pagamento', valor=1000, desconto=25), dano=damage, properties={BOX: {'pagador': 1}})
        self.assertEqual(self.play(self.PAID[0], ('avisar', 'desabou'), AT_BOX, TALK, ('campo', 'recibos'), cena=cena)[-1], {'pagamento': 750})

    def test_empty_group_pays_anywhere_once(self):
        cena = cast(fim=OVER, pagamento=ready('pagamento', valor=750, grupo=''))
        out = self.play(AWAY, ('avisar', 'ameaca_eliminada'), TALK, TALK, ('avisos', 0), ('campo', 'recibos'), cena=cena)
        self.assertEqual(out[:2], [True, False])
        self.assertEqual(out[-2:], [['Pagamento recebido: 750.'], {'pagamento': 750}])

    def test_zero_value_pays_nothing_and_writes_no_receipt(self):
        cena = self.paying('salvar-e-carregar', valor=0)
        out = self.play(*self.PAID, TALK, SAVE, ('campo', 'recibos'), cena=cena)
        self.assertEqual((out[0], out[-1]), (False, {}))
        self.assertEqual(json.loads(self.file.read_text())['mundo']['caso'].get('recibos', {}), {})

    def test_failure_pays_nothing(self):
        self.assertEqual(self.play(('avisar', 'escapou'), AT_ANA, TALK, ('campo', 'recibos'), cena=self.paying()), [False, {}])

    def test_pay_now_event_pays_once_without_action_and_does_not_halt(self):
        cena = cast(fim=OVER, pagamento=ready('pagamento', grupo='pagador', valor=500))
        out = self.play(
            ('quadros', 2),
            ('avisar', 'pagar_agora'), ('campo', 'recibos'),
            ('avisar', 'ameaca_eliminada'),
            ('avisar', 'pagar_agora'), ('campo', 'recibos'),
            ('avisar', 'pagar_agora'), ('campo', 'recibos'),
            cena=cena,
        )
        self.assertEqual(out, [{}, {'pagamento': 500}, {'pagamento': 500}])

    # Conversa.

    TOPIC = [('tecla', '1'), ('quadros', 600)]

    # Salvar e carregar.

    def test_save_and_load_by_blueprint(self):
        cena = cast('salvar-e-carregar', objects=CLUES)
        saved = self.play(AT_BOX, COLLECT, SAVE, AT_PICTURE, COLLECT, LOAD, ('quadros', 3), ('avisos', 0), ('campo', 'registros'), cena=cena)
        self.assertEqual(saved[-2][-1], 'Partida carregada.')
        self.assertEqual(saved[-2].count('Partida salva.'), 1)
        self.assertEqual(len(saved[-1]), 1)
        self.assertEqual(self.play(LOAD, ('quadros', 3), ('campo', 'registros'), cena=cena)[-1], saved[-1])

    def test_broken_notebook_keeps_the_match(self):
        cena = cast('salvar-e-carregar', objects=CLUES)
        self.play(AT_BOX, COLLECT, SAVE, cena=cena)
        document = json.loads(self.file.read_text())
        document['mundo']['caso']['caderno']['hipotese'] = 7
        self.file.write_text(json.dumps(document))
        out = self.play(AT_PICTURE, COLLECT, LOAD, ('campo', 'registros'), cena=cena)
        self.assertEqual([one['id'] for one in out[-1]], ['quadro'])

    def test_load_without_a_file_keeps_the_match(self):
        out = self.play(AT_BOX, COLLECT, LOAD, ('avisos', 0), ('campo', 'registros'), cena=cast('salvar-e-carregar', objects=CLUES))
        self.assertEqual((out[2][-1], len(out[3])), ('Ainda não existe uma sessão salva.', 1))

    def test_saving_on_the_frame_right_after_loading_saves_again(self):
        cena = cast('salvar-e-carregar', objects=CLUES)
        self.play(AT_BOX, COLLECT, SAVE, cena=cena)
        os.utime(self.file, (0, 0))
        out = self.play(('apertar_ja', 'load'), ('apertar_ja', 'save'), ('avisos', 0), cena=cena)
        self.assertEqual(out[-1][-2:], ['Partida carregada.', 'Partida salva.'])
        self.assertGreater(self.file.stat().st_mtime, 0)

    # Relógio, vigília e clima.

    POINT = {BOX: {'vigilia': 1}}

    def test_watch_runs_the_clock_to_the_hour_and_no_further(self):
        cena = cast('vigilia', properties=self.POINT)
        out = self.play(AWAY, ('ficar', [[4, 0, 0], [4, 1.6, 2]]), ('apertar', 'watch'), ('vezes', 0), AT_BOX, ('apertar', 'watch'), ('vezes', 0),
                        ('quadros', 60 * 60), ('hora', 0), ('quadros', 60 * 60 * 2), ('hora', 0), ('vezes', 0), ('avisos', 0), cena=cena)
        self.assertEqual((out[1], out[3]), (1, 5))
        self.assertAlmostEqual(out[4], 1, delta=.02)
        self.assertGreater(out[5], 2)
        self.assertLess(out[5], 2.4)
        self.assertEqual((out[6], out[7]), (1, ['Vá até o ponto de vigília.', 'Vigília até as 2 h.', 'A vigília terminou.']))

    def test_watch_changes_hour_and_speed_while_it_runs(self):
        cena = cast('vigilia', properties=self.POINT)
        out = self.play(AT_BOX, *[('apertar', 'earlier')] * 3, ('apertar', 'later'), ('avisos', 0), ('apertar', 'watch'), ('apertar', 'speed'), ('quadros', 2), ('vezes', 0),
                        ('apertar', 'later'), ('quadros', 2), ('vezes', 0), ('apertar', 'watch'), ('vezes', 0), ('avisos', 0), cena=cena)
        self.assertEqual(out[4], ['Vigília até as 1 h.', 'Vigília até as 0 h.', 'Vigília até as 23 h.', 'Vigília até as 0 h.'])
        self.assertEqual([out[7], out[9], out[11]], [20, 20, 1])
        self.assertEqual(out[12][-1], 'Vigília interrompida.')

    def test_watch_stops_by_a_creature_or_by_leaving(self):
        cena = cast('vigilia', properties=self.POINT)
        start = [AT_BOX, ('apertar', 'watch')]
        seen = self.play(*start, ('seres', [being('vulto', [-3.6, 0, 1.8])]), ('olhar', [-3.6, 1, 1.8]), ('quadros', 3), ('vezes', 0), cena=cena)
        gone = self.play(*start, ('ficar', [[4, 0, 0], [4, 1.6, 2]]), ('quadros', 90), ('vezes', 0), ('avisos', 0), cena=cena)
        self.assertEqual((seen[-1], gone[-2], gone[-1][-1]), (1, 1, 'Vigília interrompida.'))

    def test_watch_goes_on_after_loading(self):
        cena = cast('vigilia', properties=self.POINT)
        self.play(AT_BOX, ('apertar', 'watch'), ('quadros', 60 * 60), ('salvar', str(self.file)), cena=cena)
        out = self.play(('carregar', str(self.file)), ('quadros', 3), ('vezes', 0), ('quadros', 60 * 61), ('hora', 0), ('vezes', 0), ('avisos', 0), cena=cena)
        self.assertEqual((out[1], out[3], out[4]), (5, 1, ['A vigília terminou.']))
        self.assertAlmostEqual(out[2], 2, delta=.02)

    def test_weather_follows_the_hours(self):
        cena = cast(clima=ready('clima-por-horario', hora_1=1, hora_2=2, tempo_1='tempestade', tempo_2='chuva'))
        skip = [('quadros', 300 * 61)]
        self.assertEqual(self.play(('quadros', 3), ('ceu', 0), *skip, ('ceu', 0), *skip, ('ceu', 0), cena=cena), [1, 2, 1])
        wrong = cast(clima=ready('clima-por-horario', tempo_1='neve'))
        self.assertIn('neve', self.play(('esperar_falha', 0), cena=wrong)[0])

    def test_skip_past_the_end_of_the_watch_keeps_the_skipped_hours(self):
        rule = graph({'ouvir': ('evento.recebido', {'nome': 'dormir'}), 'pular': ('relogio.pular', {'segundos': 8 * 3600})}, 'ouvir.saida pular.entrada')
        out = self.play(AT_BOX, ('apertar', 'watch'), ('avisar', 'dormir'), ('quadros', 3), ('hora', 0), ('vezes', 0), ('avisos', 0), cena=cast('vigilia', properties=self.POINT, dormir=rule))
        self.assertGreater(out[-3], 8)
        self.assertEqual((out[-2], out[-1][-1]), (1, 'A vigília terminou.'))

    def test_watch_stops_for_a_creature_already_in_sight(self):
        out = self.play(AT_BOX, ('seres', [being('vulto', [-3.6, 0, 1.8])]), ('olhar', [-3.6, 1, 1.8]), ('quadros', 5), ('apertar', 'watch'), ('quadros', 90), ('vezes', 0), ('avisos', 0),
                        cena=cast('vigilia', properties=self.POINT))
        self.assertEqual((out[-2], out[-1][-1]), (1, 'Vigília interrompida.'))

    def test_weather_uses_the_hour_where_a_skip_ends(self):
        rule = graph({'ouvir': ('evento.recebido', {'nome': 'dormir'}), 'pular': ('relogio.pular', {'segundos': 26 * 3600})}, 'ouvir.saida pular.entrada')
        cena = cast(clima=ready('clima-por-horario', hora_1=2, hora_2=1, tempo_1='tempestade', tempo_2='chuva'), dormir=rule)
        self.assertEqual(self.play(('quadros', 3), ('ceu', 0), ('avisar', 'dormir'), ('quadros', 3), ('ceu', 0), cena=cena), [2, 2])
        self.assertEqual(self.play(('quadros', 3), ('ceu', 0), cena=cast(clima=ready('clima-por-horario', hora_1=18, hora_2=0))), [0])

    # Relatório, objetivo, lições e dificuldade.

    def test_report_counts_what_was_found(self):
        cena = cast('relatorio', 'desfecho-por-vestigios', objects=CLUES)
        now, _ = self.kept([AT_BOX, COLLECT, AT_PICTURE, COLLECT, ('apertar', 'report'), ('tecla', 'Esc')], ('campo', 'relatorio'), cena)
        self.assertEqual(now, [dict(titulo='Encerrado', texto='Dia 1'), dict(titulo='Provas', texto='2'), dict(titulo='Relatos', texto='0')])
        self.assertEqual(self.play(('apertar', 'report'), ('aberto', 'relatorio'), ('apertar', 'report'), ('aberto', 'relatorio'), cena=cena), [True, True, 'painel', False])

    def test_route_shows_one_objective_at_a_time(self):
        cena = cast('rota-guiada', 'desfecho-por-vestigios', objects=CLUES)
        first, _, second, _, third, _, last = self.play(('quadros', 2), ('campo', 'objetivo'), AT_BOX, COLLECT, ('campo', 'objetivo'), AT_PICTURE, COLLECT,
                                                        ('campo', 'objetivo'), ('avisar', 'pago'), ('campo', 'objetivo'), ('caso', 0), cena=cena)
        self.assertEqual([one['texto'] for one in (first, second, third)], ['Encontre um vestígio.', 'Encontre os outros vestígios.', 'Receba o pagamento.'])
        self.assertNotIn('objetivo', last)

    def test_third_objective_ignores_its_event_before_its_turn(self):
        out = self.play(('quadros', 2), ('avisar', 'pago'), ('campo', 'objetivo'), cena=cast('rota-guiada'))
        self.assertEqual(out[-1]['texto'], 'Encontre um vestígio.')

    def test_route_supports_up_to_six_steps_empty_start_and_skip(self):
        empty = cast(rota=ready('rota-guiada', objetivo_1=''))
        self.assertNotIn('objetivo', self.play(('quadros', 2), ('caso', 0), cena=empty)[0])

        steps = {f'{field}_{n}': value for n in range(1, 7)
                 for field, value in (('objetivo', f'Passo {n}.'), ('tecla', f'T{n}'), ('evento', f'evt_{n}'))}
        cena = cast('salvar-e-carregar', rota=ready('rota-guiada', aviso_pular='Rota pulada.', tempo_aviso=5, **steps))
        out = self.play(
            ('quadros', 2), ('campo', 'objetivo'),
            ('avisar', 'evt_6'), ('campo', 'objetivo'),
            ('avisar', 'evt_1'), ('campo', 'objetivo'),
            ('avisar', 'evt_2'), ('campo', 'objetivo'),
            SAVE,
            ('avisar', 'evt_3'), ('campo', 'objetivo'),
            ('avisar', 'evt_4'), ('campo', 'objetivo'),
            ('avisar', 'evt_5'), ('campo', 'objetivo'),
            ('avisar', 'evt_6'), ('caso', 0),
            cena=cena,
        )
        self.assertEqual([out[i] for i in (0, 1, 2, 3, 5, 6, 7)],
                         [{'texto': 'Passo 1.', 'tecla': 'T1'}, {'texto': 'Passo 1.', 'tecla': 'T1'},
                          {'texto': 'Passo 2.', 'tecla': 'T2'}, {'texto': 'Passo 3.', 'tecla': 'T3'},
                          {'texto': 'Passo 4.', 'tecla': 'T4'}, {'texto': 'Passo 5.', 'tecla': 'T5'},
                          {'texto': 'Passo 6.', 'tecla': 'T6'}])
        self.assertTrue(out[4])
        self.assertNotIn('objetivo', out[-1])

        loaded = self.play(LOAD, ('quadros', 2), ('campo', 'objetivo'), cena=cena)
        self.assertEqual(loaded[1], {'texto': 'Passo 3.', 'tecla': 'T3'})

        skipped = self.play(('quadros', 2), ('avisar', 'evt_1'), ('avisar', 'pular_rota'), ('caso', 0), ('avisos', 0), cena=cena)
        self.assertNotIn('objetivo', skipped[0])
        self.assertEqual(skipped[1][-1], 'Rota pulada.')

    def test_lessons_appear_until_learned_and_only_when_easy(self):
        cena = cast('licoes', 'caderno', objects=CLUES)
        ids = lambda story: [one['id'] for one in story.get('licoes', [])]
        start, after, end = self.play(('quadros', 2), ('caso', 0), AT_BOX, COLLECT, ('caso', 0), ('apertar', 'notebook'), ('quadros', 90), ('caso', 0), cena=cena)[::2]
        self.assertEqual((ids(start), ids(after), ids(end), end['aprendidas']), (['vestigio'], ['caderno'], [], ['caderno', 'vestigio']))
        now, later = self.kept([('quadros', 2), ('avisar', 'desabou'), ('quadros', 600)], ('campo', 'licoes'), cena, after=[('quadros', 700)])
        self.assertEqual(([one['id'] for one in now], [one['id'] for one in later]), (['escombro', 'vestigio'], ['vestigio']))

    def test_difficulty_is_asked_once_and_changes_in_the_guide(self):
        cena = cast('guia-e-dificuldade')
        now, later = self.kept([('quadros', 3)], ('campo', 'dificuldade'), cena, after=[('quadros', 2), ('tecla', '3'), ('apertar', 'guide'), ('tecla', 'Direita'), ('tecla', 'Esc')])
        self.assertEqual((now, later), (1, 3))
        quiet = cast(guia=ready('guia-e-dificuldade', perguntar=False, nivel=0))
        self.assertEqual(self.play(('quadros', 3), ('campo', 'dificuldade'), ('apertar', 'guide'), ('aberto', 'guia'), cena=quiet), [0, True, True])

    # Teclas do projeto.

    def test_changed_key_reaches_the_guide_and_the_pad(self):
        changed = {'notebook': dict(rotulo='Diário', tecla='U', controle='Cima'), 'assobiar': dict(rotulo='Assobiar', tecla='1')}
        rules = dict(assobio=graph({'p': ('acao.pedida', {'acao': 'assobiar'}), 'a': warn('fiu')}, 'p.saida a.entrada'))
        guide, pad, pressed, texts, opened, notebook = self.play(('guia', 0), ('controle', 0), ('apertar', 'assobiar'), ('avisos', 0), ('apertar', 'notebook'), ('aberto', 'caderno'),
                                                                 cena=cast('caderno', 'relatorio', actions=changed, **rules))
        self.assertIn('U Diário', guide)
        self.assertNotIn('N Caderno', guide)
        self.assertIn('F6 Relatório', guide)
        self.assertNotIn('Espingarda', guide)
        self.assertIn('Diário', pad['botoes'])
        self.assertEqual(set(pad['roda']), {'Relatório', 'Assobiar'})
        self.assertEqual((pressed, texts, opened, notebook), (True, ['fiu'], True, True))

    def test_one_of_the_two_hour_keys_can_change(self):
        guide = self.play(('guia', 0), cena=cast('vigilia', actions={'earlier': dict(rotulo='Mais cedo', tecla='U')}))[0]
        self.assertIn('U Mais cedo', guide)
        self.assertIn('] Horário +', guide)
        self.assertNotIn('[ / ]', guide)


if __name__ == '__main__':
    unittest.main()
