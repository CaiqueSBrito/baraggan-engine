"""Marcenaria: perfis, almofadas e chanfros no lugar da caixa de quina viva.

A caixa continua sendo o dado da planta, do dano e da colisão. Estes construtores só
trocam a malha dela e nunca saem dos seus limites. Cada um devolve posições, normais,
UV em metros, marca de aresta gasta e triângulos; None pede a caixa comum.
"""
import math
from functools import lru_cache

import numpy as np


# A luz é gravada por vértice: peça longa precisa de amostras no comprimento.
_STEP = .16
_FINE = .085
# Segmento mais curto que isto é aresta, onde o uso gasta tinta e verniz.
_ARRIS = .007
_SMOOTH = math.cos(math.radians(40))
_EPS = 1e-5

# Pontos (projeção, altura) em frações da seção, com a altura nunca decrescente.
PROFILES = {
    'rodape': ((1, 0), (1, .70), (.93, .73), (.80, .74), (.80, .77), (.72, .84), (.50, .92), (.34, .96), (.30, 1), (0, 1)),
    'cimalha': ((0, 0), (.12, 0), (.12, .10), (.20, .14), (.26, .24), (.42, .42), (.66, .58), (.80, .72), (.84, .84),
                (.92, .84), (.92, .92), (1, .92), (1, 1)),
    'rodameio': ((0, 0), (.35, 0), (.55, .10), (.62, .28), (.62, .40), (.80, .46), (.95, .56), (1, .68), (1, .80),
                 (.92, .90), (.75, .97), (.55, 1), (0, 1)),
    # A altura corre da borda de fora para o vão.
    'guarnicao': ((0, 0), (1, 0), (1, .16), (.90, .20), (.72, .24), (.66, .34), (.62, .52), (.60, .70), (.70, .76),
                  (.70, .86), (.55, .94), (.45, 1), (0, 1)),
}
# Anéis (recuo, projeção) em metros, da borda ao campo plano.
PANELS = {
    'lambri': ((0, .009), (.004, .013), (.010, .014), (.016, .011), (.020, .004), (.024, .003), (.050, .008)),
    'porta': ((0, .012), (.005, .016), (.013, .013), (.018, .003), (.022, .002), (.058, .010)),
}


@lru_cache(maxsize=1024)
def grid(nu, nv):
    # Faces de mesma subdivisão compartilham a grade; só a escala e a posição mudam.
    u, v = np.meshgrid(np.linspace(-0.5, 0.5, nu + 1), np.linspace(-0.5, 0.5, nv + 1))
    start = (np.arange(nv, dtype='<u4')[:, None] * (nu + 1) + np.arange(nu, dtype='<u4')).ravel()
    faces = np.column_stack((start, start + 1, start + nu + 2, start, start + nu + 2, start + nu + 1)).ravel()
    result = u.ravel(), v.ravel(), faces
    for values in result:
        values.flags.writeable = False
    return result


def spacing(a, b):
    # Amostras mais próximas nas faces largas, que recebem luz e sombras de contato.
    return _FINE if min(a, b) > .24 else _STEP


# Por eixo da face: eixo e sinal de U no lado positivo, eixo de V. V corre sempre para baixo ou contra o eixo.
_FRAME = {0: (2, 1, 1), 1: (0, 1, 2), 2: (0, 1, 1)}


def along(size, face, grain):
    """O veio corre pelo V da face? Sem `grain`, vale o lado maior."""
    u, _, v = _FRAME[face]
    return grain == v if grain in (u, v) else size[v] > size[u]


class _Builder:
    def __init__(self, size, pattern, grain):
        self.size, self.pattern, self.grain = size, pattern, grain
        self.parts, self.anchors, self.count = [], [], 0

    def add(self, points, normals, faces, worn=False, uv=None, face=None, anchor=None):
        points = np.asarray(points, dtype=np.float64).reshape(-1, 3)
        normals = np.broadcast_to(np.asarray(normals, dtype=np.float64), points.shape)
        if uv is None:
            u, _, v = _FRAME[face]
            uv = np.column_stack((points[:, u], -points[:, v]))
            anchor = u + 1, -(v + 1)
            if self.pattern == 'wood' and along(self.size, face, self.grain):
                uv, anchor = uv[:, ::-1], anchor[::-1]
        faces = np.asarray(faces, dtype=np.int64).reshape(-1, 3)
        # O sentido sai da própria normal: nenhuma orientação de parede precisa de caso à parte.
        a, b, c = (points[faces[:, i]] for i in range(3))
        e, f = b - a, c - a
        # O mesmo que np.cross, que custa mais que a conta em peças tão pequenas.
        cross = np.empty_like(e)
        for i, j, k in ((0, 1, 2), (1, 2, 0), (2, 0, 1)):
            cross[:, i] = e[:, j] * f[:, k] - e[:, k] * f[:, j]
        back = np.einsum('ij,ij->i', cross, normals[faces].sum(axis=1)) < 0
        faces = np.where(back[:, None], faces[:, ::-1], faces)
        self.parts.append((points, normals, uv, np.full(len(points), worn), faces + self.count))
        self.anchors.append((anchor, len(points)))
        self.count += len(points)

    def strip(self, first, last, n0, n1, worn, uv=None, face=None, anchor=None):
        """Faixa entre duas fileiras de pontos emparelhados."""
        n = len(first)
        i = np.arange(n - 1)
        faces = np.concatenate((np.column_stack((i, i + 1, i + n + 1)), np.column_stack((i, i + n + 1, i + n))))
        self.add(np.concatenate((first, last)), np.concatenate((np.tile(n0, (n, 1)), np.tile(n1, (n, 1)))),
                 faces, worn, uv, face, anchor)

    def plane(self, center, face, side, extent):
        """Retângulo subdividido; `extent` traz as medidas nos três eixos."""
        u, _, v = _FRAME[face]
        step = spacing(self.size[u], self.size[v])
        s, t, faces = grid(*(max(1, math.ceil(extent[a] / step)) for a in (u, v)))
        points = np.empty((s.size, 3))
        points[:, face] = center[face]
        points[:, u] = center[u] + extent[u] * s
        points[:, v] = center[v] + extent[v] * t
        self.add(points, _axis(face, side), faces, face=face)

    def result(self):
        points, normals, uv, worn, faces = zip(*self.parts)
        return (np.concatenate(points), np.concatenate(normals), np.concatenate(uv), np.concatenate(worn),
                np.concatenate(faces).astype('<u4'))


def _axis(axis, value=1.):
    vector = np.zeros(3)
    vector[axis] = value
    return vector


def _bends(points, turn):
    """Normal no início e no fim de cada segmento; curva suave compartilha a média."""
    delta = np.diff(points, axis=0)
    length = np.hypot(*delta.T)
    normal = np.column_stack(turn(delta[:, 0], delta[:, 1])) / length[:, None]
    first, last = normal.copy(), normal.copy()
    for i in range(1, len(normal)):
        if normal[i - 1] @ normal[i] > _SMOOTH:
            mean = normal[i - 1] + normal[i]
            first[i] = last[i - 1] = mean / np.linalg.norm(mean)
    return first, last, length


def _moulding(box, build):
    spec = box['profile']
    center, size = np.asarray(box['center'], float), np.asarray(box['size'], float)
    (out, out_sign), (up, up_sign) = spec['out'], spec['up']
    run = 3 - out - up
    whole = spec['of']
    if abs(size[out] - whole[out]) > _EPS or abs(size[up] - whole[up]) > _EPS:
        return False
    # Ponta cortada pelo dano fica reta.
    ends = spec['ends'] if abs(size[run] - whole[run]) <= _EPS else ((0, 0), (0, 0))
    points = np.asarray(PROFILES[spec['name']], float) * (size[out], size[up])
    first, last, length = _bends(points, lambda d, u: (u, -d))
    section = np.array((size[out], size[up]))
    low, high = center[run] - size[run] / 2, center[run] + size[run] / 2
    steps = np.linspace(0, 1, max(1, math.ceil(size[run] / _STEP)) + 1)

    def recess(point, end):
        # Coeficiente positivo recua com a distância; negativo, com o que falta para a borda.
        return sum(k * d if k >= 0 else -k * (full - d) for k, d, full in zip(end, point, section))

    def row(point):
        rows = np.empty((len(steps), 3))
        rows[:, out] = center[out] + out_sign * (point[0] - size[out] / 2)
        rows[:, up] = center[up] + up_sign * (point[1] - size[up] / 2)
        a, b = low + recess(point, ends[0]), high - recess(point, ends[1])
        rows[:, run] = a + (b - a) * steps
        return rows

    def world(normal):
        return _axis(out, out_sign * normal[0]) + _axis(up, up_sign * normal[1])

    arc = np.concatenate(([0], np.cumsum(length)))
    for i in range(len(length)):
        a, b = row(points[i]), row(points[i + 1])
        uv = np.column_stack((np.concatenate((a[:, run], b[:, run])), np.repeat(arc[i:i + 2], len(steps))))
        build.strip(a, b, world(first[i]), world(last[i]), length[i] < _ARRIS, uv, anchor=(run + 1, 0))
    for end, at, side in ((ends[0], 0, -1), (ends[1], -1, 1)):
        if any(end):
            continue
        for a, b in zip(points, points[1:]):
            if b[1] - a[1] > 1e-9:
                corners = np.array([row(p)[at] for p in (a, b, (0, b[1]), (0, a[1]))])
                build.add(corners, _axis(run, side), ((0, 1, 2), (0, 2, 3)), face=run)
    return True


def _panel(box, build):
    spec = box['panel']
    center, size = np.asarray(box['center'], float), np.asarray(box['size'], float)
    if np.abs(size - spec['of']).max() > _EPS:
        return False
    out, sign = spec['out']
    u, v = (axis for axis in range(3) if axis != out)
    rings = np.asarray(PANELS[spec['name']], float)
    rings[:, 0] *= min(1, .45 * min(size[u], size[v]) / rings[-1, 0])
    rings[:, 1] = np.minimum(rings[:, 1], size[out])
    first, last, length = _bends(rings, lambda d, h: (h, d))
    crest = .6 * rings[:, 1].max()
    for across, edge in ((u, v), (v, u)):
        steps = np.linspace(-1, 1, max(1, math.ceil(size[edge] / _STEP)) + 1)
        for side in (-1, 1):
            def row(ring):
                rows = np.empty((len(steps), 3))
                rows[:, out] = center[out] + sign * (ring[1] - size[out] / 2)
                rows[:, across] = center[across] + side * (size[across] / 2 - ring[0])
                rows[:, edge] = center[edge] + steps * (size[edge] / 2 - ring[0])
                return rows

            for i in range(len(length)):
                normals = (_axis(across, side * n[0]) + _axis(out, sign * n[1]) for n in (first[i], last[i]))
                build.strip(row(rings[i]), row(rings[i + 1]), *normals,
                            length[i] < _ARRIS and rings[i:i + 2, 1].min() > crest, face=out)
    field = center.copy()
    field[out] += sign * (rings[-1, 1] - size[out] / 2)
    build.plane(field, out, sign, size - 2 * rings[-1, 0])
    return True


def _chamfer(box, build):
    center, size = np.asarray(box['center'], float), np.asarray(box['size'], float)
    bevel = min(box['bevel'], .35 * size.min())
    half, inner = size / 2, size - 2 * bevel
    for axis in range(3):
        for side in (-1, 1):
            face = center.copy()
            face[axis] += side * half[axis]
            build.plane(face, axis, side, inner)
    # A normal de cada borda é a da face vizinha: a luz corre pela quina como num arredondado.
    for run in range(3):
        a, b = (axis for axis in range(3) if axis != run)
        steps = np.linspace(-.5, .5, max(1, math.ceil(inner[run] / _STEP)) + 1) * inner[run]
        for sa in (-1, 1):
            for sb in (-1, 1):
                rows = np.tile(center, (2, len(steps), 1))
                rows[:, :, run] += steps
                rows[0, :, a] += sa * half[a]
                rows[0, :, b] += sb * (half[b] - bevel)
                rows[1, :, a] += sa * (half[a] - bevel)
                rows[1, :, b] += sb * half[b]
                build.strip(*rows, _axis(a, sa), _axis(b, sb), True, face=a)
    for signs in np.ndindex(2, 2, 2):
        signs = 2. * np.array(signs) - 1
        corner = np.tile(center + signs * (half - bevel), (3, 1)) + np.diag(signs * bevel)
        build.add(corner, np.diag(signs), ((0, 1, 2),), True, face=0)
    return True


def shape(box, pattern, anchors=None):
    """Malha da peça moldada, ou None quando ela é uma caixa comum.

    Em `anchors` entra um (n, 2) com o eixo do mundo que move cada UV com a peça: ±(eixo+1), 0 se ela não se move."""
    build = _Builder(box['size'], pattern, box.get('grain'))
    if ('profile' in box and _moulding(box, build) or 'panel' in box and _panel(box, build) or
            box.get('bevel') and _chamfer(box, build)):
        if anchors is not None:
            codes, counts = zip(*build.anchors)
            anchors.append(np.repeat(np.array(codes, dtype=np.int8), counts, axis=0))
        return build.result()
    return None
