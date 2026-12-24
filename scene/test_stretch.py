"""Esticar cômodos pela parede: vizinhos, móveis encostados, limites e desfazer."""
from copy import deepcopy
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import construction
import editing
import house
from structure import Invalid
import stretch


def plan():
    """Dois cômodos ao norte de um corredor que encosta nos dois."""
    return dict(rooms={
        'Oeste': dict(id='west', rect=[0, 0, 4, 5], boxes=[
            dict(center=[.4, .5, 1], size=[.6, 1, 1], material='sage'),
            dict(center=[.75, .5, 1], size=[.08, .1, .1], material='brass'),  # Puxador do armário.
            dict(center=[2, .5, 3], size=[.6, 1, .6], material='sage')]),
        'Leste': dict(id='east', rect=[4, 0, 8, 5]),
        'Corredor': dict(id='hall', rect=[0, 5, 8, 7])})


def run(data, **action):
    building = house.build(data, 'B').building
    before = construction.design(data)
    after = construction.edit(before, building, dict(op='stretch', **action))
    result = deepcopy(data)
    construction.replace(result, after)
    house.build(result, 'B')
    return result


def rects(data):
    return {room['id']: room['rect'] for room in data['rooms'].values()}


class StretchTests(unittest.TestCase):
    def test_outer_wall_grows_only_its_room(self):
        after = run(plan(), id='B/wall/west/west', line=-1.5)
        self.assertEqual(rects(after), dict(west=[-1.5, 0, 4, 5], east=[4, 0, 8, 5], hall=[0, 5, 8, 7]))

    def test_shared_wall_takes_from_the_neighbour(self):
        after = run(plan(), id='B/wall/west/east/east', line=5)
        self.assertEqual(rects(after), dict(west=[0, 0, 5, 5], east=[5, 0, 8, 5], hall=[0, 5, 8, 7]))

    def test_rooms_across_the_same_line_follow(self):
        after = run(plan(), id='B/wall/hall/north/west', line=4.5)
        self.assertEqual(rects(after), dict(west=[0, 0, 4, 4.5], east=[4, 0, 8, 4.5], hall=[0, 4.5, 8, 7]))

    def test_cabinet_against_the_wall_goes_with_it_in_one_piece(self):
        after = run(plan(), id='B/wall/west/west', line=-1.5)
        self.assertEqual([box['center'][0] for box in after['rooms']['Oeste']['boxes']], [-1.1, -.75, 2])

    def test_shrinking_pushes_inside_what_would_stay_out(self):
        boxes = run(plan(), id='B/wall/west/east/east', line=2)['rooms']['Oeste']['boxes']
        self.assertAlmostEqual(boxes[2]['center'][0] + .3, 2 - .08)
        self.assertEqual(boxes[0]['center'][0], .4)

    def test_loose_wall_returns_to_the_room_edge(self):
        data = plan()
        construction.replace(data, construction.edit(construction.design(data), house.build(data, 'B').building,
                             dict(op='move', id='B/wall/west/west', a=[-1, 0], b=[-1, 5])))
        self.assertIn('wall/west/west', data['walls'])
        after = run(data, id='B/wall/west/west', line=-1)
        self.assertNotIn('walls', after)
        self.assertEqual(rects(after)['west'], [-1, 0, 4, 5])

    def test_impossible_sizes_are_refused(self):
        for action in (dict(id='B/wall/west/west', line=3.8), dict(id='B/wall/west/west', line=float('nan')),
                       dict(id='B/wall/west/west', line=-20), dict(id='B/room/west', line=1), dict(id='B/none', line=1)):
            with self.subTest(action), self.assertRaises(Invalid):
                run(plan(), **action)

    def test_fitting_left_outside_the_wall_is_refused(self):
        data = plan()
        data['rooms']['Oeste']['north'] = dict(outlet=.5)
        with self.assertRaisesRegex(Invalid, 'vão fora da parede'):
            run(data, id='B/wall/west/west', line=1)

    def test_pillar_and_beam_can_be_moved(self):
        data = plan()
        for action in (dict(op='pillar', floor=0, a=[2, 2], b=[2, 2], core='wood'),):
            construction.replace(data, construction.edit(construction.design(data), house.build(data, 'B').building, action))
        pillar = next(iter(data['members']))
        layout = construction.edit(construction.design(data), house.build(data, 'B').building,
                                   dict(op='move', id=f'B/{pillar}', a=[3, 2], b=[3, 2]))
        self.assertEqual(layout['members'][pillar], dict(data['members'][pillar], a=[3, 2], b=[3, 2]))


class FurnitureTests(unittest.TestCase):
    """A casa do projeto: a parede oeste da Sala, da ocorrência à gravação."""
    WALL = 'A/wall/sala/west'

    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / 'plan.json'
        data = house.read_json(Path(house.__file__).with_name('plan.json'))
        # GLB locais só existem na pasta da cena: sem imports, instâncias e aparelhos que dependem deles.
        data['studio'].update(imports={}, instances={}, devices={})
        self.path.write_text(json.dumps(data))
        self.doc = editing.Document(self.path)

    def moved(self, line, wall=WALL):
        import studio
        building = self.doc.buildings['A']
        before = construction.design(self.doc.data)
        after = construction.edit(before, building, dict(op='stretch', id=wall, line=line))
        d = deepcopy(studio.contents(self.doc.data))
        return after, stretch.furnish(building, before, after, d), d

    def test_only_what_touches_the_wall_moves(self):
        _, moved, d = self.moved(-3.49)
        entities = self.doc.buildings['A'].entities
        delta = {key.rpartition('/')[2]: round(entities[key].components['position'][0]-p[0], 6) for key, p in moved.items()}
        self.assertTrue(delta)
        self.assertEqual(set(delta.values()), {1.})
        self.assertNotIn('sofa', delta)
        self.assertNotIn('kilim', delta)
        self.assertEqual(d['npcs'], self.doc.data['studio']['npcs'])

    def test_fridge_sound_follows_the_kitchen_counter(self):
        after, _, d = self.moved(-3.49, 'A/wall/cozinha/west')
        self.assertEqual(d['sounds']['A/sound/geladeira']['position'][0], -3.)
        boxes = zip(self.doc.data['rooms']['Cozinha']['boxes'], after['rooms']['Cozinha']['boxes'])
        shifts = {round(b['center'][0]-a['center'][0], 6) for a, b in boxes}
        self.assertEqual(shifts, {0, -1})

    def test_saved_stretch_undoes_to_the_same_values(self):
        import studio
        original = deepcopy(self.doc.data)
        after, moved, d = self.moved(-3.49)
        report = self.doc.preview([dict(id=k, after=dict(position=p)) for k, p in moved.items()],
                                  studio=d, token=studio.revision(self.doc), layout=dict(house='A', design=after))
        self.doc.publish('apply', json.loads(json.dumps(report)))
        saved = editing.Document(self.path)
        self.assertEqual(saved.data['rooms']['Sala']['rect'][0], -3.49)
        saved.publish('undo')
        self.assertEqual(editing.Document(self.path).data, original)


if __name__ == '__main__':
    unittest.main()
