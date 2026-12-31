"""Preparo visual do veículo: peças e perfil de condução no pacote."""
import unittest

import vehicle
import vehicle_visual


class VehicleVisualTest(unittest.TestCase):
    def package(self, driving):
        part = vehicle.Part('porta', 'porta_motorista', (1, 1, .5), (0, 1, 0), 1.)
        truck = vehicle.Vehicle('v.glb', (2, 0, 0), (0, 0), (2, 1), 0, 2, frozenset(), (part,), driving)
        return truck, vehicle_visual.package(truck, (10, 0, 0))

    def test_parked_vehicle_keeps_the_door_pivot_in_world_space(self):
        truck, data = self.package(None)
        self.assertFalse(vehicle_visual.drivable(truck))
        self.assertNotIn('vehicle_profile', data)
        door, = data['vehicle']
        self.assertEqual(door['pivo'], [13, 1, .5])

    def test_driving_vehicle_publishes_its_global_origin(self):
        truck, data = self.package(dict(id='picape'))
        self.assertTrue(vehicle_visual.drivable(truck))
        self.assertEqual(list(data['vehicle_profile']['origin']), [12, 0, 0])


if __name__ == '__main__':
    unittest.main()
