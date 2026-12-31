"""Cobertura visual do terreno: rebaixa o relevo sob vias, calçadas e pisos e monta a água em superfície.

Nada aqui altera o bloco físico nem a grade: só alturas e malhas de desenho. As cotas vêm de terrain_profile."""

from typing import NamedTuple

import numpy as np

import terrain
import terrain_profile
from structure import Invalid

ROAD_CUT = .11  # Quanto a faixa de rua e calçada fica abaixo da cota da via.
FLOOR_CUT = .012  # Quanto o piso de cada casa fica abaixo da sua cota.
_DIAGONAL = 2 ** .5  # Margem de uma diagonal de célula para o recorte por caixa.


class _Road(NamedTuple):
    id: str
    path: list
    levels: list
    reach: float
    box: tuple


class Cover:
    """Cotas de via, piso e água de um bairro com mundo ativo, em coordenadas globais."""

    def __init__(self, outdoors, streets=None):
        """`streets` limita as vias consideradas às que alcançam o trecho a cobrir; o padrão é o bairro inteiro."""
        world = outdoors.world
        self.world = world
        infra = world.get('infrastructure') or {}
        self.raw = raw = terrain.imported(world)
        self.roads = []
        for road in sorted(outdoors.streets if streets is None else streets, key=lambda r: r.id):
            path = [(float(x), float(z)) for x, z in road.line.points]
            spec = infra.get(road.id)
            if spec is not None and spec['kind'] == 'road':
                path, levels = terrain_profile.axis(world, spec, raw)
            else:
                levels = [0.] * len(path)
            xs, zs = [p[0] for p in path], [p[1] for p in path]
            box = min(xs), min(zs), max(xs), max(zs)
            self.roads.append(_Road(road.id, path, levels, float(road.reach), box))
        # Um perfil explícito plano na cota zero ainda recorta o solo, mas não desloca vértices.
        self.profiled = any(any(road.levels) for road in self.roads)
        self.lots = [(rect, float(outdoors.fields[key]['position'][1]) - FLOOR_CUT)
                     for key, rect in outdoors.lots.items()]

    def lower(self, halo, janela):
        """Cópia do halo com o relevo rebaixado sob faixas de rua, calçada e pisos; o original não muda."""
        if not self.roads and not self.lots:
            return halo
        i0, j0, i1, j1 = janela
        grid = self.world['grid']
        ox, oz = (float(v) for v in grid['origin'])
        spacing = float(grid['spacing'])
        xs = ox + np.arange(i0, i1 + 1, dtype=np.float64) * spacing
        zs = oz + np.arange(j0, j1 + 1, dtype=np.float64) * spacing
        out = np.array(halo)
        grow = spacing * _DIAGONAL
        for road in self.roads:
            rows, cols, x, z = _window(xs, zs, _grown(road.box, road.reach + grow))
            if not rows.size:
                continue
            dist, level = terrain_profile.project(x, z, road.path, road.levels)
            inside = dist <= road.reach + grow
            rows, cols, level = rows[inside], cols[inside], level[inside]
            out[rows, cols] = np.minimum(out[rows, cols], level - ROAD_CUT)
        for rect, floor in self.lots:
            rows, cols, _, _ = _window(xs, zs, rect)
            out[rows, cols] = np.minimum(out[rows, cols], floor)
        return out

    def drape(self, mesh):
        """Malha com a cota da via mais próxima somada a Y; XZ e UV ficam iguais e as normais tocadas são refeitas."""
        if not self.profiled:
            return mesh
        v = mesh.vertices
        x = v[:, 0].astype(np.float64)
        z = v[:, 2].astype(np.float64)
        best = np.full(len(v), np.inf)
        lift = np.zeros(len(v))
        for road in self.roads:  # Ordem por ID: no empate de distância vence o menor ID.
            dist, level = terrain_profile.project(x, z, road.path, road.levels)
            closer = dist < best
            best[closer] = dist[closer]
            lift[closer] = level[closer]
        moved = lift != 0
        if not moved.any():
            return mesh
        out = v.copy()
        out[:, 1] += lift
        faces = mesh.indices.reshape(-1, 3)
        p = out[:, :3].astype(np.float64)
        face_normal = np.cross(p[faces[:, 1]] - p[faces[:, 0]], p[faces[:, 2]] - p[faces[:, 0]])
        acc = np.zeros((len(v), 3))
        for corner in range(3):
            np.add.at(acc, faces[:, corner], face_normal)
        touched = np.zeros(len(v), dtype=bool)
        touched[faces[moved[faces].any(axis=1)].ravel()] = True
        normal = acc[touched]
        length = np.linalg.norm(normal, axis=1)
        normal /= np.where(length > 0, length, 1.)[:, None]
        normal[np.sum(normal * v[touched, 3:6], axis=1) < 0] *= -1
        out[touched, 3:6] = normal
        return type(mesh)(out, mesh.indices)

    def water(self, make_mesh, layer):
        """Malhas de rio e lago como (centroX, centroZ, 0, malha), com superfície na cota do eixo."""
        infra = self.world.get('infrastructure') or {}
        pieces = []
        for ident in sorted(infra):
            spec = infra[ident]
            if spec['kind'] == 'river':
                mesh = _river(make_mesh, layer, ident, spec, terrain_profile.levels(self.world, spec, self.raw))
            elif spec['kind'] == 'lake':
                mesh = _lake(make_mesh, layer, ident, spec, terrain_profile.levels(self.world, spec, self.raw))
            else:
                continue
            cx, cz = mesh.vertices[:, (0, 2)].mean(axis=0)
            pieces.append((float(cx), float(cz), 0, mesh))
        return pieces


def _grown(box, d):
    return box[0] - d, box[1] - d, box[2] + d, box[3] + d


def _window(xs, zs, box):
    """Índices (linha, coluna) dos vértices da janela dentro da caixa XZ, com as coordenadas deles."""
    cols = np.flatnonzero((xs >= box[0]) & (xs <= box[2]))
    rows = np.flatnonzero((zs >= box[1]) & (zs <= box[3]))
    r, c = np.meshgrid(rows, cols, indexing='ij')
    return r, c, xs[c], zs[r]


def _up(faces, positions):
    """Orienta cada triângulo para que a normal aponte para +Y."""
    a, b, c = (positions[faces[:, k]] for k in range(3))
    u, v = b - a, c - a
    flip = u[:, 2]*v[:, 0] - u[:, 0]*v[:, 2] < 0
    faces = faces.copy()
    faces[flip] = faces[flip][:, [0, 2, 1]]
    return faces


def _river(make_mesh, layer, ident, spec, levels):
    """Fita do rio: pares de margens a width/2 do eixo, normal à tangente média de cada ponto."""
    path = np.asarray(spec['path'], dtype=np.float64)
    if len(path) < 2:
        raise Invalid(ident, 'path', 'rio com menos de dois pontos', 'Use ao menos dois pontos ao longo do leito')
    seg = np.diff(path, axis=0)
    seg_len = np.linalg.norm(seg, axis=1)
    if not np.all(seg_len > 0):
        raise Invalid(ident, 'path', 'pontos repetidos no rio', 'Remova pontos iguais consecutivos')
    unit = seg / seg_len[:, None]
    tangent = np.zeros_like(path)
    tangent[:-1] += unit
    tangent[1:] += unit
    tangent_len = np.linalg.norm(tangent, axis=1)
    if not np.all(tangent_len > 0):
        raise Invalid(ident, 'path', 'curva fechada no rio', 'Afaste os pontos de uma volta em 180 graus')
    tangent /= tangent_len[:, None]
    normal = np.stack([-tangent[:, 1], tangent[:, 0]], axis=1)
    half = float(spec['width']) / 2
    side = np.empty((2*len(path), 2))
    side[0::2] = path + normal*half
    side[1::2] = path - normal*half
    ys = np.repeat(np.asarray(levels, dtype=np.float64), 2)
    positions = np.column_stack([side[:, 0], ys, side[:, 1]])
    i = np.arange(len(path) - 1)
    a, b, c, d = 2*i, 2*i + 1, 2*i + 2, 2*i + 3
    faces = _up(np.concatenate([np.stack([a, c, b], axis=1), np.stack([b, c, d], axis=1)]), positions)
    normals = np.tile(np.array([0., 1., 0.]), (len(positions), 1))
    return make_mesh(positions, normals, positions[:, (0, 2)], layer, 1., faces)


def _lake(make_mesh, layer, ident, spec, levels):
    """Superfície do lago por orelhas de polígono simples, côncavo incluído."""
    pts = [(float(x), float(z), float(level)) for (x, z), level in zip(spec['path'], levels)]
    if len(pts) > 1 and pts[0][:2] == pts[-1][:2]:
        pts.pop()
    pts = _simplify(pts)
    if len(pts) < 3:
        raise Invalid(ident, 'path', 'lago com menos de três vértices', 'Feche um contorno com ao menos três pontos')
    tris = _ears([(x, z) for x, z, _ in pts], ident)
    positions = np.array([[x, level, z] for x, z, level in pts])
    faces = _up(np.array(tris, dtype=np.int64), positions)
    normals = np.tile(np.array([0., 1., 0.]), (len(positions), 1))
    return make_mesh(positions, normals, positions[:, (0, 2)], layer, 1., faces)


def _simplify(pts):
    """Tira vértices repetidos e colineares, em laço até não restar nenhum."""
    changed = True
    while changed and len(pts) > 3:
        changed = False
        for i in range(len(pts)):
            p, q, r = pts[i-1], pts[i], pts[(i+1) % len(pts)]
            if abs((q[0]-p[0])*(r[1]-q[1]) - (q[1]-p[1])*(r[0]-q[0])) <= 1e-9:
                del pts[i]
                changed = True
                break
    return pts


def _cross(o, a, b):
    return (a[0]-o[0])*(b[1]-o[1]) - (a[1]-o[1])*(b[0]-o[0])


def _inside(p, a, b, c):
    """Ponto dentro ou na borda de um triângulo CCW, sem contar os próprios vértices."""
    if p in (a, b, c):
        return False
    return _cross(a, b, p) >= 0 and _cross(b, c, p) >= 0 and _cross(c, a, p) >= 0


def _ears(xy, ident):
    """Triangulação por orelhas; falha com Invalid se o contorno não se fecha em n-3 cortes."""
    n = len(xy)
    area = sum(xy[i][0]*xy[(i+1) % n][1] - xy[(i+1) % n][0]*xy[i][1] for i in range(n))
    order = list(range(n)) if area > 0 else list(range(n-1, -1, -1))
    tris = []
    for _ in range(n - 3):
        for k in range(len(order)):
            a, b, c = order[k-1], order[k], order[(k+1) % len(order)]
            if _cross(xy[a], xy[b], xy[c]) <= 0:
                continue
            if any(_inside(xy[p], xy[a], xy[b], xy[c]) for p in order if p not in (a, b, c)):
                continue
            tris.append((a, b, c))
            del order[k]
            break
        else:
            raise Invalid(ident, 'path', 'contorno do lago não triangula', 'Use um polígono simples, sem auto-interseção')
    tris.append(tuple(order))
    return tris
