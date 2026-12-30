"""Casas em setores: o preparo de um mundo aberto e a troca local de uma casa ou de um móvel."""
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import numpy as np

import atlas
import bake
import editing
import house_mesh
import neighborhood
import project
import regional
import sectors
import studio
import test_atlas
import vehicle
import vehicle_swap

LIBRARY = atlas.LIBRARY  # Gravação real do atlas; a luz e a compressão são isoladas.


def _light(*arguments):
    return np.zeros((4, 6, *arguments[12][::-1]), dtype='<u4')


def _blocks(cache, library, label, attr, pixels):
    return np.zeros(bake.texture_bytes(pixels.shape[1], pixels.shape[0]), dtype=np.uint8)


def _families(path):
    """{(x, z, domínio): lotes} de um arquivo SEC2."""
    data = path.read_bytes()
    _, count, _, _, total, _ = sectors.HEADER.unpack_from(data)
    at = sectors.HEADER.size
    keys = [sectors.FAMILY.unpack_from(data, at+i*sectors.FAMILY.size)[:3] for i in range(total)]
    at += total*sectors.FAMILY.size
    found, first = {}, at + count*sectors.CHUNK.size
    for i in range(count):
        record = sectors.CHUNK.unpack_from(data, at+i*sectors.CHUNK.size)
        end, batches = 0, 0
        while end < record[11]:
            end = sectors.BATCH.unpack_from(data, first)[6]
            first += sectors.BATCH.size
            batches += 1
        found[keys[record[8]]] = batches
    return found


class HouseMeshTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory(dir=bake.BUILD_DIR)
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        for target, value in (('prepare_light', _light), ('compress', _blocks), ('write_high_pages', lambda *a: None)):
            patch = mock.patch.object(bake, target, value)
            patch.start()
            self.addCleanup(patch.stop)

        main = json.loads(project.PLAN.read_text(encoding='utf-8'))
        asset = next(item for item in main['rooms']['Sala']['assets'] if not item.get('role'))
        self.plan = json.loads(project.EMPTY_PLAN.read_text(encoding='utf-8'))
        self.plan['rooms']['Frente']['assets'] = [dict(asset, id='movel', position=[0, 0, 2])]
        self.path = self.folder / 'bairro.json'
        self.path.write_text(json.dumps(dict(format=1, buildings=[
            dict(id=key, classification='playable', position=[x, 0, 0], plan=plan)
            for key, x, plan in (('A', 0, 'a.json'), ('B', 30, 'b.json'))])), encoding='utf-8')
        (self.folder / 'a.json').write_text(json.dumps(main), encoding='utf-8')
        self.write_plan()
        subprocess.run([sys.executable, Path(bake.__file__).with_name('bar_cli.py'), '--district', self.path,
                        'world', 'create', '--size', '96x96', '--spawn', '-30,-30'], check=True, capture_output=True)

    def write_plan(self):
        (self.folder / 'b.json').write_text(json.dumps(self.plan), encoding='utf-8')

    def document(self):
        return editing.Document(self.path, neighborhood=True)

    def prepare(self, primary='A'):
        site = neighborhood._Neighborhood(self.document(), [], primary)
        scene = bake.house.read_json(bake.SCENE_DIR / 'scene.json')
        house_mesh.lighting(scene, site.studio)
        output = self.folder / 'casa.vig'
        bake.bake(scene, site, LIBRARY, output, report_path=self.folder / 'report.json')
        return output, bake.house.read_json(output.with_suffix('.edit.json'))

    def test_houses_leave_the_package_and_change_one_at_a_time(self):
        output, index = self.prepare()
        with output.open('rb') as package:
            header = bake.HEADER.unpack(package.read(bake.HEADER.size))
            package.seek(vehicle_swap._CLUES_AND_STAIRS + header[33]*vehicle_swap._ZONE + header[25]*vehicle_swap._BODY, 1)
            batch = vehicle_swap._BATCH
            rows = list(batch.iter_unpack(package.read(header[26]*batch.size)))
        # Só a âncora é estática; a picape inteira acompanha o jogador fora da região de origem.
        self.assertEqual([row[6] for row in rows if row[7] < vehicle.RIG], [3])
        if index.get('driven'):
            self.assertIn(vehicle.RIG + vehicle.MAX_PARTS, {row[7] for row in rows})
        self.assertEqual(rows[-1][6], header[3])
        self.assertEqual((sorted(index['houses']), index['primary']), (['A', 'B'], 'A'))
        written = _families(output.with_suffix('.sectors'))
        second = index['houses']['B']
        house_key = (*second['key'], sectors.HOUSE)
        furniture, = (item for item in second['objects'] if item['path'].endswith('/movel'))
        furniture_name = '{},{}'.format(*furniture['family'])
        self.assertEqual(set(second['families']), {'{},{}'.format(*second['key']), furniture_name})
        for name in second['families']:
            self.assertIn((*map(int, name.split(',')), sectors.HOUSE), written)
        self.assertLess(max(entry[2] for entry in (*second['static'], *second['glazing'])), written[house_key])

        def build():
            return house_mesh.build(self.document(), 'B', 'A', index, lambda: None)

        # Sem mudança, os mesmos resumos: nada a trocar.
        record, chunks, field = build()
        self.assertEqual((record['families'], chunks, field), (second['families'], [], None))

        self.plan['rooms']['Frente']['assets'][0]['position'] = [1, 0, 2]
        self.write_plan()
        record, chunks, field = build()
        self.assertEqual([chunk.sector for chunk in chunks], [tuple(furniture['family'])])
        self.assertIsNone(field)
        house_name = '{},{}'.format(*record['key'])
        self.assertEqual(record['families'][house_name], second['families'][house_name])
        self.assertNotEqual(record['families'][furniture_name], second['families'][furniture_name])

        del self.plan['walls']['wall/frente/west']
        self.write_plan()
        record, chunks, field = build()
        self.assertIn(tuple(record['key']), [chunk.sector for chunk in chunks])
        self.assertEqual(field.shape[:2], (4, 6))
        self.assertEqual([door['slot'] for door in record['doors']], [door['slot'] for door in second['doors']])

        self.plan['rooms']['Frente']['assets'] = []
        self.write_plan()
        record, _, _ = build()
        self.assertNotIn(furniture_name, record['families'])

    def test_house_rebuilt_after_the_hour_keeps_the_sun_of_the_package(self):
        data = json.loads(self.path.read_text(encoding='utf-8'))
        data['studio'] = studio.contents(data)
        data['studio']['exterior'] = dict(atmosphere=dict(hour=8))
        self.path.write_text(json.dumps(data), encoding='utf-8')
        output, index = self.prepare()
        with output.open('rb') as package:
            header = bake.HEADER.unpack(package.read(bake.HEADER.size))
        np.testing.assert_allclose(np.ravel(index['sun']), header[15:24], rtol=1e-6)
        np.testing.assert_allclose(index['sun'][0], studio.sun_toward(8), rtol=1e-6)
        del self.plan['walls']['wall/frente/west']
        self.write_plan()

        def build(package=index):
            return house_mesh.build(self.document(), 'B', 'A', package, lambda: None)

        solved = []

        def light(*arguments):
            solved.append(arguments[8].tolist())
            return _light(*arguments)

        with mock.patch.object(bake, 'prepare_light', light):
            for hour in (8, 15):
                data['studio']['exterior']['atmosphere']['hour'] = hour
                self.path.write_text(json.dumps(data), encoding='utf-8')
                build()
        self.assertEqual(solved, [index['sun']]*2)
        with self.assertRaises(regional.NeedsRebuild):
            build({name: value for name, value in index.items() if name != 'sun'})

    def test_first_house_of_an_empty_world_fits_the_loaded_atlas(self):
        data = json.loads(self.path.read_text(encoding='utf-8'))
        data['buildings'] = []
        self.path.write_text(json.dumps(data), encoding='utf-8')
        _, index = self.prepare(None)
        self.assertEqual(index['houses'], {})

        data['buildings'] = [dict(id='C', classification='playable', position=[0, 0, 0], plan='c.json')]
        self.path.write_text(json.dumps(data), encoding='utf-8')
        (self.folder / 'c.json').write_bytes(project.EMPTY_PLAN.read_bytes())
        for primary in (None, 'C'):
            with self.subTest(primary=primary):
                record, chunks, field = house_mesh.build(self.document(), 'C', primary, index, lambda: None)
                self.assertEqual([chunk.sector for chunk in chunks], [tuple(record['key'])])
                self.assertEqual(field.shape[:2], (4, 6))

    @mock.patch.object(project, 'VEHICLE', None)  # A biblioteca temporária deste bairro não declara veículo.
    def test_unseen_model_enters_the_loaded_atlas_without_renumbering(self):
        _, index = self.prepare()
        models = self.folder / 'modelos'
        models.mkdir()
        for entry in project.MODELS.iterdir():
            (models / entry.name).symlink_to(entry)
        test_atlas._glb(models / 'inedito.glb', (20, 90, 200))
        patcher = mock.patch.object(project, 'MODELS', models)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.plan['rooms']['Frente']['assets'].append(
            dict(id='inedito', file='inedito.glb', position=[1, 0, 2], solid=False))
        self.write_plan()

        def build(**textures):
            return house_mesh.build(self.document(), 'B', 'A', index, lambda: None, **textures)

        with self.assertRaises(regional.NeedsRebuild):
            build()
        textures = atlas.Atlas(index)
        record, chunks, _ = build(textures=textures)
        total, entries = atlas.decode(textures.block())
        layers = textures.fields()['layers']
        self.assertEqual(layers[:len(index['layers'])], index['layers'])
        self.assertEqual(total, len(layers))
        self.assertTrue(set(range(len(index['layers']), total)) <= set(entries))
        added = next(item for item in record['objects'] if item['path'].endswith('/inedito'))
        chunk, = (chunk for chunk in chunks if chunk.sector == tuple(added['family']))
        self.assertTrue({int(mesh.vertices[0, 8]) for _, mesh in chunk.parts} & set(entries))

        # Abrir o mesmo mundo sem cache também precisa comportar o novo material.
        _, reopened = self.prepare()
        unity = bake.unity_finishes
        first = unity.NATIVE_LAYER_LIMIT
        sources = list(unity.catalog_names())
        self.assertEqual(reopened['layers'][first:first+len(sources)], sources)
        self.assertIn(layers[int(chunk.parts[0][1].vertices[0, 8])], reopened['layers'])


if __name__ == '__main__':
    unittest.main()
