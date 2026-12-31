"""Oito vistas ortográficas em uma camada Studio RGBA8; alfa é cobertura, não rugosidade."""
import numpy as np
import bake
import models


def _view(model, xyz, radius, height, angle, tile):
    # Centros dos texels. A borda vazia isola as vistas até o segundo mip.
    c, s = np.cos(angle), np.sin(angle)
    x, y, z = xyz.T
    screen = np.column_stack((32 + 30*(c*x-s*z)/radius, 64 - 60*y/height, s*x+c*z))
    depth = np.full(tile.shape[:2], -np.inf)
    vertices = model.mesh.vertices
    for face in model.mesh.indices.reshape(-1, 3):
        a, b, d = screen[face]
        u, v = b-a, d-a
        det = u[0]*v[1] - v[0]*u[1]
        if abs(det) < 1e-9:
            continue
        left = int(np.ceil(min(a[0], b[0], d[0])-.5))
        top = int(np.ceil(min(a[1], b[1], d[1])-.5))
        right = int(max(a[0], b[0], d[0])+.5)
        bottom = int(max(a[1], b[1], d[1])+.5)
        if left >= right or top >= bottom:
            continue
        dy, dx = np.ogrid[top:bottom, left:right]
        dx, dy = dx+.5-a[0], dy+.5-a[1]
        i = (dx*v[1]-dy*v[0])/det
        j = (dy*u[0]-dx*u[1])/det
        distance = a[2] + i*u[2] + j*v[2]
        region = depth[top:bottom, left:right]
        mask = (i >= -1e-6) & (j >= -1e-6) & (i+j <= 1.000001) & (distance > region)
        if not mask.any():
            continue
        uv0, uv1, uv2 = vertices[face, 6:8]
        uv = uv0 + i[mask, None]*(uv1-uv0) + j[mask, None]*(uv2-uv0)
        tx, ty = np.floor(uv*256).astype(np.int64).T % 256
        material = model.materials[int(vertices[face[0], 8])]
        page = material.base
        if material.cutout:
            kept = material.normal[ty, tx, 3] >= models.LEAF_CUTOFF*255
            mask[mask] = kept
            tx, ty = tx[kept], ty[kept]
        region[mask] = distance[mask]
        tile[top:bottom, left:right][mask] = np.column_stack((page[ty, tx, :3], np.full(len(tx), 255, np.uint8)))


def card(model, layer, resource):
    if any(m.blend for m in model.materials):
        raise ValueError(f'{resource}: impostor exige malha sem vidro BLEND')
    low, high = np.asarray(model.bounds, dtype=np.float64).reshape(2, 3)
    xyz = model.mesh.vertices[:, :3] - (low+high)*.5
    radius = np.hypot(xyz[:, 0], xyz[:, 2]).max()
    h = (high[1]-low[1])*.5
    if not radius > 0 or not h > 0:
        raise ValueError(f'{resource}: planta sem altura ou largura')
    color = np.zeros((256, 256, 4), np.uint8)
    for k in range(8):
        x, y = k%4*64, k//4*128
        _view(model, xyz, radius, h, k*np.pi/4, color[y:y+128, x:x+64])
    if not color[..., 3].any():
        raise ValueError(f'{resource}: planta sem cobertura no atlas')
    normal = np.empty_like(color)
    normal[:] = (128, 128, 255, 0)
    mesh = bake.make_mesh([(-radius, -h, 0), (radius, -h, 0), (radius, h, 0), (-radius, h, 0)],
                          (0, 0, 1), [(0, 1), (1, 1), (1, 0), (0, 0)], layer, 1, [0, 1, 2, 0, 2, 3])
    mesh.vertices[:, 10] = 1
    return mesh, (-radius, -h, 0, radius, h, 0), color, normal
