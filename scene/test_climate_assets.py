import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock
import zipfile

import climate_assets as assets
import climate_prepare as prepare


class ClimateAssetsTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.catalog = self.root / 'catalog.json'
        self.catalog.write_text('{}', encoding='utf-8')
        self.build = self.root / 'build'
        self.patches = [mock.patch.object(assets.project, 'climate_path', return_value=self.catalog),
                        mock.patch.object(assets.project, 'BUILD', self.build, create=True)]
        for patch in self.patches:
            patch.start()
            self.addCleanup(patch.stop)

    def index(self, filename='a' * 64 + '.pan', size=assets.PAYLOAD_BYTES):
        folder = self.build / 'clima'
        folder.mkdir(parents=True, exist_ok=True)
        path = folder / filename
        if path.parent == folder:
            with path.open('wb') as file:
                file.truncate(size)
        index = folder / 'panoramas.json'
        index.write_text(json.dumps({'formato': 1, 'panoramas': {'ceu': {'arquivo': filename}}}), encoding='utf-8')
        return index

    def test_environment_removes_foreign_manifest_and_uses_local(self):
        env = {'BARAGGAN_CLIMATE_MANIFEST': '/outro/indice', 'OUTRO': 'sim'}
        self.assertEqual(assets.runtime_env(env), {'OUTRO': 'sim'})
        index = self.index()
        self.assertEqual(assets.runtime_env(env)['BARAGGAN_CLIMATE_MANIFEST'], str(index.resolve()))
        self.assertEqual(env['BARAGGAN_CLIMATE_MANIFEST'], '/outro/indice')

    def test_wrong_size_and_escape_are_rejected(self):
        index = self.index(size=1)
        with self.assertRaises(ValueError):
            assets.published_files(index)
        index = self.index('../' + 'a' * 64 + '.pan')
        with self.assertRaises(ValueError):
            assets.published_files(index)
        self.assertIsNone(assets.manifest_path())

    def test_alignment_accepts_matching_and_rejects_shifted(self):
        try:
            import numpy as np
        except ImportError:
            self.skipTest('NumPy não instalado neste ambiente')
        rng = np.random.default_rng(91)
        ldr = rng.integers(20, 230, size=(128, 256, 1), dtype=np.uint8)
        ldr = np.repeat(ldr, 3, axis=2)
        hdr = (ldr.astype(np.float32) / 255) ** 2.2
        result = prepare.alignment(ldr, hdr)
        self.assertGreater(result['correlacao'], .99)
        with self.assertRaisesRegex(ValueError, 'desalinhados'):
            prepare.alignment(ldr, np.roll(hdr, 26, axis=1))

    def test_suppression_wraps_and_preserves_outside(self):
        try:
            import numpy as np
        except ImportError:
            self.skipTest('NumPy não instalado neste ambiente')
        for width, dtype in ((512, np.uint8), (256, np.float32)):
            height = width // 2
            image = np.full((height, width, 3), 10, dtype=dtype)
            original = image.copy()
            x = np.arange(width)
            y = np.arange(height)
            dx = ((x - (width - .5) + width / 2) % width - width / 2) * 360 / width
            dy = (y - (height / 2 - .5)) * 180 / height
            distance = np.hypot(dy[:, None], dx[None, :])
            image[distance < 2] = 200
            before = image.copy()
            prepare.suppress(image, [[180, 0, 5]])
            self.assertTrue(np.all(image[distance < 2] == original[distance < 2]))
            self.assertTrue(np.array_equal(image[distance >= 5], before[distance >= 5]))
            self.assertTrue(np.any(before[:, 0] != image[:, 0]))
            self.assertTrue(np.any(before[:, -1] != image[:, -1]))

    def test_rgb9e5_channels_and_exponent(self):
        try:
            import numpy as np
        except ImportError:
            self.skipTest('NumPy não instalado neste ambiente')
        values = np.array([[1, 0.5, 0.25], [65408, 0, 2 ** -16], [0, 0, 0]], dtype=np.float32)
        packed = prepare.rgb9e5(values)
        self.assertEqual(int(packed[0]), 256 | (128 << 9) | (64 << 18) | (16 << 27))
        self.assertEqual(int(packed[1]), 511 | (31 << 27))
        self.assertEqual(int(packed[2]), 0)

    def test_photometric_calibration_rejects_dark_sources(self):
        item = {'luminanciaAlvo': 1, 'ganho': 1}
        self.assertEqual(prepare.calibration(item, {'fotometria': {'p90Hdr': .5, 'p90Display': .25}}), (2, 4))
        for hdr, display in ((0, .25), (.5, 0), (float('nan'), .25), (.5, float('inf'))):
            with self.assertRaises(ValueError):
                prepare.calibration(item, {'fotometria': {'p90Hdr': hdr, 'p90Display': display}})

    def test_publication_waits_for_all_and_reuses_verified_blob(self):
        data = {'formato': 1, 'matrizes': {'imagem': 'a.png', 'radiante': 'b.exr', 'profundidade': 'depth.png'},
                'panoramas': {'um': {'arquivo': '1.zip'}, 'dois': {'arquivo': '2.zip'}},
                'selecao': [{'para': 'um'}, {'para': 'dois'}]}
        self.catalog.write_text(json.dumps(data), encoding='utf-8')
        sources = self.root / 'sources'
        sources.mkdir()
        for name in ('1.zip', '2.zip'):
            with zipfile.ZipFile(sources / name, 'w') as archive:
                archive.writestr('a.png', name)
                archive.writestr('b.exr', name)
        engine = self.root / 'engine'
        (engine / 'build').mkdir(parents=True)
        (engine / 'scene').mkdir()
        (engine / 'scene' / 'blocks.cpp').write_bytes(b'encoder')
        (engine / 'build' / prepare.host.DAYLIGHT).write_bytes(b'encoder')
        def convert(stream, png, exr, item, library):
            stream.truncate(assets.PAYLOAD_BYTES)
            return {'difusa': [0.1, 0.2, 0.3], 'analise': {'alinhamento': {'correlacao': 1.0}, 'radiancia': {'global': {'p50': 1.0}}, 'fotometria': {'p90Hdr': .5, 'p90Display': .25}}}
        with mock.patch.object(prepare.host, 'ENGINE', engine), mock.patch.object(prepare, '_convert', side_effect=convert) as conversion:
            self.assertFalse(prepare.prepare(sources, 'um')['publicado'])
            result = prepare.prepare(sources, 'dois')
            self.assertTrue(result['publicado'])
            self.assertEqual(len(assets.published_files(result['indice'])), 3)
            self.assertTrue(prepare.prepare(sources, 'um')['reuso'])
            self.assertEqual(conversion.call_count, 2)
            index_before = Path(result['indice']).read_bytes()
            data['selecao'].reverse()
            self.catalog.write_text(json.dumps(data), encoding='utf-8')
            self.assertFalse(prepare.prepare(sources, 'um')['publicado'])
            self.assertEqual(Path(result['indice']).read_bytes(), index_before)
            self.assertTrue(prepare.prepare(sources, 'dois')['publicado'])
            self.assertEqual(conversion.call_count, 2)
            previous = json.loads(Path(result['indice']).read_text(encoding='utf-8'))
            self.assertEqual(previous['panoramas']['um']['ganho'], 2)
            self.assertEqual(previous['panoramas']['um']['ganhoCeu'], 4)
            data['panoramas']['um']['luminanciaAlvo'] = 2
            self.catalog.write_text(json.dumps(data), encoding='utf-8')
            changed = prepare.prepare(sources, 'um')
            self.assertTrue(changed['reuso'])
            self.assertFalse(changed['publicado'])
            self.assertEqual(changed['ganho'], 4)
            self.assertEqual(changed['ganhoCeu'], 8)
            self.assertEqual(Path(result['indice']).read_text(encoding='utf-8'), json.dumps(previous, ensure_ascii=False, sort_keys=True, separators=(',', ':')))
            result = prepare.prepare(sources, 'dois')
            self.assertTrue(result['publicado'])
            updated = json.loads(Path(result['indice']).read_text(encoding='utf-8'))
            self.assertNotEqual(updated['assinatura'], previous['assinatura'])
            self.assertEqual(updated['panoramas']['um']['arquivo'], previous['panoramas']['um']['arquivo'])
            self.assertEqual(updated['panoramas']['um']['ganho'], 4)
            self.assertEqual(updated['panoramas']['um']['ganhoCeu'], 8)
            meta = json.loads((self.build / 'clima' / 'meta' / 'um.json').read_text(encoding='utf-8'))
            self.assertEqual((meta['ganho'], meta['ganhoCeu']), (4, 8))
            self.assertEqual(conversion.call_count, 2)


if __name__ == '__main__':
    unittest.main()
