"""Propostas de conteúdo de cena: add, duplicate, remove e dialogue, sempre publicadas por apply."""
import importlib.util
import io
import json
import subprocess
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import authoring
import blueprint
import district
import house
import studio
from structure import Invalid


FALAS = {'categories': [{'name': 'Geral', 'lines': [{'text': 'Bom dia.'}]}]}
# --model lê o catálogo via actors, que exige NumPy e PIL; sem eles o teste não prova nada.
HAS_NUMPY = importlib.util.find_spec('numpy') is not None
NEEDS_NUMPY = unittest.skipUnless(HAS_NUMPY, 'NumPy ausente: actors.py não importa neste python3')


class SceneContentTests(unittest.TestCase):
    def setUp(self):
        # Cópia temporária da planta; a original nunca recebe gravação.
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.path = root / 'district.json'
        self.path.write_bytes(district.DEFAULT_PLAN.with_name('district.json').read_bytes())
        (root / 'plan.json').write_bytes(district.DEFAULT_PLAN.read_bytes())
        # Instâncias com malha referenciam imports/; o link evita copiar o acervo.
        (root / 'imports').symlink_to(district.DEFAULT_PLAN.with_name('imports'), target_is_directory=True)

    def scene(self, command, **options):
        return authoring.execute(command, district=self.path, **options)

    def state(self):
        return house.read_json(self.path)

    def studio_block(self):
        return studio.contents(self.state())

    def apply(self, proposal):
        return self.scene('apply', proposal=proposal)

    def add_npc(self, name='Visitante', position=(1, 0, 2)):
        # Aplica a proposta e devolve o ID publicado; a proposta sozinha não grava.
        proposal = self.scene('add', house='B', category='npc', name=name, position=list(position), yaw=0.0)
        self.apply(proposal)
        return proposal['created'][0]

    def test_add_dialogue_duplicate_remove_and_undo_redo_restore_content(self):
        original = self.state()
        proposal = self.scene('add', house='B', category='npc', name='Visitante', position=[1, 0, 2], yaw=90.0)
        self.assertEqual(self.state(), original, 'a proposta não pode gravar')
        npc, = proposal['created']
        self.apply(proposal)
        self.assertEqual(self.studio_block()['npcs'][npc]['name'], 'Visitante')
        added = self.state()

        self.apply(self.scene('dialogue', entity=npc, lines=FALAS))
        self.assertEqual(self.scene('dialogue', entity=npc)['categories'], FALAS['categories'])
        spoken = self.state()

        clone = self.scene('duplicate', entity=npc, offset=[0.5, 0.0, 0.0])
        self.assertEqual(len(clone['created']), 1)
        self.apply(clone)
        duplicate, = clone['created']
        self.assertIn(duplicate, self.studio_block()['npcs'])
        copied = self.state()

        self.apply(self.scene('remove', entity=duplicate))
        self.assertNotIn(duplicate, self.studio_block()['npcs'])
        final = self.state()

        # Pilha: final -> copied -> spoken -> added -> original, e de volta.
        for expected in (copied, spoken, added, original):
            self.scene('undo')
            self.assertEqual(self.state(), expected)
        for expected in (added, spoken, copied, final):
            self.scene('redo')
            self.assertEqual(self.state(), expected)

    def test_add_without_category_creates_empty_object(self):
        proposal = self.scene('add', house='B', name='Caixa', position=[1, 0, 2], yaw=0.0)
        self.apply(proposal)
        self.assertIn(proposal['created'][0], self.studio_block()['objects'])

    @NEEDS_NUMPY
    def test_known_model_is_stored_on_npc(self):
        import actors  # NumPy e PIL só para ler o catálogo real de personagens
        _, characters, _ = actors.load_catalog(actors.DEFAULT_CATALOG, actors.DEFAULT_CATALOG.parent)
        model = characters[0]['id']
        proposal = self.scene('add', house='B', category='npc', name='Visitante', position=[1, 0, 2], yaw=0.0,
                              model=model)
        self.apply(proposal)
        self.assertEqual(self.studio_block()['npcs'][proposal['created'][0]]['model'], model)

    @NEEDS_NUMPY
    def test_unknown_model_is_refused_with_model_field(self):
        with self.assertRaises(Invalid) as blocked:
            self.scene('add', house='B', category='npc', name='X', position=[1, 0, 2], yaw=0.0, model='inexistente')
        self.assertEqual(blocked.exception.detail['field'], 'model')

    def test_instance_grip_is_checked_and_follows_duplicate(self):
        instance = 'A/instance/item-001'
        # O district.json temporário não tem estúdio: a instância é gravada nele com um recurso já
        # aceito pela planta (o symlink de imports faria a checagem do GLB sair da cópia).
        resource = self.scene('query', house='A', kind='asset')['entities'][0]['components']['resource']

        def set_grip(grip):
            data = house.read_json(self.path)
            block = data.setdefault('studio', studio.contents({}))
            item = block['instances'].setdefault(instance, dict(resource=resource, position=[-0.3, 0, 3.28],
                                                                yaw=180, scale=1, solid=True))
            if grip is None:
                item.pop('grip', None)
            else:
                item['grip'] = grip
            self.path.write_text(json.dumps(data))

        set_grip([0.1, 0.2, 0.3])
        clone = self.scene('duplicate', entity='A/instance/item-001', offset=[0.5, 0.0, 0.0])
        self.apply(clone)
        copy, = clone['created']
        self.assertEqual(self.studio_block()['instances'][copy]['grip'], [0.1, 0.2, 0.3])

        set_grip(None)
        clone = self.scene('duplicate', entity='A/instance/item-001', offset=[0.5, 0.0, 0.0])
        self.apply(clone)
        copy, = clone['created']
        self.assertNotIn('grip', self.studio_block()['instances'][copy])

        # Só a prévia valida o estúdio; o grip a 4 m da origem é recusado antes de gravar.
        set_grip([4, 0, 0])
        before = self.state()
        with self.assertRaisesRegex(ValueError, 'grip'):
            self.scene('duplicate', entity=instance, offset=[0.5, 0.0, 0.0])
        self.assertEqual(self.state(), before)

    def test_stale_proposal_is_refused_without_writing(self):
        old = self.scene('add', house='B', category='npc', name='Antigo', position=[1, 0, 2], yaw=0.0)
        self.add_npc('Novo', position=(2, 0, 2))
        before = self.state()
        with self.assertRaises(Invalid) as blocked:
            self.apply(old)
        self.assertEqual(blocked.exception.detail['field'], 'revision')
        self.assertEqual(self.state(), before)

    def test_revision_option_refuses_outdated_consultation(self):
        with self.assertRaises(Invalid) as blocked:
            self.scene('add', house='B', category='npc', name='X', position=[1, 0, 2], yaw=0.0, revision='antiga')
        self.assertEqual(blocked.exception.detail['field'], 'revision')

    def test_invalid_ids_report_entity_field_cause_and_fix(self):
        cases = [
            ('dialogue', 'B/npc/inexistente'),
            ('dialogue', 'B/room/sala/asset/coffee'),
            ('duplicate', 'C/room/sala/asset/coffee'),
            ('remove', 'B/room/sala/asset/inexistente'),
        ]
        for command, entity in cases:
            with self.subTest(command=command, entity=entity):
                with self.assertRaises(Invalid) as blocked:
                    self.scene(command, entity=entity)
                detail = blocked.exception.detail
                self.assertEqual(detail['entity'], entity)
                self.assertTrue(detail['field'] and detail['cause'] and detail['fix'])

    def test_missing_entity_is_refused(self):
        with self.assertRaises(Invalid) as blocked:
            self.scene('dialogue')
        self.assertEqual(blocked.exception.detail['field'], 'entity')

    def test_dialogue_wrong_shape_reports_lines_field(self):
        npc = self.add_npc()
        with self.assertRaises(Invalid) as blocked:
            self.scene('dialogue', entity=npc, lines={'uncategorized': []})
        self.assertEqual(blocked.exception.detail['field'], 'lines')

    def test_dialogue_rejected_by_studio_reports_entity(self):
        npc = self.add_npc()
        bad = {'categories': [{'name': 'Geral', 'lines': [{'text': ''}]}]}
        with self.assertRaises(Invalid) as blocked:
            self.scene('dialogue', entity=npc, lines=bad)
        self.assertEqual(blocked.exception.detail['entity'], npc)

    def test_players_refuse_each_rule_with_field_and_fix(self):
        cases = {
            'eye': dict(name='Ana', eye=3),
            'stoop': dict(name='Ana', eye=1.2, stoop=.9),
            'run': dict(name='Ana', walk=2, run=1.5),
            'model': dict(name='Ana', model='inexistente'),
            'view': dict(name='Ana', view='lateral'),
            'carries': dict(name='Ana', carries=['inexistente']),
            'starts': dict(name='Ana', carries=['lanterna'], starts=['camera']),
            'cor': dict(name='Ana', cor='azul'),
        }
        for field, profile in cases.items():
            with self.subTest(field=field):
                with self.assertRaises(Invalid) as blocked:
                    studio._validate_players({'ana': profile})
                self.assertEqual(blocked.exception.detail['field'], f'players.{field}')

    def test_two_chosen_players_are_refused_and_bane_id_is_reserved(self):
        table = {'ana': dict(name='Ana', plays=True), 'bruno': dict(name='Bruno', plays=True)}
        with self.assertRaises(Invalid) as blocked:
            studio._validate_players(table)
        self.assertEqual(blocked.exception.detail['field'], 'players.plays')
        with self.assertRaises(Invalid) as blocked:
            studio._validate_players({'bane': dict(name='Outro')})
        self.assertEqual(blocked.exception.detail['entity'], 'bane')

    def test_players_keep_only_what_differs_from_the_usual_character(self):
        data = dict(players={'ana': dict(name='Ana', eye=1.78, walk=1.9, carries=list(blueprint.gear()),
                                         starts=['kit_amostras'], view='terceira', plays=False)})
        studio._validate_players(data['players'])
        studio.trim_players(data)
        self.assertEqual(data, dict(players={'ana': dict(name='Ana', walk=1.9)}))
        nothing = dict(players={})
        studio.trim_players(nothing)
        self.assertNotIn('players', nothing)

    def test_first_person_needs_a_body_that_has_that_view(self):
        with self.assertRaises(Invalid) as blocked:
            studio._validate_players({'ana': dict(name='Ana', view='primeira')})
        self.assertEqual(blocked.exception.detail['field'], 'players.view')
        without_shotgun = [g for g in blueprint.gear() if g != 'espingarda']
        studio._validate_players({'ana': dict(name='Ana', view='primeira', model='mara', carries=without_shotgun)})

    def test_shotgun_needs_a_body_that_carries_arms(self):
        with self.assertRaises(Invalid) as blocked:
            studio._validate_players({'ana': dict(name='Ana', model='mara')})
        self.assertEqual(blocked.exception.detail['field'], 'players.carries')
        without_shotgun = [g for g in blueprint.gear() if g != 'espingarda']
        studio._validate_players({'ana': dict(name='Ana', model='mara', carries=without_shotgun)})

    def test_category_device_round_trip_restores_json_with_undo(self):
        proposal = self.scene('add', house='B', name='Caixa', position=[1, 0, 2], yaw=0.0)
        self.apply(proposal)
        obj, = proposal['created']
        plain = self.state()

        self.apply(self.scene('category', entity=obj, category='tv'))
        self.assertEqual(self.studio_block()['devices'][obj], 'tv')
        device = self.state()
        self.apply(self.scene('category', entity=obj, category='nenhuma'))
        self.assertNotIn(obj, self.studio_block().get('devices', {}))

        for expected in (device, plain):
            self.scene('undo')
            self.assertEqual(self.state(), expected)

    def test_category_npc_round_trip_drops_speech_and_undo_restores_json(self):
        proposal = self.scene('add', house='B', name='Caixa', position=[1, 0, 2], yaw=0.0)
        self.apply(proposal)
        obj, = proposal['created']
        plain = self.state()

        proposal = self.scene('category', entity=obj, category='npc')
        self.apply(proposal)
        npc, = proposal['created']
        self.assertIn(npc, self.studio_block()['npcs'])
        npc_created = self.state()

        self.apply(self.scene('dialogue', entity=npc, lines=FALAS))
        spoken = self.state()
        self.apply(self.scene('category', entity=npc, category='nenhuma'))
        self.assertNotIn(npc, self.studio_block().get('npcs', {}))
        final = self.state()

        for expected in (spoken, npc_created, plain):
            self.scene('undo')
            self.assertEqual(self.state(), expected)
        for expected in (npc_created, spoken, final):
            self.scene('redo')
            self.assertEqual(self.state(), expected)

    def test_category_npc_refuses_mesh_asset_with_entity_field(self):
        asset = self.scene('query', house='B', kind='asset')['entities'][0]['id']
        before = self.state()
        with self.assertRaises(Invalid) as blocked:
            self.scene('category', entity=asset, category='npc')
        self.assertEqual(blocked.exception.detail['entity'], asset)
        self.assertEqual(blocked.exception.detail['field'], 'entity')
        self.assertEqual(self.state(), before)

    def test_dev_and_works_import_without_numpy(self):
        # Ramos de occurrence check importam NumPy só sob demanda; o topo dos módulos não pode exigi-lo.
        code = "import sys; sys.modules['numpy'] = None; import dev, works"
        run = subprocess.run([sys.executable, '-c', code], cwd=Path(__file__).resolve().parent,
                             capture_output=True, text=True, timeout=120)
        self.assertEqual(run.returncode, 0, run.stderr)

    def test_catalog_lists_new_commands(self):
        commands = authoring.execute('catalog')['commands']
        self.assertTrue({'add', 'duplicate', 'remove', 'dialogue'} <= commands.keys())

    def test_cli_returns_one_for_invalid_id(self):
        argv = ['authoring.py', 'dialogue', '--district', str(self.path), '--entity', 'B/npc/inexistente']
        with patch.object(sys, 'argv', argv), redirect_stdout(io.StringIO()) as out, \
                redirect_stderr(io.StringIO()) as err:
            code = authoring.main()
        self.assertEqual(code, 1)
        self.assertEqual(out.getvalue(), '')
        self.assertIn('B/npc/inexistente', err.getvalue())


if __name__ == '__main__':
    unittest.main()
