"""Aceite da malha das ruas: faces planas, cobertura exata, fundos de buraco e tempo."""
import random
import time
import unittest
from collections import defaultdict
from math import floor

import grounds
import paving
import polygons
import streets

_SIZE = 48.
_GROUND = {*streets.MATERIALS, streets.PAINT, streets.STRIPE, grounds._CONCRETE, grounds._EARTH}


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


def _faces(sectors, *, base_only=False):
    """Faces da rua: (material, [(x, y, z, ny) por vértice])."""
    for model in sectors.values():
        for (flags, material), surface in model.surfaces.items():
            if base_only and flags:
                continue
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
        # Taludes dos buracos e chanfros das placas também são chão; o que é DETAIL fica solto por cima.
        floor_faces = [(m, [(*surface.positions[i], surface.normals[i][1]) for i in face])
                       for model in paving.build(self.plan, bare, _SIZE).values()
                       for (flags, m), surface in model.surfaces.items() if not flags for face in surface.faces
                       if surface.normals[face[0]][1] > .05]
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
        bottoms = [pts for material, pts in _faces(self.sectors, base_only=True)
                   if material == grounds._EARTH and all(y < -.02 for _, y, _, _ in pts)]
        self.assertTrue(bottoms)
        for pts in bottoms:
            for _, y, _, _ in pts:
                self.assertGreaterEqual(y, -.088)
                self.assertLessEqual(y, -.056)

    def test_street_water_and_litter_stay_out_of_crossings_and_gates(self):
        gate = (-70., -20., -50., 0.)
        holes = [(pts[0][0], pts[0][2]) for material, pts in _faces(self.sectors, base_only=True)
                 if material == grounds._EARTH and all(y < -.05 for _, y, _, _ in pts)]
        litter = 0
        for model in paving.build(self.plan, self.items, _SIZE, gates=[gate]).values():
            for (flags, material), surface in model.surfaces.items():
                if material not in (streets.GUTTER, streets.GRAVEL):
                    continue
                for x, _, z in surface.positions:
                    for road in self.plan.streets:
                        away, s, *_ = road.line.nearest((x, z))
                        if material == streets.GUTTER and away < road.edge-.01:
                            self.assertFalse(any(span.a+.01 < s < span.b-.01 for span in self.plan.spans[road.id]), (x, z))
                    if flags:
                        litter += 1
                        if gate[0] < x < gate[2] and gate[1] < z < gate[3]:
                            self.assertTrue(any(abs(x-u) < 1.6 and abs(z-v) < 1.6 for u, v in holes), (x, z))
        self.assertGreater(litter, 0)

    def test_verge_grows_on_exposed_earth_but_not_in_a_gate_or_paved_forecourt(self):
        road = streets.street('R', dict(position=[0,0,0], path=[[-40,0],[40,0]], kind='residencial'))
        plan = streets.layout([road])
        gate = (-7,4,4,7)
        yard = (11,-8,23,-4)
        blocks = [*plan.bands['R'], polygons.rect(*gate), polygons.rect(*yard)]
        sectors = defaultdict(paving.Model)
        paving.verges(sectors,plan,polygons.Masks(blocks),_SIZE,-.016)
        plants, gravel = set(), set()
        for material, face in _faces(sectors):
            for x, y, z, _ in face:
                self.assertGreaterEqual(abs(z), road.reach)
                self.assertGreaterEqual(y, -.016)
                self.assertFalse(any(a < x < c and b < z < d for a,b,c,d in (gate,yard)))
                (gravel if material == streets.GRAVEL else plants).add(z > 0)
        self.assertEqual(plants, {False,True})
        self.assertEqual(gravel, {False,True})

    def test_both_sides_of_the_street_get_slabs_and_gutter(self):
        road = streets.street('R', dict(position=[0, 0, 0], path=[[-40, 0], [40, 0]], kind='residencial', holes=0))
        plan = streets.layout([road])
        area = defaultdict(float)
        chamfered = set()
        for material, pts in _faces(paving.build(plan, {'R': streets.Furniture([], [], [], [])}, _SIZE)):
            if material == streets.KERB and .9 < pts[0][3] < 1.:
                if min(y for _, y, _, _ in pts) < -.007 and max(y for _, y, _, _ in pts) >= -.003:
                    chamfered.add(1 if pts[0][2] > 0 else -1)
            if material in (grounds._EARTH, streets.GUTTER) and pts[0][3] > .9:
                side = 1 if sum(p[2] for p in pts) > 0 else -1
                area[material, side] += abs(polygons.area([(x, z) for x, _, z, _ in pts]))
        self.assertEqual(chamfered, {-1, 1})
        for material in (grounds._EARTH, streets.GUTTER):
            self.assertGreater(area[material, 1], 1.)
            self.assertAlmostEqual(area[material, -1]/area[material, 1], 1., delta=.35)

    def test_joints_stay_thin_around_a_bend(self):
        road = streets.street('R', dict(position=[0, 0, 0], path=[[-30, 0], [0, 0], [20, 12], [24, 34]], kind='residencial',
                                        holes=0, wear=0))
        faces = _faces(paving.build(streets.layout([road]), {'R': streets.Furniture([], [], [], [])}, _SIZE))
        joints = [[p[:3] for p in pts] for material, pts in faces if material == grounds._EARTH]
        self.assertTrue(joints)
        for (ax, _, az), (bx, _, bz), (cx, _, cz) in joints:
            longest = max((ax-bx)**2+(az-bz)**2, (bx-cx)**2+(bz-cz)**2, (cx-ax)**2+(cz-az)**2)**.5
            twice = abs((bx-ax)*(cz-az)-(bz-az)*(cx-ax))
            self.assertLess(twice/longest, .03, (ax, az))

    def test_tree_beds_are_cut_out_of_the_sidewalk_around_a_bend(self):
        road = streets.street('R', dict(position=[0, 0, 0], path=[[-40, 0], [0, 0], [20, 12], [24, 50]], kind='residencial',
                                        holes=0, planting=5))
        plan = streets.layout([road])
        trees = [(float(s), side*(road.edge+.52), 6.) for s in range(-36, 37, 3) for side in (-1, 1)]
        items = {'R': streets.Furniture([], trees, [], [])}
        roads = polygons.Masks(plan.roads['R'])
        beds = paving._beds(plan, items, roads)['R']
        self.assertGreater(len(beds), len(trees)*.8)
        for bed in beds:
            self.assertFalse(any(polygons.overlaps(bed.outline, q) for q in plan.roads['R']), bed)
            self.assertLess(abs(bed.trunk)+.18, bed.half)  # O colisor do tronco cabe no quadrado.

        def sidewalk(items):
            """Área das placas e juntas, vista do alto."""
            return sum(abs(polygons.area([(x, z) for x, _, z, _ in pts]))
                       for material, pts in _faces(paving.build(plan, items, _SIZE))
                       if material in (streets.SLAB, streets.SLAB_DARK, streets.KERB, grounds._EARTH) and pts[0][3] > .05)

        whole = sidewalk({'R': streets.Furniture([], [], [], [])})
        self.assertAlmostEqual(whole-sidewalk(items), sum(polygons.area(bed.outline) for bed in beds), delta=.02)
        bricks = [y for model in paving.build(plan, items, _SIZE).values()
                  for (flags, material), surface in model.surfaces.items() if not flags and material == grounds._CLAY
                  for _, y, _ in surface.positions]
        self.assertTrue(bricks)
        self.assertLessEqual(max(bricks), .006)  # Ninguém tropeça: a colisão da calçada é plana.

    def test_tree_beds_stay_out_of_the_crosswalk(self):
        road = self.plan.by_id['B']
        a, b = self.plan.crosswalks['B'][0]
        items = {key: streets.Furniture([], [], [], []) for key in self.plan.by_id}
        items['B'] = streets.Furniture([], [((a+b)/2, road.edge+.52, 6.)], [], [])
        roads = polygons.Masks(q for polys in self.plan.roads.values() for q in polys)
        self.assertEqual(paving._beds(self.plan, items, roads)['B'], [])

    def test_patches_differ_and_stay_on_the_road(self):
        road = streets.street('R', dict(position=[0, 0, 0], path=[[-100, 0], [100, 0]], kind='residencial', patches=8))
        patches = paving._patches(road, [], random.Random(3))
        self.assertGreater(len(patches), 8)
        self.assertEqual(len({round(polygons.area(p), 3) for p in patches}), len(patches))
        self.assertTrue(all(abs(z) < road.edge and abs(x) < 100 for p in patches for x, z in p))

    def test_parked_car_contact_is_local_and_at_pavement_height(self):
        road = streets.street('R',dict(position=[0,0,0],path=[[-20,0],[20,0]],kind='residencial',
                                       wear=0,holes=0,patches=0,marks=False))
        plan = streets.layout([road])
        car = (0.,road.edge-1.02,1,'paint_blue',.02)
        x,z = road.point(*car[:2])
        items = streets.Furniture([],[],[car],[])
        bare = streets.Furniture([], [], [], [])
        for props, contacts in ((items, None), (bare, {'R': [(x, z, 1., .86, 2.15)]})):
            vertices = [(px,pz,ao) for model in paving.build(plan,{'R': props},_SIZE,contacts=contacts).values()
                        for (flags,material),surface in model.surfaces.items() if not flags and material == road.material
                        for (px,py,pz),ao in zip(surface.positions,surface.ao) if py == -road.curb]
            self.assertLess(min(ao for px,pz,ao in vertices if abs(px-x) < .25 and abs(pz-z) < .25),.39)
            self.assertGreater(min(ao for px,pz,ao in vertices if abs(px-x) > 4.),.81)
        solid, = streets.solids(road,items)
        self.assertAlmostEqual(solid['center'][1]-solid['size'][1]*.5,-road.curb)

    def test_build_time(self):
        self.assertLess(self.elapsed, 3.)


if __name__ == '__main__':
    unittest.main()
