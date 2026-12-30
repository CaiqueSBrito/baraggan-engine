"""Apoio de quem anda (src/gameplay/footing.cpp) na Exploration de verdade, numa sala sintética com som falso.

Compila `footing_probe.cpp` com a build existente; a versão de antes do apoio sai do histórico (`git archive`).
Rodar: `python3 -m unittest test_footing`. Tabela de parada e virada: `python3 -c "import test_footing as t; ..."`.
"""
from collections import namedtuple
import io
import json
import math
import subprocess
import tarfile
from tempfile import TemporaryDirectory
from pathlib import Path
import unittest

from test_creature import BLUEPRINT, ENGINE, compile_probe

SOURCES = ('src/gameplay/exploration.cpp', 'src/gameplay/playable.cpp', 'src/gameplay/footing.cpp', 'src/world/navigation.cpp', 'src/audio/acoustics.cpp', *BLUEPRINT,
           'src/case/dialogue.cpp', 'src/gameplay/mark.cpp', 'tests/native/footing_probe.cpp')
LEGACY = 'be7b8a2378ea3b99001f5f7a944b880f42e8a863'  # Último commit sem apoio de quem anda.
DT = 1 / 60
SLIPS = (0., .3, .55, .8, 1.)
CRATE = [-.2, 3., .2, 3.4, 0, .25]  # Caixa baixa à frente do jogador, que tropeça nela.
FRAGMENTS = [[x - .04, 2. + .25 * i - .04, x + .04, 2. + .25 * i + .04, 0, .03]
             for x in (-.5, -.25, 0, .25, .5) for i in range(152)]
MESA = dict(mesa=[-.5, 3., .5, 3.6, 0, .75])
RUG = dict(tapete=[-1., 2., 1., 4., 0, .02])
SKIRTING = dict(fixos=[[-2., 3., 2., 3.1, 0, .1]])

Run = namedtuple('Run', 'frames slips audio')


def walk(seconds, direction, *, sprint=False, crouch=False, look=(0, 1)):
    """Um trecho do roteiro: `seconds` de movimento com a câmera olhando para `look`."""
    return dict(olhar=list(look), andar=list(direction), correr=sprint, agachar=crouch, vezes=round(seconds / DT))


def plan(passos, **extra):
    return dict(passos=passos, **extra)


def mancha(slip):
    return [dict(centro=[0, 0, 0], raio=30., escorregar=slip)]


def turn_plan(slip):
    return plan([walk(3., (0, 1), sprint=True), walk(5., (1, 0), sprint=True)], manchas=mancha(slip))


def stop_plan(slip):
    return plan([walk(3., (0, 1), sprint=True), walk(4., (0, 0))], manchas=mancha(slip))


def parse(text):
    frames, slips, audio = [], [], None
    for line in text.splitlines():
        parts = line.split()
        if parts[0] == 'audio':
            audio = tuple(int(v) for v in parts[1:])
        elif parts[0] == 'slip':
            slips.append(float.fromhex(parts[1]))
        else:
            frames.append([float.fromhex(v) for v in parts])
    return Run(frames, slips, audio)


def run(probe, roteiro):
    done = subprocess.run([probe], input=json.dumps(roteiro), capture_output=True, text=True, check=True)
    return parse(done.stdout)


def disp(frames, k):
    """Deslocamento no plano (x, z) feito entre o quadro k-1 e o k."""
    return frames[k][0] - frames[k - 1][0], frames[k][2] - frames[k - 1][2]


def stop_distance(frames, start=180):
    """Caminho percorrido desde a soltura do movimento (quadro `start`) até parar de vez (menos de .02 m/s)."""
    total = 0.
    for k in range(start, len(frames)):
        n = math.hypot(*disp(frames, k))
        total += n
        if n / DT < .02:
            return total
    return math.inf


def turn_time(frames, target, start=180):
    """Segundos desde a virada até o deslocamento apontar a menos de 5° do alvo."""
    for k in range(start, len(frames)):
        dx, dz = disp(frames, k)
        n = math.hypot(dx, dz)
        if n < 1e-9:
            continue
        if (dx * target[0] + dz * target[1]) / n >= math.cos(math.radians(5)):
            return (k - start + 1) * DT
    return math.inf


def turn_target(probe):
    """Direção da virada: o deslocamento do quadro 200 no piso seco, quando a virada já está feita."""
    dx, dz = disp(run(probe, turn_plan(0)).frames, 200)
    n = math.hypot(dx, dz)
    return dx / n, dz / n


def table(probe):
    """Linhas (slip, distância de parada em m, tempo de virada em s) para `SLIPS`."""
    target = turn_target(probe)
    return [(s, stop_distance(run(probe, stop_plan(s)).frames), turn_time(run(probe, turn_plan(s)).frames, target))
            for s in SLIPS]


def trips(frames):
    """Quadros em que o tropeço começou: a reação passa de 0 para algo positivo."""
    return [k for k in range(1, len(frames)) if frames[k][6] > 0 and frames[k - 1][6] == 0]


class Footing(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = TemporaryDirectory()
        cls.root = Path(cls.tmp.name)
        cls.probe = compile_probe(cls.root / 'agora', SOURCES, ('-iquote', ENGINE / 'src'))

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    @classmethod
    def legacy_probe(cls):
        """Versão de antes do apoio, de `git archive` do commit LEGACY; pula se o histórico não tiver o commit."""
        if not hasattr(cls, '_legacy'):
            shown = subprocess.run(['git', 'archive', LEGACY, 'engine/venn'], cwd=ENGINE.parent,
                                   capture_output=True)
            if shown.returncode:
                raise unittest.SkipTest(f'o histórico não tem {LEGACY[:8]}')
            old = cls.root / 'antes'
            old.mkdir()
            with tarfile.open(fileobj=io.BytesIO(shown.stdout)) as tar:
                tar.extractall(old)
            venn = old / 'engine' / 'venn'
            cls._legacy = compile_probe(cls.root / 'antes-build',
                                        (venn / 'exploration.cpp', venn / 'navigation.cpp', venn / 'acoustics.cpp',
                                         venn / 'blueprint.cpp', venn / 'dialogue.cpp', ENGINE / 'tests/native/footing_probe.cpp'),
                                        ('-DLEGACY', '-iquote', venn, '-I', venn))
        return cls._legacy

    def test_dry_floor_walks_the_same_as_before_the_footing(self):
        roteiro = plan([walk(2., (0, 1), sprint=True), walk(2., (1, 0)), walk(1.5, (0, -1), crouch=True),
                        walk(1., (-1, 0), sprint=True), walk(1., (1, 1), sprint=True),
                        walk(1., (.0, 1), sprint=True, look=(1, 1))], **MESA, **RUG)
        now, before = run(self.probe, roteiro), run(self.legacy_probe(), roteiro)
        self.assertEqual([f[:6] for f in now.frames], before.frames)

    def test_slick_runs_are_deterministic(self):
        first, second = run(self.probe, stop_plan(1.)), run(self.probe, stop_plan(1.))
        self.assertEqual(first, second)

    def test_wet_stop_takes_longer_than_dry_stop(self):
        distances = [stop_distance(run(self.probe, stop_plan(s)).frames) for s in SLIPS]
        self.assertTrue(all(math.isfinite(d) for d in distances), distances)
        self.assertEqual(distances, sorted(distances))
        self.assertGreater(distances[-1], distances[0])

    def test_wet_turn_takes_longer_than_dry_turn(self):
        target = turn_target(self.probe)
        times = [turn_time(run(self.probe, turn_plan(s)).frames, target) for s in SLIPS]
        self.assertTrue(all(math.isfinite(t) for t in times), times)
        self.assertEqual(times, sorted(times))
        self.assertGreater(times[-1], times[0])

    def test_steady_walk_on_slick_floor_is_quiet(self):
        for crouch in (False, True):
            roteiro = plan([walk(3., (0, 1), crouch=crouch), walk(2., (1, 0), crouch=crouch)])
            dry = run(self.probe, roteiro)
            slick = run(self.probe, {**roteiro, 'manchas': mancha(1.)})
            self.assertEqual([f[:6] for f in slick.frames], [f[:6] for f in dry.frames])
            self.assertTrue(all(f[6] == 0 and f[7] == 0 for f in slick.frames))
            self.assertEqual(slick.audio[1], 0)
            self.assertEqual(slick.audio[0], dry.audio[0])

    def test_sprint_into_a_crate_trips_once_and_then_stays_put(self):
        r = run(self.probe, plan([walk(6., (0, 1), sprint=True)], caixas=[CRATE]))
        trip = trips(r.frames)
        self.assertEqual(len(trip), 1)
        self.assertEqual(r.audio[1], 1)
        self.assertLess(abs(r.frames[-1][2] - r.frames[trip[0] + 120][2]), 1e-3)

    def test_walking_or_crouching_past_a_crate_does_not_trip(self):
        for crouch in (False, True):
            r = run(self.probe, plan([walk(4., (0, 1), crouch=crouch)], caixas=[CRATE]))
            self.assertEqual(trips(r.frames), [])
            self.assertGreater(r.frames[-1][2], 2.5)

    def test_sprinting_in_place_against_a_crate_does_not_trip(self):
        r = run(self.probe, plan([walk(3., (0, 1), sprint=True)], caixas=[CRATE], inicio=[0, 2.74]))
        self.assertEqual(trips(r.frames), [])

    def test_loose_fragments_trip_no_more_often_than_every_2_5_seconds(self):
        r = run(self.probe, plan([walk(10., (0, 1), sprint=True)], caixas=FRAGMENTS))
        trip = trips(r.frames)
        self.assertGreaterEqual(len(trip), 3)
        for before, after in zip(trip, trip[1:]):
            self.assertGreaterEqual((after - before) * DT, 2.5 - 1e-6)
        self.assertEqual(r.audio[1], len(trip))

    def test_skirting_mesa_and_rug_do_not_trip(self):
        cases = [(plan([walk(4., (0, 1), sprint=True)], **SKIRTING), lambda z: z > 2.5),
                 (plan([walk(4., (0, 1), sprint=True)], **MESA), lambda z: z > 2.5),
                 (plan([walk(4., (0, 1), sprint=True)], **RUG), lambda z: z > 4.)]
        for roteiro, far_enough in cases:
            r = run(self.probe, roteiro)
            self.assertEqual(trips(r.frames), [])
            self.assertTrue(far_enough(r.frames[-1][2]), r.frames[-1])

    def test_slabs_cover_the_wet_floor_only_where_they_roof_it(self):
        consultas = [dict(pe=[40, 0, 0], umidade=1.), dict(pe=[30, 0, 0], umidade=1.),
                     dict(pe=[0, 0, 0], umidade=1.), dict(pe=[40, 0, 0], umidade=0.)]
        r = run(self.probe, plan([], lajes=[[25., -5., 35., 5., 2.5, 2.7]], consultas=consultas))
        for got, want in zip(r.slips, [.2, 0, 0, 0]):
            self.assertAlmostEqual(got, want, places=6)

    def test_floor_slip_of_the_room_applies_inside_it(self):
        r = run(self.probe, plan([], piso=.4, consultas=[dict(pe=[0, 0, 0], umidade=1.)]))
        self.assertAlmostEqual(r.slips[0], .4, places=6)

    def test_slick_spots_are_only_where_the_map_says(self):
        spot = [dict(centro=[10, 0, 10], raio=2., escorregar=.6)]
        consultas = [dict(pe=[10, 0, 10], umidade=0.), dict(pe=[10, 0, 13], umidade=0.),
                     dict(pe=[10, .5, 10], umidade=0.)]
        r = run(self.probe, plan([], manchas=spot, consultas=consultas))
        for got, want in zip(r.slips, [.6, 0, 0]):
            self.assertAlmostEqual(got, want, places=6)

    def test_sprint_across_one_slick_patch_gives_one_jolt_and_then_recovers(self):
        for radius in (.6, 2.2):
            spot = [dict(centro=[0, 0, 3.], raio=radius, escorregar=.8)]
            slick = run(self.probe, plan([walk(3., (0, 1), sprint=True)], manchas=spot))
            dry = run(self.probe, plan([walk(3., (0, 1), sprint=True)]))
            jolts = [k for k, f in enumerate(slick.frames) if f[7] > 0]
            self.assertEqual(len(jolts), 1, (radius, jolts))
            self.assertTrue(.3 <= slick.frames[jolts[0]][7] <= .8, slick.frames[jolts[0]])
            for got, want in zip(disp(slick.frames, len(slick.frames) - 1), disp(dry.frames, len(dry.frames) - 1)):
                self.assertAlmostEqual(got, want, places=3)

    def test_walking_across_one_slick_patch_gives_no_jolt(self):
        spot = [dict(centro=[0, 0, 3.], raio=2.2, escorregar=.8)]
        r = run(self.probe, plan([walk(4., (0, 1))], manchas=spot))
        self.assertEqual([k for k, f in enumerate(r.frames) if f[7] > 0], [])

    def test_small_fixed_piece_trips_like_a_crate(self):
        r = run(self.probe, plan([walk(6., (0, 1), sprint=True)], fixos=[CRATE]))
        self.assertEqual(len(trips(r.frames)), 1)
        self.assertEqual(r.audio[1], 1)

    def test_embedded_step_does_not_trip(self):
        step = [-.2, 3., .2, 3.4, -.05, .16]
        r = run(self.probe, plan([walk(6., (0, 1), sprint=True)], fixos=[step]))
        self.assertEqual(trips(r.frames), [])
        self.assertGreater(r.frames[-1][2], 2.5)


if __name__ == '__main__':
    unittest.main()
