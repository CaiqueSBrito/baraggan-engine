"""Mundo único do projeto: uma cena e um pacote para todas as ocorrências, sem um caso invalidar o outro."""
import json
import os
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import campaign
import editing
import occurrence
import occurrence_editing
import project
import test_legacy_fixture
import vehicle
from structure import Invalid

PLANTS = Path(__file__).resolve().parents[1] / 'templates' / 'casa' / 'cenas' / 'plan.json'


class WorldTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = root = Path(temp.name).resolve()
        (root / 'cenas').mkdir()
        (root / 'ocorrencias').mkdir()
        shutil.copyfile(PLANTS, root / 'cenas' / 'plan.json')
        houses = [dict(id=key, classification='playable', position=[x, 0, 0], plan='plan.json')
                  for key, x in (('A', 0), ('B', 40))]
        (root / 'cenas' / 'mundo.json').write_text(json.dumps(dict(format=1, buildings=houses)), encoding='utf-8')
        (root / 'projeto.json').write_text(json.dumps(dict(nome='Mundo', planta='plan.json', mundo='mundo.json')),
                                           encoding='utf-8')
        patch = mock.patch.dict(os.environ, {'UMBRA_PROJECT': str(root)})
        patch.start()
        self.addCleanup(patch.stop)
        self.desk = occurrence_editing.Desk(root)

    def draft(self, identifier, casa, x, **local):
        manifest = occurrence_editing.template([])
        manifest.update(id=identifier, rotulo='PROVA', titulo='Prova',
                        local=dict(bairro='mundo.json', casa=casa, revisao='', **local))
        manifest['contrato'].update(contratante='Ana', cliente='Reis', endereco='Rua A, 1', pedido='Verifique.')
        manifest['abertura']['olho'] = [x, 1.48, -8]
        manifest['vestigios'] = [dict(id='marca', titulo='Marca', nota='Recente.', posicao=[x, 1, 2], alcance=1.6)]
        return manifest

    def test_world_replaces_the_district_and_refuses_a_stage_of_its_own(self):
        self.assertEqual(project.DISTRICT, project.WORLD)
        manifest = self.draft('fora', 'A', 0)
        manifest['local'] = dict(planta='plan.json')
        with self.assertRaises(Invalid) as caught:
            self.desk._accept(manifest, None)
        self.assertEqual(caught.exception.detail['field'], 'local.planta')

    def test_every_case_resolves_to_the_same_package(self):
        for identifier, casa, x in (('um', 'A', 0), ('dois', 'B', 40)):
            self.desk._accept(self.draft(identifier, casa, x), None)
        self.assertEqual(occurrence.resolve('um')['package'], occurrence.resolve('dois')['package'])
        self.assertEqual(occurrence.resolve('dois')['package'], occurrence.main_package())

    def test_preview_validates_without_writing_the_case_or_the_scene(self):
        scene = project.WORLD.read_bytes()
        self.desk._accept(self.draft('um', 'A', 0), None, preview=True)
        self.assertEqual(list(project.OCCURRENCES.iterdir()), [])
        self.assertEqual(project.WORLD.read_bytes(), scene)

    def test_arrival_and_links_are_checked_in_world_coordinates(self):
        buried = self.draft('um', 'A', 0)
        buried['abertura']['olho'] = [0, -5, -8]
        for field, manifest in (('abertura.olho', buried),
                                ('local.casas[0]', self.draft('um', 'A', 0, casas=['Z'])),
                                ('local.area', self.draft('um', 'A', 0, area=[10, 0, -10, 5]))):
            with self.subTest(field):
                with self.assertRaises(Invalid) as caught:
                    self.desk._accept(manifest, None)
                self.assertEqual(caught.exception.detail['field'], field)

    def install_vehicle(self):
        source = test_legacy_fixture.SOURCE
        path = json.loads((source / 'projeto.json').read_bytes())['veiculo']
        (self.root / 'modelos').symlink_to(source / 'modelos')
        shutil.copyfile(source / 'elencos.json', self.root / 'elencos.json')
        manifest = self.root / 'projeto.json'
        manifest.write_text(json.dumps(dict(json.loads(manifest.read_bytes()), veiculo=path)))
        project._STATE = None
        return vehicle.load()

    def test_parking_rotates_the_cab_and_exit_without_moving_the_world(self):
        truck = self.install_vehicle()
        draft = self.draft('giro', 'A', 0)
        draft['elenco'] = 'venn'
        draft['abertura'].update(cabine=True, estacionamento=dict(posicao=[20, 0, -8], graus=-270))
        scene = project.WORLD.read_bytes()
        valid, _ = self.desk._accept(draft, None, preview=True)
        for key, anchor in [('olho', 'eye'), ('degrau', 'exit')]:
            x, y, z = truck.driving[anchor]
            for got, expected in zip(valid['abertura'][key], [20-z, y, -8+x]):
                self.assertAlmostEqual(got, expected)
        self.assertEqual(valid['abertura']['estacionamento']['graus'], 90)
        self.assertEqual(project.WORLD.read_bytes(), scene)
        self.assertFalse((project.OCCURRENCES / 'giro.json').exists())

    def test_invalid_parking_never_publishes_a_case(self):
        self.install_vehicle()
        for point in ([20, 0, -8], [10, 3, -8], [400, 0, 0]):
            with self.subTest(point):
                draft = self.draft('vaga', 'A', 20)
                draft['abertura']['estacionamento'] = dict(posicao=point, graus=37)
                with self.assertRaises(Invalid) as caught:
                    self.desk._accept(draft, None)
                self.assertEqual(caught.exception.detail['field'], 'abertura.estacionamento')
        self.assertFalse((project.OCCURRENCES / 'vaga.json').exists())

    def test_editing_one_case_keeps_the_revision_of_the_other(self):
        self.desk._accept(self.draft('um', 'A', 0), None)
        self.desk._accept(self.draft('dois', 'B', 40), None)
        before = {row['id']: row['local']['revisao'] for row in campaign.compose()[0]['ocorrencias']}
        data = json.loads(project.WORLD.read_text(encoding='utf-8'))
        data['buildings'][1]['position'] = [41, 0, 0]
        project.WORLD.write_text(json.dumps(data), encoding='utf-8')
        after = {row['id']: row['local']['revisao'] for row in campaign.compose()[0]['ocorrencias']}
        self.assertEqual(before['um'], after['um'])
        self.assertNotEqual(before['dois'], after['dois'])

    def test_campaign_leaves_out_a_case_that_cannot_be_played(self):
        self.desk._accept(self.draft('um', 'A', 0), None)
        broken = self.draft('dois', 'B', 40)
        broken['local']['casa'] = 'Z'
        (project.OCCURRENCES / 'dois.json').write_text(json.dumps(broken), encoding='utf-8')
        data, warnings = campaign.compose()
        self.assertEqual([row['id'] for row in data['ocorrencias']], ['um'])
        self.assertEqual(len(warnings), 1)


if __name__ == '__main__':
    unittest.main()
