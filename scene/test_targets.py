"""Alvos da cena (src/gameplay/scene_targets.cpp) e a parte de Exploration que os serve, numa sala sintética, sem GPU.

A tabela da cena vem de Studio::update, como no jogo. Rodar: `python3 -m unittest test_targets`. Compila com a build
existente (ver test_creature.compile_probe).
"""
import copy
import json
import subprocess
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

import test_footing
from test_blueprint_machine import graph
from test_creature import ENGINE, compile_probe

SOURCES = tuple('tests/native/blueprint_probe_park.cpp' if s == 'src/blueprint/nodes/energia.cpp' else s
                for s in test_footing.SOURCES if s != 'tests/native/footing_probe.cpp') + (
    'src/gameplay/scene_targets.cpp', 'src/world/studio.cpp', 'src/world/finishes.cpp', 'src/world/city.cpp', 'src/actors/actors.cpp', 'src/animation/gesture.cpp',
    'src/gameplay/session.cpp', 'src/gameplay/snapshot.cpp', 'tests/native/targets_probe.cpp')
DOOR, SWITCH, LAMP, OTHER, BOX, PICTURE, ANA = (
    'A/wall/meio/door', 'A/switch/parede', 'A/light/teto', 'A/light/canto', 'A/instance/caixa', 'A/instance/quadro', 'A/npc/ana')
TABLE, CLOSET, RUG, RULE = 'A/asset/mesa', 'A/asset/armario', 'A/asset/tapete', 'A/regra/aviso'
NO_FLOOR = 'não há piso no lugar escolhido. Escolha outro.'
FIXED = 'só o jogador, um NPC ou uma peça da Biblioteca muda de lugar.'
PLANTED = 'só um NPC ou uma peça da Biblioteca pode sumir. A peça da planta faz parte da casa.'
TAKEN = 'a ocorrência comanda este morador.'
LIGHT_SWITCH = json.loads((ENGINE / 'blueprints/luz-do-interruptor.json').read_text(encoding='utf-8'))['graph']


def scene(rules=None, off=(), npc_graph=None, box_graph=None):
    """Tabela como a de stage.prepare. `rules`: {id: (grafo, refs)}; as de `off` nascem desligadas."""
    def piece(kind, position, **more):
        return dict(kind=kind, position=position, yaw=0, scale=1, **more)
    placed = {BOX: piece('asset', [-3, 0, 1], resource='caixa', solid=True, sound=0, name='caixote', grip=[0, 1, 0]),
              PICTURE: piece('asset', [-2, 1.2, -2.5], resource='caixa', solid=False, name='quadro')}
    rules = rules or {}
    ana = dict(name='Ana', position=[-1.5, 0, 2.3], yaw=180, height=1.7, radius=.25, model='mara')
    bindings = {SWITCH: dict(graph='luz', refs={'luz': LAMP}), **{key: dict(graph=key, refs=refs) for key, (_, refs) in rules.items()}}
    graphs = {'luz': LIGHT_SWITCH, **{key: g for key, (g, _) in rules.items()}}
    if npc_graph:
        graphs['ana'], bindings[ANA] = npc_graph, dict(graph='ana', refs={})
    if box_graph:
        graphs['caixa'], bindings[BOX] = box_graph, dict(graph='caixa', refs={'luz': OTHER})
    return dict(
        root='A', removed=[], layers=[], lamps=[], names={'caixa': 0}, doors=[DOOR],
        sound=dict(layers=[], bodies=[0] * 13, floors=[0], panes=[]),
        devices=[dict(id=BOX, kind='tv', position=[-3, 0, 1], yaw=0, scale=[1, 1, 1])],
        entities={
            **placed,
            DOOR: dict(kind='door', position=[0, .015, 1.45], half=[.05, 1.05, .45]),
            SWITCH: dict(kind='switch', position=[-.11, 1.2, .5], half=[.01, .06, .04]),
            LAMP: dict(kind='light', position=[-2, 2.5, 0], power=1), OTHER: dict(kind='light', position=[3, 2.5, 2], power=1),
            TABLE: piece('asset', [-3, 0, -2], role='table', bodies=[1, 1], name='mesa'),
            CLOSET: piece('asset', [-4.5, 0, 2.7], role=None, bodies=[11, 2], name='armario'),
            RUG: piece('asset', [1.5, 0, -.5], role='rug', bodies=[3, 1], name='tapete'),
            ANA: dict(ana, kind='npc'),
            **{key: dict(kind='regra', name='Aviso') for key in rules},
        },
        studio=dict(instances={key: {} for key in placed}, graphs=graphs, bindings=bindings, npcs={ANA: ana},
                    rules={key: dict(name='Aviso', auto=key not in off) for key in rules}))


def on_use(node, values, parameters):
    """Regra que faz `node` com o que está na mira, ou com um parâmetro, quando o jogador pede `usar`."""
    wire = [] if 'alvo' in values else ['pedida.alvo fazer.alvo']
    return graph({'pedida': ('acao.pedida', {'acao': 'usar'}), 'fazer': (node, values)},
                 'pedida.saida fazer.entrada', *wire, parameters=parameters)


def being(ident, feet, kind='criatura', **more):
    return dict(id=ident, nome=ident.title(), tipo=kind, pes=feet, **more)


class Bench(unittest.TestCase):
    """A sala sintética, para quem testa a cena com a máquina de blueprints de verdade."""

    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.probe = compile_probe(Path(folder.name) / 'agora', SOURCES, ('-iquote', ENGINE / 'src'))

    def run_probe(self, steps, cena=None, citadas=(), **extra):
        plan = dict(cena=cena or scene(), citadas=list(citadas), passos=[dict([step]) for step in steps], **extra)
        return subprocess.run([str(self.probe)], input=json.dumps(plan), capture_output=True, text=True, timeout=60)

    def play(self, *steps, **scene_options):
        """Respostas dos passos (verbo, dado), sem as vazias."""
        done = self.run_probe(steps, **scene_options)
        self.assertEqual(done.returncode, 0, done.stderr)
        return [answer for answer in json.loads(done.stdout) if answer is not None]

    def near(self, got, want, delta=1e-3):
        self.assertEqual(len(got), len(want))
        for a, b in zip(got, want):
            self.assertAlmostEqual(a, b, delta=delta)


class Targets(Bench):
    def aimed(self, eye, at, *before):
        return self.play(*before, ('olho', eye), ('olhar', at), ('mira', 0))[-1]

    # Tabela da cena.

    def test_table_has_every_entity_with_its_colliders(self):
        table = self.play(('tabela', 0), cena=scene({RULE: (LIGHT_SWITCH | {'nodes': [{'id': 'i', 'type': 'evento.inicio', 'values': {}}],
                                                                            'edges': [], 'parameters': {}}, {})}))[0]
        self.assertEqual(list(table), sorted([DOOR, SWITCH, LAMP, OTHER, BOX, PICTURE, ANA, TABLE, CLOSET, RUG, RULE]))
        self.assertEqual({key: (one['corpo'], one['corpos']) for key, one in table.items() if one['corpo'] >= 0},
                         {DOOR: (0, 1), TABLE: (1, 1), RUG: (3, 1), CLOSET: (11, 2), BOX: (13, 1)})
        self.assertEqual({key for key, one in table.items() if one['caixa']}, {SWITCH, PICTURE, ANA, RUG})
        self.assertEqual([table[key]['nome'] for key in (DOOR, LAMP, SWITCH, ANA, BOX, RULE)],
                         ['porta', 'luz', 'interruptor', 'Ana', 'caixote', 'Aviso'])
        self.assertEqual([key for key, one in table.items() if one['biblioteca']], [BOX, PICTURE])
        self.assertEqual({key: one['aparelho'] for key, one in table.items() if one['aparelho']}, {BOX: 'tv'})
        self.near(table[DOOR]['lugar'], [0, .015, 1.45])

    def test_package_with_other_doors_is_refused_and_an_old_one_opens_without_them(self):
        cena = scene()
        cena['doors'].append('A/wall/fundo/door')
        self.assertIn('A planta tem 2 portas e o pacote, 1.', self.run_probe([], cena).stderr)
        del cena['doors']
        self.assertEqual(self.play(('grupo', 'porta'), cena=cena), [[]])

    # Mira.

    def test_aim_finds_who_owns_what_is_in_the_center(self):
        eye = [-2, 1.6, 0]
        wall = self.aimed(eye, [0, 1.6, 0])
        self.assertEqual((wall['alvo'], wall['superficie'], wall['parede']), ('', True, True))
        self.assertAlmostEqual(wall['metros'], 1.9, places=3)
        self.near(wall['ponto'], [-.1, 1.6, 0])
        floor = self.aimed(eye, [-2, 0, .5])
        self.assertEqual((floor['alvo'], floor['superficie'], floor['parede']), ('', True, False))
        for at, want in (([0, 1.2, 1.45], DOOR), ([-1.5, 1.2, 2.3], ANA), ([-.11, 1.2, .5], SWITCH), ([-2, 1.6, -2.5], PICTURE),
                         ([-3, .5, 1], BOX), ([-3, .5, -2], TABLE), ([-4.2, .8, 2.7], CLOSET)):
            with self.subTest(want):
                self.assertEqual(self.aimed(eye, at)['alvo'], want)
        self.assertEqual(self.aimed([1.5, 1.6, -1.5], [1.5, 0, -.5])['alvo'], RUG)
        sky = self.aimed(eye, [-2, 9, 0])
        self.assertEqual((sky['alvo'], sky['superficie'], sky['parede'], sky['metros']), ('', False, False, 100))

    def test_aim_goes_through_who_is_hidden_and_through_the_volume_around_the_eye(self):
        eye = [-2, 1.6, 0]
        for who, at in ((ANA, [-1.5, 1.2, 2.3]), (BOX, [-3, .5, 1]), (PICTURE, [-2, 1.6, -2.5])):
            with self.subTest(who):
                self.assertEqual(self.aimed(eye, at)['alvo'], who)
                self.assertNotEqual(self.aimed(eye, at, ('mostrar', [who, False]))['alvo'], who)
                self.assertEqual(self.aimed(eye, at, ('mostrar', [who, False]), ('mostrar', [who, True]))['alvo'], who)
        self.assertEqual(self.aimed([-2, 1.6, -2.5], [-.1, 1.6, -2.5])['alvo'], '')

    def test_aim_finds_beings_of_other_systems_where_they_are_now(self):
        eye, vulto = [-2, 1.6, 0], being('vulto', [-1, 0, -1], indice=2, serial=7)
        self.assertEqual(self.aimed(eye, [-1, 1.2, -1], ('seres', [vulto]))['alvo'], 'criatura/vulto')
        self.assertEqual(self.aimed(eye, [-1, 1.2, -1], ('seres', [dict(vulto, visivel=False)]))['alvo'], '')
        # Um morador da ocorrência fica no lugar do NPC da planta que ele encarna.
        elsewhere = [('encarnar', ANA), ('seres', [being(ANA, [-1, 0, -1], 'npc')])]
        self.assertEqual(self.aimed(eye, [-1, 1.2, -1], *elsewhere)['alvo'], ANA)
        self.assertEqual(self.aimed(eye, [-1.5, 1.2, 2.3], *elsewhere)['alvo'], '')
        self.assertEqual(self.aimed(eye, [-1, 1.2, -1], ('seres', [being('A/npc/ninguem', [-1, 0, -1], 'npc')]))['alvo'], '')

    def test_aim_finds_the_small_creature_on_top_of_who_is_down(self):
        eye, down = [-2, 1.6, 0], being(ANA, [-1, 0, -1], 'npc', altura=.5, raio=.55)
        small = being('vulto', [-1.1, 0, -.9], altura=.3, raio=.15)
        for order in ([down, small], [small, down]):
            before = [('encarnar', ANA), ('seres', order)]
            self.assertEqual(self.aimed(eye, [-1.1, .15, -.9], *before)['alvo'], 'criatura/vulto')
            self.assertEqual(self.aimed(eye, [-.7, .2, -1.3], *before)['alvo'], ANA)
        # Morta, ela não esconde de quem socorre a pessoa embaixo dela.
        self.assertEqual(self.aimed(eye, [-1.1, .15, -.9], ('encarnar', ANA), ('seres', [down, dict(small, viva=False)]))['alvo'], ANA)

    def test_beings_are_asked_once_a_frame_and_only_if_someone_looks(self):
        out = self.play(('quadros', 5), ('contagem', 0), ('mira', 0), ('mira', 0), ('grupo', 'criatura'), ('contagem', 0),
                        ('quadros', 1), ('mira', 0), ('contagem', 0))
        self.assertEqual((out[0], out[4], out[6]), (0, 1, 2))

    # Vista e caminho.

    def test_sees_stops_at_walls_and_outside_the_cone(self):
        across, here = [2, 1, 0], [-4, 1, 0]
        out = self.play(('olho', [-2, 1.6, 0]), ('olhar', [0, 1.6, 0]),
                        ('ve', ['jogador', across, 10, 360]), ('ve', ['jogador', here, 10, 360]), ('ve', ['jogador', here, 10, 90]),
                        ('ve', ['jogador', [-.5, 1.6, .2], 10, 90]), ('ve', ['jogador', here, 1, 360]),
                        ('ve', [ANA, 'jogador', 10, 90]), ('ve', [ANA, [-1.5, 1, 2.9], 10, 90]), ('ve', [ANA, [-1.5, 1, 2.9], 10, 360]))
        self.assertEqual(out, [False, True, False, True, False, True, False, True])

    def test_sees_counts_the_target_itself_and_ignores_the_body_of_who_looks(self):
        hidden = [('mostrar', [ANA, False]), ('ve', ['jogador', ANA, 10, 360])]
        out = self.play(('olho', [-2, 1.6, 0]), *(('ve', ['jogador', who, 10, 360]) for who in (DOOR, TABLE, BOX, SWITCH, LAMP, ANA, OTHER)),
                        ('ve', [BOX, 'jogador', 10, 90]), *hidden)
        self.assertEqual(out, [True] * 6 + [False, True, '', False])

    def test_reaches_through_the_door_as_it_is_now(self):
        other = [2, 0, 1.45]
        out = self.play(('mover', ['jogador', [-1, 0, 0]]), ('alcanca', ['jogador', [-4, 0, 0]]), ('alcanca', ['jogador', other]),
                        ('abrir', 0), ('alcanca', ['jogador', other]))
        self.assertEqual(out, ['', True, False, True])
        out = self.play(('mover', ['jogador', [-1, 0, 0]]), ('trancar', True), ('abrir', 0), ('alcanca', ['jogador', other]))
        self.assertEqual(out, ['', False])

    def test_reaches_knows_a_piece_that_moved(self):
        doorway = [('abrir', 0), ('alcanca', ['jogador', [2, 0, 1.45]])]
        out = self.play(('mover', ['jogador', [-1.5, 0, 0]]), *doorway, ('mover', [BOX, [-.6, 0, 1.45]]), doorway[1],
                        ('mostrar', [BOX, False]), doorway[1])
        self.assertEqual(out, ['', True, '', False, '', True])

    def test_reaches_goes_on_where_a_long_search_stops(self):
        behind, inside = [8, 0, 0], [-1, 0, 0]
        out = self.play(('alcanca', [[-8, 0, 0], behind]), ('alcanca', [[-50, 0, 0], behind]), ('alcanca', [[-8, 0, 0], inside]), campo=True)
        self.assertEqual(out, [True, True, False])

    def test_reaches_gives_up_after_a_partial_route_with_nowhere_to_go(self):
        # Do centro do quintal murado, a primeira procura para no limite, perto do muro; a segunda vê o quintal inteiro.
        out = self.play(('alcanca', [[-60, 0, 0], [-50, 0, 0]]), ('alcanca', [[-60, 0, 0], [8, 0, 0]]), campo=True)
        self.assertEqual(out, [False, False])

    # Grupos, IDs e lugares.

    def test_groups(self):
        rules = {RULE: (on_use('alvo.mostrar', {'visivel': False}, {}), {})}
        groups = ('jogador', 'npc', 'criatura', 'porta', 'luz', 'objeto', 'aparelho:tv', 'aparelho:gravador', 'aparelho:', 'molhado')
        out = self.play(('seres', [being('vulto', [1, 0, 0])]), *(('grupo', name) for name in groups), cena=scene(rules))
        self.assertEqual(out, [['jogador'], [ANA], ['criatura/vulto'], [DOOR], [OTHER, LAMP],
                               [CLOSET, TABLE, RUG, BOX, PICTURE, SWITCH], [BOX], [], [], []])

    def test_saved_id_comes_back_as_the_same_target(self):
        rules = {RULE: (on_use('alvo.mostrar', {'visivel': False}, {}), {})}
        ids = ('jogador', ANA, 'criatura/vulto', DOOR, LAMP, BOX, SWITCH, RULE)
        out = self.play(('seres', [being('vulto', [1, 0, 0], indice=3, serial=2)]), *(('volta', one) for one in ids), cena=scene(rules))
        self.assertEqual([one for one, _ in out], list(ids))
        self.assertEqual([name for _, name in out[1:]], ['Ana', 'Vulto', 'porta', 'luz', 'caixote', 'interruptor', 'Aviso'])
        self.assertEqual(self.play(('volta', 'A/asset/nada'), ('volta', 'criatura/nada')), [])

    def test_another_serial_is_another_target(self):
        for who in ('jogador', ANA, BOX, DOOR, 'criatura/vulto'):
            with self.subTest(who):
                out = self.play(('seres', [being('vulto', [1, 0, 0], serial=4)]), ('outro', who), ('desenhos', 0))
                self.assertEqual(out, [[False, '', '', False, False, PLANTED, FIXED], []])

    def test_dragged_table_is_where_it_was_left(self):
        before, table, body = self.play(('mover', ['jogador', [-3, 0, -1.2]]), ('olhar', [-3, .7, -2]), ('lugar', TABLE), ('arrastar', 60),
                                        ('lugar', TABLE), ('ve', ['jogador', TABLE, 10, 360]))[1:]
        self.near(before, [-3, 0, -2])
        self.assertGreater(table[2], -1.8)
        self.assertAlmostEqual(table[0], -3, places=2)
        self.assertTrue(body)

    # Mostrar e mover.

    def test_causes(self):
        out = self.play(('mover', [DOOR, 'jogador']), ('mover', [TABLE, 'jogador']), ('mover', [LAMP, 'jogador']), ('mover', [BOX, [0, -3, 0]]),
                        ('mostrar', [DOOR, False]), ('mostrar', [TABLE, False]), ('mostrar', ['jogador', False]),
                        ('encarnar', ANA), ('mover', [ANA, 'jogador']), ('mostrar', [ANA, False]), ('desenhos', 0))
        self.assertEqual(out, [FIXED] * 3 + [NO_FLOOR] + [PLANTED] * 3 + [TAKEN] * 2 + [[]])

    def test_player_goes_to_the_floor_under_the_place(self):
        out = self.play(('mover', ['jogador', LAMP]), ('lugar', 'jogador'), ('quadros', 1), ('lugar', 'jogador'))
        self.assertEqual(out[0], '')
        self.near(out[1], [-2, 0, 0])
        self.near(out[2], [-2, 0, 0])

    def test_player_starts_beside_the_furniture_that_covers_the_entrance(self):
        free = self.play(('lugar', 'jogador'))[0]
        x, y, z = self.play(('lugar', 'jogador'), inicio=[-3, 1.6, 1])[0]
        self.near(free, [-2, 0, 0])
        self.assertAlmostEqual(y, 0, delta=1e-3)
        self.assertGreater(max(abs(x + 3), abs(z - 1)), .4 + .15)  # Fora do caixote, que tem .4 para cada lado.
        self.assertLess(max(abs(x + 3), abs(z - 1)), 1.2)

    def test_npc_moves_and_hides_with_or_without_a_blueprint(self):
        talk = {'formato': 2, 'nodes': [{'id': 'e', 'type': 'npc.acionado', 'values': {}}], 'edges': [], 'parameters': {}, 'variables': {}}
        for own in (None, talk):
            with self.subTest(blueprint=bool(own)):
                out = self.play(('mover', [ANA, [-1, 1.5, -1]]), ('quadros', 2), ('lugar', ANA), ('olho', [-2, 1.6, 0]),
                                ('olhar', [-1, 1.2, -1]), ('mira', 0), ('pessoas', 0), ('mostrar', [ANA, False]), ('pessoas', 0),
                                ('lugar', ANA), ('fechar', 0), cena=scene(npc_graph=own))
                self.assertEqual((out[0], out[2]['alvo'], out[3], out[5]), ('', ANA, [ANA], []))
                self.near(out[1], [-1, 0, -1])
                self.near(out[6], [-1, 0, -1])

    def test_collider_and_image_follow_the_piece(self):
        beam = ('raio', [[-4.5, .5, 1], [-1, .5, 1]])
        there = ('raio', [[-4.5, .5, -.5], [-.5, .5, -.5]])
        out = self.play(('corpo', BOX), beam, there, ('mover', [BOX, [-2, 0, -.5]]), beam, there, ('lugar', BOX), ('mostrar', [BOX, False]),
                        there, ('lugar', BOX), ('mostrar', [BOX, True]), there, ('corpo', BOX), ('desenhos', 0))
        original, rays = out[0], [out[i] for i in (1, 2, 4, 5, 8, 11)]
        self.assertEqual(rays, [13, -1, -1, 13, -1, 13])
        self.near(out[6], [-2, 0, -.5])
        self.near(out[9], [-2, 0, -.5])
        self.near(out[12], [-2, -.5, *original[2:]])
        self.assertEqual(out[13], [[BOX, [-2, 0, -.5], 0, 1], [BOX, [-2, 0, -.5], 0, 0], [BOX, [-2, 0, -.5], 0, 1]])

    def test_a_pulsing_piece_swells_returns_and_stops(self):
        out = self.play(('pulsar', [DOOR, .1, 1]), ('pulsar', [BOX, .1, 1]), ('corpo', BOX), ('quadros', 60), ('desenhos', 0),
                        ('corpo', BOX), ('mostrar', [BOX, False]), ('desenhos', 0), ('quadros', 5), ('desenhos', 0),
                        ('mostrar', [BOX, True]), ('pulsar', [BOX, 0, 1]), ('desenhos', 0), ('quadros', 5), ('desenhos', 0))
        self.assertEqual(out[0], 'só uma peça da Biblioteca pode pulsar.')
        scales = [scale for _, _, _, scale in out[3]]
        self.assertEqual(len(scales), 60)
        self.assertAlmostEqual(max(scales), 1.1, places=2)
        self.assertAlmostEqual(scales[-1], 1, places=2)
        self.assertEqual(out[2], out[4])  # O colisor não pulsa.
        self.assertEqual(out[7], [])      # Escondida, não se desenha.
        self.assertEqual(out[10][-1][3], 1)
        self.assertEqual(out[11], [])

    def test_use_follows_the_piece(self):
        lamp = copy.deepcopy(LIGHT_SWITCH)
        lamp['nodes'][0]['type'] = 'objeto.acionado'
        old, new = [('olhar', [-3, .5, 1]), ('usar', 0)], [('olhar', [-2, .5, -1.5]), ('usar', 0)]
        out = self.play(('mover', ['jogador', [-2, 0, 0]]), ('quadros', 1), *old, ('mover', [BOX, [-2, 0, -1.5]]), *new, ('luzes', 0),
                        ('mostrar', [BOX, False]), *new, *old, ('luzes', 0), cena=scene(box_graph=lamp))
        self.assertEqual(out[1:], ['[E] Acionar', '', '[E] Acionar', {LAMP: False, OTHER: False}, '', {LAMP: False, OTHER: False}])

    def test_aim_is_lost_when_the_house_is_made_again_without_the_trigger(self):
        bare = copy.deepcopy(scene())
        bare['studio']['bindings'] = {}
        look = [('mover', ['jogador', [-1, 0, .5]]), ('olhar', [-.11, 1.2, .5]), ('quadros', 1), ('acao', 0)]
        out = self.play(*look, ('refazer', bare), ('acao', 0), ('uso', 0))
        self.assertEqual(out[1:], ['[E] Interruptor de luz', '', [False, True]])
        # O vínculo continua lá: o próximo passo acha o interruptor outra vez.
        self.assertEqual(self.play(*look, ('refazer', scene()), ('acao', 0), ('quadros', 1), ('acao', 0))[1:],
                         ['[E] Interruptor de luz', '', '[E] Interruptor de luz'])

    def test_only_what_the_use_key_does_counts_as_use(self):
        near = {'parede': ([-1, 0, -2], [-.1, 1.2, -2], [False, True]), 'mesa': ([-3, 0, -1], [-3, .6, -2], [False, True]),
                'porta': ([-1, 0, 1.45], [0, 1.2, 1.45], [True, True]), 'interruptor': ([-1, 0, .5], [-.11, 1.2, .5], [True, True]),
                'nada': ([-2, 0, 0], [-2, 3, 5], [False, False])}
        for what, (feet, at, want) in near.items():
            with self.subTest(what):
                self.assertEqual(self.play(('mover', ['jogador', feet]), ('olhar', at), ('uso', 0))[1], want)

    def test_nobody_looks_for_the_target_of_an_action_no_rule_wants(self):
        rules = {RULE: (on_use('alvo.mostrar', {'visivel': False}, {}), {})}
        box = [('olho', [-2, 1.6, 0]), ('olhar', [-3, .5, 1])]
        self.assertEqual(self.play(*box, ('pedir', False), ('contagem', 0)), [False, 0])
        self.assertEqual(self.play(*box, ('pedir_outra', False), ('contagem', 0), ('pedir', False), ('contagem', 0), cena=scene(rules)),
                         [False, 0, True, 1])
        # Parada por erro, a regra não ouve mais.
        wall = [('olho', [-2, 1.6, 0]), ('olhar', [-.1, 1, -2])]
        self.assertEqual(self.play(*wall, ('pedir', False), ('quadros', 1), ('contagem', 0), ('pedir', False), ('contagem', 0),
                                   cena=scene(rules)), [True, 1, False, 1])

    def test_demolition_does_not_undo_what_a_rule_did(self):
        there = ('raio', [[-4.5, .5, -.5], [-.5, .5, -.5]])
        out = self.play(('mover', [BOX, [-2, 0, -.5]]), ('demolir', 0), there, ('mostrar', [BOX, False]), ('demolir', 0), there,
                        ('fechar', 0), ('raio', [[-4.5, .5, 1], [-1, .5, 1]]))
        self.assertEqual(out, ['', 13, '', -1, 13])

    def test_close_gives_everything_back(self):
        beam = ('raio', [[-4.5, .5, 1], [-1, .5, 1]])
        out = self.play(('corpo', BOX), ('mover', [BOX, [-2, 0, -.5]]), ('mostrar', [BOX, False]), ('mover', [PICTURE, [-4, 0, 0]]),
                        ('desenhos', 0), ('fechar', 0), ('corpo', BOX), beam, ('desenhos', 0), ('fechar', 0), ('desenhos', 0))
        self.assertEqual(out[5], out[0])
        self.assertEqual(out[6], 13)
        self.near(out[7][0][1], [-3, 0, 1])
        self.near(out[7][1][1], [-2, 1.2, -2.5])
        self.assertEqual(([one[0] for one in out[7]], [one[3] for one in out[7]], out[8]), ([BOX, PICTURE], [1, 1], []))

    def test_close_only_forgets_when_the_house_was_made_again(self):
        cena = scene()
        out = self.play(('mover', [BOX, [-2, 0, -.5]]), ('desenhos', 0), ('refazer', cena), ('fechar', 0), ('desenhos', 0), ('corpo', BOX))
        self.assertEqual(out[2], [])
        self.near(out[3][:2], [-3, 1])

    # Exploration com a máquina.

    def test_rule_acts_on_what_is_in_the_center_and_the_native_use_is_kept(self):
        rules = {RULE: (on_use('alvo.mostrar', {'visivel': False}, {}), {})}
        out = self.play(('olho', [-2, 1.6, 0]), ('olhar', [-3, .5, 1]), ('pedir', True), ('pedir', False), ('desenhos', 0), ('quadros', 1),
                        ('falha', 0), cena=scene(rules))
        self.assertEqual(out[:2], [False, True])
        self.assertEqual(([one[0] for one in out[2]], out[3]), ([BOX], ''))
        out = self.play(('olho', [-2, 1.6, 0]), ('olhar', [-.1, 1, -2]), ('pedir', False), ('quadros', 1), ('falha', 0), cena=scene(rules))
        self.assertEqual(out[0], True)
        self.assertIn('nó fazer', out[1])
        self.assertEqual(self.play(('pedir', False)), [False])

    def test_node_that_waits_goes_on_when_its_system_answers(self):
        waiting = graph({'pedida': ('acao.pedida', {'acao': 'usar'}), 'pedir': ('energia.mudar', {'ligada': True}),
                         'mover': ('alvo.mover', {'alvo': 'quem', 'para': 'onde'})},
                        'pedida.saida pedir.entrada', 'pedir.saida mover.entrada', parameters={'quem': 'alvo', 'onde': 'alvo'})
        out = self.play(('pedir', False), ('quadros', 5), ('lugar', BOX), ('responder', 0), ('responder', 0), ('lugar', BOX),
                        cena=scene({RULE: (waiting, dict(quem=BOX, onde=OTHER))}))
        self.assertEqual((out[0], out[2], out[3]), (True, True, False))
        self.near(out[1], [-3, 0, 1])
        self.near(out[4], [3, 0, 2])

    def test_rule_moves_who_it_chose_and_says_why_it_cannot(self):
        def going(where):
            return scene({RULE: (on_use('alvo.mover', {'alvo': 'quem', 'para': 'onde'}, {'quem': 'alvo', 'onde': 'alvo'}),
                                 dict(quem=where[0], onde=where[1]))})
        for who in ('jogador', ANA, BOX):
            with self.subTest(who):
                out = self.play(('pedir', False), ('quadros', 1), ('falha', 0), ('lugar', who), cena=going((who, OTHER)))
                self.assertEqual(out[:2], [True, ''])
                self.near(out[2], [3, 0, 2])
        out = self.play(('pedir', False), ('quadros', 1), ('falha', 0), cena=going((TABLE, OTHER)))
        self.assertEqual(out[1], f'Blueprint {RULE}, objeto {RULE}, nó fazer: alvo.mover: {FIXED}')

    def test_switch_keeps_its_light_when_an_off_rule_is_cited(self):
        # A regra citada vem antes do interruptor na máquina e muda o número dele.
        rules = {RULE: (graph({'inicio': ('evento.inicio', {}), 'apagar': ('luz.apagar', {'luz': 'luz'})}, 'inicio.saida apagar.entrada',
                              parameters={'luz': 'light'}), {'luz': OTHER})}
        steps = (('mover', ['jogador', [-1, 0, .5]]), ('quadros', 1), ('luzes', 0), ('olhar', [-.11, 1.2, .5]), ('usar', 0), ('luzes', 0))
        for cited, other in (((), True), ((RULE,), False)):
            with self.subTest(cited=cited):
                out = self.play(*steps, cena=scene(rules, off=(RULE,)), citadas=cited)
                self.assertEqual(out[1:], [{LAMP: False, OTHER: other}, '[E] Interruptor de luz', {LAMP: True, OTHER: other}])

    def test_cited_rule_that_is_not_here_is_refused(self):
        why = 'a regra "A/regra/outra" não existe neste lugar ou não tem blueprint. Prepare a ocorrência ou tire a regra dela.'
        rules = {RULE: (on_use('alvo.mostrar', {'visivel': False}, {}), {})}
        for cena in (scene(), scene(rules, off=(RULE,))):
            self.assertEqual(self.run_probe([], cena, ['A/regra/outra']).stderr.strip(), why)
        empty = copy.deepcopy(scene())
        empty['studio']['bindings'] = {}
        self.assertEqual(self.run_probe([], empty, ['A/regra/outra']).stderr.strip(), why)


if __name__ == '__main__':
    unittest.main()
