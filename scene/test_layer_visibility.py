"""Camada oculta: sai do desenho do pacote preparado sem mudar colisão nem o que há na cena."""
from copy import deepcopy
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import numpy as np

import bake
import bar_cmd_organize
import district
import editing
import host
import house
import house_mesh
import neighborhood
import pantry
import project
import sectors
import studio
import test_ragdoll

LIBRARY = host.ENGINE / 'build' / host.DAYLIGHT
CAST = project.BUILD / 'elenco.vig'


class _Captured(Exception):
    pass


class LayerVisibilityTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        district.start(self.folder / 'bairro.json')
        self.doc = editing.Document(self.folder / 'bairro.json', neighborhood=True)

    def draft(self, *layers):
        doc = editing.Document(self.folder / 'bairro.json', neighborhood=True)
        content = deepcopy(studio.contents(doc.data))
        content['spatial'] = dict(hidden={layer: True for layer in layers})
        doc.data = dict(doc.data, studio=content)
        return doc

    def test_layers_without_render_and_receipts_without_ids_are_refused(self):
        for layer, cause in (('lights', 'não pode ser ocultada'), ('gameplay', 'camada sem objetos|corpo de NPC')):
            with self.subTest(layer), self.assertRaisesRegex(ValueError, cause):
                bar_cmd_organize.execute(self.doc, 'layer hide', dict(layer=layer))
        for options in (dict(batch=True), dict(revision='r')):
            with self.subTest(options), self.assertRaisesRegex(ValueError, '--ids'):
                bar_cmd_organize.execute(self.doc, 'tag add', dict(options, tag='x'))

    def test_editor_refreshes_the_package_only_for_baked_layers(self):
        def key(doc):
            return pantry.content(doc, None, studio.contents(doc.data))
        self.assertNotEqual(key(self.draft('terrain')), key(self.draft()))
        self.assertEqual(key(self.draft('vegetation', 'gameplay')), key(self.draft()))

    @unittest.skipUnless(LIBRARY.is_file(), 'exige a biblioteca de luz já compilada')
    def test_hidden_layers_leave_the_drawing_and_keep_the_collision(self):
        subprocess.run([sys.executable, Path(bake.__file__).with_name('bar_cli.py'), '--district',
                        self.folder / 'bairro.json', 'world', 'create', '--size', '96x96',
                        '--spawn', '-30,-30'], check=True, capture_output=True)
        shown, hidden = self.prepared(), self.prepared('buildings', 'roads', 'terrain')
        np.testing.assert_array_equal(hidden['bodies'], shown['bodies'])
        np.testing.assert_array_equal(hidden['vertices'], shown['vertices'])
        self.assertEqual(hidden['indices'].size, shown['indices'].size)
        self.assertLess(_drawn(hidden['indices']), _drawn(shown['indices']))
        # Sem água nem cenário, ruas e chão são tudo o que há no exterior.
        self.assertGreater(shown['outside'], 0)
        self.assertEqual(hidden['outside'], 0)
        # Parede que não se desenha não pode encobrir o que está atrás dela.
        self.assertTrue(any(shown['occluders']))
        self.assertFalse(any(hidden['occluders']))

    def prepared(self, *layers):
        """O que o preparo grava, sem resolver a luz nem comprimir as texturas."""
        captured, houses = {}, []
        chunks = neighborhood._Neighborhood.chunks
        family = house_mesh.Homes.chunks

        def exterior(site, *args, **kwargs):
            result = chunks(site, *args, **kwargs)
            captured['outside'] = sum(mesh.indices.size for chunk in result[0] for _, mesh in chunk.parts)
            return result

        def homes(owner, *args, **kwargs):
            result = family(owner, *args, **kwargs)
            houses.extend(part for chunk in result for part in chunk.parts)
            return result

        def package(out, prefix, *_):
            header = bake.HEADER.unpack_from(prefix)
            bodies, zones = header[25], header[-3]
            at = bake.HEADER.size + 36 + 16 + 68*zones
            captured['bodies'] = np.frombuffer(bytes(prefix[at:at+32*bodies]), dtype='<f4')
            at += 32*bodies
            # As casas de um mundo ativo não ficam no VG10: os lotes delas são os das famílias SEC2.
            captured['occluders'] = [flags & sectors.OCCLUDER for flags, _ in houses]
            captured['vertices'] = np.concatenate([mesh.vertices[:, :3] for _, mesh in houses])
            captured['indices'] = np.concatenate([mesh.indices for _, mesh in houses])
            raise _Captured

        scene = house.read_json(bake.SCENE_DIR / 'scene.json')
        with mock.patch.object(neighborhood._Neighborhood, 'chunks', exterior), \
                mock.patch.object(house_mesh.Homes, 'chunks', homes), \
                mock.patch.object(bake, 'prepare_light', return_value=None), \
                mock.patch.object(bake, 'write_package', package), self.assertRaises(_Captured):
            site = neighborhood._Neighborhood(self.draft(*layers), [], None)
            scene['camera'], scene['target'] = site.viewpoint()
            bake.bake(scene, site, LIBRARY, self.folder / f'{len(layers)}.vig', report_path=self.folder / 'report.json')
        return captured

    @unittest.skipUnless(CAST.is_file(), 'exige o elenco já compilado')
    def test_hidden_npc_body_is_not_drawn_and_stays_solid(self):
        sources = (*test_ragdoll.SOURCES[:-1], 'tests/native/conceal_probe.cpp')
        probe = test_ragdoll.compile_probe(self.folder, sources)
        found = subprocess.run([probe, CAST, 'mara'], check=True, capture_output=True, text=True)
        shown, one, both = json.loads(found.stdout)
        self.assertGreater(shown['indices'], one['indices'])
        self.assertGreater(one['indices'], 0)
        self.assertEqual(both['indices'], 0)
        # O corpo visível usa os vértices dele, depois dos do corpo que saiu do desenho.
        self.assertGreaterEqual(one['lowest'], one['vertices'])
        for state in (shown, one, both):
            self.assertEqual(state['parts'], state['indices'])  # O envio à GPU recusa a diferença.
            self.assertEqual(state['bodies'], 2)
            self.assertTrue(state['solid'])


def _drawn(indices):
    corners = indices.reshape(-1, 3)
    return int((corners[:, 0] != corners[:, 1]).sum())


if __name__ == '__main__':
    unittest.main()
