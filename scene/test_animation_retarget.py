"""Retargeting: o mesmo gesto em corpos diferentes mantém comprimento e direção; recusa não toca no perfil."""
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest import mock

import numpy as np

import actor_motion
import animation_library
import editor
from structure import Invalid
from test_species import Glb

RUN = Path(__file__).resolve().parents[1] / 'run'
IDENTITY = (0., 0., 0., 1.)
QUARTER_Z = (0., 0., 2 ** -.5, 2 ** -.5)    # +X vira +Y
QUARTER_X = (-2 ** -.5, 0., 0., 2 ** -.5)   # +Z vira +Y
# Eixos locais quaisquer: o resultado em mundo não pode depender deles.
AXES = np.array(((0., 0., 1.), (1., 0., 0.), (0., 1., 0.)))


def skeleton(path, bones, *, axes=np.eye(3), scale=1., clips=(), skinned=None):
    """GLB de `{osso: (pai, posição de mundo)}`; `skinned` prende um triângulo a esse osso."""
    names = list(bones)
    armature = np.diag((scale, scale, scale, 1.))
    worlds = {}
    for name, (_, position) in bones.items():
        worlds[name] = np.eye(4)
        worlds[name][:3, :3], worlds[name][:3, 3] = axes * scale, position
    glb = Glb()
    for name, (parent, _) in bones.items():
        local = np.linalg.inv(worlds[parent] if parent else armature) @ worlds[name]
        glb.data['nodes'].append(dict(name=name, translation=local[:3, 3].tolist(),
                                      rotation=actor_motion._matrix_quats(local[:3, :3]).tolist()))
    for index, (parent, _) in enumerate(bones.values()):
        if parent:
            glb.data['nodes'][names.index(parent)].setdefault('children', []).append(index)
    glb.data['nodes'].append(dict(name='Armadura', scale=[scale] * 3,
                                  children=[i for i, (parent, _) in enumerate(bones.values()) if not parent]))
    glb.data['scenes'] = [dict(nodes=[len(names)])]
    glb.data['skins'] = [dict(joints=list(range(len(names))))]
    if skinned:
        at = np.asarray(bones[skinned][1], dtype=float)
        joint = names.index(skinned)
        glb.data['skins'][0]['inverseBindMatrices'] = glb.add(np.stack([np.linalg.inv(worlds[n]).T for n in names]))
        glb.data['materials'] = [dict(pbrMetallicRoughness=dict(baseColorFactor=[1, 0, 0, 1]))]
        glb.data['meshes'] = [dict(primitives=[dict(material=0, attributes=dict(
            POSITION=glb.add([at, at + (.05, 0, 0), at + (0, .05, 0)]),
            JOINTS_0=glb.add([(joint, 0, 0, 0)] * 3, 'H'), WEIGHTS_0=glb.add([(1, 0, 0, 0)] * 3)))])]
        glb.data['nodes'].append(dict(name='Casca', mesh=0, skin=0))
        glb.data['scenes'][0]['nodes'].append(len(names) + 1)
    animations = []
    for clip, tracks in clips:
        samplers, channels = [], []
        for bone, kind, keys in tracks:
            channels.append(dict(sampler=len(samplers), target=dict(node=names.index(bone), path=kind)))
            samplers.append(dict(input=glb.add([0., 1.]), output=glb.add(keys)))
        animations.append(dict(name=clip, samplers=samplers, channels=channels))
    if animations:
        glb.data['animations'] = animations
    path.parent.mkdir(parents=True, exist_ok=True)
    return glb.save(path)


BLENDER = dict(hips='Hips', spine='Spine', head='Head', arm='UpperArm.{}', forearm='Forearm.{}', hand='Hand.{}',
               thigh='Thigh.{}', shin='Shin.{}', foot='Foot.{}')
MIXAMO = dict(hips='mixamorig:Hips', spine='mixamorig:Spine', head='mixamorig:Head', arm='mixamorig:{}Arm',
              forearm='mixamorig:{}ForeArm', hand='mixamorig:{}Hand', thigh='mixamorig:{}UpLeg',
              shin='mixamorig:{}Leg', foot='mixamorig:{}Foot')


def humanoid(names, *, leg, trunk, arm, width, drop=0.):
    """Em pé, de frente para +Z, esquerda em +X; `drop` baixa os braços em radianos (pose em A)."""
    chest = leg + trunk
    bones = {names['hips']: (None, (0, leg, 0)), names['spine']: (names['hips'], (0, leg + trunk / 2, 0)),
             names['head']: (names['spine'], (0, chest + .2, 0))}
    for side, word, out in (('L', 'Left', 1.), ('R', 'Right', -1.)):
        def named(part):
            return names[part].format(word if 'mixamorig' in names[part] else side)

        step = np.array((out * np.cos(drop), -np.sin(drop), 0)) * arm
        shoulder = np.array((out * width, chest, 0))
        bones[named('arm')] = names['spine'], shoulder
        bones[named('forearm')] = named('arm'), shoulder + step
        bones[named('hand')] = named('forearm'), shoulder + 2 * step
        bones[named('thigh')] = names['hips'], (out * .1, leg, 0)
        bones[named('shin')] = named('thigh'), (out * .1, leg / 2, 0)
        bones[named('foot')] = named('shin'), (out * .1, 0, 0)
    return bones


SOURCE = humanoid(BLENDER, leg=1.0, trunk=.6, arm=.3, width=.2)
SHORT = humanoid(BLENDER, leg=.5, trunk=.3, arm=.4, width=.15)
TALL = humanoid(MIXAMO, leg=1.2, trunk=.7, arm=.35, width=.25, drop=.8)
WAVE = ('Acenar', [('UpperArm.L', 'rotation', [IDENTITY, QUARTER_Z]),
                   ('Hips', 'translation', [(0, 1.0, 0), (0, 1.2, 0)])])
BEAST = {'Bacia': (None, (0, 1, 0)), 'Pescoco': ('Bacia', (0, 1, .5)), 'Cabeca': ('Pescoco', (0, 1, 1.)),
         'Cauda': ('Bacia', (0, 1, -.5)), 'Ponta': ('Cauda', (0, 1, -1.))}
LONG_BEAST = {'Bacia': (None, (0, 2, 0)), 'Pescoco': ('Bacia', (0, 2, .8)), 'Cabeca': ('Pescoco', (0, 3.0, 2.4)),
              'Cauda': ('Bacia', (0, 2, -1.5)), 'Ponta': ('Cauda', (0, 1.5, -3.))}
REAR = ('Empinar', [('Pescoco', 'rotation', [IDENTITY, QUARTER_X])])


class RetargetTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory(dir='/var/tmp')
        self.addCleanup(temp.cleanup)
        self.outside = Path(temp.name).resolve()
        self.root = self.outside / 'projeto'
        self.root.mkdir()
        (self.root / 'projeto.json').write_text(json.dumps(dict(nome='Outro', planta='plan.json')))
        self.enterContext(mock.patch.dict(os.environ, UMBRA_PROJECT=str(self.root)))

    def ask(self, op, **fields):
        return animation_library.request(dict(op=op, **fields))

    def from_window(self, op, **fields):
        session = SimpleNamespace(view=None, terrain_work=None)
        raw = editor.Session.request(session, 'animation', 0, [json.dumps(dict(op=op, **fields)).encode()])
        return json.loads(raw[4:])

    def cli(self, *args):
        process = subprocess.run([RUN, 'animation', *args, '--json'], check=True, capture_output=True, text=True)
        return json.loads(process.stdout)

    def catalog(self):
        return (self.root / 'animacoes' / 'animacoes.json').read_bytes()

    def body(self, name, bones, **options):
        skeleton(self.root / 'modelos' / f'{name}.glb', bones, **options)
        return f'modelos/{name}.glb'

    def source(self, name, bones, *clips):
        path = skeleton(self.outside / f'{name}.glb', bones, clips=clips)
        self.ask('import', file=str(path))

    def assert_lengths(self, preview):
        rest = np.array(preview['rest'])
        frames = np.array(preview['frames'])
        for bone, parent in enumerate(preview['parents']):
            if parent >= 0:
                np.testing.assert_allclose(np.linalg.norm(frames[:, bone] - frames[:, parent], axis=1),
                                           np.linalg.norm(rest[bone] - rest[parent]), rtol=1e-4)

    def direction(self, preview, start, end, frame=-1):
        points, names = preview['frames'][frame], preview['names']
        way = np.subtract(points[names.index(end)], points[names.index(start)])
        return way / np.linalg.norm(way)

    def test_same_gesture_on_humanoids_of_other_proportions_axes_names_and_scale(self):
        self.source('gesto', SOURCE, WAVE)
        short = self.body('baixo', SHORT, skinned='Hand.L')
        tall = self.body('alto', TALL, axes=AXES, scale=.01)
        listed = {row['body']: row for row in self.ask('bodies')['bodies']}
        self.assertEqual((listed[short]['bones'], listed[tall]['skinned']), (15, True))
        for body, bones, names, factor in ((short, SHORT, BLENDER, .5), (tall, TALL, MIXAMO, 1.2)):
            with self.subTest(body=body):
                proposal = self.ask('suggest', source='gesto', body=body)
                self.assertEqual((proposal['mode'], proposal['problems'], len(proposal['pairs'])), ('humanoide', [], 15))
                trial = self.ask('retarget', clip='gesto.acenar', body=body)
                preview = trial['preview']
                self.assertAlmostEqual(trial['ratio'], factor, places=5)
                self.assert_lengths(preview)
                arm, forearm, hand = (names[part].format('Left' if names is MIXAMO else 'L')
                                      for part in ('arm', 'forearm', 'hand'))
                np.testing.assert_allclose(self.direction(preview, arm, forearm), (0, 1, 0), atol=1e-4)
                np.testing.assert_allclose(self.direction(preview, forearm, hand), (0, 1, 0), atol=1e-4)
                other = names['arm'].format('Right' if names is MIXAMO else 'R')
                below = names['forearm'].format('Right' if names is MIXAMO else 'R')
                np.testing.assert_allclose(self.direction(preview, other, below), (-1, 0, 0), atol=1e-4)
                hips = preview['names'].index(names['hips'])
                np.testing.assert_allclose(np.subtract(preview['frames'][-1][hips], preview['rest'][hips]),
                                           (0, .2 * factor, 0), atol=1e-4)
                np.testing.assert_allclose(preview['rest'][preview['names'].index(forearm)], bones[forearm][1],
                                           atol=1e-4)
        preview = self.ask('retarget', clip='gesto.acenar', body=short, mesh_frame=12)['preview']
        np.testing.assert_allclose(preview['mesh']['positions'][0], preview['frames'][12][preview['names'].index('Hand.L')],
                                   atol=1e-4)

    def test_creature_keeps_its_own_rest_and_moves_by_the_source_turn(self):
        self.source('fera', BEAST, REAR)
        body = self.body('longa', LONG_BEAST, axes=AXES)
        proposal = self.ask('suggest', source='fera', body=body)
        self.assertEqual((proposal['mode'], proposal['problems'], proposal['translate']), ('proprio', [], ['Bacia']))
        forced = self.ask('check', source='fera', body=body, mode='humanoide')
        self.assertIn('esqueleto', {item['code'] for item in forced['problems']})
        preview = self.ask('retarget', clip='fera.empinar', body=body)['preview']
        self.assert_lengths(preview)
        np.testing.assert_allclose(self.direction(preview, 'Pescoco', 'Cabeca', 0), np.array((0, 1, 1.6)) / np.hypot(1, 1.6),
                                   atol=1e-4)
        np.testing.assert_allclose(self.direction(preview, 'Pescoco', 'Cabeca'),
                                   np.array((0, 1.6, -1)) / np.hypot(1, 1.6), atol=1e-4)
        np.testing.assert_allclose(preview['frames'][-1][preview['names'].index('Ponta')], (0, 1.5, -3.), atol=1e-4)
        self.ask('profile-save', name='Fera longa', source='fera', body=body)
        saved = self.catalog()
        with self.assertRaisesRegex(Invalid, 'não fica abaixo'):
            self.ask('profile-save', id='fera-longa', changes=dict(Pescoco='Cabeca', Cabeca='Pescoco'))
        self.assertEqual(self.catalog(), saved)

    def test_bar_profiles_and_character(self):
        body = self.body('baixo', SHORT)
        catalog = self.root / 'elenco' / 'elenco.json'
        catalog.parent.mkdir()
        card_file = '../' + body
        catalog.write_text(json.dumps(dict(characters=[dict(id='primeiro', name='Primeiro', file=card_file)])))
        self.source('gesto', SOURCE, WAVE)
        runtime = self.outside / 'runtime'
        runtime.mkdir(mode=0o700)
        env = dict(os.environ, UMBRA_PROJECT=str(self.outside / 'absent'),
                   UMBRA_CACHE=str(self.outside / 'cache'), UMBRA_CONFIG_DIR=str(self.outside / 'config'),
                   XDG_CACHE_HOME=str(self.outside / 'xdg-cache'), XDG_CONFIG_HOME=str(self.outside / 'xdg-config'),
                   XDG_DATA_HOME=str(self.outside / 'xdg-data'), XDG_RUNTIME_DIR=str(runtime),
                   LOCALAPPDATA=str(runtime), TMPDIR=str(self.outside), PYTHONDONTWRITEBYTECODE='1')

        def snapshot():
            return {path.relative_to(self.root): path.read_bytes()
                    for path in self.root.rglob('*') if path.is_file()}

        for engine in (False, True):
            with self.subTest(engine=engine):
                def bar(*args, ok=True):
                    prefix = [str(RUN), '--project', str(self.root), 'bar'] if engine else [str(RUN.parent.parent / 'bar')]
                    suffix = [] if engine else ['--project', str(self.root)]
                    result = subprocess.run([*prefix, 'animation', *map(str, args), *suffix, '--json'],
                                            env=env, capture_output=True, text=True)
                    self.assertEqual(result.returncode, 0 if ok else 1, result.stderr + result.stdout)
                    payload = json.loads(result.stdout)
                    self.assertIs(payload['ok'], ok)
                    return payload

                before = snapshot()
                bodies = bar('bodies', '--all')
                self.assertIn(body, [row['body'] for row in bodies['bodies']])
                pairs = ('--pair', 'UpperArm.L=UpperArm.L', '--pair', 'Forearm.L=Forearm.L')
                suggestion = bar('suggest', 'gesto', '--body', body, *pairs)
                checked = bar('check', '--source', 'gesto', '--body', body, *pairs)
                self.assertEqual(suggestion['problems'], [])
                self.assertEqual(checked['problems'], [])
                self.assertEqual(snapshot(), before)
                saved = bar('profile-save', '--name', 'Baixo', '--source', 'gesto', '--body', body, *pairs)
                ident = saved['id']
                self.assertIn(ident, [row['id'] for row in bar('profile-list')['profiles']])
                shown = bar('profile-show', ident)
                self.assertEqual(shown['profile']['body'], body)
                legacy = subprocess.run([str(RUN), '--project', str(self.root), 'animation', 'profile-show',
                                         ident, '--json'], env=env, capture_output=True, text=True, check=True)
                self.assertEqual(shown, json.loads(legacy.stdout))
                before = snapshot()
                profile = bar('retarget', 'gesto.acenar', '--profile', ident)
                character = bar('retarget', 'gesto.acenar', '--character', 'primeiro', '--expect-file', card_file)
                self.assertEqual(character['preview'], profile['preview'])
                self.assertEqual((character['character'], character['profile']), ('primeiro', ident))
                refused = bar('retarget', 'gesto.acenar', '--character', 'primeiro',
                              '--expect-file', 'antigo.glb', ok=False)
                self.assertEqual(refused['detail']['field'], 'expect_file')
                self.assertEqual(snapshot(), before)
                bar('profile-remove', ident)
                self.assertNotIn(ident, [row['id'] for row in bar('profile-list')['profiles']])
                print(json.dumps(dict(proof='bar_profiles_and_character', engine=engine, profile=ident,
                                      clip='gesto.acenar', bones=len(profile['preview']['names']),
                                      frames=len(profile['preview']['frames'])), ensure_ascii=False), flush=True)

    def test_character_trial_uses_the_card_body_and_preserves_authorship(self):
        short = self.body('baixo', SHORT)
        tall = self.body('alto', TALL)
        other = self.body('outro', SHORT)
        unbound = self.body('livre', SHORT)
        catalog = self.root / 'elenco' / 'elenco.json'
        catalog.parent.mkdir()
        entries = [
            dict(id='primeiro', name='Primeiro', file='../' + short),
            dict(id='segundo', name='Segundo', file='../' + tall),
            dict(id='terceiro', name='Terceiro', file='../' + unbound),
        ]
        catalog.write_text(json.dumps(dict(characters=entries)), encoding='utf-8')
        self.source('gesto', SOURCE, WAVE)
        self.source('fera', BEAST, REAR)
        for name, body_ref in (('Alfa', short), ('Zeta', short), ('Alto', tall), ('Outro', other)):
            self.ask('profile-save', name=name, source='gesto', body=body_ref)
        animation = self.root / 'animacoes' / 'animacoes.json'
        data = json.loads(animation.read_text(encoding='utf-8'))
        data.setdefault('bindings', {}).setdefault('models', {})['primeiro'] = {
            'profiles': ['outro', 'zeta', 'alfa']
        }
        animation.write_text(json.dumps(data, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
        before = {path.relative_to(self.root): path.read_bytes()
                  for path in self.root.rglob('*') if path.is_file()}

        card = self.from_window('retarget', clip='gesto.acenar', character='primeiro',
                                expect_file=entries[0]['file'])
        terminal = self.cli('retarget', 'gesto.acenar', '--character', 'primeiro',
                            '--expect-file', entries[0]['file'])
        preferred = self.ask('retarget', clip='gesto.acenar', profile='zeta')
        self.assertEqual(card, terminal)
        self.assertEqual((card['character'], card['character_name'], card['body'], card['profile']),
                         ('primeiro', 'Primeiro', short, 'zeta'))
        self.assertEqual(card['preview'], preferred['preview'])

        tall_card = self.ask('retarget', clip='gesto.acenar', character='segundo')
        self.assertEqual((tall_card['body'], tall_card['profile']), (tall, 'alto'))
        self.assertEqual(tall_card['preview'], self.ask('retarget', clip='gesto.acenar', profile='alto')['preview'])
        suggestion = self.ask('retarget', clip='gesto.acenar', character='terceiro')
        self.assertIsNone(suggestion['profile'])
        self.assertEqual(suggestion['body'], unbound)
        self.assertEqual(suggestion['preview'], self.ask('retarget', clip='gesto.acenar', body=unbound)['preview'])

        for fields, field in (
            (dict(character='desconhecido'), 'character'),
            (dict(character='primeiro', expect_file='antigo.glb'), 'expect_file'),
            (dict(character='primeiro', profile='zeta'), 'profile'),
            (dict(expect_file=entries[0]['file']), 'expect_file'),
        ):
            with self.subTest(fields=fields), self.assertRaises(Invalid) as error:
                self.ask('retarget', clip='gesto.acenar', **fields)
            self.assertEqual(error.exception.detail['field'], field)
        with self.assertRaises(Invalid) as error:
            self.ask('retarget', clip='fera.empinar', character='segundo')
        self.assertEqual(error.exception.detail['field'], 'pairs')
        after = {path.relative_to(self.root): path.read_bytes()
                 for path in self.root.rglob('*') if path.is_file()}
        self.assertEqual(after, before)

    def test_incompatible_correction_changes_nothing_and_history_is_shared(self):
        self.source('gesto', SOURCE, WAVE)
        body = self.body('alto', TALL, axes=AXES, scale=.01)
        created = self.cli('profile-save', '--name', 'Alto', '--source', 'gesto', '--body', body,
                           '--unpair', 'mixamorig:Spine', '--pair', 'mixamorig:Spine=Spine')
        self.assertEqual(created['id'], 'alto')
        self.assertEqual(self.from_window('profile-show', id='alto'), self.cli('profile-show', 'alto'))
        saved = self.catalog()
        for code, changes in (('lado', {'mixamorig:LeftArm': 'UpperArm.R'}),
                              ('ausente', {'mixamorig:LeftArm': 'Asa'}),
                              ('hierarquia', {'mixamorig:LeftArm': 'Forearm.L', 'mixamorig:LeftForeArm': 'UpperArm.L'}),
                              ('obrigatorio', {'mixamorig:Head': None})):
            with self.subTest(code=code):
                verdict = self.from_window('check', id='alto', changes=changes)
                self.assertFalse(verdict['ok'])
                self.assertIn(code, {item['code'] for item in verdict['problems']})
                with self.assertRaises(Invalid):
                    self.ask('profile-save', id='alto', changes=changes)
                self.assertEqual(self.catalog(), saved)
        self.ask('undo')
        self.assertEqual(self.ask('profile-list')['profiles'], [])

    def test_reimport_keeps_the_map_and_a_new_skeleton_needs_validation(self):
        self.source('gesto', SOURCE, WAVE)
        body = self.body('baixo', SHORT)
        self.ask('profile-save', name='Baixo', source='gesto', body=body)
        pairs = self.ask('profile-show', id='baixo')['profile']['pairs']
        skeleton(self.outside / 'gesto.glb', SOURCE, clips=[WAVE, ('Parado', [('Head', 'rotation', [IDENTITY] * 2)])])
        self.ask('reimport', source='gesto', add=['Parado'])
        shown = self.ask('profile-show', id='baixo')['profile']
        self.assertEqual((shown['status'], shown['pairs']), ('ok', pairs))
        self.ask('retarget', clip='gesto.parado', profile='baixo')

        renamed = {name.replace('Hand.R', 'Wrist.R'): value for name, value in SOURCE.items()}
        skeleton(self.outside / 'gesto.glb', renamed, clips=[WAVE, ('Parado', [('Head', 'rotation', [IDENTITY] * 2)])])
        saved = json.loads(self.catalog())['profiles']
        self.ask('reimport', source='gesto')
        self.assertEqual(json.loads(self.catalog())['profiles'], saved)
        shown = self.ask('profile-show', id='baixo')['profile']
        self.assertEqual(shown['status'], 'revalidar')
        with self.assertRaises(Invalid):
            self.ask('retarget', clip='gesto.acenar', profile='baixo')
        self.ask('profile-save', id='baixo', changes={'Hand.R': 'Wrist.R'})
        self.assertEqual(self.ask('profile-show', id='baixo')['profile']['status'], 'ok')
        self.assert_lengths(self.cli('retarget', 'gesto.acenar', '--profile', 'baixo')['preview'])


if __name__ == '__main__':
    unittest.main()
