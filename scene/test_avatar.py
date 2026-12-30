"""Câmera sobre o ombro (src/animation/avatar.cpp) numa sala sintética: o corpo do jogador nunca some em terceira pessoa.

Compila `avatar_probe.cpp` com a build existente. Rodar: `python3 -m unittest test_avatar`.
"""
from collections import namedtuple
import json
import math
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

from test_creature import BLUEPRINT, ENGINE, compile_probe

SOURCES = ('src/animation/avatar.cpp', 'src/animation/hands.cpp', 'src/gameplay/exploration.cpp', 'src/gameplay/playable.cpp', 'src/gameplay/footing.cpp', 'src/world/navigation.cpp', 'src/audio/acoustics.cpp',
           *BLUEPRINT, 'src/case/dialogue.cpp', 'src/gameplay/mark.cpp', 'tests/native/avatar_probe.cpp')
# Corredor de 1,1 m ao longo de Z; em z = 5, abre numa sala; um cubículo de 0,9 m fica à parte.
WALLS = [[-.65, -5, -.55, 5], [.55, -5, .65, 5], [-6, 5, -.55, 5.1], [.55, 5, 6, 5.1], [-.65, -5.1, .65, -5],
         [9.45, -.55, 10.55, -.45], [9.45, .45, 10.55, .55], [9.45, -.55, 9.55, .55], [10.45, -.55, 10.55, .55]]
PLACES = dict(corredor=(0, 0), direita=(-.27, 0), esquerda=(.27, 0), fundo=(0, -4.7), cubiculo=(10, 0),
              canto=(5.7, 5.4), sala=(0, 10))
Frame = namedtuple('Frame', 'visible seen x y z clear')


def still(place, yaw, pitch, mode=0, frames=90):
    return [[*place, yaw, pitch, mode]] * frames


def looks():
    return [(place, yaw, pitch, mode) for place in PLACES for yaw in range(0, 360, 30)
            for pitch in (-80, -45, -15, 0, 30, 60) for mode in (0, 1)]


def run(probe, paths):
    text = subprocess.run([probe], input=json.dumps(dict(paredes=WALLS, percursos=paths)), capture_output=True,
                          text=True, check=True).stdout
    return [[Frame(*(float.fromhex(v) for v in line.split())) for line in part.splitlines()]
            for part in text.split('fim\n')[:-1]]


Gesto = namedtuple('Gesto', 'w0 w1 h0 h1 knob camera armed feet')


def gestures(probe, cases):
    text = subprocess.run([probe, 'gestos'], input=json.dumps(dict(gestos=cases)), capture_output=True,
                          text=True, check=True).stdout
    out = []
    for part in text.split('fim\n')[:-1]:
        rows = []
        for line in part.splitlines():
            v = [float.fromhex(x) for x in line.split()]
            rows.append(Gesto(v[0], v[1], tuple(v[2:5]), tuple(v[5:8]), tuple(v[8:11]), tuple(v[11:14]), bool(v[14]), tuple(v[15:18])))
        out.append(rows)
    return out


FirstPerson = namedtuple('FirstPerson', 'visible first camera eye w0 p0 w1 p1 front clear')


def first_person(probe, paths):
    text = subprocess.run([probe, 'primeira'], input=json.dumps(dict(paredes=WALLS, percursos=paths, balanco=0)),
                          capture_output=True, text=True, check=True).stdout
    out = []
    for part in text.split('fim\n')[:-1]:
        rows = []
        for line in part.splitlines():
            t = line.split()
            v = [float.fromhex(x) for x in t[2:]]
            rows.append(FirstPerson(bool(int(t[0])), bool(int(t[1])), tuple(v[0:3]), tuple(v[3:6]), v[6], tuple(v[7:10]),
                                    v[10], tuple(v[11:14]), tuple(v[14:17]), v[17]))
        out.append(rows)
    return out


class AvatarTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.probe = compile_probe(Path(cls.tmp.name) / 'agora', SOURCES, ('-iquote', ENGINE / 'src'))

    def test_body_shows_wherever_the_player_stands_and_looks(self):
        cases = looks()
        for case, frames in zip(cases, run(self.probe, [still(PLACES[p], *rest) for p, *rest in cases])):
            with self.subTest(case):
                self.assertTrue(all(f.visible for f in frames))
                self.assertGreater(min(f.clear for f in frames), -.01)  # A câmera não atravessa parede.

    def test_body_stays_in_the_picture_while_walking(self):
        # No cubículo de um metro a câmera não tem para onde ir.
        cases = [c for c in looks() if c[0] in ('corredor', 'direita', 'esquerda', 'canto', 'sala') and not c[3]]
        for case, frames in zip(cases, run(self.probe, [still(PLACES[p], *rest) for p, *rest in cases])):
            with self.subTest(case):
                self.assertGreater(frames[-1].seen, 0)

    def test_armed_stride_follows_distance_not_held_input(self):
        def frames(walls, sprint=False):
            text = subprocess.run([self.probe, 'andar-armado'], input=json.dumps(dict(paredes=walls, correr=sprint)),
                                  capture_output=True, text=True, check=True).stdout
            return [tuple(map(float.fromhex, line.split())) for line in text.splitlines()]

        free, blocked = frames([]), frames([[-3, .8, 3, .9]])
        self.assertEqual(free[29][1:], (0, 0, 0))
        self.assertGreater(free[60][2], .98)
        self.assertEqual(free[70], free[69])  # Pausar não muda a pose.
        for a, b in zip(free[90:], free[91:]):
            self.assertAlmostEqual((b[1] - a[1]) % 1, (b[0] - a[0]) / 1.5, places=5)
        self.assertEqual(free[-1][2], 0)
        self.assertEqual(free[205], free[-1])  # Parado, a fase e a mistura não correm.
        self.assertGreater(blocked[46][2], .98)
        self.assertLess(blocked[130][0], .8)
        self.assertEqual(blocked[130][2], 0)
        self.assertEqual(blocked[130], blocked[170])  # Com o botão ainda apertado.

        sprint = frames([], sprint=True)
        self.assertEqual(sprint[79][3], 0)
        self.assertTrue(0 < sprint[80][3] < .15)  # Arranca sem trocar de pose num quadro.
        self.assertGreater(sprint[110][3], .98)
        self.assertGreater(sprint[110][0] - sprint[109][0], 2 * (free[110][0] - free[109][0]))
        self.assertTrue(.85 < sprint[135][3] < 1)
        self.assertEqual(sprint[155][3], 0)  # Volta a andar sem zerar a passada.
        for a, b in zip(sprint[75:158], sprint[76:159]):
            self.assertAlmostEqual((b[1] - a[1]) % 1, (b[0] - a[0]) / 1.5, places=5)
        self.assertEqual(sprint[-1][2:], (0, 0))

    def test_drawn_sights_follow_shot_drift_without_shaking_camera(self):
        result = subprocess.run([self.probe, 'mirar-armado'], capture_output=True, text=True, check=True).stdout
        poses = [tuple(map(float.fromhex, line.split())) for line in result.splitlines()]
        self.assertLess(poses[0][0], -.01)
        self.assertGreater(poses[2][0], .008)
        self.assertEqual(poses[1][:3], (0, 0, 1))  # Sem desvio ao prender a respiração.
        for x, y, z, cx, cy, cz, rx, ry, fov in poses:
            self.assertEqual((cx, cy, cz), (0, 0, 1))
            depth = z * math.tan(fov * .5)
            # O retículo projeta um alvo em profundidade; tolera a paralaxe subpixel da câmera.
            self.assertAlmostEqual(rx, .5 - .5 * x / (depth * (16/9)), delta=.00025)
            self.assertAlmostEqual(ry, .5 - .5 * y / depth, delta=.00025)

    def test_wall_on_one_shoulder_moves_the_camera_to_the_other(self):
        # Olhando para +Z, a direita do jogador é -X; a parede está encostada nela.
        blocked = run(self.probe, [still((-.27, 0), 0, 0)])[0][-1]
        self.assertGreater(blocked.x, -.27 + .3)

    def test_turning_and_walking_never_blinks_or_jumps(self):
        walk = [[.27 * math.sin(i / 40), -4 + i / 45, 8 * math.sin(i / 25), -10, 0] for i in range(600)]
        turn = [[0, 0, i, -20, 0] for i in range(720)]
        for name, frames in zip(('andar', 'girar'), run(self.probe, [walk, turn])):
            with self.subTest(name):
                self.assertTrue(all(f.visible for f in frames))
                jumps = [math.dist(a[2:5], b[2:5]) for a, b in zip(frames, frames[1:])]
                self.assertLess(max(jumps), .3)

    def test_conversation_still_uses_the_eye(self):
        path = still((0, 10), 0, 0) + still((0, 10), 0, 0, 2) + still((0, 10), 0, 0)
        frames = run(self.probe, [path])[0]
        self.assertFalse(frames[179].visible)
        self.assertTrue(frames[-1].visible)

    def test_hand_holds_the_knob_while_the_door_swings(self):
        # Começa mais perto: com o início antigo o puxador sai do alcance com o peso ainda cheio.
        rows = gestures(self.probe, [dict(porta=True, acao='interagir', inicio=[0, .4], quadros=120)])[0]
        held = [r for r in rows if max(r.w0, r.w1) > .99]
        self.assertTrue(held)
        for r in held:
            hand = r.h0 if r.w0 >= r.w1 else r.h1
            self.assertLess(math.dist(hand, r.knob), 1e-3)

    def test_grasp_starts_and_holds_at_the_edge_of_reach(self):
        # Olho a 1,6–1,75 m do puxador: o ato começa no mesmo quadro do caso perto, a mão ganha peso e volta a zero.
        # A sonda não imprime o ombro, então o alvo limitado a touchReach não é conferido aqui.
        def first_weighted(rows):
            return next((i for i, r in enumerate(rows) if max(r.w0, r.w1) > 0), None)

        control = gestures(self.probe, [dict(porta=True, acao='interagir', inicio=[0, -.1], quadros=120)])[0]
        zs = (-.623, -.66)
        for z, rows in zip(zs, gestures(self.probe, [dict(porta=True, acao='interagir', inicio=[0, z], quadros=120) for z in zs])):
            with self.subTest(z=z):
                self.assertTrue(1.6 <= math.dist((0, 1.6, z), rows[0].knob) <= 1.75)
                weights = [max(r.w0, r.w1) for r in rows]
                self.assertEqual(first_weighted(rows), first_weighted(control))
                self.assertGreater(max(weights), .9)
                self.assertEqual(weights[-1], 0)
                self.assertTrue(all(abs(a - b) <= .15 for a, b in zip(weights, weights[1:])))

    def test_camera_is_the_same_with_and_without_the_hand_on_the_knob(self):
        with_hand, without = gestures(self.probe, [dict(porta=True, acao='interagir', quadros=120), dict(porta=True, acao='interagir', oculto=True, quadros=120)])
        self.assertTrue(all(a.camera == b.camera for a, b in zip(with_hand, without)))

    def test_first_person_grasp_reaches_a_knob_beyond_touch_reach(self):
        # Preso à câmera, o braço estica até o puxador: com peso cheio, o alvo cai no puxador. Começa a cerca de 1,45 m do
        # ombro (além de touchReach, 1,26 m); a porta leva o puxador para longe, então só há quadros de peso cheio logo depois da entrada.
        rows = gestures(self.probe, [dict(porta=True, acao='interagir', inicio=[0, -.4], primeira=True, quadros=120)])[0]
        full = [r for r in rows if max(r.w0, r.w1) > .9999]
        self.assertTrue(full)
        for r in full:
            hand = r.h0 if r.w0 >= r.w1 else r.h1
            self.assertLess(math.dist(hand, r.knob), 1e-3)

    def test_third_person_grasp_still_stops_short_of_a_knob_beyond_touch_reach(self):
        rows = gestures(self.probe, [dict(porta=True, acao='interagir', inicio=[0, -.66], quadros=120)])[0]
        full = [r for r in rows if max(r.w0, r.w1) > .99]
        self.assertTrue(full)
        for r in full:
            hand = r.h0 if r.w0 >= r.w1 else r.h1
            self.assertGreater(math.dist(hand, r.knob), .1)

    def test_first_person_camera_is_the_same_with_and_without_a_stretched_grasp(self):
        with_hand, without = gestures(self.probe, [dict(porta=True, acao='interagir', inicio=[0, -.66], primeira=True, quadros=120),
                                                   dict(porta=True, acao='interagir', inicio=[0, -.66], primeira=True, oculto=True, quadros=120)])
        self.assertTrue(any(max(r.w0, r.w1) > .99 for r in with_hand))
        self.assertTrue(all(a.camera == b.camera for a, b in zip(with_hand, without)))

    def test_drag_puts_both_hands_on_the_table_and_releases_them(self):
        rows = gestures(self.probe, [dict(mesa=True, acao='arrastar', olhar=-35, quadros=180)])[0]
        dragging = [r for r in rows[:90] if min(r.w0, r.w1) > .9]
        self.assertTrue(dragging)
        self.assertFalse(any(r.armed for r in dragging))
        last = rows[-1]
        self.assertEqual((last.w0, last.w1), (0, 0))
        self.assertTrue(last.armed)

    def test_wall_brace_uses_only_the_left_hand_while_the_gun_is_holstered(self):
        rows = gestures(self.probe, [dict(paredes=[[.4, -2, .5, .4]], quadros=120)])[0]
        self.assertGreater(max(r.w0 for r in rows), .9)
        self.assertTrue(all(r.w1 == 0 for r in rows))

    def test_aiming_keeps_both_hands_off(self):
        rows = gestures(self.probe, [dict(porta=True, acao='interagir', mira=True, quadros=60)])[0]
        self.assertTrue(all(r.w0 == 0 and r.w1 == 0 and r.armed for r in rows))

    def test_hand_weights_change_without_jumps(self):
        cases = [dict(porta=True, acao='interagir', quadros=120), dict(mesa=True, acao='arrastar', olhar=-35, quadros=180),
                 dict(paredes=[[.4, -2, .5, .4]], quadros=120)]
        for rows in gestures(self.probe, cases):
            for a, b in zip(rows, rows[1:]):
                self.assertLess(abs(a.w0 - b.w0), .15)
                self.assertLess(abs(a.w1 - b.w1), .15)

    def test_press_and_take_out_of_a_step_do_not_reach_or_move_the_body(self):
        # Alvo a 2,5 m: nenhum passo alcança; sem peso nas mãos e a câmera igual à de quem não age.
        far = dict(alvo=[0, 1.2, 2.5], quadros=60)
        control, press, take = gestures(self.probe, [dict(quadros=60), dict(far, usar='press'), dict(far, usar='take')])
        for name, rows in (('press', press), ('take', take)):
            with self.subTest(name):
                self.assertTrue(all(max(r.w0, r.w1) == 0 for r in rows))
                self.assertEqual([r.camera for r in rows], [r.camera for r in control])

    def test_press_that_needs_a_step_reaches_when_the_path_is_clear(self):
        # Alvo a 1,1 m à frente: a mão precisa de cerca de .42 m de passo, até o limite de .5 m; o caminho está livre.
        rows = gestures(self.probe, [dict(alvo=[0, 1.2, 1.1], usar='press', quadros=60)])[0]
        self.assertGreater(max(max(r.w0, r.w1) for r in rows), .99)

    def test_work_takes_both_hands_and_steps_the_body_when_the_path_is_clear(self):
        # Ponto a 1,1 m à frente e .33 m de altura: o passo necessário passa de .5 m, e o corpo anda até ele.
        control, rows = gestures(self.probe, [dict(alvo=[0, .33, 1.1], armado=False, quadros=120),
                                              dict(alvo=[0, .33, 1.1], armado=False, trabalho=True, quadros=120)])
        self.assertTrue(any(min(r.w0, r.w1) > .99 for r in rows))
        self.assertGreater(math.dist(rows[-1].feet, control[-1].feet), .5)
        self.assertTrue(all(math.dist(a.feet, b.feet) <= 2.4 / 60 for a, b in zip(rows, rows[1:])))
        self.assertTrue(all(a.camera == b.camera for a, b in zip(rows, control)))

    def test_take_from_the_floor_reaches_with_kneeling(self):
        # Coleta no chão (y = 0) a .77 m à frente, com o olho do Bane a 1,78 m: o joelho baixa o ombro e a mão alcança.
        rows = gestures(self.probe, [dict(alvo=[0, 0, .77], armado=False, usar='take', olho=1.78, quadros=120)])[0]
        self.assertGreater(max(max(r.w0, r.w1) for r in rows), .99)
        # O Take começa no quadro 5; .80 s depois a mão ainda está no ponto do chão, com peso cheio.
        r = rows[5 + 48]
        hand = r.h0 if r.w0 >= r.w1 else r.h1
        self.assertGreater(max(r.w0, r.w1), .99)
        self.assertLess(math.dist(hand, (0, 0, .77)), .01)

    def test_work_behind_a_wall_takes_no_weight_and_the_body_stays(self):
        control, rows = gestures(self.probe, [dict(alvo=[0, .33, 1.1], armado=False, quadros=120),
                                              dict(alvo=[0, .33, 1.1], armado=False, trabalho=True, paredes=[[-1, .5, 1, .6]], quadros=120)])
        self.assertTrue(all(max(r.w0, r.w1) == 0 for r in rows))
        self.assertTrue(all(math.dist(r.feet, control[-1].feet) < 1e-6 for r in rows))

    def test_work_glides_when_the_body_starts_walking_mid_rescue(self):
        # Socorro a 1,1 m com o corpo parado; a partir do quadro 90 ele anda. O passo desliza e volta a zero.
        control, rows = gestures(self.probe, [dict(alvo=[0, .33, 1.1], armado=False, andar=90, quadros=180),
                                              dict(alvo=[0, .33, 1.1], armado=False, trabalho=True, andar=90, quadros=180)])
        offsets = [tuple(a - b for a, b in zip(r.feet, c.feet)) for r, c in zip(rows, control)]
        self.assertGreater(max(math.dist(o, (0, 0, 0)) for o in offsets), .5)
        self.assertTrue(all(math.dist(o1, o0) <= 2.4 / 60 for o0, o1 in zip(offsets, offsets[1:])))
        self.assertLess(math.dist(offsets[-1], (0, 0, 0)), 1e-6)

    def test_work_rooted_in_first_person_reaches_without_walking(self):
        # Corpo preso à câmera em primeira pessoa: as mãos de Work chegam ao ponto, mas o corpo não anda.
        rows = gestures(self.probe, [dict(alvo=[0, .33, 1.1], armado=False, trabalho=True, primeira=True, quadros=120)])[0]
        self.assertTrue(any(min(r.w0, r.w1) > .99 for r in rows))
        self.assertTrue(all(math.dist(r.feet, rows[0].feet) < 1e-6 for r in rows))

    def test_work_lets_go_when_the_body_walks_away(self):
        # Trabalho a meio metro; o corpo anda para trás a partir do quadro 60. A mão solta e não volta a pegar.
        rows = gestures(self.probe, [dict(alvo=[0, 1.0, .5], trabalho=True, andar=60, quadros=240)])[0]
        self.assertGreater(max(max(r.w0, r.w1) for r in rows[:60]), .99)
        after = [max(r.w0, r.w1) for r in rows[60:]]
        self.assertTrue(all(b <= a + 1e-6 for a, b in zip(after, after[1:])))
        self.assertEqual((rows[-1].w0, rows[-1].w1), (0, 0))

    def test_first_person_camera_sits_on_the_eye_and_hidden_body_stays_out(self):
        # Sem balanço, a câmera é o próprio olho; escondido, o corpo não aparece em lugar nenhum.
        cases = [(p, y, pi) for p, y, pi, m in looks() if m == 0]
        paths = [still(PLACES[p], y, pi, 0, 60) for p, y, pi in cases] + [still(PLACES[p], y, pi, 2, 60) for p, y, pi in cases]
        results = first_person(self.probe, paths)
        for case, frames in zip(cases, results[:len(cases)]):
            with self.subTest(case, modo=0):
                self.assertTrue(all(f.visible and f.first for f in frames))
                self.assertTrue(all(math.dist(f.camera, f.eye) < .02 and f.camera == f.eye for f in frames))
                self.assertGreater(min(f.clear for f in frames), -.001)
        for case, frames in zip(cases, results[len(cases):]):
            with self.subTest(case, modo=2):
                self.assertFalse(any(f.visible for f in frames))


if __name__ == '__main__':
    unittest.main()
