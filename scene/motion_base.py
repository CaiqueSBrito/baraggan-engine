"""Base de movimento para motion matching: importa o 100STYLE e o HOLD e empacota `movimento.vig`.

`import` lê os BVH do 100STYLE e a locomoção do HOLD e grava `assets/Motion/locomocao.vmot.xz`, `locomocao.json` e
`Creditos-Movimento.txt`. `pack` junta essa base com a tabela `motion` do catálogo de elenco e
grava o `movimento.vig` que o motor lê.

A tabela tem um perfil por instância, personagem ou espécie, e "*" é o padrão. Os editores usam
`styles`, `catalog`, `effective`, `change`, `overlay` e `validate`; nenhuma altera o que recebe.
"""

import argparse
import csv
import json
import lzma
import math
import os
import re
import struct
import sys
import time
from copy import deepcopy
from pathlib import Path

import numpy as np

import cast
from actor_motion import JOINTS, PARENTS
from structure import Invalid

ROOT = Path(__file__).resolve().parents[1]
MOTION_DIR = ROOT / 'assets' / 'Motion'
DATASET = Path.home() / '.cache/vigilia/100style/100STYLE'
HOLD = Path.home() / '.cache/vigilia/hold/bvh'  # data/bvh/100_percent_scale de rai-opensource/hold (CC BY 4.0)
BASE = MOTION_DIR / 'locomocao.vmot.xz'
INDEX = MOTION_DIR / 'locomocao.json'
CREDITS = MOTION_DIR / 'Creditos-Movimento.txt'

RIGHT_SHOULDER, LEFT_SHOULDER, RIGHT_HIP, LEFT_HIP, LEFT_KNEE = 8, 12, 15, 19, 20
RIGHT_ANKLE, RIGHT_TOE, LEFT_ANKLE, LEFT_TOE = 17, 18, 21, 22

FPS = 30.0
FEATURES = 27
GROUPS = ((0, 6), (6, 12), (12, 15), (15, 21), (21, 27))  # feet, steps, hips, path, facing
MIRROR_SRC = [3, 4, 5, 0, 1, 2, 9, 10, 11, 6, 7, 8, 12, 13, 14] + list(range(15, 27))
MIRROR_SIGN = [-1, 1, 1, -1, 1, 1, -1, 1, 1, -1, 1, 1, -1, 1, 1] + [-1, 1] * 6
WEIGHTS = ('feet', 'steps', 'hips', 'path', 'facing')
GAITS = ('idle', 'walk', 'run')
STATES = ('limp', 'crouch', 'armed')  # trocam a lista de estilos; sem estilo, valem os do andar
WHEN_TAGS = GAITS + STATES
MOVEMENT_PROFILE_FIELDS = ('speeds', 'rate', 'depth', 'weights')
MOVEMENT_FIELDS = ('name', 'states', *MOVEMENT_PROFILE_FIELDS)
STATE_FIELDS = ('name', 'styles', 'when')
STATE_MAX_LEN = 40
NORMAL_STATE = 'Normal'
FIELDS = ('styles', 'speeds', 'rate', 'depth', 'weights')
MAX_DEPTH = 0.5  # m

CATEGORIES = ('BR', 'BW', 'FR', 'FW', 'ID', 'SR', 'SW', 'TR1')
DRIFT = ('ID',)
KEEP_WHOLE = ('ID', 'TR1')
HORIZON = (6, 12, 18)  # 0,20 s, 0,40 s e 0,60 s a 30 Hz (sincronizado com motion.cpp)
LABELS = {
    'Neutral': ('Neutro', 'Passo normal, sem trejeito.'),
    'StartStop': ('Parar e partir', 'Pausa breve depois de cada passo.'),
    'Swat': ('Tático', 'Como quem segura um rifle e vasculha um prédio.'),
    'LimpLeft': ('Manca esquerda', 'Perna esquerda estendida, andar mancando.'),
    'LimpRight': ('Manca direita', 'Perna direita estendida, andar mancando.'),
    'Crouched': ('Agachado', 'Corpo agachado e levemente inclinado para trás.'),
    'OnToesCrouched': ('Agachado na ponta', 'Como agachado, mas apoiado nas pontas dos pés.'),
    'Old': ('Curvado', 'Corcunda, andar muito lento.'),
    'Depressed': ('Abatido', 'Cabeça baixa, braços balançando.'),
    'Tiptoe': ('Ponta dos pés', 'Andar nas pontas, calcanhares levantados.'),
    'InTheDark': ('No escuro', 'Apalpando o caminho, como no escuro.'),
    'Rushed': ('Apressado', 'Passo rápido, com os braços ajudando.'),
    'Drunk': ('Bêbado', 'Tropeça ao acaso, com passos de vários tamanhos.'),
    'Zombie': ('Zumbi', 'Braços estendidos à frente.'),
    'WalkingStickRight': ('Bengala', 'Apoiado numa bengala, na mão direita.'),
    'DragLeftLeg': ('Arrastando a perna', 'Pé esquerdo arrastado pelo chão.'),
    'BentForward': ('Tronco inclinado', 'Tronco dobrado para a frente.'),
    'HandsInPockets': ('Mãos nos bolsos', 'Passo normal, com as mãos nos bolsos.'),
    'ArmsFolded': ('Braços cruzados', 'Passo normal, com os braços cruzados.'),
    'Angry': ('Irritado', 'Punhos fechados, braços agressivos.'),
    'March': ('Marcha', 'Joelhos altos e braços marcando o passo.'),
    'Stiff': ('Rígido', 'Pernas e braços esticados.'),
}

# Locomoção em velocidade humana (andar 0,8 a 2 m/s, trotar, correr, partir, parar, virar, de lado e de costas),
# do HOLD: um estilo só, de um mesmo intérprete. Ficam de fora os takes com objetos, no chão ou em alcance.
HOLD_STYLE = 'Natural'
HOLD_LABEL = ('Natural', 'Andar, trotar e correr em velocidade de gente, com partidas, paradas e giros.')
HOLD_JOG, HOLD_RUN = 1.6, 2.1  # m/s: com voo, é trote a partir da primeira; sem voo, corrida a partir da segunda
HOLD_FLIGHT = 0.03  # m, os dois pés acima disso: voo
HOLD_WALK = 0.2  # m/s, abaixo disso o intérprete só troca o peso de perna
HOLD_ARMS_KEEP = 9.0  # graus de abertura do braço pendurado; o intérprete anda com 25 a 30
HOLD_ARMS_SPREAD = 0.15  # parte da abertura além dessa que fica
HOLD_ELBOW = 0.3  # parte da dobra do cotovelo que fica fora da corrida; o intérprete anda com 60 a 75 graus
HOLD_STEADY = 0.6  # parte da inclinação da cabeça que se desfaz; o pescoço, metade
HOLD_LEVEL = {'Neck': 2.0, 'Head': 0.0}  # graus à frente no corpo, depois de o tronco endireitado
HOLD_LEAN = 3.0  # graus que o tronco de quem anda inclina; o intérprete anda curvado uns 12
HOLD_STEADY_SIGMA = 2.0  # quadros a 30 Hz
HOLD_TAKES = ('u4_*', 'S3_*', 'S6_*', 's1_*', 'Walk_*', 'Backward_*', '*sidestep', 'shuffle_*', '[CD][0-9]_*')
# Junta canônica -> junta do BVH do HOLD. Os dois repousam em T com os mesmos eixos; o pescoço dele tem duas.
HOLD_JOINTS = dict(zip(JOINTS, (
    'Hips', 'Spine', 'Spine1', 'Spine2', 'Spine3', 'Neck', 'Head',
    'RightShoulder', 'RightArm', 'RightForeArm', 'RightHand', 'LeftShoulder', 'LeftArm', 'LeftForeArm', 'LeftHand',
    'RightUpLeg', 'RightLeg', 'RightFoot', 'RightToeBase', 'LeftUpLeg', 'LeftLeg', 'LeftFoot', 'LeftToeBase')))
HOLD_BASIS = np.array([[-1.0, 0, 0], [0, 0, 1], [0, 1, 0]])  # Z para cima, +X à direita -> Y para cima, +X à esquerda

JUMP_ANGLE = 0.6  # rad entre quadros de 30 Hz, em qualquer junta
JUMP_DISTANCE = 0.2  # m entre quadros de 30 Hz do quadril
MIN_PIECE = 8
NECK, HEAD = JOINTS.index('Neck'), JOINTS.index('Head')
HEAD_LEVEL = {NECK: 12.0, HEAD: 0.0}  # graus à frente no corpo: a captura olha para o chão; mesma correção em todos os estilos
CONTACT_ON, CONTACT_OFF = 0.04, 0.07  # m, altura do ponto mais baixo (tornozelo ou ponta) acima do chão do trecho
SLIP_ON, SLIP_OFF = 0.2, 0.35  # m/s, velocidade horizontal desse ponto
GAIT_WALK = 0.1  # m/s, velocidade da raiz abaixo disso é parado
AIR_RUN = 0.04  # fração de quadros sem nenhum apoio numa janela de 1 s acima da qual o passo é trote
TROT_REACH = 50  # quadros a 30 Hz: até essa distância de um trote, ID e TR1 já têm os braços de quem corre
FAST_KEEP = {'FW': 0.95, 'FR': 1.8}  # m/s por categoria; janelas acima disso entram sem repetir outra (jogo e Rushed)
HEADING_SIGMA = 9.0  # quadros a 30 Hz; com 3 a direção balança com o passo
WINDOW = 60  # quadros (2 s a 30 Hz) da janela de poda
DUP_DIST = 0.7  # distância entre assinaturas abaixo da qual uma janela repete outra (≤150 mil quadros e ≤15 MB)
MIN_KEEP = 61  # quadros; menos que isso não serve à busca de movimento

FEAT_SCALE = 1024.0
ROOT_SCALE = 2048.0
HIPS_SCALE = 10000.0  # 0,1 mm


def read_bvh(path):
    """Devolve (R, root, offsets) em ordem canônica, em metros: R (F,23,3,3) locais, root (F,3)."""
    head, _, body = Path(path).read_text().partition('MOTION')
    names, parents, offsets, channels = [], [], [], []
    stack = []
    for line in head.splitlines():
        w = line.split()
        if not w:
            continue
        key = w[0]
        if key in ('ROOT', 'JOINT'):
            names.append(w[1])
            parents.append(stack[-1] if stack else -1)
            offsets.append([0.0, 0.0, 0.0])
            channels.append([])
            stack.append(len(names) - 1)
        elif key == 'End':
            stack.append(None)
        elif key == 'OFFSET' and stack[-1] is not None:
            offsets[stack[-1]] = [float(v) for v in w[1:4]]
        elif key == 'CHANNELS':
            channels[stack[-1]] = w[2:2 + int(w[1])]
        elif key == '}':
            stack.pop()
    match = re.search(r'Frames:\s*(\d+)\s*Frame Time:\s*([0-9.eE+-]+)', body)
    frames, frame_time = int(match.group(1)), float(match.group(2))
    if round(1 / frame_time) != 60 or names[0] != 'Hips' or sorted(names) != sorted(JOINTS):
        raise ValueError(f'{path}: BVH fora do formato 100STYLE (60 Hz, 23 juntas, raiz Hips)')
    data = np.array(body[match.end():].split(), dtype=np.float64).reshape(frames, -1)
    R = np.empty((frames, len(names), 3, 3))
    root = np.empty((frames, 3))
    col = 0
    for i, ch in enumerate(channels):
        axes, angles = [], []
        for c in ch:
            column = data[:, col]
            col += 1
            if c.endswith('position'):
                root[:, 'XYZ'.index(c[0])] = column / 100
            else:
                axes.append(c[0])
                angles.append(np.deg2rad(column))
        R[:, i] = _euler(axes, angles)
    order = [names.index(j) for j in JOINTS]
    offs = np.array(offsets)[order] / 100
    return R[:, order], root, offs


def read_hold(path, offsets, ankle):
    """(R, root) a 60 Hz no esqueleto da base: as rotações são as da captura, o quadril é escalado pelo comprimento
    das pernas e assentado para o tornozelo apoiado ficar a `ankle` metros do chão, como o resto da base."""
    head, _, body = Path(path).read_text().partition('MOTION')
    names, channels, vectors, stack = [], [], [], []
    for line in head.splitlines():
        w = line.split()
        if not w:
            continue
        if w[0] in ('ROOT', 'JOINT'):
            names.append(w[1])
            channels.append([])
            vectors.append(np.zeros(3))
            stack.append(len(names) - 1)
        elif w[0] == 'End':
            stack.append(None)
        elif w[0] == 'OFFSET' and stack[-1] is not None:
            vectors[stack[-1]] = np.array([float(v) for v in w[1:4]])
        elif w[0] == 'CHANNELS' and stack[-1] is not None:
            channels[stack[-1]] = w[2:2 + int(w[1])]
        elif w[0] == '}':
            stack.pop()
    match = re.search(r'Frames:\s*(\d+)\s*Frame Time:\s*([0-9.eE+-]+)', body)
    frames, rate = int(match.group(1)), round(1 / float(match.group(2)))
    if rate not in (60, 120) or not set(HOLD_JOINTS.values()) <= set(names):
        raise ValueError(f'{path}: BVH fora do formato HOLD (60 ou 120 Hz, esqueleto do intérprete)')
    step = rate // 60
    data = np.array(body[match.end():].split(), dtype=np.float64).reshape(frames, -1)[::step]
    R, position, col = {}, None, 0
    for name, ch in zip(names, channels):
        axes, angles, moved = [], [], np.zeros((len(data), 3))
        for c in ch:
            column = data[:, col]
            col += 1
            if c.endswith('position'):
                moved[:, 'XYZ'.index(c[0])] = column
            else:
                axes.append(c[0])
                angles.append(np.deg2rad(column))
        R[name] = _euler(axes, angles)
        if name == 'Hips':
            position = moved
    local = np.stack([R[HOLD_JOINTS[j]] for j in JOINTS], axis=1)
    local[:, JOINTS.index('Neck')] = R['Neck'] @ R['Neck1']
    local = HOLD_BASIS @ local @ HOLD_BASIS.T
    # No repouso do HOLD o pé não está assentado: o osso do pé e o da ponta descem ~14°. O pé gira até o osso da base
    # apontar para onde o dele aponta, e a ponta, até ficar deitada quando a dele está.
    for ankle_joint, toe_joint in ((LEFT_ANKLE, LEFT_TOE), (RIGHT_ANKLE, RIGHT_TOE)):
        bone = HOLD_BASIS @ vectors[names.index(HOLD_JOINTS[JOINTS[toe_joint]])]
        rest = math.atan2(offsets[toe_joint, 1], offsets[toe_joint, 2]) - math.atan2(bone[1], bone[2])
        foot = _axis('X', np.array(rest))
        tip = _axis('X', np.array(-math.atan2(bone[1], bone[2])))
        local[:, ankle_joint] = local[:, ankle_joint] @ foot
        local[:, toe_joint] = foot.T @ local[:, toe_joint] @ tip
    legs = sum(np.linalg.norm(vectors[names.index(n)]) for n in ('LeftLeg', 'LeftFoot'))
    scale = np.linalg.norm(offsets[[LEFT_KNEE, LEFT_ANKLE]], axis=1).sum() / legs
    root = position @ HOLD_BASIS.T * scale
    world = _forward(local, root, offsets)[1]
    low = np.minimum(world[:, LEFT_ANKLE, 1], world[:, RIGHT_ANKLE, 1])
    root[:, 1] += ankle - np.percentile(low, 20)
    return local, root


def _axis(axis, a):
    c, s = np.cos(a), np.sin(a)
    o, z = np.ones_like(a), np.zeros_like(a)
    rows = {'X': ((o, z, z), (z, c, -s), (z, s, c)),
            'Y': ((c, z, s), (z, o, z), (-s, z, c)),
            'Z': ((c, -s, z), (s, c, z), (z, z, o))}[axis]
    return np.stack([np.stack(r, axis=-1) for r in rows], axis=-2)


def _euler(axes, angles):
    mats = [_axis(a, t) for a, t in zip(axes, angles)]
    M = mats[0]
    for m in mats[1:]:
        M = M @ m
    return M


def _forward(R, root, offsets):
    F = len(root)
    Rw = np.empty_like(R)
    Pw = np.empty((F, len(JOINTS), 3))
    for j, p in enumerate(PARENTS):
        if p < 0:
            Rw[:, j] = R[:, j]
            Pw[:, j] = root
        else:
            Rw[:, j] = Rw[:, p] @ R[:, j]
            Pw[:, j] = Pw[:, p] + np.einsum('fab,b->fa', Rw[:, p], offsets[j])
    return Rw, Pw


def _grad(x):
    return np.gradient(x, axis=0) * FPS


def _smooth(x, sigma):
    r = int(3 * sigma)
    k = np.exp(-0.5 * (np.arange(-r, r + 1) / sigma) ** 2)
    k /= k.sum()
    flat = x.reshape(len(x), -1)
    padded = np.pad(flat, ((r, r), (0, 0)), mode='edge')
    out = np.stack([np.convolve(padded[:, c], k, mode='valid') for c in range(flat.shape[1])], axis=1)
    return out.reshape(x.shape)


def _to_root(v, c, s):
    return np.stack([v[:, 0] * c - v[:, 2] * s, v[:, 1], v[:, 0] * s + v[:, 2] * c], axis=1)


def _detrend(root):
    t = np.arange(len(root)) / FPS
    tc = t - t.mean()
    out = root.copy()
    for k in (0, 2):
        out[:, k] = root[:, k] - np.dot(tc, root[:, k]) / np.dot(tc, tc) * t
    return out


def _jumps(R, root):
    dot = np.einsum('fjab,fjab->fj', R[:-1], R[1:])
    angle = np.arccos(np.clip((dot - 1) * 0.5, -1, 1))
    step = np.linalg.norm(np.diff(root, axis=0), axis=1)
    return (angle.max(axis=1) > JUMP_ANGLE) | (step > JUMP_DISTANCE)


def _pieces(R, root):
    bounds = [0, *(np.flatnonzero(_jumps(R, root)) + 1).tolist(), len(root)]
    return [(a, b) for a, b in zip(bounds[:-1], bounds[1:]) if b - a >= MIN_PIECE]


def _signature(p, lo, hi):
    """Assinatura de uma janela: médias de características e de raiz; janelas parecidas repetem."""
    return np.concatenate([p['feat'][lo:hi].mean(axis=0), p['root'][lo:hi].mean(axis=0)])


def _select(pieces):
    """(índice, a, b) dos trechos de um estilo que entram na base.

    Pares (categoria, trecho). ID e TR1 entram inteiros. As demais categorias são cortadas em
    janelas de 2 s: entram janelas com transição de andar, as do começo e do fim de cada trecho,
    as rápidas (FAST_KEEP por categoria) e as que não repetem uma janela já escolhida.
    Sequências contíguas viram trechos; as menores que MIN_KEEP são descartadas.
    """
    seen = []
    out = []
    for k, (cat, p) in enumerate(pieces):
        F = len(p['root'])
        n = -(-F // WINDOW)
        gait = p['gait']
        sigs = {}
        for w in range(n):
            lo, hi = w * WINDOW, min(F, (w + 1) * WINDOW)
            g = gait[lo:hi]
            change = g.min() != g.max() or (lo > 0 and gait[lo - 1] != g[0])
            fast = p['speed'][lo:hi].max() > FAST_KEEP.get(cat, np.inf)
            if cat in KEEP_WHOLE or change or fast or w in (0, n - 1):
                sigs[w] = _signature(p, lo, hi)
                continue
            sig = _signature(p, lo, hi)
            ref = np.array(seen + list(sigs.values()))
            if ref.size == 0 or np.min(np.linalg.norm(ref - sig, axis=1)) > DUP_DIST:
                sigs[w] = sig
        kept = np.zeros(n, bool)
        kept[list(sigs)] = True
        for w0, w1 in _runs(kept):
            lo, hi = w0 * WINDOW, min(F, w1 * WINDOW)
            if hi - lo >= MIN_KEEP:
                out.append((k, lo, hi))
                seen.extend(sigs[w] for w in range(w0, w1))
    return out


def _runs(mask):
    """Intervalos (a, b) de posições contíguas verdadeiras em `mask`."""
    edges = np.flatnonzero(np.diff(np.concatenate([[0], mask.astype(np.int8), [0]])))
    return list(zip(edges[::2], edges[1::2]))


def _mat_to_quat(R):
    m00, m01, m02 = R[..., 0, 0], R[..., 0, 1], R[..., 0, 2]
    m10, m11, m12 = R[..., 1, 0], R[..., 1, 1], R[..., 1, 2]
    m20, m21, m22 = R[..., 2, 0], R[..., 2, 1], R[..., 2, 2]
    tr = m00 + m11 + m22
    cand = np.stack([
        np.stack([m21 - m12, m02 - m20, m10 - m01, 1 + tr], axis=-1),
        np.stack([1 + m00 - m11 - m22, m01 + m10, m02 + m20, m21 - m12], axis=-1),
        np.stack([m01 + m10, 1 - m00 + m11 - m22, m12 + m21, m02 - m20], axis=-1),
        np.stack([m02 + m20, m12 + m21, 1 - m00 - m11 + m22, m10 - m01], axis=-1)], axis=-2)
    pick = np.argmax(np.stack([1 + tr, 1 + m00 - m11 - m22, 1 - m00 + m11 - m22, 1 - m00 - m11 + m22], axis=-1), axis=-1)
    q = np.take_along_axis(cand, pick[..., None, None], axis=-2)[..., 0, :]
    return q / np.linalg.norm(q, axis=-1, keepdims=True)


def _continuous(q):
    dots = np.einsum('fjk,fjk->fj', q[1:], q[:-1])
    flips = np.concatenate([np.ones((1, q.shape[1])), np.cumprod(np.where(dots < 0, -1.0, 1.0), axis=0)])
    return q * flips[..., None]


OTHERS = np.array([[1, 2, 3], [0, 2, 3], [0, 1, 3], [0, 1, 2]])


def encode_rot(q):
    """Quaternion x,y,z,w -> u16[...,3], "menores três" de 15 bits com o índice omitido nos bits 15."""
    m = np.argmax(np.abs(q), axis=-1)
    sign = np.where(np.take_along_axis(q, m[..., None], axis=-1)[..., 0] < 0, -1.0, 1.0)
    v = np.take_along_axis(q * sign[..., None], OTHERS[m], axis=-1)
    c = np.clip(np.round((v * np.sqrt(2) * 0.5 + 0.5) * 32767), 0, 32767).astype(np.uint16)
    out = np.empty(c.shape, np.uint16)
    out[..., 0] = c[..., 0] | ((m & 1) << 15).astype(np.uint16)
    out[..., 1] = c[..., 1] | (((m >> 1) & 1) << 15).astype(np.uint16)
    out[..., 2] = c[..., 2]
    return out


def decode_rot(u):
    u = np.asarray(u, dtype=np.uint16)
    m = ((u[..., 0] >> 15) & 1) | (((u[..., 1] >> 15) & 1) << 1)
    v = ((u & 0x7FFF).astype(np.float64) / 32767 * 2 - 1) / np.sqrt(2)
    w = np.sqrt(np.maximum(0.0, 1 - np.sum(v * v, axis=-1)))
    q = np.zeros(u.shape[:-1] + (4,))
    np.put_along_axis(q, OTHERS[m], v, axis=-1)
    np.put_along_axis(q, m[..., None], w[..., None], axis=-1)
    return q


def _hysteresis(height, slip):
    on = np.zeros(len(height), np.uint8)
    state = False
    for i, (h, v) in enumerate(zip(height.tolist(), slip.tolist())):
        state = (h <= CONTACT_OFF and v <= SLIP_OFF) if state else (h < CONTACT_ON and v < SLIP_ON)
        on[i] = 255 if state else 0
    return on


def _contact(Pw, ankle, toe):
    """Apoio pelo ponto mais baixo (tornozelo ou ponta), com o chão nivelado no próprio trecho."""
    low_toe = Pw[:, toe, 1] < Pw[:, ankle, 1]
    height = np.where(low_toe, Pw[:, toe, 1], Pw[:, ankle, 1])
    point = np.where(low_toe[:, None], Pw[:, toe][:, [0, 2]], Pw[:, ankle][:, [0, 2]])
    slip = np.linalg.norm(_grad(point), axis=1)
    height = height - np.percentile(height, 1)
    return _hysteresis(height, slip)


def _airborne(contact):
    """Fração de quadros sem nenhum apoio numa janela de 1 s centrada em cada quadro."""
    air = (contact[:, 0] == 0) & (contact[:, 1] == 0)
    csum = np.concatenate([[0], np.cumsum(air)])
    F = len(air)
    half = round(FPS) // 2
    lo = np.clip(np.arange(F) - half, 0, F)
    hi = np.clip(np.arange(F) + half + 1, 0, F)
    return (csum[hi] - csum[lo]) / (hi - lo)


def _spread(mask, reach):
    """Quadros a até `reach` quadros de distância de um quadro marcado em `mask`."""
    csum = np.concatenate([[0], np.cumsum(mask)])
    F = len(mask)
    lo = np.clip(np.arange(F) - reach, 0, F)
    hi = np.clip(np.arange(F) + reach + 1, 0, F)
    return csum[hi] - csum[lo] > 0


def _gait(cat, speed, contact):
    """0 parado, 1 andar, 2 correr. Corre quem fica sem pé no chão, em qualquer velocidade, e todo o
    movimento das categorias de corrida (BR, FR e SR)."""
    moving = speed >= GAIT_WALK
    running = moving & (_airborne(contact) > AIR_RUN)
    if cat in KEEP_WHOLE:
        running = _spread(running, TROT_REACH)
    if cat.endswith('R'):
        running = moving
    return np.where(moving & running, 2, moving).astype(np.uint8)


def _heading(Pw):
    """Ângulo de frente do corpo no plano XZ, suavizado, e o yaw sem saltos."""
    left = (Pw[:, LEFT_HIP] - Pw[:, RIGHT_HIP]) + (Pw[:, LEFT_SHOULDER] - Pw[:, RIGHT_SHOULDER])
    fwd = _smooth(left[:, [0, 2]], HEADING_SIGMA)
    theta = np.arctan2(-fwd[:, 1], fwd[:, 0])
    return theta, np.unwrap(theta)


def _rotate_root(R, c, s):
    """Leva a raiz para o espaço do corpo (frente em +Z) e devolve uma cópia."""
    M = np.zeros((len(c), 3, 3))
    M[:, 0, 0], M[:, 0, 2], M[:, 1, 1], M[:, 2, 0], M[:, 2, 2] = c, -s, 1, s, c
    R = R.copy()
    R[:, 0] = M @ R[:, 0]
    return R


def _pitch(Rw, j):
    """Inclinação para a frente (graus) do eixo Y do osso j, no espaço do corpo."""
    return np.degrees(np.arctan2(Rw[:, j, 2, 1], Rw[:, j, 1, 1]))


def _level_head(R, root, offsets, tilt):
    """Gira pescoço e cabeça em torno de X do corpo pelo ângulo constante de tilt (rad)."""
    Rw, _ = _forward(R, root, offsets)
    neck = _axis('X', np.array(tilt[NECK])) @ Rw[:, NECK]
    head = _axis('X', np.array(tilt[HEAD])) @ Rw[:, HEAD]
    R = R.copy()
    R[:, NECK] = np.swapaxes(Rw[:, PARENTS[NECK]], -1, -2) @ neck
    R[:, HEAD] = np.swapaxes(neck, -1, -2) @ head
    return R


def _head_correction(origin, cuts, offsets):
    """Ângulos (rad) que levam a mediana de pescoço e cabeça de Neutral_ID aos níveis de HEAD_LEVEL."""
    R, root, _ = read_bvh(origin / 'Neutral' / 'Neutral_ID.bvh')
    start, stop = cuts['Neutral']['ID']
    R, root = R[start:stop + 1:2], root[start:stop + 1:2]
    Rw, Pw = _forward(R, root, offsets)
    theta, _ = _heading(Pw)
    Rw, _ = _forward(_rotate_root(R, np.cos(theta), np.sin(theta)), root, offsets)
    return {j: float(np.radians(HEAD_LEVEL[j] - np.median(_pitch(Rw, j)))) for j in HEAD_LEVEL}


def _piece(R, root, offsets, cat, tilt):
    """Processa um trecho contínuo a 30 Hz: pose, espaço da raiz, características, contato e andar."""
    raw_root = root
    if cat in DRIFT:
        root = _detrend(root)
    F = len(root)
    Rw, Pw = _forward(R, root, offsets)
    # O contato usa a captura crua: remover a deriva da raiz desliza os pés no mundo e apaga o apoio.
    Pc = _forward(R, raw_root, offsets)[1] if cat in DRIFT else Pw
    floor = root * np.array([1.0, 0.0, 1.0])
    theta, yaw = _heading(Pw)
    c, s = np.cos(theta), np.sin(theta)

    vel_root = _grad(floor)
    vr = _to_root(vel_root, c, s)
    speed = _smooth(np.linalg.norm(vel_root[:, [0, 2]], axis=1)[:, None], 3.0)[:, 0]

    feat = np.empty((F, FEATURES))
    feat[:, 0:3] = _to_root(Pw[:, LEFT_ANKLE] - floor, c, s)
    feat[:, 3:6] = _to_root(Pw[:, RIGHT_ANKLE] - floor, c, s)
    feat[:, 6:9] = _to_root(_grad(Pw[:, LEFT_ANKLE]), c, s)
    feat[:, 9:12] = _to_root(_grad(Pw[:, RIGHT_ANKLE]), c, s)
    feat[:, 12:15] = _to_root(_grad(root), c, s)
    for n, k in enumerate(HORIZON):
        ahead = np.minimum(np.arange(F) + k, F - 1)
        d = _to_root(floor[ahead] - floor, c, s)
        feat[:, 15 + 2 * n] = d[:, 0]
        feat[:, 16 + 2 * n] = d[:, 2]
        dy = yaw[ahead] - yaw
        feat[:, 21 + 2 * n] = np.sin(dy)
        feat[:, 22 + 2 * n] = np.cos(dy)

    contact = np.empty((F, 2), np.uint8)
    for col, (ankle, toe) in enumerate(((LEFT_ANKLE, LEFT_TOE), (RIGHT_ANKLE, RIGHT_TOE))):
        contact[:, col] = _contact(Pc, ankle, toe)

    R = _level_head(_rotate_root(R, c, s), root, offsets, tilt)

    return {
        'rot': encode_rot(_continuous(_mat_to_quat(R))),
        'feat': feat,
        'hips': _to_root(root - floor, c, s),
        'root': np.stack([vr[:, 0], vr[:, 2], _grad(yaw)], axis=1),
        'contact': contact,
        'gait': _gait(cat, speed, contact),
        'speed': speed,
    }


def _read_cuts(path):
    with open(path, newline='', encoding='utf-8') as f:
        rows = {r['STYLE_NAME']: r for r in csv.DictReader(f)}
    return {style: {c: (int(rows[style][f'{c}_START']), int(rows[style][f'{c}_STOP'])) for c in CATEGORIES}
            for style in LABELS}


def _read_symmetric(path):
    with open(path, newline='', encoding='utf-8') as f:
        return {r['Style Name']: r['Symmetric'] == 'Yes' for r in csv.DictReader(f)}


def _symmetric_mean(mean):
    m = mean.copy()
    for i in range(FEATURES):
        j = MIRROR_SRC[i]
        if MIRROR_SIGN[i] < 0:
            m[i] = 0.0
        elif j > i:
            m[i] = m[j] = 0.5 * (m[i] + m[j])
    return m


def _group_dev(feat, mean):
    dev = np.empty(FEATURES)
    for a, b in GROUPS:
        dev[a:b] = np.sqrt(np.mean((feat[:, a:b] - mean[a:b]) ** 2))
    return np.maximum(dev, 1e-6)


def _quantize(x, scale):
    return np.clip(np.round(x * scale), -32767, 32767).astype(np.int16)


def _delta(a):
    d = np.empty_like(a)
    d[0] = a[0]
    d[1:] = a[1:] - a[:-1]
    return d


def _undelta(d):
    return np.cumsum(d, axis=0, dtype=np.uint16)


def _write_arrays(path, arrays):
    header = json.dumps([{'name': n, 'dtype': a.dtype.str, 'shape': list(a.shape)}
                         for n, a in arrays.items()]).encode('utf-8')
    body = b''.join(np.ascontiguousarray(a).tobytes() for a in arrays.values())
    data = b'VMX1' + struct.pack('<I', len(header)) + header + body
    Path(path).write_bytes(lzma.compress(data, format=lzma.FORMAT_XZ, check=lzma.CHECK_CRC64,
                                         preset=9 | lzma.PRESET_EXTREME))


def _read_arrays(path):
    data = lzma.decompress(Path(path).read_bytes())
    if data[:4] != b'VMX1':
        raise ValueError(f'{path}: base de movimento inválida')
    (size,) = struct.unpack_from('<I', data, 4)
    pos = 8 + size
    arrays = {}
    for h in json.loads(data[8:pos]):
        dt = np.dtype(h['dtype'])
        count = int(np.prod(h['shape']))
        arrays[h['name']] = np.frombuffer(data, dtype=dt, count=count, offset=pos).reshape(h['shape'])
        pos += count * dt.itemsize
    return arrays


def _ankle(contact, feat, mean, dev):
    """Altura do tornozelo com o pé no chão, em metros: a captura não a informa."""
    height = np.stack([feat[:, k] * dev[k] + mean[k] for k in (1, 4)], axis=1)[contact == 255]
    return np.partition(height, len(height) // 2)[len(height) // 2]


def _style_pieces(origin, style, cuts, offsets, tilt):
    """(categoria, trecho processado) de um estilo do 100STYLE e quantos quadros foram lidos."""
    pieces, read = [], 0
    for cat in CATEGORIES:
        R, root, _ = read_bvh(origin / style / f'{style}_{cat}.bvh')
        start, stop = cuts[style][cat]
        R, root = R[start:stop + 1:2], root[start:stop + 1:2]
        read += len(root)
        for a, b in _pieces(R, root):
            pieces.append((cat, _piece(R[a:b], root[a:b], offsets, cat, tilt)))
    return pieces, read


def _steady_head(R, root, offsets):
    """Cabeça firme: o intérprete olha muito para o chão e a cabeça dele treme mais que a de quem anda na rua. Alisa
    pescoço e cabeça no corpo e tira deles parte da inclinação para a frente, para trás e para os lados."""
    world, at = _forward(R, root, offsets)
    theta, _ = _heading(at)
    body = _rotate_root(np.broadcast_to(np.eye(3), (len(root), 1, 3, 3)).copy(), np.cos(theta), np.sin(theta))[:, 0]
    out = {}
    for joint, share in ((NECK, HOLD_STEADY / 2), (HEAD, HOLD_STEADY)):
        seen = body @ world[:, joint]
        smooth = _smooth(_continuous(_mat_to_quat(seen)[:, None])[:, 0], HOLD_STEADY_SIGMA)
        x, y, z, w = (smooth / np.linalg.norm(smooth, axis=1)[:, None]).T
        seen = np.stack([
            np.stack([1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)], axis=-1),
            np.stack([2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)], axis=-1),
            np.stack([2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)], axis=-1)], axis=-2)
        up = seen[:, :, 1]
        level = math.radians(HOLD_LEVEL[JOINTS[joint]])
        axis = np.cross(up, [0.0, math.cos(level), math.sin(level)])
        sine = np.linalg.norm(axis, axis=1)
        angle = np.arctan2(sine, up @ [0.0, math.cos(level), math.sin(level)]) * share
        axis /= np.maximum(sine, 1e-9)[:, None]
        skew = np.zeros((len(root), 3, 3))
        skew[:, 2, 1], skew[:, 0, 2], skew[:, 1, 0] = axis[:, 0], axis[:, 1], axis[:, 2]
        skew -= np.swapaxes(skew, 1, 2)
        turn = np.eye(3) + np.sin(angle)[:, None, None] * skew + (1 - np.cos(angle))[:, None, None] * (skew @ skew)
        out[joint] = np.swapaxes(body, 1, 2) @ turn @ seen
    R = R.copy()
    R[:, NECK] = np.swapaxes(world[:, PARENTS[NECK]], 1, 2) @ out[NECK]
    R[:, HEAD] = np.swapaxes(out[NECK], 1, 2) @ out[HEAD]
    return R


def _walking(root):
    """Por quadro a 30 Hz, 1 em quem anda ou está parado, 0 em quem corre."""
    speed = _smooth(np.linalg.norm(np.gradient(root[:, [0, 2]], axis=0), axis=1)[:, None] * FPS, 6.0)[:, 0]
    return np.clip((HOLD_RUN - speed) / (HOLD_RUN - HOLD_JOG), 0.0, 1.0)


def _upright(R, root, offsets):
    """Tronco de quem anda na rua: fora da corrida, tira a curvatura do intérprete, que empurrava o pescoço para fora
    da gola. Gira da primeira junta da coluna para cima; pernas e quadril ficam como estão."""
    world, at = _forward(R, root, offsets)
    theta, _ = _heading(at)
    body = _rotate_root(np.broadcast_to(np.eye(3), (len(root), 1, 3, 3)).copy(), np.cos(theta), np.sin(theta))[:, 0]
    chest, top = JOINTS.index('Chest'), JOINTS.index('Chest4')
    up = (body @ world[:, top])[:, :, 1]
    lean = _smooth(np.arctan2(up[:, 2], up[:, 1])[:, None], 6.0)[:, 0]
    back = np.maximum(lean - math.radians(HOLD_LEAN), 0.0) * _walking(root)
    turn = _turns(np.broadcast_to([1.0, 0.0, 0.0], (len(root), 3)), -back)
    R = R.copy()
    R[:, chest] = np.swapaxes(world[:, PARENTS[chest]], 1, 2) @ np.swapaxes(body, 1, 2) @ turn @ body @ world[:, chest]
    return R


def _turns(axis, angle):
    """Matriz (F,3,3) de `angle` (F) radianos em torno de `axis` (F,3)."""
    axis = axis / np.maximum(np.linalg.norm(axis, axis=1), 1e-9)[:, None]
    skew = np.zeros((len(axis), 3, 3))
    skew[:, 2, 1], skew[:, 0, 2], skew[:, 1, 0] = axis[:, 0], axis[:, 1], axis[:, 2]
    skew -= np.swapaxes(skew, 1, 2)
    return np.eye(3) + np.sin(angle)[:, None, None] * skew + (1 - np.cos(angle))[:, None, None] * (skew @ skew)


def _tuck_arms(R, root, offsets):
    """Braços de quem anda na rua, sem mexer no balanço: o braço pendurado fica junto do corpo, o antebraço não aponta
    para dentro (senão a mão vai parar na barriga) e, fora da corrida, o cotovelo fica quase solto."""
    world, at = _forward(R, root, offsets)
    theta, _ = _heading(at)
    body = _rotate_root(np.broadcast_to(np.eye(3), (len(root), 1, 3, 3)).copy(), np.cos(theta), np.sin(theta))[:, 0]
    walking = _walking(root)
    ahead = np.broadcast_to([0.0, 0.0, 1.0], (len(root), 3))
    keep = math.radians(HOLD_ARMS_KEEP)
    R = R.copy()
    for side, outward in (('Left', 1.0), ('Right', -1.0)):
        shoulder, elbow, wrist = (JOINTS.index(side + name) for name in ('Shoulder', 'Elbow', 'Wrist'))

        def seen(a, b):
            v = np.einsum('fij,fj->fi', body, at[:, b] - at[:, a])
            return v / np.linalg.norm(v, axis=1)[:, None]

        upper, fore = seen(shoulder, elbow), seen(elbow, wrist)
        hanging = np.clip(-upper[:, 1], 0.0, 1.0)  # erguido para a frente ou para o alto, o braço fica como está
        opening = np.arctan2(outward * upper[:, 0], -upper[:, 1])
        close = _turns(ahead, -outward * np.maximum(opening - keep, 0.0) * (1 - HOLD_ARMS_SPREAD) * hanging)
        upper, fore = (np.einsum('fij,fj->fi', close, v) for v in (upper, fore))
        flex = np.arccos(np.clip(np.sum(upper * fore, axis=1), -1.0, 1.0))
        unbend = _turns(np.cross(fore, upper), flex * (1 - HOLD_ELBOW) * walking * hanging)
        fore = np.einsum('fij,fj->fi', unbend, fore)
        inward = np.maximum(keep - np.arctan2(outward * fore[:, 0], -fore[:, 1]), 0.0)
        spread = _turns(ahead, outward * inward * np.clip(-fore[:, 1], 0.0, 1.0) * hanging)

        # Do corpo para o mundo; o cotovelo leva o fechamento do ombro, a dobra desfeita e a abertura do antebraço.
        back = np.swapaxes(body, 1, 2)
        upper_world = back @ close @ body @ world[:, shoulder]
        fore_world = back @ spread @ unbend @ close @ body @ world[:, elbow]
        R[:, shoulder] = np.swapaxes(world[:, PARENTS[shoulder]], 1, 2) @ upper_world
        R[:, elbow] = np.swapaxes(upper_world, 1, 2) @ fore_world
    return R


def _hold_feet(R, root, offsets):
    """Altura do ponto mais baixo de cada pé (esquerdo, direito) acima do chão do trecho."""
    world = _forward(R, root, offsets)[1]
    feet = np.stack([world[:, list(pair), 1].min(axis=1)
                     for pair in ((LEFT_ANKLE, LEFT_TOE), (RIGHT_ANKLE, RIGHT_TOE))], axis=1)
    return feet - np.percentile(feet, 1, axis=0)


def _hold_gait(feet, speed):
    """0 parado, 1 andar, 2 correr. A pisada do HOLD escorrega mais que o limite do apoio: aqui corre quem passa da
    velocidade de quem anda ou, já em trote, tira os dois pés do chão."""
    flight = feet.min(axis=1) > HOLD_FLIGHT
    airborne = np.convolve(np.pad(flight.astype(float), 15, mode='edge'), np.ones(31) / 31, mode='valid') > AIR_RUN
    running = (speed > HOLD_RUN) | (airborne & (speed > HOLD_JOG))
    running = _spread(running, TROT_REACH)  # Na arrancada e na chegada os braços ainda são de quem corre.
    return np.where(speed >= HOLD_WALK, 1 + running, 0).astype(np.uint8)


def _hold_pieces(origin, offsets, ankle):
    takes = sorted({path for pattern in HOLD_TAKES for path in origin.glob(f'{pattern}.bvh')})
    if not takes:
        raise FileNotFoundError(f'{origin}: nenhum take do HOLD para o estilo {HOLD_STYLE}')
    pieces, read = [], 0
    level = {j: 0.0 for j in HEAD_LEVEL}  # A captura já olha para a frente, nos mesmos níveis.
    for path in takes:
        R, root = read_hold(path, offsets, ankle)
        R, root = R[::2], root[::2]
        R = _tuck_arms(_steady_head(_upright(R, root, offsets), root, offsets), root, offsets)
        read += len(root)
        for a, b in _pieces(R, root):
            piece = _piece(R[a:b], root[a:b], offsets, 'HOLD', level)
            feet = _hold_feet(R[a:b], root[a:b], offsets)
            piece['gait'] = _hold_gait(feet, piece['speed'])
            # Quem anda ou está parado tem sempre um pé no chão: o apoio que escorrega não é voo.
            lost = (piece['gait'] < 2) & ~piece['contact'].any(axis=1)
            piece['contact'][lost, feet[lost].argmin(axis=1)] = 1
            pieces.append(('HOLD', piece))
    return pieces, read


def import_dataset(origin=DATASET, out_dir=MOTION_DIR, hold=HOLD):
    """Põe na base os estilos de LABELS e o do HOLD que faltam nela.

    Os que já estão ficam como estão, com as medidas que normalizam a busca e assentam os corpos: um estilo novo
    não muda o movimento de quem não o usa.
    """
    origin, out_dir = Path(origin), Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    old = _read_arrays(out_dir / BASE.name) if (out_dir / BASE.name).exists() else None
    styles = json.loads((out_dir / INDEX.name).read_text(encoding='utf-8'))['styles'] if old else []
    known = {style['id'] for style in styles}
    missing = [style for style in (*LABELS, HOLD_STYLE) if style not in known]
    if not missing:
        print('A base já tem todos os estilos.')
        return
    if old:
        offsets = old['offsets']
    else:
        _, _, offsets = read_bvh(origin / 'Neutral' / 'Neutral_FW.bvh')
    cuts = symmetric = tilt = None
    if any(style != HOLD_STYLE for style in missing):
        cuts = _read_cuts(origin / 'Frame_Cuts.csv')
        symmetric = _read_symmetric(origin / 'Dataset_List.csv')
        tilt = _head_correction(origin, cuts, offsets)
    started = time.perf_counter()

    acc = {k: [] for k in ('rot', 'feat', 'hips', 'root', 'contact', 'gait')}
    clips = old['clips'].tolist() if old else []
    frames, read = len(old['gait']) if old else 0, 0
    for style in missing:
        index = len(styles)
        if style == HOLD_STYLE:
            # Sem base anterior, o tornozelo sai das capturas já importadas nesta rodada.
            ankle = float(old['ankle'][0]) if old else _ankle(
                np.concatenate(acc['contact']), np.concatenate(acc['feat']), np.zeros(FEATURES), np.ones(FEATURES))
            pieces, count = _hold_pieces(Path(hold), offsets, ankle)
            (label, description), mirrored = HOLD_LABEL, True
        else:
            pieces, count = _style_pieces(origin, style, cuts, offsets, tilt)
            (label, description), mirrored = LABELS[style], symmetric[style]
        read += count
        style_gait, style_speed = [], []
        for k, s0, s1 in _select(pieces):
            p = pieces[k][1]
            for key in acc:
                acc[key].append(p[key][s0:s1])
            clips.append((index, frames, s1 - s0))
            frames += s1 - s0
            style_gait.append(p['gait'][s0:s1])
            style_speed.append(p['speed'][s0:s1])
        gait = np.concatenate(style_gait)
        speed = np.concatenate(style_speed)
        gaits = {'idle': {'seconds': round(float(np.sum(gait == 0)) / FPS, 2)}}
        for g, name in ((1, 'walk'), (2, 'run')):
            sel = gait == g
            gaits[name] = {'seconds': round(float(sel.sum()) / FPS, 2),
                           'speed': round(float(np.median(speed[sel])), 3) if sel.any() else 0.0}
        styles.append({'id': style, 'label': label, 'description': description,
                       'symmetric': mirrored, 'gaits': gaits})

    rot = np.concatenate(acc['rot'])
    feat = np.concatenate(acc['feat'])
    hips = np.concatenate(acc['hips'])
    root = np.concatenate(acc['root'])
    contact = np.concatenate(acc['contact'])
    mean = old['mean'] if old else _symmetric_mean(feat.mean(axis=0)).astype('<f4')
    dev = old['dev'] if old else _group_dev(feat, mean).astype('<f4')
    normalized = (feat - mean) / dev
    saturated = int(np.sum(np.abs(normalized) * FEAT_SCALE > 32767))
    feat_q = _quantize(normalized, FEAT_SCALE)

    def grown(name, new):
        """O que já estava na base, desfeito das diferenças, e o novo depois."""
        return _delta(np.concatenate([_undelta(old[name]), new]) if old else new)

    _write_arrays(out_dir / BASE.name, {
        'parents': np.array(PARENTS, '<i4'),
        'offsets': old['offsets'] if old else offsets.astype('<f4'),
        'mean': mean,
        'dev': dev,
        'ankle': old['ankle'] if old else np.array([_ankle(contact, feat_q.astype(np.float32) / FEAT_SCALE, mean, dev)], '<f4'),
        'clips': np.array(clips, '<u4'),
        'rot': grown('rot', rot),
        'feat': grown('feat', feat_q.view(np.uint16)),
        'hips': grown('hips', _quantize(hips, HIPS_SCALE).view(np.uint16)),
        'root': grown('root', _quantize(root, ROOT_SCALE).view(np.uint16)),
        'contact': np.concatenate([old['contact'], contact]) if old else contact,
        'gait': np.concatenate([old['gait'], *acc['gait']] if old else acc['gait']),
    })
    index = {'format': 1,
             'source': {'doi': '10.1145/3522618', 'authors': 'Ian Mason, Sebastian Starke, Taku Komura',
                        'license': 'CC BY 4.0', 'url': 'https://zenodo.org/records/8127870'},
             'hold_source': {'authors': 'RAI Institute, Boston Dynamics', 'license': 'CC BY 4.0',
                             'url': 'https://github.com/rai-opensource/hold'},
             'styles': styles}
    (out_dir / INDEX.name).write_text(json.dumps(index, ensure_ascii=False, indent=1) + '\n', encoding='utf-8')
    credits = (
        '100STYLE Dataset, Ian Mason, Sebastian Starke, Taku Komura.\n'
        'DOI: 10.1145/3522618\n'
        'Licença: CC BY 4.0, https://creativecommons.org/licenses/by/4.0/\n'
        'Fonte: https://zenodo.org/records/8127870\n'
        f'Modificações: seleção de {len(styles) - 1} estilos e corte de trechos repetidos; 30 quadros por segundo; proporções de '
        'um só corpo; pescoço e cabeça erguidos; medidas de busca, apoio dos pés e tipo de andar calculados; '
        'transferência para o esqueleto dos personagens; compactação.\n'
        '\n'
        'HOLD: Humanoid Omniskill Loco-manipulation Dataset, RAI Institute e Boston Dynamics (2026).\n'
        'Licença: CC BY 4.0, https://creativecommons.org/licenses/by/4.0/\n'
        'Fonte: https://github.com/rai-opensource/hold\n'
        f'Modificações: takes de locomoção reunidos no estilo {HOLD_STYLE}; corte de trechos repetidos; 30 quadros por '
        'segundo; rotações passadas ao esqueleto da base, quadril escalado e assentado; tronco endireitado fora da corrida; pescoço e cabeça alisados e erguidos; braços aproximados do corpo e cotovelos soltos fora da corrida; medidas de busca, apoio dos '
        'pés e tipo de andar calculados; compactação.\n')
    (out_dir / CREDITS.name).write_text(credits, encoding='utf-8')

    elapsed = time.perf_counter() - started
    print(f'{frames} quadros a 30 Hz em {len(clips)} trechos ({read} lidos a 30 Hz antes dos cortes), '
          f'{saturated} valores saturados')
    stats = f'{(out_dir / BASE.name).stat().st_size / 1e6:.2f} MB em {elapsed:.0f} s'
    if os.name == 'posix':
        import resource
        stats += f', pico {resource.getrusage(resource.RUSAGE_SELF).ru_maxrss / 1024:.0f} MB'
    print(stats)


def _text(s):
    b = s.encode('utf-8')
    return struct.pack('<H', len(b)) + b


def pack(output, catalog=None):
    output = Path(output)
    known, table = styles(), cast.read(catalog)['motion']
    validate(table, catalog)
    a = _read_arrays(BASE)
    rot = _undelta(a['rot'])
    feat = _undelta(a['feat']).view(np.int16).astype(np.float32) / FEAT_SCALE
    hips = _undelta(a['hips']).view(np.int16)
    root = _undelta(a['root']).view(np.int16).astype(np.float32) / ROOT_SCALE
    clips = a['clips']
    offsets = a['offsets'].astype('<f4').copy()
    offsets[0] = (0.0, -(offsets[LEFT_HIP, 1] + offsets[LEFT_KNEE, 1] + offsets[LEFT_ANKLE, 1]), 0.0)
    profile = json.dumps(table, ensure_ascii=False, sort_keys=True).encode('utf-8')

    tmp = output.with_name(output.name + '.tmp')
    with open(tmp, 'wb') as f:
        f.write(b'VMOT')
        f.write(struct.pack('<IfIIIII', 2, FPS, len(JOINTS), len(known), len(clips), len(rot), FEATURES))
        f.write(a['parents'].astype('<i4').tobytes())
        f.write(offsets.tobytes())
        f.write(a['mean'].astype('<f4').tobytes())
        f.write(a['dev'].astype('<f4').tobytes())
        f.write(a['ankle'].astype('<f4').tobytes())
        for s in known:
            f.write(_text(s['id']) + _text(s['label']) + _text(s['description']))
            f.write(struct.pack('<B', int(s['symmetric'])))
        f.write(clips.astype('<u4').tobytes())
        f.write(feat.astype('<f4').tobytes())
        f.write(rot.astype('<u2').tobytes())
        f.write(hips.astype('<i2').tobytes())
        f.write(root.astype('<f4').tobytes())
        f.write(a['contact'].tobytes())
        f.write(a['gait'].tobytes())
        f.write(struct.pack('<I', len(profile)) + profile)
    os.replace(tmp, output)
    print(f'{output}: {len(rot)} quadros, {len(clips)} trechos, {output.stat().st_size / 1e6:.2f} MB')


def styles():
    """Estilos da base (id, rótulo, descrição, simetria e tempos por andar), na ordem do pacote."""
    return json.loads(INDEX.read_text(encoding='utf-8'))['styles']


def catalog(path=None):
    """Tabela `motion` do catálogo de elenco; sem `path`, o do projeto ou o livre."""
    return cast.read(path)['motion']


def overlay(base, draft):
    """Tabela com `draft` por cima de `base`, perfil a perfil e campo a campo (RFC 7386, como no motor):
    listas são trocadas inteiras e None apaga."""
    if not isinstance(draft, dict):
        return deepcopy(draft)
    result = deepcopy(base) if isinstance(base, dict) else {}
    for name, value in draft.items():
        if value is None:
            result.pop(name, None)
        else:
            result[name] = overlay(result.get(name), value)
    return result


def _without_movement(entry):
    return {k: v for k, v in entry.items() if k != 'movement'}


def _apply_movement(profile, movement):
    patch = {k: movement[k] for k in MOVEMENT_PROFILE_FIELDS if k in movement}
    result = overlay(profile, patch) if patch else deepcopy(profile)
    for state in movement.get('states', ()):
        when = state.get('when')
        if when is not None:
            result.setdefault('styles', {})[when] = list(state['styles'])
    return result


def _collect_movements(table, movements):
    if movements is not None:
        return movements
    return {k[1:]: v for k, v in table.items() if isinstance(k, str) and k.startswith('@') and isinstance(v, dict)}


def _chosen_movement(table, keys):
    if not keys:
        return None
    if len(keys) == 1:
        entry = table.get(keys[0])
        if isinstance(entry, dict) and isinstance(entry.get('movement'), str):
            return entry['movement']
        return None
    inst_key, model_key = keys[0], keys[1]
    model_entry = table.get(model_key) if model_key and isinstance(table.get(model_key), dict) else None
    inst_entry = table.get(inst_key) if inst_key and inst_key != model_key and isinstance(table.get(inst_key), dict) else None
    mov_id = (inst_entry or {}).get('movement') or (model_entry or {}).get('movement')
    return mov_id if isinstance(mov_id, str) and mov_id else None


def validate_movement(mov_id, spec, *, base_profile=None, known=None):
    """Confere a definição de um movimento nomeado (nome, estados livres, `when` e ajustes de perfil)."""
    entity = f'movement/{mov_id}'
    if not isinstance(spec, dict):
        raise Invalid(entity, 'movement', 'a definição do movimento precisa ser um objeto',
                      'Informe um objeto JSON com name e states.')
    for field in spec:
        if field not in MOVEMENT_FIELDS:
            raise Invalid(entity, field, f'campo desconhecido "{field}"',
                          f'Use apenas {", ".join(MOVEMENT_FIELDS)}.')
    name = spec.get('name')
    if not isinstance(name, str) or '\x00' in name or not name.strip() or name != name.strip():
        raise Invalid(entity, 'name', 'nome de movimento ausente ou inválido',
                      'Informe um nome não vazio sem espaços nas pontas.')
    state_list = spec.get('states')
    if not isinstance(state_list, list):
        raise Invalid(entity, 'states', 'lista de estados ausente ou inválida',
                      'Informe uma lista de estados (pode ser vazia).')
    if known is None:
        known = {style['id']: style['gaits'] for style in styles()}
    seen_names = set()
    seen_when = set()
    when_styles = {}
    for index, state in enumerate(state_list):
        where = f'states[{index}]'
        if not isinstance(state, dict):
            raise Invalid(entity, where, 'cada estado precisa ser um objeto',
                          'Informe name e styles para cada estado.')
        for field in state:
            if field not in STATE_FIELDS:
                raise Invalid(entity, f'{where}.{field}', f'campo desconhecido "{field}"',
                              f'Use apenas {", ".join(STATE_FIELDS)}.')
        if 'name' not in state or 'styles' not in state:
            raise Invalid(entity, where, 'estado sem "name" ou "styles"',
                          'Informe name e styles para cada estado.')
        sname = state.get('name')
        if (not isinstance(sname, str) or '\x00' in sname or sname != sname.strip()
                or not (1 <= len(sname) <= STATE_MAX_LEN)):
            raise Invalid(entity, f'{where}.name', 'nome de estado ausente ou inválido',
                          f'Informe um nome sem espaços nas pontas, de 1 a {STATE_MAX_LEN} caracteres.')
        if sname == NORMAL_STATE:
            raise Invalid(entity, f'{where}.name', '"Normal" é reservado e volta ao automático',
                          'Escolha outro nome para o estado.')
        if sname in seen_names:
            raise Invalid(entity, f'{where}.name', f'nome de estado repetido: "{sname}"',
                          'Dê um nome único a cada estado deste movimento.')
        seen_names.add(sname)
        sstyles = state.get('styles')
        if not isinstance(sstyles, list) or not sstyles:
            raise Invalid(entity, f'{where}.styles', 'lista de estilos vazia ou inválida',
                          'Escolha ao menos um estilo da base para o estado.')
        for style in sstyles:
            if not isinstance(style, str) or style not in known:
                raise Invalid(entity, f'{where}.styles', f'o estilo "{style}" não existe na base',
                              'Escolha apenas estilos existentes na base.')
        when = state.get('when')
        if 'when' in state and when is not None:
            if not isinstance(when, str) or when not in WHEN_TAGS:
                raise Invalid(entity, f'{where}.when', f'etiqueta desconhecida "{when}"',
                              f'Use uma de: {", ".join(WHEN_TAGS)}.')
            if when in seen_when:
                raise Invalid(entity, f'{where}.when', f'a etiqueta "{when}" já foi usada em outro estado',
                              'Use cada etiqueta no máximo uma vez por movimento.')
            seen_when.add(when)
        seconds = {g: sum(known[s][g]['seconds'] for s in sstyles) for g in GAITS}
        if when in GAITS:
            if seconds[when] <= 0:
                raise Invalid(entity, f'{where}.styles', f'nenhum dos estilos tem o andar "{when}"',
                              'Escolha estilos que tenham trechos para esse andar.')
        elif not (seconds['idle'] > 0 and seconds['walk'] + seconds['run'] > 0):
            raise Invalid(entity, f'{where}.styles', 'os estilos precisam ter trechos parados e em movimento',
                          'Escolha estilos com trechos parados e de caminhada ou corrida.')
        if when is not None:
            when_styles[when] = list(sstyles)
    base = deepcopy(catalog()['*']) if base_profile is None else deepcopy(base_profile)
    patch = {k: spec[k] for k in MOVEMENT_PROFILE_FIELDS if k in spec}
    if when_styles:
        patch['styles'] = when_styles
    _check(mov_id, overlay(base, patch), known)


def effective(table, *keys, movements=None):
    """Perfil completo: "*" e, por cima, modelo, movimento escolhido e instância.
    A chave mais específica vem primeiro (instância, modelo) e vence."""
    defs = _collect_movements(table, movements)
    result = deepcopy(table['*'])
    if not keys:
        return result
    if len(keys) == 1:
        entry = table.get(keys[0]) if isinstance(table.get(keys[0]), dict) else None
        if entry is not None:
            mov_id = entry.get('movement')
            if isinstance(mov_id, str) and mov_id:
                result = _apply_movement(result, defs[mov_id])
            result = overlay(result, _without_movement(entry))
        return result
    inst_key, model_key = keys[0], keys[1]
    model_entry = table.get(model_key) if model_key and model_key in table and isinstance(table[model_key], dict) else None
    inst_entry = (table.get(inst_key)
                  if inst_key and inst_key != model_key and inst_key in table and isinstance(table[inst_key], dict)
                  else None)
    if model_entry is not None:
        result = overlay(result, _without_movement(model_entry))
    mov_id = (inst_entry or {}).get('movement') or (model_entry or {}).get('movement')
    if isinstance(mov_id, str) and mov_id:
        result = _apply_movement(result, defs[mov_id])
    if inst_entry is not None:
        result = overlay(result, _without_movement(inst_entry))
    return result


def states_of(table, instance, model='', *, movements=None):
    """Nomes dos estados livres do movimento escolhido para (instance, model), ou [] se nenhum."""
    defs = _collect_movements(table, movements)
    mov_id = _chosen_movement(table, (instance, model))
    if not mov_id or mov_id not in defs:
        return []
    return [s['name'] for s in defs[mov_id].get('states', ()) if isinstance(s, dict) and isinstance(s.get('name'), str)]


def change(table, key, field, value):
    """Tabela com um campo do perfil `key` trocado. None, no campo ou dentro dele, volta a herdar;
    um perfil sem nada próprio sai da tabela."""
    new = overlay(table, {key: {field: value}})
    new[key] = {name: own for name, own in new[key].items() if own != {}}
    if not new[key]:
        del new[key]
    return new


def _check(key, profile, known):
    def require(valid, field, why):
        if not valid:
            raise ValueError(f'Perfil de movimento "{key}", campo "{field}": {why}.')

    def number(value, field):
        require(type(value) in (int, float) and math.isfinite(value), field, 'precisa ser um número')
        return value

    def group(field, names):
        value = profile[field]
        require(isinstance(value, dict) and set(value) == set(names), field, f'precisa de {", ".join(names)}')
        return [number(value[name], f'{field}.{name}') for name in names]

    for field in profile:
        require(field in FIELDS, field, 'não existe')
    for field in FIELDS:
        require(field in profile, field, 'está faltando')
    chosen = profile['styles']
    require(isinstance(chosen, dict), 'styles', 'precisa ter uma lista de estilos por etiqueta')
    for tag in GAITS:
        require(chosen.get(tag), f'styles.{tag}', 'precisa de pelo menos um estilo')
    for tag, ids in chosen.items():
        field = f'styles.{tag}'
        require(tag in GAITS or tag in STATES, field, 'a etiqueta não existe')
        require(isinstance(ids, list), field, 'precisa ser uma lista de estilos')
        for style in ids:
            require(isinstance(style, str) and style in known, field, f'o estilo "{style}" não existe na base')
        seconds = {gait: sum(known[style][gait]['seconds'] for style in ids) for gait in GAITS}
        if tag in GAITS:
            require(seconds[tag] > 0, field, 'nenhum dos estilos tem esse andar')
        elif ids:
            require(seconds['idle'] > 0 and seconds['walk'] + seconds['run'] > 0, field,
                    'os estilos precisam ter trechos parados e em movimento')
    walk, run = group('speeds', ('walk', 'run'))
    require(0 < walk < run, 'speeds', 'correr precisa começar acima de andar, e andar acima de zero')
    rate = profile['rate']
    require(isinstance(rate, list) and len(rate) == 2, 'rate', 'precisa do mínimo e do máximo')
    require(0 < number(rate[0], 'rate') <= 1 <= number(rate[1], 'rate'), 'rate',
            'o mínimo vai até 1, acima de zero, e o máximo começa em 1')
    require(0 <= number(profile['depth'], 'depth') <= MAX_DEPTH, 'depth', f'vai de 0 a {MAX_DEPTH} m')
    weights = group('weights', WEIGHTS)
    require(min(weights) >= 0 and sum(weights) > 0, 'weights', 'nenhum pode ser negativo, nem todos zero')


def validate(table, path=None, *, movements=None):
    """Confere uma tabela, inteira ou só com o que mudou: o que falta em "*" vem do catálogo.
    O erro diz, em português, o perfil e o campo."""
    if not isinstance(table, dict):
        raise ValueError('A tabela de movimento precisa ser um objeto.')
    for key, profile in table.items():
        if movements is None and isinstance(key, str) and key.startswith('@'):
            raise Invalid(key, 'movement', 'elenco.json.motion não aceita chaves começando com "@"',
                          'Remova esta chave de elenco.json.motion.')
        if profile is not None and not isinstance(profile, dict):
            raise ValueError(f'Perfil de movimento "{key}": precisa ser um objeto.')
        if isinstance(profile, dict) and 'movement' in profile and profile['movement'] is not None:
            if movements is None:
                raise Invalid(key, 'movement', 'elenco.json.motion não aceita "movement"',
                              'Remova "movement" de elenco.json.motion e use-o na cena.')
            if key == '*':
                raise Invalid('*', 'movement', 'o perfil padrão "*" não aceita "movement"',
                              'Remova "movement" de "*".')
            mov_id = profile['movement']
            if not isinstance(mov_id, str) or mov_id not in movements:
                raise Invalid(key, 'movement', f'movimento "{mov_id}" não encontrado no projeto',
                              'Escolha um movimento existente ou crie este no painel Movimento.')
    whole = overlay({'*': catalog(path).get('*', {})}, table)
    if '*' not in whole:
        raise ValueError('O perfil de movimento padrão, "*", não pode ser apagado.')
    if 'movement' in whole['*']:
        raise Invalid('*', 'movement', 'o perfil padrão "*" não aceita "movement"',
                      'Remova "movement" de "*".')
    known = {style['id']: style['gaits'] for style in styles()}
    if movements is not None:
        referenced = {
            profile['movement']
            for key, profile in whole.items()
            if not (isinstance(key, str) and key.startswith('@'))
            and isinstance(profile, dict) and isinstance(profile.get('movement'), str)
        }
        for mov_id in sorted(referenced):
            validate_movement(mov_id, movements[mov_id], base_profile=whole['*'], known=known)
    for key in whole:
        if isinstance(key, str) and key.startswith('@'):
            continue
        _check(key, effective(whole, key, movements=movements), known)


def mirror_features(features):
    """Características do mesmo movimento com esquerda e direita trocadas, como o motor faz na busca."""
    return features[..., MIRROR_SRC] * np.array(MIRROR_SIGN, dtype=features.dtype)


def main(argv=None):
    parser = argparse.ArgumentParser(description='Base de movimento: importa o 100STYLE e empacota movimento.vig.')
    commands = parser.add_subparsers(dest='comando', required=True)
    importar = commands.add_parser('import', help='converte os BVH do 100STYLE e do HOLD na base de movimento')
    importar.add_argument('origem', nargs='?', type=Path, default=DATASET)
    empacotar = commands.add_parser('pack', help='junta a base e a tabela motion em movimento.vig')
    empacotar.add_argument('saida', type=Path)
    empacotar.add_argument('--catalog', type=Path, default=None, help='catálogo de elenco; padrão: o do projeto ou o livre')
    args = parser.parse_args(argv)
    if args.comando == 'import':
        import_dataset(args.origem)
    else:
        pack(args.saida, args.catalog)


if __name__ == '__main__':
    main(sys.argv[1:])
