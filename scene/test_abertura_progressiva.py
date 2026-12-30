"""Abertura progressiva: prévia só da sessão, edição antes da cena completa, cancelamento e reabertura."""
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest import mock

SCENE = Path(__file__).resolve().parent
HOUSE = SCENE.parent / 'templates' / 'casa'
AREA = [-24., -24., -8., -8.]


def world_project(folder):
    """Duas casas do modelo num terreno plano: o menor projeto com mundo."""
    shutil.copytree(HOUSE, folder, ignore=shutil.ignore_patterns('.umbra'))
    descriptor = json.loads((folder / 'projeto.json').read_text(encoding='utf-8'))
    (folder / 'projeto.json').write_text(json.dumps(dict(descriptor, mundo='mundo.json')), encoding='utf-8')
    buildings = [dict(id=key, classification='playable', position=[x, 0, 0], plan='plan.json')
                 for key, x in (('A', 0), ('B', 40))]
    world = dict(format=1, id='mundo', enabled=True, material='grounds_earth', spawn=[-40, -40],
                 grid=dict(origin=[-128., -128.], size=[256, 256], spacing=1, region=32),
                 base=dict(kind='flat', height=0),
                 layers=[dict(id=key, stage=stage, enabled=True, delta={})
                         for key, stage in (('escultura', 'sculpt'), ('acabamento', 'finish'))])
    (folder / 'cenas' / 'mundo.json').write_text(json.dumps(dict(format=1, buildings=buildings, world=world)),
                                                 encoding='utf-8')


def roteiro():
    """Conversa da janela com uma sessão de verdade, no projeto de `UMBRA_PROJECT`."""
    import bake
    import editor
    import pack
    import project
    import studio

    published = project.BUILD / 'casa.vig'
    assert pack.lacks_base(pack.stale())
    pack.build(quiet=True, editor=True, scene=False)
    assert pack.stale() == ['casa'], 'só o mundo deve faltar após o preparo inicial'
    assert not published.exists()

    def session():
        directory = TemporaryDirectory(prefix='.sessao-', dir=project.BUILD)
        return directory, editor.Session(Path(directory.name), progressive=not pack.world_current())

    def show(current, command='show'):
        view = current.view
        body = dict(studio=studio.contents(view.document.data))
        response = current.request(command, view.active, [json.dumps(body).encode() + b'\n'])
        size, = struct.unpack_from('<I', response)
        return json.loads(response[4:4+size])

    place = editor.starting_place()
    directory, first = session()
    with directory, first:
        assert first.enter(place, wait=True) is not None
        assert first.view.package.partial, 'sem base pronta, a primeira vista é a prévia'
        with first.view.package.path.open('rb') as stream:
            header = bake.HEADER.unpack(stream.read(bake.HEADER.size))
        assert 7 <= header[30] < header[4], 'o leitor VG10 exige camadas residentes e em streaming'
        assert first.final is not None, 'a cena completa é pedida em segundo plano'
    assert not published.exists(), 'fechar durante o preparo não publica nada'

    directory, current = session()
    with directory, current:
        assert current.enter(place, wait=True) is not None
        data = show(current)
        assert data['partial'] and data['base'] == 'preparando' and not data['pending'], data.get('base')
        assert data['height_grid']['nx'] < 256 and data['height_grid']['nz'] < 256

        # Edita e grava sobre a prévia.
        view = current.view
        body = studio.contents(view.document.data)
        body = dict(body, spatial=dict(regions=dict(prova=AREA)))
        current.request('apply', view.active, [json.dumps(dict(studio=body)).encode() + b'\n'])
        view = current.view
        assert studio.contents(view.document.data)['spatial']['regions']['prova'] == AREA
        assert view.document.own(current.author)['undo'] == 1

        assert view.base.finished.wait(600) and not view.base.error, view.base.error
        data = show(current)
        view = current.view
        assert 'partial' not in data and 'base' not in data and not view.package.partial
        assert data['height_grid']['nx'] == data['height_grid']['nz'] == 256
        assert data['studio']['spatial']['regions']['prova'] == AREA, 'a base velha não desfaz a edição'
        assert view.document.own(current.author)['undo'] == 1, 'o histórico atravessa a troca'
        current.request('undo', view.active, [])
        data = show(current)
        assert 'spatial' not in data['studio'] or not data['studio']['spatial'].get('regions')
    assert published.is_file() and published.stat().st_size

    # Reabre: a gravação desfeita volta ao documento publicado ou a uma base guardada, sem prévia.
    directory, reopened = session()
    with directory, reopened:
        assert reopened.enter(place, wait=True) is not None
        assert not reopened.view.package.partial, 'base pronta não volta a passar pela prévia'


class PreviewTests(unittest.TestCase):
    def test_region_frames_every_lot(self):
        import editor
        outdoors = SimpleNamespace(lots={'A': (-10., -4., 2., 8.)}, scenery={'B': (20., 0., 30., 6.)}, streets=[])
        x, z, radius = editor.visible_region(SimpleNamespace(outdoors=outdoors))
        for px, pz in ((-10., -4.), (30., 8.), (-10., 8.), (30., -4.)):
            self.assertLess(((px-x)**2 + (pz-z)**2)**.5, radius)

    def test_scattered_lots_keep_the_region_small_and_on_a_building(self):
        import editor
        lots = {'A': (0., 0., 10., 10.), 'B': (900., 0., 910., 10.), 'C': (2000., 0., 2010., 10.)}
        outdoors = SimpleNamespace(lots=lots, scenery={}, streets=[])
        self.assertEqual(editor.visible_region(SimpleNamespace(outdoors=outdoors)),
                         [905., 5., editor.PREVIEW_RADIUS])

    def test_preview_never_reaches_the_pantry_and_ready_base_skips_it(self):
        import editor
        with TemporaryDirectory() as directory:
            packages = editor.Packages(Path(directory), publication=False)
            self.addCleanup(packages.oven.close)
            packages.pantry = mock.Mock()
            packages.pantry.find.return_value = None
            job = SimpleNamespace(key=(editor.PREVIEW, 'k'), arguments=(None, {}, [0, 0, 1]), owners={'abertura'})

            def produce(_, make, arguments):
                self.assertIs(make, editor.generate_preview)
                arguments[-1].write_bytes(b'x')
                arguments[-1].with_suffix('.edit.json').write_text('{}')
            with mock.patch.object(editor.oven, 'apart', side_effect=produce), \
                    mock.patch.object(packages, '_reopen', return_value=None):
                self.assertTrue(packages._make(job).partial)
            packages.pantry.store.assert_not_called()

            stored = object()
            packages.pantry.find.return_value = Path(directory) / 'guardado.vig'
            with mock.patch.object(editor.oven, 'apart') as apart, \
                    mock.patch.object(packages, 'adopt', return_value=stored):
                self.assertIs(packages._make(job), stored)
            apart.assert_not_called()

    def test_failed_base_is_asked_again_and_blocks_terrain(self):
        import editor
        failed = SimpleNamespace(done=lambda: True, error=ValueError('sem memória'))
        session = SimpleNamespace(progressive=True, final=failed, background=mock.Mock(),
                                  unconcluded=lambda: True)
        editor.Session.conclude(session)
        self.assertIs(session.final, session.background.order.return_value)

        view = SimpleNamespace(root=None, package=SimpleNamespace(partial=True), base=None)
        with self.assertRaisesRegex(ValueError, 'Reabrir do disco'):
            editor.View._await_base(view)


class ProtocolTests(unittest.TestCase):
    def test_edits_before_the_complete_scene_and_reopens_from_it(self):
        with TemporaryDirectory(prefix='.prova-abertura-', dir=Path.home() / '.cache') as directory:
            folder = Path(directory) / 'projeto'
            world_project(folder)
            environment = dict(os.environ, UMBRA_PROJECT=str(folder),
                               UMBRA_CONFIG_DIR=str(Path(directory) / 'config'))
            done = subprocess.run([sys.executable, __file__, '--roteiro'], cwd=SCENE, env=environment,
                                  capture_output=True, text=True, timeout=900)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)


if __name__ == '__main__':
    if sys.argv[1:] == ['--roteiro']:
        roteiro()
    else:
        unittest.main()
