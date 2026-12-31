"""Testes de geração incremental, atômica e isolamento de pacotes em .umbra/."""
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
from types import SimpleNamespace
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


def _fake_bake(_scene, _plan, _library, output, removed=(), concealed=frozenset(), report_path=None, progress=None):
    if progress:
        progress('Montando a casa', 0.0)
        progress('Calculando a luz', 0.5)
        progress('Gravando a cena', 0.9)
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

    def _add_climate(self, manifest, data):
        climate = self.proj / 'clima' / 'tempo.json'
        climate.parent.mkdir(exist_ok=True)
        climate.write_text(json.dumps(dict(
            formato=1, matrizes=dict(imagem='dia.png', radiante='dia.exr', profundidade='depth.png'),
            panoramas=dict(dia=dict(arquivo='dia.zip')), selecao=[dict(para='dia')],
        )), encoding='utf-8')
        data.update(clima=climate.name, descricao='Catálogo de clima de prova')
        manifest.write_text(json.dumps(data), encoding='utf-8')
        return climate

    def test_build_incremental_force_and_preserves_cover(self):
        umbra = self.proj / '.umbra'
        umbra.mkdir(parents=True, exist_ok=True)
        cover = umbra / 'capa.png'
        cover.write_bytes(b'CAPA')

        patcher, fake_bake, fake_stage, fake_voices = self._patch_generators()
        with patcher:
            shares = []
            first = pack.build(quiet=True, progress=lambda stage, share: shares.append(share))
            self.assertEqual(shares, sorted(shares))
            self.assertEqual(shares[-1], 1.0)
            self.assertTrue(first['ok'])
            self.assertEqual(first['reconstruidos'], ['casa', 'studio', 'audio', 'elenco', 'movimento'])
            self.assertEqual(first['reaproveitados'], [])
            for name in ('casa.vig', 'casa.edit.json', 'casa.estrutura', 'casa.studio', 'audio.pack', 'audio_credits.txt',
                         'elenco.vig', 'elenco_creditos.txt', 'movimento.vig', 'pacotes.json'):
                self.assertTrue((umbra / name).is_file(), name)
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
            shares.clear()
            third = pack.build(quiet=True, progress=lambda stage, share: shares.append(share))
            self.assertEqual((shares[0], shares[-1]), (0.0, 1.0))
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

    def test_interrupted_publication_is_completed_without_preparing_again(self):
        umbra = self.proj / '.umbra'
        patcher, _, _, _ = self._patch_generators()
        with patcher:
            pack.build(quiet=True)

        plan = project.PLAN
        data = json.loads(plan.read_text(encoding='utf-8'))
        data['nota'] = 'outra geometria'
        plan.write_text(json.dumps(data), encoding='utf-8')

        def new_bake(_scene, _plan, _library, output, **_kw):
            _fake_bake(_scene, _plan, _library, output)
            output.write_bytes(b'VG10-NOVO')

        def new_stage(_source, output, **_kw):
            output.write_bytes(b'STUDIO-NOVO')

        real_replace = os.replace

        def interrupted(source, target):
            if Path(target).name == 'casa.studio':
                raise KeyboardInterrupt
            real_replace(source, target)

        patcher, fake_bake, _, _ = self._patch_generators(bake_fn=new_bake, stage_fn=new_stage)
        with patcher:
            with mock.patch.object(pack.os, 'replace', interrupted), self.assertRaises(KeyboardInterrupt):
                pack.build(quiet=True)
            # Metade da geração está no lugar: nada conta como atual.
            self.assertIn('casa', pack.stale())
            fake_bake.bake.reset_mock()
            pack.ensure(announce=False, quiet=True)
            fake_bake.bake.assert_not_called()
            self.assertEqual(pack.stale(), [])
        self.assertEqual((umbra / 'casa.vig').read_bytes(), b'VG10-NOVO')
        self.assertEqual((umbra / 'casa.studio').read_bytes(), b'STUDIO-NOVO')
        self.assertEqual([*umbra.glob('.build-*'), *umbra.glob('.publish-*')], [])
        self.assertFalse((umbra / 'publicacao.json').exists())

    def test_gameplay_in_the_plan_does_not_bake_the_house_again(self):
        patcher, fake_bake, _, _ = self._patch_generators()
        with patcher:
            pack.build(quiet=True)
            data = json.loads(project.PLAN.read_text(encoding='utf-8'))
            data.setdefault('studio', {})['rules'] = {'vitoria': {}}
            project.PLAN.write_text(json.dumps(data), encoding='utf-8')
            self.assertEqual(pack.build(quiet=True)['reconstruidos'], ['studio'])
            data['studio']['removed'] = {'A/cadeira': True}
            project.PLAN.write_text(json.dumps(data), encoding='utf-8')
            self.assertIn('casa', pack.build(quiet=True)['reconstruidos'])

    def test_house_reuses_packages_with_climate_but_rebuilds_for_a_new_plan_path(self):
        manifest = self.proj / 'projeto.json'
        data = json.loads(manifest.read_bytes())
        patcher, fake_bake, fake_stage, fake_voices = self._patch_generators()
        with patcher:
            first = pack.build(quiet=True)
            self.assertIn('casa', first['reconstruidos'])
            self.assertIn('studio', first['reconstruidos'])
            plan = project.PLAN
            outputs = [project.BUILD / name for name in ('casa.vig', 'casa.studio')]
            inodes = [path.stat().st_ino for path in outputs]
            state_path = project.BUILD / pack.STATE_FILE
            saved_state = state_path.read_bytes()
            fake_bake.bake.reset_mock()
            fake_stage.build.reset_mock()

            climate = self._add_climate(manifest, data)
            reused = pack.build(quiet=True)
            self.assertEqual(project.climate_path(), climate)
            self.assertEqual(reused['reconstruidos'], [])
            self.assertIn('casa', reused['reaproveitados'])
            self.assertIn('studio', reused['reaproveitados'])
            self.assertEqual([path.stat().st_ino for path in outputs], inodes)
            self.assertEqual(state_path.read_bytes(), saved_state)
            fake_bake.bake.assert_not_called()
            fake_stage.build.assert_not_called()
            fake_voices.build_pack.assert_not_called()

            # O mesmo arquivo com outro nome isola a mudança de caminho da mudança de conteúdo.
            renamed = plan.with_name('outra-planta.json')
            renamed.hardlink_to(plan)
            data['planta'] = renamed.name
            manifest.write_text(json.dumps(data), encoding='utf-8')
            rebuilt = pack.build(quiet=True)
            self.assertEqual(rebuilt['reconstruidos'], ['casa', 'studio'])
            self.assertEqual(project.PLAN, renamed)
            fake_bake.bake.assert_called_once()
            fake_stage.build.assert_called_once()
            self.assertEqual(sys.modules['house'].load.call_args.args[0], renamed)
            self.assertEqual(fake_stage.build.call_args.args[0], renamed)
            previous = json.loads(saved_state)['pacotes']
            current = json.loads(state_path.read_bytes())['pacotes']
            for pkg in ('casa', 'studio'):
                self.assertNotEqual(current[pkg]['digest'], previous[pkg]['digest'], pkg)

    def test_world_content_is_published_over_the_same_base(self):
        import editing
        import pantry
        import studio
        import world_sources

        manifest = self.proj / 'projeto.json'
        data = json.loads(manifest.read_text(encoding='utf-8'))
        data.pop('bairro', None)
        data.pop('veiculo', None)
        data['mundo'] = 'mundo.json'
        manifest.write_text(json.dumps(data), encoding='utf-8')
        world = self.proj / 'cenas' / 'mundo.json'
        scene = dict(format=1, buildings=[], studio={}, world=dict(
            format=1, id='solo', enabled=True, material='grounds_earth', spawn=[16, 16],
            grid=dict(origin=[0, 0], size=[32, 32], spacing=1, region=32),
            base=dict(kind='flat', height=0), layers=[],
        ))
        world.write_text(json.dumps(scene), encoding='utf-8')
        creatures = self.proj / 'criaturas'
        creatures.mkdir(exist_ok=True)
        (creatures / 'bicho.json').write_text('{"passo": 1}', encoding='utf-8')

        # As fontes já existem antes das assinaturas; depois muda só a seleção do veículo.
        models = self.proj / 'modelos'
        models.mkdir(exist_ok=True)
        model = models / 'caminhonete.glb'
        chunk = json.dumps(dict(asset=dict(version='2.0'), scenes=[dict(nodes=[0])], nodes=[{}])).encode()
        chunk += b' ' * (-len(chunk) % 4)
        model.write_bytes(struct.pack('<4s3I4s', b'glTF', 2, 20 + len(chunk), len(chunk), b'JSON') + chunk)
        profile = model.with_suffix('.json')
        profile.write_text(json.dumps(dict(
            formato=1, modelo=model.name, posicao=[0, 0, 0],
            volume=dict(centro=[0, 0], meias=[2, 1], base=0, topo=1.5), vidro=[], partes=[],
        )), encoding='utf-8')

        def digests():
            return pack._digest_world(dependencies=True), pack._digest_world()

        project.refresh()
        base, published = digests()
        doc = editing.Document(world, neighborhood=True)
        plans = pantry.plan_signatures(doc)
        key = pantry.content(doc, None, studio.contents(doc.data), plans=plans)
        library = self.fake_engine_build / pack.DAYLIGHT
        shelf = pantry.Pantry(project.BUILD / 'dev' / 'pacotes', library)
        name = shelf.name(key, regional=True)
        index = dict(layers=[], stamps=[], recipes={})
        sources = world_sources.files(doc, index)
        self.assertIn(str(manifest), sources)
        self.assertEqual(world_sources.changes(sources), {})

        # Registra uma base compatível sem acionar o produtor geométrico real.
        snapshot = project.BUILD / 'dev' / 'mundo-base.json'
        snapshot.parent.mkdir(parents=True, exist_ok=True)
        snapshot.write_bytes(world.read_bytes())
        _fake_bake(None, None, library, project.BUILD / 'casa.vig')
        _fake_stage(world, project.BUILD / 'casa.studio')
        state = {'pacotes': {'casa': dict(
            digest=published, dependencies=base, plans=plans, source=pack._sha256_file(snapshot),
            saidas=pack._record_outputs('casa', project.BUILD),
        )}}

        climate = self._add_climate(manifest, data)
        self.assertEqual(project.read_manifest(self.proj, require_files=True)['CLIMATE'], climate)
        project.refresh()
        self.assertEqual(digests(), (base, published))
        self.assertEqual(shelf.name(key, regional=True), name)
        self.assertEqual(world_sources.files(doc, index), sources)
        self.assertEqual(world_sources.changes(sources), {})
        previous, changed_plans = pack._previous_base(doc, state, base, plans)
        self.assertEqual(previous.data, doc.data)
        self.assertEqual(changed_plans, set())

        state['pacotes']['casa']['dependencies'] = 'assinatura-opaca'
        self.assertIsNone(pack._previous_base(doc, state, base, plans))
        self.assertEqual(state['pacotes']['casa']['dependencies'], 'assinatura-opaca')

        changes = (
            lambda: world.write_text(json.dumps(dict(scene, studio={'rules': {'x': {}}})), encoding='utf-8'),
            lambda: (creatures / 'bicho.json').write_text('{"passo": 2}', encoding='utf-8'),
        )
        for change in changes:
            change()
            after = digests()
            self.assertEqual(after[0], base)
            self.assertNotEqual(after[1], published)
            published = after[1]

        data['veiculo'] = profile.relative_to(self.proj).as_posix()
        manifest.write_text(json.dumps(data), encoding='utf-8')
        changed = world_sources.changes(sources)
        self.assertEqual(set(changed), {manifest})
        self.assertNotEqual(changed[manifest], sources[str(manifest)])
        new_sources = world_sources.files(doc, index)
        self.assertEqual(changed[manifest], new_sources[str(manifest)])
        self.assertIn(str(profile), new_sources)
        self.assertIn(str(model), new_sources)
        after = digests()
        self.assertEqual(after[0], base)
        self.assertNotEqual(after[1], published)
        self.assertNotEqual(shelf.name(key, regional=True), name)
        library.write_bytes(b'OUTRA')
        self.assertNotEqual(digests()[0], base)

    def _world_sky_fixture(self, *, allow_rebuild=False):
        import numpy as np

        import bake
        import neighborhood
        import sectors
        import sky_pages
        import stage
        import world_delta
        import world_sources

        manifest = self.proj / 'projeto.json'
        data = json.loads(manifest.read_bytes())
        data.pop('bairro', None)
        data.pop('veiculo', None)
        data['mundo'] = 'mundo.json'
        manifest.write_text(json.dumps(data), encoding='utf-8')
        world = self.proj / 'cenas' / 'mundo.json'
        world.write_text(json.dumps(dict(format=1, buildings=[], studio={}, world=dict(
            format=1, id='solo', enabled=True, material='grounds_earth', spawn=[16, 16],
            grid=dict(origin=[0, 0], size=[32, 32], spacing=1, region=32),
            base=dict(kind='flat', height=0), layers=[],
        ))), encoding='utf-8')

        engine = self.root / 'engine'
        code = engine / 'scene'
        code.mkdir(parents=True)
        for name in ('bake.py', 'sky_pages.py', 'valley.py', 'blocks.cpp'):
            (code / name).write_bytes(b'fixture v1\n')
        hdr = engine / 'assets' / 'Source' / 'vale.hdr'
        hdr.parent.mkdir(parents=True)
        hdr.write_bytes(b'HDR v1\n')
        self.enterContext(mock.patch.object(pack, 'SCENE', code))
        self.enterContext(mock.patch.object(pack, 'ENGINE', engine))
        self.enterContext(mock.patch.object(sky_pages, 'HDR_SKY', hdr))
        self.enterContext(mock.patch.object(bake, 'PANORAMA_SIZE', (32, 16)))

        page_bytes = bake.texture_bytes(*bake.PANORAMA_SIZE)
        pixels = [bytes([n]) * page_bytes for n in (11, 22, 33)]
        build = self.proj / '.umbra'
        sky = SimpleNamespace(
            code=code, hdr=hdr, pixels=pixels, page_bytes=page_bytes, build=build, package=build / 'casa.vig',
            attachments=('casa.edit.json', 'casa.estrutura', 'casa.sectors', 'casa.texhi', 'casa.studio',
                         'dev/mundo-base.json'),
        )
        self.enterContext(mock.patch.object(sky_pages, 'pages', side_effect=lambda _cache, _library: tuple(pixels)))

        def write_world(doc, _impacts, output, library, **_kwargs):
            layers = [f'camada {i}' for i in range(8)]
            resident = 7
            mesh = bake.make_mesh(np.array([[0, 0, 0], [0, 0, 1], [1, 0, 0]], dtype='<f4'),
                                  np.tile([0., 1., 0.], (3, 1)), np.zeros((3, 2)), 0, 1., [[0, 1, 2]])
            with output.open('w+b') as file:
                file.write(bake.HEADER.pack(
                    bake.MAGIC, 3, 3, 3, len(layers), bake.LAYER_SIZE,
                    0., 3., 4., 0., 0., 0., 0., 3., 0., *((0., 1., 0.) * 3), 70.,
                    4, 1, 2, 2, 2, resident, 0, 0, 0, 0., 0.,
                ))
                file.write(bytes(52))
                for i in range(4):
                    file.write(struct.pack('<8f', i, 0., .5, .5, 1., 0., 0., 1.))
                file.write(bake.draw_batches([mesh], (), 0))
                file.write(struct.pack('<4s2I6f', b'NAV1', 1, 0, -1., -1., 1., 1., -.1, 0.))
                file.write(bake.light_table([(0., 0., 0, 2, 2)], []))
                file.write(mesh.vertices)
                file.write(mesh.indices)
                # As páginas de material mantêm seus tamanhos reais sem preencher a fixture.
                file.seek(2 * (resident * bake.LAYER_BYTES + bake.THUMBNAIL_BYTES), os.SEEK_CUR)
                file.write(struct.pack('<192f', *([.125] * 192)))
                sky.offset = file.tell()
                for page in sky_pages.pages(None, library):
                    file.write(page)
                file.write(b'\x51')
                size = file.truncate(file.tell() - 1 + 2 * bake.LAYER_BYTES)
                file.seek(0)
                digest = bake.structure_digest(size, file.read(bake.STRUCTURE_HEAD_BYTES))
            index = dict(bytes=size, layers=layers)
            index['source_stamps'] = world_sources.files(doc, index)
            output.with_suffix('.edit.json').write_bytes(bake.encode(index))
            output.with_suffix('.estrutura').write_bytes(bake.encode(dict(
                magic='EST1', version=1, package_bytes=size, package_digest=digest,
                materials=[], houses=[], static=[],
            )))
            with output.with_suffix('.sectors').open('wb') as file:
                sectors.write(file, [sectors.Chunk((0, 0), sectors.BASE, [(0, mesh)])], size, modern=True)
            with output.with_suffix('.texhi').open('wb') as file:
                side = 2 * bake.LAYER_SIZE
                start = bake.HIGH_PAGES_HEADER.size + bake.HIGH_PAGES_ROW.size
                pair_bytes = 2 * bake.texture_bytes(side, side)
                file.write(bake.HIGH_PAGES_HEADER.pack(b'TXH1', 1, size, digest.encode('ascii')))
                file.write(bake.HIGH_PAGES_ROW.pack(resident, side, start, pair_bytes))
                file.truncate(start + pair_bytes)
            output.with_suffix('.studio').write_bytes(stage.block({'height_grid': {}}) + struct.pack('<II', 0, 0))

        sky.rebuild = self.enterContext(mock.patch.object(neighborhood, 'build', side_effect=write_world))
        self.enterContext(mock.patch.object(world_delta, 'publish',
                                            side_effect=AssertionError('delta não deve publicar esta fixture')))
        pack.build(quiet=True)
        sky.rebuild.reset_mock()
        if not allow_rebuild:
            sky.rebuild.side_effect = AssertionError('a troca isolada não pode reconstruir o mundo')
        return sky

    def _world_sky_read_pages(self, sky, file):
        file.seek(sky.offset)
        return tuple(file.read(sky.page_bytes) for _ in range(3))

    def _world_sha(self, path, start, length):
        digest = hashlib.sha256()
        with path.open('rb') as file:
            file.seek(start)
            while length:
                block = file.read(min(length, 1024 * 1024))
                self.assertTrue(block, f'{path.name}: arquivo truncado durante a leitura')
                digest.update(block)
                length -= len(block)
        return digest.hexdigest()

    def _world_artifacts(self, sky, names):
        artifacts = {}
        for name in names:
            path = sky.build / name
            info = path.stat()
            artifacts[name] = (info.st_ino, info.st_size, self._world_sha(path, 0, info.st_size))
        return artifacts

    def test_world_sky_only_publication(self):
        sky = self._world_sky_fixture()
        original = tuple(sky.pixels)
        end = sky.offset + 3 * sky.page_bytes
        size = sky.package.stat().st_size
        prefix = self._world_sha(sky.package, 0, sky.offset)
        suffix = self._world_sha(sky.package, end, size - end)
        attachments = self._world_artifacts(sky, sky.attachments)
        state = sky.build / pack.STATE_FILE

        (sky.code / 'valley.py').write_bytes(b'vale v2\n')
        sky.pixels[1] = b'\x72' * sky.page_bytes
        needed = pack.stale()
        self.assertEqual(needed, ['casa'])
        self.assertFalse(pack.lacks_base(needed))
        with sky.package.open('rb') as previous:
            inode = os.fstat(previous.fileno()).st_ino
            result = pack.build(quiet=True, editor=True)
            self.assertEqual(result['reconstruidos'], ['casa'])
            self.assertEqual(result['panorama']['paginas'], [1])
            self.assertEqual(self._world_sky_read_pages(sky, previous), original)
        with sky.package.open('rb') as current:
            self.assertEqual(self._world_sky_read_pages(sky, current), tuple(sky.pixels))
        self.assertNotEqual(sky.package.stat().st_ino, inode)
        self.assertEqual(sky.package.stat().st_size, size)
        self.assertEqual(self._world_sha(sky.package, 0, sky.offset), prefix)
        self.assertEqual(self._world_sha(sky.package, end, size - end), suffix)
        self.assertEqual(self._world_artifacts(sky, sky.attachments), attachments)

        unchanged = self._world_artifacts(sky, ('casa.vig', *sky.attachments))
        before = state.read_bytes()
        sky.hdr.write_bytes(b'HDR v2, mesmos pixels\n')
        result = pack.build(quiet=True)
        self.assertEqual(result['reconstruidos'], ['casa'])
        self.assertEqual(result['panorama']['paginas'], [])
        self.assertEqual(self._world_artifacts(sky, unchanged), unchanged)
        after = state.read_bytes()
        self.assertNotEqual(after, before)
        self.assertEqual(pack.build(quiet=True)['reconstruidos'], [])
        self.assertEqual(state.read_bytes(), after)

    def test_world_sky_legacy_and_mixed_changes_rebuild(self):
        sky = self._world_sky_fixture(allow_rebuild=True)
        state = sky.build / pack.STATE_FILE
        legacy = json.loads(state.read_bytes())
        casa = legacy['pacotes']['casa']
        for field in ('without_sky', 'sky', 'integrity'):
            del casa[field]
        casa['dependencies'] = 'assinatura-opaca'
        state.write_text(json.dumps(legacy), encoding='utf-8')

        for mixed, pixel in ((False, 44), (True, 55)):
            with self.subTest(mixed=mixed):
                if mixed:
                    (sky.code / 'bake.py').write_bytes(b'geometria v2\n')
                sky.hdr.write_bytes(f'HDR {pixel}\n'.encode())
                sky.pixels[2] = bytes([pixel]) * sky.page_bytes
                needed = pack.stale()
                self.assertEqual(needed, ['casa'])
                self.assertTrue(pack.lacks_base(needed))
                paths = [sky.build / name for name in ('casa.vig', *sky.attachments)]
                before = [path.stat().st_ino for path in paths]
                sky.rebuild.reset_mock()
                result = pack.build(quiet=True)
                self.assertEqual(result['reconstruidos'], ['casa'])
                self.assertNotIn('panorama', result)
                for path, inode in zip(paths, before, strict=True):
                    self.assertNotEqual(path.stat().st_ino, inode, path.name)
                with sky.package.open('rb') as file:
                    self.assertEqual(self._world_sky_read_pages(sky, file), tuple(sky.pixels))
                self.assertEqual(pack.build(quiet=True)['reconstruidos'], [])
                sky.rebuild.assert_called_once()

    def test_linked_copy_does_not_change_a_world_source(self):
        import world_sources

        source = self.proj / 'fonte.glb'
        source.write_bytes(b'glTF')
        stamps = {str(source): world_sources.stamp(source)}
        os.link(source, self.proj / 'copia.glb')
        self.assertEqual(world_sources.changes(stamps), {})
        source.write_bytes(b'glTF novo')
        self.assertEqual(set(world_sources.changes(stamps)), {source})

    def test_world_sky_refuses_corruption_and_stale_revision(self):
        import sky_pages
        from structure import Invalid

        sky = self._world_sky_fixture()
        names = (pack.STATE_FILE, 'casa.vig', *sky.attachments)

        def assert_preserved(expected):
            self.assertEqual(self._world_artifacts(sky, names), expected)
            self.assertFalse((sky.build / 'publicacao.json').exists())
            self.assertEqual([*sky.build.glob('.build-*'), *sky.build.glob('.publish-*')], [])

        published = self._world_artifacts(sky, names)
        sky.hdr.write_bytes(b'HDR v2\n')
        replacement = b'\x72' * sky.page_bytes
        sky.pixels[1] = replacement[:-1]
        with self.assertRaisesRegex(Invalid, 'tamanho inválido de página'):
            pack.build(quiet=True)
        assert_preserved(published)
        sky.pixels[1] = replacement

        def concurrent_pages(_cache, _library):
            sky.hdr.write_bytes(b'HDR v3 durante o preparo\n')
            return tuple(sky.pixels)

        with mock.patch.object(sky_pages, 'pages', side_effect=concurrent_pages):
            with self.assertRaisesRegex(ValueError, 'mudou durante o preparo'):
                pack.build(quiet=True)
        assert_preserved(published)
        result = pack.build(quiet=True)
        self.assertEqual(result['panorama']['paginas'], [1])
        with sky.package.open('rb') as file:
            self.assertEqual(self._world_sky_read_pages(sky, file), tuple(sky.pixels))

        damaged = sky.build / 'casa.texhi'
        with damaged.open('r+b') as file:
            file.seek(-1, os.SEEK_END)
            last = file.read(1)[0]
            file.seek(-1, os.SEEK_END)
            file.write(bytes([last ^ 1]))
        corrupted = self._world_artifacts(sky, names)
        sky.hdr.write_bytes(b'HDR v4\n')
        sky.pixels[0] = b'\x73' * sky.page_bytes
        with self.assertRaisesRegex(Invalid, 'integridade'):
            pack.build(quiet=True)
        assert_preserved(corrupted)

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
