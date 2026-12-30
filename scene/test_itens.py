"""Itens, aparelhos, sons e golpe sem ocorrência (src/blueprint/domains/itens.cpp e som.cpp), e os prontos de engine/blueprints que os
usam, na sala sintética de `targets_probe.cpp`, sem GPU nem som.

Cada `play` é uma execução do jogo: salvar numa e carregar noutra é fechar e abrir. O que aparece na tela só se confere no
jogo. Rodar: `python3 -m unittest test_itens`.
"""
import json
import math
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import project
import test_targets
from test_blueprint_machine import graph
from test_creature import ENGINE, compile_probe
from test_panel import IMGUI
from test_ragdoll import MESHOPT
from test_targets import ANA, BOX, PICTURE, scene

SOURCES = tuple({'tests/native/blueprint_probe_park.cpp': 'src/blueprint/nodes/energia.cpp', 'tests/native/targets_probe.cpp': 'tests/native/itens_probe.cpp'}.get(s, s)
                for s in test_targets.SOURCES) + (
    'src/blueprint/domains/itens.cpp', 'src/blueprint/domains/som.cpp', 'src/gameplay/devices.cpp', 'src/gameplay/devices_camera.cpp', 'src/actors/creature.cpp',
    'src/gameplay/player_actions.cpp', 'src/animation/motion.cpp',
    *(IMGUI + f'imgui{part}.cpp' for part in ('', '_draw', '_tables', '_widgets')))
RIGHT, DOWN, ESCAPE, ONE, TWO, FOUR, FIVE = 79, 81, 41, 30, 31, 33, 34  # Teclas, pelo número da SDL.
ANVIL = {'bigorna': dict(nome='Bigorna', modelo='kit_amostras', maximo=3)}


def told_hits():
    """Regra que avisa cada coisa atingida: o nome com os projéteis e, depois, a parte."""
    warn = ('tela.avisar', {'segundos': 1})
    return graph({'a': ('golpe.acertou', {}), 'n': ('alvo.nome', {}), 't': ('valor.texto', {'modelo': '{a} com {n}'}), 'v': warn, 'p': warn},
                 'a.saida v.entrada', 'a.alvo n.alvo', 'n.nome t.a', 'a.projeteis t.n', 't.texto v.texto', 'v.saida p.entrada', 'a.parte p.texto')


def ready(*names, device='tv', refs=None, values=None, items=None, properties=None, rules=None):
    """Cena com os prontos `names`, cada um numa regra de mesmo nome. `values`: ajustes por pronto."""
    entries = {name: json.loads((ENGINE / f'blueprints/{name}.json').read_text(encoding='utf-8')) for name in names}
    out = scene({**{f'A/regra/{name}': (one['graph'], refs or {}) for name, one in entries.items()}, **(rules or {})})
    for name in names:
        binding = out['studio']['bindings'][f'A/regra/{name}']
        binding['refs'] = {key: value for key, value in (refs or {}).items() if key in entries[name]['graph']['parameters']}
        binding['values'] = (values or {}).get(name, {})
    out['devices'][0]['kind'] = device
    out['studio']['items'] = {key: item for one in entries.values() for key, item in one['dados'].get('items', {}).items()} | (items or {})
    out['studio']['properties'] = properties or {}
    return out


class ItemsBench(test_targets.Bench):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.probe = compile_probe(Path(folder.name) / 'agora', SOURCES, ('-iquote', ENGINE / 'src'), libraries=(MESHOPT,))

    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.file = str(Path(folder.name) / 'livre.json')

    def run_probe(self, steps, cena=None, **options):
        return super().run_probe(steps, cena or ready(items=ANVIL), **options)

    def both(self, before, after, **options):
        """Respostas de `after` sem parar, que precisam ser as de quem salva, fecha, abre e segue."""
        self.assertEqual(self.play(*before, ('salvar', self.file), **options)[-1], '')
        opened, *again = self.play(('carregar', self.file), *after, **options)
        self.assertEqual(opened, '')
        straight = self.play(*before, ('avisos', 0), ('sons', 0), *after, **options)[-len(again):]
        self.assertEqual(again, straight)
        return again


def look(at, feet=(-2, 0)):
    return ('ir', [[feet[0], 0, feet[1]], list(at)])


def watch(**more):
    return dict(grupo='npc', alcance=5, intervalo=1, angulo=360, movimento=0) | more


class Items(ItemsBench):
    def counts(self, *steps, **options):
        return self.play(*steps, ('itens', 0), **options)[-1]

    def test_item_of_the_project_respects_its_limit_and_never_vanishes_between_places(self):
        out = self.play(('dar', ['bigorna', 'mao', 4]), ('dar', ['bigorna', 'mao', 3]), ('dar', ['bigorna', 'mao', 1]),
                        ('passar', ['bigorna', 'mao', 'deposito', 4]), ('passar', ['bigorna', 'mao', 'deposito', 2]),
                        ('dar', ['bigorna', 'mao', -2]), ('dar', ['bigorna', 'deposito', 2]),
                        ('passar', ['bigorna', 'deposito', 'mao', 3]), ('itens', 0))
        self.assertEqual(out[:-1], [False, True, False, False, True, False, True, False])
        self.assertEqual(out[-1]['quantos']['bigorna'], {'mao': 1, 'deposito': 4})

    def test_player_carries_only_what_he_knows_how_to(self):
        self.assertEqual(self.play(('dar', ['camera', 'mao', 1]), ('dar', ['camera', 'deposito', 1]), ('dar', ['bigorna', 'mao', 1]),
                                   ('passar', ['camera', 'deposito', 'mao', 1]), leva=['sensor']), [False, False, True, False])

    def test_placing_takes_from_the_hand_and_collecting_gives_back(self):
        full = [('dar', ['bigorna', 'mao', 1]), ('empunhar', 'bigorna'), ('colocar', ['bigorna', [-3, 0, -.5], [0, 1, 0]])]
        done = self.counts(*full)
        self.assertEqual((done['empunhado'], done['quantos'].get('bigorna')), ('', None))
        (placed, one), = done['colocados'].items()
        self.assertLess(abs(one['lugar'][0] + 3) + abs(one['lugar'][2] + .5), .1)
        self.assertEqual(self.counts(*full, ('recolher', placed)), done | {'quantos': done['quantos'] | {'bigorna': {'mao': 1}}, 'colocados': {}})
        out = self.play(*full, ('colocar', ['bigorna', [0, 0, 0], [0, 1, 0]]), ('dar', ['bigorna', 'mao', 3]), ('recolher', placed),
                        ('grupo', 'item:bigorna'))
        self.assertEqual(out[-4:], ['', True, False, [placed]])

    def seen(self, how, *steps):
        """O que a bigorna, em (-1, -1), registrou de Ana, a 3,3 m, enquanto os passos corriam."""
        out = self.play(('dar', ['bigorna', 'mao', 1]), ('olhar', [-2, 1.6, 9]), ('colocar', ['bigorna', [-1, 0, -1], [0, 1, 0]]),
                        ('vigiar', ['colocado/1', how]), *steps, ('sinais', 0), ouvir=True)[-1]
        self.assertEqual({(one['aparelho'], one['quem'], one['item']) for one in out} - {('colocado/1', ANA, 'bigorna')}, set())
        return out

    def test_watching_registers_who_moves_once_per_interval(self):
        walk = ('andar', [ANA, [-1.6, 0, .3], 2.5])
        self.assertEqual(self.seen(watch(movimento=.3), ('quadros', 90)), [])
        moving = self.seen(watch(movimento=.3), ('quadros', 30), walk, ('quadros', 90))
        self.assertEqual(len(moving), 3)
        for one, other in zip(moving, moving[1:]):
            self.assertAlmostEqual(other['quando'] - one['quando'], 1, delta=.15)
        self.assertEqual(self.seen(watch(movimento=1.5), walk), [])

    def test_watching_needs_reach_angle_and_a_clear_view(self):
        wait = ('quadros', 30)
        self.assertEqual(len(self.seen(watch(), wait)), 1)
        self.assertEqual(self.seen(watch(alcance=2), wait), [])
        self.assertEqual(self.seen(watch(alcance=0), wait), [])
        self.assertEqual(len(self.seen(watch(angulo=100), wait)), 1)
        self.assertEqual(self.seen(watch(angulo=100), ('mover', [ANA, [-1, 0, -2.6]]), wait), [])
        self.assertEqual(self.seen(watch(alcance=9), ('mover', [ANA, [2, 0, -1]]), wait), [])

    def test_all_comes_back_and_the_watch_goes_on(self):
        before = [('dar', ['bigorna', 'mao', 3]), ('dar', ['bigorna', 'arma', 2]), ('empunhar', 'bigorna'),
                  ('colocar', ['bigorna', [-1, 0, -1], [0, 1, 0]]), ('colocar', ['bigorna', [-.1, 1.2, -1], [-1, 0, 0]]),
                  ('vigiar', ['colocado/1', watch(intervalo=5)]), ('quadros', 60), ('sinais', 0)]
        self.assertEqual(len(self.play(*before, ouvir=True)[-1]), 1)
        now, early, late, new = self.both(before, [('itens', 0), ('quadros', 220), ('contar', 0), ('quadros', 40), ('contar', 0),
                                                   ('colocar', ['bigorna', [-1, 0, 1], [0, 1, 0]])], ouvir=True)
        self.assertEqual((now['empunhado'], now['quantos']['bigorna']), ('bigorna', {'mao': 1, 'arma': 2}))
        self.assertEqual(sorted(now['colocados']), ['colocado/1', 'colocado/2'])
        self.assertEqual((early, late, new), (0, 1, 'colocado/3'))

    def test_file_without_the_part_goes_back_to_the_start(self):
        first = self.counts()
        self.play(('salvar', self.file))
        document = json.loads(Path(self.file).read_text(encoding='utf-8'))
        document['mundo'].pop('itens', None)
        Path(self.file).write_text(json.dumps(document), encoding='utf-8')
        self.assertEqual(self.counts(('dar', ['bigorna', 'mao', 2]), ('empunhar', 'bigorna'),
                                     ('colocar', ['bigorna', [0, 0, 0], [0, 1, 0]]), ('carregar', self.file)), first)

    def test_broken_file_is_refused_and_nothing_changes(self):
        start = [('dar', ['bigorna', 'mao', 1]), ('empunhar', 'bigorna'), ('colocar', ['bigorna', [-1, 0, -1], [0, 1, 0]]),
                 ('dar', ['bigorna', 'mao', 2])]
        self.play(*start, ('salvar', self.file))
        whole = json.loads(Path(self.file).read_text(encoding='utf-8'))
        wrong = 'a parte "itens" do arquivo está errada'
        for change, cause in (
                ({'itens': {'vaso': {'mao': 1}}}, 'o item "vaso" não existe mais neste jogo'),
                ({'itens': {'bigorna': {'mao': -1}}}, wrong), ({'itens': {'bigorna': {'mao': 1.5}}}, wrong),
                ({'equipado': 'camera'}, wrong), ({'colocados': [{'item': 'bigorna'}]}, wrong), ({'proximo': 0}, wrong),
                ({'colocados': whole['mundo']['itens']['colocados'] * 2}, wrong),
                ({'colocados': [whole['mundo']['itens']['colocados'][0] | {'frente': [0, 1, 0]}]}, wrong), ({'destaques': [1]}, wrong)):
            with self.subTest(change):
                document = whole | {'mundo': whole['mundo'] | {'itens': whole['mundo']['itens'] | change}}
                Path(self.file).write_text(json.dumps(document), encoding='utf-8')
                before, answer, after = self.play(*start, ('itens', 0), ('carregar', self.file), ('itens', 0))[-3:]
                self.assertEqual(answer, f'Sessão salva recusada: {cause}. A partida atual foi mantida.')
                self.assertEqual(after, before)

    def struck(self, at, *before, feet=(-1.5, .6), **blow):
        return self.play(*before, look(at, feet), ('golpe', dict(alcance=9, projeteis=9, abertura=.02) | blow), ('sinais', 0),
                         ouvir=True)[-1]

    def test_blow_tells_who_was_hit_where_and_with_how_many(self):
        (hit,) = self.struck([-1.5, 1.2, 2.3])
        self.assertEqual((hit['alvo'], hit['parte'], hit['projeteis']), (ANA, 'Tronco', 9))
        self.assertAlmostEqual(hit['ponto'][2], 2.05, delta=.03)
        for height, part in ((1.6, 'Cabeça'), (.05, 'Canela')):
            with self.subTest(part):
                self.assertIn(part, self.struck([-1.5, height, 2.3], projeteis=1)[0]['parte'])
        spread = self.struck([-1.5, 1.2, 2.3], abertura=.4)
        # Os que erram a pessoa não golpeiam também a parede.
        self.assertEqual([one['alvo'] for one in spread], [ANA])
        self.assertIn(spread[0]['projeteis'], range(1, 9))

    def test_blow_stops_at_the_wall_and_at_its_reach(self):
        (hit,) = self.struck([2, 1.2, 0], ('mover', [ANA, [2, 0, 0]]), feet=(-2, 0))
        self.assertEqual((hit['alvo'], hit['parte'], hit['projeteis']), (hit['ponto'], '', 9))
        self.assertAlmostEqual(hit['ponto'][0], -.085, delta=.002)  # 1,5 cm para dentro da parede.
        self.assertEqual(self.struck([-1.5, 1.2, 2.3], alcance=1), [])

    def test_empty_scene_costs_no_memory(self):
        cena = scene()
        cena['devices'] = []
        self.assertEqual(self.play(('quadros', 5), ('alocacoes', 600), cena=cena), [0])

    def test_device_without_power_is_off_and_comes_back_with_it(self):
        out = self.play(('energia', False), ('aparelho', BOX), ('energia', True), ('ligar', [BOX, True]), ('aparelho', BOX),
                        ('energia', False), ('aparelho', BOX), cena=ready(device='amplificador'))
        self.assertEqual([(one['ligado'], one['energia']) for one in out], [(False, False), (True, True), (False, False)])


class Ready(ItemsBench):
    """Um teste por pronto: a tecla, o que muda, a partida salva no meio e a recusa."""

    def hand(self, *steps, **options):
        return {key: one.get('mao') for key, one in self.play(*steps, ('itens', 0), **options)[-1]['quantos'].items()}

    def test_bag_and_depot(self):
        options = dict(cena=ready('inventario-e-deposito', properties={BOX: {'deposito': 1}}, values={'inventario-e-deposito': {'alcance': 2.5}}))
        # A lista começa no que o jogador traz e segue a ordem dos itens: câmera, sensor...
        take = [('apertar', 'inventory'), ('painel', 0), ('tecla', DOWN), ('tecla', RIGHT), ('tecla', ESCAPE), ('painel', 0), ('itens', 0)]
        first = self.play(('quadros', 2), *take, **options)
        self.assertEqual((first[0], first[1], first[5]), ('regra', 'inventario', ''))
        self.assertEqual(first[-1]['quantos']['camera'], {'mao': 1, 'deposito': 1})
        again = self.both([('quadros', 2), *take], take, **options)
        self.assertEqual(again[-1]['quantos']['camera'], {'mao': 2})
        self.assertEqual(self.play(('quadros', 2), ('mover', ['jogador', [3, 0, 0]]), *take, **options)[-1]['quantos']['camera'],
                         {'deposito': 2})

    def test_unseen_item_stays_where_it_was_put(self):
        cena = ready(items={'sino': dict(nome='Sino', visivel=False)})
        put = [('dar', ['sino', 'mao', 1]), ('colocar', ['sino', [-3, 0, -.5], [0, 1, 0]])]
        (one,) = self.both(put, [('itens', 0)], cena=cena)
        self.near(one['colocados'].popitem()[1]['lugar'], [-3, -.02, -.5], .001)  # Os pés da caixa de 20 cm; o meio dela fica a 8 cm do piso.

    GUN = {'arma-de-fogo': dict(capacidade=6, municao_inicial=8)}

    def test_animated_gun_rejects_actions_until_the_gesture_ends(self):
        package = project.BUILD / 'elenco.vig'
        if not package.is_file():
            self.skipTest('elenco do projeto não preparado')
        options = dict(cena=ready('arma-de-fogo', values={'arma-de-fogo': {
            'capacidade': 3, 'municao_na_arma': 3, 'municao_inicial': 8, 'recarga': 0.2,
            'som_tiro': 'tiro',
        }}), elenco=str(package), primeira=True, leva=['espingarda'])
        (clips,) = self.play(('clipes-arma', 0), **options)
        recoil, pump, reload = clips
        self.assertGreater(recoil, 0)
        self.assertGreater(pump, 0)
        self.assertGreater(reload, 0.3)
        middle = math.floor((recoil + pump / 2) * 60)
        before_end = math.floor((recoil + pump) * 60) - 1
        reload_before_end = math.floor(reload * 60) - 3
        fire, load, stock, sounds, gesture = (('apertar', 'fire'), ('apertar', 'reload'),
                                              ('itens', 0), ('sons', 0), ('gesto-arma', 0))
        answers = self.play(('quadros', 2), ('apertar', 'shotgun'), fire, fire,
                            ('quadros', middle - 2), gesture, load, fire,
                            ('quadros', before_end - middle - 2), fire, stock, sounds,
                            ('quadros', 4), gesture, fire, stock, sounds,
                            ('quadros', math.ceil((recoil + pump) * 60)), load, gesture,
                            ('quadros', reload_before_end), fire, stock, gesture,
                            ('quadros', 4), stock, gesture, **options)
        samples = [a['quantos']['municao'] for a in answers if isinstance(a, dict)]
        self.assertEqual(samples, [{'mao': 8, 'arma': 2}, {'mao': 8, 'arma': 1}, {'mao': 8, 'arma': 1}, {'mao': 6, 'arma': 3}])
        self.assertEqual([a.count('tiro') for a in answers if isinstance(a, list)], [1, 1])
        self.assertEqual([a for a in answers if a in ('bombeada', 'livre', 'recarga')],
                         ['bombeada', 'livre', 'recarga', 'recarga', 'livre'])

    def test_putting_away_the_gun_interrupts_reload_without_moving_ammunition(self):
        cena = ready('arma-de-fogo', values={'arma-de-fogo': {
            'capacidade': 3, 'municao_na_arma': 0, 'municao_inicial': 8, 'recarga': 0.5,
        }})
        answers = self.play(('quadros', 2), ('apertar', 'shotgun'), ('apertar', 'reload'), ('empunhar', ''),
                            ('quadros', 60), ('itens', 0), ('apertar', 'shotgun'), ('apertar', 'reload'),
                            ('quadros', 60), ('itens', 0), cena=cena, leva=['espingarda'])
        self.assertEqual([a['quantos']['municao'] for a in answers if isinstance(a, dict)],
                         [{'mao': 8}, {'mao': 5, 'arma': 3}])

    def test_hammer(self):
        cena = ready('ferramenta-de-golpe', rules={'A/regra/ouve': (told_hits(), {})})
        draw, near = [('quadros', 2), ('apertar', 'hammer')], look([-1.5, 1.2, 2.3], (-1.5, .6))
        hit = [('apertar', 'fire'), ('avisos', 0), ('sons', 0)]
        self.assertEqual(self.both([*draw, near], hit, cena=cena), ['regra', ['Ana com 1', 'Tronco'], ['field_strike']])
        self.assertEqual(self.play(*draw, look([-1.5, 1.2, 2.3], (-1.5, -.5)), *hit, cena=cena)[-2:], [[], ['field_strike']])
        self.assertEqual(self.play(*draw, ('avisos', 0), cena=ready('ferramenta-de-golpe', values={'ferramenta-de-golpe': {'comeca_com': 0}}))[-1],
                         ['Você não tem o martelo.'])

    TAPE = look([-3, .5, 1])

    def test_contact_microphone(self):
        cena = ready('microfone-de-contato', refs={'fonte': BOX})
        wall = look([-5, 1.4, .6], (-4.2, .3))
        listen = [('quadros', 2), ('empunhar', 'microfone'), wall, ('quadros', 30)]
        loud, _, silent = self.both(listen, [('quadros', 15), ('lacos', 0), ('empunhar', ''), ('quadros', 15), ('lacos', 0)], cena=cena)
        self.assertEqual([one[0] for one in loud], ['pipe_drip'])
        self.assertGreater(loud[0][1], .05)
        self.assertEqual(silent, [])
        self.assertEqual(self.play(*listen, look([-2, 1.6, 9]), ('quadros', 15), ('lacos', 0), cena=cena)[-1], [])

    def test_thermal_camera(self):
        cena = ready('camera-termica', properties={BOX: {'temperatura': 61.5}})
        read = [('quadros', 2), ('empunhar', 'termica'), self.TAPE, ('quadros', 30)]
        self.assertEqual(self.play(*read, ('dica', 0), cena=cena)[-1], '61,5 °C')
        person, _, none = self.both(read, [look([-1.5, 1.2, 2.3]), ('quadros', 30), ('dica', 0), ('empunhar', ''), ('quadros', 30),
                                           ('dica', 0)], cena=cena)
        self.assertEqual((person, none), ('33 °C', ''))


if __name__ == '__main__':
    unittest.main()
