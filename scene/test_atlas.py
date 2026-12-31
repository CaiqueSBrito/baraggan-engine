"""Atlas dinâmico: IDs estáveis, blocos TXL1 e troca de texturas sem preparar o mundo."""
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from PIL import Image

import atlas
import bake
import project


def _spec(color):
    return dict(color=color, roughness=.5, metalness=0)


def _glb(path, color, side=4):
    """GLB mínimo: um triângulo de 20 cm com textura lisa."""
    image = io.BytesIO()
    Image.new('RGB', (side, side), color).save(image, 'PNG')
    data = image.getvalue()
    corners = struct.pack('<9f', 0, 0, 0, .2, 0, 0, 0, .2, 0)
    binary = corners + data + bytes(-len(data) % 4)
    document = json.dumps(dict(
        asset=dict(version='2.0'), scenes=[dict(nodes=[0])], nodes=[dict(mesh=0)],
        meshes=[dict(primitives=[dict(attributes=dict(POSITION=0), material=0)])],
        accessors=[dict(bufferView=0, componentType=5126, count=3, type='VEC3')],
        buffers=[dict(byteLength=len(binary))],
        bufferViews=[dict(buffer=0, byteLength=len(corners)),
                     dict(buffer=0, byteOffset=len(corners), byteLength=len(data))],
        images=[dict(bufferView=1, mimeType='image/png')], textures=[dict(source=0)],
        materials=[dict(name='tinta', pbrMetallicRoughness=dict(baseColorTexture=dict(index=0)))])).encode()
    document += b' ' * (-len(document) % 4)
    path.write_bytes(struct.pack('<4s2I', b'glTF', 2, 28 + len(document) + len(binary))
                     + struct.pack('<I4s', len(document), b'JSON') + document
                     + struct.pack('<I4s', len(binary), b'BIN\0') + binary)


class BlockTests(unittest.TestCase):
    def entry(self, value, detail=(0, 0)):
        return atlas.Entry(0, detail, bytes([value]) * atlas.payload_bytes(0))

    def test_merge_keeps_the_last_row_of_each_id_and_the_largest_table(self):
        first = atlas.encode(8, {6: self.entry(1), 7: self.entry(2, (6, 1))})
        second = atlas.encode(9, {6: self.entry(3), 8: self.entry(4)})
        total, entries = atlas.decode(atlas.merge(b'', first, second))
        self.assertEqual((total, sorted(entries)), (9, [6, 7, 8]))
        self.assertEqual([entries[i].payload[0] for i in (6, 7, 8)], [3, 2, 4])
        self.assertEqual(entries[7].detail, (6, 1))
        self.assertEqual(atlas.merge(b'', b''), b'')

    def test_defective_blocks_are_refused(self):
        block = atlas.encode(8, {6: self.entry(1), 7: self.entry(2)})
        corrupted = bytearray(block)
        corrupted[-1] ^= 1
        shrunk = bytearray(block)
        struct.pack_into('<I', shrunk, 12, 7)  # A tabela deixa de conter o ID 7.
        for name, data in (('truncado', block[:-16]), ('cabeçalho', block[:8]), ('corrompido', corrupted),
                           ('id fora da tabela', shrunk), ('mágica', b'TXH1' + block[4:])):
            with self.subTest(name), self.assertRaises(ValueError):
                atlas.decode(data)
        with self.assertRaises(ValueError):
            atlas.encode(atlas.MAX_IDS + 1, {})
        with self.assertRaises(ValueError):
            atlas.encode(8, {8: self.entry(1)})

    def test_page_flags_only_carry_what_fits_the_batch(self):
        self.assertEqual(atlas.page_flags((200, 4)), 200 << 16 | 4 << 24)
        self.assertEqual(atlas.page_flags((300, 4)), 0)


class AtlasTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.folder = Path(temporary.name)
        patcher = mock.patch.object(bake, 'CACHE_DIR', self.folder / 'cache')
        patcher.start()
        self.addCleanup(patcher.stop)
        self.materials = dict(a=_spec([200, 10, 10]), b=_spec([10, 200, 10]))
        self.base = dict(layers=[*bake.BUILTIN_LAYERS, 'procedural: a'], houses=dict(casa=1))

    def atlas(self, index=None):
        return atlas.Atlas(index or self.base, self.materials)

    def test_new_material_is_appended_and_existing_ids_stay(self):
        textures = self.atlas()
        with mock.patch.object(textures.catalog, 'stamp', side_effect=AssertionError('camada existente')):
            self.assertEqual(textures.material('a'), 6)
        self.assertEqual(textures.block(), b'')
        self.assertEqual(textures.material('b'), 7)
        with self.assertRaises(ValueError):
            textures.material('inexistente')
        total, entries = atlas.decode(textures.block())
        self.assertEqual((total, list(entries)), (8, [7]))
        index = dict(self.base, **textures.fields())
        self.assertEqual(index['layers'], [*self.base['layers'], 'procedural: b'])
        self.assertEqual(index['houses'], self.base['houses'])
        self.assertEqual(len(self.base['layers']), 7)  # O índice de origem não muda.
        self.assertEqual(textures.block(), b'')
        self.assertEqual(self.atlas(index).material('b'), 7)

    def test_refresh_replaces_the_content_under_the_same_id(self):
        textures = self.atlas()
        textures.material('b')
        textures.block()
        index = dict(self.base, **textures.fields())
        textures = self.atlas(index)
        self.assertEqual(textures.refresh(), set())
        self.materials['b'] = _spec([10, 10, 200])
        self.assertEqual(textures.refresh(), {7})
        total, entries = atlas.decode(textures.block())
        self.assertEqual((total, list(entries)), (8, [7]))
        self.assertEqual(dict(index, **textures.fields())['layers'], index['layers'])

    def test_package_without_stamps_only_reloads_the_named_files(self):
        textures = self.atlas()
        self.assertEqual(textures.refresh(), set())
        self.assertEqual(textures.refresh([self.folder / 'outro.png']), set())
        scene = (bake.SCENE_DIR / 'scene.json').resolve()
        self.assertIn('procedural: a', textures.sources()[scene])
        self.assertIn(6, textures.refresh([scene]))

    def test_high_pages_reuse_and_invalidate_when_the_source_image_changes(self):
        path = self.folder / 'placa.glb'
        library = Path(__file__).resolve().parents[1] / 'build' / 'libdaylight.so'

        def pages():
            output = io.BytesIO()
            bake.write_high_pages(output, {7: (2048, bake.Glb(path), 0, 'placa')},
                                  123, 'abc', bake.Cache(), library)
            return output.getvalue()

        _glb(path, (255, 0, 0), 2048)
        red = pages()
        self.assertEqual(pages(), red)
        path.unlink()
        _glb(path, (0, 0, 255), 2048)
        self.assertNotEqual(pages(), red)

    def test_unseen_model_is_appended_and_its_new_texture_keeps_the_id(self):
        _glb(self.folder / 'vaso.glb', (255, 0, 0))
        with mock.patch.object(project, 'MODELS', self.folder):
            textures = self.atlas()
            label = bake.model_label('vaso.glb', textures.catalog.glb('vaso.glb'), 0)
            self.assertEqual(textures.add(label), 7)
            _, entries = atlas.decode(textures.block())
            red = bytes(entries[7].payload)
            index = dict(self.base, **textures.fields())
            path = (self.folder / 'vaso.glb').resolve()
            textures = self.atlas(index)
            self.assertEqual(textures.sources()[path], (label,))
            self.assertEqual(textures.refresh([path]), set())
            path.unlink()  # Gravação atômica em andamento: a camada fica.
            self.assertEqual(textures.refresh([path]), set())
            _glb(path, (0, 0, 255))
            self.assertEqual(textures.refresh([path]), {7})
            _, entries = atlas.decode(textures.block())
            self.assertNotEqual(bytes(entries[7].payload), red)

    def test_shared_layer_splits_only_when_one_model_diverges(self):
        first, second = 'a.glb — m (índice 0)', 'b.glb — m (índice 0)'
        index = dict(layers=[*bake.BUILTIN_LAYERS, first], stamps=[None]*6 + ['velho'],
                     aliases={first: 6, second: 6}, contents=dict(x=6))
        textures = self.atlas(index)
        current = {first: 'velho', second: 'novo'}
        with mock.patch.object(textures.catalog, 'stamp', side_effect=lambda label: current[label.split(' #')[0]]):
            self.assertEqual(textures.model(second, 'y', 'novo'), 7)
            self.assertEqual(textures.model(first, 'x', 'velho'), 6)
        self.assertEqual(textures.fields()['aliases'], {first: 6, second: 7})

        textures = self.atlas(index)
        current = {first: 'novo', second: 'novo'}
        with mock.patch.object(textures.catalog, 'stamp', side_effect=lambda label: current[label]):
            self.assertEqual(textures.model(second, 'y', 'novo'), 6)
        self.assertEqual((textures.fresh, textures.contents), ({6}, dict(y=6)))


if __name__ == '__main__':
    unittest.main()
