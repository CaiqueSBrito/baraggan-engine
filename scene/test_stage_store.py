"""Cache de etapas: o resultado guardado é o mesmo, e nunca vale para entrada diferente."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import numpy as np

import actors
from stage_store import StageStore


def sheet(side, layer):
    """Malha plana com uma expressão em parte dos vértices."""
    x, y = np.meshgrid(np.arange(side), np.arange(side))
    vertices = np.zeros(side * side, dtype=actors.VERTEX)
    vertices['position'][:, 0], vertices['position'][:, 1] = x.ravel() * .01, y.ravel() * .01
    vertices['normal'] = 0, 0, 1
    vertices['layer'], vertices['ao'], vertices['weight'][:, 0] = layer, 1, 255
    first = (y[:-1, :-1] * side + x[:-1, :-1]).ravel()
    faces = np.concatenate((np.stack((first, first + 1, first + side), axis=1),
                            np.stack((first + 1, first + side + 1, first + side), axis=1)))
    morph = actors.still(len(vertices))
    morph[:side, 0, 0, 2] = .02
    return actors.Mesh(vertices, faces, morph)


class StageCase(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.etapas = self.root / 'etapas'

    def assertMeshes(self, found, wanted):
        for a, b in zip(found, wanted, strict=True):
            self.assertEqual(a.vertices.tobytes(), b.vertices.tobytes())
            np.testing.assert_array_equal(a.faces, b.faces)
            np.testing.assert_array_equal(a.morph, b.morph)

    def test_lods_are_reused_when_only_the_layer_number_changes(self):
        def lods(layers):
            parts = [(f'peça {n}', 'opaque_body', sheet(40, layer)) for n, layer in enumerate(layers)]
            return actors.build_character_lods(parts, 1)

        plain, moved = lods((0, 1)), lods((4, 7))
        with actors.stage_cache(self.etapas):
            self.assertMeshes(lods((0, 1)), plain)
        with mock.patch.object(actors, '_character_lods', side_effect=AssertionError('refez os LODs')):
            with actors.stage_cache(self.etapas):
                self.assertMeshes(lods((0, 1)), plain)
                self.assertMeshes(lods((4, 7)), moved)

    def test_file_content_decides_and_a_change_midway_is_not_kept(self):
        source, made = self.root / 'fonte', []

        def create():
            made.append(source.read_bytes())
            return [np.frombuffer(made[-1], dtype=np.uint8)]

        def replaced():
            result = create()
            source.write_bytes(b'dois')
            return result

        def kept(work=create):
            with actors.stage_cache(self.etapas):
                return actors._kept('prova', (source,), work)[0].tobytes()

        source.write_bytes(b'um')
        self.assertEqual(kept(replaced), b'um')
        source.write_bytes(b'um')
        self.assertEqual((kept(), kept()), (b'um', b'um'))
        source.write_bytes(b'dois')
        self.assertEqual(kept(), b'dois')
        self.assertEqual(made, [b'um', b'um', b'dois'])

    def test_damaged_file_counts_as_missing_and_readers_do_not_share(self):
        store = StageStore(self.etapas, 'código')
        key = store.key('prova', 1)
        rows = np.arange(12, dtype='<f4').reshape(3, 4)
        store.save(key, [rows, np.empty((0, 3), dtype='<u4')])
        first, empty = store.load(key)
        self.assertEqual(empty.shape, (0, 3))
        first[:] = 0
        np.testing.assert_array_equal(store.load(key)[0], rows)
        [path] = self.etapas.iterdir()
        whole = path.read_bytes()
        for broken in (whole[:-5], b'', whole[:3] + bytes([whole[3] ^ 1]) + whole[4:]):
            path.write_bytes(broken)
            self.assertIsNone(store.load(key))
        self.assertNotEqual(key, StageStore(self.etapas, 'outro código').key('prova', 1))

    def test_threads_write_the_same_entry(self):
        rows = np.arange(200000)

        def run(_):
            with actors.stage_cache(self.etapas):
                return actors._kept('prova', ('igual',), lambda: [rows.copy()])[0]

        with ThreadPoolExecutor(4) as pool:
            for found in pool.map(run, range(16)):
                np.testing.assert_array_equal(found, rows)
        self.assertEqual(len(list(self.etapas.iterdir())), 1)
        self.assertIsNone(actors._stages.get())

    def test_trim_drops_the_oldest_and_abandoned_writes(self):
        store = StageStore(self.etapas, 'código')
        for age, name in enumerate('abc'):
            store.save(name, [np.zeros(1000, dtype=np.uint8)])
            os.utime(self.etapas / f'{name}.bin', (1000 - age, 1000 - age))
        left = self.etapas / '.d.bin.parado'
        left.write_bytes(b'x')
        os.utime(left, (0, 0))
        store.limit = 2 * (self.etapas / 'a.bin').stat().st_size
        store.trim()
        self.assertEqual({path.name for path in self.etapas.iterdir()}, {'a.bin', 'b.bin'})


if __name__ == '__main__':
    unittest.main()
