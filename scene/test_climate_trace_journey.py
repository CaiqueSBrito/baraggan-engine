"""Roteamento lógico de clima e vestígios em Journey, sem carregar Place ou jogar."""
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import test_creature
import test_journey
from test_campaign import occurrence


class ClimateTraceJourney(unittest.TestCase):
    traces = {'a': ['comum-a', 'so-a'], 'b': ['comum-a', 'so-b']}

    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.probe = test_creature.compile_probe(Path(folder.name), test_journey.SOURCES)

    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        root = Path(folder.name)
        self.save = root / 'campanha-salva.json'
        self.campaign = root / 'campanha.json'
        contracts = []
        for context, ids in self.traces.items():
            contract = occurrence(context)
            trace = contract['vestigios'][0]
            contract['vestigios'] = [trace | {'id': ident, 'grupo': 'marcas', 'lavagem': 20} for ident in ids]
            contract['vestigios'].append(trace | {'id': 'abrigada', 'grupo': 'marcas'})
            contracts.append(contract)
        self.campaign.write_text(json.dumps({'formato': 1, 'mundo': 'mundo.json', 'ocorrencias': contracts}))

    def route(self, context, scene, shared=None, *, harvest=False):
        args = {'contexto': context, 'cena': scene, 'guardar': harvest,
                'vestigios': [*self.traces[context], 'abrigada']}
        if shared is not None:
            args.update(mundo=shared['mundo'], saber=shared['saber'])
        done = subprocess.run([self.probe], input=json.dumps(
            {'arquivo': str(self.save), 'campanha': str(self.campaign), 'passos': [['mundo', args]]}),
            capture_output=True, text=True, timeout=30)
        self.assertEqual(done.returncode, 0, f'{context}, guardar={harvest}: {done.stderr}')
        result, = json.loads(done.stdout)
        return result

    @staticmethod
    def place(elapsed, rain):
        start = 73800
        now = start + elapsed
        return {'inicio': start, 'segundos': elapsed, 'clima': {
            'version': 1, 'started': True, 'time': now, 'tick': now // 60,
            'precipitationIntegral': {'minutes': rain, 'anchor': now}}}

    def test_world_climate_crosses_contracts_but_washing_and_records_keep_their_sources(self):
        local_common = {'id': 'comum-a', 'tipo': 'prova', 'texto': 'Marca anotada no contrato A'}
        local_a = {'id': 'so-a', 'tipo': 'prova', 'texto': 'Rastro encontrado no corredor de A'}
        local_b = {'id': 'so-b', 'tipo': 'prova', 'texto': 'Rastro encontrado no quintal de B'}
        # Só registros já compartilhados podem entrar pelo overlay; o harvest de um contrato não os publica.
        known_common = local_common | {'texto': 'Marca anotada antes de aceitar os contratos'}
        known_a = local_a | {'texto': 'Rastro anotado na rua antes do contrato A'}
        knowledge = {'registros': [known_common, known_a]}
        checkpoint_a = {'amostra': 2.5, 'fontes': {'comum-a': {'dose': 1.5, 'exposto': True},
                                                   'so-a': {'dose': .5, 'exposto': False}}}
        checkpoint_b = {'amostra': .75, 'fontes': {'comum-a': {'dose': 0, 'exposto': False},
                                                   'so-b': {'dose': .25, 'exposto': True}}}
        place_a = self.place(300, 2.5)
        scene_a = {'caso': {'lavagem': checkpoint_a}, 'mundo': {
            'lugar': place_a, 'caso': {'registros': [local_common, local_a]}}}
        scene_b = {'caso': {'lavagem': checkpoint_b}, 'mundo': {'lugar': self.place(120, .75), 'caso': {}}}

        shared_a = self.route('a', scene_a, {'mundo': {}, 'saber': knowledge}, harvest=True)
        self.assertEqual(shared_a['mundo']['mundo']['lugar'], place_a)
        self.assertCountEqual(shared_a['saber']['registros'], [known_common, known_a])
        arrived_b = self.route('b', scene_b, shared_a)['cena']
        self.assertEqual(arrived_b['mundo']['lugar'], place_a)
        self.assertEqual(arrived_b['caso']['lavagem'], checkpoint_b)
        self.assertEqual(arrived_b['mundo']['caso']['registros'], [known_common])

        place_b = self.place(540, 4.75)
        arrived_b['mundo']['lugar'] = place_b
        arrived_b['mundo']['caso']['registros'].append(local_b)
        shared_b = self.route('b', arrived_b, shared_a, harvest=True)
        self.assertEqual(shared_b['mundo']['mundo']['lugar'], place_b)
        self.assertCountEqual(shared_b['saber']['registros'], [known_common, known_a])
        returned_a = self.route('a', scene_a, shared_b)['cena']
        repeated_a = self.route('a', returned_a, shared_b)['cena']
        for step, scene in [('volta a A', returned_a), ('segunda sobreposição em A', repeated_a)]:
            with self.subTest(step=step):
                self.assertEqual(scene['mundo']['lugar'], place_b)
                self.assertEqual(scene['caso']['lavagem'], checkpoint_a)
                self.assertCountEqual(scene['mundo']['caso']['registros'], [local_common, local_a])

    def test_legacy_envelope_does_not_invent_history_and_missing_world_climate_keeps_local_sample(self):
        old_place = self.place(120, .75)
        del old_place['clima']['precipitationIntegral']
        legacy_case = {'vestigios': [0, 0, 0]}
        legacy_scene = {'caso': legacy_case, 'mundo': {'lugar': old_place, 'caso': {}}}
        current_place = self.place(540, 4.75)
        current_scene = {'caso': legacy_case, 'mundo': {'lugar': current_place, 'caso': {}}}

        legacy_world = self.route('a', legacy_scene, harvest=True)
        self.assertEqual(legacy_world['mundo']['mundo']['lugar'], old_place)
        legacy_overlay = self.route('b', current_scene, legacy_world)['cena']
        self.assertEqual(legacy_overlay['mundo']['lugar'], old_place)
        self.assertEqual(legacy_overlay['caso'], legacy_case)

        # Uma chave climática ausente é diferente de uma chave presente sem integral.
        missing_world = self.route('a', {'mundo': {'lugar': {'energia': False}}}, harvest=True)
        self.assertNotIn('clima', missing_world['mundo']['mundo']['lugar'])
        current_overlay = self.route('b', current_scene, missing_world)['cena']
        self.assertEqual(current_overlay['mundo']['lugar'], current_place | {'energia': False})
        self.assertEqual(current_overlay['caso'], legacy_case)


if __name__ == '__main__':
    unittest.main()
