"""Espelhos do móvel colocado: plano, tamanho e normal no mundo, para os corpos rebatidos no passe do espelho."""
from collections import namedtuple
from functools import lru_cache
from pathlib import Path
import math
import re

import numpy as np

import bake
import models

# Palavras do nome do modelo que marcam espelho; casam palavra inteira.
_MIRRORS = frozenset(('espelho', 'mirror', 'vanity'))
METAL = .6  # metal acima disto é reflexo
ROUGH = .2  # rugosidade abaixo disto é liso
AREA = .05  # m² mínimos de um grupo de faces para virar espelho
_UP = np.array((0., 1., 0.))

Face = namedtuple('Face', 'center normal side up')


def _is_mirror(resource):
    return any(word in _MIRRORS for word in re.split(r'[^a-z0-9]+', Path(resource).stem.lower()))


def _turn(v, cos, sin):
    """Gira um vetor em torno de Y pelo yaw do móvel (mesma convenção de seats)."""
    x, y, z = v
    return np.array((cos * x + sin * z, y, -sin * x + cos * z))


@lru_cache(maxsize=64)
def _faces(file, modified):
    """Grupos de faces espelhadas do modelo, em coordenadas locais (yaw 0, escala 1)."""
    glb = bake.Glb(file)
    layers = {}
    tris, normals, glass = [], [], []
    for primitive, world in glb.primitives(np.eye(4)):
        attributes = primitive['attributes']
        linear = world[:3, :3]
        positions = glb.accessor(attributes['POSITION']) @ linear.T + world[:3, 3]
        if 'indices' in primitive:
            indices = glb.accessor(primitive['indices'])[:, 0]
        else:
            indices = np.arange(len(positions), dtype='<u4')
        faces = bake.triangle_indices(indices, primitive.get('mode', 4))
        if np.linalg.det(linear) < 0:
            faces = faces[:, [0, 2, 1]]  # Reflexão troca a frente do triângulo.
        material = primitive.get('material')
        if material not in layers:
            layers[material] = glb.material(material)
        layer = layers[material]
        uv_name = f'TEXCOORD_{layer.uv_set}'
        uv = glb.accessor(attributes[uv_name]) if uv_name in attributes else np.zeros((len(positions), 2))
        centre = uv[faces].mean(axis=1)
        metal = bake.sample_occlusion(layer.normal[..., 3], centre) / 255
        rough = bake.sample_occlusion(layer.base[..., 3], centre) / 255
        glass.append((metal > METAL) & (rough < ROUGH))
        if 'NORMAL' in attributes:
            corners = glb.accessor(attributes['NORMAL']) @ np.linalg.inv(linear)
            face = corners[faces].mean(axis=1)
        else:
            a, b, c = positions[faces].transpose(1, 0, 2)
            face = np.cross(b - a, c - a)
        normals.append(bake.unit_vectors(face))
        tris.append(positions[faces])
    if not tris:
        return ()
    tris, normal = np.concatenate(tris), np.concatenate(normals)
    keep = np.concatenate(glass)
    tris, normal = tris[keep], normal[keep]
    if not len(tris):
        return ()

    a, b, c = tris.transpose(1, 0, 2)
    area = np.linalg.norm(np.cross(b - a, c - a), axis=1) / 2
    offset = np.einsum('ij,ij->i', normal, tris.mean(axis=1))
    code = np.column_stack((np.round(normal * 10).astype(np.int64), np.round(offset * 100).astype(np.int64)))
    _, group = np.unique(code, axis=0, return_inverse=True)
    group = group.reshape(-1)

    faces = []
    for g in np.unique(group):
        part = group == g
        if area[part].sum() < AREA:
            continue
        n = bake.unit_vectors((normal[part] * area[part, None]).sum(axis=0))
        u = bake.unit_vectors(np.cross(_UP, n), (1., 0., 0.))  # horizontal no plano
        v = np.cross(n, u)  # no plano, o mais vertical possível
        pts = tris[part].reshape(-1, 3)
        pu, pv = pts @ u, pts @ v
        plane = float((pts @ n).mean())
        cu, cv = (pu.max() + pu.min()) / 2, (pv.max() + pv.min()) / 2
        half_u, half_v = (pu.max() - pu.min()) / 2, (pv.max() - pv.min()) / 2
        faces.append(Face(cu * u + cv * v + plane * n, n, half_u * u, half_v * v))
    return tuple(faces)


def find(directory, d, entities):
    """Espelhos colocados no mundo: [{'center', 'normal', 'side', 'up'}] de cada móvel com nome de espelho."""
    found = []
    for item in entities.values():
        if item['kind'] != 'asset' or not _is_mirror(item['resource']):
            continue
        file = models.source(directory, d['imports'], item['resource'])
        scale = float(item.get('scale', 1.))
        yaw = math.radians(float(item['yaw']))
        cos, sin = math.cos(yaw), math.sin(yaw)
        origin = np.asarray(item['position'], dtype=float)
        for face in _faces(file, file.stat().st_mtime_ns):
            normal = _turn(face.normal, cos, sin)
            if abs(normal[1]) > .5:  # piso e teto não são espelhos de parede
                continue
            found.append({'center': (origin + scale * _turn(face.center, cos, sin)).tolist(),
                          'normal': normal.tolist(),
                          'side': (scale * _turn(face.side, cos, sin)).tolist(),
                          'up': (scale * _turn(face.up, cos, sin)).tolist()})
    return found
