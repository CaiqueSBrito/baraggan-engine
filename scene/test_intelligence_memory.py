"""Memória individual por teclas e grafos reais, com autoria offline e sem GPU."""
from copy import deepcopy
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import intelligence_compiler
import intelligence_source
import test_pessoas
import test_targets
from structure import Invalid
from test_blueprint_machine import graph, warn
from test_creature import ENGINE, compile_probe
from test_intelligence_perception import action
from test_ragdoll import MESHOPT

PLAYER, PROFILE, FACT = 'jogador', 'morador', 'pedido'
WITNESS, LISTENER, THIRD = 'A/npc/testemunha', 'A/npc/ouvinte', 'A/npc/terceiro'
OLD_WITNESS, OLD_FACT, OLD_PROFILE = 'A/npc/testemunha_antiga', 'pedido_antigo', 'morador_antigo'
CLATTER = 'A/object/ruido'
POSITIONS = {WITNESS: [-1.65, 0, 1.45], LISTENER: [-1.65, 0, 2.15], THIRD: [-2.45, 0, 2.1]}
ACTIONS = {
    'ajuda': ('F1', 'Pedir ajuda'), 'ruido': ('F2', 'Fazer ruído'), 'relay': ('F3', 'Retransmitir'),
    'unlicensed': ('F4', 'Relatar a terceiro'), 'object': ('F5', 'Relatar ao objeto'),
    'short': ('F6', 'Relatar de perto'), 'report': ('F7', 'Relatar ao ouvinte'),
    'correct': ('F8', 'Corrigir o ouvinte'), 'forget': ('F9', 'Esquecer no ouvinte'),
    'hide': ('O', 'Esconder o ouvinte'), 'show': ('P', 'Mostrar o ouvinte'),
    'absent': ('Q', 'Relatar sem destinatário'), 'dangling': ('N', 'Relatar a NPC inexistente'),
    'ask_witness': ('K', 'Consultar testemunha'), 'ask_listener': ('L', 'Consultar ouvinte'),
    'ask_third': ('M', 'Consultar terceiro'),
}


def profiles_document():
    rule = dict(acao='npc.falar', objetivo='rotina', prioridade=1, condicoes=[], efeitos=[], fatores={})
    return dict(formato=3, perfis={PROFILE: dict(tracos={}, conhecimento=[], objetivos={'rotina': 1},
                                                regras={'rotina': rule})},
                individuos={npc: dict(perfil=PROFILE, ajuste={'conhecimento': [FACT]} if npc == WITNESS else {})
                            for npc in POSITIONS})


def grants_document():
    return dict(formato=3, fatos={WITNESS: [FACT]}, vozes={WITNESS: [PLAYER]},
                memoria={FACT: dict(sujeito=PLAYER, validade=2, importancia=1,
                                    relatos=[[WITNESS, LISTENER], [LISTENER, THIRD]])})


def migration_map(revision):
    previous = ('1' if revision[0] == '0' else '0') + revision[1:]
    return {'individuos': {OLD_WITNESS: WITNESS}, 'fatos': {OLD_FACT: FACT},
            'perfis': [[WITNESS, OLD_PROFILE, previous, PROFILE, revision]]}


def mutation(name, kind, refs, **values):
    return action(name, kind, {pin: pin for pin in refs} | {'fato': FACT} | values,
                  parameters=dict.fromkeys(refs, 'alvo'),
                  nodes={out: warn(f'{name}:{out}') for out in ('feito', 'recusado')},
                  wires=tuple(f'effect.{out} {out}.entrada' for out in ('feito', 'recusado'))), refs


def query(name, npc):
    facts = {'npc': 'person', 'fato': FACT}
    metadata = ('modo', 'sujeito', 'origem', 'fonte')
    nodes = {
        'pressed': ('acao.pedida', {'acao': name}), 'memory': ('ia.lembra', facts),
        'belief': ('ia.acredita', facts), 'known': ('fluxo.condicao', {}), 'believed': ('fluxo.condicao', {}),
        'missing': warn('sem lembrança'), 'yes': warn('acredita'), 'no': warn('não acredita'),
        **{pin: warn('') for pin in metadata},
    }
    return graph(nodes, 'pressed.saida known.entrada', 'memory.lembra known.teste',
                 'known.falso missing.entrada', 'known.verdadeiro modo.entrada',
                 *(f'memory.{pin} {pin}.texto' for pin in metadata),
                 *(f'{left}.saida {right}.entrada' for left, right in zip(metadata, metadata[1:])),
                 'fonte.saida believed.entrada', 'belief.acredita believed.teste',
                 'believed.verdadeiro yes.entrada', 'believed.falso no.entrada',
                 parameters={'person': 'alvo'}), {'person': npc}


def memory_scene():
    rules = {
        'ajuda': (action('ajuda', 'som.pedir_ajuda', {'intensidade': .9},
                         nodes={'caller': ('jogador.quem', {})}, wires=('caller.jogador effect.de',)), {}),
        'ruido': (action('ruido', 'som.ruido', {'em': 'source', 'intensidade': .9},
                         parameters={'source': 'alvo'}), {'source': CLATTER}),
        'correct': mutation('correct', 'ia.corrigir', {'npc': LISTENER}, acredita=False),
        'forget': mutation('forget', 'ia.esquecer', {'npc': LISTENER}),
        'absent': mutation('absent', 'ia.informar', {'emissor': WITNESS}),
    }
    for name, visible in (('hide', False), ('show', True)):
        rules[name] = (action(name, 'alvo.mostrar', {'alvo': 'alvo', 'visivel': visible},
                              parameters={'alvo': 'alvo'}), {'alvo': LISTENER})
    for name, sender, recipient, reach in (
        ('relay', LISTENER, THIRD, 4), ('unlicensed', WITNESS, THIRD, 4),
        ('object', WITNESS, CLATTER, 4), ('short', WITNESS, LISTENER, .25),
        ('report', WITNESS, LISTENER, 4), ('dangling', WITNESS, 'A/npc/inexistente', 4),
    ):
        rules[name] = mutation(name, 'ia.informar', {'emissor': sender, 'destinatario': recipient}, alcance=reach)
    for name, npc in (('ask_witness', WITNESS), ('ask_listener', LISTENER), ('ask_third', THIRD)):
        rules[name] = query(name, npc)
    scene = test_targets.scene({f'A/regra/{name}': rule for name, rule in rules.items()})
    scene['entities'].pop(test_targets.ANA)
    npcs = {npc: dict(name=npc.rsplit('/', 1)[1], model='mara', position=point, yaw=90, height=1.7, radius=.25)
            for npc, point in POSITIONS.items()}
    scene['entities'].update({npc: dict(config, kind='npc') for npc, config in npcs.items()})
    scene['entities'][CLATTER] = dict(kind='object', name='Ruído', position=[-1.2, 0, -.5])
    scene['studio']['npcs'] = npcs
    scene['studio']['actions'] = {name: dict(tecla=key, rotulo=title) for name, (key, title) in ACTIONS.items()}
    return scene


def write_json(path, document):
    path.write_text(json.dumps(document), encoding='utf-8')


def press(action_name, label=None):
    label = label or action_name
    return ((f'{label}:before', 'memoria', None), (f'{label}:notices-before', 'avisos', None),
            (label, 'tecla', [action_name, ACTIONS[action_name][0]]),
            (f'{label}:notices', 'avisos', None), (f'{label}:after', 'memoria', None))


class MemoryProject(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.environment = {'UMBRA_PROJECT': str(self.root)}
        write_json(self.root / 'projeto.json', {'nome': 'Sonda de memória', 'planta': 'casa.json'})
        with patch.dict(os.environ, self.environment):
            profiles, self.grants = intelligence_source.source_files()
            profiles.parent.mkdir()
            write_json(profiles, profiles_document())
            write_json(self.grants, grants_document())
            published = intelligence_compiler.compile_project()
        self.assertEqual(published['status'], 'published', published)
        self.package = Path(published['arquivo'])


class IntelligenceMemoryTests(MemoryProject):
    @classmethod
    def setUpClass(cls):
        temporary = TemporaryDirectory()
        cls.addClassCleanup(temporary.cleanup)
        sources = tuple('tests/native/intelligence_memory_probe.cpp' if src == 'tests/native/pessoas_probe.cpp' else src
                        for src in test_pessoas.SOURCES)
        sources += ('src/blueprint/domains/som.cpp', 'src/blueprint/domains/inteligencia.cpp')
        cls.probe = compile_probe(Path(temporary.name) / 'agora', sources, ('-iquote', ENGINE / 'src'), libraries=(MESHOPT,))

    def play(self, *steps, expected_failure=None):
        plan = dict(cena=memory_scene(), jogador=PLAYER, inicio=[-1.2, 1.6, 1.0],
                    baffle=[0.11, -0.5, 4.9, -0.35, 0, 2.84],
                    passos=[{verb: argument} for _, verb, argument in steps] + [{'falha': None}])
        probe = subprocess.run([self.probe, self.package], input=json.dumps(plan), capture_output=True, text=True, timeout=60)
        self.assertEqual(probe.returncode, 0, f'{probe.stderr}\n{probe.stdout}')
        answers = json.loads(probe.stdout)
        self.assertEqual(len(answers), len(steps) + 1, probe.stdout)
        if expected_failure is None:
            self.assertEqual(answers[-1], '', answers[-1])
        else:
            self.assertIn(expected_failure, answers[-1])
        return {label: answer for (label, _, _), answer in zip(steps, answers) if label is not None}

    def expect_press(self, result, label, *notices, unchanged=False):
        before, after = result[f'{label}:before'], result[f'{label}:after']
        context = f'{label}: anterior={before}; obtido={after}'
        self.assertIs(result[label], True, context)
        self.assertEqual(result[f'{label}:notices'], result[f'{label}:notices-before'] + list(notices), context)
        if unchanged:
            self.assertEqual(after, before, context)
        return after

    def assert_report(self, direct_snapshot, reported_snapshot):
        previous, reported = direct_snapshot['individuos'], reported_snapshot['individuos']
        self.assertEqual(set(previous), {WITNESS}, direct_snapshot)
        self.assertEqual(set(reported), {WITNESS, LISTENER}, reported_snapshot)
        self.assertEqual(reported[WITNESS], previous[WITNESS], reported_snapshot)
        self.assertEqual(reported[WITNESS]['relacoes'], {}, reported_snapshot)
        direct = reported[WITNESS]['lembrancas'][FACT]
        self.assertEqual(direct['cadeia'], [WITNESS], direct)
        self.assertIs(direct['acredita'], True, direct)
        self.assertEqual(direct['observado'], direct['aprendido'], direct)
        lifetime = grants_document()['memoria'][FACT]['validade']
        self.assertEqual(direct['vence'], direct['aprendido'] + lifetime, direct)
        self.assertGreater(direct['confianca'], 0, direct)
        listener = reported[LISTENER]
        self.assertEqual((listener['perfil'], listener['revisao']),
                         (reported[WITNESS]['perfil'], reported[WITNESS]['revisao']), listener)
        learned = reported_snapshot['tempo']
        self.assertEqual(listener['lembrancas'], {FACT: direct | {
            'cadeia': [WITNESS, LISTENER], 'aprendido': learned, 'vence': learned + lifetime / 2}}, listener)
        self.assertEqual(listener['relacoes'], {WITNESS: direct['confianca']}, listener)

    def test_private_observation_denied_reports_correction_and_forgetting(self):
        result = self.play(
            (None, 'passar', 2), ('initial', 'memoria', None), *press('ruido'), (None, 'passar', 2),
            ('noise_memory', 'memoria', None), ('noise_heard', 'estado', WITNESS),
            *press('ajuda'), (None, 'passar', 2),
            *((npc, 'estado', npc) for npc in POSITIONS),
            *press('relay', 'before_receipt'), *press('unlicensed'), *press('object'), *press('short'),
            *press('absent'), *press('hide'), *press('report', 'hidden'), *press('show'),
            *press('report'), *press('ask_witness'), *press('ask_listener'), *press('ask_third'),
            *press('correct'), *press('ask_listener', 'corrected_belief'),
            *press('forget'), *press('ask_listener', 'forgotten'), *press('relay', 'after_forget'),
        )
        self.assertIsNone(result['initial'])
        self.expect_press(result, 'ruido', unchanged=True)
        noise = result['noise_heard']['obs']
        self.assertIsNotNone(noise, result['noise_heard'])
        self.assertEqual((noise['tipo'], noise['sentido'], noise['fonte']), ('Noise', 'Hearing', ''), noise)
        self.assertIsNone(result['noise_memory'])
        self.expect_press(result, 'ajuda', unchanged=True)
        revision = result[WITNESS]['revisao']
        self.assertTrue(revision, result[WITNESS])
        for npc, kind, source in ((WITNESS, 'Help', PLAYER), (LISTENER, 'Noise', ''), (THIRD, 'Noise', '')):
            state = result[npc]
            self.assertEqual((state['perfil'], state['revisao']), (PROFILE, revision), state)
            observation = state['obs']
            self.assertIsNotNone(observation, state)
            self.assertEqual((observation['tipo'], observation['sentido'], observation['fonte']),
                             (kind, 'Hearing', source), state)
            self.assertGreater(observation['confianca'], 0, state)
            self.assertGreater(observation['instante'], noise['instante'], state)
            self.assertEqual(observation['instante'], result[WITNESS]['obs']['instante'], state)
        for label, name in (('before_receipt', 'relay'), ('unlicensed', 'unlicensed'),
                            ('object', 'object'), ('short', 'short'), ('absent', 'absent')):
            self.expect_press(result, label, f'{name}:recusado', unchanged=True)
        self.expect_press(result, 'hide', unchanged=True)
        self.expect_press(result, 'hidden', 'report:recusado', unchanged=True)
        self.expect_press(result, 'show', unchanged=True)
        active = self.expect_press(result, 'report', 'report:feito')
        self.assert_report(result['report:before'], active)
        self.expect_press(result, 'ask_witness', 'direta', PLAYER, WITNESS, PLAYER, 'acredita', unchanged=True)
        self.expect_press(result, 'ask_listener', 'relato', PLAYER, WITNESS, WITNESS, 'acredita', unchanged=True)
        self.expect_press(result, 'ask_third', 'sem lembrança', unchanged=True)
        corrected = self.expect_press(result, 'correct', 'correct:feito')
        expected = deepcopy(active)
        expected['individuos'][LISTENER]['lembrancas'][FACT]['acredita'] = False
        self.assertEqual(corrected, expected)
        self.expect_press(result, 'corrected_belief', 'relato', PLAYER, WITNESS, WITNESS, 'não acredita', unchanged=True)
        forgotten = self.expect_press(result, 'forget', 'forget:feito')
        del expected['individuos'][LISTENER]['lembrancas'][FACT]
        self.assertEqual(forgotten, expected)
        self.expect_press(result, 'forgotten', 'sem lembrança', unchanged=True)
        self.expect_press(result, 'after_forget', 'relay:recusado', unchanged=True)

    def test_dangling_recipient_preserves_memory_and_relationships(self):
        result = self.play(
            *press('ajuda'), (None, 'passar', 2), *press('report'), *press('dangling'),
            # O quadro seguinte leva o diagnóstico da Machine à partida.
            (None, 'passar', 1),
            expected_failure='ia.informar: o alvo A/npc/inexistente não existe nesta cena.',
        )
        active = self.expect_press(result, 'report', 'report:feito')
        self.assert_report(result['report:before'], active)
        self.expect_press(result, 'dangling', unchanged=True)

    def test_reopening_atomic_load_and_individual_expiry_without_renewal(self):
        # A testemunha ouve no primeiro quadro; o ouvinte aprende só ao receber o relato.
        original = self.play(
            *press('ajuda'), (None, 'passar', 15), *press('report'), ('fact', 'fato', FACT),
        )
        active = self.expect_press(original, 'report', 'report:feito')
        self.assert_report(original['report:before'], active)
        saved = self.root / 'memoria.json'
        write_json(saved, active)
        snapshot = json.loads(saved.read_text(encoding='utf-8'))
        reopened = self.play(
            ('empty', 'memoria', None), ('restored', 'restaurar_memoria', snapshot), ('round_trip', 'memoria', None),
            ('rejected', 'recusar_memoria', None), ('after_rejection', 'memoria', None),
            (None, 'passar', 52), *press('report', 'duplicate'), *press('ask_listener', 'before_deadline'),
            *press('relay'), ('fact', 'fato', FACT),
            (None, 'passar', 10), *press('ask_listener', 'after_deadline'), *press('ask_witness'), *press('ask_third'),
        )
        self.assertIsNone(reopened['empty'])
        self.assertEqual(reopened['round_trip'], active)
        for attempt in ('check', 'load'):
            self.assertIn(f'{WITNESS}: perfil incompatível', reopened['rejected'][attempt])
        self.assertEqual(reopened['rejected']['apos_check'], active)
        self.assertEqual(reopened['after_rejection'], active)
        fact = grants_document()['memoria'][FACT]
        fact['relatos'].sort()
        self.assertEqual(original['fact'], {'id': FACT} | fact)
        self.assertEqual(reopened['fact'], original['fact'])
        duplicate = self.expect_press(reopened, 'duplicate', 'report:recusado', unchanged=True)
        self.assertEqual(duplicate, snapshot | {'tempo': duplicate['tempo']})
        before = self.expect_press(reopened, 'before_deadline', 'relato', PLAYER, WITNESS, WITNESS, 'acredita', unchanged=True)
        self.assertEqual(before, duplicate)
        memory = snapshot['individuos'][LISTENER]['lembrancas'][FACT]
        forwarded = self.expect_press(reopened, 'relay', 'relay:feito')
        # Com importância 1, o relato dura metade da validade do testemunho.
        report_lifetime = fact['validade'] / 2
        learned = forwarded['tempo']
        expected = deepcopy(before)
        expected['individuos'][THIRD] = {
            'perfil': PROFILE, 'revisao': before['individuos'][LISTENER]['revisao'],
            'lembrancas': {FACT: memory | {'cadeia': [WITNESS, LISTENER, THIRD], 'aprendido': learned,
                                          'vence': learned + report_lifetime}},
            'relacoes': {LISTENER: memory['confianca']},
        }
        self.assertEqual(forwarded, expected)

        expired = self.expect_press(reopened, 'after_deadline', 'sem lembrança', unchanged=True)
        witness = self.expect_press(reopened, 'ask_witness', 'direta', PLAYER, WITNESS, PLAYER, 'acredita', unchanged=True)
        third = self.expect_press(reopened, 'ask_third', 'relato', PLAYER, WITNESS, LISTENER, 'acredita', unchanged=True)
        self.assertLess(before['tempo'] - memory['aprendido'], report_lifetime)
        self.assertGreaterEqual(expired['tempo'] - memory['aprendido'], report_lifetime)
        self.assertLess(expired['tempo'] - memory['observado'], fact['validade'])
        expected['tempo'] = expired['tempo']
        del expected['individuos'][LISTENER]['lembrancas'][FACT]
        self.assertEqual(expired, expected)
        self.assertEqual(witness, expected)
        self.assertEqual(third, expected)

    def test_saved_memory_migration_and_atomic_rejections(self):
        original = self.play(*press('ajuda'), (None, 'passar', 15), *press('report'))
        active = self.expect_press(original, 'report', 'report:feito')
        self.assert_report(original['report:before'], active)
        self.assertEqual(active['versao'], 2)
        saved = self.root / 'memoria.json'
        write_json(saved, active)
        snapshot = json.loads(saved.read_text(encoding='utf-8'))

        grants = grants_document()
        policy = grants['memoria'][FACT]
        policy['validade'] *= 2
        write_json(self.grants, grants)
        with patch.dict(os.environ, self.environment):
            published = intelligence_compiler.compile_project()
        self.assertEqual(published['status'], 'published', published)
        self.assertEqual(json.loads(self.package.read_bytes())['formato'], 4)

        legacy = deepcopy(snapshot)
        legacy['versao'] = 1
        expected_legacy = deepcopy(snapshot)
        for npc, lifetime in ((WITNESS, policy['validade']), (LISTENER, policy['validade'] / 2)):
            del legacy['individuos'][npc]['lembrancas'][FACT]['vence']
            record = expected_legacy['individuos'][npc]['lembrancas'][FACT]
            record['vence'] = record['aprendido'] + lifetime
        reopened_legacy = self.play(
            ('empty', 'memoria', None), (None, 'restaurar_memoria', legacy), ('restored', 'memoria', None),
            (None, 'passar', 62), *press('ask_listener'), *press('ask_third'),
        )
        self.assertIsNone(reopened_legacy['empty'])
        self.assertEqual(reopened_legacy['restored'], expected_legacy)
        self.expect_press(reopened_legacy, 'ask_listener', 'relato', PLAYER, WITNESS, WITNESS, 'acredita', unchanged=True)
        self.expect_press(reopened_legacy, 'ask_third', 'sem lembrança', unchanged=True)

        migrations = migration_map(snapshot['individuos'][WITNESS]['revisao'])
        write_json(self.grants, grants | {'formato': 4, 'migracoes': migrations})
        with patch.dict(os.environ, self.environment):
            published = intelligence_compiler.compile_project()
        self.assertEqual(published['status'], 'published', published)
        self.assertEqual(json.loads(self.package.read_bytes())['formato'], 5)

        renamed = deepcopy(snapshot)
        individuals = renamed['individuos']
        witness = individuals[OLD_WITNESS] = individuals.pop(WITNESS)
        _, witness['perfil'], witness['revisao'], _, _ = migrations['perfis'][0]
        for individual in individuals.values():
            memories = individual['lembrancas']
            memory = memories[OLD_FACT] = memories.pop(FACT)
            memory['cadeia'][0] = OLD_WITNESS
        relations = individuals[LISTENER]['relacoes']
        relations[OLD_WITNESS] = relations.pop(WITNESS)

        # O ouvinte vem antes da testemunha no save: a correção poderia vazar se a carga fosse parcial.
        changed = deepcopy(renamed)
        changed['individuos'][LISTENER]['lembrancas'][OLD_FACT]['acredita'] = False
        collision, forged, future, removed = (deepcopy(changed) for _ in range(4))
        collision['individuos'][WITNESS] = snapshot['individuos'][WITNESS]
        forged['individuos'][OLD_WITNESS]['lembrancas'][OLD_FACT]['cadeia'] = [THIRD, OLD_WITNESS]
        future['versao'] = 3
        removed_id = 'A/npc/testemunha_removida'
        removed['individuos'][removed_id] = removed['individuos'].pop(OLD_WITNESS)
        rejections = {
            'collision': (collision, f'{WITNESS}: indivíduo duplicado após migração'),
            'forged': (forged, f'{WITNESS}:'),
            'future': (future, 'versão incompatível'),
            'removed': (removed, f'{removed_id}: indivíduo desconhecido sem migração'),
        }
        reopen_steps = (
            step for label, (document, _) in rejections.items()
            for step in ((label, 'tentar_memoria', document), (f'{label}:after', 'memoria', None))
        )
        reopened = self.play(
            ('empty', 'memoria', None), (None, 'restaurar_memoria', renamed), ('restored', 'memoria', None),
            *reopen_steps, ('valid', 'tentar_memoria', changed), ('changed', 'memoria', None),
            (None, 'restaurar_memoria', renamed), *press('ask_witness'),
            (None, 'passar', 62), *press('ask_listener'), *press('ask_third'),
        )
        self.assertIsNone(reopened['empty'])
        self.assertEqual(reopened['restored'], snapshot)
        for label, (_, reason) in rejections.items():
            with self.subTest(candidate=label):
                rejected = reopened[label]
                self.assertIn(reason, rejected['check'])
                self.assertEqual(rejected['load'], rejected['check'])
                self.assertEqual(rejected['apos_check'], snapshot)
                self.assertEqual(reopened[f'{label}:after'], snapshot)

        self.assertEqual(reopened['valid'], {'check': '', 'load': '', 'apos_check': snapshot})
        expected_changed = deepcopy(snapshot)
        expected_changed['individuos'][LISTENER]['lembrancas'][FACT]['acredita'] = False
        self.assertEqual(reopened['changed'], expected_changed)
        self.expect_press(reopened, 'ask_witness', 'direta', PLAYER, WITNESS, PLAYER, 'acredita', unchanged=True)
        expired = self.expect_press(reopened, 'ask_listener', 'sem lembrança', unchanged=True)
        expected_expired = deepcopy(snapshot)
        expected_expired['tempo'] = expired['tempo']
        del expected_expired['individuos'][LISTENER]['lembrancas'][FACT]
        self.assertEqual(expired, expected_expired)
        self.expect_press(reopened, 'ask_third', 'sem lembrança', unchanged=True)


class IntelligenceMemoryAuthoringTests(MemoryProject):
    def check_package(self):
        return subprocess.run([sys.executable, intelligence_compiler.__file__, 'check'],
                              env=os.environ | self.environment, capture_output=True, text=True, timeout=10)

    def test_rejected_migration_preserves_published_package(self):
        revision = json.loads(self.package.read_bytes())['perfis'][0][1]
        migrations = migration_map(revision)
        grants = grants_document() | {'formato': 4, 'migracoes': migrations}
        with patch.dict(os.environ, self.environment):
            write_json(self.grants, grants)
            self.assertEqual(intelligence_compiler.compile_project()['status'], 'published')
            published = self.package.read_bytes()
            duplicate, missing, outdated = (deepcopy(migrations) for _ in range(3))
            duplicate['individuos']['A/npc/testemunha_previa'] = WITNESS
            missing['fatos'][OLD_FACT] = 'pedido_inexistente'
            outdated['perfis'][0][4] = outdated['perfis'][0][2]

            for invalid, field in (
                (duplicate, 'migracoes.individuos.A/npc/testemunha_previa'),
                (missing, f'migracoes.fatos.{OLD_FACT}'),
                (outdated, 'migracoes.perfis'),
            ):
                with self.subTest(field=field):
                    write_json(self.grants, grants | {'migracoes': invalid})
                    with self.assertRaises(Invalid) as error:
                        intelligence_compiler.compile_project()
                    self.assertEqual(error.exception.detail['code'], 'invalid_intelligence_source')
                    self.assertEqual(error.exception.detail['field'], field)
                    self.assertEqual(self.package.read_bytes(), published)

    def test_policy_invalidates_check_and_rejected_sources_preserve_package(self):
        published = self.package.read_bytes()
        self.assertEqual(json.loads(published)['formato'], 4)
        valid = self.check_package()
        self.assertEqual(valid.returncode, 0, valid.stderr)
        self.assertEqual(json.loads(valid.stdout)['status'], 'valid')
        grants = grants_document()
        grants['memoria'][FACT]['validade'] = 3
        write_json(self.grants, grants)
        stale = self.check_package()
        self.assertEqual(stale.returncode, 1, f'{stale.stderr}\n{stale.stdout}')
        self.assertEqual(json.loads(stale.stderr)['code'], 'intelligence_source_changed')
        self.assertEqual(self.package.read_bytes(), published)

        invalid_route, missing_voice, missing_fact = (grants_document() for _ in range(3))
        invalid_route['memoria'][FACT]['relatos'].append([WITNESS, CLATTER])
        missing_voice['vozes'].clear()
        missing_fact['fatos'].clear()
        for document, field, code in (
            (invalid_route, f'memoria.{FACT}.relatos', 'invalid_intelligence_source'),
            (missing_voice, f'memoria.{FACT}', 'invalid_intelligence_source'),
            (missing_fact, 'conhecimento[0]', 'knowledge_unauthorized'),
        ):
            with self.subTest(field=field), patch.dict(os.environ, self.environment):
                write_json(self.grants, document)
                with self.assertRaises(Invalid) as error:
                    intelligence_compiler.compile_project()
                self.assertEqual((error.exception.detail['field'], error.exception.detail['code']), (field, code))
                self.assertEqual(self.package.read_bytes(), published)


if __name__ == '__main__':
    unittest.main()
