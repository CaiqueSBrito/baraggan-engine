"""BAR CLI de território: limite de célula, área livre, quadra, redimensionamento, água sob via e mapa de alturas."""
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest

import bar_cli
import bar_tx
import district
import editing
import terrain_profile
from structure import Invalid

DISPATCH = bar_cli._dispatch(bar_cli._registry())


def box(path):
    """GLB mínimo de um cubo de 1 m apoiado em y=0."""
    corners = [(x, y, z) for x in (-.5, .5) for y in (0., 1.) for z in (-.5, .5)]
    faces = ((0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3))
    index = [face[i] for face in faces for i in (0, 1, 2, 0, 2, 3)]
    points = b''.join(struct.pack('<3f', *p) for p in corners)
    blob = points + struct.pack(f'<{len(index)}H', *index)
    blob += bytes(-len(blob) % 4)
    head = json.dumps(dict(
        asset=dict(version='2.0'), scene=0, scenes=[dict(nodes=[0])], nodes=[dict(mesh=0)],
        meshes=[dict(primitives=[dict(attributes=dict(POSITION=0), indices=1)])], buffers=[dict(byteLength=len(blob))],
        bufferViews=[dict(buffer=0, byteOffset=0, byteLength=len(points)),
                     dict(buffer=0, byteOffset=len(points), byteLength=2*len(index))],
        accessors=[dict(bufferView=0, componentType=5126, count=8, type='VEC3', min=[-.5, 0, -.5], max=[.5, 1, .5]),
                   dict(bufferView=1, componentType=5123, count=len(index), type='SCALAR')])).encode()
    head += b' ' * (-len(head) % 4)
    path.write_bytes(struct.pack('<4sII', b'glTF', 2, 28 + len(head) + len(blob)) + struct.pack('<I4s', len(head), b'JSON')
                     + head + struct.pack('<I4s', len(blob), b'BIN\0') + blob)


class TerritoryTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        self.path = self.folder / 'district.json'
        district.start(self.path, empty=True)

    def doc(self):
        return editing.Document(self.path, neighborhood=True)

    def bar(self, command, /, **params):
        return DISPATCH(self.doc(), command, params)

    def world(self, size='384x384', spawn=(0, -40)):
        self.bar('world create', size=size, spawn=list(spawn))

    def refused(self, pattern, command, /, **params):
        before = self.path.read_bytes()
        with self.assertRaisesRegex(ValueError, pattern):
            self.bar(command, **params)
        self.assertEqual(self.path.read_bytes(), before)

    def test_follow_samples_the_cell_limit_on_shifted_grids(self):
        for origin, spacing, x in (([-192, -192], 1, 13.999999999999986), ([-192.3, -7.7], .3, -192.3 + 687*.3 - 1e-14)):
            world = dict(grid=dict(origin=origin, size=[1200*spacing, 1200*spacing], spacing=spacing, region=32),
                         material='grounds_earth', base=dict(kind='flat', height=2), layers=[])
            world.update(format=1, id='mundo', enabled=True, spawn=[origin[0] + 1, origin[1] + 1])
            self.assertAlmostEqual(terrain_profile.sample_base(world, x, origin[1] + 100*spacing), 2)
            with self.assertRaisesRegex(Invalid, 'fora da grade'):
                terrain_profile.sample_base(world, origin[0] - .01, origin[1] + 1)

    def test_every_road_command_follows_a_straight_line_across_the_cell_limit(self):
        self.world()
        path = [[-100, 60], [100, 60]]
        self.assertEqual(self.bar('road street', path=path)['road']['id'], 'R1')  # auto prefere follow
        self.bar('road spline', path=[[-100, 100], [100, 100]], segments=1)
        self.bar('road connect', **{'from': '-100,140', 'to': '100,140'})
        self.bar('road path', id='R1', path=[[-100, 20], [100, 20]], mode='follow')
        self.bar('road profile', ids='R1', mode='none')
        self.assertEqual(self.bar('road profile', ids='R1', mode='follow')['roads'][0]['profile']['mode'], 'follow')

    def test_find_free_avoids_what_inspect_collision_reports(self):
        self.world('128x128', (0, -20))
        self.bar('district lot', at=[-40, -40])
        box(self.folder / 'caixa.glb')
        bar_tx.run(self.doc(), [dict(content=[
            dict(op='import', name='caixa', source=str(self.folder / 'caixa.glb'), category='Prova'),
            dict(op='place', house='A', name='caixa', position=[62, 0, 62])])], {}, DISPATCH)
        spot = [18, 18, 27, 27]
        hit = self.bar('inspect collision', rect=spot)
        self.assertTrue(hit['collides'], hit)
        free = self.bar('find free', size='6x6', rect=[18, 18, 40, 40], step=1, count=50, clearance=1)['free']
        self.assertTrue(free)
        for place in (item['rect'] for item in free):
            x0, z0, x1, z1 = place
            grown = self.bar('inspect collision', rect=[x0 - 1, z0 - 1, x1 + 1, z1 + 1])
            self.assertFalse(grown['collides'], (place, grown['items']))

    def test_block_puts_every_gate_on_a_street_and_repeats_for_the_seed(self):
        self.world('768x768')
        options = dict(prefix='Q', at=[0, 150], spacing='44x52', columns=2, rows=3, seed=3)
        first = self.bar('district block', preview=True, **options)
        self.assertEqual(first['without_street'], [])
        self.assertEqual(self.bar('district block', preview=True, **options)['after'], first['after'])
        self.bar('district block', **options)
        gates = self.bar('building access')['gates']
        self.assertEqual(len(gates), 6)
        self.assertTrue(all(row['street'] and not row['blocked'] for row in gates), gates)
        tight = dict(prefix='T', at=[0, -200], spacing='52.62x50.62', columns=1, rows=2, seed=9, width=20)
        self.assertEqual(self.bar('district block', preview=True, **tight)['without_street'], [])
        self.refused('não cabe entre ruas', 'district block', **tight | dict(spacing='52x50'))
        self.refused('parede inexistente', 'building access', house='QC0x0', wall='wall/nada')

    def test_confirmed_resize_crops_relief_and_undo_brings_it_back(self):
        self.world('64x64', (-20, -20))
        self.bar('terrain raise', at=[16, 16], radius=4, amount=2)
        self.bar('terrain raise', at=[-16, -16], radius=4, amount=1)
        bar_tx.run(self.doc(), [dict(world=dict(op='mask-paint', layer='acabamento', value=0, gesture=dict(
            path=[[16, 16]], radius=4, strength=1, softness=0)))], {}, DISPATCH)
        before = self.path.read_bytes()
        self.refused('confirm-loss', 'world resize', size='32x32')
        self.bar('world resize', size='32x32', confirm_loss=True)
        cropped = self.doc().world
        layers = {layer['id']: layer for layer in self.doc().world['layers']}
        self.assertTrue(layers['escultura']['delta'])
        self.assertTrue(all(int(n) <= 32 for cell in layers['escultura']['delta'] for n in cell.split(',')))
        self.assertNotIn('mask', layers['acabamento'])
        self.bar('undo')
        self.assertEqual(self.path.read_bytes(), before)
        self.bar('redo')
        self.assertEqual(self.doc().world, cropped)
        self.bar('undo')
        self.refused('spawn', 'world resize', size='8x8', confirm_loss=True)

    def test_water_under_a_road_is_reported_and_obeys_area_rules(self):
        self.world('128x128', (0, -40))
        self.bar('road street', path=[[-40, 0], [40, 0]], mode='none')
        river = dict(id='riacho', path=[[0, -30], [0, 30]], levels=[-.2, -.4])
        preview = self.bar('water river', preview=True, **river)
        self.assertIn('a via R1 cruza a água em (0.00, 0.00)', preview['warnings'][0])
        self.assertIn('riacho: a via R1', ' '.join(preview['resultados'][0]['world_summary']['warnings']))
        self.bar('water river', **river)
        crossing = self.bar('road street', preview=True, path=[[-40, 15], [40, 15]])
        self.assertIn('riacho', crossing['warnings'][0])
        self.assertEqual(self.bar('water river', preview=True, id='longe', path=[[30, 20], [30, 40]],
                                  levels=[-.2, -.4])['warnings'], [])
        followed = self.bar('road profile', preview=True, ids='R1', mode='follow')
        self.assertIn('declive ali', followed['warnings'][0])
        lake = self.bar('water lake', preview=True, id='lago', at=[25, 0], radius=4)
        self.assertIn('lago: a via R1', lake['warnings'][0])
        self.bar('constraint set', name='margem', rect=[20, 30, 28, 40], forbidden=True, clearance=1)
        self.refused('área proibida margem', 'water river', id='outro', path=[[32, 20], [32, 50]], levels=[-.2, -.4])
        self.bar('constraint set', name='suave', rect=[-50, 20, -30, 40], slope_max=10)
        self.refused('declive acima de 10', 'water lake', id='poco', at=[-40, 30], radius=5, depth=4, blend=1)

    def test_heightmap_leaves_and_comes_back_through_the_same_proposal(self):
        self.world('32x32', (-10, -10))
        self.bar('terrain raise', at=[4, 4], radius=6, amount=2)
        spec = dict(width=33, height=33, orientation='+z', format='f32le', scale=1, range=[-10, 10])
        output = self.folder / 'alturas.bin'
        self.bar('terrain export', output=str(output), spec=spec, preview=True)
        with self.assertRaisesRegex(ValueError, 'dentro de uma receita'):
            bar_tx.run(self.doc(), [dict(cmd='terrain export', output=str(output), spec=spec)], {}, DISPATCH)
        self.assertFalse(output.exists())
        self.bar('terrain export', output=str(output), spec=spec)
        self.bar('undo')
        self.bar('terrain import', input=str(output), spec=spec)
        world = self.doc().world
        self.assertEqual(world['base']['kind'], 'import')
        again = self.folder / 'volta.bin'
        self.bar('terrain export', output=str(again), spec=spec)
        self.assertEqual(again.read_bytes(), output.read_bytes())
        self.refused('o spec pede', 'terrain import', input=str(self.path), spec=spec)


if __name__ == '__main__':
    unittest.main()
