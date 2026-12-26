"""Aceite da malha das ruas: faces planas, cobertura exata, fundos de buraco, tempo e imagem de cima."""
import os
import random
import time
import unittest
from collections import defaultdict
from math import floor

from PIL import Image, ImageDraw

import grounds
import paving
import streets

_SIZE = 48.
_SHOTS = os.path.expanduser('~/.cache/vigilia/lado-ruas/shots')
_GROUND = {streets.ASPHALT, streets.WORN, streets.COBBLE, streets.DIRT, streets.PAINT, streets.STRIPE,
           grounds._CONCRETE, grounds._EARTH}
_COLORS = {streets.ASPHALT: (58, 58, 62), streets.WORN: (96, 90, 84), streets.COBBLE: (120, 112, 104),
           streets.DIRT: (141, 110, 74), streets.PAINT: (245, 245, 235), streets.STRIPE: (240, 200, 60),
           grounds._CONCRETE: (190, 188, 180), grounds._EARTH: (96, 72, 48), grounds._LEAF: (60, 120, 50)}


def _ruas():
    """Seis ruas: avenida curva, cruzamentos, travessa oblíqua, beco em T, sem saída e clássica."""
    specs = [
        ('A', dict(kind='avenida', path=[[-90, -10], [-40, -10], [0, 5], [40, 20], [90, 20]], name='Avenida')),
        ('B', dict(path=[[10, -60], [10, 60]], name='Rua B')),
        ('C', dict(path=[[-75, -45], [-35, -12]], name='Travessa C')),
        ('D', dict(kind='beco', path=[[30, 40], [30, 21]], name='Beco D')),
        ('E', dict(kind='sem_saida', path=[[60, -50], [60, -20]], name='Sem saída E')),
        ('F', dict(path=[[-40, 60], [40, 60]], name='Rua F')),
    ]
    return [streets.street(rid, dict(position=[0, 0, 0], **fields)) for rid, fields in specs]


def _plan():
    roads = _ruas()
    plan = streets.layout(roads)
    return plan, {road.id: streets.furniture(road, plan) for road in roads}


def _faces(sectors):
    """Todas as faces: (material, [(x, y, z, ny) por vértice])."""
    for model in sectors.values():
        for (_, material), surface in model.surfaces.items():
            for face in surface.faces:
                yield material, [(*surface.positions[i], surface.normals[i][1]) for i in face]


def _ground(faces):
    """Faces de chão e paredes; folhagem só conta quando é plana (tufos e copas ficam de fora)."""
    for material, pts in faces:
        if material in _GROUND or (material == grounds._LEAF and all(ny == 1. for *_, ny in pts)):
            yield material, pts


def _inside(px, pz, tri):
    """Ponto (px, pz) dentro do triângulo, em XZ (bordas incluídas)."""
    (ax, _, az), (bx, _, bz), (cx, _, cz) = tri
    d = (bz-cz)*(ax-cx)+(cx-bx)*(az-cz)
    if abs(d) < 1e-12:
        return False
    u = ((bz-cz)*(px-cx)+(cx-bx)*(pz-cz))/d
    v = ((cz-az)*(px-cx)+(ax-cx)*(pz-cz))/d
    return u >= -1e-9 and v >= -1e-9 and u+v <= 1+1e-9


def _in_polygon(px, pz, poly):
    """Ponto dentro de polígono simples (regra do raio)."""
    inside = False
    for i in range(len(poly)):
        (ax, az), (bx, bz) = poly[i-1], poly[i]
        if (az > pz) != (bz > pz) and px < (bx-ax)*(pz-az)/(bz-az)+ax:
            inside = not inside
    return inside


class PavingTest(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        cls.plan, cls.items = _plan()
        start = time.perf_counter()
        cls.sectors = paving.build(cls.plan, cls.items, _SIZE)
        cls.elapsed = time.perf_counter()-start
        cls.faces = list(_faces(cls.sectors))
        cls.ground = list(_ground(cls.faces))

    def test_flat_faces_point_up(self):
        flats = [pts for _, pts in self.ground if all(ny == 1. for *_, ny in pts)]
        self.assertTrue(flats)
        for pts in flats:
            (ax, _, az), (bx, _, bz), (cx, _, cz) = [p[:3] for p in pts[:3]]
            self.assertGreater((bz-az)*(cx-ax)-(bx-ax)*(cz-az), 0.)

    def test_coverage_exact(self):
        rng = random.Random(7)
        bands = [q for road in self.plan.streets
                 for q in self.plan.bands[road.id]+self.plan.walks[road.id]+list(self.plan.median(road))]
        # Sem mobiliário: pontos, bancas e lixeiras ficam sobre a calçada de propósito.
        bare = {road.id: streets.Furniture([], [], [], []) for road in self.plan.streets}
        floor_faces = [(m, pts) for m, pts in _ground(_faces(paving.build(self.plan, bare, _SIZE)))
                       if all(ny == 1. for *_, ny in pts)]
        index = defaultdict(list)
        for k, (_, pts) in enumerate(floor_faces):
            xs_f, zs_f = [p[0] for p in pts], [p[2] for p in pts]
            for cx in range(floor(min(xs_f)/2), floor(max(xs_f)/2)+1):
                for cz in range(floor(min(zs_f)/2), floor(max(zs_f)/2)+1):
                    index[cx, cz].append(k)
        bad = []
        for _ in range(5000):
            q = rng.choice(bands)
            qx, qz = [p[0] for p in q], [p[1] for p in q]
            x, z = rng.uniform(min(qx), max(qx)), rng.uniform(min(qz), max(qz))
            if not _in_polygon(x, z, q):
                continue
            count = sum(1 for k in index[floor(x/2), floor(z/2)]
                        if _inside(x, z, [p[:3] for p in floor_faces[k][1][:3]]))
            if count != 1:
                bad.append((round(x, 2), round(z, 2), count))
        self.assertEqual(bad[:10], [])

    def test_hole_bottoms(self):
        bottoms = [pts for material, pts in self.faces
                   if material == grounds._EARTH and all(y < -.02 for _, y, _, _ in pts)]
        self.assertTrue(bottoms)
        for pts in bottoms:
            for _, y, _, _ in pts:
                self.assertGreaterEqual(y, -.088)
                self.assertLessEqual(y, -.056)

    def test_build_time(self):
        self.assertLess(self.elapsed, 3.)

    def test_shot_from_above(self):
        xs = [p[0] for _, pts in self.ground for p in pts]
        zs = [p[2] for _, pts in self.ground for p in pts]
        x0, z0 = min(xs), min(zs)
        scale = 1024./max(max(xs)-x0, max(zs)-z0)
        image = Image.new('RGB', (1024, 1024), (30, 40, 30))
        draw = ImageDraw.Draw(image)
        for material, pts in self.ground:
            if material in _COLORS:
                draw.polygon([((p[0]-x0)*scale, (p[2]-z0)*scale) for p in pts], fill=_COLORS[material])
        os.makedirs(_SHOTS, exist_ok=True)
        image.save(os.path.join(_SHOTS, 'malha.png'))


if __name__ == '__main__':
    unittest.main()
