"""Curvas da boca de uma fala: alinha o texto ao áudio e devolve abertura, arredondamento, fechamento e ênfase."""
import re

import numpy as np

RATE = 50              # Quadros por segundo no pacote.
HOP = .01              # Passo da análise, em segundos.
SILENCE = '_'
# Em cada som: quanto a boca abre, de 0 a 1; os lábios, de -1, esticados, a 1, redondos; e quanto se fecham.
SHAPES = {
    SILENCE: (0, 0, 0), 'a': (1, -.10, 0), 'ã': (.72, -.10, 0), 'é': (.74, -.45, 0), 'e': (.50, -.55, 0),
    'i': (.24, -.90, 0), 'ó': (.78, .45, 0), 'o': (.44, .80, 0), 'u': (.16, 1, 0), 'p': (0, .05, 1), 'f': (.05, 0, .45),
    's': (.13, -.45, 0), 'x': (.18, .50, 0), 't': (.20, -.15, 0), 'l': (.32, -.15, 0), 'r': (.34, .10, 0),
}
VOWELS = frozenset('aãéeióou')
# Duração habitual, em segundos.
LASTS = {SILENCE: .12, 'p': .075, 't': .06, 'l': .05, 'r': .05, 'f': .08, 's': .09, 'x': .09}
VOWEL_LASTS = .09
PAUSE = 400            # O maior silêncio, em passos.
SPELLING = (
    (r'(?<=\w)e(s?)$', r'i\1'), (r'(?<=\w)o(s?)$', r'u\1'),   # No fim da palavra, átonas.
    ('ch', 'x'), ('lh', 'l'), ('nh', 'l'), ('rr', 'r'), ('ss', 's'), ('sc(?=[ei])', 's'), ('xc(?=[ei])', 's'),
    ('qu(?=[eiéêí])', 't'), ('gu(?=[eiéêí])', 't'), ('q', 't'), ('c(?=[eiéêí])', 's'), ('g(?=[eiéêí])', 'x'),
    ('[ãâ]', 'ã'), ('õ', 'o'), ('ô', 'o'), ('ê', 'e'), ('[áà]', 'a'), ('[íy]', 'i'), ('[úüw]', 'u'),
    ('([aãeéioóu])[mn](?![aãeéioóu])', r'\1'),   # Depois da vogal, sem outra em seguida, só a deixa nasal.
    ('ç|z', 's'), ('j', 'x'), ('[cgkdn]', 't'), ('[bm]', 'p'), ('v', 'f'), ('h', ''),
)


def sounds(text):
    """Sons do texto na ordem, com um silêncio possível em cada pausa."""
    result = [SILENCE]
    for word in re.findall(r"[^\W\d_]+|[.,;:!?…—–-]+", text.lower()):
        if not word[0].isalpha():
            if result[-1] != SILENCE:
                result.append(SILENCE)
            continue
        for old, new in SPELLING:
            word = re.sub(old, new, word)
        for sound in word:
            if sound in SHAPES and (sound != result[-1] or sound in VOWELS):
                result.append(sound)
    if result[-1] != SILENCE:
        result.append(SILENCE)
    return result


def features(pcm, rate):
    """Por passo de análise: nível, brilho, abertura e arredondamento da vogal, de 0 a 1, e a energia do meio."""
    signal = np.asarray(pcm, dtype=np.float32) / 32768
    hop, size = max(1, round(rate * HOP)), max(64, round(rate * .025))
    count = max(1, int(np.ceil(len(signal) / hop)))
    padded = np.pad(signal, (size // 2, size + hop))
    frames = np.lib.stride_tricks.sliding_window_view(padded, size)[::hop][:count]
    power = np.abs(np.fft.rfft(frames * np.hanning(size), axis=1)) ** 2
    hertz = np.fft.rfftfreq(size, 1 / rate)

    def band(low, high):
        return power[:, (hertz >= low) & (hertz < high)].sum(axis=1) + 1e-9

    def spread(value, low, high):
        return np.clip((value - low) / max(high - low, 1e-6), 0, 1)

    loud, middle = 10 * np.log10(band(80, 8000)), 10 * np.log10(band(450, 3800))
    top = np.percentile(loud, 95)
    level = spread(loud, max(top - 38, np.percentile(loud, 2)), top)
    centre = spread(middle, np.percentile(middle, 95) - 32, np.percentile(middle, 95))
    hiss = spread(10 * np.log10(band(3800, 11000) / band(150, 3000)), -22, 4)
    voiced = (level > .55) & (hiss < .5)
    jaw = 10 * np.log10(band(550, 1300) / band(180, 480))
    lips = 10 * np.log10(band(1300, 3200) / band(250, 1200))
    if voiced.sum() < 5:
        voiced = np.ones(count, dtype=bool)
    jaw = spread(jaw, *np.percentile(jaw[voiced], (12, 88)))
    lips = 1 - spread(lips, *np.percentile(lips[voiced], (10, 80)))
    return level, hiss, jaw, lips, centre


def align(sequence, level, hiss, jaw, lips, centre):
    """Quadro em que cada som começa, pelo caminho mais barato da esquerda para a direita."""
    # Um fechamento é um vale do meio do espectro, medido contra a vizinhança.
    around = np.max(np.lib.stride_tricks.sliding_window_view(np.pad(centre, 9, mode='edge'), 19), axis=1)
    dip = np.clip((around - centre) / .35, 0, 1) * np.clip(around / .45, 0, 1)
    cost = {
        SILENCE: 3.2 * level + .1,
        'p': 1.1 + .5 * hiss + .3 * level - 1.0 * dip, 't': 1.05 + .2 * jaw - .8 * dip,
        's': 1.5 - 1.6 * hiss, 'x': 1.5 - 1.6 * hiss, 'f': 1.3 - .7 * hiss - .4 * dip,
        'l': .75 + .4 * hiss + .3 * np.abs(centre - .6), 'r': .75 + .3 * hiss + .3 * np.abs(centre - .6),
    }
    for vowel in VOWELS:
        opened, rounded, _ = SHAPES[vowel]
        cost[vowel] = 1.5 * (1 - level) + .8 * hiss + .45 * np.abs(jaw - opened) + .35 * np.abs(lips - max(rounded, 0)) + .15 * dip
    count, states = len(level), len(sequence)
    lasts = [max(2, round(LASTS.get(s, VOWEL_LASTS) / HOP)) for s in sequence]
    least = [1 if s == SILENCE else 3 for s in sequence]
    if sum(least) >= count:
        return None
    total = np.stack([np.concatenate(([0.], np.cumsum(cost[s]))) for s in sequence])
    # Custo de terminar o som `i` antes do quadro `t`, somando o quanto a duração foge da habitual.
    best = np.full(count + 1, np.inf)
    best[0] = 0
    back = np.zeros((states, count + 1), dtype=np.int32)
    for i, sound in enumerate(sequence):
        pause = sound == SILENCE
        spent = best - total[i]
        after = np.full(count + 1, np.inf)
        for length in range(least[i], min(count, PAUSE if pause else 5 * lasts[i]) + 1):
            away = np.log(length / lasts[i])
            price = (.1 if length <= lasts[i] else .25 * away * away) if pause else 1.6 * away * away
            value = spent[:count + 1 - length] + price
            better = np.flatnonzero(value < after[length:])
            after[better + length] = value[better]
            back[i, better + length] = better
        best = after + total[i]
    if not np.isfinite(best[count]):
        return None
    starts, stop = [], count
    for i in reversed(range(states)):
        stop = back[i, stop]
        starts.append(stop)
    return np.array(starts[::-1])


def smooth(value, seconds):
    reach = max(1, round(3 * seconds / HOP))
    kernel = np.exp(-.5 * (np.arange(-reach, reach + 1) * HOP / seconds) ** 2)
    return np.convolve(np.pad(value, reach, mode='edge'), kernel / kernel.sum(), mode='valid')


def curves(pcm, rate, text):
    """(quadros, 4) bytes a RATE por segundo: abertura, lábios (0 esticados, 255 redondos), fechamento e ênfase."""
    level, hiss, jaw, lips, centre = features(pcm, rate)
    sequence = sounds(text)
    starts = align(sequence, level, hiss, jaw, lips, centre)
    count, frames = len(level), -(-len(pcm) * RATE // rate)
    opened, rounded, shut = (np.zeros(count) for _ in range(3))
    if starts is None or len(sequence) < 3:   # Texto que o áudio não comporta: só o som decide.
        voiced = np.clip((level - .45) / .4, 0, 1) * (1 - hiss)
        opened, rounded = voiced * (.2 + .7 * jaw), voiced * lips * .7
    else:
        for sound, start, stop in zip(sequence, starts, (*starts[1:], count)):
            target = SHAPES[sound]
            opened[start:stop], rounded[start:stop] = target[0], target[1]
            if sound in VOWELS:   # O espectro corrige o que a escrita não diz.
                opened[start:stop] *= .65 + .7 * jaw[start:stop]
            if target[2]:         # Os lábios se tocam no meio do som, por pouco tempo.
                middle, half = (start + stop) / 2, max(2., (stop - start) / 2)
                at = np.arange(max(0, start - 3), min(count, stop + 3))
                shut[at] = np.maximum(shut[at], target[2] * np.clip(1.6 - 1.25 * np.abs(at + .5 - middle) / half, 0, 1))
        opened = smooth(opened * np.clip(.35 + .8 * level, 0, 1), .028)
        rounded = smooth(rounded, .042)
        shut = smooth(shut, .012)
        opened *= 1 - np.clip(shut, 0, 1)
    slow = smooth(level, .09)
    stress = np.clip((slow - smooth(level, .55)) * 3.2, 0, 1) * np.clip((slow - .5) / .25, 0, 1)
    result = np.stack((opened, rounded, shut, stress), axis=1)
    step = round(1 / RATE / HOP)
    folded = result[np.minimum(np.arange(frames * step), count - 1)].reshape(-1, step, 4)
    packed = folded.mean(axis=1)
    packed[:, 2] = folded[:, :, 2].max(axis=1)   # Um fechamento curto não pode sumir na média.
    packed[:, 1] = .5 + .5 * packed[:, 1]
    return np.rint(np.clip(packed, 0, 1) * 255).astype(np.uint8)
