"""Física do veículo dirigível (src/physics/vehicle.cpp) num lote plano, com o Jolt de verdade e sem GPU.

Rodar: `python3 -m unittest test_driving`. Compila com a build existente (ver test_ragdoll.compile_probe).
"""
import json
import subprocess
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

import test_ragdoll

PHYSICS = ('src/physics/vehicle.cpp', 'src/physics/solids.cpp')
SOURCES = (*PHYSICS, 'src/world/navigation.cpp', 'src/gameplay/exploration.cpp', 'tests/native/vehicle_probe.cpp')
# Uma picape média: os números não vêm de projeto nenhum.
PROFILE = dict(
    id='prova', origin=[0, 0, 0], half=[2.4, .85], center=[0, 0], base=.32, top=1.7,
    wheels=[[1.6, .33, .74], [1.6, .33, -.74], [-1.2, .33, .74], [-1.2, .33, -.74]],
    radius=.33, mass=1460, com=[.2, .58, 0], suspension=.32, spring=28500, damping=3450, torque=220, idle=800,
    redline=5200, gears=[3.76, 2.18, 1.41, 1.0, .76], reverse=3.67, final_drive=3.73, automatic=True, drive='rear',
    brake=12800, steer=.55, response=2.1, load=650, motor_hz=40,
    horn_hz=415, eye=[.3, 1.48, .38], seat=[.16, .8, .38], passenger=[.1, .8, -.38], exit=[2, 0, 1.4],
    cargo=[-2.4, .75, 0], hold=[-1, 1.28, 0], shoulder=[-.1, 1.46, .25], chase=[-6.6, 2.75, 0],
    headlights=[[2.3, .7, .6], [2.3, .7, -.6]], hands=[[.7, 1.16, .2], [.7, 1.16, .57]],
    feet=[[.9, .64, .24], [.9, .64, .53]], shift=[.6, .9, .1])


class Driving(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with TemporaryDirectory() as folder:
            probe = test_ragdoll.compile_probe(Path(folder), SOURCES, PHYSICS)
            done = subprocess.run([str(probe)], input=json.dumps(PROFILE), capture_output=True, text=True, timeout=60)
        if done.returncode:
            raise AssertionError(done.stderr)
        cls.seen = json.loads(done.stdout)

    def test_rests_level_on_four_wheels(self):
        for name in ('rest', 'loaded'):
            state = self.seen[name]
            self.assertEqual(state['contacts'], 4, state)
            self.assertLess(abs(state['vx']) + abs(state['vz']), .05, state)
            self.assertGreater(state['up'], .99, state)
        self.assertAlmostEqual(self.seen['rest']['y'], 0, delta=.05)
        self.assertLess(self.seen['loaded']['y'], self.seen['rest']['y'] - .01)

    def test_accelerates_brakes_then_reverses(self):
        self.assertGreater(self.seen['accelerated']['x'], 6)
        self.assertGreater(self.seen['accelerated']['vx'], 4)
        self.assertLess(abs(self.seen['braked']['vx']), .3, self.seen['braked'])
        self.assertLess(self.seen['reversed']['vx'], -1, self.seen['reversed'])

    def test_steering_positive_turns_to_positive_z(self):
        self.assertGreater(self.seen['steered']['z'], .5, self.seen['steered'])

    def test_wheels_follow_their_own_material_and_rain(self):
        dry, wet = self.seen['dry'], self.seen['wet']
        for i in (0, 2):
            self.assertGreater(dry[i], dry[i+1])
            self.assertGreater(wet[i], wet[i+1])
            for j in (i, i+1):
                self.assertGreater(dry[j], wet[j])

    def test_payload_shifts_suspension_without_jumping(self):
        rest, immediate, loaded, unloaded = (self.seen[k] for k in
                                             ('rest', 'load_immediate', 'loaded', 'unloaded'))
        for axis in 'xyz':
            self.assertAlmostEqual(immediate[axis], rest[axis], delta=.001)
        change = [loaded['normal'][i] - rest['normal'][i] for i in range(4)]
        self.assertGreater(sum(change[2:]), sum(change[:2]))
        self.assertAlmostEqual(sum(change), PROFILE['load'] * 9.81, delta=250)
        self.assertAlmostEqual(unloaded['y'], rest['y'], delta=.02)

    def test_rain_resistance_and_sheltered_wheels(self):
        dry, wet, covered = (self.seen[k] for k in ('dry', 'wet', 'sheltered'))
        for i in range(4):
            self.assertGreater(self.seen['resistance_wet'][i], self.seen['resistance_dry'][i])
            self.assertAlmostEqual(covered[i], dry[i] if i % 2 else wet[i], delta=.03)

    def test_wet_asphalt_increases_braking_distance(self):
        dry, wet = self.seen['brake_dry'], self.seen['brake_wet']
        self.assertLess(abs(dry['vx']), .15, dry)
        self.assertLess(abs(wet['vx']), .15, wet)
        self.assertGreater(wet['distance'], dry['distance'] + .1)

    def test_unloaded_truck_rests_on_slope(self):
        self.assertEqual(self.seen['incline_empty']['contacts'], 4, self.seen['incline_empty'])

    def test_loaded_truck_holds_then_climbs_a_wet_slope(self):
        before, parked, climb = (self.seen[k] for k in ('incline', 'parked', 'climb'))
        self.assertEqual(parked['contacts'], 4, parked)
        for axis in 'xyz':
            self.assertAlmostEqual(before[axis], parked[axis], delta=.05)
        self.assertGreater(climb['x'], parked['x'] + 1, climb)
        self.assertGreater(climb['y'], parked['y'] + .04, climb)

    def test_thin_wall_stops_the_truck(self):
        self.assertLess(self.seen['wall']['x'], 14 - 2.2, self.seen['wall'])
        self.assertGreater(self.seen['impact'], 2)


if __name__ == '__main__':
    unittest.main()
