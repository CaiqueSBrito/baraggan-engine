import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import numpy as np

import artifact_cache
import bake
from structure import Invalid


@unittest.skipIf(os.name != 'posix', 'travas de manutenção requerem POSIX')
class ArtifactCacheTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name) / 'project'
        self.directory = self.root / '.umbra' / 'dev' / 'bake-cache'
        self.directory.mkdir(parents=True)
        (self.root / '.umbra' / '.build.lock').touch()
        self.source = self.root / 'source.txt'
        self.source.write_text('fonte', encoding='utf-8')
        self.override = patch.object(bake, 'CACHE_DIR', self.directory)
        self.override.start()
        self.addCleanup(self.override.stop)
        self.cache = bake.Cache()
        self.cache.__dict__['bank'] = None
        self.parts = self.cache.catalog_parts()
        self.cache.arrays('geometry', 'first', 'deps', lambda: (np.array([1, 2], dtype='<i4'),), label='primeiro')
        self.cache.arrays('geometry', 'second', 'deps', lambda: (np.array([3], dtype='<i4'),))
        self.entry = 'geometry/' + bake.digest('first') + '.bin'
        self.path = self.directory / self.entry
        self.other = self.directory / 'geometry' / (bake.digest('second') + '.bin')

    def select(self, entry=None, **kwargs):
        return artifact_cache.selection(self.root, self.directory, self.parts, self.cache.inspect_entry,
                                        entry or self.entry, **kwargs)

    def test_inspect_and_remove(self):
        key = bake.array_key(self.cache.runtime, 'deps')
        self.assertEqual(self.select(expected_key=key)['state'], 'hit')
        self.assertEqual(self.select(expected_key='different')['reason'], 'key_changed')
        self.assertEqual(self.select()['state'], 'valid')
        self.cache.arrays('geometry', 'first', 'deps', lambda: self.fail('cache não reutilizado'))
        self.assertEqual(self.cache.stats['geometry']['hits'], 1)
        listing = artifact_cache.inventory(self.root, self.directory, self.parts, self.cache.inspect_entry)
        self.assertEqual(listing['count'], 2)
        self.assertEqual(listing['bytes'], self.path.stat().st_size + self.other.stat().st_size)
        self.cache.runtime = ('outra versão',)
        self.assertEqual(self.select(expected_key=key)['reason'], 'runtime_changed')
        self.cache.runtime = (np.__version__, bake.PIL.__version__, bake.LAYER_SIZE)
        preview = self.select(clean=True)
        self.assertTrue(preview['preview'])
        self.assertFalse(preview['removed'])
        self.assertTrue(self.select(clean=True, confirm=preview['token'])['removed'])
        self.assertEqual(self.select()['state'], 'missing')
        self.assertTrue(self.other.exists())
        self.assertEqual(self.source.read_text(encoding='utf-8'), 'fonte')

    def test_last_build_records_observed_miss(self):
        first = self.select()
        self.assertEqual(first['last_build'], {'reason': 'missing', 'previous_key': None})
        first_key = first['stored_key']

        self.cache.arrays('geometry', 'first', 'changed deps',
                          lambda: (np.array([4], dtype='<i4'),))
        rebuilt = self.select()
        self.assertEqual(rebuilt['state'], 'valid')
        self.assertEqual(rebuilt['last_build'], {'reason': 'key_changed', 'previous_key': first_key})
        self.assertNotEqual(rebuilt['stored_key'], first_key)

        self.cache.arrays('geometry', 'first', 'changed deps',
                          lambda: self.fail('cache não reutilizado'))
        self.assertEqual(self.select()['last_build'], rebuilt['last_build'])

    def test_stale_replacement(self):
        token = self.select(clean=True)['token']
        data = self.path.read_bytes()
        replacement = self.path.with_suffix('.tmp')
        replacement.write_bytes(data)
        os.replace(replacement, self.path)
        with self.assertRaises(Invalid):
            self.select(clean=True, confirm=token)
        self.assertTrue(self.path.exists())

    def test_corruption_and_foreign_file(self):
        with self.path.open('r+b') as file:
            file.truncate(file.seek(0, os.SEEK_END) - 1)
        self.assertEqual(self.select()['state'], 'corrupt')
        token = self.select(clean=True)['token']
        self.assertTrue(self.select(clean=True, confirm=token)['removed'])
        foreign = self.directory / 'geometry' / ('f' * 64 + '.bin')
        foreign.write_bytes(json.dumps({'key': 'key', 'bytes': 0, 'arrays': []}).encode() + b'\n')
        entry = 'geometry/' + foreign.name
        self.assertEqual(self.select(entry)['state'], 'foreign')
        listing = artifact_cache.inventory(self.root, self.directory, self.parts, self.cache.inspect_entry)
        self.assertEqual(listing['count'], 1)
        self.assertEqual(listing['bytes'], self.other.stat().st_size)
        with self.assertRaises(Invalid) as error:
            self.select(entry, clean=True)
        self.assertEqual(error.exception.detail['code'], 'unsafe_cache_path')
        self.assertTrue(foreign.exists())

    def test_legacy_inventory_is_not_removable(self):
        legacy = self.directory / 'geometry' / ('b' * 64 + '.bin')
        legacy.write_bytes(json.dumps({'key': 'c' * 64, 'bytes': 0, 'arrays': []}).encode() + b'\n')
        entry = 'geometry/' + legacy.name
        self.assertEqual(self.select(entry)['state'], 'legacy')
        listing = artifact_cache.inventory(self.root, self.directory, self.parts, self.cache.inspect_entry)
        self.assertEqual(listing['count'], 3)
        self.assertEqual(listing['bytes'], sum(path.stat().st_size for path in (self.path, self.other, legacy)))
        with self.assertRaises(Invalid):
            self.select(entry, clean=True)
        self.assertTrue(legacy.exists())

    def test_oversized_headers_are_not_in_inventory(self):
        foreign = self.directory / 'geometry' / ('d' * 64 + '.bin')
        foreign.write_bytes(b' ' * (8 * 1024 * 1024 + 1))
        listing = artifact_cache.inventory(self.root, self.directory, self.parts, self.cache.inspect_entry)
        self.assertEqual(listing['count'], 2)
        self.assertEqual(listing['bytes'], self.path.stat().st_size + self.other.stat().st_size)
        self.assertEqual(self.select('geometry/' + foreign.name)['state'], 'corrupt')

    def test_symlinks_and_hardlinks(self):
        linked = self.directory / 'geometry' / ('a' * 64 + '.bin')
        linked.symlink_to(self.path)
        with self.assertRaises(Invalid):
            self.select('geometry/' + linked.name)
        listing = artifact_cache.inventory(self.root, self.directory, self.parts, self.cache.inspect_entry)
        self.assertEqual(listing['count'], 2)
        hard = self.root / 'hardlink'
        os.link(self.path, hard)
        with self.assertRaises(Invalid) as error:
            self.select(clean=True)
        self.assertEqual(error.exception.detail['code'], 'unsafe_cache_path')
        self.assertTrue(hard.exists())
        alias = self.root / 'alias'
        alias.symlink_to(self.root / '.umbra', target_is_directory=True)
        with self.assertRaises(Invalid):
            artifact_cache.inventory(self.root, alias / 'dev' / 'bake-cache', self.parts, self.cache.inspect_entry)

    def test_cross_project_and_active_producer(self):
        other_root = Path(self.temporary.name) / 'other'
        other_root.mkdir()
        with self.assertRaises(Invalid):
            artifact_cache.inventory(other_root, self.directory, self.parts, self.cache.inspect_entry)
        token = self.select(clean=True)['token']
        other_directory = other_root / '.umbra' / 'dev' / 'bake-cache'
        other_path = other_directory / self.entry
        other_path.parent.mkdir(parents=True)
        other_path.write_bytes(self.path.read_bytes())
        with self.assertRaises(Invalid):
            artifact_cache.selection(other_root, other_directory, self.parts, self.cache.inspect_entry,
                                     self.entry, clean=True, confirm=token)
        self.assertTrue(other_path.exists())
        with artifact_cache.activity(self.directory):
            with self.assertRaises(Invalid):
                self.select(clean=True, confirm=token)
        self.assertTrue(self.path.exists())

    def test_missing_cache_does_not_create_it(self):
        missing = self.root / '.umbra' / 'dev' / 'missing'
        listing = artifact_cache.inventory(self.root, missing, self.parts, self.cache.inspect_entry)
        self.assertEqual(listing, {'entries': [], 'bytes': 0, 'count': 0})
        result = artifact_cache.selection(self.root, missing, self.parts, self.cache.inspect_entry, self.entry)
        self.assertEqual(result['state'], 'missing')
        self.assertFalse(missing.exists())

    def test_missing_build_lock_allows_removal(self):
        lock = self.root / '.umbra' / '.build.lock'
        lock.unlink()
        token = self.select(clean=True)['token']
        self.assertTrue(self.select(clean=True, confirm=token)['removed'])
        self.assertFalse(self.path.exists())
        self.assertFalse(lock.exists())

    def test_active_build_lock(self):
        import fcntl
        token = self.select(clean=True)['token']
        with (self.root / '.umbra' / '.build.lock').open('r+b') as file:
            fcntl.flock(file, fcntl.LOCK_EX | fcntl.LOCK_NB)
            with self.assertRaises(Invalid):
                self.select(clean=True, confirm=token)
        self.assertTrue(self.path.exists())


if __name__ == '__main__':
    unittest.main()
