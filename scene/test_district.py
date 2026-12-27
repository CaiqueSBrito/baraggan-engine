"""Bairro editado pelo mapa: mover, criar, duplicar, remover, limites e histórico."""
from copy import deepcopy
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import architecture
import construction
import district
import editing
import house
import neighborhood
import project
import stage
import streets
import studio

LAMP = 'A/light/varanda'


class DistrictTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / 'district.json'
        self.path.write_bytes(project.DISTRICT.read_bytes())
        self.path.with_name('plan.json').write_bytes(project.PLAN.read_bytes())
        self.path.with_name('imports').symlink_to(project.SCENES / 'imports', target_is_directory=True)
        self.doc = editing.Document(self.path, neighborhood=True)

    def test_new_district_opens_with_one_house_and_never_overwrites(self):
        path = self.path.with_name('novo.json')
        path.with_name('plan.json').unlink()
        district.start(path)
        doc = editing.Document(path, neighborhood=True)
        self.assertEqual(list(doc.buildings), ['A', 'R1'])
        self.assertEqual(doc.buildings['A'].entities['A'].components['classification'], 'playable')
        written = path.read_bytes()
        with self.assertRaisesRegex(ValueError, 'já existe'):
            district.start(path)
        self.assertEqual(path.read_bytes(), written)

    def commit(self, buildings=None, content=None):
        proposal = self.doc.preview([], studio=content or studio.contents(self.doc.data),
                                    token=studio.revision(self.doc), buildings=buildings)
        self.doc.publish('apply', proposal)
        self.doc = editing.Document(self.path, neighborhood=True)

    def edit(self, **action):
        self.commit(*district.edit(self.doc.data['buildings'], studio.contents(self.doc.data), action, folder=self.path.parent))

    def undo(self):
        self.doc.publish('undo')
        self.doc = editing.Document(self.path, neighborhood=True)

    def row(self, identifier):
        return next(row for row in house.read_json(self.path)['buildings'] if row['id'] == identifier)

    def furnish(self):
        """Dá conteúdo próprio à casa A: luz, distâncias e ajuste de fábrica."""
        content = studio.contents(self.doc.data)
        content.setdefault('lights', {})[LAMP] = dict(name='Varanda', position=[1, 2.2, 3], color=[1, .8, .6], power=1.0,
                                                      range=5.0, radius=.1)
        content.setdefault('finishes', {})['A'] = dict(distances=dict(facade=60, detail=.5),
                                                       lights={LAMP: dict(power=2.0)})
        self.commit(content=content)

    def test_every_operation_undoes_to_the_same_bytes(self):
        for action in (dict(op='place', id='C', position=[49.25, 6]),
                       dict(op='place', id='C', position=[48, 6], size=[9.5, 6, 14]),
                       dict(op='place', id='B', position=[25, 0]),
                       dict(op='create', position=[96, 6], size=[10, 6, 12]),
                       dict(op='duplicate', id='C', position=[96, 6]),
                       dict(op='duplicate', id='A', position=[-24, 0]),
                       dict(op='remove', id='H'), dict(op='remove', id='D'), dict(op='remove', id='B')):
            with self.subTest(action):
                before = self.path.read_bytes()
                self.edit(**action)
                self.assertNotEqual(self.path.read_bytes(), before)
                self.undo()
                self.assertEqual(self.path.read_bytes(), before)

    def test_new_lot_keeps_the_other_lines(self):
        before = self.path.read_text(encoding='utf-8').splitlines()
        self.edit(op='create', position=[96, 6], size=[10, 6, 12])
        after = self.path.read_text(encoding='utf-8').splitlines()
        self.assertEqual(self.row('I'), dict(id='I', classification='scenery', position=[96, 0, 6], size=[10, 6, 12],
                                             kind='casa'))
        self.assertLessEqual(len(set(before)-set(after)), 1)  # Só a vírgula do antigo último lote.

    def test_duplicated_house_owns_a_copy_of_the_content(self):
        self.furnish()
        original = studio.contents(self.doc.data)
        self.edit(op='duplicate', id='A', position=[-24, 0])
        content = studio.contents(self.doc.data)
        copy = LAMP.replace('A/', 'I/')
        self.assertEqual(content['lights'][copy], original['lights'][LAMP])
        self.assertEqual(content['finishes']['I'], dict(distances=dict(facade=60, detail=.5), lights={copy: dict(power=2.0)}))
        self.assertEqual(content['finishes']['A'], original['finishes']['A'])
        self.assertEqual(self.row('I')['plan'], self.row('A')['plan'])

    def test_removed_house_takes_its_content_and_undo_restores_it(self):
        self.furnish()
        before = self.path.read_bytes()
        self.edit(op='remove', id='A')
        content = studio.contents(self.doc.data)
        self.assertNotIn('A/', str(content))
        self.assertNotIn('lights', content)
        self.undo()
        self.assertEqual(self.path.read_bytes(), before)

    def test_new_house_starts_empty_and_every_room_can_be_redrawn(self):
        before = self.path.read_bytes()
        self.edit(op='house', position=[-24, 0])
        items = self.doc.buildings['I'].entities.values()
        self.assertEqual(sum(e.kind == 'room' for e in items), 2)
        self.assertFalse([e.id for e in items if e.kind in ('asset', 'light')])
        self.assertEqual(sum(e.kind == 'door' for e in items), 2)

        def draw(**action):
            data, _ = construction.source(self.doc, 'I')
            layout = construction.edit(construction.design(data), self.doc.buildings['I'], action)
            changed = deepcopy(self.doc.data)
            construction.stage(self.doc, changed, 'I', layout)
            self.doc = self.doc._candidate(changed)

        draw(op='remove', id='I/room/fundos')
        draw(op='room', name='Quarto', floor=0, rect=[-2.49, 6.05, 2.5, 13.25])
        draw(op='room', name='Cozinha', floor=0, rect=[2.5, 6.05, 7.49, 13.25])
        draw(op='remove', id='I/room/frente')
        draw(op='room', name='Sala', floor=0, rect=[-2.49, -.73, 7.49, 6.05])
        self.assertEqual([e.components['name'] for e in self.doc.buildings['I'].entities.values() if e.kind == 'room'],
                         ['Quarto', 'Cozinha', 'Sala'])
        self.doc = editing.Document(self.path, neighborhood=True)
        self.undo()
        self.assertEqual(self.path.read_bytes(), before)

    def test_engine_table_lists_doors_in_the_order_of_the_package_bodies(self):
        content = studio.contents(self.doc.data)
        content.pop('finishes', None)  # O índice abaixo não tem as camadas do atlas.
        entities = studio.validate(self.doc, content)
        piece = next(name for name, item in entities.items() if name.startswith('B/room/') and item['kind'] == 'asset')
        index = dict(layers=[], lamps=[], objects=[dict(path=piece, batch=0, count=1, body=20, bodies=2)],
                     sound=dict(bodies=[], floors=[], panes=[]))
        models = None
        for primary, first in (('A', 'A/'), ('B', 'B/'), (None, 'A/')):
            with self.subTest(primary=primary):
                # A mesma planta reunida que o preparo grava no pacote.
                combined = neighborhood._Neighborhood(self.doc, [], primary).compose([], lambda material: 0)
                leaves = list(architecture.leaves(combined.doors))
                data, _, models = neighborhood.table(self.doc, content, entities, index, primary, models)
                self.assertEqual({name[:2] for name in data['doors']}, {'A/', 'B/'})
                self.assertTrue(data['doors'][0].startswith(first))
                self.assertEqual(len(data['doors']), len(leaves))
                for name, (x, z, *_, low, _) in zip(data['doors'], leaves):
                    for value, body in zip(data['entities'][name]['position'], (x, low, z)):
                        self.assertAlmostEqual(value, body, delta=.1)
                self.assertEqual(data['entities'][piece]['bodies'], [20, 2])
                self.assertEqual(data['entities'][piece]['name'], Path(entities[piece]['resource']).stem)
        self.assertNotIn('name', entities[piece])

    def test_creature_stays_in_its_house_whichever_house_is_played(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        (Path(temp.name) / 'fera.json').write_text('{"publicada": true}', encoding='utf-8')
        content = studio.contents(self.doc.data)
        content.pop('finishes', None)  # O índice abaixo não tem as camadas do atlas.
        written = dict(especie='fera', posicao=[1., 0., 2.], direcao=0.)
        content['npcs'] = {'B/npc/npc-001': dict(name='Alguém', position=[1, 0, 1], yaw=0, categories=[])}
        content['creatures'] = {
            'criatura-1': dict(written, casa='B', hospedeiro='npc-001', territorio=dict(centro=[3., 0., 4.], raio=5.),
                               memoria=[dict(sentido='visao', posicao=[5., 0., 6.])]),
            'criatura-2': dict(written, casa='A'), 'criatura-3': dict(written)}
        entities = studio.validate(self.doc, content)
        index = dict(layers=[], lamps=[], objects=[], sound=dict(bodies=[], floors=[], panes=[]))
        lot = self.doc.buildings['B'].entities['B'].components['position']
        self.assertNotEqual(list(lot), [0, 0, 0])
        before = deepcopy(content)
        def there(point): return [p + o for p, o in zip(point, lot)]
        with mock.patch.object(project, 'CREATURES', Path(temp.name)):
            for primary in ('A', 'B', None):
                with self.subTest(primary=primary):
                    data = neighborhood.table(self.doc, content, entities, index, primary, ready=False)[0]
                    beast = data['creatures']['criatura-1']
                    self.assertEqual((beast['posicao'], beast['territorio']['centro'], beast['memoria'][0]['posicao']),
                                     (there([1, 0, 2]), there([3, 0, 4]), there([5, 0, 6])))
                    self.assertEqual(beast['hospedeiro'], 'B/npc/npc-001')
                    self.assertEqual([data['creatures'][name]['posicao'] for name in ('criatura-2', 'criatura-3')],
                                     [[1, 0, 2]]*2)
                    self.assertEqual(data['species'], {'fera': {'publicada': True}})
            # A casa isolada leva as dela e as do mundo, nas coordenadas da casa.
            alone = stage.prepare(self.doc, content, 'B', entities, index, ready=False)[0]['creatures']
            self.assertEqual({name: item['posicao'] for name, item in alone.items()},
                             {'criatura-1': [1, 0, 2], 'criatura-3': [1-lot[0], -lot[1], 2-lot[2]]})
        self.assertEqual(content, before)

    def test_start_belongs_to_its_house(self):
        content = studio.contents(self.doc.data)
        content.pop('finishes', None)
        content['start'] = {'B': dict(position=[1., 0., 2.], yaw=90.)}
        entities = studio.validate(self.doc, content)
        index = dict(layers=[], lamps=[], objects=[], sound=dict(bodies=[], floors=[], panes=[]))
        lot = self.doc.buildings['B'].entities['B'].components['position']
        there = dict(position=[1+lot[0], lot[1], 2+lot[2]], yaw=90.)
        for primary, expected in (('A', None), ('B', there), (None, None)):
            with self.subTest(primary=primary):
                data = neighborhood.table(self.doc, content, entities, index, primary, ready=False)[0]
                self.assertEqual(data.get('start'), expected)
        self.assertEqual(stage.prepare(self.doc, content, 'B', entities, index, ready=False)[0]['start'], content['start']['B'])
        for wrong in ({'Z': dict(position=[0, 0, 0], yaw=0)}, {'B': dict(position=[0, 0], yaw=0)}, {'B': dict(position=[0, 0, 0])}):
            with self.subTest(wrong=wrong), self.assertRaises(ValueError):
                studio.validate(self.doc, dict(content, start=wrong))

    def test_creature_follows_its_house_when_copied_removed_and_undone(self):
        beast = dict(especie='fera', posicao=[1., 0., 2.], direcao=0., casa='B')
        # Cópia profunda: `contents` divide os vínculos com o documento, e a revisão não pode mudar em memória.
        content = deepcopy(studio.contents(self.doc.data))
        content['creatures'] = {'criatura-1': beast, 'criatura-2': dict(beast, casa='A')}
        content['rules'] = content['rules'] | {'B/regra/prende': dict(name='Prende', auto=True)}
        content['graphs']['prende'] = dict(
            formato=2, parameters={'fera': 'alvo'}, variables={},
            nodes=[dict(id='inicio', type='evento.inicio', values={}),
                   dict(id='prender', type='criatura.prender', values=dict(criatura='fera', segundos=2))],
            edges=[['inicio.saida', 'prender.entrada']])
        content['bindings']['B/regra/prende'] = dict(graph='prende', refs={'fera': 'criatura/criatura-1'})
        self.commit(content=content)
        before = self.path.read_bytes()
        self.edit(op='duplicate', id='B', position=[-24, 0])
        copied = studio.contents(self.doc.data)
        self.assertEqual(copied['creatures'], content['creatures'] | {'criatura-3': dict(beast, casa='I')})
        self.assertEqual(copied['bindings']['I/regra/prende']['refs'], {'fera': 'criatura/criatura-3'})
        self.assertEqual(copied['bindings']['B/regra/prende']['refs'], {'fera': 'criatura/criatura-1'})
        self.undo()
        self.assertEqual(self.path.read_bytes(), before)
        self.edit(op='remove', id='B')
        self.assertEqual(list(studio.contents(self.doc.data)['creatures']), ['criatura-2'])
        self.undo()
        self.assertEqual(self.path.read_bytes(), before)

    def test_refusals_leave_the_file_alone(self):
        self.edit(op='remove', id='B')
        before = self.path.read_bytes()
        for action in (dict(op='place', id='C', position=[0, 6]),
                       dict(op='place', id='G', position=[48, -9]),  # Sobre a pista.
                       dict(op='duplicate', id='A', position=[-12, 0]),  # Terreno sobre o de A.
                       dict(op='place', id='A', position=[0, -12]),  # Leva a rua até o cenário do outro lado.
                       dict(op='place', id='C', position=[48, float('nan')]),
                       dict(op='place', id='A', position=[0, 0], size=[1, 1, 1]),
                       dict(op='create', position=[96, 6], size=[10, 0, 12]),
                       dict(op='remove', id='Z')):
            with self.subTest(action):
                with self.assertRaises(ValueError):
                    self.edit(**action)
                self.assertEqual(self.path.read_bytes(), before)

    def test_district_may_lose_every_house_but_not_the_last_lot(self):
        for name in (*'ABCDEFG', 'R1'):
            self.edit(op='remove', id=name)
        self.assertEqual(district.homes(self.doc.buildings), [])
        before = self.path.read_bytes()
        with self.assertRaisesRegex(ValueError, 'último lote'):
            self.edit(op='remove', id='H')
        self.assertEqual(self.path.read_bytes(), before)

    def test_copy_shares_nothing_with_the_original(self):
        coffee = 'room/sala/asset/coffee'
        rows = house.read_json(self.path)['buildings']
        rows[0]['overrides'] = {coffee: dict(yaw=23)}
        rows, _ = district.edit(rows, studio.contents({}), dict(op='duplicate', id='A', position=[-24, 0]))
        rows[-1]['overrides'][coffee]['yaw'] = 90
        self.assertEqual(rows[0]['overrides'], {coffee: dict(yaw=23)})

    def test_package_limits_are_refused_while_editing(self):
        with (mock.patch.object(neighborhood, 'MAX_DOORS', 11),
              self.assertRaisesRegex(ValueError, 'portas articuladas; o máximo do pacote é 11')):
            for x in (-24, -48, -72, -96):
                self.edit(op='duplicate', id='A', position=[x, 0])

    def test_map_describes_lots_and_road(self):
        sheet = neighborhood.sheet(self.doc)
        lots = {row['id']: row for row in sheet['lots']}
        self.assertEqual(lots['C']['rect'], (43, -1, 53, 13))
        self.assertEqual([key for key, row in lots.items() if row['type'] == 'playable'], ['A', 'B'])
        self.assertTrue(lots['A']['rooms'])
        road, = sheet['roads']
        self.assertEqual(road['id'], 'R1')
        for polygon in road['road']:
            self.assertGreaterEqual(len(polygon), 3)
            self.assertTrue(all(len(p) == 2 for p in polygon))
        self.assertLess(max(z for polygon in road['road'] for _, z in polygon), lots['A']['rect'][1])
        self.assertIn('medians', road)
        strip = lots['R1']
        self.assertGreaterEqual(len(strip['path']), 2)
        self.assertGreaterEqual(len(strip['line']), 2)
        self.assertEqual(strip['width'], 6)  # size [112, 0, 6] no arquivo
        self.assertEqual(set(sheet['options']['street']['defaults']), {'', *streets.KINDS})

    def test_distances_are_optional_and_bounded(self):
        content = studio.contents(self.doc.data)
        self.assertNotIn('distances', str(content))
        for values, accepted in ((dict(facade=80, detail=2), True), (dict(facade=80), True), (dict(facade=7), False),
                                 (dict(detail=9), False), (dict(shadow=1), False)):
            with self.subTest(values):
                content.setdefault('finishes', {})['A'] = dict(distances=values)
                if accepted:
                    studio.validate(self.doc, content)
                else:
                    with self.assertRaises(ValueError):
                        studio.validate(self.doc, content)

    def test_slip_is_a_number_from_zero_to_one_in_materials_and_decals(self):
        decal = dict(position=[1, 0, 2], normal=[0, 1, 0], radius=.3, color=[.2, .1, .1], opacity=.8)
        content = studio.contents(self.doc.data)
        content.setdefault('finishes', {}).setdefault('A', {})['decals'] = [decal]
        studio.validate(self.doc, content)  # Decalque antigo, sem slip, continua válido.
        places = {'materials': lambda slip: dict(materials={'procedural: parquet': dict(slip=slip)}),
                  'decals': lambda slip: dict(decals=[decal | dict(slip=slip)])}
        for place, make in places.items():
            for slip in (0, .5, 1):
                with self.subTest(place=place, slip=slip):
                    content['finishes']['A'] = make(slip)
                    studio.validate(self.doc, content)
            for slip in (-.01, 1.01, True, 'escorrega'):
                with self.subTest(place=place, slip=slip):
                    content['finishes']['A'] = make(slip)
                    with self.assertRaises(ValueError):
                        studio.validate(self.doc, content)

    def test_street_operations_undo_to_the_same_bytes(self):
        start = self.path.read_bytes()
        self.edit(op='street', path=[[200, -60], [251.962, -30]])
        self.assertNotEqual(self.path.read_bytes(), start)
        self.undo()
        self.assertEqual(self.path.read_bytes(), start)
        self.edit(op='street', path=[[200, -60], [251.962, -30]])
        for action in (dict(op='path', id='R2', path=[[200, -60], [230, -40]]),
                       dict(op='fields', id='R2', fields=dict(kind='residencial')),
                       dict(op='fields', id='R2', fields=dict(width=9)),
                       dict(op='place', id='R2', position=[230, -90]),
                       dict(op='remove', id='R2')):
            with self.subTest(action):
                before = self.path.read_bytes()
                self.edit(**action)
                self.assertNotEqual(self.path.read_bytes(), before)
                self.undo()
                self.assertEqual(self.path.read_bytes(), before)

    def test_old_street_retraced_undoes_to_the_same_bytes(self):
        before = self.path.read_bytes()
        old = self.row('R1')['size']
        self.edit(op='path', id='R1', path=[[0, -11.8], [60, -11.8]])
        row = self.row('R1')
        self.assertEqual(row['path'], [[-30, 0], [30, 0]])
        self.assertNotIn('size', row)
        self.assertEqual(row.get('width', streets.defaults(row.get('kind', ''))['width']), min(old[0], old[2]))
        self.undo()
        self.assertEqual(self.path.read_bytes(), before)

    def test_turned_lot_on_the_sidewalk_is_refused_and_beside_it_is_accepted(self):
        # Rua a 30 graus: o lote de frente para ela fica do lado +n (normal à rua).
        self.edit(op='street', path=[[200, -60], [251.962, -30]])
        self.edit(op='create', position=[220.581, -35.647], size=[8, 4, 8])
        self.edit(op='fields', id='I', fields=dict(angle=30))
        self.assertEqual(neighborhood.Outdoors(self.doc).sites['I'].turn, 0)
        before = self.path.read_bytes()
        with self.assertRaisesRegex(ValueError, 'construção sobre a rua R2'):
            self.edit(op='place', id='I', position=[224.031, -41.623])
        self.assertEqual(self.path.read_bytes(), before)

    def test_copied_house_takes_the_slip_and_undo_brings_the_bytes_back(self):
        content = studio.contents(self.doc.data)
        content.setdefault('finishes', {}).setdefault('A', {})['decals'] = [
            dict(position=[1, 0, 2], normal=[0, 1, 0], radius=.3, color=[.2, .1, .1], opacity=.8, slip=.8)]
        self.commit(content=content)
        before = self.path.read_bytes()
        self.edit(op='duplicate', id='A', position=[-24, 0])
        decal, = studio.contents(self.doc.data)['finishes']['I']['decals']
        self.assertEqual(decal['slip'], .8)
        self.undo()
        self.assertEqual(self.path.read_bytes(), before)

    def test_street_at_thirty_degrees_with_a_bend_undoes_each_step(self):
        bend = [[200, -60], [225.981, -45], [245, -45]]
        start = self.path.read_bytes()
        self.edit(op='street', path=bend)
        row = self.row('R2')
        self.assertEqual(row['position'], [222.5, 0, -52.5])
        self.assertEqual(row['path'], [[-22.5, -7.5], [3.481, 7.5], [22.5, 7.5]])
        self.undo()
        self.assertEqual(self.path.read_bytes(), start)
        self.edit(op='street', path=bend)
        for action in (dict(op='path', id='R2', path=[[200, -60], [226, -45], [250, -45]]),
                       dict(op='fields', id='R2', fields=dict(kind='residencial')),
                       dict(op='fields', id='R2', fields=dict(width=9)),
                       dict(op='place', id='R2', position=[230, -90]),
                       dict(op='remove', id='R2')):
            with self.subTest(action):
                before = self.path.read_bytes()
                self.edit(**action)
                self.assertNotEqual(self.path.read_bytes(), before)
                self.undo()
                self.assertEqual(self.path.read_bytes(), before)

    def test_street_fields_equal_to_the_type_default_are_not_written(self):
        self.edit(op='street', path=[[200, -60], [225.981, -45], [245, -45]], kind='residencial', width=9)
        self.assertEqual(self.row('R2')['width'], 9)
        self.edit(op='fields', id='R2', fields=dict(width=streets.defaults('residencial')['width']))
        self.assertNotIn('width', self.row('R2'))
        self.edit(op='fields', id='R2', fields=dict(kind=''))
        self.assertNotIn('kind', self.row('R2'))

    def test_bad_streets_and_lots_are_refused_without_touching_the_file(self):
        self.edit(op='create', position=[96, 6], size=[10, 6, 12])
        before = self.path.read_bytes()
        straight = [[200, -60], [251.962, -30]]
        for action in (dict(op='street', path=[[200, -60], [220, -60], [220, -40], [200, -60]]),
                       dict(op='street', path=straight, width=1),
                       dict(op='street', path=straight, width=40),
                       dict(op='street', path=straight, kind='rodovia'),
                       dict(op='fields', id='I', fields=dict(angle=60))):
            with self.subTest(action):
                with self.assertRaises(ValueError):
                    self.edit(**action)
                self.assertEqual(self.path.read_bytes(), before)

    def test_turned_lot_on_the_sidewalk_is_refused_and_beside_it_is_accepted(self):
        # A rua vai de (200, -60) a (251.962, -30): a 30 graus, com o centro em (225.981, -45).
        self.edit(op='street', path=[[200, -60], [251.962, -30]])
        self.edit(op='create', position=[96, 6], size=[10, 6, 14])
        self.edit(op='fields', id='I', fields=dict(angle=30))
        before = self.path.read_bytes()
        with self.assertRaises(ValueError):
            self.edit(op='place', id='I', position=[225.981, -45])
        self.assertEqual(self.path.read_bytes(), before)
        # Vinte metros para o lado, perpendicular ao traçado: fora da pista e da calçada.
        self.edit(op='place', id='I', position=[215.981, -27.68])
        self.assertIsNotNone(neighborhood.Outdoors(self.doc).sites['I'].yard)


if __name__ == '__main__':
    unittest.main()
