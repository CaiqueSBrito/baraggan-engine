"""Biblioteca de animações: IDs e ajustes sobrevivem à reimportação e a recusa não grava nada."""
import json
import os
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest import mock

import animation_controller
import animation_library
import editor
from structure import Invalid

RUN = Path(__file__).resolve().parents[1] / 'run'


def document(clips, bones=('Quadril', 'Coluna', 'Braco')):
    """(JSON, binário) de um esqueleto em cadeia com um canal de rotação por (nome, duração)."""
    nodes = [dict(name=name, **({'children': [index + 1]} if index + 1 < len(bones) else {}))
             for index, name in enumerate(bones)]
    data = bytearray()
    accessors, views, animations = [], [], []

    def accessor(values, kind, width):
        views.append(dict(buffer=0, byteOffset=len(data), byteLength=len(values) * 4))
        data.extend(struct.pack(f'<{len(values)}f', *values))
        accessors.append(dict(bufferView=len(views) - 1, componentType=5126, count=len(values) // width, type=kind))
        return len(accessors) - 1

    for name, seconds in clips:
        times = accessor([0.0, seconds], 'SCALAR', 1)
        turns = accessor([0.0, 0.0, 0.0, 1.0] * 2, 'VEC4', 4)
        animations.append(dict(name=name, samplers=[dict(input=times, output=turns)],
                               channels=[dict(sampler=0, target=dict(node=len(bones) - 1, path='rotation'))]))
    body = dict(asset=dict(version='2.0'), nodes=nodes, scenes=[dict(nodes=[0])], scene=0,
                skins=[dict(joints=list(range(len(bones))))], accessors=accessors, bufferViews=views,
                animations=animations, buffers=[dict(byteLength=len(data))])
    return body, bytes(data)


def write_glb(path, clips, **options):
    body, data = document(clips, **options)
    text = json.dumps(body).encode()
    text += b' ' * (-len(text) % 4)
    total = 12 + 8 + len(text) + 8 + len(data)
    path.write_bytes(struct.pack('<4sII', b'glTF', 2, total) + struct.pack('<I4s', len(text), b'JSON') + text
                     + struct.pack('<I4s', len(data), b'BIN\0') + data)
    return path


class MarkerClockTests(unittest.TestCase):
    def test_bordas_do_recorte_invertido_nao_saem_da_duracao(self):
        clip = dict(name='Beber', category='', trim=[.5, 2.0], speed=2.0, reverse=True, loop=False, root_motion=False,
                    length=3.0, markers=[dict(id='antes', name='A', time=2.0005), dict(id='meio', name='B', time=1.0),
                                         dict(id='depois', name='C', time=.4995),
                                         dict(id='fora', name='D', time=2.5)])
        self.assertEqual(animation_controller.clip_metadata(dict(clips=dict(x=clip)))['x'],
                         dict(duration=.75, loop=False,
                              markers=[dict(id='antes', time=0.0), dict(id='meio', time=.5),
                                       dict(id='depois', time=.75)]))


class AnimationLibraryTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory(dir='/var/tmp')
        self.addCleanup(temp.cleanup)
        self.outside = Path(temp.name).resolve()
        self.root = self.outside / 'projeto'
        self.root.mkdir()
        (self.root / 'projeto.json').write_text(json.dumps(dict(nome='Outro', planta='plan.json')))
        self.enterContext(mock.patch.dict(os.environ, UMBRA_PROJECT=str(self.root)))
        self.source = write_glb(self.outside / 'gestos.glb', [('Andar', 2.0), ('Acenar', 1.0)])

    def ask(self, op, **fields):
        return animation_library.request(dict(op=op, **fields))

    def from_window(self, op, **fields):
        session = SimpleNamespace(view=None, terrain_work=None)
        raw = editor.Session.request(session, 'animation', 0, [json.dumps(dict(op=op, **fields)).encode()])
        return json.loads(raw[4:])

    def cli(self, *args):
        process = subprocess.run([RUN, 'animation', *args, '--json'], check=True, capture_output=True, text=True)
        return json.loads(process.stdout)

    def snapshot(self):
        folder = self.root / 'animacoes'
        return {path.relative_to(folder).as_posix(): path.read_bytes()
                for path in folder.rglob('*') if path.is_file()}

    def imported(self):
        return self.ask('import', file=str(self.source), category='Gestos', credits=dict(autor='Ana Sá'))

    def adjust(self):
        return self.ask('set', id='gestos.andar', trim=[0.5, 1.5], speed=2.0, reverse=True, loop=True,
                        root_motion=True, markers=[dict(name='Passo', time=1.0)])

    def test_bar_clip_lifecycle(self):
        runtime = self.outside / 'runtime'
        runtime.mkdir(mode=0o700)
        env = dict(os.environ, UMBRA_PROJECT=str(self.outside / 'absent'),
                   UMBRA_CACHE=str(self.outside / 'cache'), UMBRA_CONFIG_DIR=str(self.outside / 'config'),
                   XDG_CACHE_HOME=str(self.outside / 'xdg-cache'), XDG_CONFIG_HOME=str(self.outside / 'xdg-config'),
                   XDG_DATA_HOME=str(self.outside / 'xdg-data'), XDG_RUNTIME_DIR=str(runtime),
                   LOCALAPPDATA=str(runtime), TMPDIR=str(self.outside), PYTHONDONTWRITEBYTECODE='1')
        for engine in (False, True):
            with self.subTest(engine=engine):
                self.root = self.outside / ('engine-project' if engine else 'bar-project')
                self.root.mkdir()
                (self.root / 'projeto.json').write_text(json.dumps(dict(nome='Prova', planta='plan.json')))

                def bar(*args, ok=True):
                    prefix = [str(RUN), '--project', str(self.root), 'bar'] if engine else [str(RUN.parent.parent / 'bar')]
                    suffix = [] if engine else ['--project', str(self.root)]
                    result = subprocess.run([*prefix, 'animation', *map(str, args), *suffix, '--json'],
                                            env=env, capture_output=True, text=True)
                    self.assertEqual(result.returncode, 0 if ok else 1, result.stderr + result.stdout)
                    payload = json.loads(result.stdout)
                    self.assertIs(payload['ok'], ok)
                    return payload

                source = write_glb(self.outside / 'gestos.glb', [('Andar', 2.0), ('Acenar', 1.0)])
                original = source.read_bytes()
                self.assertEqual(bar('inspect', source)['imported_as'], None)
                imported = bar('import', source, '--clip', 'Andar', '--clip', 'Acenar', '--category', 'Gestos')
                self.assertEqual(imported['added'], ['gestos.andar', 'gestos.acenar'])
                inspected = bar('inspect', source)
                self.assertEqual((inspected['imported_as'], inspected['linked']), ('gestos', ['Acenar', 'Andar']))
                bar('credits', 'gestos', '--author', 'Ana Sá', '--license', 'CC0')
                found = bar('list', '--search', 'ana andar', '--category', 'gestos')
                self.assertEqual([row['id'] for row in found['clips']], ['gestos.andar'])
                shown = bar('show', 'gestos.andar')
                self.assertEqual(shown['source']['credits']['autor'], 'Ana Sá')
                bar('set', 'gestos.andar', '--trim', '.5', '1.5', '--speed', '2', '--reverse', '--loop',
                    '--root-motion', '--marker', 'Passo=1.0', '--marker', 'Fim=1.5')
                shown = bar('show', 'gestos.andar')
                clip = shown['clip']
                self.assertEqual((clip['trim'], clip['duration'], clip['reverse'], clip['loop'], clip['root_motion']),
                                 ([.5, 1.5], .5, True, True, True))
                self.assertEqual([row['id'] for row in clip['playback_markers']], ['fim', 'passo'])
                legacy = subprocess.run([str(RUN), '--project', str(self.root), 'animation', 'show', 'gestos.andar',
                                         '--json'], env=env, capture_output=True, text=True, check=True)
                self.assertEqual(json.loads(legacy.stdout), shown)
                before = self.snapshot()
                preview = bar('preview', 'gestos.andar', '--no-trim', '--no-markers', '--no-loop')
                self.assertEqual((preview['clip']['trim'], preview['clip']['markers'], preview['clip']['loop']),
                                 (None, [], False))
                bar('set', 'gestos.andar', '--trim', '0', '9', ok=False)
                self.assertEqual(self.snapshot(), before)
                self.assertEqual(source.read_bytes(), original)
                write_glb(source, [('Andar', 3.0), ('Acenar', 1.0), ('Sentar', 1.0), ('Pular', 1.0)])
                updated = bar('reimport', 'gestos', '--add', 'Sentar', '--add', 'Pular')
                self.assertTrue(updated['changed'])
                self.assertEqual(updated['added'], ['gestos.sentar', 'gestos.pular'])
                self.assertEqual(bar('show', 'gestos.andar')['clip']['length'], 3.0)
                self.assertTrue(bar('verify')['ok'])
                stored = self.root / 'animacoes' / updated['sources']['gestos']['file']
                intact = stored.read_bytes()
                stored.write_bytes(intact + b'\0\0\0\0')
                damaged = self.snapshot()
                report = bar('verify', ok=False)
                self.assertEqual(report['sources'][0]['stored'], 'altered')
                self.assertTrue(report['problems'])
                self.assertEqual(self.snapshot(), damaged)
                stored.write_bytes(intact)
                self.assertTrue(bar('verify')['ok'])
                before = self.snapshot()
                bar('remove', 'gestos.pular')
                self.assertNotIn('gestos.pular', [row['id'] for row in bar('list')['clips']])
                bar('undo')
                self.assertEqual(self.snapshot(), before)
                self.assertEqual(bar('show', 'gestos.pular')['clip']['id'], 'gestos.pular')
                print(json.dumps(dict(proof='bar_clip_lifecycle', engine=engine, ids=updated['added'],
                                      duration=clip['duration'], markers=clip['playback_markers'],
                                      status=report['sources'][0]['stored']), ensure_ascii=False), flush=True)

    def test_new_process_reads_adjustments_and_source_stays_untouched(self):
        original = self.source.read_bytes()
        self.assertEqual(self.from_window('import', file=str(self.source), category='Gestos',
                                          credits=dict(autor='Ana Sá'))['added'], ['gestos.andar', 'gestos.acenar'])
        self.cli('set', 'gestos.andar', '--trim', '0.5', '1.5', '--speed', '2.0', '--reverse',
                 '--loop', '--root-motion', '--marker', 'Passo=1.0')
        clip = self.cli('show', 'gestos.andar')['clip']
        self.assertEqual(clip, self.from_window('show', id='gestos.andar')['clip'])
        self.assertEqual((clip['trim'], clip['speed'], clip['reverse'], clip['loop'], clip['root_motion']),
                         ([0.5, 1.5], 2.0, True, True, True))
        self.assertEqual(clip['duration'], 0.5)
        self.assertEqual(clip['playback_markers'], [dict(id='passo', name='Passo', time=0.25)])
        self.assertEqual(animation_library.source_time(clip, 0.1), 1.3)
        self.assertEqual(self.source.read_bytes(), original)
        found = self.ask('list', search='ana andar', category='gestos')['clips']
        self.assertEqual([row['id'] for row in found], ['gestos.andar'])
        saved = self.snapshot()
        preview = self.ask('preview', id='gestos.andar', trim=None, speed=4.0)
        self.assertEqual((preview['clip']['duration'], preview['preview']['names'][-1]), (0.5, 'Braco'))
        with self.assertRaises(Invalid):
            self.ask('preview', id='gestos.andar', trim=[1.0, 9.0])
        self.assertEqual(self.snapshot(), saved)

    def test_reimport_keeps_ids_and_adjustments(self):
        self.cli('import', str(self.source), '--category', 'Gestos', '--author', 'Ana Sá')
        self.adjust()
        self.assertEqual(self.from_window('inspect', file=str(self.source))['linked'], ['Acenar', 'Andar'])
        before = self.ask('show', id='gestos.andar')['clip']
        write_glb(self.source, [('Acenar', 1.0), ('Andar', 3.0), ('Sentar', 1.0)])
        self.assertEqual(self.ask('verify')['sources'][0]['origin'], 'changed')
        source = self.source.read_bytes()
        result = self.from_window('reimport', source='gestos', add=['Sentar'])
        self.assertEqual(self.source.read_bytes(), source)
        self.assertEqual((sorted(result['updated']), result['added']),
                         (['gestos.acenar', 'gestos.andar'], ['gestos.sentar']))
        after = self.ask('show', id='gestos.andar')['clip']
        self.assertEqual(after, dict(before, length=3.0))
        self.assertEqual(len(list((self.root / 'animacoes' / 'fontes').iterdir())), 1)
        self.ask('undo')
        self.assertEqual(self.ask('show', id='gestos.andar')['clip'], before)
        self.assertTrue(self.ask('verify')['ok'])

    def test_refused_reimport_writes_nothing(self):
        self.imported()
        self.adjust()
        before = self.snapshot()
        bad = self.outside / 'ruim.glb'
        cases = ([('Acenar', 1.0)], [('Andar', 1.0), ('Acenar', 1.0)],
                 [('Andar', 2.0), ('Andar', 2.0), ('Acenar', 1.0)], [('Andar', 0.0), ('Acenar', 1.0)])
        for clips in cases:
            with self.subTest(clips=clips), self.assertRaises(Invalid):
                self.ask('reimport', source='gestos', file=str(write_glb(bad, clips)))
            self.assertEqual(self.snapshot(), before)
        bad.write_bytes(b'glTF quebrado')
        with self.assertRaises(Invalid):
            self.ask('reimport', source='gestos', file=str(bad))
        self.assertEqual(self.snapshot(), before)

    def test_invalid_or_ambiguous_import_creates_nothing(self):
        twice = write_glb(self.outside / 'dois.glb', [('Andar', 1.0), ('Andar', 1.0)])
        same_bone = write_glb(self.outside / 'ossos.glb', [('Andar', 1.0)], bones=('A', 'B', 'B'))
        for fields in (dict(file=str(twice)), dict(file=str(same_bone)),
                       dict(file=str(self.source), clips=['Pular'])):
            with self.subTest(fields=fields), self.assertRaises(Invalid):
                self.ask('import', **fields)
        self.assertFalse((self.root / 'animacoes').exists())

    def test_verify_reports_altered_and_missing_copy_and_blocks_edits(self):
        self.imported()
        stored = next((self.root / 'animacoes' / 'fontes').iterdir())
        original = stored.read_bytes()
        stored.write_bytes(original + b'\0\0\0\0')
        report = self.ask('verify')
        self.assertEqual((report['ok'], report['sources'][0]['stored']), (False, 'altered'))
        before = self.snapshot()
        with self.assertRaises(Invalid):
            self.ask('set', id='gestos.andar', speed=2.0)
        self.assertEqual(self.snapshot(), before)
        stored.unlink()
        self.assertEqual(self.ask('verify')['sources'][0]['stored'], 'missing')
        self.ask('reimport', source='gestos')
        self.assertEqual(stored.read_bytes(), original)

    def test_gltf_with_external_buffer_is_preserved_self_contained(self):
        body, data = document([('Andar', 1.0)])
        body['buffers'][0]['uri'] = 'dados.bin'
        source = self.outside / 'solto.gltf'
        source.write_text(json.dumps(body))
        (self.outside / 'dados.bin').write_bytes(data)
        self.ask('import', file=str(source))
        source.unlink()
        (self.outside / 'dados.bin').unlink()
        self.assertTrue(self.ask('verify')['ok'])
        self.assertEqual(animation_library.source_glb('solto').read_bytes()[:4], b'glTF')


if __name__ == '__main__':
    unittest.main()
