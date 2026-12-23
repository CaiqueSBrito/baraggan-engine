"""Ocorrências criadas e ajustadas no editor: coordenadas, limites, conflitos e preparo."""
from copy import deepcopy
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import district
import editing
import occurrence
from occurrence_editing import Desk
from structure import Invalid


class DeskTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.path = root / 'district.json'
        self.path.write_bytes(district.DEFAULT_PLAN.with_name('district.json').read_bytes())
        self.path.with_name('plan.json').write_bytes(district.DEFAULT_PLAN.read_bytes())
        self.path.with_name('imports').symlink_to(district.DEFAULT_PLAN.with_name('imports'), target_is_directory=True)
        self.cases = root / 'occurrences'
        self.cases.mkdir()
        for name, value in (('OCCURRENCES_DIR', self.cases), ('PACKAGE_ROOT', root / 'packages')):
            patch = mock.patch.object(occurrence, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        self.doc = editing.Document(self.path, neighborhood=True)
        self.desk = Desk(root)

    def ask(self, **action):
        return self.desk.request(self.doc, True, 'B', action)

    def draft(self, identifier='prova', **fields):
        manifest = deepcopy(self.ask(op='list')['template'])
        manifest.update(id=identifier, rotulo='PROVA', titulo='Prova')
        manifest['contrato'].update(contratante='Ana', cliente='Reis', endereco='Rua A, 1', pedido='Verifique.')
        manifest['vestigios'] = [dict(id='marca', titulo='Marca', nota='Recente.', posicao=[1, 1, 2], alcance=1.6)]
        manifest.update(fields)
        return manifest

    def stored(self, identifier='prova'):
        return json.loads((self.cases / f'{identifier}.json').read_text())

    def test_creates_in_world_coordinates_and_shows_them_local(self):
        reply = self.ask(op='save', manifest=self.draft(disjuntor=[2, 1.5, 3]), token=None)
        self.assertEqual(reply['saved'], 'prova')
        stored = self.stored()
        self.assertEqual(stored['vestigios'][0]['posicao'], [25, 1, 2])
        self.assertEqual(stored['disjuntor'], [26, 1.5, 3])
        item, = reply['items']
        self.assertEqual(item['manifest']['vestigios'][0]['posicao'], [1, 1, 2])
        self.assertFalse(item['ready'])

    def test_keeps_the_exact_value_of_untouched_points(self):
        self.ask(op='save', manifest=self.draft(), token=None)
        stored = self.stored()
        stored['vestigios'][0]['posicao'] = [25.123456789, 1.1, 2.2]
        (self.cases / 'prova.json').write_text(json.dumps(stored))
        item, = self.ask(op='list')['items']
        manifest = item['manifest']
        manifest['titulo'] = 'Outro título'
        manifest['abertura']['olho'] = [1, 1.5, 4]
        self.ask(op='save', manifest=manifest, token=item['token'])
        self.assertEqual(self.stored()['vestigios'][0]['posicao'], [25.123456789, 1.1, 2.2])
        self.assertEqual(self.stored()['abertura']['olho'], [25, 1.5, 4])
        self.assertEqual(self.stored()['residencia'], stored['residencia'])

    def refuse(self, field, **action):
        with self.assertRaises(Invalid) as caught:
            self.ask(op='save', **action)
        self.assertEqual(caught.exception.detail['field'], field)

    def test_refuses_what_cannot_be_played_without_touching_the_disk(self):
        outside = self.draft()
        outside['vestigios'][0]['posicao'] = [40, 1, 2]
        self.refuse('vestigios[0].posicao', manifest=outside, token=None)
        self.refuse('disjuntor', manifest=self.draft(disjuntor=[0, 30, 0]), token=None)
        self.refuse('vestigios', manifest=self.draft(vestigios=[]), token=None)
        self.refuse('id', manifest=self.draft('../fora'), token=None)
        stuck = self.draft()
        stuck['abertura']['olho'] = [3.4, 1.48, -5.2]
        self.refuse('abertura.olho', manifest=stuck, token=None)
        self.assertEqual(list(self.cases.iterdir()), [])

    def test_refuses_to_overwrite_other_work(self):
        self.ask(op='save', manifest=self.draft(), token=None)
        self.refuse('id', manifest=self.draft(), token=None)
        item, = self.ask(op='list')['items']
        changed = self.stored()
        changed['titulo'] = 'Escrito por fora'
        (self.cases / 'prova.json').write_text(json.dumps(changed))
        self.refuse('arquivo', manifest=item['manifest'], token=item['token'])
        self.assertEqual(self.stored()['titulo'], 'Escrito por fora')

    def test_prepare_does_not_invalidate_an_open_draft(self):
        self.ask(op='save', manifest=self.draft(), token=None)
        item, = self.ask(op='list')['items']
        prepared = self.stored()
        prepared['residencia']['revisao'] = '0' * 64
        (self.cases / 'prova.json').write_text(json.dumps(prepared))
        self.ask(op='save', manifest=item['manifest'], token=item['token'])
        self.assertEqual(self.stored()['residencia']['revisao'], '0' * 64)

    def test_lists_only_this_house_and_names_broken_files(self):
        self.ask(op='save', manifest=self.draft(), token=None)
        (self.cases / 'quebrada.json').write_text('{}')
        other = self.desk.request(self.doc, True, 'A', dict(op='list'))
        self.assertEqual(other['items'], [])
        self.assertEqual(other['ids'], ['prova', 'quebrada'])
        self.assertIn('quebrada.json', other['errors'][0]['message'])

    def test_refuses_to_play_before_preparing(self):
        self.ask(op='save', manifest=self.draft(), token=None)
        with self.assertRaisesRegex(ValueError, 'Preparar'):
            self.ask(op='play', id='prova')
        self.assertEqual(self.desk.jobs, {})


if __name__ == '__main__':
    unittest.main()
