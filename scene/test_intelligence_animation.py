"""Prova offline da atuação de NPCs na sala nativa: regras, corpo, marcha, olhar e raiz, sem renderizador."""
from itertools import pairwise
import json
import math
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import intelligence_compiler
import intelligence_source
import probes
import project
from test_blueprint_machine import warn
from test_intelligence_perception import FIXTURE, HOST, NEIGHBOR, ORDER_POINT, ORDER_RULE, PLAYER, action, perception_scene
from test_pessoas import SOURCES as PEOPLE_SOURCES
from test_ragdoll import JOLT, MESHOPT, RAGDOLL_SOURCES

DT = 1 / 60
SPEED = 1.2
ROOT_STEP = SPEED * DT
MM = .001
MIX = .08
FEAR, NEUTRAL = 'Medo', 'Neutro'
SIGHT = [HOST, PLAYER, 10, 360]
MAIN = 'tests/native/intelligence_animation_probe.cpp'
SOURCES = (*(src for src in PEOPLE_SOURCES if src != 'tests/native/pessoas_probe.cpp'),
           'src/blueprint/domains/som.cpp', 'src/gameplay/exploration_animation.cpp',
           'src/animation/state_machine.cpp', 'src/animation/state_poses.cpp', MAIN)


def compile_probe(folder, env):
    extra = ['-iquote', probes.ENGINE / 'src', '-ffunction-sections', '-fdata-sections']
    main = probes.template('CMakeFiles/vigilia-engine.dir/src/app/main.cpp.o', env)
    main.remove('-O3')
    main += ['-O1', *extra]
    rubble = probes.template('CMakeFiles/venn_rubble.dir/src/physics/rubble.cpp.o', env) + extra
    objects = probes.compile_all(folder, [(main, src) for src in SOURCES] + [(rubble, src) for src in RAGDOLL_SOURCES], env)
    exe = folder / 'probe'
    subprocess.run([main[0], '-pthread', '-Wl,--gc-sections', '-Wl,--wrap=_Znwm', *objects, JOLT, MESHOPT, '-o', exe],
                   cwd=probes.BUILD, env=env, check=True)
    return exe


def acting_scene(positions, mood):
    scene = perception_scene(positions)
    studio = scene['studio']
    del scene['entities'][NEIGHBOR], studio['npcs'][NEIGHBOR]
    del studio['actions']['home']
    for section in ('rules', 'graphs', 'bindings'):
        del studio[section]['A/regra/home']
    del scene['entities']['A/regra/home']
    studio['npcs'][HOST].update(speed=SPEED, mood_amount=1, life=0, gesture='Nenhum')
    for name, key, node, values in (
        ('express', 'F4', 'npc.expressao', {'humor': mood}),
        ('stop', 'F5', 'npc.parar', {}),
        ('manual', 'F6', 'animacao.parametro', {'parametro': 'velocidade', 'numero': .8}),
        ('forbidden', 'F8', 'animacao.parametro', {'parametro': 'ia-medo', 'numero': 0}),
        ('clip', 'F7', 'animacao.tocar', {'estado': 'passo-livre', 'mistura': MIX}),
    ):
        # A expressão é a única diferença de autoria entre os dois percursos com perfil.
        rule = f'A/regra/acting-{name}'
        scene['entities'][rule] = dict(kind='regra', name=name)
        studio['actions'][name] = dict(rotulo=name, tecla=key)
        studio['rules'][rule] = dict(name=name, auto=True)
        inputs = dict(values, npc='person')
        parameters = {'person': 'npc'}
        if name == 'forbidden':
            studio['graphs'][rule] = action(name, node, inputs, parameters=parameters,
                                            nodes={'notice': warn('canal projetado recusado')},
                                            wires=('effect.recusado notice.entrada',))
        else:
            studio['graphs'][rule] = action(name, node, inputs, parameters=parameters)
        studio['bindings'][rule] = dict(graph=rule, refs={'person': HOST})
    return scene


def key(name, letter, label=None):
    return f'key_{label or name}', 'tecla', [name, letter]


def sample(label, frames=1):
    return label, 'amostrar', frames


def distance_xz(first, second):
    return math.dist(first[::2], second[::2])


def metrics(name, **data):
    print(f'\n{name} (CPU):', json.dumps(data, ensure_ascii=False, sort_keys=True))


class IntelligenceAnimationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cast = project.BUILD / 'elenco.vig'
        for path in (cls.cast, JOLT, MESHOPT):
            if not path.is_file():
                raise AssertionError(f'A prova de atuação exige o arquivo local já preparado: {path}')
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.env = probes.environment()
        cls.probe = compile_probe(Path(folder.name) / 'native', cls.env)

    def setUp(self):
        fixture = json.loads(FIXTURE.read_text(encoding='utf-8'))
        self.positions = fixture['cena'] | {'reconhece': [-1.25, 0, 1.45], 'pedido': [1.10, 0, 1.45],
                                            'explicito': [-1.65, 0, 1.85]}
        self.profiles = fixture['perfis']
        profile = self.profiles['perfis']['morador']
        del profile['objetivos']['rotina'], profile['regras']['rotina'], self.profiles['individuos'][NEIGHBOR]
        self.grants = fixture['autorizacoes']

    def play(self, mood, *steps, profiled=True):
        x, y, z = self.positions['pedido']
        plan = dict(cena=acting_scene(self.positions, mood), ator=HOST, jogador=PLAYER,
                    inicio=[x, y + 1.6, z], baffle=self.positions['baffle'],
                    passos=[{verb: argument} for _, verb, argument in steps] + [{'falha': None}])
        with TemporaryDirectory() as folder:
            room = Path(folder)
            (room / 'projeto.json').write_text(json.dumps({'nome': 'Sonda de atuação', 'planta': 'casa.json'}), encoding='utf-8')
            with patch.dict(os.environ, {'UMBRA_PROJECT': str(room)}):
                bank = project.BUILD
                if profiled:
                    profiles, grants = intelligence_source.source_files()
                    profiles.parent.mkdir()
                    profiles.write_text(json.dumps(self.profiles), encoding='utf-8')
                    grants.write_text(json.dumps(self.grants), encoding='utf-8')
                    published = intelligence_compiler.compile_project()
                    self.assertEqual(published['status'], 'published', published)
            env = self.env | {'UMBRA_PROJECT': str(room)}
            done = subprocess.run([self.probe, self.cast, bank], cwd=room, env=env, input=json.dumps(plan),
                                  capture_output=True, text=True, timeout=60)
        self.assertEqual(done.returncode, 0, f'{done.stderr}\n{done.stdout}')
        answers = json.loads(done.stdout)
        self.assertEqual(len(answers), len(steps) + 1, answers)
        self.assertEqual(answers[-1], '', answers[-1])
        result = {}
        for (label, verb, argument), answer in zip(steps, answers[:-1], strict=True):
            if verb == 'tecla':
                self.assertIs(answer, True, (argument, answer))
            if verb == 'amostrar':
                self.assertEqual(len(answer), argument, (label, answer))
            result[label] = answer
        return result

    def matches(self, actual, previous=None, **expected):
        self.assertEqual({name: actual.get(name) for name in expected}, expected,
                         f'quadro {actual["frame"]}: anterior={previous}; obtido={actual}')

    def close(self, actual, expected, delta, frame):
        self.assertAlmostEqual(actual, expected, delta=delta, msg=frame)

    def speed_budget(self, frames):
        for frame in frames:
            self.assertLessEqual(frame['delta_xz'], ROOT_STEP + .003, frame)
            if root := frame['root']:
                self.close(math.hypot(*root['realized'][::2]), frame['delta_xz'], MM, frame)
                self.assertLessEqual(root['used'], math.hypot(*root['local']) + MM, frame)

    def request_help(self):
        return (key('express', 'F4'), sample('idle', 16), key('noise', 'F2'), sample('noise', 2),
                ('request', 'lugar', PLAYER), key('help', 'F1'), sample('focus', 12))

    def route(self, mood):
        return self.play(
            mood, *self.request_help(),
            ('hide', 'mover', [PLAYER, self.positions['oculto']]),
            ('live', 'lugar', PLAYER), ('visible', 've', SIGHT), sample('hidden', 14),
            key('stop', 'F5'), sample('stop'), sample('resume', 8),
            ('before_order_save', 'partida', None),
            key('direct', 'F3'), sample('order_turn', 16), ('turn_save', 'partida', None),
            sample('order', 50), ('order_save', 'partida', None),
            key('stop', 'F5', 'release'), sample('release'), sample('recover', 5),
        )

    def check_route(self, result, mood):
        idle = result['idle'][-1]
        noise = result['noise'][-1]
        self.matches(noise, idle, perfil='morador', fase='Idle', serial=idle['serial'], routed=False, attention=None)
        self.assertEqual((noise['obs']['tipo'], noise['obs']['sentido'], noise['obs']['fonte']), ('Noise', 'Hearing', ''), noise)
        self.assertEqual(noise['params']['ia-atencao'], 0, noise)
        self.assertLess(noise['head_degrees'], .5, noise)
        self.assertLessEqual(math.dist(result['request'], self.positions['pedido']), MM, result['request'])

        visible = result['focus'][-1]
        animation = 'cautela' if mood == FEAR else 'calma'
        self.matches(visible, noise, regra='socorro', fase='Running', humor=mood, routed=True, andando=True,
                     gaze='Perceived', animation=animation)
        self.assertGreater(visible['serial'], noise['serial'], visible)
        self.assertEqual(visible['params']['ia-atencao'], 1, visible)
        self.assertEqual(visible['params']['ia-medo'], float(mood == FEAR), visible)
        self.close(visible['wish_speed'], SPEED, 1e-5, visible)
        self.close(visible['params']['ia-velocidade'], SPEED, 1e-5, visible)
        attention = visible['attention']
        self.assertIsNotNone(attention, visible)
        self.assertLessEqual(distance_xz(attention, result['request']), MM, visible)
        self.assertGreater(visible['head_degrees'], 2, visible)

        self.assertEqual(result['hide'], '')
        self.assertIs(result['visible'], False, (visible, result['live']))
        self.assertLessEqual(math.dist(result['live'], self.positions['oculto']), MM, result['live'])
        self.assertGreater(distance_xz(attention, result['live']), 1, (visible, result['live']))
        for frame in result['hidden']:
            self.matches(frame, visible, attention=attention, serial=visible['serial'], fase='Running')
        hidden = result['hidden'][-1]
        self.assertGreater(hidden['head_degrees'], 2, (visible, hidden))
        self.assertGreater(distance_xz(noise['pes'], hidden['pes']), .1, (noise, hidden))

        stopped, = result['stop']
        self.matches(stopped, hidden, fase='Interrupted', motivo='Explicit', serial=hidden['serial'],
                     routed=False, andando=False, attention=None, wish_speed=None, animation='calma')
        self.assertEqual(stopped['params']['ia-atencao'], 0, stopped)
        self.assertEqual(stopped['params']['ia-velocidade'], 0, stopped)
        self.assertLess(stopped['delta_xz'], MM, (hidden, stopped))
        if mood == FEAR:
            self.assertTrue(any(src['tree'] and src['weight'] > 0 for src in stopped['sources']), stopped)
        resumed = result['resume'][0]
        self.matches(resumed, stopped, regra='socorro', fase='Running', routed=True, attention=attention)
        self.assertGreater(resumed['serial'], stopped['serial'], (stopped, resumed))
        before_order = result['resume'][-1]
        self.assertGreater(before_order['head_degrees'], 2, before_order)

        turn = result['order_turn']
        self.assertLess(sum(frame['delta_xz'] for frame in turn), MM, turn)
        yaw_before = result['before_order_save']['blueprints']['npcs'][HOST]['giro']
        yaw_after = result['turn_save']['blueprints']['npcs'][HOST]['giro']
        order_turn = abs(math.remainder(yaw_after - yaw_before, math.tau))
        self.assertGreater(order_turn, .5, (yaw_before, yaw_after))
        order_frames = turn + result['order']
        for frame in order_frames:
            self.matches(frame, before_order, fase='Interrupted', motivo='Explicit', serial=before_order['serial'],
                         routed=True, attention=None)
        order = order_frames[-1]
        saved = result['order_save']['blueprints']['npcs'][HOST]
        self.assertEqual((saved['dono'], saved['lugar']), (ORDER_RULE, ORDER_POINT), saved)
        order_arc = sum(frame['delta_xz'] for frame in order_frames)
        self.assertGreater(order_arc, .03, (before_order, order))
        destination = self.positions['explicito']
        remaining = [distance_xz(before_order['pes'], destination)]
        remaining.extend(distance_xz(frame['pes'], destination) for frame in order_frames)
        order_progress = remaining[0] - remaining[-1]
        self.assertGreater(order_progress, .03, (before_order, order, destination))
        for frame, (previous, current) in zip(order_frames, pairwise(remaining), strict=True):
            self.assertLessEqual(current, previous + MM,
                                 f'quadro {frame["frame"]}: distância anterior={previous}; obtida={current}')
        self.assertLess(order['head_degrees'], min(2, before_order['head_degrees'] * .5), (before_order, order))
        release, = result['release']
        self.matches(release, order, routed=False, attention=None, andando=False)
        self.assertLess(release['delta_xz'], MM, (order, release))
        recovered = result['recover'][0]
        self.matches(recovered, release, regra='socorro', fase='Running', routed=True, attention=attention)
        self.assertGreater(recovered['serial'], before_order['serial'], recovered)

        self.speed_budget([frame for name in ('idle', 'noise', 'focus', 'hidden', 'stop', 'resume',
                                              'order_turn', 'order', 'release', 'recover')
                           for frame in result[name]])
        return order_arc, order_progress, order_turn

    def test_duas_emocoes_com_pedido_oculto_e_retomada(self):
        neutral = self.route(NEUTRAL)
        self.check_route(neutral, NEUTRAL)
        fear = self.route(FEAR)
        order_arc, order_progress, order_turn = self.check_route(fear, FEAR)
        neutral_travel, fear_travel = (result['hidden'][-6:] for result in (neutral, fear))
        for calm, cautious in zip(neutral_travel, fear_travel, strict=True):
            self.close(cautious['wish_speed'], calm['wish_speed'], 1e-5, (calm, cautious))
        neutral_hip = sum(frame['hip_height'] for frame in neutral_travel) / len(neutral_travel)
        fear_hip = sum(frame['hip_height'] for frame in fear_travel) / len(fear_travel)
        poses = (neutral_travel, fear_travel)
        self.assertGreaterEqual(neutral_hip - fear_hip, .025, poses)
        self.assertGreater(fear_travel[-1]['fear'] - neutral_travel[-1]['fear'], .2, poses)
        support = [frame for frame in fear['hidden'] if frame['contact_weight'] >= .99]
        self.assertTrue(support, fear['hidden'])
        for frame in support:
            self.assertTrue(frame['ik'], frame)
            self.assertTrue(all(weight >= .99 for weight in frame['contacts']), frame)
            self.assertTrue(all(contact > .8 for contact in frame['foot_contact']), frame)
        grounded = [(frame, distance_xz(old['ankles'][foot], frame['ankles'][foot]))
                    for old, frame in zip(support, support[1:]) if frame['frame'] == old['frame'] + 1
                    for foot in range(2) if old['held'][foot] and frame['held'][foot] and frame['delta_xz'] > .010]
        self.assertTrue(grounded, support)
        self.assertTrue(any(drift < frame['delta_xz'] * .6 for frame, drift in grounded), grounded)
        rooted = [frame for frame in support if frame['root'] and frame['root']['routed'] and frame['root']['used'] > .010]
        self.assertTrue(rooted, support)
        for frame in rooted:
            self.assertEqual(len(frame['sources']), 1, frame)
            phase = frame['sources'][0]['pose_seconds']
            self.close(frame['wrist_lift'], .045 * math.sin(math.tau * phase), .004, frame)
        wrist = max(rooted, key=lambda frame: abs(frame['wrist_lift']))['wrist_lift']
        self.assertGreater(abs(wrist), .015, rooted)
        metrics('Atuação cognitiva', quadril_neutro_m=neutral_hip, quadril_medo_m=fear_hip, pulso_m=wrist,
                expressao_neutra=neutral_travel[-1]['fear'], expressao_medo=fear_travel[-1]['fear'],
                olhar_foco_graus=fear['focus'][-1]['head_degrees'], olhar_oculto_graus=fear_travel[-1]['head_degrees'],
                olhar_ordem_graus=fear['order'][-1]['head_degrees'],
                ordem_arco_m=order_arc, ordem_progresso_m=order_progress, ordem_giro_graus=math.degrees(order_turn),
                parada_m=fear['stop'][0]['delta_xz'], passo_m=max(frame['delta_xz'] for frame in support),
                tornozelo_m=min(drift for _, drift in grounded), ik=rooted[-1]['foot_contact'],
                serial=(fear['focus'][-1]['serial'], fear['resume'][0]['serial'], fear['recover'][0]['serial']))

    def test_clipe_explicito_conserva_so_a_sua_parcela_de_raiz_no_fade(self):
        result = self.play(FEAR, *self.request_help(), key('clip', 'F7'), sample('clip', 6))
        before = result['focus'][-1]
        self.matches(before, fase='Running', animation='cautela', routed=True)
        self.assertTrue(any(src['tree'] and src['clip'] == 'passada' for src in before['sources']), before)
        first = result['clip'][0]
        self.matches(first, before, fase='Interrupted', motivo='Explicit', animation='passo-livre',
                     routed=False, attention=None)
        self.assertEqual(len(first['sources']), 2, first)
        tree, explicit = first['sources']
        self.assertEqual((tree['clip'], tree['tree'], explicit['clip'], explicit['tree']),
                         ('repouso', True, 'passada', False), first)
        self.assertGreater(explicit['weight'], 0, first)
        self.assertLess(explicit['weight'], 1, first)
        root = first['root']
        self.assertIsNotNone(root, (before, first))
        self.assertIs(root['routed'], False, first)
        # A oferta cobre o intervalo de um quadro; a mistura é avaliada no seu meio, não no fim.
        middle = .5 * DT / MIX
        expected = ROOT_STEP * middle**2 * (3 - 2 * middle)
        offered = math.hypot(*root['local'])
        self.assertGreater(root['used'], 0, first)
        self.close(offered, expected, .00015, (before, first))
        self.close(first['delta_xz'], offered, .00015, first)
        self.speed_budget(result['clip'])
        self.close(math.hypot(*result['clip'][-1]['root']['local']), ROOT_STEP, MM, result['clip'][-1])
        metrics('Raiz explícita no fade', proposta_m=offered, parcela_m=expected, peso=explicit['weight'],
                realizado_m=first['delta_xz'], passo_cheio_m=result['clip'][-1]['delta_xz'])

    def test_parametro_projetado_recusado_sem_interromper_marcha(self):
        result = self.play(
            FEAR, *self.request_help(),
            key('forbidden', 'F8'), sample('denied'), ('denied_notices', 'avisos', None),
            key('manual', 'F6'), sample('written'), sample('resumed', 2),
        )
        before = result['focus'][-1]
        self.matches(before, fase='Running', regra='socorro', routed=True, andando=True)
        attention = before['attention']
        self.assertIsNotNone(attention, before)
        self.assertLessEqual(distance_xz(attention, result['request']), MM, before)
        self.assertEqual(before['params']['ia-medo'], 1, before)

        denied, = result['denied']
        self.assertIn('canal projetado recusado', result['denied_notices'], (before, denied))
        self.matches(denied, before, fase='Running', regra='socorro', serial=before['serial'],
                     attention=attention, routed=True, andando=True)
        self.assertEqual(denied['params']['ia-medo'], 1, (before, denied))
        self.assertGreater(denied['delta_xz'], 0, (before, denied))
        self.speed_budget(result['denied'])

        written, = result['written']
        self.close(written['params']['velocidade'], .8, 1e-5, (denied, written))
        self.matches(written, denied, fase='Interrupted', motivo='Explicit', serial=denied['serial'],
                     attention=None, routed=False)
        self.assertLessEqual(written['delta_xz'], MM, (denied, written))

        resumed = result['resumed'][-1]
        self.matches(resumed, written, fase='Running', regra='socorro', attention=attention,
                     routed=True, andando=True)
        self.assertGreater(resumed['serial'], written['serial'], (written, resumed))
        self.assertGreater(resumed['delta_xz'], 0, (written, resumed))
        metrics('Recusa de parâmetro projetado', medo=denied['params']['ia-medo'],
                velocidade_autorada=written['params']['velocidade'], atencao=attention,
                serial=(before['serial'], denied['serial'], written['serial'], resumed['serial']),
                recusa_m=denied['delta_xz'], ordem_m=written['delta_xz'], retomada_m=resumed['delta_xz'])

    def test_sem_perfil_mantem_canais_autorados_olhar_livre_e_raiz(self):
        result = self.play(
            NEUTRAL, ('side', 'mover', [PLAYER, [-.4, 0, 2.65]]), sample('authored', 24),
            key('help', 'F1'), key('manual', 'F6'), sample('manual', 3), key('clip', 'F7'), sample('clip', 8),
            profiled=False,
        )
        self.assertEqual(result['side'], '')
        authored = result['authored'][-1]
        self.close(authored['params']['velocidade'], .16, 1e-5, authored)
        for frame, manual in ((authored, .16), (result['manual'][-1], .8), (result['clip'][-1], .8)):
            self.matches(frame, authored, gaze='Free', attention=None, wish_speed=None, routed=False)
            self.assertNotIn('perfil', frame, frame)
            self.assertGreater(frame['head_degrees'], 5, frame)
            for channel, expected in {'ia-medo': .37, 'ia-atencao': 1, 'ia-velocidade': .42, 'velocidade': manual}.items():
                self.close(frame['params'][channel], expected, 1e-5, frame)
        self.assertTrue(all(frame['delta_xz'] < MM for frame in result['manual']), result['manual'])
        final = result['clip'][-1]
        self.matches(final, authored, animation='passo-livre', andando=False)
        self.assertIsNotNone(final['root'], final)
        self.assertIs(final['root']['routed'], False, final)
        self.close(math.hypot(*final['root']['local']), ROOT_STEP, MM, final)
        self.close(final['delta_xz'], ROOT_STEP, MM, final)
        self.speed_budget(result['clip'])
        metrics('Projeto sem perfil', parametros=final['params'], olhar_graus=final['head_degrees'],
                raiz_m=final['delta_xz'])


if __name__ == '__main__':
    unittest.main()
