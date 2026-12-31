"""Continuidade da memória entre elencos regionais e processos nativos, sem renderizador."""
from copy import deepcopy
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import intelligence_compiler
import intelligence_source
import test_pessoas
import test_targets
from test_intelligence_memory import (
    ENGINE, FACT, LISTENER, MESHOPT, PLAYER, POSITIONS, PROFILE, THIRD, WITNESS, MemoryProject,
    compile_probe, grants_document, memory_scene, press, profiles_document, write_json,
)

PENDING = 'percepcoes_transitorias'
REMOVED = 'A/npc/removido'
WITNESS_NOTICE = ('direta', PLAYER, WITNESS, PLAYER, 'acredita')
LISTENER_NOTICE = ('relato', PLAYER, WITNESS, WITNESS, 'acredita')


def scenes():
    street = test_targets.scene()
    del street['entities'][test_targets.ANA]
    street['studio']['npcs'].clear()
    return {'A': memory_scene(), 'B': memory_scene(), 'rua': street}


def learn_and_report():
    # A testemunha ouve primeiro; o relato ganha um instante de aprendizado próprio.
    return (*press('ajuda'), (None, 'passar', 2), ('heard', 'estado', WITNESS),
            ('unrecognized', 'estado', LISTENER), (None, 'passar', 13), *press('report'))


def displaced(document):
    candidate = deepcopy(document)
    candidate['camera']['olho'][0] -= .5
    candidate['exploracao']['posicao_xz'][0] -= .5
    return candidate


class IntelligenceJourneyTests(MemoryProject):
    @classmethod
    def setUpClass(cls):
        temporary = TemporaryDirectory()
        cls.addClassCleanup(temporary.cleanup)
        sources = tuple('tests/native/intelligence_journey_probe.cpp' if source == 'tests/native/pessoas_probe.cpp'
                        else source for source in test_pessoas.SOURCES)
        sources += ('src/blueprint/domains/som.cpp', 'src/blueprint/domains/inteligencia.cpp', 'src/case/journey_world.cpp')
        cls.probe = compile_probe(Path(temporary.name) / 'jornada', sources, ('-iquote', ENGINE / 'src'), libraries=(MESHOPT,))

    def play(self, *steps, current='A', regions=None):
        plan = dict(cenas=scenes() if regions is None else regions, atual=current, jogador=PLAYER,
                    inicio=[-1.2, 1.6, 1.0], baffle=[0.11, -0.5, 4.9, -0.35, 0, 2.84],
                    passos=[{verb: argument} for _, verb, argument in steps] + [{'falha': None}])
        run = subprocess.run([self.probe, self.package], input=json.dumps(plan), capture_output=True, text=True, timeout=60)
        self.assertEqual(run.returncode, 0, f'{run.stderr}\n{run.stdout}')
        answers = json.loads(run.stdout)
        self.assertEqual(len(answers), len(steps) + 1, run.stdout)
        self.assertEqual(answers[-1], '', answers[-1])
        return {label: answer for (label, _, _), answer in zip(steps, answers) if label is not None}

    def expect_press(self, result, label, *notices, unchanged=True):
        before, after = result[f'{label}:before'], result[f'{label}:after']
        context = f'{label}: anterior={before}; obtido={after}'
        self.assertIs(result[label], True, context)
        self.assertEqual(result[f'{label}:notices'], result[f'{label}:notices-before'] + list(notices), context)
        if unchanged:
            self.assertEqual(after, before, context)
        return after

    def assert_learned_and_reported(self, result):
        heard, anonymous = (result[label]['obs'] for label in ('heard', 'unrecognized'))
        self.assertEqual((heard['tipo'], heard['sentido'], heard['fonte']), ('Help', 'Hearing', PLAYER))
        self.assertEqual((anonymous['tipo'], anonymous['sentido'], anonymous['fonte']), ('Noise', 'Hearing', ''))
        self.expect_press(result, 'ajuda')
        previous = result['report:before']['individuos']
        memory = self.expect_press(result, 'report', 'report:feito', unchanged=False)
        individuals = memory['individuos']
        self.assertEqual(set(previous), {WITNESS})
        self.assertEqual(set(individuals), {WITNESS, LISTENER})
        self.assertEqual(individuals[WITNESS], previous[WITNESS])
        direct = individuals[WITNESS]['lembrancas'][FACT]
        report = individuals[LISTENER]['lembrancas'][FACT]
        validity = grants_document()['memoria'][FACT]['validade']
        self.assertEqual(individuals[WITNESS]['relacoes'], {})
        self.assertEqual(direct['cadeia'], [WITNESS])
        self.assertIs(direct['acredita'], True)
        self.assertEqual(direct['confianca'], heard['confianca'])
        self.assertEqual(direct['observado'], direct['aprendido'])
        self.assertLess(direct['aprendido'], report['aprendido'])
        self.assertEqual(direct['vence'], direct['aprendido'] + validity)
        self.assertEqual(report, direct | {'cadeia': [WITNESS, LISTENER], 'aprendido': memory['tempo'],
                                          'vence': memory['tempo'] + validity / 2})
        self.assertEqual(individuals[LISTENER]['relacoes'], {WITNESS: direct['confianca']})
        return memory

    def assert_no_help(self, result, label):
        self.assertNotIn(PENDING, result[label]['blueprints'], label)
        self.assertNotIn(WITNESS, result[label]['blueprints'].get('npcs', {}), label)

    def test_regional_continuity_drops_only_uncontrolled_help(self):
        result = self.play(
            *learn_and_report(), *press('ask_third', 'private_in_a'), ('in_a', 'partida', None),
            ('to_b', 'trocar', 'B'), ('context_b', 'atual', None), ('people_b', 'pessoas', None),
            ('in_b', 'partida', None), ('memory_b', 'memoria', None),
            ('to_street', 'trocar', 'rua'), ('context_street', 'atual', None), ('package_street', 'pacote', None),
            ('people_street', 'pessoas', None), ('missing_witness', 'volta', WITNESS), ('enter_street', 'partida', None),
            ('memory_street', 'memoria', None), (None, 'passar', 24), ('leave_street', 'partida', None),
            ('memory_later', 'memoria', None), ('back', 'trocar', 'A'), ('context_back', 'atual', None),
            ('people_back', 'pessoas', None), ('in_a_again', 'partida', None), ('memory_back', 'memoria', None),
            ('witness_back', 'estado', WITNESS), (None, 'passar', 32), *press('report', 'duplicate'),
            *press('ask_listener', 'before_deadline'), ('before_expiry', 'partida', None),
            (None, 'passar', 8), *press('ask_listener', 'after_deadline'),
            *press('ask_witness'), *press('ask_third'), ('after_expiry', 'partida', None),
        )
        active = self.assert_learned_and_reported(result)
        self.expect_press(result, 'private_in_a', 'sem lembrança')
        machine = result['in_a']['blueprints']
        pending = machine[PENDING]
        self.assertEqual(set(pending), {WITNESS})
        self.assertNotIn(WITNESS, machine.get('npcs', {}))
        help_request = pending[WITNESS]
        self.assertEqual((help_request['fonte'], help_request['cumprido']), (PLAYER, False))
        self.assertEqual(help_request['ponto'], result['heard']['obs']['ponto'])

        for step, label, expected in (('to_b', 'context_b', 'B'), ('to_street', 'context_street', 'rua'),
                                      ('back', 'context_back', 'A')):
            self.assertEqual(result[step], '', f'{step}: {result[step]}')
            self.assertEqual(result[label], expected)
        self.assertEqual(set(result['people_b']), set(POSITIONS))
        self.assertEqual(result['in_b']['blueprints'][PENDING], pending)
        self.assertEqual(result['memory_b'], active)
        self.assertIs(result['package_street'], True)
        self.assertEqual(result['people_street'], [])
        self.assertIsNone(result['missing_witness'])
        self.assertEqual(result['memory_street'], active)
        later = result['memory_later']
        self.assertAlmostEqual(later['tempo'] - active['tempo'], 24 / 60)
        self.assertEqual(later, active | {'tempo': later['tempo']})
        self.assertEqual(set(result['people_back']), set(POSITIONS))
        self.assertEqual(result['memory_back'], later)
        self.assertIsNone(result['witness_back']['obs'])
        for label in ('enter_street', 'leave_street', 'in_a_again', 'before_expiry', 'after_expiry'):
            self.assert_no_help(result, label)

        duplicate = self.expect_press(result, 'duplicate', 'report:recusado')
        self.assertEqual(duplicate, active | {'tempo': duplicate['tempo']})
        before = self.expect_press(result, 'before_deadline', *LISTENER_NOTICE)
        expired = self.expect_press(result, 'after_deadline', 'sem lembrança')
        records = active['individuos']
        self.assertLess(before['tempo'], records[LISTENER]['lembrancas'][FACT]['vence'])
        self.assertGreaterEqual(expired['tempo'], records[LISTENER]['lembrancas'][FACT]['vence'])
        self.assertLess(expired['tempo'], records[WITNESS]['lembrancas'][FACT]['vence'])
        expected = deepcopy(active)
        expected['tempo'] = expired['tempo']
        del expected['individuos'][LISTENER]['lembrancas'][FACT]
        self.assertEqual(expired, expected)
        self.assertEqual(self.expect_press(result, 'ask_witness', *WITNESS_NOTICE), expected)
        self.assertEqual(self.expect_press(result, 'ask_third', 'sem lembrança'), expected)

    def test_two_fresh_processes_load_the_same_continuation(self):
        path = self.root / 'jornada.json'
        original = self.play(
            *learn_and_report(), ('to_b', 'trocar', 'B'), ('to_street', 'trocar', 'rua'),
            (None, 'passar', 24), ('back', 'trocar', 'A'), ('alive', 'memoria', None),
            ('saved_scene', 'partida', None), ('save', 'salvar', str(path)),
        )
        for step in ('to_b', 'to_street', 'back', 'save'):
            self.assertEqual(original[step], '', f'{step}: {original[step]}')
        contents = path.read_bytes()
        saved = json.loads(contents)
        memory = original['alive']
        self.assertEqual(saved['mundo']['inteligencia'], memory)
        self.assertEqual(original['report:after'] | {'tempo': memory['tempo']}, memory)
        self.assert_no_help(original, 'saved_scene')
        for attempt in (1, 2):
            with self.subTest(process=attempt):
                # A primeira reabertura sobrescreve uma observação real feita depois de salvar.
                change = (*press('ajuda'), (None, 'passar', 2), ('changed', 'partida', None)) if attempt == 1 else ()
                reopened = self.play(
                    ('fresh', 'memoria', None), *change, ('load', 'carregar', str(path)),
                    ('loaded', 'partida', None), ('loaded_memory', 'memoria', None), ('witness', 'estado', WITNESS),
                    (None, 'passar', 3), *press('report', 'duplicate'), *press('ask_listener'), *press('ask_third'),
                    ('after', 'partida', None), ('witness_after', 'estado', WITNESS),
                )
                self.assertIsNone(reopened['fresh'])
                if attempt == 1:
                    self.assertIn(WITNESS, reopened['changed']['blueprints'][PENDING])
                self.assertEqual(reopened['load'], '')
                self.assertEqual(reopened['loaded_memory'], memory)
                self.assertIsNone(reopened['witness']['obs'])
                self.assertNotEqual((reopened['witness_after']['obs'] or {}).get('tipo'), 'Help')
                duplicate = self.expect_press(reopened, 'duplicate', 'report:recusado')
                self.assertEqual(duplicate, memory | {'tempo': duplicate['tempo']})
                self.expect_press(reopened, 'ask_listener', *LISTENER_NOTICE)
                self.expect_press(reopened, 'ask_third', 'sem lembrança')
                self.assert_no_help(reopened, 'loaded')
                self.assert_no_help(reopened, 'after')
                self.assertEqual(path.read_bytes(), contents)

    def test_legacy_and_rejected_candidates_leave_scene_and_files_intact(self):
        legacy = self.root / 'legado.json'
        self.package.unlink()
        created = self.play(('save', 'salvar', str(legacy)))
        self.assertEqual(created['save'], '')
        legacy_bytes = legacy.read_bytes()
        legacy_doc = json.loads(legacy_bytes)
        self.assertNotIn('inteligencia', legacy_doc.get('mundo', {}))
        self.assert_no_help({'legacy': legacy_doc}, 'legacy')

        for packaged in (False, True):
            with self.subTest(package=packaged):
                if packaged:
                    # Só a cena de controle abaixo oferece a fala: as demais ainda guardam pedido sem controle.
                    profiles = profiles_document()
                    profiles['perfis'][PROFILE]['regras']['rotina']['execucao'] = dict(alvo='rotina', ritmo=None, expressao=None)
                    with patch.dict(os.environ, self.environment):
                        source, _ = intelligence_source.source_files()
                        write_json(source, profiles)
                        published = intelligence_compiler.compile_project()
                    self.assertEqual(published['status'], 'published', published)
                reopened = self.play(
                    ('load', 'carregar', str(legacy)), ('package', 'pacote', None),
                    *press('ask_witness'), *press('report'), *press('hide'), ('hidden', 'partida', None),
                    *press('show'), ('snapshot', 'partida', None),
                )
                self.assertEqual(reopened['load'], '')
                self.assertIs(reopened['package'], packaged)
                self.assertIsNone(self.expect_press(reopened, 'ask_witness', 'sem lembrança'))
                self.assertIsNone(self.expect_press(reopened, 'report', 'report:recusado'))
                self.assertIsNone(self.expect_press(reopened, 'hide'))
                self.assertIsNone(self.expect_press(reopened, 'show'))
                self.assertIn(LISTENER, reopened['hidden']['mundo']['alvos']['escondidos'])
                self.assertNotIn(LISTENER, reopened['snapshot']['mundo'].get('alvos', {}).get('escondidos', []))
                self.assert_no_help(reopened, 'snapshot')
                self.assertEqual(legacy.read_bytes(), legacy_bytes)

        valid = self.root / 'valida.json'
        seed = self.play(*learn_and_report(), ('save', 'salvar', str(valid)))
        self.assertEqual(seed['save'], '')
        active = self.assert_learned_and_reported(seed)
        valid_bytes = valid.read_bytes()
        document = json.loads(valid_bytes)
        candidate = displaced(document)

        control_regions = scenes()
        control_regions['B']['studio']['npcs'][WITNESS]['uncategorized'] = [{'id': 'rotina', 'text': 'Estou aqui.'}]
        serial = self.play((None, 'passar', 2), ('controlled', 'partida', None), current='B', regions=control_regions)
        controller = serial['controlled']['blueprints']['npcs'][WITNESS]
        self.assertGreater(controller['cognicao']['serial'], 0)
        old_controller = {key: value for key, value in controller.items() if key != 'cognicao'}

        actions = []
        files = {valid: valid_bytes, legacy: legacy_bytes}

        def corrupt_file(label, invalid, reason):
            file = self.root / f'{label}.json'
            write_json(file, invalid)
            files[file] = file.read_bytes()
            actions.append((label, 'carregar', str(file), reason))

        def attempt(label, local, shared, reason, region='rua'):
            actions.append((label, 'tentar', dict(cena=region, partida=local, mundo=shared), reason))

        corrupt_file('future_session', candidate | {'versao': document['versao'] + 1}, 'a versão do arquivo não serve')
        future_memory = deepcopy(candidate)
        future_memory['mundo']['inteligencia']['versao'] += 1
        corrupt_file('future_memory', future_memory, 'versão incompatível')
        removed = deepcopy(candidate)
        individuals = removed['mundo']['inteligencia']['individuos']
        individuals[REMOVED] = individuals.pop(LISTENER)
        corrupt_file('removed_id', removed, f'{REMOVED}: indivíduo desconhecido sem migração')

        old_npcs = displaced(legacy_doc)
        old_npcs['blueprints']['npcs'] = {WITNESS: old_controller}
        attempt('legacy_npc_resident', old_npcs, {}, '', 'A')
        attempt('legacy_npc_absent', old_npcs, {}, f'NPC desconhecido: {WITNESS}')
        for label, field, value, reason in (('voice', 'fonte', 'voz-sem-concessao', 'voz desconhecida'),
                                            ('request_version', 'formato', 2, 'versão desconhecida')):
            shared = deepcopy(candidate)
            shared['blueprints'][PENDING][WITNESS][field] = value
            corrupt_file(f'resident_{label}', shared, reason)
            attempt(f'absent_{label}', candidate, shared, f'overlay: Percepção transitória {WITNESS}: {reason}')
        old_machine = deepcopy(candidate)
        old_machine['blueprints']['versao'] -= 1
        attempt('old_transient_map', candidate, old_machine, 'overlay: Percepções transitórias: versão ou mapa inválido')
        for label, entry in (('collision_controlled', old_controller), ('collision_serial', controller)):
            shared = deepcopy(candidate)
            shared['blueprints']['npcs'] = {WITNESS: entry}
            attempt(label, candidate, shared, f'overlay: Percepção transitória conflita com NPC controlado: {WITNESS}')
        attempt('valid_projection', candidate, candidate, '', 'rua')
        attempt('valid_displaced_pose', candidate, {}, '', 'A')

        checks = tuple(step for label, verb, argument, _ in actions for step in (
            (label, verb, argument), (f'{label}:after', 'partida', None),
            (f'{label}:region', 'atual', None), (f'{label}:observation', 'estado', WITNESS),
        ))
        result = self.play(
            ('initial_load', 'carregar', str(valid)), *press('ajuda'), (None, 'passar', 2),
            ('before', 'partida', None), ('live_witness', 'estado', WITNESS), ('notices', 'avisos', None),
            *checks, ('notices_after', 'avisos', None), ('recovery', 'carregar', str(valid)),
            ('restored', 'partida', None), ('restored_memory', 'memoria', None), *press('report', 'after_recovery'),
        )
        self.assertEqual(result['initial_load'], '')
        self.assertNotEqual(result['before']['camera']['olho'], candidate['camera']['olho'])
        self.assertEqual(result['live_witness']['obs']['tipo'], 'Help')
        for label, _, _, reason in actions:
            with self.subTest(candidate=label):
                if reason:
                    self.assertIn(reason, result[label], f'{label}: {result[label]}')
                else:
                    self.assertEqual(result[label], '')
                self.assertEqual(result[f'{label}:after'], result['before'])
                self.assertEqual(result[f'{label}:region'], 'A')
                self.assertEqual(result[f'{label}:observation'], result['live_witness'])
        self.assertEqual(result['notices_after'], result['notices'])
        self.assertEqual(result['recovery'], '')
        self.assertEqual(result['restored']['camera']['olho'], document['camera']['olho'])
        self.assertEqual(result['restored']['blueprints'][PENDING], document['blueprints'][PENDING])
        self.assertEqual(result['restored_memory'], active)
        self.assertEqual(self.expect_press(result, 'after_recovery', 'report:recusado'), active)
        for file, expected in files.items():
            self.assertEqual(file.read_bytes(), expected, file.name)


if __name__ == '__main__':
    unittest.main()
