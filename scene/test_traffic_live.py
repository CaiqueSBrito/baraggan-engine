"""Percurso de trânsito executado apenas no projeto descartável do teste."""
import json
import math
import os
import shutil
import unittest

import life
import project
import vehicle
from test_bar_live_gameplay import BarDrivingLiveTests, legacy_live, paused_live, vehicle_at_fixture_door
from test_bar_regions import WorldFixture, evidence, read_json


def street_project(fixture):
    vehicle_at_fixture_door(fixture)
    spec = dict(seed=7, people=55, cars=8, people_hours=[1.] * 24, cars_hours=[1.] * 24)
    for resource in set(life.resources(spec)):
        src = project.MODELS / resource
        dst = fixture.project / src.relative_to(project.ROOT)
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src,dst)
    world = read_json(fixture.world)
    building = next(b for b in world['buildings'] if b['id'] == 'A')
    x, _, z = vehicle.profile(vehicle.load(),building['position'])['origin']
    corners = [(x-31,z-1),(x+31,z-1),(x+31,z-38),(x-31,z-38)]
    for i, start in enumerate(corners):
        end = corners[(i+1) % len(corners)]
        world['buildings'].append(dict(id=f'R{i+1}',classification='street',position=[0,0,0],
                                       path=[list(start),list(end)],crossings=True))
    world['studio']['life'] = spec
    fixture.world.write_text(json.dumps(world),encoding='utf-8')


def read_street(fixture):
    result = legacy_live(fixture,'population')['street']
    snap = result['inspection']
    fixture.test.assertEqual(result['people'], len(snap['walkers']), result)
    fixture.test.assertEqual(result['cars'], len(snap['cars']), result)
    fixture.test.assertEqual(len({car['slot'] for car in snap['cars']}), result['cars'], result)
    fixture.test.assertEqual(len({w['id'] for w in snap['walkers']}), result['people'], result)
    return snap


def walkers(snap):
    return {row['id']: row for row in snap['walkers']}


def position(state):
    x, _, z = state['position']
    return (x,z)


@unittest.skipUnless(os.environ.get('BAR_TEST_LIVE') == '1','BAR_TEST_LIVE=1 exige engine nativa e Vulkan disponíveis')
class TrafficLive(unittest.TestCase):
    def test_pickup_street_on_real_controls(self):
        fixture = WorldFixture(self)
        street_project(fixture)
        fixture.build()
        with paused_live(fixture,'vehicle-street','--weather','dry'):
            BarDrivingLiveTests.disable_graphics(self,fixture)
            legacy_live(fixture,'population','--hour','18')
            legacy_live(fixture,'act','press','cab')
            base = legacy_live(fixture,'state')['state']['vehicle']
            self.assertEqual(base['seat'],'driver',base)
            self.assertFalse(base['engine'],base)
            self.assertFalse(base['headlights'],base)
            from_pos = position(base)
            angle = math.radians(base['yaw'])
            forward = (math.cos(angle),math.sin(angle))

            def longitudinal(row):
                return sum((a-b)*d for a,b,d in zip(row['at'],from_pos,forward))

            before = read_street(fixture)
            self.assertGreater(len(before['cars']),0,before)
            self.assertTrue(before['crosswalks'],before)
            self.assertTrue(any(longitudinal(w) < -4 for w in before['walkers']),before)
            self.assertTrue(all(w['beams'] == 0 for w in before['walkers']),before)
            legacy_live(fixture,'act','press','hazard')
            flashes = set()
            for _ in range(7):
                legacy_live(fixture,'act','hold','handbrake','--seconds','.19')
                dark_flash = read_street(fixture)
                self.assertFalse(dark_flash['pickup']['beam_on'],dark_flash)
                self.assertTrue(all(w['beams'] == 0 for w in dark_flash['walkers']),dark_flash)
                flashes.add(dark_flash['pickup']['hazard_flash'])
                if len(flashes) == 2:
                    break
            self.assertEqual(flashes,{False,True})
            legacy_live(fixture,'act','hold','horn','--seconds','.5')
            heard = read_street(fixture)
            self.assertEqual(heard['horn_serial'],before['horn_serial']+1,heard)
            listeners = [w['id'] for w in heard['walkers'] if w['horns'] == 1]
            self.assertTrue(listeners,heard)
            self.assertTrue(all(w['horns'] <= 1 and w['beams'] == 0 for w in heard['walkers']),heard)
            self.assertTrue(any(math.dist(w['at'],from_pos) > 30 and w['horns'] == 0 for w in heard['walkers']),heard)

            legacy_live(fixture,'act','press','headlights')
            beams = heard
            for _ in range(9):
                legacy_live(fixture,'act','hold','handbrake','--seconds','.35')
                beams = read_street(fixture)
                self.assertTrue(beams['pickup']['beam_on'],beams)
                if any(w['beams'] > 0 for w in beams['walkers']):
                    break
            lit = [w['id'] for w in beams['walkers'] if w['beams'] > 0]
            self.assertTrue(lit,beams)
            back = [w for w in beams['walkers'] if longitudinal(w) < -4]
            self.assertTrue(back,beams)
            self.assertTrue(all(w['beams'] == 0 for w in back),beams)
            legacy_live(fixture,'act','press','headlights')
            legacy_live(fixture,'act','hold','handbrake','--seconds','.4')
            dark = read_street(fixture)
            old = walkers(beams)
            self.assertTrue(all(w['beams'] == old[w['id']]['beams'] for w in dark['walkers'] if w['id'] in old),dark)

            legacy_live(fixture,'act','press','ignition')
            previous = read_street(fixture)
            drive = legacy_live(fixture,'drive','--seconds','1.8','--throttle','0.8')
            reduced = legacy_live(fixture,'drive','--seconds','.6','--brake','1')
            result = read_street(fixture)
            after = legacy_live(fixture,'state')['state']['vehicle']
            self.assertGreater(math.dist(from_pos,position(after)),.25,after)
            self.assertEqual(after['seat'],'driver',after)
            self.assertFalse(after['headlights'],after)
            self.assertEqual(result['pickup']['id'],before['pickup']['id'])
            self.assertGreater(drive['ticks'],0,drive)
            self.assertGreater(reduced['ticks'],0,reduced)
            fleet = {row['slot']:row for row in previous['cars']}
            same = [row for row in result['cars'] if row['slot'] in fleet]
            self.assertTrue(same,result)
            self.assertTrue(all(math.dist(row['at'],fleet[row['slot']]['at']) < 35 for row in same),same)
            evidence('vehicle-street', listeners=listeners, lit=lit, behind=[w['id'] for w in back],
                     fleet=[row['slot'] for row in same], from_pos=from_pos, to=position(after),
                     crosswalks=result['crosswalks'], horn_serial=heard['horn_serial'])


if __name__ == '__main__':
    unittest.main()
