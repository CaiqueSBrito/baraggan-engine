"""Integridade e propriedade dos resultados de etapas."""
import hashlib
import json
import os
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest

import numpy as np

import stage_store


class StageArtifactsTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.store = stage_store.StageStore(self.root, 'codigo')
        self.key = self.store.key('etapa', 1)
        self.path = self.root / (self.key + '.bin')
        self.array = np.array([[1, 2], [3, 4]], dtype='<i4')

    def inspect(self, path, expected=None, verify=False):
        with path.open('rb') as file:
            return stage_store.inspect_entry(file, '', path.name, expected, verify=verify)

    def test_reuse_and_structural_inspection(self):
        self.store.save(self.key, [self.array])
        np.testing.assert_array_equal(self.store.load(self.key)[0], self.array)
        self.assertIsNone(self.store.load(self.store.key('etapa', 2)))
        self.assertEqual(self.inspect(self.path)['state'], 'valid')
        self.assertEqual(self.inspect(self.path, self.key, True)['state'], 'hit')
        self.assertEqual(self.inspect(self.path, self.store.key('etapa', 2), True)['reason'], 'key_changed')

    def test_checksum_detects_changed_payload(self):
        self.store.save(self.key, [self.array])
        with self.path.open('r+b') as file:
            byte = file.read(1)
            file.seek(0)
            file.write(bytes([byte[0] ^ 1]))
        self.assertEqual(self.inspect(self.path)['state'], 'valid')
        self.assertEqual(self.inspect(self.path, self.key, True)['state'], 'corrupt')
        self.assertIsNone(self.store.load(self.key))

    def test_invalid_array_metadata_is_corrupt(self):
        for dtype, shape, offset in (('|O', [1], 0), ('<i4', [4], 0), ('<i4', [1], -1)):
            table = json.dumps(dict(owner='stage-v1', key=self.key,
                                    arrays=[[dtype, shape, offset]])).encode()
            data = bytes(4) + table + struct.pack('<I', len(table))
            self.path.write_bytes(data + hashlib.sha256(data).digest())
            self.assertEqual(self.inspect(self.path)['state'], 'corrupt')
            self.assertIsNone(self.store.load(self.key))

    def test_renamed_record_is_not_owned(self):
        self.store.save(self.key, [self.array])
        other = self.root / ('b' * 64 + '.bin')
        self.path.rename(other)
        result = self.inspect(other, other.stem, True)
        self.assertFalse(result['owned'])
        self.assertEqual(result['reason'], 'key_changed')
        self.store.limit = 0
        self.store.trim()
        self.assertTrue(other.exists())

    def test_trim_preserves_foreign_and_removes_legacy(self):
        self.store.save(self.key, [self.array])
        foreign = self.root / ('f' * 64 + '.bin')
        foreign.write_bytes(b'arquivo estranho')
        legacy_key = 'a' * 64
        legacy = self.root / (legacy_key + '.bin')
        payload = self.array.tobytes()
        table = json.dumps([[self.array.dtype.str, list(self.array.shape), 0]]).encode()
        data = payload + table + struct.pack('<I', len(table))
        legacy.write_bytes(data + hashlib.sha256(data).digest())
        np.testing.assert_array_equal(self.store.load(legacy_key)[0], self.array)
        self.assertFalse(self.inspect(legacy, legacy_key, True)['owned'])
        unrelated = self.root / '.other'
        unrelated.write_text('não remover')
        os.utime(unrelated, (0, 0))
        self.store.limit = 0
        self.store.trim()
        self.assertFalse(self.path.exists())
        self.assertTrue(foreign.exists())
        self.assertFalse(legacy.exists())
        self.assertTrue(unrelated.exists())

    def test_trim_counts_legacy_and_preserves_corrupt_legacy(self):
        self.store.save(self.key, [self.array])
        payload = self.array.tobytes()
        table = json.dumps([[self.array.dtype.str, list(self.array.shape), 0]]).encode()
        data = payload + table + struct.pack('<I', len(table))
        legacy = self.root / ('a' * 64 + '.bin')
        legacy.write_bytes(data + hashlib.sha256(data).digest())
        corrupt = self.root / ('b' * 64 + '.bin')
        corrupt.write_bytes(data + bytes(stage_store.CHECK))
        os.utime(corrupt, (1, 1))
        os.utime(legacy, (2, 2))
        os.utime(self.path, (3, 3))
        self.store.limit = corrupt.stat().st_size + self.path.stat().st_size
        self.store.trim()
        self.assertFalse(legacy.exists())
        self.assertTrue(corrupt.exists())
        self.assertTrue(self.path.exists())
        np.testing.assert_array_equal(self.store.load(self.key)[0], self.array)


if __name__ == '__main__':
    unittest.main()
