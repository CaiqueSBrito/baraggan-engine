"""Assentos: o móvel certo, o quadril na altura da almofada e o rumo das pernas, com os GLBs do projeto."""
import math
import unittest

import numpy as np

import bake
import editing
import project
import seats

D = {'imports': {}}


def asset(resource, position=(0., 0., 0.), yaw=0.):
    return {'kind': 'asset', 'resource': resource, 'position': list(position), 'yaw': yaw}


def npc(position, yaw):
    return {'kind': 'npc', 'position': list(position), 'yaw': yaw}


def find(entities):
    return seats.find(project.MODELS, D, entities)


def _wrap(deg):
    """Ângulo em graus no intervalo [-180, 180)."""
    return (deg + 180.) % 360. - 180.


def half_depth(resource):
    """Meia profundidade do modelo na frente (+Z local, antes do giro), pela caixa da malha."""
    return float(editing._shape(project.MODELS / resource, (project.MODELS / resource).stat().st_mtime_ns)[1][2])


class SeatTests(unittest.TestCase):
    def test_npc_on_stool_sits_under_him_and_keeps_heading(self):
        found = find({'n': npc((0., 0., 0.), 30.), 'a': asset('Props/Decoracao/banqueta.glb')})
        x, y, z, yaw = found['n']
        self.assertLess(math.hypot(x, z), .1)
        self.assertGreaterEqual(y, .28)
        self.assertLessEqual(y, .65)
        self.assertAlmostEqual(yaw, 30., delta=1.)

    def assert_in_front_of(self, resource, yaw_asset, gap):
        """NPC `gap` m à frente do móvel, de frente para ele: o quadril fica dentro e a frente sai do móvel."""
        theta = math.radians(yaw_asset)
        front = np.array([math.sin(theta), math.cos(theta)])
        at = front * (half_depth(resource) + gap)
        found = find({'n': npc((at[0], 0., at[1]), math.degrees(theta) + 180.),
                      'a': asset(resource, yaw=yaw_asset)})
        self.assertIn('n', found)
        x, y, z, yaw = found['n']
        hip = np.array([x, z])
        self.assertLess(np.hypot(*hip), half_depth(resource) + .05)
        self.assertTrue(.28 <= y <= .65)
        self.assertLessEqual(abs(_wrap(yaw - math.degrees(theta))), 1.) # de costas para o encosto, no eixo exato do móvel

    def test_sofa_in_front_seats_hip_inside_facing_out(self):
        self.assert_in_front_of('Furniture/LivingRoom/sofa.glb', 0., .45)

    def test_armchair_turned_68_degrees_seats_hip_inside_facing_out(self):
        self.assert_in_front_of('Furniture/LivingRoom/armchair.glb', 68., .45)

    def test_hallbench_turned_90_degrees_seats_hip_inside_facing_out(self):
        self.assert_in_front_of('Furniture/LivingRoom/hallbench.glb', 90., .45)

    def test_dining_chair_seats_hip_with_npc_on_open_side(self):
        """NPC 40 cm do lado aberto de uma cadeira de `supper.glb`: o encosto fica do lado oposto a ele."""
        found = find({'n': npc((0.42, 0., -0.10), 0.), 'a': asset('Furniture/LivingRoom/supper.glb')})
        self.assertIn('n', found)
        x, y, z, yaw = found['n']
        self.assertTrue(.50 <= math.hypot(x, z) <= 1.0)  # uma das cadeiras em volta da mesa, não a mesa
        self.assertLessEqual(math.hypot(x - 0.42, z + 0.10), .95)
        self.assertTrue(.44 <= y <= .56)
        front = np.array([math.sin(math.radians(yaw)), math.cos(math.radians(yaw))])
        self.assertGreater(float(np.dot(front, [0.42 - x, -0.10 - z])), 0.)
        self.assertLessEqual(abs(_wrap(yaw - 90. * round(yaw / 90.))), 1.)  # eixo exato da cadeira (yaw 0)

    def test_seats_found_on_hallbench_bed_rocker_and_bench(self):
        for resource in ('Furniture/LivingRoom/hallbench.glb', 'Furniture/Bedroom/bed.glb',
                         'Props/Decoracao/cadeira-balanco.glb', 'Props/Decoracao/banco-madeira.glb'):
            with self.subTest(resource=resource):
                found = find({'n': npc((0., 0., 0.), 0.), 'a': asset(resource)})
                self.assertIn('n', found)
                self.assertGreaterEqual(found['n'][1], .28)
                self.assertLessEqual(found['n'][1], .65)

    def test_coffee_table_is_not_a_seat(self):
        self.assertEqual(find({'n': npc((0., 0., 0.), 0.), 'a': asset('Furniture/LivingRoom/coffee.glb')}), {})

    def test_seat_farther_than_reach_is_ignored(self):
        self.assertEqual(find({'n': npc((0., 0., 0.), 0.),
                               'a': asset('Furniture/LivingRoom/sofa.glb', (0., 0., 1.5))}), {})

    def test_seat_on_another_floor_is_ignored(self):
        self.assertEqual(find({'n': npc((0., 0., 0.), 0.),
                               'a': asset('Furniture/LivingRoom/sofa.glb', (0., 3., 0.))}), {})


if __name__ == '__main__':
    unittest.main()
