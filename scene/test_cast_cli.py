"""Testes do backend, CLI e empacotamento de personagens importados (`cast.py`, `cast_cli.py`)."""
import argparse
import json
import os
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest import mock

import numpy as np

import actor_motion
import actors
import cast
import cast_cli
import project
import studio
from test_actors import BODY, Package, person
from test_species import Glb

ENGINE_RUN = Path(__file__).resolve().parents[1] / 'run'


def _append_animation(glb_path: Path, name: str, bone_name: str, quats, times=(0.0, 1.0)):
    """Acrescenta uma animação de rotação a um GLB existente."""
    raw = glb_path.read_bytes()
    size = struct.unpack_from('<I', raw, 12)[0]
    data = json.loads(raw[20:20 + size])
    glb = Glb()
    glb.data = data
    glb.binary = bytearray(raw[28 + size:])
    node_idx = next(i for i, n in enumerate(data['nodes']) if n.get('name') == bone_name)
    t_acc = glb.add([[t] for t in times], 'f')
    r_acc = glb.add([list(q) for q in quats], 'f')
    data['accessors'][r_acc]['type'] = 'VEC4'
    data['accessors'][r_acc]['count'] = len(quats)
    data['accessors'][t_acc]['type'] = 'SCALAR'
    data['accessors'][t_acc]['count'] = len(times)
    data['accessors'][t_acc]['min'] = [float(min(times))]
    data['accessors'][t_acc]['max'] = [float(max(times))]
    anim = {
        'name': name,
        'samplers': [{'input': t_acc, 'output': r_acc, 'interpolation': 'LINEAR'}],
        'channels': [{'sampler': 0, 'target': {'node': node_idx, 'path': 'rotation'}}],
    }
    data.setdefault('animations', []).append(anim)
    return glb.save(glb_path)


def _static_glb(path: Path):
    """GLB com uma malha simples sem esqueleto."""
    glb = Glb()
    glb.data['meshes'] = [{
        'primitives': [{'attributes': {'POSITION': glb.add([(0, 0, 0), (1, 0, 0), (0, 1, 0)])}}]
    }]
    glb.data['nodes'] = [{'name': 'Estatico', 'mesh': 0}]
    glb.data['scenes'] = [{'nodes': [0]}]
    return glb.save(path)


def _add_minimal_normals(glb_path: Path):
    """Garante atributo NORMAL para que actors.build empacote o GLB sintético."""
    raw = glb_path.read_bytes()
    size = struct.unpack_from('<I', raw, 12)[0]
    data = json.loads(raw[20:20 + size])
    glb = Glb()
    glb.data = data
    glb.binary = bytearray(raw[28 + size:])
    for mesh in data.get('meshes', ()):
        for prim in mesh.get('primitives', ()):
            attrs = prim.setdefault('attributes', {})
            if 'NORMAL' not in attrs:
                count = data['accessors'][attrs['POSITION']]['count']
                n_acc = glb.add([(0.0, 0.0, 1.0)] * count, 'f')
                attrs['NORMAL'] = n_acc
    return glb.save(glb_path)


def _make_project(root: Path) -> Path:
    proj = root / 'proj'
    scenes = proj / 'cenas'
    scenes.mkdir(parents=True)
    (proj / 'projeto.json').write_text(
        json.dumps({'formato': 1, 'nome': 'TesteCast', 'planta': 'casa.json'}, ensure_ascii=False),
        encoding='utf-8',
    )
    (scenes / 'casa.json').write_text(
        json.dumps({
            'buildings': [{
                'id': 'A',
                'classification': 'playable',
                'entities': {'A': {'components': {'classification': 'playable'}}},
            }],
            'studio': {'npcs': {}, 'players': {}},
        }, ensure_ascii=False),
        encoding='utf-8',
    )
    return proj


class ActorMotionRolesTests(unittest.TestCase):
    def test_clip_roles_and_auto_match(self):
        self.assertEqual([k for k, *_ in actor_motion.CLIP_ROLES], list(actor_motion.RESIDENT_CLIPS))
        self.assertEqual(actor_motion.role_label('Talk'), 'Falando')
        self.assertTrue(actor_motion.clip_loops('Talk'))
        self.assertFalse(actor_motion.clip_loops('Sit'))
        self.assertEqual(actor_motion.resolve_role('falando'), 'Talk')
        self.assertEqual(actor_motion.resolve_role('Em pe'), 'Stand')
        self.assertEqual(actor_motion.auto_match_clip('mixamo.com|Talk'), 'Talk')
        self.assertEqual(actor_motion.auto_match_clip('Armature|char_sitting'), 'Sit')
        self.assertIsNone(actor_motion.auto_match_clip('walk'))
        self.assertIsNone(actor_motion.auto_match_clip('andar'))
        self.assertIsNone(actor_motion.auto_match_clip('run'))
        self.assertIsNone(actor_motion.auto_match_clip('correr'))
        self.assertIsNone(actor_motion.auto_match_clip('Aceno'))
        self.assertIsNone(actor_motion.auto_match_clip('wave'))
        auto_names = actor_motion.auto_role_names()
        self.assertIn('Falando', auto_names)
        self.assertIn('talk', auto_names['Falando'])


class CastCliTests(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory(prefix='test-cast-')
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.proj = _make_project(self.root)
        self.old_env = os.environ.get('UMBRA_PROJECT')
        os.environ['UMBRA_PROJECT'] = str(self.proj)
        project._STATE = None
        self.addCleanup(self._restore_project)

    def _restore_project(self):
        if self.old_env is None:
            os.environ.pop('UMBRA_PROJECT', None)
        else:
            os.environ['UMBRA_PROJECT'] = self.old_env
        project._STATE = None

    def _make_humanoid(self, name: str, *, without=(), anim_name=None, anim_bone=None, anim_quats=None):
        path = self.root / name
        person(path, naming=4)  # unreal naming: pelvis, lowerarm_l, upperarm_r...
        if without:
            raw = path.read_bytes()
            size = struct.unpack_from('<I', raw, 12)[0]
            data = json.loads(raw[20:20 + size])
            glb = Glb()
            glb.data = data
            glb.binary = bytearray(raw[28 + size:])
            # Renomeia o osso removido para simular ausência sem quebrar a hierarquia de índices da malha.
            name_map = {row[0]: row[4] for row in BODY}
            for key in without:
                target_name = name_map[key]
                for node in data['nodes']:
                    if node.get('name') == target_name:
                        node['name'] = f'extra_{key}'
            glb.save(path)
        _add_minimal_normals(path)
        if anim_name and anim_bone and anim_quats:
            _append_animation(path, anim_name, anim_bone, anim_quats, times=(0.0, 1.0))
        return path

    def test_check_valid_and_invalid_models(self):
        good = self._make_humanoid(
            'bom.glb',
            anim_name='Aceno',
            anim_bone='upperarm_r',
            anim_quats=[(0, 0, 0, 1), (0, 0, 0.7071068, 0.7071068)],
        )
        res = cast.check_character(good)
        self.assertTrue(res['ok'])
        self.assertTrue(res['valido'])
        self.assertGreater(res['altura'], 0)
        self.assertGreater(res['triangulos'], 0)
        self.assertTrue(res['ossos_achados'])
        self.assertIn('Falando', res['papeis_automaticos'])
        self.assertEqual(len(res['clipes']), 1)
        self.assertEqual(res['clipes'][0]['nome'], 'Aceno')
        self.assertAlmostEqual(res['clipes'][0]['duracao'], 1.0, places=2)
        self.assertIsNone(res['clipes'][0]['papel_sugerido'])

        bad_arm = self._make_humanoid('sem_antebraco.glb', without=('forel',))
        res_bad = cast.check_character(bad_arm)
        self.assertFalse(res_bad['ok'])
        self.assertFalse(res_bad['valido'])
        self.assertIn('falta o antebraço esquerdo', res_bad['problemas'])
        self.assertEqual(set(res_bad['detail']), {'entity', 'field', 'cause', 'fix'})

        static = _static_glb(self.root / 'estatico.glb')
        res_static = cast.check_character(static)
        self.assertFalse(res_static['ok'])
        self.assertFalse(res_static['valido'])
        self.assertEqual(set(res_static['detail']), {'entity', 'field', 'cause', 'fix'})

        fake_fbx = self.root / 'modelo.fbx'
        fake_fbx.write_bytes(b'FBX')
        with mock.patch('cast.find_blender', return_value=None):
            with self.assertRaises(cast.Invalid) as ctx:
                cast.check_character(fake_fbx)
        self.assertIn('Blender', str(ctx.exception))
        self.assertIn('GLB', ctx.exception.detail['fix'])

    def test_first_add_preserves_free_body_and_undo_restores(self):
        before = cast.list_characters()
        self.assertFalse(before['projeto_proprio'])
        self.assertEqual([c['id'] for c in before['personagens']], ['corpo'])

        model = self._make_humanoid('visitante.glb')
        cast.add_character(model, char_id='visitante', name='Visitante')
        catalog_path = self.proj / 'elenco' / 'elenco.json'
        self.assertTrue(catalog_path.is_file())
        self.assertTrue((self.proj / 'elenco' / 'visitante.glb').is_file())

        after = cast.list_characters()
        self.assertTrue(after['projeto_proprio'])
        self.assertEqual([c['id'] for c in after['personagens']], ['corpo', 'visitante'])
        self.assertTrue(after['pode_desfazer'])

        cast.undo_cast()
        self.assertFalse(catalog_path.exists())
        reverted = cast.list_characters()
        self.assertFalse(reverted['projeto_proprio'])
        self.assertEqual([c['id'] for c in reverted['personagens']], ['corpo'])

    def test_edit_catalog_with_relative_player_assets(self):
        model = self._make_humanoid('visitante.glb')
        catalog = self.proj / 'elenco' / 'elenco.json'
        catalog.parent.mkdir()
        player = dict(id='jogador', name='Jogador', kind='player', file='jogador.glb',
                      outfit='roupa.npz', view='vista.npz')
        (catalog.parent / player['file']).write_bytes(model.read_bytes())
        for field in ('outfit', 'view'):
            np.savez(catalog.parent / player[field])
        characters = cast.read(project.FREE_CAST)['characters']
        catalog.write_text(json.dumps(dict(characters=characters, extras=[player])), encoding='utf-8')

        cast.add_character(model, char_id='visitante', name='Visitante')
        cast.set_character('visitante', name='Guia')
        _, characters, (extra,) = actors.load_catalog(catalog)
        self.assertEqual(characters[-1]['name'], 'Guia')
        for field in ('file', 'outfit', 'view'):
            self.assertEqual(extra[field], catalog.parent / player[field])
        self.assertEqual(json.loads(catalog.read_text())['extras'], [player])

        (catalog.parent / player['view']).unlink()
        before = catalog.read_bytes()
        with self.assertRaisesRegex(cast.Invalid, 'modelo de vista não encontrado'):
            cast.set_character('visitante', name='Não gravar')
        self.assertEqual(catalog.read_bytes(), before)

    def test_full_cycle_and_pack_clips(self):
        model = self._make_humanoid(
            'ator.glb',
            anim_name='Aceno',
            anim_bone='upperarm_r',
            anim_quats=[(0, 0, 0, 1), (0, 0, 0.7071068, 0.7071068)],
        )
        ext = self._make_humanoid(
            'externo.glb',
            anim_name='Sentar',
            anim_bone='thigh_l',
            anim_quats=[(0, 0, 0, 1), (0.5, 0, 0, 0.8660254)],
        )

        cast.add_character(
            model,
            char_id='visitante',
            name='Visitante',
            moves_like='corpo',
            clips=[f'Falando=Aceno', f'Sentado={ext}:Sentar'],
        )

        # Empacota com actors.build e confere clipes Talk e Sit no VACT v8.
        pkg_path = self.root / 'elenco.vig'
        actors.build(pkg_path, catalog=self.proj / 'elenco' / 'elenco.json')
        pkg = Package(pkg_path)
        vis = next(m for m in pkg.models if m.id == 'visitante')
        self.assertIn('Talk', vis.clips)
        self.assertIn('Sit', vis.clips)
        self.assertTrue(vis.clips['Talk'].loop)
        self.assertFalse(vis.clips['Sit'].loop)
        # Verifica que houve rotação efetiva nos quadros amostrados.
        talk_diff = float(np.max(np.abs(vis.clips['Talk'].frames[-1, :, 3:7] - vis.clips['Talk'].frames[0, :, 3:7])))
        sit_diff = float(np.max(np.abs(vis.clips['Sit'].frames[-1, :, 3:7] - vis.clips['Sit'].frames[0, :, 3:7])))
        self.assertGreater(talk_diff, 0.1)
        self.assertGreater(sit_diff, 0.1)

        # ID duplicado é recusado.
        with self.assertRaises(cast.Invalid) as dup:
            cast.add_character(model, char_id='visitante', name='Outro')
        self.assertEqual(dup.exception.detail['field'], 'id')

        # set -> undo restaura exatamente os mesmos bytes de elenco.json.
        catalog_path = self.proj / 'elenco' / 'elenco.json'
        bytes_before_set = catalog_path.read_bytes()
        cast.set_character('visitante', name='Visitante Editado', clips={'Falando': ''})
        self.assertNotEqual(catalog_path.read_bytes(), bytes_before_set)
        cast.undo_cast()
        self.assertEqual(catalog_path.read_bytes(), bytes_before_set)

        # Uma mudança feita fora do editor não é apagada pelo undo.
        by_hand = bytes_before_set + b'\n'
        catalog_path.write_bytes(by_hand)
        with self.assertRaises(cast.Invalid) as outside:
            cast.undo_cast()
        self.assertEqual(outside.exception.detail['field'], 'undo')
        self.assertEqual(catalog_path.read_bytes(), by_hand)
        catalog_path.write_bytes(bytes_before_set)

        # Recusa remove quando em uso por NPC, jogador ou moves_like.
        scene_path = self.proj / 'cenas' / 'casa.json'
        scene_data = json.loads(scene_path.read_text(encoding='utf-8'))
        scene_data['studio']['npcs']['A/npc/npc-001'] = {
            'name': 'Visitante', 'position': [0, 0, 0], 'yaw': 0, 'model': 'visitante',
        }
        scene_path.write_text(json.dumps(scene_data), encoding='utf-8')
        with self.assertRaises(cast.Invalid) as in_use_npc:
            cast.remove_character('visitante')
        self.assertIn('casa.json', str(in_use_npc.exception))
        self.assertIn('A/npc/npc-001', str(in_use_npc.exception))

        scene_data['studio']['npcs'] = {}
        scene_data['studio']['players']['heroi'] = {'name': 'Heroi', 'model': 'visitante'}
        scene_path.write_text(json.dumps(scene_data), encoding='utf-8')
        with self.assertRaises(cast.Invalid) as in_use_player:
            cast.remove_character('visitante')
        self.assertIn('heroi', str(in_use_player.exception))

        scene_data['studio']['players'] = {}
        scene_path.write_text(json.dumps(scene_data), encoding='utf-8')
        cast.set_character('visitante', moves_like='')
        cast.add_character(model, char_id='irmao', name='Irmao', moves_like='visitante')
        with self.assertRaises(cast.Invalid) as in_use_donor:
            cast.remove_character('visitante')
        self.assertIn('irmao', str(in_use_donor.exception))

        # Remove o dependente, remove visitante e desfaz conferindo bytes exatos.
        cast.remove_character('irmao')
        bytes_before_remove = catalog_path.read_bytes()
        glb_bytes_before = (self.proj / 'elenco' / 'visitante.glb').read_bytes()
        cast.remove_character('visitante')
        self.assertFalse((self.proj / 'elenco' / 'visitante.glb').exists())
        cast.undo_cast()
        self.assertEqual(catalog_path.read_bytes(), bytes_before_remove)
        self.assertEqual((self.proj / 'elenco' / 'visitante.glb').read_bytes(), glb_bytes_before)

    def test_subprocess_cli_json(self):
        good = self._make_humanoid('cli_ator.glb')
        bad = self._make_humanoid('cli_ruim.glb', without=('forel',))
        xdg = self.root / 'xdg'
        env = {
            **os.environ,
            'XDG_CONFIG_HOME': str(xdg / 'config'),
            'XDG_DATA_HOME': str(xdg / 'data'),
        }
        res_list = subprocess.run(
            [str(ENGINE_RUN), '--project', str(self.proj), 'cast', 'list', '--json'],
            env=env, capture_output=True, text=True, check=False,
        )
        self.assertEqual(res_list.returncode, 0, res_list.stderr)
        data = json.loads(res_list.stdout)
        self.assertTrue(data['ok'])
        self.assertEqual([c['id'] for c in data['personagens']], ['corpo'])

        res_bad = subprocess.run(
            [str(ENGINE_RUN), '--project', str(self.proj), 'cast', 'check', str(bad), '--json'],
            env=env, capture_output=True, text=True, check=False,
        )
        self.assertEqual(res_bad.returncode, 1)
        err = json.loads(res_bad.stderr)
        self.assertFalse(err['ok'])
        self.assertIn('falta o antebraço esquerdo', err['problemas'])

        res_add = subprocess.run(
            [str(ENGINE_RUN), '--project', str(self.proj), 'cast', 'add', str(good),
             '--id', 'cli-vis', '--name', 'CLI Visitante', '--json'],
            env=env, capture_output=True, text=True, check=False,
        )
        self.assertEqual(res_add.returncode, 0, res_add.stderr)
        self.assertTrue(json.loads(res_add.stdout)['ok'])

    def _report_cli(self):
        parser = argparse.ArgumentParser()
        cast_cli.register(parser.add_subparsers())
        args = parser.parse_args(['cast', 'report', '--project', str(self.proj)])
        return args.handler(args)

    def test_report_lists_slowest_first_and_explains_bad_file(self):
        self.assertEqual(self._report_cli(), {'ok': True, 'disponivel': False})
        path = project.BUILD / 'dev' / 'elenco-report.json'
        path.parent.mkdir(parents=True)
        fast = dict(id='a', name='Ana', reason='sem mudança', duration_s=0.1, bytes=10, cached=True)
        slow = dict(id='b', name='Bia', reason='modelo alterado', duration_s=2.5, bytes=20, cached=False)
        path.write_text(json.dumps(dict(duration_s=2.6, peak_bytes=4096, models=[fast, slow])), encoding='utf-8')
        reply = self._report_cli()
        self.assertEqual(reply, dict(ok=True, disponivel=True, duration_s=2.6, peak_bytes=4096, models=[slow, fast]))
        self.assertEqual(reply, cast.Shelf(oven_rebuild=False).request({'op': 'report'}))
        path.write_text('{', encoding='utf-8')
        reply = self._report_cli()
        self.assertFalse(reply['ok'])
        self.assertIn('elenco-report.json', reply['detail']['fix'])

    def test_priority_reaches_only_an_active_job(self):
        shelf = cast.Shelf(oven_rebuild=False)
        path = project.BUILD / 'dev' / 'elenco-priority'
        self.assertFalse(shelf.request({'op': 'priority', 'id': 'ana'})['aplicado'])
        self.assertFalse(path.exists())
        shelf._job = SimpleNamespace(done=lambda: False)
        self.assertTrue(shelf.request({'op': 'priority', 'id': 'ana'})['aplicado'])
        self.assertTrue(shelf.request({'op': 'priority', 'id': 'bia'})['aplicado'])
        self.assertEqual(path.read_bytes(), b'bia')
        with self.assertRaises(cast.Invalid):
            shelf.request({'op': 'priority', 'id': '../bia'})
        shelf._job = SimpleNamespace(done=lambda: True)
        self.assertFalse(shelf.request({'op': 'priority', 'id': 'ana'})['aplicado'])
        self.assertEqual(path.read_bytes(), b'bia')

    def test_movements_lifecycle_and_cli(self):
        # Criar sem --name é recusado.
        with self.assertRaises(cast.Invalid) as no_name:
            cast.set_movement('andar-1')
        self.assertEqual(no_name.exception.detail['field'], 'name')

        # Cria, adiciona/edita/remove estados e ajusta parâmetros.
        created = cast.set_movement(
            'andar-1',
            name='Andar calmo',
            add_states=['Bêbado=InTheDark', 'Cansado=Old@walk'],
            run_from=3.3,
            rate=[0.7, 1.5],
            depth=0.2,
            weights=['feet=2.5'],
        )
        self.assertTrue(created['ok'])
        self.assertEqual(created['movement']['speeds'], {'run': 3.3})
        self.assertEqual(created['movement']['rate'], [0.7, 1.5])
        self.assertEqual(created['movement']['depth'], 0.2)
        self.assertEqual(created['movement']['weights'], {'feet': 2.5})

        # Recusas: nome duplicado, "Normal", estilo inexistente, when repetido.
        for bad in (
            dict(add_states=['A=Old', 'A=Neutral']),
            dict(add_states=['Normal=Neutral']),
            dict(add_states=['Ruim=Zumbi']),
            dict(add_states=['Outro=Depressed@walk']),
        ):
            with self.subTest(bad=bad), self.assertRaises(cast.Invalid):
                cast.set_movement('andar-1', **bad)

        # Reset e remove_state.
        updated = cast.set_movement('andar-1', remove_states=['Cansado'], reset=['depth', 'weights'])
        self.assertEqual([s['name'] for s in updated['movement']['states']], ['Bêbado'])
        self.assertNotIn('depth', updated['movement'])
        self.assertNotIn('weights', updated['movement'])

        # Shelf.request para movement_set e movement_remove (e undo deles) não dispara reconstrução do Oven.
        shelf = cast.Shelf(oven_rebuild=False)
        with mock.patch.object(shelf, '_trigger_rebuild') as rebuild:
            shelf.request({'op': 'movement_set', 'id': 'andar-1', 'add_states': ['Manco=LimpLeft@limp']})
            rebuild.assert_not_called()

        # list diz quem usa cada movimento.
        scene_path = self.proj / 'cenas' / 'casa.json'
        scene_data = json.loads(scene_path.read_text(encoding='utf-8'))
        scene_data['studio']['motion'] = {'A/npc/npc-001': {'movement': 'andar-1'}}
        scene_path.write_text(json.dumps(scene_data), encoding='utf-8')
        listed = shelf.request({'op': 'list'})
        self.assertEqual([use['peca'] for use in listed['movements']['andar-1']['uses']], ['A/npc/npc-001'])

        # Mudar o movimento pede outro pacote, mas não invalida o desfazer do que a cena já gravou.
        document = SimpleNamespace(data=scene_data, buildings={})
        before = studio.revision(document), studio.package_revision(document)
        cast.set_movement('andar-1', run_from=3.6)
        self.assertEqual(studio.revision(document), before[0])
        self.assertNotEqual(studio.package_revision(document), before[1])

        # Remove em uso é recusado citando cena e NPC.
        with self.assertRaises(cast.Invalid) as in_use:
            shelf.request({'op': 'movement_remove', 'id': 'andar-1'})
        self.assertIn('casa.json', str(in_use.exception))
        self.assertIn('A/npc/npc-001', str(in_use.exception))

        # Libera uso, remove e desfaz restaurando bytes exatos com reconstruir: False.
        scene_data['studio']['motion'] = {}
        scene_path.write_text(json.dumps(scene_data), encoding='utf-8')
        catalog_path = self.proj / 'elenco' / 'elenco.json'
        before_rm = catalog_path.read_bytes()
        with mock.patch.object(shelf, '_trigger_rebuild') as rebuild:
            shelf.request({'op': 'movement_remove', 'id': 'andar-1'})
            rebuild.assert_not_called()
            undone = shelf.request({'op': 'undo'})
            self.assertFalse(undone['reconstruir'])
            rebuild.assert_not_called()
        self.assertEqual(catalog_path.read_bytes(), before_rm)

        # Desfazer a criação de um movimento em uso deixaria a cena sem ele.
        cast.set_movement('novo', name='Novo')
        scene_data['studio']['motion'] = {'A/npc/npc-001': {'movement': 'novo'}}
        scene_path.write_text(json.dumps(scene_data), encoding='utf-8')
        with self.assertRaisesRegex(cast.Invalid, 'casa.json'):
            shelf.request({'op': 'undo'})
        scene_data['studio']['motion'] = {}
        scene_path.write_text(json.dumps(scene_data), encoding='utf-8')
        shelf.request({'op': 'undo'})
        self.assertNotIn('novo', cast.read()['movements'])

        # CLI subprocess com XDG temporários.
        xdg = self.root / 'xdg-mov'
        env = {**os.environ, 'XDG_CONFIG_HOME': str(xdg / 'config'), 'XDG_DATA_HOME': str(xdg / 'data')}
        def cli(*args):
            return subprocess.run(
                [str(ENGINE_RUN), '--project', str(self.proj), 'cast', *args, '--json'],
                env=env, capture_output=True, text=True, check=False,
            )
        r_set = cli('movement-set', 'cli-mov', '--name', 'CLI Mov', '--state', 'Tonto=InTheDark',
                    '--run-from', '3.1', '--rate', '0.8', '1.4', '--crouch-depth', '0.1', '--weight', 'feet=2')
        self.assertEqual(r_set.returncode, 0, r_set.stderr)
        r_bad_style = cli('movement-set', 'cli-mov', '--state', 'X=Inexistente')
        self.assertEqual(r_bad_style.returncode, 1)
        r_bad_normal = cli('movement-set', 'cli-mov', '--state', 'Normal=Neutral')
        self.assertEqual(r_bad_normal.returncode, 1)
        r_list = cli('list')
        self.assertEqual(r_list.returncode, 0, r_list.stderr)
        self.assertIn('cli-mov', json.loads(r_list.stdout)['movements'])
        r_rm = cli('movement-remove', 'cli-mov')
        self.assertEqual(r_rm.returncode, 0, r_rm.stderr)
        r_undo = cli('undo')
        self.assertEqual(r_undo.returncode, 0, r_undo.stderr)
        self.assertFalse(json.loads(r_undo.stdout)['reconstruir'])


if __name__ == '__main__':
    unittest.main()
