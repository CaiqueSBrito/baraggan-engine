from pathlib import Path
from tempfile import TemporaryDirectory
from unittest import mock
import unittest

import dev
import district
import editing
import export
import pantry
import probes


class WindowsTests(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.folder = Path(temporary.name).resolve()

    def files(self, folder, *names):
        for name in names:
            path = self.folder / folder / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        return self.folder / folder

    def test_exported_libraries_come_from_the_package_or_from_msys2(self):
        names = ['SDL3.dll', 'libstdc++-6.dll', 'libgcc_s_seh-1.dll', 'libwinpthread-1.dll']
        build, msys = self.files('build', *names), self.files('ucrt64/bin', *names, 'libiconv-2.dll').parent
        with mock.patch.object(export, 'WINDOWS', True), mock.patch.object(export, '_MSYS', msys):
            with mock.patch.object(export, 'BUILD', build):
                self.assertEqual(dict(export._libraries()), {name: build / name for name in names})
            with mock.patch.object(export, 'BUILD', self.folder / 'vazia'):
                self.assertEqual(dict(export._libraries()), {name: msys / 'bin' / name for name in (*names, 'libiconv-2.dll')})
                (msys / 'bin' / 'SDL3.dll').unlink()
                with self.assertRaisesRegex(ValueError, 'SDL3.dll'):
                    list(export._libraries())

    def test_parallel_build_keeps_a_quarter_of_the_memory_free(self):
        for free, jobs in ((3, 1), (4 + 2.5, 2), (16, 6)):
            with self.subTest(free=free), mock.patch.object(dev, 'WINDOWS', True), mock.patch.object(dev.os, 'cpu_count', return_value=12), \
                    mock.patch.object(dev, 'ram', return_value=(free * 2**30, 16 * 2**30)):
                self.assertEqual(dev.compilers(), jobs)

    def test_compiler_paths_keep_their_folders_and_escapes(self):
        with mock.patch.object(probes, 'WINDOWS', True):
            self.assertEqual(probes._split(r'C:\msys64\ucrt64\bin\c++.exe -DNOME=\"a\" D:\Meus\ Jogos\x.hpp'),
                             ['C:/msys64/ucrt64/bin/c++.exe', '-DNOME="a"', 'D:/Meus Jogos/x.hpp'])

    def test_scenes_are_written_with_the_same_line_endings_on_every_system(self):
        district.start(self.folder / 'bairro.json', empty=True)
        editing._replace(self.folder / 'cena.json', '{\n}\n')
        self.assertNotIn(b'\r', (self.folder / 'bairro.json').read_bytes())
        self.assertEqual((self.folder / 'cena.json').read_bytes(), b'{\n}\n')

    def test_cleanup_keeps_the_intelligence_just_published(self):
        shelf = pantry.IntelligencePantry(self.files('prateleira', 'nova/recibo.json', 'antiga/recibo.json'))
        shelf.keep_only(shelf.directory / 'nova')
        self.assertEqual([path.name for path in shelf.directory.iterdir()], ['nova'])


if __name__ == '__main__':
    unittest.main()
