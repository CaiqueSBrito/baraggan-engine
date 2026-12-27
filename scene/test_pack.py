"""Testes de geração incremental, atômica e isolamento de pacotes em .umbra/."""
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import live
import pack
import project
import projects

SCENE_DIR = Path(__file__).resolve().parent
# Pacotes livres de engine/build/livre, que o projeto herda quando não tem elenco nem sons.
_LIVRE_FILES = {
    'elenco.vig': b'ELENCO-LIVRE',
    'elenco_creditos.txt': b'CREDITOS-ELENCO-LIVRE',
    'movimento.vig': b'MOVIMENTO-LIVRE',
    'audio.pack': b'AUDIO-LIVRE',
    'audio_credits.txt': b'CREDITOS-AUDIO-LIVRE',
}


def _fake_bake(_scene, _plan, _library, output, removed=(), report_path=None, progress=None):
    if progress:
        progress('Assando cena', 0.5)
    output.write_bytes(b'VG10-FAKE')
    output.with_suffix('.edit.json').write_text(json.dumps({'bytes': 9, 'layout': 'abc', 'objects': []}), encoding='utf-8')
    output.with_suffix('.estrutura').write_text('{}', encoding='utf-8')
    if report_path is not None:
        Path(report_path).parent.mkdir(parents=True, exist_ok=True)
        Path(report_path).write_text('{}\n', encoding='utf-8')


def _fake_stage(_source, output, root='A', neighborhood=False):
    output.write_bytes(b'STUDIO-FAKE')


def _fake_voices(_catalog, output, **_kw):
    output.write_bytes(b'AUDIO-FAKE')
    output.with_name('audio_credits.txt').write_text('creditos\n', encoding='utf-8')
    output.with_name('dialogue.inc').write_text('// temporario\n', encoding='utf-8')


class PackTests(unittest.TestCase):
    def setUp(self):
        self.tmp = TemporaryDirectory(prefix='test-pack-')
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name).resolve()
        self.cfg = self.root / 'config'
        self.proj = self.root / 'MeuProjeto'
        self.fake_engine_build = self.root / 'engine_build'
        self.fake_engine_build.mkdir()
        (self.fake_engine_build / 'libdaylight.so').write_bytes(b'SO')
        with mock.patch.dict(os.environ, {'XDG_CONFIG_HOME': str(self.cfg)}):
            projects.create('MeuProjeto', self.root, 'casa', register=False)
        self.env_patch = mock.patch.dict(os.environ, {'UMBRA_PROJECT': str(self.proj)})
        self.env_patch.start()
        self.addCleanup(self.env_patch.stop)
        self.build_patch = mock.patch.object(pack, 'ENGINE_BUILD', self.fake_engine_build)
        self.build_patch.start()
        self.addCleanup(self.build_patch.stop)
        self.livre = self.fake_engine_build / 'livre'
        self.livre.mkdir()
        for name, content in _LIVRE_FILES.items():
            (self.livre / name).write_bytes(content)
        self.livre_patch = mock.patch.object(pack, 'LIVRE', self.livre)
        self.livre_patch.start()
        self.addCleanup(self.livre_patch.stop)

    def _patch_generators(self, *, bake_fn=_fake_bake, stage_fn=_fake_stage, voices_fn=_fake_voices):
        fake_bake = mock.MagicMock(bake=mock.MagicMock(side_effect=bake_fn))
        fake_house = mock.MagicMock(
            read_json=mock.MagicMock(return_value={}),
            load=mock.MagicMock(return_value={}),
        )
        fake_stage = mock.MagicMock(build=mock.MagicMock(side_effect=stage_fn))
        fake_voices = mock.MagicMock(build_pack=mock.MagicMock(side_effect=voices_fn))
        return mock.patch.dict(sys.modules, {
            'bake': fake_bake,
            'house': fake_house,
            'stage': fake_stage,
            'voices': fake_voices,
        }), fake_bake, fake_stage, fake_voices

    def test_build_incremental_force_and_preserves_cover(self):
        umbra = self.proj / '.umbra'
        umbra.mkdir(parents=True, exist_ok=True)
        cover = umbra / 'capa.png'
        cover.write_bytes(b'CAPA')

        patcher, fake_bake, fake_stage, fake_voices = self._patch_generators()
        with patcher:
            first = pack.build(quiet=True)
            self.assertTrue(first['ok'])
            self.assertEqual(first['reconstruidos'], ['casa', 'studio', 'audio', 'elenco', 'movimento'])
            self.assertEqual(first['reaproveitados'], [])
            for name in ('casa.vig', 'casa.edit.json', 'casa.estrutura', 'casa.studio', 'audio.pack', 'audio_credits.txt',
                         'elenco.vig', 'elenco_creditos.txt', 'movimento.vig', 'pacotes.json'):
                self.assertTrue((umbra / name).is_file(), name)
            self.assertFalse((umbra / 'dialogue.inc').exists())
            self.assertEqual(cover.read_bytes(), b'CAPA')
            self.assertEqual(list(umbra.glob('.build-*')), [])

            # Segunda chamada sem mudanças reaproveita os 3 pacotes rapidamente.
            fake_bake.bake.reset_mock()
            fake_stage.build.reset_mock()
            fake_voices.build_pack.reset_mock()
            second = pack.build(quiet=True)
            self.assertEqual(second['reconstruidos'], [])
            self.assertEqual(second['reaproveitados'], ['casa', 'studio', 'audio', 'elenco', 'movimento'])
            self.assertLess(second['duracao_s'], 3.0)
            fake_bake.bake.assert_not_called()
            fake_stage.build.assert_not_called()
            fake_voices.build_pack.assert_not_called()

            # Alterar uma entrada de áudio refaz apenas audio.
            voice_file = self.proj / 'vozes' / 'fala_teste.ogg'
            voice_file.write_bytes(b'OGG-1')
            third = pack.build(quiet=True)
            self.assertEqual(third['reconstruidos'], ['audio'])
            self.assertEqual(third['reaproveitados'], ['casa', 'studio', 'elenco', 'movimento'])
            fake_bake.bake.assert_not_called()
            fake_stage.build.assert_not_called()
            fake_voices.build_pack.assert_called_once()

            # --force refaz os 3 pacotes.
            fake_voices.build_pack.reset_mock()
            forced = pack.build(force=True, quiet=True)
            self.assertEqual(forced['reconstruidos'], ['casa', 'studio', 'audio', 'elenco', 'movimento'])
            self.assertEqual(forced['reaproveitados'], [])
            fake_bake.bake.assert_called_once()
            fake_stage.build.assert_called_once()
            fake_voices.build_pack.assert_called_once()

    def test_failure_leaves_no_partial_files_or_staging(self):
        umbra = self.proj / '.umbra'

        def failing_voices(_catalog, _output, **_kw):
            raise RuntimeError('falha simulada no áudio')

        # Um som do projeto faz o áudio deixar de ser o livre, então o gerador roda e falha.
        (self.proj / 'vozes' / 'fala_teste.ogg').write_bytes(b'OGG-1')
        patcher, _, _, _ = self._patch_generators(voices_fn=failing_voices)
        with patcher:
            with self.assertRaisesRegex(RuntimeError, 'falha simulada'):
                pack.build(quiet=True)
        for name in ('casa.vig', 'casa.edit.json', 'casa.estrutura', 'casa.studio', 'audio.pack', 'audio_credits.txt',
                     'elenco.vig', 'movimento.vig', 'pacotes.json'):
            self.assertFalse((umbra / name).exists(), name)
        self.assertEqual(list(umbra.glob('.build-*')), [])

    def test_project_without_cast_or_sounds_links_free_packages(self):
        umbra = self.proj / '.umbra'
        patcher, _, fake_stage, fake_voices = self._patch_generators()
        with patcher:
            first = pack.build(quiet=True)
            self.assertEqual(first['reconstruidos'], ['casa', 'studio', 'audio', 'elenco', 'movimento'])
            for name, content in _LIVRE_FILES.items():
                self.assertEqual((umbra / name).read_bytes(), content, name)
            fake_stage.build.reset_mock()
            fake_voices.build_pack.assert_not_called()
            second = pack.build(quiet=True)
            self.assertEqual(second['reconstruidos'], [])
            self.assertEqual(second['reaproveitados'], ['casa', 'studio', 'audio', 'elenco', 'movimento'])
            fake_stage.build.assert_not_called()
            fake_voices.build_pack.assert_not_called()

    def test_changing_project_sound_rebuilds_only_audio(self):
        sons = self.proj / 'sons'
        sons.mkdir()
        (sons / 'sons.json').write_text(json.dumps({
            'licenses': {'proprio': 'Licença do projeto'},
            'effects': [{'name': 'porta', 'source': 'porta.ogg', 'license': 'proprio'}],
        }), encoding='utf-8')
        (sons / 'porta.ogg').write_bytes(b'OGG-1')
        patcher, _, fake_stage, fake_voices = self._patch_generators()
        with patcher:
            first = pack.build(quiet=True)
            self.assertEqual(first['reconstruidos'], ['casa', 'studio', 'audio', 'elenco', 'movimento'])
            fake_stage.build.reset_mock()
            fake_voices.build_pack.reset_mock()

            (sons / 'porta.ogg').write_bytes(b'OGG-2-MAIOR')
            second = pack.build(quiet=True)
            self.assertEqual(second['reconstruidos'], ['audio'])
            self.assertEqual(second['reaproveitados'], ['casa', 'studio', 'elenco', 'movimento'])
            fake_stage.build.assert_not_called()
            fake_voices.build_pack.assert_called_once()

    def test_changing_movements_rebuilds_only_studio(self):
        import cast

        patcher, _, fake_stage, _ = self._patch_generators()
        with patcher:
            first = pack.build(quiet=True)
            self.assertEqual(first['reconstruidos'], ['casa', 'studio', 'audio', 'elenco', 'movimento'])

        # Projeto que usava elenco livre cria elenco/elenco.json só com movements (fora do mock de `bake`).
        cast.set_movement('m1', name='Mov 1', add_states=['Cansado=Old'])
        with patcher:
            fake_stage.build.reset_mock()
            second = pack.build(quiet=True)
            self.assertEqual(second['reconstruidos'], ['studio'])
            self.assertEqual(second['reaproveitados'], ['casa', 'audio', 'elenco', 'movimento'])
            fake_stage.build.assert_called_once()

        # Alterar movimento num elenco/elenco.json já existente também refaz só studio.
        cast.set_movement('m1', add_states=['Tonto=InTheDark'])
        with patcher:
            fake_stage.build.reset_mock()
            third = pack.build(quiet=True)
            self.assertEqual(third['reconstruidos'], ['studio'])
            self.assertEqual(third['reaproveitados'], ['casa', 'audio', 'elenco', 'movimento'])
            fake_stage.build.assert_called_once()

        # bundle_motion deixa cena sem movement intocada e embute @id quando há movement.
        plain = {'A/npc/1': {'depth': 0.1}}
        self.assertEqual(cast.bundle_motion(plain), plain)
        with_mov = {'A/npc/1': {'movement': 'm1'}}
        bundled = cast.bundle_motion(with_mov)
        self.assertIn('@m1', bundled)
        self.assertEqual(bundled['@m1']['name'], 'Mov 1')

    def test_live_address_changes_per_project(self):
        other = self.root / 'OutroProjeto'
        with mock.patch.dict(os.environ, {'XDG_CONFIG_HOME': str(self.cfg)}):
            projects.create('OutroProjeto', self.root, 'casa', register=False)
        with mock.patch.dict(os.environ, {'UMBRA_PROJECT': str(self.proj)}):
            addr_a = live._address()
        with mock.patch.dict(os.environ, {'UMBRA_PROJECT': str(other)}):
            addr_b = live._address()
        self.assertNotEqual(addr_a, addr_b)

    def test_import_without_numpy(self):
        proc = subprocess.run(
            [sys.executable, '-c', "import sys; sys.modules['numpy'] = None; import pack"],
            cwd=SCENE_DIR,
            capture_output=True,
            text=True,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)


if __name__ == '__main__':
    unittest.main()
