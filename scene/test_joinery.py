import unittest
from pathlib import Path

import numpy as np

import architecture
import damage
import house
import joinery
import project


def _box(size, center=(0, 0, 0), material='wainscot_frame', **fields):
    return dict(center=list(center), size=list(size), material=material, **fields)


def _pattern(box):
    return architecture.MATERIALS.get(box['material'], {}).get('pattern')


def _inside_limits(box, points):
    # Tolerância de 1e-5 m: a malha pode encostar na face, mas não sair da caixa.
    half = np.asarray(box['size'], dtype=float) / 2
    centre = np.asarray(box['center'], dtype=float)
    return bool(np.all(np.abs(points - centre) <= half + 1e-5))


class JoineryShapeTest(unittest.TestCase):
    def check(self, box, convex=True):
        shape = joinery.shape(box, _pattern(box))
        self.assertIsNotNone(shape)
        points, normals, _, _, faces = shape
        self.assertTrue(_inside_limits(box, points))
        tri = points[faces.reshape(-1, 3)]
        face_normal = np.cross(tri[:, 1] - tri[:, 0], tri[:, 2] - tri[:, 0])
        vertex_normal = normals[faces.reshape(-1, 3)].sum(axis=1)
        # Triângulo com sentido oposto ao da normal dos vértices sairia invertido na malha.
        self.assertTrue(np.all(np.einsum('ij,ij->i', face_normal, vertex_normal) >= -1e-12))
        centre = np.asarray(box['center'], float)
        if convex:
            # Corpo convexo: em todo vértice a normal aponta para longe do centro.
            outward = np.einsum('ij,ij->i', normals, points - centre)
            self.assertTrue(np.all(outward >= -1e-9))
        else:
            # Recesso do painel não é convexo: só a face de topo precisa apontar para fora.
            out_axis, out_sign = box['panel']['out']
            top = np.abs(points[:, out_axis] - (centre[out_axis] + out_sign * np.asarray(box['size'])[out_axis] / 2)) <= 1e-9
            self.assertTrue(top.any())
            self.assertTrue(np.all(normals[top, out_axis] * out_sign > 0))

    def test_bevelled_frame_bar_in_every_orientation(self):
        for size in ((1.494, .02, .028), (.02, .864, .028), (.028, .02, 1.494), (.864, .028, .02)):
            with self.subTest(size=size):
                self.check(_box(size, bevel=.005))

    def test_panel_in_every_wall_orientation(self):
        # A espessura da almofada é o eixo de fora: x ou z, para os dois lados da parede.
        for thin, sign in ((2, 1), (2, -1), (0, 1), (0, -1)):
            with self.subTest(thin=thin, sign=sign):
                size = [0, 0, 0]
                size[thin] = .012
                wide = [a for a in range(3) if a != thin]
                size[wide[0]], size[wide[1]] = .8, .4
                self.check(_box(size, material='wainscot_petrol',
                                panel=dict(name='lambri', out=[thin, sign], of=list(size)), grain=1),
                           convex=False)

    def test_moulding_in_every_wall_orientation(self):
        # Rodapé corre em x ou z; a face olha para fora de cada parede. Ponta reta e ponta recuada.
        for run, out, ends in ((0, (2, 1), ((0, 0), (0, 0))), (0, (2, -1), ((.5, .5), (0, 0))),
                               (2, (0, 1), ((0, 0), (0, 0))), (2, (0, -1), ((.5, .5), (0, 0)))):
            with self.subTest(run=run, out=out, ends=ends):
                size = [0, 0, 0]
                size[run], size[1], size[out[0]] = 1.2, .14, .034
                self.check(_box(size, profile=dict(name='rodape', out=list(out), up=[1, 1],
                                                   ends=[list(e) for e in ends], of=list(size))))


class SalaAfterDamageTest(unittest.TestCase):
    def test_sala_pieces_stay_inside_their_limits_after_damage(self):
        plan = house.load(project.PLAN)
        # Rombo sobre a parede norte da Sala (linha z=-0.73), cruzando rodapé e almofada.
        damage.apply(plan, [dict(id='A/wall/sala/north', x=-2.1, z=-0.73, height=.25, pd=2, radius=.35, side=1)])
        checked = 0
        for box in plan.boxes:
            shape = joinery.shape(box, _pattern(box))
            if shape is None:
                continue
            checked += 1
            self.assertTrue(_inside_limits(box, shape[0]), box['material'])
        self.assertGreater(checked, 0)


if __name__ == '__main__':
    unittest.main()
