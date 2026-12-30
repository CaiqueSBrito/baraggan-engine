"""Campanha de um mundo (src/case/journey.cpp e journey_world.cpp): contratos, arquivo, recibos, saves antigos e o
que passa do mundo livre ao caso e de volta. A cena viva (journey_scene.cpp) fica para as provas integradas.
"""
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import test_creature
from test_campaign import occurrence

SOURCES = (*test_creature.SOURCES[:-1], 'src/case/occurrence_spec.cpp', 'src/case/journey.cpp',
           'src/case/journey_world.cpp', 'tests/native/journey_probe.cpp')


def legacy(ident, outcome, paid):
    return {'versao': 5, 'ocorrencia': ident.upper(), 'ocorrencia_id': '0' * 32, 'valor_recebido': paid,
            'clinica': {'vida': .4}, 'caderno': {}, 'mundo': {'itens': {'itens': {'lona': {'deposito': 2}}}},
            'caso': {'desfecho': outcome, 'vestigios': [1], 'municao_reserva': 3, 'municao_carregada': 1,
                     'inventario': {'itens': {'camera': {'mao': 1, 'cacamba': 2}}, 'armadilha': 0, 'equipado': 'camera'}}}


class Journey(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.probe = test_creature.compile_probe(Path(folder.name), SOURCES)

    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.file = self.folder / 'campanha-salva.json'
        self.campaign = self.folder / 'campanha.json'
        self.campaign.write_text(json.dumps({'formato': 1, 'mundo': 'mundo.json',
                                             'ocorrencias': [occurrence('a'), occurrence('b')]}))

    def run_steps(self, *steps):
        done = subprocess.run([self.probe], input=json.dumps(
            {'arquivo': str(self.file), 'campanha': str(self.campaign), 'passos': steps}),
            capture_output=True, text=True, timeout=30)
        if done.returncode:
            raise ValueError(done.stderr)
        return json.loads(done.stdout)

    def states(self, report):
        return {one['id']: one['state'] for one in report['contracts']}

    def accept(self, ident):
        return [['mover', 'j', ident, 'offered'], ['mover', 'j', ident, 'accepted']]

    def test_only_one_contract_runs_and_a_refusal_changes_nothing(self):
        out = self.run_steps(['abrir', 'j'], *self.accept('a'), *self.accept('b'),
                             ['mover', 'j', 'a', 'running'], ['mover', 'j', 'b', 'running'], ['resumo', 'j'],
                             ['mover', 'j', 'a', 'concluded'], ['resumo', 'j'], ['mover', 'j', 'b', 'concluded'],
                             ['mover', 'j', 'b', 'running'], ['resumo', 'j'])
        running = out[7]
        self.assertEqual(running['running'], 'b')
        self.assertEqual(self.states(running), {'a': 'suspended', 'b': 'running'})
        self.assertTrue(out[8])
        self.assertEqual(out[9], running)
        self.assertEqual(out[10], '')
        self.assertTrue(out[11])
        self.assertEqual((out[12]['running'], self.states(out[12])['b']), ('', 'concluded'))

    def test_a_new_game_starts_clean_and_receipts_survive_reload_once(self):
        first = self.run_steps(['abrir', 'j'], *self.accept('a'), ['salvar', 'j'], ['recibo', 'j', 'a', 'pagamento', 90],
                               ['recibo', 'j', 'a', 'pagamento', 100], ['abrir', 'novo'], ['resumo', 'novo'],
                               ['recibo', 'novo', 'b', 'pagamento', 50], ['abrir', 'k'], ['carregar', 'k'], ['resumo', 'k'])
        self.assertEqual(self.states(first[7])['a'], 'unknown')
        self.assertEqual(first[10], '')
        self.assertEqual(self.states(first[11])['a'], 'accepted')
        self.assertEqual([one['paid'] for one in first[11]['contracts']], [90, 0])

    def test_a_refused_file_is_left_as_it_was(self):
        self.file.write_text('{"formato":"campanha","versao":1')
        with self.assertRaisesRegex(ValueError, 'Campanha salva recusada'):
            self.run_steps(['abrir', 'j'])
        self.assertEqual(self.file.read_text(), '{"formato":"campanha","versao":1')

    def test_old_saves_are_imported_and_kept(self):
        first, second = self.folder / 'case-a.json', self.folder / 'case-b.json'
        first.write_text(json.dumps(legacy('a', 1, 90)))
        second.write_text('quebrado')
        free = self.folder / 'livre.json'
        free.write_text(json.dumps({'versao': 2, 'mundo': {'caso': {'recibos': {'achado': 7},
                                    'registros': [{'id': 'marca', 'tipo': 'prova', 'texto': 'M'}]}}}))
        os.utime(free, (1, 1))
        before = first.read_bytes(), second.read_bytes()
        out = self.run_steps(['abrir', 'j'], ['guardada', 'j'], ['carregar', 'j'], ['resumo', 'j'], ['salvar', 'j'])
        self.assertEqual(out[1:3], [True, ''])
        self.assertEqual(self.states(out[3]), {'a': 'concluded', 'b': 'unknown'})
        self.assertEqual((out[3]['contracts'][0]['outcome'], out[3]['contracts'][0]['paid']), ('sucesso', 90))
        self.assertEqual((first.read_bytes(), second.read_bytes()), before)
        saved = json.loads(self.file.read_text())
        self.assertEqual(saved['recibos'], {'achado': 7})
        self.assertEqual([one['id'] for one in saved['conhecimento']['registros']], ['marca'])
        stock = saved['mundo']['mundo']['itens']['itens']
        self.assertEqual(stock, {'lona': {'deposito': 2}, 'camera': {'mao': 1, 'deposito': 2},
                                 'municao': {'mao': 3, 'arma': 1}})

    def test_world_changes_cross_from_free_play_to_a_case(self):
        def rule(fired):
            return {'regra': True, 'iniciado': fired}
        free = {'exploracao': {'posicao_xz': [1, 2]}, 'camera': {'olho': [1, 2, 3]},
                'blueprints': {'objetos': {'A/regra/luz': rule(True)}, 'partida': {'porta': True, 'recepcao': 3}},
                'mundo': {'itens': {'itens': {'lona': {'mao': 1}}}, 'casa': {'trancadas': ['A/porta/1']},
                          'eventos_veiculo': {'contadores': [2, 1, 1, 0], 'xz': [30, -8]},
                          'caso': {'partida': 'livre', 'registros': [{'id': 'v', 'tipo': 'prova'},
                                                                     {'id': 'outro', 'tipo': 'prova'}]}}}
        world = self.run_steps(['mundo', {'guardar': True, 'cena': free}])[0]
        case = {'exploracao': {'posicao_xz': [9, 9]}, 'camera': {'olho': [0, 0, 0]},
                'blueprints': {'objetos': {'A/regra/luz': rule(False), 'B/regra/nova': rule(False)},
                               'partida': {'recepcao': 1}},
                'mundo': {'itens': {'itens': {}}, 'casa': {'assento': {'em': 'cabine'}}, 'caso': {'partida': 'caso'}}}
        scene = self.run_steps(['mundo', {'contexto': 'a', 'cena': case, 'mundo': world['mundo'],
                                          'saber': world['saber'], 'vestigios': ['v']}])[0]['cena']
        self.assertEqual(scene['mundo']['itens'], free['mundo']['itens'])
        self.assertEqual(scene['mundo']['eventos_veiculo'], free['mundo']['eventos_veiculo'])
        self.assertEqual(scene['mundo']['casa'], {'assento': {'em': 'cabine'}, 'trancadas': ['A/porta/1']})
        self.assertEqual(scene['blueprints']['objetos'], {'A/regra/luz': rule(True), 'B/regra/nova': rule(False)})
        self.assertEqual(scene['blueprints']['partida'], {'porta': True, 'recepcao': 1})
        self.assertEqual([one['id'] for one in scene['mundo']['caso']['registros']], ['v'])
        self.assertEqual(scene['mundo']['caso']['partida'], 'caso')

    def test_first_contract_supplies_missing_items_without_restocking_later(self):
        free = {'lona': {'mao': 1}}
        initial = {'lona': {'deposito': 3}, 'uv': {'deposito': 1}}
        scene = {'mundo': {'itens': {'itens': initial}}}
        world = {'mundo': {'itens': {'itens': free}}}
        first, later = self.run_steps(*(
            ['mundo', dict(cena=scene, mundo=world, contexto='a', primeiro=flag)] for flag in (True, False)))
        self.assertEqual(first['cena']['mundo']['itens']['itens'], {**free, 'uv': {'deposito': 1}})
        self.assertEqual(later['cena']['mundo']['itens']['itens'], free)

    def test_case_damage_reaches_free_play_and_keeps_who_opened_it(self):
        document = {'caso': {'impactos': [[1, 1, 1], [2, 1, 1]]}, 'escombros': {'gerados': 4},
                    'criaturas': {'rombos': [{'impacto': 1, 'pd': 2, 'centimetros': 80}]}}
        scene = self.run_steps(['golpes', document])[0]
        self.assertEqual([one['criatura'] for one in scene['mundo']['casa']['golpes']], [False, True])
        world = self.run_steps(['mundo', {'guardar': True, 'contexto': 'a', 'cena': scene}])[0]
        # O livre regrava os golpes sem a marca.
        for blow in scene['mundo']['casa']['golpes']:
            del blow['criatura']
        world = self.run_steps(['mundo', {'guardar': True, 'cena': scene, 'mundo': world['mundo']}])[0]['mundo']
        self.assertEqual([one['criatura'] for one in world['mundo']['casa']['golpes']], [False, True])
        again = self.run_steps(['impactos', {'caso': {'impactos': []}, 'mundo': {'casa': world['mundo']['casa']}}])[0]
        self.assertEqual(again['caso']['impactos'], [[1, 1, 1], [2, 1, 1]])
        self.assertEqual(again['caso']['herdados'], 2)
        self.assertEqual(again['escombros'], {'gerados': 4})
        self.assertNotIn('casa', again['mundo'])


if __name__ == '__main__':
    unittest.main()
