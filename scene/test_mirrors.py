"""Espelhos: plano, tamanho e normal no mundo, com o GLB real do projeto."""
import unittest
from unittest import mock

import numpy as np

import bake
import mirrors
import project

D = {'imports': {}}


def asset(resource, position=(0., 0., 0.), yaw=0., scale=1.):
    return {'kind': 'asset', 'resource': resource, 'position': list(position), 'yaw': yaw, 'scale': scale}


class MirrorTests(unittest.TestCase):
    def test_ornate_mirror_turned_and_scaled_is_placed_in_world(self):
        found = mirrors.find(project.PLAN, D, {'m': asset('Props/Decoracao/espelho-ornado.glb', (1., 0., 2.), 90., 2.)})
        self.assertEqual(len(found), 1)
        center, normal, side, up = (np.array(found[0][k]) for k in ('center', 'normal', 'side', 'up'))
        # Yaw 90: a frente +Z do modelo passa a apontar para +X; a largura vai para Z.
        np.testing.assert_allclose(normal, (1., 0., 0.), atol=1e-3)
        self.assertAlmostEqual(center[0], 1.014, delta=.01)  # plano a 7 mm da origem, escalado por 2
        self.assertAlmostEqual(center[2], 2., delta=.01)
        self.assertAlmostEqual(abs(side[2]), .4152, delta=.005)
        np.testing.assert_allclose(side[[0, 1]], (0., 0.), atol=1e-3)
        self.assertAlmostEqual(up[1], .6631, delta=.005)
        np.testing.assert_allclose(up[[0, 2]], (0., 0.), atol=1e-3)

    def test_entity_without_mirror_name_is_ignored_without_opening_the_file(self):
        entities = {'s': asset('Furniture/LivingRoom/sofa.glb'), 'b': asset('Props/Decoracao/banqueta.glb')}
        with mock.patch.object(bake, 'Glb', side_effect=AssertionError('arquivo aberto')), \
                mock.patch.object(mirrors, '_faces', side_effect=AssertionError('malha lida')):
            self.assertEqual(mirrors.find(project.PLAN, D, entities), [])


if __name__ == '__main__':
    unittest.main()
