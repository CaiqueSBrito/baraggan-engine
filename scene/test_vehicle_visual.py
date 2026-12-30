"""Preparo visual do veículo: chaves do pacote e retrovisores lidos do modelo."""
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest import mock

import numpy as np

import project
import vehicle
import vehicle_visual


def _model(path):
    """Um vidro de 20 x 10 cm voltado para -X, de material `espelho`, num nó em (1, 1, 0,5)."""
    positions = np.array([(0, -.05, -.1), (0, -.05, .1), (0, .05, .1), (0, .05, -.1)], dtype='<f4').tobytes()
    indices = np.array([0, 1, 2, 0, 2, 3], dtype='<u2').tobytes()
    binary = positions + indices
    data = json.dumps(dict(
        asset=dict(version='2.0'), scene=0, scenes=[dict(nodes=[0])],
        nodes=[dict(name='porta', mesh=0, translation=[1, 1, .5])], materials=[dict(name='espelho')],
        meshes=[dict(primitives=[dict(attributes=dict(POSITION=0), indices=1, material=0)])],
        buffers=[dict(byteLength=len(binary))],
        bufferViews=[dict(buffer=0, byteOffset=0, byteLength=len(positions)),
                     dict(buffer=0, byteOffset=len(positions), byteLength=len(indices))],
        accessors=[dict(bufferView=0, componentType=5126, count=4, type='VEC3'),
                   dict(bufferView=1, componentType=5123, count=6, type='SCALAR')])).encode()
    data += b' ' * (-len(data) % 4)
    chunks = (struct.pack('<I4s', len(data), b'JSON') + data
              + struct.pack('<I4s', len(binary), b'BIN\0') + binary)
    path.write_bytes(struct.pack('<4s2I', b'glTF', 2, 12 + len(chunks)) + chunks)


class VehicleVisualTest(unittest.TestCase):
    def package(self, driving):
        part = vehicle.Part('porta', 'porta_motorista', (1, 1, .5), (0, 1, 0), 1.)
        truck = vehicle.Vehicle('v.glb', (2, 0, 0), (0, 0), (2, 1), 0, 2, frozenset(), (part,), driving)
        with tempfile.TemporaryDirectory() as folder:
            _model(Path(folder) / 'v.glb')
            with mock.patch.object(project, 'MODELS', Path(folder)):
                return truck, vehicle_visual.package(truck, (10, 0, 0))

    def test_parked_vehicle_keeps_the_mirror_on_its_part(self):
        truck, data = self.package(None)
        self.assertFalse(vehicle_visual.drivable(truck))
        self.assertNotIn('vehicle_profile', data)
        mirror, = data['vehicle_mirrors']
        self.assertEqual(mirror['slot'], 0)
        np.testing.assert_allclose(mirror['center'], (13, 1, .5), atol=1e-4)
        np.testing.assert_allclose(mirror['normal'], (-1, 0, 0), atol=1e-4)
        np.testing.assert_allclose(np.linalg.norm(mirror['side']), .1, atol=1e-4)
        np.testing.assert_allclose(np.linalg.norm(mirror['up']), .05, atol=1e-4)

    def test_driving_vehicle_publishes_its_global_origin(self):
        truck, data = self.package(dict(id='picape'))
        self.assertTrue(vehicle_visual.drivable(truck))
        self.assertEqual(list(data['vehicle_profile']['origin']), [12, 0, 0])


if __name__ == '__main__':
    unittest.main()
