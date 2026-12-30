"""Domínio pessoas (src/blueprint/domains/pessoas.cpp) e os blueprints prontos dele, na sala sintética de `targets_probe.cpp`, sem GPU.

Cada `play` é uma execução do jogo. Rodar: `python3 -m unittest test_pessoas`. Compila com a build existente (ver
test_creature.compile_probe).
"""
import copy
import json
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

import blueprint
import library_blueprints
import test_targets
from test_blueprint_machine import graph, warn
from test_creature import ENGINE, compile_probe
from test_ragdoll import MESHOPT
from test_targets import ANA, BOX, DOOR, PICTURE, TABLE, being

IMGUI = 'build/_deps/imgui-src/'
SOURCES = (*(s for s in test_targets.SOURCES if s != 'tests/native/targets_probe.cpp'), 'src/blueprint/domains/pessoas.cpp', 'src/gameplay/clinic.cpp',
           'src/gameplay/player_actions.cpp', *(f'{IMGUI}{name}.cpp' for name in ('imgui', 'imgui_draw', 'imgui_tables', 'imgui_widgets')),
           'src/animation/motion.cpp', 'tests/native/pessoas_probe.cpp')
RUI, REFUGE, YARD = 'A/npc/rui', 'A/object/refugio', 'A/object/patio'
READY = ('ferimento-de-pessoa', 'socorro', 'carregar-e-abrigar', 'saude-do-jogador', 'derrota-e-recuperacao', 'reacao-a-ameaca',
         'rotina-do-dia', 'evacuacao', 'auto-resgate', 'luto-e-desconfianca', 'sair-e-voltar', 'casa-habitavel')
NEAR_ANA = ('ficar', [[-1.5, 0, 1], [-1.5, 1.1, 2.3]])  # De pé diante dela, com ela na mira.
OVER_ANA = ('ficar', [[-1.5, 0, 1], [-1.5, .2, 2.3]])   # O mesmo, com ela no chão.
HOUR = 3600


def ready(name, **changes):
    """Grafo do pronto, com os ajustes de `changes`."""
    made = json.loads((ENGINE / f'blueprints/{name}.json').read_text(encoding='utf-8'))['graph']
    for key, value in changes.items():
        made['variables'][key]['valor'] = value
    return made


def cast(*names, properties=None, rests=None, npc_graph=None, npc_refs=None, treatments=None, **made):
    """Ana e Rui na sala, um refúgio e um pátio, com os prontos `names` e as regras `made` ({nome: grafo ou (grafo, refs)})."""
    made = {name: ready(name) for name in names} | made
    result = test_targets.scene({f'A/regra/{key}': value if isinstance(value, tuple) else (value, {}) for key, value in made.items()})
    result = copy.deepcopy(result)
    rui = dict(name='Rui', position=[-3.5, 0, .2], yaw=90, height=1.7, radius=.25, model='mara')
    result['entities'][RUI] = dict(rui, kind='npc')
    result['studio']['npcs'][RUI] = rui
    for name, at in ((REFUGE, [-.8, 0, -2.4]), (YARD, [-4.4, 0, 0])):
        result['entities'][name] = dict(kind='object', name=name.rpartition('/')[2], position=at, yaw=0)
    if npc_graph:
        result['studio']['graphs']['dela'] = npc_graph
        result['studio']['bindings'][ANA] = dict(graph='dela', refs=npc_refs or {})
    if properties:
        result['studio']['properties'] = properties
    if rests:
        result['rests'] = rests
    if treatments:
        result['studio']['treatments'] = treatments
    return result


class People(test_targets.Bench):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.folder = Path(folder.name)
        cls.probe = compile_probe(cls.folder / 'agora', SOURCES, ('-iquote', ENGINE / 'src'), libraries=(MESHOPT,))

    def setUp(self):
        self.file = self.folder / 'livre.json'
        self.file.unlink(missing_ok=True)

    def kept(self, before, look, cena, after=()):
        """O que `look` diz depois de `before`, de carregar noutra execução e de `after`, igual ao de quem não fechou."""
        done = self.play(*before, ('salvar', str(self.file)), look, ('partida', 0), *after, look, ('falha', 0), cena=cena)
        again = self.play(('carregar', str(self.file)), look, ('partida', 0), *after, look, ('falha', 0), cena=cena)
        saved = len(self.play(*before, cena=cena))
        self.assertEqual((done[saved], again[0], done[-1], again[-1]), ('', '', '', ''))
        self.assertEqual(again[1], done[saved + 1])
        self.assertEqual(again[2]['mundo'].get('pessoas'), done[saved + 2]['mundo'].get('pessoas'))
        self.assertEqual(again[-2], done[-2])
        return done[saved + 1], done[-2]

    # Corpo dos NPCs.

    def test_any_npc_has_a_body_that_worsens_by_the_clock(self):
        cena = cast('ferimento-de-pessoa')
        hit = ('avisar', ['golpe_na_pessoa', ANA])
        out = self.play(('pessoa', ANA), hit, ('pessoa', ANA), hit, ('pessoa', ANA), ('relogio', HOUR - 60), ('pessoa', ANA),
                        ('relogio', 60), ('pessoa', ANA), ('pessoa', RUI), ('avisos', 0), ('falha', 0), cena=cena)
        self.assertEqual([one['estado'] for one in out[:6]], ['saudavel', 'ferida', 'critica', 'critica', 'morta', 'saudavel'])
        self.assertEqual([one['anda'] for one in out[:5]], [True, True, False, False, False])
        self.assertEqual(out[6:], [['Ana está em estado crítico.', 'Ana morreu.'], ''])

    def test_the_injured_and_the_rescued_recover_on_their_own_time(self):
        cena = cast(ferimento=ready('ferimento-de-pessoa', tempo_ferida=600, tempo_estavel=900))
        out = self.play(('avisar', ['golpe_na_pessoa', ANA]), ('mudar', [RUI, 'critica', 'queda']), ('mudar', [RUI, 'estavel', '']),
                        ('relogio', 700), ('pessoa', ANA), ('pessoa', RUI), ('relogio', 300), ('pessoa', RUI), cena=cena)
        self.assertEqual([(one['estado'], one['anda']) for one in out], [('saudavel', True), ('estavel', False), ('saudavel', True)])

    def test_state_comes_back_in_the_middle_of_the_deadline(self):
        cena = cast('ferimento-de-pessoa')
        hit = ('avisar', ['golpe_na_pessoa', ANA])
        now, later = self.kept([hit, hit, ('relogio', 3000)], ('pessoa', ANA), cena, after=[('relogio', 700)])
        self.assertEqual((now['estado'], now['causa'], later['estado']), ('critica', 'golpe', 'morta'))

    def test_who_cannot_walk_stays_even_if_another_rule_calls(self):
        walk = graph({'pedida': ('acao.pedida', {'acao': 'evacuate'}), 'ir': ('npc.andar', {'npc': 'quem', 'destino': 'onde'})},
                     'pedida.saida ir.entrada', parameters=dict(quem='npc', onde='lugar'))
        cena = cast(chamar=(walk, dict(quem=ANA, onde=YARD)))
        out = self.play(('mudar', [ANA, 'critica', 'queda']), ('apertar', 'evacuate'), ('quadros', 120), ('pessoa', ANA),
                        ('mudar', [ANA, 'saudavel', '']), ('apertar', 'evacuate'), ('quadros', 120), ('pessoa', ANA), cena=cena)
        self.near(out[1]['pes'], [-1.5, 0, 2.3], .05)
        self.assertFalse(out[1]['andando'])
        self.assertLess(out[3]['pes'][0], -2)

    def test_a_target_that_is_not_a_person_stops_the_rule(self):
        change = graph({'inicio': ('evento.inicio', {}), 'mudar': ('pessoa.mudar', {'pessoa': 'alvo', 'estado': 'ferida'})},
                       'inicio.saida mudar.entrada', parameters=dict(alvo='alvo'))
        cena = cast(errada=(change, dict(alvo=BOX)))
        self.assertIn('pessoa.mudar: o alvo não é um NPC', self.play(('quadros', 2), ('falha', 0), cena=cena)[0])

    # Socorro.

    def rescued(self, frames, **changes):
        cena = cast(socorro=ready('socorro', **changes))
        return self.play(('soterrar', [ANA, True]), OVER_ANA, ('dica', 0), ('apertar', 'rescue'), ('quadros', frames), ('pessoa', ANA),
                         ('avisos', 0), ('falha', 0), cena=cena)

    def test_healthy_person_leaves_the_key_to_the_house(self):
        self.assertEqual(self.play(NEAR_ANA, ('apertar', 'rescue'), ('dica', 0), cena=cast('socorro')), [False, ''])

    # Carregar e acomodar.

    def test_carried_person_is_laid_on_the_floor_or_on_a_bed(self):
        cena = cast('carregar-e-abrigar', rests={BOX: [-3, .5, 1, 90, True]})
        down = [('mudar', [ANA, 'critica', 'queda']), OVER_ANA, ('apertar', 'carry'), ('quadros', 2)]
        carried, floor = self.kept(down, ('pessoa', ANA), cena, after=[('ficar', [[-3, 0, -.5], [-1.6, 0, -1]]), ('apertar', 'settle'), ('quadros', 3)])
        self.assertTrue(carried['no_ombro'])
        self.assertFalse(floor['no_ombro'])
        self.near(floor['lugar'][:2], [-1.6, .25], .35)
        bed = [('ficar', [[-3, 0, -.5], [-3, .9, .7]]), ('apertar', 'settle'), ('quadros', 3)]
        before, after = self.kept([*down, *bed], ('pessoa', ANA), cena, after=[('quadros', 30)])
        self.assertFalse(before['no_ombro'])
        self.near([after['lugar'][0], after['lugar'][2]], [-3, 1], .05)
        # A cama já tem alguém: o segundo não cabe nela.
        out = self.play(*down, *bed, ('mudar', [RUI, 'critica', 'queda']), ('pegar', RUI), ('acomodar', BOX), ('pessoa', RUI), cena=cena)
        self.assertEqual((out[-3], out[-2], out[-1]['no_ombro']), (True, False, True))

    def test_shelter_receives_and_who_walks_is_not_carried(self):
        cena = cast('carregar-e-abrigar', properties={REFUGE: {'abrigo': 1}})
        self.assertEqual(self.play(NEAR_ANA, ('apertar', 'carry'), ('apertar', 'settle'), cena=cena), [False, False])
        down = [('mudar', [ANA, 'critica', 'queda']), OVER_ANA, ('apertar', 'carry'), ('dica', 0)]
        out = self.play(*down, ('ficar', [[-3.6, 0, -.6], [-3.6, 1.6, 0]]), ('apertar', 'shelter'), ('avisos', 0), ('pessoa', ANA),
                        ('ficar', [[-1.2, 0, -1.6], [-1, 0, 0]]), ('apertar', 'shelter'), ('quadros', 2), ('pessoa', ANA), ('dica', 0), cena=cena)
        self.assertEqual(out[1:4], ['[G] Acomodar onde mira', True, ['Nenhum abrigo por perto.']])
        self.assertEqual((out[4]['no_ombro'], out[6]['no_ombro'], out[7]), (True, False, ''))
        self.near([out[6]['lugar'][0], out[6]['lugar'][2]], [-.8, -2.4], .5)

    # Sentidos.

    def test_who_sees_a_threat_runs_to_the_shelter_away_from_it(self):
        cena = cast('reacao-a-ameaca', properties={REFUGE: {'abrigo': 1}, YARD: {'abrigo': 1}})
        bug = [being('vulto', [-.8, 0, -.4])]
        out = self.play(('olho', [-4.5, 1.6, -2.5]), ('quadros', 60), ('pessoa', RUI), ('seres', bug), ('quadros', 40), ('pessoa', RUI), ('quadros', 180),
                        ('pessoa', RUI), ('seres', []), ('quadros', 1300), ('pessoa', RUI), ('falha', 0), cena=cena)
        calm, running, there, after, failure = out
        self.assertEqual((calm['andando'], running['humor'], running['andando'], after['humor'], failure), (False, 'Medo', True, 'Neutro', ''))
        self.near([there['pes'][0], there['pes'][2]], [-4.4, 0], .3)

    def test_who_was_already_in_sight_becomes_a_threat(self):
        turn = graph({'pedida': ('acao.pedida', {'acao': 'evacuate'}), 'eu': ('jogador.quem', {}),
                      'virar': ('alvo.gravar', {'nome': 'ameaca', 'valor': 1})}, 'pedida.saida virar.entrada', 'eu.jogador virar.alvo')
        cena = cast('reacao-a-ameaca', 'luto-e-desconfianca', virar=turn, properties={YARD: {'abrigo': 1}})
        out = self.play(('ficar', [[-.8, 0, .2], [-3.5, 1.2, .2]]), ('quadros', 60), ('pessoa', RUI), ('apertar', 'evacuate'), ('quadros', 60), ('pessoa', RUI), cena=cena)
        self.assertEqual((out[0]['humor'], out[2]['humor']), ('', 'Medo'))

    def test_a_noise_turns_only_who_hears_it(self):
        cena = cast('reacao-a-ameaca')
        out = self.play(('mover', ['jogador', [3, 0, -2]]), ('quadros', 2), ('pessoa', RUI), ('ruido', ['jogador', [-3.5, 0, 2], .05]),
                        ('pessoa', RUI), ('ruido', ['jogador', [-3.5, 0, 2], .8]), ('pessoa', RUI), ('falha', 0), cena=cena)
        self.assertEqual(out[1]['giro'], out[2]['giro'])
        self.assertNotEqual(out[2]['giro'], out[3]['giro'])
        self.assertEqual(out[4], '')

    def test_noise_is_not_another_discovery_after_reopening(self):
        heard = graph({'ouve': ('npc.percebeu', {'sentido': 'audicao'}), 'conta': warn('Ouvi.')},
                      'ouve.saida conta.entrada')
        cena = cast(escuta=heard)
        noise = ('ruido', ['jogador', [-3.5, 0, 2], .8])
        notices, saved = self.play(noise, ('avisos', 0), ('salvar', str(self.file)), cena=cena)
        self.assertTrue(notices)
        self.assertEqual(saved, '')
        loaded, first, repeated, later = self.play(('carregar', str(self.file)), ('avisos', 0), noise, ('avisos', 0),
                                                  ('quadros', 1300), noise, ('avisos', 0), cena=cena)
        self.assertEqual(loaded, '')
        self.assertEqual(repeated, first)
        self.assertEqual(later, [*first, *notices])

    def test_personal_space_opens_the_way(self):
        out = self.play(('mover', ['jogador', [-1.5, 0, 1.7]]), ('quadros', 90), ('pessoa', ANA),
                        cena=cast('socorro', properties={ANA: {'espaco': 1.1}}))
        x, _, z = out[1]['pes']
        self.assertGreater(((x + 1.5) ** 2 + (z - 1.7) ** 2) ** .5, 1.)
        still = self.play(('mover', ['jogador', [-1.5, 0, 1.7]]), ('quadros', 90), ('pessoa', ANA), cena=cast('socorro'))[1]
        self.near(still['pes'], [-1.5, 0, 2.3])

    def test_grief_after_a_death_in_sight(self):
        cena = cast(luto=ready('luto-e-desconfianca', choque=600))
        out = self.play(('mover', [ANA, [-3.5, 0, 1.6]]), ('mudar', [RUI, 'morta', 'tiro']), ('quadros', 60), ('pessoa', ANA),
                        ('propriedade', [ANA, 'luto']), ('propriedade', [ANA, 'desconfianca']), ('propriedade', [RUI, 'luto']),
                        ('relogio', 700), ('pessoa', ANA), ('falha', 0), cena=cena)
        self.assertEqual((out[1]['pose'], out[1]['humor'], out[5]['pose'], out[6]), ('Choque', 'Dor', 'Em pé', ''))
        self.assertEqual(out[2:5], [1, 1, 0])

    def test_grief_waits_until_the_body_is_found(self):
        cena = cast('luto-e-desconfianca')
        out = self.play(('mover', [ANA, [3, 0, -2]]), ('quadros', 2), ('mudar', [RUI, 'morta', 'queda']), ('quadros', 60), ('propriedade', [ANA, 'luto']),
                        ('mover', [ANA, [-3.5, 0, 1.6]]), ('quadros', 60), ('propriedade', [ANA, 'luto']), ('falha', 0), cena=cena)
        self.assertEqual((out[1], out[3], out[4]), (0, 1, ''))

    # Rotina e evacuação.

    def test_routine_follows_the_clock_and_poses_on_arrival(self):
        refs = dict(pessoa=ANA, lugar_manha=REFUGE, lugar_tarde=YARD, lugar_noite=ANA)
        cena = cast(npc_graph=ready('rotina-do-dia'), npc_refs=refs)
        out = self.play(('quadros', 2), ('relogio', 7 * HOUR), ('quadros', 420), ('pessoa', ANA), ('relogio', 6 * HOUR), ('quadros', 600), ('pessoa', ANA),
                        ('falha', 0), cena=cena)
        self.near([out[0]['pes'][0], out[0]['pes'][2]], [-.8, -2.4], .3)
        self.near([out[1]['pes'][0], out[1]['pes'][2]], [-4.4, 0], .3)
        self.assertEqual((out[0]['pose'], out[1]['pose'], out[2]), ('Em pé', 'Sentado', ''))

    def test_evacuation_sends_each_one_to_a_point(self):
        cena = cast('evacuacao', properties={REFUGE: {'reuniao': 1}, YARD: {'reuniao': 1}})
        away = ('ficar', [[-2.2, 0, -.4], [0, 1.6, 0]])
        out = self.play(NEAR_ANA, ('apertar', 'evacuate'), away, ('quadros', 420), ('pessoa', ANA), ('pessoa', RUI), ('falha', 0), cena=cena)
        self.assertEqual((out[0], out[-1]), (True, ''))
        ends = sorted([one['pes'][0] for one in out[1:3]])
        self.near(ends, [-4.4, -.8], .3)

    def test_asking_again_calls_the_evacuation_off_and_frees_the_points(self):
        cena = cast('evacuacao', properties={REFUGE: {'reuniao': 1}, YARD: {'reuniao': 1}})
        ask = ('apertar', 'evacuate')
        out = self.play(NEAR_ANA, ask, ('quadros', 20), ask, ('quadros', 5), ('pessoa', RUI), ('quadros', 90), ('pessoa', RUI),
                        ask, ('quadros', 420), ('pessoa', RUI), ('falha', 0), cena=cena)
        self.assertEqual((out[:2], out[-1]), ([True, True], ''))
        self.near(out[2]['pes'], out[3]['pes'], .05)
        self.assertGreater(abs(out[3]['pes'][0] - out[5]['pes'][0]), .5)

    # Saúde do jogador.

    def test_wounds_slow_the_player_and_the_load_stops_the_run(self):
        run = [('ficar', [[-4.6, 0, -1.2], [0, 1.6, -1.2]]), ('andar', 40)]
        whole = self.play(*run, cena=cast('saude-do-jogador'))[0]
        self.assertLess(self.play(('ferir', [10, 3, 0]), ('ferir', [10, 3, 0]), *run, cena=cast('saude-do-jogador'))[0], whole + .001)
        load = [('mudar', [ANA, 'critica', 'queda']), ('pegar', ANA)]
        self.assertLess(self.play(*load, *run, cena=cast('carregar-e-abrigar'))[1], whole * .6)

    def test_running_only_tires_where_some_rule_uses_health(self):
        run = (('andar', 60), ('saude', 0))
        self.assertEqual(self.play(*run, cena=cast('evacuacao'))[1]['folego'], 1)
        self.assertLess(self.play(*run, cena=cast('saude-do-jogador'))[1]['folego'], 1)

    def test_buried_player_digs_out_in_parts(self):
        cena = cast(soterrado=ready('auto-resgate', tempo=4))
        fall = [('ficar', [[-3, 0, 0], [0, 1.6, 0]]), ('avisar', ['desabou', [-3, 0, .8]])]
        dig = [('apertar', 'rescue'), ('quadros', 130), ('soltar', 0)]
        now, later = self.kept([*fall, *dig], ('saude', 0), cena, after=[('quadros', 30), ('apertar', 'rescue'), ('quadros', 220)])
        self.assertEqual((now['preso'], later['preso']), (True, False))
        out = self.play(*fall, ('andar', 60), ('saude', 0), ('avisar', ['desabou', [4, 0, 0]]), cena=cena)
        self.assertEqual((out[0], out[1]['preso']), (0, True))
        self.assertFalse(self.play(fall[0], ('avisar', ['desabou', [4, 0, 0]]), ('saude', 0), cena=cena)[0]['preso'])

    # Partida salva e biblioteca.

    def test_a_broken_file_is_refused_and_nothing_changes(self):
        cena = cast('ferimento-de-pessoa')
        self.play(('mudar', [ANA, 'critica', 'queda']), ('salvar', str(self.file)), cena=cena)
        whole = json.loads(self.file.read_text(encoding='utf-8'))
        people = whole['mundo']['pessoas']['gente']

        def gone(saved):
            saved['A/npc/ninguem'] = saved.pop(ANA)
        for cause, change in (('não existe mais neste lugar', gone), ('a parte "pessoas" do arquivo está errada', lambda s: s[ANA].update(estado='dormindo')),
                              ('a parte "pessoas" do arquivo está errada', lambda s: s[ANA].update(lugar=[0, 'alto', 0]))):
            with self.subTest(cause):
                broken = copy.deepcopy(whole)
                change(broken['mundo']['pessoas']['gente'])
                self.file.write_text(json.dumps(broken), encoding='utf-8')
                before, answer, after = self.play(('quadros', 2), ('partida', 0), ('carregar', str(self.file)), ('partida', 0), cena=cena)
                self.assertIn(cause, answer)
                self.assertEqual(after, before)
        self.assertEqual(list(people), [ANA])

    def test_a_scene_nobody_touched_saves_nothing(self):
        out = self.play(('quadros', 30), ('partida', 0), cena=cast('socorro', 'reacao-a-ameaca', 'saude-do-jogador'))
        self.assertNotIn('pessoas', out[0]['mundo'])

    def test_loading_from_before_anyone_was_touched_undoes_everything(self):
        file = str(self.file)
        out = self.play(('quadros', 2), ('salvar', file), ('mudar', [ANA, 'critica', 'queda']), ('ferir', [40, 2, 1]), ('quadros', 5), ('carregar', file), ('quadros', 2),
                        ('pessoa', ANA), ('partida', 0), cena=cast('ferimento-de-pessoa', 'saude-do-jogador'))
        self.assertEqual(out[1], '')
        self.assertEqual(out[-2]['estado'], 'saudavel')
        self.assertNotIn('pessoas', out[-1]['mundo'])

    def test_every_ready_blueprint_enters_a_project(self):
        entities = {ANA: dict(kind='npc'), 'A/regra/uma': dict(kind='regra'), YARD: dict(kind='object')}
        for name in READY:
            with self.subTest(name):
                entry = library_blueprints.load(name)
                d = dict(graphs={}, bindings={}, npcs={})
                refs = {key: ANA if kind == 'npc' else YARD for key, kind in entry['graph']['parameters'].items()}
                library_blueprints.insert(d, entities, name, ANA if entry['dono'] == 'npc' else 'A/regra/uma', refs, {})
                blueprint.validate(d, entities)


if __name__ == '__main__':
    unittest.main()
