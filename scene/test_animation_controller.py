"""Provas de Animation Blueprint pelo terminal real, autoria IPC e pacote de jogo."""
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import numpy as np

import animation_controller as controllers
import animation_library
import actors
import editor
from test_actors import person
from test_animation_retarget import BLENDER, SOURCE, humanoid, skeleton
from test_cast_cli import _append_animation
from structure import Invalid

RUN = Path(__file__).resolve().parents[1] / 'run'


def graph(clip=None):
    result = dict(name='Gesto de prova', entry='auto', states={'auto': dict(type='auto')},
                  parameters={'pedido': dict(type='trigger')}, transitions=[])
    if clip:
        result['states']['gesto'] = dict(type='clip', clip=clip)
        result['transitions'] = [dict(from_='auto', to='gesto', when=[dict(param='pedido')]),
                                 dict(from_='gesto', to='auto', wait_end=True)]
        for row in result['transitions']:
            row['from'] = row.pop('from_')
    return result


def unpack_poses(binary, pose, block):
    count, joints = block['frames'], len(pose['parents'])
    channels = joints * 7
    first = np.frombuffer(binary, dtype='<f4', count=channels, offset=block['offset'])
    result = np.broadcast_to(first, (count, channels)).copy()
    offset = block['offset'] + channels * 4
    for channel in block['varying']:
        result[1:, channel] = np.frombuffer(binary, dtype='<f4', count=count - 1, offset=offset)
        offset += (count - 1) * 4
    return result.reshape(count, joints, 7)


class AnimationControllerTests(unittest.TestCase):
    def setUp(self):
        if not controllers._VALIDATOR.is_file():
            self.skipTest('Compile o alvo animation-check para provar a autoria nativa.')
        folder = TemporaryDirectory(dir='/var/tmp')
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.root = self.folder / 'projeto'
        self.cast = self.root / 'elenco'
        self.cast.mkdir(parents=True)
        self.write(self.root / 'projeto.json', dict(nome='Prova', planta='planta.json'))
        self.controller_file = self.folder / 'grafo.json'
        self.source = self.folder / 'gestos.glb'
        person(self.source, naming=3)
        _append_animation(self.source, 'Gesto', 'mixamorig:LeftForeArm', [(0, 0, 0, 1), (.70710678, 0, 0, .70710678),
                                                                     (0, 0, 0, 1)], times=(0, .5, 1.))
        person(self.cast / 'teste.glb', naming=5)
        self.write(self.cast / 'elenco.json', {'characters': [dict(id='pessoa', name='Pessoa', file='teste.glb')]})

    def write(self, path, value):
        path.write_text(json.dumps(value, ensure_ascii=False), encoding='utf-8')
        return str(path)

    def call(self, *args, ok=True):
        result = subprocess.run([RUN, '--project', self.root, 'animation', *args, '--json'], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0 if ok else 1, result.stderr)
        return json.loads(result.stdout if ok else result.stderr)

    def window(self, op, **fields):
        request = dict(op=op, **fields)
        session = SimpleNamespace(view=None, terrain_work=None)
        with patch.dict(os.environ, UMBRA_PROJECT=str(self.root)):
            return json.loads(editor.Session.request(session, 'animation', 0, [json.dumps(request)])[4:])

    def test_verify_rejects_missing_link_without_writing(self):
        imported = self.call('import', self.source)
        clip = imported['added'][0]
        saved = self.call('profile-save', '--source', imported['id'], '--body', 'elenco/teste.glb',
                          '--name', 'Perfil nativo')
        self.call('controller-apply', 'gesticular', self.write(self.controller_file, graph(clip)))
        composed = dict(entry='grafico', states=dict(grafico=dict(type='graph', graph='gesticular')), transitions=[])
        self.call('controller-apply', 'composto', self.write(self.controller_file, composed))
        self.call('controller-bind', '--model', 'pessoa', '--controller', 'composto', '--profile', saved['id'])
        self.call('controller-bind', '--model', 'pessoa', '--instance', 'casa/npc/segunda', '--off')

        catalog = self.root / 'animacoes' / 'animacoes.json'
        original = catalog.read_bytes()
        with patch.dict(os.environ, UMBRA_PROJECT=str(self.root)):
            undo_dir = animation_library._undo_dir()
            stack = animation_library._stack()
        manifest = undo_dir.parent.parent / 'animacao.json'

        def history():
            return {path.relative_to(undo_dir): path.read_bytes()
                    for path in undo_dir.rglob('*') if path.is_file()}

        initial_history = history()

        def unchanged(expected_catalog):
            self.assertEqual(catalog.read_bytes(), expected_catalog)
            self.assertEqual(history(), initial_history)
            with patch.dict(os.environ, UMBRA_PROJECT=str(self.root)):
                self.assertEqual(animation_library._stack(), stack)

        def valid():
            self.assertTrue(self.call('controller-verify')['ok'])
            self.assertTrue(self.window('controller-verify')['ok'])

        def refused():
            result = self.call('controller-verify', ok=False)
            with self.assertRaises(Invalid) as raised:
                self.window('controller-verify')
            self.assertEqual(result['error'], str(raised.exception))
            self.assertEqual(result['detail'], raised.exception.detail)
            return result

        self.assertFalse(manifest.exists())
        valid()
        unchanged(original)
        self.assertFalse(manifest.exists())

        package = self.call('controller-prepare')
        manifest, binary = Path(package['manifest']), Path(package['frames'])
        bank = manifest.read_bytes(), binary.read_bytes()
        published = (manifest.stat().st_ino, manifest.stat().st_mtime_ns,
                     binary.stat().st_ino, binary.stat().st_mtime_ns)

        def bank_unchanged():
            self.assertEqual((manifest.read_bytes(), binary.read_bytes()), bank)
            self.assertEqual((manifest.stat().st_ino, manifest.stat().st_mtime_ns,
                              binary.stat().st_ino, binary.stat().st_mtime_ns), published)

        altered = json.loads(original)
        altered['controllers']['gesticular']['states']['gesto']['clip'] = 'clipe-inexistente'
        self.write(catalog, altered)
        damaged = catalog.read_bytes()
        result = refused()
        self.assertIn('clipe-inexistente', result['error'])
        unchanged(damaged)
        bank_unchanged()

        catalog.write_bytes(original)
        source = self.root / 'animacoes' / imported['sources'][imported['id']]['file']
        source_bytes = source.read_bytes()
        source.unlink()
        try:
            result = refused()
            self.assertIn(imported['id'], str(result['detail']))
            unchanged(original)
            bank_unchanged()
        finally:
            source.write_bytes(source_bytes)

        valid()
        unchanged(original)
        bank_unchanged()

    def test_bar_controllers(self):
        runtime = self.folder / 'runtime'
        runtime.mkdir(mode=0o700)
        env = dict(os.environ, UMBRA_PROJECT=str(self.folder / 'absent'),
                   UMBRA_CACHE=str(self.folder / 'cache'), UMBRA_CONFIG_DIR=str(self.folder / 'config'),
                   XDG_CACHE_HOME=str(self.folder / 'xdg-cache'), XDG_CONFIG_HOME=str(self.folder / 'xdg-config'),
                   XDG_DATA_HOME=str(self.folder / 'xdg-data'), XDG_RUNTIME_DIR=str(runtime),
                   LOCALAPPDATA=str(runtime), TMPDIR=str(self.folder), PYTHONDONTWRITEBYTECODE='1')
        original_cast = self.cast
        for engine in (False, True):
            with self.subTest(engine=engine):
                self.root = self.folder / ('engine-project' if engine else 'bar-project')
                self.cast = self.root / 'elenco'
                self.cast.mkdir(parents=True)
                self.write(self.root / 'projeto.json', dict(nome='Prova', planta='planta.json'))
                for name in ('teste.glb', 'elenco.json'):
                    (self.cast / name).write_bytes((original_cast / name).read_bytes())

                def bar(*args, ok=True):
                    prefix = [str(RUN), '--project', str(self.root), 'bar'] if engine else [str(RUN.parent.parent / 'bar')]
                    suffix = [] if engine else ['--project', str(self.root)]
                    result = subprocess.run([*prefix, 'animation', *map(str, args), *suffix, '--json'],
                                            env=env, capture_output=True, text=True)
                    self.assertEqual(result.returncode, 0 if ok else 1, result.stderr + result.stdout)
                    payload = json.loads(result.stdout)
                    self.assertIs(payload['ok'], ok)
                    return payload

                def snapshot():
                    return {path.relative_to(self.root): path.read_bytes()
                            for path in self.root.rglob('*') if path.is_file()}

                self.assertEqual(bar('controller-list')['controllers'], [])
                imported = bar('import', self.source)
                clip = imported['added'][0]
                definition = graph(clip)
                draft = self.write(self.controller_file, definition)
                before = snapshot()
                checked = bar('controller-check', 'gesticular', draft)
                self.assertEqual(checked['definition'], definition)
                self.assertEqual(snapshot(), before)
                saved = bar('controller-apply', 'gesticular', draft)
                shown = bar('controller-show', 'gesticular')
                legacy = subprocess.run([str(RUN), '--project', str(self.root), 'animation', 'controller-show',
                                         'gesticular', '--json'], env=env, capture_output=True, text=True, check=True)
                self.assertEqual(shown, json.loads(legacy.stdout))
                self.assertEqual(shown['definition'], definition)
                self.assertEqual([row['id'] for row in bar('controller-list')['controllers']], ['gesticular'])
                before = snapshot()
                stale = bar('controller-apply', 'gesticular', draft, '--revision', 'obsoleta', ok=False)
                self.assertEqual(stale['detail']['field'], 'revision')
                self.assertEqual(snapshot(), before)
                script = self.write(self.folder / 'ensaio.json', [dict(fire='pedido'), dict(step=.1), dict(step=1.05)])
                before = snapshot()
                rehearsal = bar('controller-preview', 'gesticular', script)
                states = [frame['state'] for frame in rehearsal['frames']]
                self.assertEqual(states, ['auto', 'gesto', 'auto'])
                self.assertEqual(rehearsal['frames'][1]['sources'][-1]['clip'], clip)
                self.assertEqual(snapshot(), before)
                profiles = [bar('profile-save', '--source', imported['id'], '--body', 'elenco/teste.glb',
                                '--name', name)['id'] for name in ('Perfil primeiro', 'Perfil segundo')]
                bound = bar('controller-bind', '--model', 'pessoa', '--controller', 'gesticular',
                            '--profile', profiles[0], '--profile', profiles[1])
                self.assertEqual(bound['bindings']['models']['pessoa']['profiles'], profiles)
                bar('controller-bind', '--model', 'pessoa', '--instance', 'casa/npc/segunda', '--off')
                package = bar('controller-prepare')
                manifest, frames = Path(package['manifest']), Path(package['frames'])
                self.assertTrue(manifest.is_relative_to(self.root / '.umbra'))
                self.assertTrue(frames.is_relative_to(self.root / '.umbra'))
                self.assertGreater(package['pose_bytes'], 0)
                self.assertGreater(frames.stat().st_size, 0)
                document = json.loads(manifest.read_bytes())
                self.assertEqual(document['models']['pessoa'], 'gesticular')
                self.assertEqual(document['instances']['casa/npc/segunda'], '')
                self.assertIn(clip, document['poses']['pessoa']['clips'])
                before = snapshot()
                self.assertTrue(bar('controller-verify')['ok'])
                self.assertEqual(snapshot(), before)
                print(json.dumps(dict(proof='bar_controllers', engine=engine, controller=saved['id'], states=states,
                                      pose_bytes=package['pose_bytes'], frame_bytes=frames.stat().st_size,
                                      frames=document['poses']['pessoa']['clips'][clip]['frames']),
                                 ensure_ascii=False), flush=True)

    def test_signed_layer_adjustments_share_authoring_preview_and_refusal(self):
        clip = self.call('import', self.source)['added'][0]
        name = 'expressoes'
        deltas = dict(dor=.8, alegria=-.4, medo=.5, raiva=-1, sobrancelha=.25, respiracao=1.5)
        definition = dict(entry='auto', states=dict(auto=dict(type='auto')),
                          parameters=dict(forca=dict(type='bool')), transitions=[],
                          layers=[dict(id='rosto', clip=clip, mode='additive', param='forca', fade=.25,
                                       mask=dict(cabeca=1), reference=dict(clip=clip), adjustments=deltas),
                                  dict(id='legada', clip=clip, mode='override', param='forca', fade=.25,
                                       mask=dict(bracos=1))])
        script = [dict(set=dict(forca=True)), dict(step=.125), dict(step=.125),
                  dict(set=dict(forca=False)), dict(step=.125), dict(step=.125)]
        draft = self.write(self.controller_file, definition)
        script_file = self.write(self.folder / 'ensaio-ajustes.json', script)
        catalog = self.root / 'animacoes' / 'animacoes.json'
        with patch.dict(os.environ, UMBRA_PROJECT=str(self.root)):
            undo_dir = animation_library._undo_dir()

        def snapshot():
            with patch.dict(os.environ, UMBRA_PROJECT=str(self.root)):
                stack = animation_library._stack()
            history = {path.relative_to(undo_dir): path.read_bytes()
                       for path in undo_dir.rglob('*') if path.is_file()}
            return catalog.read_bytes(), history, stack

        def check():
            cli = self.call('controller-check', name, draft)
            self.assertEqual(cli, self.window('controller-check', id=name, definition=definition))
            return cli

        def preview():
            cli = self.call('controller-preview', name, script_file, '--definition', draft)
            self.assertEqual(cli, self.window('controller-preview', id=name, definition=definition, script=script))
            for frame, weight in zip(cli['frames'], (0, .5, 1, .5, 0), strict=True):
                layer, legacy = frame['layers']
                self.assertAlmostEqual(layer['weight'], weight)
                self.assertAlmostEqual(legacy['weight'], weight)
                for channel, delta in deltas.items():
                    self.assertAlmostEqual(layer['adjustments'][channel], delta * weight)
                self.assertNotIn('adjustments', legacy)
            return cli

        before = snapshot()
        check()
        self.assertEqual(snapshot(), before)
        applied = self.window('controller-apply', id=name, definition=definition)
        shown = self.call('controller-show', name)
        self.assertEqual(shown, self.window('controller-show', id=name))
        self.assertEqual(shown['definition'], definition)
        self.assertEqual(shown['revision'], applied['revision'])
        saved = snapshot()
        repeated = self.call('controller-apply', name, draft, '--revision', applied['revision'])
        self.assertEqual(repeated['definition'], definition)
        self.assertEqual(repeated['revision'], applied['revision'])
        self.assertEqual(snapshot(), saved)
        baseline_check, baseline_preview = check(), preview()
        baseline_catalog = self.call('controller-list')
        self.assertEqual(snapshot(), saved)

        variations = [
            ('olhar', {'olhar': .2}, False),
            ('dor', {'dor': True}, False),
            ('dor', {'dor': 1.00000001}, False),
            ('respiracao', {'respiracao': -1.50001}, False),
            ('ajustes: precisa ser um objeto', [], False),
            ('camada aditiva', {'dor': .5}, True),
        ]
        for expected, adjustments, override in variations:
            with self.subTest(expected=expected, adjustments=adjustments):
                broken = json.loads(json.dumps(definition))
                layer = broken['layers'][0]
                layer['adjustments'] = adjustments
                if override:
                    layer['mode'] = 'override'
                    del layer['reference']
                broken_file = self.write(self.folder / 'invalido.json', broken)
                refused = self.call('controller-apply', name, broken_file, '--revision', shown['revision'], ok=False)
                with self.assertRaises(Invalid) as raised:
                    self.window('controller-apply', id=name, definition=broken, revision=shown['revision'])
                self.assertEqual(refused['error'], str(raised.exception))
                self.assertIn(expected, refused['error'].lower())
                self.assertEqual(snapshot(), saved)

                if expected == 'olhar':
                    refused = self.call('controller-preview', name, script_file, '--definition', broken_file, ok=False)
                    with self.assertRaises(Invalid) as raised:
                        self.window('controller-preview', id=name, definition=broken, script=script)
                    self.assertEqual(refused['error'], str(raised.exception))
                    self.assertIn('olhar', refused['error'].lower())
                    self.assertEqual(snapshot(), saved)

        self.assertEqual(check(), baseline_check)
        self.assertEqual(preview(), baseline_preview)
        self.assertEqual(self.call('controller-list'), baseline_catalog)
        self.assertEqual(self.call('controller-show', name), shown)
        self.assertEqual(snapshot(), saved)
        self.call('undo')
        self.assertEqual(self.call('controller-list')['controllers'], [])
        self.assertEqual(self.call('show', clip)['clip']['id'], clip)

    def test_authoring_rehearsal_does_not_replace_a_saved_graph(self):
        imported = self.call('import', self.source)
        ident = imported['added'][0]
        definition = graph(ident)
        name = 'demonstracao'
        self.window('controller-apply', id=name, definition=definition)
        before = (self.root / 'animacoes' / 'animacoes.json').read_bytes()
        script = self.write(self.folder / 'ensaio.json', [dict(fire='pedido'), dict(step=.1), dict(step=1.05)])
        rehearsal = self.call('controller-preview', name, script)
        self.assertEqual([frame['state'] for frame in rehearsal['frames']], ['auto', 'gesto', 'auto'])
        self.assertEqual(rehearsal['frames'][1]['sources'][-1]['clip'], ident)
        self.assertEqual(self.window('controller-show', id=name)['definition'], definition)
        broken = graph(ident)
        broken['transitions'].append({'from': 'auto', 'to': 'auto'})
        result = self.call('controller-apply', name, self.write(self.controller_file, broken), ok=False)
        self.assertIn('ciclo', result['error'].lower())
        self.assertEqual((self.root / 'animacoes' / 'animacoes.json').read_bytes(), before)
        self.call('undo')
        self.assertEqual(self.call('controller-list')['controllers'], [])
        self.assertEqual(self.call('show', ident)['clip']['id'], ident)

    def test_four_state_graph_rehearses_saves_refuses_and_reopens(self):
        names = ('Sentando', 'Sentado', 'Levantando')
        for name in names:
            _append_animation(self.source, name, 'mixamorig:LeftForeArm',
                              [(0, 0, 0, 1), (0, .5, 0, .8660254)], times=(0, 1.))
        clips = {row['name']: row['id'] for row in self.call('import', self.source)['clips']}
        names_by_id = dict(sentando='Sentando', sentado='Sentado', levantando='Levantando')
        definition = dict(name='Sentar e levantar', entry='parado', states={
            'parado': dict(type='auto', name='Parado', position=[0, 0]),
            **{ident: dict(type='clip', clip=clips[name], name=name, position=[i * 190, 0])
               for i, (ident, name) in enumerate(names_by_id.items(), start=1)},
        }, parameters={'sentar': dict(type='trigger'), 'levantar': dict(type='trigger')}, transitions=[
            {'from': 'parado', 'to': 'sentando', 'when': [{'param': 'sentar'}],
             'duration': .2, 'curve': 'linear'},
            {'from': 'sentando', 'to': 'sentado', 'wait_end': True},
            {'from': 'sentado', 'to': 'levantando', 'when': [{'param': 'levantar'}]},
            {'from': 'levantando', 'to': 'parado', 'wait_end': True},
        ])
        script = [dict(fire='sentar'), dict(step=.1), dict(step=.1), dict(step=1.05),
                  dict(fire='levantar'), dict(step=.1), dict(step=1.05)]
        rehearsal = self.window('controller-preview', id='cadeira', definition=definition, script=script)
        self.assertEqual([row['state'] for row in rehearsal['frames']],
                         ['parado', 'sentando', 'sentando', 'sentado', 'levantando', 'parado'])
        self.assertAlmostEqual(rehearsal['frames'][2]['sources'][-1]['alpha'], .5)
        self.assertEqual(self.call('controller-list')['controllers'], [])
        draft = self.write(self.controller_file, definition)
        self.call('controller-apply', 'cadeira', draft)
        self.assertEqual(self.window('controller-show', id='cadeira')['definition'], definition)

        source = self.root / 'animacoes' / 'animacoes.json'
        before = source.read_bytes()
        refused = self.call('remove', clips['Sentado'], ok=False)
        self.assertIn('cadeira/sentado', refused['error'])
        self.assertEqual(source.read_bytes(), before)
        definition['transitions'][2]['to'] = 'ausente'
        self.call('controller-apply', 'cadeira', self.write(self.controller_file, definition), ok=False)
        self.assertEqual(source.read_bytes(), before)
        definition['transitions'][2]['to'] = 'levantando'
        definition['transitions'][0]['duration'] = .4
        self.window('controller-apply', id='cadeira', definition=definition)
        self.assertEqual(self.call('controller-show', 'cadeira')['definition']['transitions'][0]['duration'], .4)
        self.window('undo')
        self.assertEqual(self.call('controller-show', 'cadeira')['definition']['transitions'][0]['duration'], .2)

    def test_markers_and_resume_are_rehearsed_by_terminal_and_editor(self):
        ident = self.call('import', self.source)['added'][0]
        self.call('set', ident, '--marker', 'gole=0.5')
        self.call('controller-apply', 'sede', self.write(self.controller_file, graph(ident)))
        first = self.write(self.folder / 'ensaio.json',
                           [dict(fire='pedido'), dict(step=0), dict(step=.25), dict(save=True)])
        saved = self.call('controller-preview', 'sede', first)['frames'][-1]['saved']
        frames = self.window('controller-preview', id='sede',
                             script=[dict(restore=saved), dict(step=.25), dict(step=.1)])['frames']
        self.assertEqual([[event['marker'] for event in frame['events']] for frame in frames], [[], [], ['gole'], []])
        asked = self.write(self.folder / 'pedido.json', [dict(request='gesto'), dict(step=0)])
        self.assertEqual(self.call('controller-preview', 'sede', asked)['frames'][-1]['state'], 'gesto')

    def test_blend_tree_is_rehearsed_prepared_and_protects_its_clips(self):
        _append_animation(self.source, 'Marcha', 'mixamorig:LeftForeArm',
                          [(0, 0, 0, 1), (0, .5, 0, .8660254)], times=(0, 1.))
        imported = self.call('import', self.source)
        clips = {row['name']: row['id'] for row in imported['clips']}
        rest, walk = clips['Gesto'], clips['Marcha']
        for ident in (rest, walk):
            self.call('set', ident, '--loop')
        definition = dict(entry='andar', parameters=dict(v=dict(type='float')), states=dict(andar=dict(
            type='blend1d', speed='v', samples=[dict(speed=0, clip=rest), dict(speed=1.4, clip=walk)])))
        self.window('controller-apply', id='arvore', definition=definition)
        source = self.root / 'animacoes' / 'animacoes.json'
        before = source.read_bytes()
        self.assertIn('arvore/andar', self.call('remove', walk, ok=False)['error'])
        self.assertIn('repetir', self.call('set', walk, '--no-loop', ok=False)['error'])
        self.assertEqual(source.read_bytes(), before)
        script = self.write(self.folder / 'ensaio.json', [dict(set=dict(v=.7)), dict(step=0)])
        frame = self.call('controller-preview', 'arvore', script)['frames'][-1]
        self.assertEqual({s['clip']: round(s['weight'], 3) for s in frame['sources'][0]['samples']},
                         {rest: .5, walk: .5})
        saved = self.call('profile-save', '--source', imported['id'], '--body', 'elenco/teste.glb',
                          '--name', 'Perfil nativo')
        self.call('controller-bind', '--model', 'pessoa', '--controller', 'arvore', '--profile', saved['id'])
        package = self.call('controller-prepare')
        pose = json.loads(Path(package['manifest']).read_bytes())['poses']['pessoa']
        self.assertEqual(set(pose['clips']), {rest, walk})

    def test_prepare_reuses_only_unchanged_clips_and_removes_unbound_package(self):
        walk_values = [(0, 0, 0, 1), (0, .5, 0, .8660254)]
        _append_animation(self.source, 'Marcha', 'mixamorig:LeftForeArm', walk_values, times=(0, 1.))
        imported = self.call('import', self.source)
        clips = {row['name']: row['id'] for row in imported['clips']}
        gesture, walk = clips['Gesto'], clips['Marcha']
        for ident in (gesture, walk):
            self.call('set', ident, '--loop')
        definition = dict(entry='andar', parameters=dict(v=dict(type='float')), states=dict(andar=dict(
            type='blend1d', speed='v', samples=[dict(speed=0, clip=gesture), dict(speed=1.4, clip=walk)])))
        self.call('controller-apply', 'arvore', self.write(self.controller_file, definition))
        saved = self.call('profile-save', '--source', imported['id'], '--body', 'elenco/teste.glb',
                          '--name', 'Perfil nativo')
        self.call('controller-bind', '--model', 'pessoa', '--controller', 'arvore', '--profile', saved['id'])
        first = self.call('controller-prepare')
        first_document = json.loads(Path(first['manifest']).read_bytes())
        first_pose = first_document['poses']['pessoa']
        first_binary = Path(first['frames']).read_bytes()

        replacement = self.folder / 'alterado.glb'
        person(replacement, naming=3)
        _append_animation(replacement, 'Gesto', 'mixamorig:LeftForeArm',
                          [(0, 0, 0, 1), (0, .70710678, 0, .70710678), (0, 0, 0, 1)],
                          times=(0, .5, 1.))
        _append_animation(replacement, 'Marcha', 'mixamorig:LeftForeArm', walk_values, times=(0, 1.))
        self.call('reimport', imported['id'], '--file', replacement)
        second = self.call('controller-prepare')
        self.assertEqual((second['rebuilt'], second['reused']), (1, 1))
        second_document = json.loads(Path(second['manifest']).read_bytes())
        second_pose = second_document['poses']['pessoa']
        second_binary = Path(second['frames']).read_bytes()
        self.assertEqual(first_pose['clips'][walk]['key'], second_pose['clips'][walk]['key'])
        self.assertNotEqual(first_pose['clips'][gesture]['key'], second_pose['clips'][gesture]['key'])

        def visual_bytes(binary, pose, ident):
            row = pose['clips'][ident]
            size = (len(pose['parents']) * 7 + (row['frames'] - 1) * len(row['varying'])) * 4
            return binary[row['offset']:row['offset'] + size]

        self.assertEqual(visual_bytes(first_binary, first_pose, walk),
                         visual_bytes(second_binary, second_pose, walk))
        self.assertNotEqual(visual_bytes(first_binary, first_pose, gesture),
                            visual_bytes(second_binary, second_pose, gesture))

        manifest, binary = Path(second['manifest']), Path(second['frames'])
        inodes = manifest.stat().st_ino, binary.stat().st_ino
        again = self.call('controller-prepare')
        self.assertEqual((again['rebuilt'], again['reused'], again['changed']), (0, 2, False))
        self.assertEqual((manifest.stat().st_ino, binary.stat().st_ino), inodes)

        self.call('set', gesture, '--marker', 'sinal=0.5')
        metadata = self.call('controller-prepare')
        self.assertEqual((metadata['rebuilt'], metadata['reused'], metadata['changed']), (0, 2, True))
        self.assertEqual(Path(metadata['frames']), binary)
        self.assertEqual(binary.stat().st_ino, inodes[1])

        self.call('controller-bind', '--model', 'pessoa', '--off')
        removed = self.call('controller-prepare')
        self.assertEqual((removed['manifest'], removed['frames'], removed['changed']), (None, None, True))
        self.assertFalse(manifest.exists())
        self.assertFalse(self.call('controller-prepare')['changed'])

    def test_layers_are_rehearsed_prepared_and_protect_their_clips(self):
        _append_animation(self.source, 'Curvado', 'mixamorig:LeftForeArm',
                          [(0, 0, 0, 1), (0, .5, 0, .8660254)], times=(0, 1.))
        imported = self.call('import', self.source)
        clips = {row['name']: row['id'] for row in imported['clips']}
        carry, rest = clips['Gesto'], clips['Curvado']
        definition = dict(entry='andar', states=dict(andar=dict(type='auto')), parameters=dict(leva=dict(type='bool')),
                          layers=[dict(id='carga', clip=carry, mode='override', param='leva', mask=dict(bracos=1)),
                                  dict(id='curva', clip=carry, mode='additive', mask=dict(tronco=1),
                                       reference=dict(clip=rest, seconds=.8))])
        self.window('controller-apply', id='carregador', definition=definition)
        source = self.root / 'animacoes' / 'animacoes.json'
        before = source.read_bytes()
        for ident in (carry, rest):
            self.assertIn('carregador/camada', self.call('remove', ident, ok=False)['error'])
        self.assertIn('referência', self.call('set', rest, '--trim', '0', '0.5', ok=False)['error'])
        broken = dict(definition, layers=[dict(definition['layers'][0], mask=dict(pernas=1))])
        refused = self.call('controller-apply', 'carregador', self.write(self.controller_file, broken), ok=False)
        self.assertIn('pernas', refused['error'])
        self.assertEqual(source.read_bytes(), before)
        script = self.write(self.folder / 'ensaio.json', [dict(set=dict(leva=True)), dict(step=1)])
        frame = self.call('controller-preview', 'carregador', script)['frames'][-1]
        self.assertEqual([(row['id'], row['weight']) for row in frame['layers']], [('carga', 1.0), ('curva', 1.0)])
        saved = self.call('profile-save', '--source', imported['id'], '--body', 'elenco/teste.glb',
                          '--name', 'Perfil nativo')
        self.call('controller-bind', '--model', 'pessoa', '--controller', 'carregador', '--profile', saved['id'])
        package = self.call('controller-prepare')
        pose = json.loads(Path(package['manifest']).read_bytes())['poses']['pessoa']
        self.assertEqual(set(pose['clips']), {carry, rest})
        self.assertEqual(self.call('controller-show', 'carregador')['definition'], definition)

    def test_prepare_compiles_poses_and_preserves_the_last_valid_package(self):
        imported = self.call('import', self.source)
        clip = imported['added'][0]
        saved = self.call('profile-save', '--source', imported['id'], '--body', 'elenco/teste.glb',
                          '--name', 'Perfil nativo')
        self.call('controller-apply', 'gesticular', self.write(self.controller_file, graph(clip)))
        composed = dict(entry='grafico', states=dict(grafico=dict(type='graph', graph='gesticular')), transitions=[])
        self.call('controller-apply', 'composto', self.write(self.controller_file, composed))
        self.call('controller-bind', '--model', 'pessoa', '--controller', 'composto', '--profile', saved['id'])
        self.call('controller-bind', '--model', 'pessoa', '--instance', 'casa/npc/segunda', '--off')
        self.assertEqual(self.window('controller-show', id='gesticular')['used_by'],
                         dict(controllers=['composto'], models=['pessoa'], instances=[]))
        package = self.call('controller-prepare')
        manifest = Path(package['manifest'])
        binary = Path(package['frames'])
        document = json.loads(manifest.read_bytes())
        self.assertEqual(document['models'], {'pessoa': 'composto'})
        self.assertEqual(document['instances'], {'casa/npc/segunda': ''})
        pose = document['poses']['pessoa']
        block = pose['clips'][clip]
        frames = unpack_poses(binary.read_bytes(), pose, block)
        self.assertTrue(any(channel >= len(pose['parents']) for channel in block['varying']))
        self.assertLess(package['pose_bytes'], package['raw_pose_bytes'])
        self.assertGreater(float(np.max(np.abs(frames[0, :, 3:] - frames[len(frames)//2, :, 3:]))), .15)
        previous = manifest.read_bytes(), binary.read_bytes()
        self.call('profile-remove', saved['id'])
        result = self.call('controller-prepare', ok=False)
        self.assertIn('perfil', result['error'].lower())
        self.assertEqual((manifest.read_bytes(), binary.read_bytes()), previous)

    def test_prepare_extracts_trimmed_reversed_root_from_child_hips(self):
        base = {'Base': (None, (0., 0., 0.))}
        source_bones = base | SOURCE | {'Hips': ('Base', SOURCE['Hips'][1])}
        body_bones = base | humanoid(BLENDER, leg=1., trunk=.6, arm=.3, width=.2)
        body_bones['Hips'] = 'Base', body_bones['Hips'][1]
        # O helper grava dois pontos a 0 e 1 s; sem interpolação explícita, GLTF usa LINEAR.
        source = skeleton(self.folder / 'passada.glb', source_bones, clips=[
            ('Passada', [('Hips', 'translation', [SOURCE['Hips'][1], (0., 1., 2.)])]),
        ])
        body = skeleton(self.cast / 'teste.glb', body_bones, skinned='Hips')
        original = source.read_bytes()
        imported = self.call('import', source)
        clip = imported['added'][0]
        saved = self.call('profile-save', '--source', imported['id'], '--body', 'elenco/teste.glb',
                          '--name', 'Perfil com base')
        self.call('controller-apply', 'passada', self.write(self.controller_file, graph(clip)))
        self.call('controller-bind', '--model', 'pessoa', '--controller', 'passada', '--profile', saved['id'])

        package = self.call('controller-prepare')
        document = json.loads(Path(package['manifest']).read_bytes())
        self.assertNotIn('root_offset', document['poses']['pessoa']['clips'][clip])

        self.call('set', clip, '--trim', '.25', '.75', '--speed', '2', '--reverse', '--loop', '--root-motion')
        package = self.call('controller-prepare')
        document = json.loads(Path(package['manifest']).read_bytes())
        timing = document['clips'][clip]
        self.assertAlmostEqual(timing['duration'], .25)
        self.assertTrue(timing['loop'])
        pose = document['poses']['pessoa']
        block = pose['clips'][clip]
        binary = Path(package['frames']).read_bytes()
        root_offset, frames = block['root_offset'], block['frames']
        root = np.frombuffer(binary, dtype='<f4', offset=root_offset, count=2 * frames).reshape(frames, 2)
        np.testing.assert_allclose(root[[0, -1]], [(0., 0.), (0., -1.)], atol=.001, rtol=0)
        self.assertGreater(frames, 2)
        np.testing.assert_allclose(root[:, 0], 0., atol=.001, rtol=0)
        np.testing.assert_allclose(root[:, 1], np.linspace(0., -1., frames), atol=.001, rtol=0)
        skin = actors.read_skeleton(actors.SourceGlb(body), 'pessoa', body)
        hips, joints = skin.names.index('Hips'), len(skin.joints)
        self.assertEqual(pose['parents'][hips], skin.names.index('Base'))
        samples = unpack_poses(binary, pose, block)
        np.testing.assert_allclose(samples[:, hips, (0, 2)],
                                   np.broadcast_to(skin.rest[hips, (0, 2)], (frames, 2)), atol=.001, rtol=0)
        with patch.dict(os.environ, UMBRA_PROJECT=str(self.root)):
            stored = animation_library.folder() / imported['sources'][imported['id']]['file']
        self.assertEqual(stored.read_bytes(), original)
        self.assertEqual(source.read_bytes(), original)


if __name__ == '__main__':
    unittest.main()
