"""Curvas da boca (speech.py): grafias difíceis, fechamento entre tons e texto que não cabe no áudio.

Sem rede nem binário: sinais sintéticos a 48 kHz, como as falas gravadas.
"""
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import numpy as np

import speech
import voices

RATE = 48000
FORMANTS = ((700, 1.), (1200, .5), (2500, .25))   # Picos aproximados de um "a".


def tone(seconds, f0=120.):
    """Tom com harmônicos, com reforço perto dos formantes de uma vogal."""
    t = np.arange(round(seconds * RATE)) / RATE
    wave = np.zeros(len(t))
    for k in range(1, 40):
        frequency = k * f0
        gain = sum(level * np.exp(-.5 * ((frequency - centre) / 150) ** 2) for centre, level in FORMANTS) + .05
        wave += gain * np.sin(2 * np.pi * frequency * t)
    return (wave / np.abs(wave).max() * .3 * 32767).astype(np.int16)


class SoundsTest(unittest.TestCase):
    def test_final_nasal_does_not_close_the_mouth(self):
        # "também" termina em vogal aberta; o m final não vira um fechamento.
        self.assertEqual(speech.sounds('também')[-2], 'é')
        self.assertNotIn('p', speech.sounds('também')[-2:])

    def test_nasal_before_consonant_closes_once(self):
        self.assertEqual(speech.sounds('campo').count('p'), 1)

    def test_final_e_stays_a_vowel(self):
        self.assertEqual(speech.sounds('você')[-2], 'e')

    def test_qu_before_e_has_no_extra_vowel(self):
        # Em "quero" o u de "qu" é a consoante t, sem vogal depois do q.
        self.assertEqual(speech.sounds('quero')[1:3], ['t', 'e'])


class CurvesTest(unittest.TestCase):
    def test_frame_count_rounds_up_at_50_per_second(self):
        pcm = np.zeros(24007, dtype=np.int16)
        frames = speech.curves(pcm, RATE, 'a')
        self.assertEqual(frames.shape, (-(-24007 * 50 // RATE), 4))
        self.assertEqual(frames.dtype, np.uint8)

    def test_bilabial_closes_the_lips_in_the_silence_between_tones(self):
        signal = np.concatenate((tone(.3), np.zeros(round(.08 * RATE), dtype=np.int16), tone(.3)))
        frames = speech.curves(signal, RATE, 'aba')
        shut = frames[:, 2]
        # Silêncio entre 0,30 s e 0,38 s, centros dos quadros em (i+.5)/50.
        self.assertGreater(shut[16:18].max(), 200)
        # Meio de cada tom: a boca está aberta, os lábios não se tocam.
        self.assertLess(shut[5:10].max(), 40)
        self.assertLess(shut[23:28].max(), 40)

    def test_text_that_does_not_fit_still_opens_where_there_is_sound(self):
        signal = tone(.5)
        frames = speech.curves(signal, RATE, 'pa' * 40)
        opened = frames[:, 0]
        self.assertGreater(opened[5:].max(), 30)


class VoicesDialogueTest(unittest.TestCase):
    def test_dialogue_inc_matches_vigilia(self):
        root = Path(__file__).resolve().parents[2]
        plan = root / 'projeto' / 'cenas' / 'plan.json'
        vozes = root / 'projeto' / 'vozes'
        if not plan.is_file() or not vozes.is_dir():
            self.skipTest('Projeto VIGÍLIA ausente ao lado de engine/')
        target = root / 'engine' / 'venn' / 'dialogue.inc'
        expected = voices.render_dialogue(plan, vozes)
        actual = target.read_text(encoding='utf-8')
        if actual != expected:
            self.fail(
                'engine/venn/dialogue.inc diverge das falas do projeto. '
                'Regenere com: python3 engine/scene/voices.py --dialogue '
                'projeto/cenas/plan.json engine/venn/dialogue.inc'
            )

    def test_build_pack_works_without_studio_npcs_and_writes_no_dialogue_inc(self):
        root = Path(__file__).resolve().parents[2]
        plan = root / 'engine' / 'templates' / 'casa' / 'cenas' / 'plan.json'
        with TemporaryDirectory(prefix='tmp-voices-') as tmp:
            out = Path(tmp) / 'audio.pack'
            voices.build_pack(plan, out)
            self.assertTrue(out.is_file())
            self.assertTrue((Path(tmp) / 'audio_credits.txt').is_file())
            self.assertFalse((Path(tmp) / 'dialogue.inc').exists())


if __name__ == '__main__':
    unittest.main()
