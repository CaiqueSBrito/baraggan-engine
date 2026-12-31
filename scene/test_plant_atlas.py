"""Contrato de autoria, pacote Studio e cobertura direcional dos impostores PCG."""
from io import BytesIO
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest

import numpy as np
from PIL import Image
import models
import pcg_schema
from structure import Invalid
from test_parity import _pcg_graph
from test_species import Glb


class PlantAtlasTests(unittest.TestCase):
    def test_parallel_models_preserve_order_and_bytes(self):
        with TemporaryDirectory() as folder:
            path = Path(folder)/'scene.json'
            for name, points in (
                ('first.glb', [(0, 0, 0), (1, 0, 0), (0, 1, 0)]),
                ('second.glb', [(0, 0, 0), (2, 0, 0), (0, 3, 0)]),
            ):
                glb = Glb()
                glb.data['nodes'] = [dict(mesh=0)]
                glb.data['meshes'] = [dict(primitives=[dict(attributes=dict(POSITION=glb.add(points)))])]
                glb.save(path.parent/name)
            data = dict(imports={'a': dict(file='first.glb'), 'b': dict(file='second.glb'),
                                 'c': dict(file='first.glb')},
                        instances={f'district/instance/{key}': dict(resource=key) for key in 'cba'})
            parallel = models.pack(path, data, 'district', parallel=True)
            serial = models.pack(path, data, 'district')
        self.assertEqual(parallel, serial)
        self.assertEqual(list(parallel[0].items()), [('a', 0), ('b', 1), ('c', 0)])

    def test_mask_material_is_cut_in_mesh_and_card(self):
        """Metade da folha é transparente: o vazio não cobre, e um material OPAQUE com o mesmo alfa segue inteiro."""
        image = np.full((64, 64, 4), (40, 160, 60, 255), np.uint8)
        image[:, 32:] = (255, 0, 255, 0)
        png = BytesIO()
        Image.fromarray(image).save(png, 'PNG')
        found = {}
        with TemporaryDirectory() as folder:
            path = Path(folder)/'scene.json'
            for mode in ('MASK', 'OPAQUE'):
                glb = Glb()
                uv = glb.add([(0, 1), (1, 1), (1, 0), (0, 1), (1, 0), (0, 0)])
                points = glb.add([(-1, 0, 0), (1, 0, 0), (1, 2, 0), (-1, 0, 0), (1, 2, 0), (-1, 2, 0)])
                glb.data['bufferViews'].append(dict(buffer=0, byteOffset=len(glb.binary), byteLength=len(png.getvalue())))
                glb.binary += png.getvalue() + b'\0' * (-len(png.getvalue()) % 4)
                glb.data['images'] = [dict(bufferView=len(glb.data['bufferViews'])-1, mimeType='image/png')]
                glb.data['textures'] = [dict(source=0)]
                glb.data['materials'] = [dict(alphaMode=mode, pbrMetallicRoughness=dict(
                    metallicFactor=1, baseColorTexture=dict(index=0)))]
                glb.data['nodes'] = [dict(mesh=0)]
                glb.data['meshes'] = [dict(primitives=[dict(material=0, attributes=dict(POSITION=points, TEXCOORD_0=uv))])]
                glb.save(path.parent/f'{mode}.glb')
                data = dict(imports={'a': dict(file=f'{mode}.glb')}, instances={'district/instance/a': dict(resource='a')})
                _, payload = models.pack(path, data, 'district', cards={'a': 32})
                count, vertices, indices, layers = struct.unpack_from('<4I', payload)
                start = len(payload) - layers*2*256*256*4
                tiles = np.frombuffer(payload, np.uint8, offset=start).reshape(2*layers, 256, 256, 4)
                family = payload[start - 4*indices - 60*vertices + 47]
                found[mode] = family, tiles[layers, 128, :, 3], tiles[0, 128, 200, :3], (tiles[1, :128, :64, 3] > 0).sum()
        family, coverage, empty, card = found['MASK']
        self.assertEqual(family, models.LEAF_FAMILY)
        self.assertGreater(coverage[60], models.LEAF_CUTOFF*255)
        self.assertEqual(coverage[200], 0)
        self.assertLess(int(empty[0]), 60)  # O magenta do fundo não sobra para os mips.
        self.assertEqual(found['OPAQUE'][0], 0)
        self.assertEqual(found['OPAQUE'][1][200], 255)
        self.assertAlmostEqual(card/found['OPAQUE'][3], .5, delta=.05)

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
