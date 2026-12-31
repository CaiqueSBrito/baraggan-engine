"""Som do espaço (acoustics.cpp e audio.cpp): medida dos cômodos, cauda, passos por superfície e mistura sem placa.

Compila `audio_probe.cpp` em pasta temporária, como test_creature.py, e toca clipes sintéticos.
"""
import json
import os
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory
import unittest

import numpy as np

from acoustics import MATERIALS
import test_creature
from voices import CLIP_HEADER, MAGIC, STREAM_HEADER

SOURCES = ('src/audio/acoustics.cpp', 'src/gameplay/exploration.cpp', 'src/gameplay/playable.cpp', 'src/audio/audio.cpp', 'tests/native/audio_probe.cpp')
RATE = 48000
FRAME = 800  # Amostras de um quadro de 60 Hz.
STONE, WOOD, GLASS, CLOTH, METAL = range(len(MATERIALS))
BATH, LIVING, OUT = [1.5, 1.6, 1.5], [5.5, 1.6, 4.], [5.5, 1.6, -6.]
BANDS = 250, 1000, 4000

STEPS = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
         118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
         1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
         6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
         32767]


def ima(pcm, align=256):
    """IMA ADPCM mono, como o pacote guarda: blocos com a primeira amostra no cabeçalho."""
    count, index, out = (align - 4) * 2 + 1, 50, bytearray()
    for start in range(0, len(pcm), count):
        block = pcm[start:start + count]
        value = int(block[0])
        out += struct.pack('<hBB', value, index, 0)
        nibbles = []
        for wanted in block[1:]:
            step, gap = STEPS[index], int(wanted) - value
            code = 8 * (gap < 0) | min(7, abs(gap) * 4 // step)
            move = (step >> 3) + (code & 1) * (step >> 2) + (code >> 1 & 1) * (step >> 1) + (code >> 2 & 1) * step
            value = max(-32768, min(32767, value - move if code & 8 else value + move))
            index = max(0, min(88, index + (-1 if code & 7 < 4 else 2 * (code & 7) - 6)))
            nibbles.append(code)
        nibbles += [0] * (align * 2 - 8 - len(nibbles))
        out += bytes(a | b << 4 for a, b in zip(nibbles[::2], nibbles[1::2]))
    return align, bytes(out)


def pack(folder, clips, voices=()):
    data = STREAM_HEADER.pack(MAGIC, len(clips) + len(voices))
    for name, samples in clips.items():
        align, body = ima(np.round(np.clip(samples, -1, 1) * 32000).astype(int).tolist())
        data += CLIP_HEADER.pack(0, 255, len(name), RATE, len(samples), align, 0, len(body)) + name.encode() + body
    for name, samples, mouth in voices:
        align, body = ima(np.round(np.clip(samples, -1, 1) * 32000).astype(int).tolist())
        data += CLIP_HEADER.pack(1, 0, len(name), RATE, len(samples), align, 0, len(body)) + name.encode() + body
        data += mouth.astype('u1').tobytes()
    (folder / 'audio.pack').write_bytes(data)


def clips():
    """Ruído branco, cujo espectro mostra o que o mixer fez, e um tom próprio para cada tipo de passo."""
    noise = np.random.default_rng(7).uniform(-1, 1, RATE)

    def knock(tone, level):
        time = np.arange(4800) / RATE
        return level * (.8 * np.sin(2 * np.pi * tone * time) + .2 * noise[:4800]) * (1 - time / .1)
    return dict(estalo=noise[:240] * .9, chiado=noise * .5, step_tile=knock(2800, .2), step_wood=knock(700, .5),
                step_ground=knock(200, 1), field_impact_metal=knock(1500, .8), creature_crawl=noise[:9600] * .7,
                floorboard_creak_slow=noise[:24000] * .4, rain_loop=noise * .35,
                thunder_distant=noise[:12000] * .50)


def house():
    """Banheiro de alvenaria e sala com tapete e estofado, ligados por uma porta, sob laje e com uma janela."""
    bodies, materials = [], []

    def box(x0, z0, x1, z1, bottom, top, material):
        bodies.append([(x0+x1)/2, (z0+z1)/2, (x1-x0)/2, (z1-z0)/2, 1, 0, bottom, top])
        materials.append(material)
    bodies.append([3, 1.5, .45, .02, 0, 1, .01, 2.1])        # 0: porta entre os dois.
    materials.append(WOOD)
    box(5, 3, 6, 3.6, 0, .5, WOOD)                           # 1 a 4: lugares fixos de Room.
    box(3.4, 5, 4.2, 5.8, 0, 1, CLOTH)
    box(4, 2, 7.2, 5, 0, .02, CLOTH)
    box(7.2, 5.4, 7.8, 5.9, 0, .8, WOOD)
    box(4.2, .15, 6.4, 1, 0, .9, CLOTH)                      # 5: sofá.
    box(7.7, 2, 7.95, 4, 0, 2.2, METAL)                      # 6: armário de metal na parede.
    box(2.95, 0, 3.05, 1.05, 0, 2.8, STONE)                  # 7 a 9: divisória e verga.
    box(2.95, 1.95, 3.05, 6, 0, 2.8, STONE)
    box(2.95, 1.05, 3.05, 1.95, 2.1, 2.8, STONE)
    box(-.2, -.2, 8.2, 0, 0, 2.8, STONE)                     # 10 a 12: norte, oeste e leste.
    box(-.2, 0, 0, 6.2, 0, 2.8, STONE)
    box(8, 0, 8.2, 6.2, 0, 2.8, STONE)
    box(0, 3, 2.95, 3.1, 0, 2.8, STONE)                      # 13: fundo do banheiro.
    box(3.05, 6, 4.5, 6.2, 0, 2.8, STONE)                    # 14 a 17: sul da sala, com o vão da janela.
    box(6.5, 6, 8.2, 6.2, 0, 2.8, STONE)
    box(4.5, 6, 6.5, 6.2, 0, .9, STONE)
    box(4.5, 6, 6.5, 6.2, 2.1, 2.8, STONE)
    return dict(portas=1, corpos=bodies, materiais=materials, vidros=[[5.5, 6.1, 1, .004, 1, 0, .9, 2.1]],
                lajes=[[-.2, -.2, 8.2, 6.2, -.12, 0], [-.2, -.2, 8.2, 6.2, 2.8, 2.9]],
                zonas=[[0, 0, 3, 3, 0], [3, 0, 8, 6, 0]], pisos=[STONE, WOOD])


def yard():
    """A casa e, longe dela, um beco entre dois muros e uma garagem de três paredes sob laje."""
    home = house()
    for x0, z0, x1, z1 in ((19, -8, 19.2, 8), (21.2, -8, 21.4, 8),
                           (40, -3, 40.2, 3), (44, -3, 44.2, 3), (40, 3, 44.2, 3.2)):
        home['corpos'].append([(x0+x1)/2, (z0+z1)/2, (x1-x0)/2, (z1-z0)/2, 1, 0, 0, 2.5])
        home['materiais'].append(STONE)
    home['lajes'].append([40, -3, 44.2, 3.2, 2.5, 2.7])
    return home


ALLEY, GARAGE, WALLS = [20.2, 1.6, 0], [42.1, 1.6, 0], [18, 19]


def do(op, **fields):
    return dict(op=op, **fields)


def go(seconds, **fields):
    return do('quadros', vezes=round(seconds * 60), **fields)


def at(point):
    """Ouvinte parado num ponto, com os cômodos já medidos e a cauda pronta."""
    return [do('ouvinte', ponto=point), go(1, gravar=False)]


def rms(sound):
    return float(np.sqrt(np.mean(np.square(sound)))) if len(sound) else 0.


def decay(sound, band):
    """RT60 por Schroeder numa oitava, pela queda de 5 a 25 dB."""
    # O dobro do tamanho: a resposta do filtro antes do começo não volta pelo fim.
    size = 2 * len(sound)
    octaves = np.log2(np.maximum(np.fft.rfftfreq(size, 1 / RATE), 1) / band)
    spectrum = np.fft.rfft(sound, size) * np.exp(-(octaves / .5) ** 4)
    energy = np.cumsum(np.square(np.fft.irfft(spectrum, size)[:len(sound)])[::-1])[::-1]
    level = 10 * np.log10(energy / energy[0] + 1e-12)
    first, last = np.argmax(level < -5), np.argmax(level < -25)
    return 3 * (last - first) / RATE


def color(sound):
    """Quanto cada oitava, de 125 Hz a 8 kHz, tem do som, em dB."""
    power = np.square(np.abs(np.fft.rfft(sound.sum(axis=1))))
    octave = np.floor(np.log2(np.maximum(np.fft.rfftfreq(len(sound), 1 / RATE), 1) / 125))
    parts = np.array([power[octave == i].sum() for i in range(7)])
    return 10 * np.log10(parts / parts.sum())


class AcousticsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.root = Path(folder.name)
        cls.probe = test_creature.compile_probe(cls.root, SOURCES)
        pack(cls.root, clips())

    def play(self, *steps, home=None, **options):
        """Som gravado em estéreo e a resposta de cada passo."""
        output = self.root / 'saida.f32'
        script = dict(casa=home or house(), pasta=str(self.root) + os.sep, saida=str(output), passos=steps) | options
        run = subprocess.run([self.probe], input=json.dumps(script), capture_output=True, text=True)
        if run.returncode:
            raise ValueError(run.stderr.strip())
        result = json.loads(run.stdout)
        sound = np.fromfile(output, dtype='<f4').reshape(-1, 2).astype(float)
        self.assertTrue(np.isfinite(sound).all())
        self.assertLess(np.abs(sound).max(initial=0), 1)
        self.assertEqual(result['alocacoes'], 0)
        return sound, result['passos']

    def measure(self, point, *before, home=None):
        return self.play(*before, *at(point), do('medir', ponto=point), home=home)[1][-1]

    def snap(self, point, *before, source=None):
        source = source or [point[0] + .5, point[1], point[2]]
        sound, said = self.play(*before, *at(point), do('medir', ponto=point), do('tocar', clipe='estalo', ponto=source, nivel=.5),
                                go(3))
        return sound, said[-3]

    def test_the_tail_lasts_what_the_room_says(self):
        """Impulso no banheiro, na sala com tecido e ao ar livre: ordem física e tempo calculado."""
        tails = {}
        for name, point in dict(banheiro=BATH, sala=LIVING, fora=OUT).items():
            sound, room = self.snap(point)
            tail = sound[480:]  # O estalo dura 5 ms.
            with self.subTest(name):
                for band, seconds in zip(BANDS, room['segundos']):
                    self.assertAlmostEqual(decay(tail[:, 0], band) / seconds, 1, delta=.2, msg=f'{band} Hz')
                self.assertTrue((sound[-RATE:] == 0).all())  # Acaba em zero exato, não em ruído.
                left, right = tail[:RATE // 2].T
                self.assertLess(abs(np.corrcoef(left, right)[0, 1]), .4)
            tails[name] = rms(tail[:RATE]), room['segundos'][1]
        for (loud, long), (soft, short) in ((tails['banheiro'], tails['sala']), (tails['sala'], tails['fora'])):
            self.assertGreater(loud, 1.5 * soft)
            self.assertGreater(long, 1.3 * short)

    def test_volume_and_absorption_follow_the_geometry(self):
        """Uma caixa vazia de alvenaria dá o tempo da conta de Eyring feita à mão."""
        empty = house()
        empty['ausentes'] = [1, 2, 3, 4, 5, 6]
        low, middle, high = self.measure(BATH, home=empty)['segundos']
        surface, door = 2*9 + 4*3*2.8, .9*2.1
        for seconds, person, stone, wood in ((low, .3, .04, .16), (middle, .5, .05, .10), (high, .6, .06, .09)):
            mean = ((surface-door)*stone + door*wood + person) / surface
            self.assertAlmostEqual(seconds, .161*3*3*2.8/(-surface*np.log(1-mean)), delta=.06*seconds)

    def test_openings_change_the_room(self):
        closed = self.measure(BATH)
        door = self.measure(BATH, do('porta', porta=0, angulo=1.5))
        wall = self.measure(BATH, do('romper', corpos=[10]))
        roof = self.measure(BATH, do('romper', laje=1))
        # A sala é mais seca que o banheiro; para fora nada volta.
        self.assertLess(door['segundos'][1], .95*closed['segundos'][1])
        self.assertLess(wall['segundos'][1], .5*door['segundos'][1])
        self.assertLess(roof['segundos'][1], .5*door['segundos'][1])
        self.assertLess(roof['nivel'], closed['nivel'])
        glass, broken = self.measure(LIVING), self.measure(LIVING, do('romper', vidros=[0]))
        self.assertLess(broken['segundos'][1], glass['segundos'][1])

    def test_the_multiplier_scales_only_its_room(self):
        plain = self.measure(BATH)['segundos'][1]
        for scale in (0., .5, 2.):
            tuned = do('ajuste', zona=0, vezes=scale)
            self.assertAlmostEqual(self.measure(BATH, tuned)['segundos'][1], scale*plain, places=3)
        self.assertAlmostEqual(self.measure(LIVING, do('ajuste', zona=0, vezes=2.))['segundos'][1],
                               self.measure(LIVING)['segundos'][1], places=3)
        sound, _ = self.snap(BATH, do('ajuste', zona=0, vezes=0.))
        self.assertLess(rms(sound[2400:]), 1e-5)

    def test_the_open_air_answers_to_walls_and_cover(self):
        """Beco e garagem devolvem mais que o campo aberto; sem os muros o beco volta a ser campo."""
        field, alley, garage = (self.measure(point, home=yard()) for point in (OUT, ALLEY, GARAGE))
        self.assertEqual([place['lugar'] for place in (field, alley, garage)], [-1, -1, -1])
        self.assertGreater(alley['nivel'], 2*field['nivel'])
        self.assertGreater(garage['nivel'], 1.2*alley['nivel'])
        self.assertGreater(garage['segundos'][1], 1.2*field['segundos'][1])
        fallen = self.measure(ALLEY, do('romper', corpos=WALLS), home=yard())
        self.assertAlmostEqual(fallen['nivel'], field['nivel'], delta=.1*field['nivel'])
        # Quem saiu do beco não leva o eco dele, nem para dentro de casa.
        gone = self.measure(OUT, *at(ALLEY), home=yard())
        self.assertAlmostEqual(gone['nivel'], field['nivel'], places=4)
        self.assertEqual(self.measure(BATH, *at(ALLEY), home=yard()), self.measure(BATH, home=yard()))

    def test_steps_in_an_alley_echo_and_the_outdoor_multiplier_silences_them(self):
        def step(point, *before):
            sound, _ = self.play(*before, *at(point), do('passo', ponto=[point[0], 0, point[2]], apoio=[0, 1, 0]), go(1.5),
                                 home=yard())
            return rms(sound[12000:])  # O toque e o arrasto duram 0,2 s.
        alley = step(ALLEY)
        self.assertGreater(alley, 1.5*step([30.5, 1.6, 0]))
        self.assertLess(step(ALLEY, do('ajuste', zona=-1, vezes=0.)), .05*alley)
        tuned = self.measure(BATH, do('ajuste', zona=-1, vezes=0.))
        self.assertEqual(tuned['segundos'], self.measure(BATH)['segundos'])

    def test_a_placed_sound_repeats_with_silence_between(self):
        """Com intervalo, o clipe toca inteiro e cala; sem ele, emenda."""
        def heard(clip, pause):
            home = house() | dict(sons=[[clip, [1.5, 1.6, 2], 1., 8., pause]])
            sound, _ = self.play(do('ajuste', zona=0, vezes=0.), *at(BATH), go(12), home=home)
            return np.abs(sound[:len(sound)//FRAME*FRAME]).max(axis=1).reshape(-1, FRAME).max(axis=1) > 1e-3
        blocks = heard('step_wood', 2.)
        starts = np.flatnonzero(blocks[1:] & ~blocks[:-1])
        self.assertGreaterEqual(len(starts), 3)
        self.assertLessEqual(len(starts), 12)
        gaps = np.diff(starts)/60
        self.assertGreater(gaps.min(), .9)
        self.assertLess(gaps.max(), 3.3)
        self.assertTrue(heard('chiado', 0.).all())

    def test_moving_between_rooms_never_clicks(self):
        """Som contínuo e grave enquanto o ouvinte cruza a porta e o rombo: nenhum canto a mais na onda."""
        tone = np.sin(2*np.pi*200*np.arange(2*RATE)/RATE)*.5
        folder = self.root / 'tom'
        folder.mkdir(exist_ok=True)
        pack(folder, dict(tom=tone))
        source = do('laco', clipe='tom', ponto=[1.5, 1.6, 2.5], nivel=.6)
        doorway = [do('porta', porta=0, angulo=1.5), *at([2.9, 1.6, 1.5]), source, go(1)]
        hole = [do('romper', corpos=[10]), *at([1.5, 1.6, .1]), source, go(1)]
        for name, start, changes in (
                ('porta', doorway, (do('ouvinte', ponto=[3.1, 1.6, 1.5]), do('ajuste', zona=1, vezes=2.), do('fechado', sim=True),
                                    do('fechado', sim=False), do('ouvinte', ponto=[2.9, 1.6, 1.5]), do('ajuste', zona=0, vezes=0.))),
                ('rombo', hole, (do('ouvinte', ponto=[1.5, 1.6, -.25]), do('ouvinte', ponto=[1.5, 1.6, .1]))),
                ('parede', [*at(BATH), source, go(1)], (do('romper', corpos=[13]), do('romper', laje=1)))):
            with self.subTest(name):
                sound, _ = self.play(*start, *(step for change in changes for step in (change, go(.5))), pasta=str(folder) + os.sep)
                # A segunda diferença revela um degrau que a própria onda esconderia.
                bend = np.abs(np.diff(sound, 2, axis=0)).max(axis=1)
                steady = bend[RATE//2:RATE].max()
                self.assertGreater(steady, 0)
                self.assertLess(bend[RATE:].max(), 1.6*steady)

    def test_the_next_room_brings_its_own_tail(self):
        """Estalo no banheiro ouvido da sala: chega mais baixo, com uma cauda mais longa que a da sala."""
        opened = do('porta', porta=0, angulo=1.5)
        inside, room = self.snap(LIVING, opened)
        through, _ = self.snap(LIVING, opened, source=[1.5, 1.6, 1.5])
        self.assertLess(np.abs(through).max(), np.abs(inside).max())
        self.assertGreater(decay(through[480:, 0], 4000), 1.25*decay(inside[480:, 0], 4000))
        # Sair do banheiro também: ao ar livre ele não vira um som seco.
        self.assertGreater(rms(self.snap(OUT, source=[1.5, 1.6, .3])[0][4800:]), 0)

    def test_interface_stays_dry(self):
        sound, _ = self.play(*at(BATH), do('interface', clipe='estalo'), go(1))
        self.assertGreater(rms(sound[:240]), 0)
        self.assertTrue((sound[400:] == 0).all())

    def test_a_closed_space_around_the_head_is_nearly_dry(self):
        """Cabine e escombros: o próprio som quase não ecoa, e o de fora ainda chega com a cauda de lá."""
        own = [BATH[0], BATH[1], BATH[2] + .3]
        free, boxed = (self.snap(BATH, do('fechado', sim=closed), source=own)[0] for closed in (False, True))
        self.assertLess(rms(boxed[2400:]), .1*rms(free[2400:]))
        far = self.snap(BATH, do('fechado', sim=True), source=[.3, 1.6, .2])[0]
        self.assertGreater(rms(far[4800:]), 3*rms(boxed[4800:]))

    def test_climate_thunder_counts_only_unpaused_pcm(self):
        thunder = do('trovao', atraso=.125, nivel=.6)

        def onset(sound):
            audible = np.flatnonzero(np.any(sound != 0, axis=1))
            self.assertGreater(audible.size, 0, 'trovão não chegou ao PCM')
            first = audible[0]
            self.assertGreater(rms(sound[first:first + 4800]), 0.)
            return first

        steady, _ = self.play(*at(OUT), thunder, go(.6))
        first = onset(steady)
        self.assertAlmostEqual(first, 6000, delta=16)

        paused, _ = self.play(*at(OUT), thunder, go(.05), do('pausa', sim=True), go(.25),
                              do('pausa', sim=False), go(.55))
        self.assertAlmostEqual(onset(paused) - first, 12000, delta=16)

        cancelled, _ = self.play(*at(OUT), thunder, go(.05), do('recomecar'), go(.55))
        self.assertFalse(np.any(cancelled), 'reset deixou passar o trovão pendente')

    def test_climate_rain_follows_openings_and_the_ambient_bus(self):
        street, room = [5.5, 1.6, 6.8], [5.5, 1.6, 5.5]
        rain = do('chuva', nivel=.8)

        def rain_at(point, *before):
            sound, _ = self.play(*before, rain, *at(point), go(.5))
            return rms(sound)

        outside = rain_at(street)
        closed = rain_at(room)
        opened = rain_at(room, do('romper', vidros=[0]))
        self.assertGreater(closed, 0., 'o abrigo calou a chuva')
        self.assertLess(closed, outside, 'o vidro não atenuou a chuva da rua')
        self.assertGreater(opened, closed, 'o vão aberto não deixou entrar mais chuva')

        dry, _ = self.play(*at(street), go(.5))
        self.assertEqual(rms(dry), 0.)
        muted, _ = self.play(do('volume_ambiente', nivel=0.), rain, *at(street),
                             do('trovao', atraso=.125, nivel=.6), go(.5))
        self.assertFalse(np.any(muted), 'chuva ou trovão passou pelo barramento zerado')

    def test_vehicle_cabin_opening_rain_and_radio(self):
        def sample(opening, inside, rain, radio):
            return self.play(*at(OUT), do('chuva', nivel=rain),
                             do('cabine', abertura=opening, dentro=inside, radio=radio,
                                fonte=[OUT[0]+2, OUT[1], OUT[2]]),
                             go(2, gravar=False), go(1))[0]

        rain = [sample(opening, True, .8, 0) for opening in (0, .5, 1)]
        exterior = sample(0, False, .8, 0)
        for pcm in (*rain, exterior):
            self.assertEqual(pcm.shape, (RATE, 2))
            self.assertGreater(rms(pcm), 0.)
        levels = [rms(pcm) for pcm in rain]
        self.assertLess(levels[0], levels[1])
        self.assertLess(levels[1], levels[2])
        self.assertAlmostEqual(levels[2], rms(exterior), delta=.01*rms(exterior))

        shares = [np.power(10., color(pcm)[-2:]/10.).sum() for pcm in rain]
        self.assertLess(shares[0], shares[1])
        self.assertLess(shares[1], shares[2])
        self.assertGreater(10*np.log10(shares[2]/shares[0]), 3)

        radio = [sample(opening, False, 0, .35) for opening in (0, .5, 1)]
        radio_levels = [rms(pcm) for pcm in radio]
        self.assertGreater(radio_levels[0], 0.)
        self.assertLess(radio_levels[0], radio_levels[1])
        self.assertLess(radio_levels[1], radio_levels[2])
        self.assertGreater(np.corrcoef(radio[0].ravel(), radio[2].ravel())[0, 1], .9)

    def test_pause_reset_and_focus_leave_no_stuck_tail(self):
        for change in (do('pausa', sim=True), do('recomecar'), do('mudo', sim=True)):
            back = {'pausa': do('pausa', sim=False), 'mudo': do('mudo', sim=False)}.get(change['op'], do('recomecar'))
            with self.subTest(change['op']):
                sound, _ = self.play(*at(BATH), do('tocar', clipe='estalo', ponto=[2, 1.6, 1.5]), go(.1), change, go(3), back, go(1))
                self.assertGreater(rms(sound[:4800]), 0)
                self.assertTrue((sound[-RATE:] == 0).all())
                if change['op'] != 'pausa':
                    self.assertTrue((sound[4800+FRAME:] == 0).all())

    def test_pool_reuse(self):
        _, results = self.play(*at(BATH), do('pools'))
        self.assertEqual(results[-1], [True, 0, True, 18, 640])

    def test_a_crowd_of_sounds_does_not_overflow(self):
        """O pior caso: o cômodo mais vivo, tudo tocando junto e no máximo."""
        loops = [do('laco', clipe='chiado', ponto=[1.5 + .1*i, 1.6, 1.5], nivel=1.) for i in range(16)]
        shots = [do('tocar', clipe='chiado', ponto=[1.2, 1.6, 1. + .1*i], nivel=1.) for i in range(16)]
        blows = [do('efeito', tipo=2, ponto=[1.5, 1, 1.5]) for _ in range(8)]
        sound, _ = self.play(do('ajuste', zona=0, vezes=2.), *at(BATH), *loops, *shots, *blows, go(2), do('calar'), go(12))
        self.assertGreater(rms(sound[:RATE]), .1)
        self.assertTrue((sound[-RATE:] == 0).all())

    def test_the_contact_finds_what_is_touched(self):
        up, down, side = [0, 1, 0], [0, -1, 0], [-1, 0, 0]
        cases = dict(alvenaria=([1.5, 0, 1.5], up, STONE), assoalho=([3.5, 0, 2.5], up, WOOD), tapete=([4.5, 0, 4.5], up, CLOTH),
                     sofa=([5, .9, .5], up, CLOTH), armario=([7.7, 1.2, 3], side, METAL), parede=([8, 1.2, 1.5], side, STONE),
                     porta=([2.98, 1.2, 1.5], side, WOOD), vidro=([5.5, 1.5, 6.096], [0, 0, -1], GLASS),
                     teto=([1.5, 2.8, 1.5], down, STONE), ar=([1.5, 1.4, 1.5], up, -1), terra=([5, 0, -6], up, -1))
        _, said = self.play(*at(BATH), *(do('material', ponto=point, apoio=normal) for point, normal, _ in cases.values()))
        self.assertEqual(dict(zip(cases, said[2:])), {name: material for name, (*_, material) in cases.items()})

    def step(self, point, normal, ear=LIVING, **fields):
        return self.play(*at(ear), do('passo', ponto=point, apoio=normal, **fields), go(1.5))[0]

    def test_steps_differ_by_side_and_material(self):
        sides = {name: self.step(*where, ear=BATH) for name, where in dict(
            piso=([1, 0, 1], [0, 1, 0]), parede=([0, 1.4, 1], [1, 0, 0]), teto=([1, 2.8, 1], [0, -1, 0])).items()}
        floors = {name: self.step(*where) for name, where in dict(
            assoalho=([3.6, 0, 3], [0, 1, 0]), tapete=([4.6, 0, 3], [0, 1, 0]), metal=([7.7, 1.2, 3], [-1, 0, 0]),
            vidro=([5.5, 1.5, 6.096], [0, 0, -1])).items()}
        for group in (sides, floors):
            names = list(group)
            for i, a in enumerate(names):
                self.assertGreater(rms(group[a]), 1e-4, a)
                for b in names[i+1:]:
                    self.assertGreater(np.abs(color(group[a]) - color(group[b])).max(), 2, f'{a} e {b}')
        self.assertLess(color(floors['tapete'])[-1], color(floors['assoalho'])[-1] - 10)
        # No ar não há passo; fora da casa o apoio é a terra.
        self.assertEqual(rms(self.step([5, 1.5, 3], [0, 1, 0])), 0)
        self.assertGreater(rms(self.step([5, 0, -5], [0, 1, 0], ear=OUT)), 0)

    def test_the_ear_follows_a_creature_on_the_ceiling(self):
        """No teto, à esquerda e à direita ela fica do lado certo; por cima, no meio; ao longe, mais baixa."""
        def heard(x):
            left, right = self.step([x, 2.8, 4], [0, -1, 0])[:4800].T
            return rms(left), rms(right)
        # De frente para +Z, a direita é -X.
        right, left, above, far = heard(4.), heard(7.), heard(5.45), heard(3.2)
        self.assertGreater(right[1], 1.5*right[0])
        self.assertGreater(left[0], 1.5*left[1])
        self.assertAlmostEqual(above[0]/above[1], 1, delta=.15)
        self.assertLess(sum(far), sum(right))
        # O mesmo clipe à mesma distância soa mais brilhante de cima que de baixo.
        high, low = (color(self.play(*at([5.5, 1.4, 4]), do('tocar', clipe='chiado', ponto=[5.5, y, 4.8]), go(.5))[0])
                     for y in (2.6, .2))
        self.assertGreater(high[-1] - high[2], low[-1] - low[2] + 3)

    def test_small_bodies_sound_smaller(self):
        big, small = (self.step([1, 0, 1], [0, 1, 0], ear=BATH, altura=height, forca=.12*height) for height in (1.7, .1))
        self.assertGreater(rms(big), 1.5*rms(small))
        self.assertGreater(rms(small), 1e-4)


    def test_the_mouth_follows_the_sound_and_not_the_caption(self):
        """Meio segundo calado, meio de som, meio calado: a boca abre junto do que se ouve, com a legenda lenta ou rápida."""
        tone = np.sin(2*np.pi*400*np.arange(3*RATE//2)/RATE)*.5
        tone[:RATE//2] = tone[RATE:] = 0
        mouth = np.tile((0, 128, 0, 0), (75, 1))
        mouth[25:50, 0] = 255
        folder = self.root / 'fala'
        folder.mkdir(exist_ok=True)
        pack(folder, clips(), [('oi', tone, mouth)])
        for pace in (.7, 1., 1.4):
            with self.subTest(pace):
                sound, said = self.play(*at(BATH), do('falar', texto='oi', resta=1.5, ritmo=pace, ponto=[1.5, 1.6, 2]), go(1.4),
                                        do('mudo', sim=True), go(.1), pasta=str(folder) + os.sep)
                opened = np.array(said[-3])
                self.assertGreaterEqual(opened.min(), 0)
                loud = np.sqrt(np.square(sound[:len(opened)*FRAME, 0]).reshape(-1, FRAME).mean(axis=1))
                heard = np.flatnonzero(loud > .3*loud.max())
                # O bloco misturado só se ouve depois do anterior: um quadro mais tarde.
                for mouth_at, sound_at in ((np.flatnonzero(opened > .5)[0], heard[0] + 1),
                                           (np.flatnonzero(opened > .5)[-1], heard[-1] + 1)):
                    self.assertGreaterEqual(sound_at - mouth_at, 0)
                    self.assertLessEqual(sound_at - mouth_at, 5)


if __name__ == '__main__':
    unittest.main()
