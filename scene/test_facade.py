"""Cor externa da casa jogável: uma só na fachada inteira, sem tocar nos cômodos nem na estrutura."""
from copy import deepcopy
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from architecture import _SKIN
import district
import editing
import house
import project
from structure import bounds
import studio

ENGINE = Path(__file__).resolve().parents[1]


def _plan(facade, impacts=()):
    data = house.read_json(project.PLAN)
    return house.load(project.PLAN, data=dict(data, facade=facade, impacts=list(impacts)))


def _skin(box):
    return not box.get('wallCore') and abs(min(box['size']) - (_SKIN + .002)) < 1e-9


def _structure(plan):
    """Peças com os seus IDs, na ordem do arquivo, sem o revestimento."""
    return [(e.id, e.kind, [b for b in e.boxes if not _skin(b)]) for e in plan.building.entities.values()
            if not e.id.split('/')[1:2] == ['boundary']]


class FacadeTests(unittest.TestCase):
    def test_every_exterior_wall_shows_one_color_from_outside(self):
        plan = _plan('paint_ochre')
        walls = [e for e in plan.building.entities.values()
                 if e.kind == 'wall' and e.components.get('exterior')]
        self.assertTrue(walls)
        for wall in walls:
            cores = [b for b in wall.boxes if b.get('wallCore')]
            skins = [b for b in wall.boxes if _skin(b)]
            axis = min((0, 2), key=lambda i: cores[0]['size'][i])
            across = 2 - axis
            for core in cores:
                x, y = core['center'][across], core['center'][1]
                facing = [b for b in skins if bounds(b)[across][0] < x < bounds(b)[across][1]
                          and bounds(b)[1][0] < y < bounds(b)[1][1]]
                with self.subTest(wall.id):
                    self.assertEqual([b['material'] for b in facing], ['facade_paint_ochre'])
                    # Só uma face do núcleo é a de fora; o revestimento passa à frente dela.
                    low, high = bounds(core)[axis]
                    a, b = bounds(facing[0])[axis]
                    self.assertTrue(a < low - _SKIN/2 or b > high + _SKIN/2)

    def test_covered_faces_are_the_only_ones_left_out(self):
        for wall in _plan('sage').building.entities.values():
            if wall.kind != 'wall' or not wall.components.get('exterior'):
                continue
            cores = [b for b in wall.boxes if b.get('wallCore')]
            skins = [b for b in wall.boxes if _skin(b)]
            for core, skin in zip(cores, skins, strict=True):
                with self.subTest(wall.id):
                    axis, side = core['hidden']
                    outward = skin['center'][axis] - core['center'][axis]
                    self.assertGreater(outward * side, 0)
                    self.assertEqual(skin['hidden'], [axis, -side])

    def test_broken_wall_shows_every_face_of_its_pieces(self):
        wall = next(e for e in _plan('limewash').building.entities.values()
                    if e.kind == 'wall' and e.components.get('exterior'))
        a, b = wall.components['a'], wall.components['b']
        hit = dict(id=wall.id, x=(a[0]+b[0])/2, z=(a[1]+b[1])/2, height=.7, pd=5, radius=.4, side=1)
        whole = {(tuple(b['center']), tuple(b['size'])) for b in wall.boxes}
        broken = _plan('limewash', [hit]).building.entities[wall.id]
        pieces = [b for b in broken.boxes if (tuple(b['center']), tuple(b['size'])) not in whole]
        self.assertTrue(pieces)
        self.assertFalse(any('hidden' in b for b in pieces))

    def test_color_never_reaches_rooms_or_structure(self):
        self.assertEqual(_structure(_plan('paint_ochre')), _structure(_plan('paint_blue')))

    def test_saved_impact_opens_the_same_hole_with_any_color(self):
        wall = next(e for e in _plan('limewash').building.entities.values()
                    if e.kind == 'wall' and e.components.get('exterior'))
        a, b = wall.components['a'], wall.components['b']
        # Abaixo do peitoril a parede é maciça em qualquer trecho com janela.
        height = .7
        hit = dict(id=wall.id, x=(a[0]+b[0])/2, z=(a[1]+b[1])/2, height=height, pd=5, radius=.4, side=1)
        whole, one, other = _plan('paint_ochre'), _plan('paint_ochre', [hit]), _plan('paint_blue', [hit])
        self.assertNotEqual(_structure(one), _structure(whole))
        self.assertEqual(_structure(one), _structure(other))
        # O revestimento abre junto: nada tapa o rombo.
        point = hit['x'], 3*wall.components['floor'] + height, hit['z']
        along = 0 if a[1] == b[1] else 2
        covers = [box for box in one.building.entities[wall.id].boxes
                  if all(bounds(box)[i][0] < point[i] < bounds(box)[i][1] for i in (along, 1))]
        self.assertEqual(covers, [])


class FacadeEditing(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / 'district.json'
        self.path.write_bytes((ENGINE / 'tests' / 'district.json').read_bytes())
        self.path.with_name('plan.json').write_bytes(project.PLAN.read_bytes())
        self.doc = editing.Document(self.path, neighborhood=True)

    def edit(self, **fields):
        return district.edit(deepcopy(self.doc.data['buildings']), studio.contents(self.doc.data),
                             dict(op='fields', id='A', fields=fields), folder=self.path.parent)

    def test_color_is_the_only_field_of_a_playable_house(self):
        buildings, content = self.edit(color='paint_moss')
        proposal = self.doc.preview([], studio=content, token=studio.revision(self.doc), buildings=buildings)
        before = self.path.read_bytes()
        self.doc.publish('apply', proposal)
        doc = editing.Document(self.path, neighborhood=True)
        materials = {b['material'] for e in doc.buildings['A'].entities.values() for b in e.boxes if _skin(b)}
        self.assertEqual(materials, {'facade_paint_moss'})
        doc.publish('undo')
        self.assertEqual(self.path.read_bytes(), before)
        with self.assertRaisesRegex(ValueError, 'só tem o ajuste de cor'):
            self.edit(kind='casa')

    def test_unknown_color_is_refused(self):
        buildings, content = self.edit(color='roxo')
        with self.assertRaisesRegex(ValueError, 'valor desconhecido'):
            self.doc.preview([], studio=content, token=studio.revision(self.doc), buildings=buildings)


if __name__ == '__main__':
    unittest.main()
