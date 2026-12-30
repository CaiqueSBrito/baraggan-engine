"""Contrato de autoria, pacote Studio e cobertura direcional dos impostores PCG."""
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest

import numpy as np
import models
import pcg_schema
from structure import Invalid
from test_parity import _pcg_graph
from test_species import Glb


class PlantAtlasTests(unittest.TestCase):
    def test_resource_validation(self):
        world = dict(id='mundo', grid=dict(origin=[0., 0.], size=[20., 20.], spacing=2., region=5))
        graph = _pcg_graph([['area', 'cells', 'area'], ['cells', 'escolha', 'points'],
                            ['modelos', 'escolha', 'models'], ['escolha', 'saida', 'points']])
        graphs = {'plantas': graph}
        items = graph['nodes']['modelos']['args']['models']
        self.assertEqual(pcg_schema.impostors(graphs), {})
        graph['params']['metros'] = 32
        items[0]['impostor'] = '$metros'
        pcg_schema.validate_graphs(world, graphs)
        self.assertEqual(pcg_schema.impostors(graphs), {'arvore': 32})
        for value in (0, -5, 100001, 48):
            items.append(dict(items[0], impostor=value))
            with self.assertRaises(Invalid):
                pcg_schema.validate_graphs(world, graphs)
            items.pop()

    def test_package(self):
        glb = Glb()
        points = [(-1, 0, 0), (1, 0, 0), (0, 2, 0), (0, 0, -.4), (0, 0, .4), (0, 2, 0)]
        glb.data['nodes'] = [dict(mesh=0)]
        glb.data['meshes'] = [dict(primitives=[dict(attributes=dict(POSITION=glb.add(points)))])]
        with TemporaryDirectory() as folder:
            path = Path(folder)/'scene.json'
            glb.save(path.parent/'plant.glb')
            data = dict(imports={'a': dict(file='plant.glb'), 'b': dict(file='plant.glb')},
                        instances={f'district/instance/{key}': dict(resource=key) for key in 'ab'})
            names, plain = models.pack(path, data, 'district')
            self.assertEqual((names, plain), models.pack(path, data, 'district', cards={}))
            cards = {'b': 32}
            self.assertEqual(models.budget(path, data, 'district', 0, cards=cards)['total'], 2)
            aliases, payload = models.pack(path, data, 'district', cards=cards)
        self.assertEqual(aliases, {'a': 0, 'b': 0})
        self.assertEqual(struct.unpack_from('<4I', plain), (1, 6, 6, 1))
        self.assertEqual(struct.unpack_from('<4I', payload), (2, 10, 12, 2))
        self.assertEqual(struct.unpack_from('<2I', payload, 48), (6, 6))
        self.assertEqual(struct.unpack_from('<6I', payload, 80+600+24), (6, 7, 8, 6, 8, 9))
        tiles = np.frombuffer(payload, np.uint8, offset=80+600+48).reshape(4, 256, 256, 4)
        alpha = tiles[1, :, :, 3].reshape(2, 128, 4, 64)
        counts = (alpha > 0).sum(axis=(1, 3)).ravel()
        self.assertTrue(np.all(counts > 0))
        self.assertGreater(counts[0], 2*counts[2])
        self.assertTrue(np.all(alpha[:, :, :, :2] == 0))
        self.assertTrue(np.all(alpha[:, :, :, -2:] == 0))
