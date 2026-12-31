"""Personagem jogável (src/gameplay/playable.cpp) e a Exploration que o anda, no banco de prova `playable_probe.cpp`.

Rodar: `python3 -m unittest test_playable`. Compila com a build existente (ver test_creature.compile_probe).
Os números saem em float32 da engine; as comparações usam tolerância. Os olhos têm .03 m de folga: o balanço da cabeça
chega a .024 m vezes o esforço, que demora a zerar depois de uma corrida. O save do caso (`caso.jogador`) fica em test_case_save.py.
"""
from collections import namedtuple
import json
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory
import unittest

from test_creature import BLUEPRINT, ENGINE, compile_probe

SOURCES = ('src/gameplay/exploration.cpp', 'src/gameplay/playable.cpp', 'src/gameplay/footing.cpp', 'src/world/navigation.cpp', 'src/audio/acoustics.cpp',
           *BLUEPRINT, 'src/case/dialogue.cpp', 'src/gameplay/mark.cpp', 'tests/native/playable_probe.cpp')
GEAR = re.findall(r'VENN_GEAR\("([^"]+)"', (ENGINE / 'src/catalog/gear.inc').read_text(encoding='utf-8'))
DT = 1 / 60
SECOND = round(1 / DT)  # quadros de 1 s

Who = namedtuple('Who', 'id eye stoop walk run sneak sway first plays carries model')
Frame = namedtuple('Frame', 'feet eye')  # Posições (x, y, z) do pé e da câmera.

# Personagem da cena do teste de movimento: olhos, passos e corrida próprios; sem espingarda.
ANA = dict(plays=True, eye=1.2, stoop=.45, walk=1., run=2.5, sneak=.6, carries=[g for g in GEAR if g != 'espingarda'])
# O personagem de sempre do elenco: com o corpo do pacote (`model` vazio) e a espingarda; ou só com um corpo do elenco.
BANE = dict(id='bane', name='Bane', model='', armed=True)
VILA = dict(id='bane', name='Bane', model='vila', armed=False)


def walk(seconds, direction, *, sprint=False, crouch=False):
    """Um trecho do roteiro: `seconds` de movimento com a câmera olhando para a frente (+Z)."""
    return dict(olhar=[0, 1], andar=list(direction), correr=sprint, agachar=crouch, vezes=round(seconds / DT))


# Sete trechos de 1 s: andar, parar, correr, parar, agachar parado, andar agachado, parar agachado.
PLAN = [walk(1, (0, 1)), walk(1, (0, 0)), walk(1, (0, 1), sprint=True), walk(1, (0, 0)),
        walk(1, (0, 0), crouch=True), walk(1, (0, 1), crouch=True), walk(1, (0, 0), crouch=True)]


def who_of(fields):
    return Who(fields[0], *(float.fromhex(v) for v in fields[1:7]), fields[7] == '1', fields[8] == '1',
               set() if fields[9] == '-' else set(fields[9].split(',')), '' if fields[10] == '-' else fields[10])


def parse(text):
    result = dict(refused=False, who=None, exploration=None, frames=[])
    for line in text.splitlines():
        parts = line.split()
        if parts[0] == 'recusado':
            result['refused'] = True
        elif parts[0] == 'quem':
            result['who'] = who_of(parts[1:])
        elif parts[0] == 'exp':
            result['exploration'] = who_of(parts[1:])
        elif parts[0] == 'f':
            values = [float.fromhex(v) for v in parts[1:]]
            result['frames'].append(Frame(tuple(values[0:3]), tuple(values[3:6])))
    return result


def travelled(frames, first, ticks):
    """Metros andados no plano entre o pé antes do trecho e o pé no fim dele."""
    before = frames[first - 1].feet if first else (0., 0., 0.)
    after = frames[first + ticks - 1].feet
    return ((after[0] - before[0]) ** 2 + (after[2] - before[2]) ** 2) ** .5


def eye_at_end(frames, segment):
    """Altura dos olhos no último quadro do trecho `segment`, que dura um segundo."""
    return frames[(segment + 1) * SECOND - 1].eye[1]


class Playable(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = TemporaryDirectory()
        cls.probe = compile_probe(Path(cls.tmp.name) / 'playable', SOURCES, ('-iquote', ENGINE / 'src'))

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def ask(self, **request):
        done = subprocess.run([self.probe], input=json.dumps(request), capture_output=True, text=True, check=True)
        return parse(done.stdout)

    def test_without_players_and_empty_id_is_bane_with_all_gear(self):
        result = self.ask(sempre=BANE, quem='')
        who = result['who']
        self.assertFalse(result['refused'])
        self.assertEqual(who.id, 'bane')
        self.assertAlmostEqual(who.eye, 1.78, delta=1e-6)
        self.assertAlmostEqual(who.walk, 1.55, delta=1e-6)
        self.assertAlmostEqual(who.run, 3.75, delta=1e-6)
        self.assertAlmostEqual(who.sneak, .82, delta=1e-6)
        self.assertAlmostEqual(who.stoop, .70, delta=1e-6)
        self.assertFalse(who.plays)
        self.assertEqual(who.carries, set(GEAR))

    def test_scene_without_a_chosen_player_still_gives_bane(self):
        who = self.ask(sempre=BANE, players=dict(ana=dict(eye=1.6)), quem='')['who']
        self.assertEqual(who.id, 'bane')
        self.assertAlmostEqual(who.eye, 1.78, delta=1e-6)

    def test_usual_with_a_body_is_given_when_the_scene_chooses_nobody(self):
        who = self.ask(sempre=VILA, players=dict(ana=dict(eye=1.6)), quem='')['who']
        self.assertEqual((who.id, who.model), ('bane', 'vila'))
        self.assertNotIn('espingarda', who.carries)

    def test_scene_player_without_model_inherits_the_usual_body(self):
        who = self.ask(sempre=VILA, players=dict(ana=dict(eye=1.6)), quem='ana')['who']
        self.assertEqual((who.id, who.model), ('ana', 'vila'))

    def test_empty_id_gives_the_chosen_player(self):
        who = self.ask(players=dict(ana=dict(plays=True, eye=1.6), bea=dict(eye=1.5)), quem='')['who']
        self.assertEqual(who.id, 'ana')
        self.assertAlmostEqual(who.eye, 1.6, delta=1e-6)

    def test_explicit_id_beats_the_chosen_player(self):
        who = self.ask(players=dict(ana=dict(plays=True, eye=1.6), bea=dict(eye=1.5)), quem='bea')['who']
        self.assertEqual(who.id, 'bea')
        self.assertAlmostEqual(who.eye, 1.5, delta=1e-6)

    def test_unknown_id_is_refused(self):
        self.assertTrue(self.ask(players=dict(ana=dict(plays=True)), quem='ze')['refused'])

    def walk_plan(self):
        return self.ask(players=dict(ana=ANA), quem='ana', passos=PLAN)

    def test_walks_one_second_at_its_own_speeds(self):
        result = self.walk_plan()
        self.assertEqual(result['exploration'], result['who'])
        walked = [travelled(result['frames'], i * SECOND, SECOND) for i in range(len(PLAN))]
        self.assertAlmostEqual(walked[0], ANA['walk'], delta=1e-3)
        self.assertAlmostEqual(walked[2], ANA['run'], delta=1e-3)
        self.assertAlmostEqual(walked[5], ANA['sneak'], delta=1e-3)
        for still in (1, 3, 4, 6):
            self.assertAlmostEqual(walked[still], 0, delta=1e-6)

    def test_keeps_its_eyes_standing_and_crouched(self):
        frames = self.walk_plan()['frames']
        standing = ANA['eye']
        crouched = ANA['eye'] - ANA['stoop']
        self.assertAlmostEqual(eye_at_end(frames, 1), standing, delta=.03)
        self.assertAlmostEqual(eye_at_end(frames, 3), standing, delta=.03)
        self.assertAlmostEqual(eye_at_end(frames, 4), crouched, delta=.03)
        self.assertAlmostEqual(eye_at_end(frames, 6), crouched, delta=.03)

    def test_zero_sway_keeps_the_eye_at_the_same_height_at_rest_and_walking(self):
        plan = [walk(4, (0, 0)), walk(2, (0, 1)), walk(4, (0, 0))]
        steady, normal = [self.ask(players=dict(ana=dict(ANA, sway=sway)), quem='ana', passos=plan)['frames']
                          for sway in (0, 1)]
        self.assertEqual([frame.feet for frame in steady], [frame.feet for frame in normal])
        self.assertAlmostEqual(travelled(steady, 4 * SECOND, 2 * SECOND), 2 * ANA['walk'], delta=1e-3)
        for frame in steady:
            self.assertAlmostEqual(frame.eye[0], frame.feet[0], delta=1e-6)
            self.assertAlmostEqual(frame.eye[1] - frame.feet[1], ANA['eye'], delta=1e-6)
            self.assertAlmostEqual(frame.eye[2], frame.feet[2], delta=1e-6)
        normal_eye = [frame.eye[1] - frame.feet[1] for frame in normal]
        for section, minimum in ((normal_eye[:4 * SECOND], .006),
                                 (normal_eye[4 * SECOND:6 * SECOND], .025),
                                 (normal_eye[8 * SECOND:], .006)):
            self.assertGreater(max(section) - min(section), minimum)

    def test_without_espingarda_in_carries_it_cannot_be_carried(self):
        who = self.ask(players=dict(ana=ANA), quem='ana')['who']
        self.assertNotIn('espingarda', who.carries)
        self.assertIn('lanterna', who.carries)


if __name__ == '__main__':
    unittest.main()
