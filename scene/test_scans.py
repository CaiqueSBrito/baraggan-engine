"""Escaneamentos CC0 das ruas carregam do scene.json e geram cor, rugosidade e normal unitária."""
import json
import unittest
from pathlib import Path

import numpy as np

import scans

SCENE = Path(__file__).with_name('scene.json')
NEW = ('paralelepipedo', 'asfalto-gasto', 'terra-batida')


class ScanSurfaceTest(unittest.TestCase):
    def test_new_scans_load(self):
        table = json.loads(SCENE.read_text(encoding='utf-8'))['scans']
        materials = {name: {'scan': name, 'color': [200, 200, 200], 'roughness': .6} for name in NEW}
        resolved = scans.resolve(materials, table)
        for name in NEW:
            rgb, rough, normal = scans.surface(resolved[name], 64)
            self.assertEqual(rgb.shape, (64, 64, 3))
            self.assertEqual(rough.shape[:2], (64, 64))
            self.assertTrue(np.allclose(np.linalg.norm(normal, axis=-1), 1, atol=1e-3))


if __name__ == '__main__':
    unittest.main()
