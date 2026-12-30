"""Preparo visual do veículo do projeto: o que o pacote diz dele e o que distingue o que anda."""
import numpy as np

import project
import vehicle

LAMPS = ('farol', 'freio', 're')  # Tipos de peça que são lentes acesas.
LENS = 32  # Byte 47 da lente acesa; shaders/room.frag.slang.
_MIRROR = 'espelho'  # Nome do material refletor no modelo.


def drivable(truck):
    """O veículo sai do lugar: vai na parte residente do pacote, sem colisor nem sombra assados."""
    return truck is not None and truck.driving is not None


def shape(truck, origin):
    """Resumo de tudo o que a malha residente usa; None sem veículo que anda.

    Pivôs, eixos, cursos, volume e condução são só dados do pacote e ficam fora."""
    if not drivable(truck):
        return None
    import bake  # Local: bake importa este módulo.
    return bake.digest((project.MODELS / truck.resource).read_bytes(), truck.resource,
                       [a + b for a, b in zip(origin, truck.position)], sorted(truck.glass),
                       [[part.node, part.kind in LAMPS] for part in truck.parts])


def _mirrors(truck, origin):
    """Retângulo de cada vidro de retrovisor, em repouso no pacote, com a fatia do rig que o leva."""
    import bake  # Local: bake importa este módulo.
    glb = bake.Glb(truck.resource)
    instance = bake.transform(np.add(origin, truck.position), np.array((0., 0., 0., 1.)), 1.)
    slots = {part.node: i for i, part in enumerate(truck.parts)}
    found = []
    for node, primitive, matrix in glb.root_primitives(instance):
        material = primitive.get('material')
        if material is None or glb.data['materials'][material].get('name') != _MIRROR:
            continue
        mesh, _ = glb.mesh(primitive, matrix, 0)
        points = mesh.vertices[:, :3].astype(float)
        faces = mesh.indices.reshape(-1, 3)
        a, b, c = points[faces[:, 0]], points[faces[:, 1]], points[faces[:, 2]]
        area = np.cross(b - a, c - a)
        rear = area[:, 0] < 0  # O vidro olha para trás; a moldura e o verso não contam.
        if not rear.any():
            continue
        normal = area[rear].sum(axis=0)
        normal /= np.linalg.norm(normal)
        side = np.cross((0., 1., 0.), normal)
        side /= np.linalg.norm(side)
        up = np.cross(normal, side)
        used = points[np.unique(faces[rear])]
        u, v, w = used @ side, used @ up, used @ normal
        center = side*(u.min()+u.max())/2 + up*(v.min()+v.max())/2 + normal*w.max()
        found.append(dict(center=center.tolist(), normal=normal.tolist(),
                          side=(side*(u.max()-u.min())/2).tolist(), up=(up*(v.max()-v.min())/2).tolist(),
                          slot=slots.get(node, vehicle.MAX_PARTS)))
    return found


def package(truck, origin):
    """Chaves do veículo nos dados do pacote; `origin` é a casa onde ele está."""
    data = dict(vehicle=vehicle.table(truck, origin), vehicle_mirrors=_mirrors(truck, origin))
    if profile := vehicle.profile(truck, origin):
        data['vehicle_profile'] = profile
    return data
