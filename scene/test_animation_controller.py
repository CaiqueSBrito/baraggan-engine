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
import editor
from test_actors import person
from test_cast_cli import _append_animation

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


class AnimationControllerTests(unittest.TestCase):
    def setUp(self):
        if not controllers._VALIDATOR.is_file():
            self.skipTest('Compile o alvo animation-check para provar a autoria nativa.')
        folder = TemporaryDirectory()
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
        frames = np.frombuffer(binary.read_bytes(), dtype='<f4', offset=block['offset']).reshape(
            block['frames'], len(pose['parents']), 7)
        self.assertGreater(float(np.max(np.abs(frames[0, :, 3:] - frames[len(frames)//2, :, 3:]))), .15)
        previous = manifest.read_bytes(), binary.read_bytes()
        self.call('profile-remove', saved['id'])
        result = self.call('controller-prepare', ok=False)
        self.assertIn('perfil', result['error'].lower())
        self.assertEqual((manifest.read_bytes(), binary.read_bytes()), previous)


if __name__ == '__main__':
    unittest.main()
