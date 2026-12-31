"""Ações, percepção individual e retomada de NPCs na sala nativa, sem renderizador."""
import json
import math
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
from test_blueprint_machine import graph, warn
from test_creature import ENGINE, compile_probe
from test_ragdoll import MESHOPT

FIXTURE = ENGINE / 'tests/native/fixtures/intelligence_perception.json'
HOST = 'A/npc/acolhe'
NEIGHBOR = 'A/npc/vizinho'
REFUGE = 'A/object/refugio'
CLATTER = 'A/object/ruido'
ORDER_POINT = 'A/object/ordem'
ORDER_RULE = 'A/regra/explicit'
PLAYER = 'jogador'
COPIED = 'ponto copiado'
LEAKED = 'identidade vazada'
JOY = 'Alegria'


def action(name, node, values, *, parameters=None, nodes=None, wires=()):
    return graph({'pressed': ('acao.pedida', {'acao': name}), 'effect': (node, values), **(nodes or {})},
                 'pressed.saida effect.entrada', *wires, parameters=parameters)


def walk(name):
    # A ordem explícita dura além do prazo do socorro, sem alterar o ritmo do perfil.
    return action(name, 'npc.andar', {'npc': 'person', 'destino': 'place', 'ritmo': .25},
                  parameters={'person': 'npc', 'place': 'lugar'})


def perception_scene(positions):
    rules = {
        'A/regra/help': (action('help', 'som.pedir_ajuda', {'intensidade': positions['volume']},
                               nodes={'caller': ('jogador.quem', {})},
                               wires=('caller.jogador effect.de',)), {}),
        'A/regra/noise': (action('noise', 'som.ruido', {'em': 'source', 'intensidade': positions['volume']},
                                parameters={'source': 'alvo'}), {'source': CLATTER}),
        ORDER_RULE: (walk('direct'), {'person': HOST, 'place': ORDER_POINT}),
        'A/regra/home': (walk('home'), {'person': HOST, 'place': REFUGE}),
        'A/regra/privacy': (graph({
            'event': ('ia.percebeu', {'estimulo': 'pedido_ajuda'}),
            'caller': ('jogador.quem', {}),
            'equal': ('alvo.igual', {}),
            'branch': ('fluxo.condicao', {}),
            'leaked': warn(LEAKED),
            'copied': warn(COPIED),
        }, 'event.saida branch.entrada', 'event.ponto equal.a', 'caller.jogador equal.b',
           'equal.resultado branch.teste', 'branch.verdadeiro leaked.entrada', 'branch.falso copied.entrada'), {}),
        'A/regra/decision': (graph({'event': ('ia.decidiu', {'regra': 'socorro'}), 'report': warn('')},
                                   'event.saida report.entrada', 'event.npc report.texto'), {}),
    }
    result = test_targets.scene(rules)
    del result['entities'][test_targets.ANA]
    npcs = {ident: dict(name=name, model='mara', position=positions[point], yaw=90, height=1.7, radius=.25)
            for ident, name, point in ((HOST, 'Acolhe', 'reconhece'), (NEIGHBOR, 'Vizinho', 'vizinho'))}
    result['studio']['npcs'] = npcs
    result['entities'].update({ident: dict(config, kind='npc') for ident, config in npcs.items()})
    for ident, point in ((CLATTER, 'ruido'), (REFUGE, 'rotina'), (ORDER_POINT, 'explicito')):
        result['entities'][ident] = dict(kind='object', name=point, position=positions[point])
    result['studio']['actions'] = {name: dict(rotulo=title, tecla=key) for name, title, key in (
        ('help', 'Pedir ajuda', 'F1'), ('noise', 'Fazer ruído', 'F2'),
        ('direct', 'Dar ordem', 'F3'), ('home', 'Voltar ao refúgio', 'F4'))}
    return result


def trajectory(frames, *, sight=False):
    # Captura a conclusão (ou o vencimento) mesmo se a rotina assumir no quadro seguinte.
    for index in range(1, frames + 1):
        yield None, 'passar', 1
        yield f'frame-{index}', 'estado', HOST
        if sight:
            yield f'sight-{index}', 've', [HOST, PLAYER, 10, 360]


class IntelligencePerceptionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = TemporaryDirectory()
        cls.addClassCleanup(temporary.cleanup)
        sources = tuple('tests/native/intelligence_perception_probe.cpp' if src == 'tests/native/pessoas_probe.cpp' else src
                        for src in test_pessoas.SOURCES) + ('src/blueprint/domains/som.cpp',)
        cls.probe = compile_probe(Path(temporary.name) / 'agora', sources, ('-iquote', ENGINE / 'src'), libraries=(MESHOPT,))

    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        self.save = root / 'sessao.json'
        fixture = json.loads(FIXTURE.read_text(encoding='utf-8'))
        self.positions, self.frames = fixture['cena'], fixture['quadros']
        self.scene = perception_scene(self.positions)
        (root / 'projeto.json').write_text(json.dumps({'nome': 'Sonda perceptiva', 'planta': 'casa.json'}), encoding='utf-8')
        with patch.dict(os.environ, {'UMBRA_PROJECT': str(root)}):
            profiles, grants = intelligence_source.source_files()
            profiles.parent.mkdir()
            profiles.write_text(json.dumps(fixture['perfis']), encoding='utf-8')
            grants.write_text(json.dumps(fixture['autorizacoes']), encoding='utf-8')
            published = intelligence_compiler.compile_project()
        self.assertEqual(published['status'], 'published', published)
        self.package = root / '.umbra/inteligencia.vig'

    def play(self, *steps):
        x, y, z = self.positions['pedido']
        plan = dict(cena=self.scene, jogador=PLAYER, inicio=[x, y + 1.6, z], baffle=self.positions['baffle'],
                    passos=[{verb: argument} for _, verb, argument in steps])
        probe = subprocess.run([self.probe, self.package], input=json.dumps(plan), capture_output=True, text=True, timeout=60)
        self.assertEqual(probe.returncode, 0, f'{probe.stderr}\n{probe.stdout}')
        answers = json.loads(probe.stdout)
        self.assertEqual(len(answers), len(steps), probe.stderr)
        result = {label: answer for (label, _, _), answer in zip(steps, answers) if label is not None}
        self.assertEqual(result['failure'], '', result['failure'])
        return result

    def near(self, got, expected, delta=.14):
        self.assertLessEqual(math.dist(got, expected), delta, f'posição: esperada {expected}, medida {got}')

    def heard(self, state, stimulus, point, source=''):
        observation = state['obs']
        self.assertIsNotNone(observation, state)
        self.assertEqual((observation['tipo'], observation['sentido'], observation['fonte']),
                         (stimulus, 'Hearing', source), state)
        self.assertGreater(observation['confianca'], 0, observation)
        self.assertGreater(observation['instante'], 0, observation)
        self.near(observation['ponto'][::2], point[::2])
        return observation

    def notices(self, notices, *, accepted=1, copied=1):
        self.assertNotIn(LEAKED, notices, notices)
        self.assertNotIn(NEIGHBOR, notices, notices)
        self.assertEqual(notices.count(HOST), accepted, notices)
        self.assertEqual(notices.count(COPIED), copied, notices)

    def first(self, result, predicate):
        previous = None
        for label, state in result.items():
            if not label.startswith('frame-'):
                continue
            if predicate(state):
                return label, previous, state
            previous = state
        self.fail(f'transição ausente; última amostra: {previous}')

    def arrival(self, result, before):
        frame, previous, arrived = self.first(result, lambda state: state['humor'] == JOY)
        info = f'{frame}: anterior={previous or before}; chegada={arrived}'
        self.assertNotEqual((previous or before)['humor'], JOY, info)
        self.assertEqual((arrived['regra'], arrived['fase'], arrived['serial']), ('socorro', 'Completed', before['serial']), info)
        self.near(arrived['pes'], self.positions['pedido'])
        self.assertGreater(math.dist(arrived['pes'], self.positions['oculto']), .14, info)
        self.assertIs(result[f'sight-{frame.removeprefix("frame-")}'], False, info)
        return arrived

    def test_only_recognized_voice_leads_to_copied_point_and_survives_reopening(self):
        arming, accept, finish = (self.frames[key] for key in ('armar', 'aceitar', 'concluir'))
        baseline = self.play(
            (None, 'passar', arming), ('routine', 'estado', HOST),
            ('noise_key', 'tecla', ['noise', 'F2']), (None, 'passar', accept),
            ('noise', 'estado', HOST), ('noise_notices', 'avisos', None),
            ('caller_at_request', 'lugar', PLAYER), ('help_key', 'tecla', ['help', 'F1']), (None, 'passar', accept),
            ('host', 'estado', HOST), ('neighbor', 'estado', NEIGHBOR), ('privacy', 'avisos', None),
            ('hide', 'mover', [PLAYER, self.positions['oculto']]),
            ('caller_hidden', 'lugar', PLAYER), ('visible', 've', [HOST, PLAYER, 10, 360]),
            (None, 'passar', arming // 2), ('before_save', 'estado', HOST), ('save', 'salvar', str(self.save)),
            *trajectory(finish, sight=True), ('neighbor_final', 'estado', NEIGHBOR),
            ('notices', 'avisos', None), ('failure', 'falha', None),
        )
        self.assertIs(baseline['noise_key'], True, baseline['noise'])
        self.assertIs(baseline['help_key'], True, baseline['host'])
        routine, noise = baseline['routine'], baseline['noise']
        self.near(routine['pes'], self.positions['rotina'])
        self.assertEqual((routine['regra'], noise['regra'], noise['serial']), ('rotina', 'rotina', routine['serial']), noise)
        anonymous = self.heard(noise, 'Noise', self.positions['ruido'])
        self.notices(baseline['noise_notices'], accepted=0, copied=0)
        self.near(baseline['caller_at_request'], self.positions['pedido'])
        host, neighbor = baseline['host'], baseline['neighbor']
        self.assertEqual((host['perfil'], host['revisao']), (neighbor['perfil'], neighbor['revisao']), (host, neighbor))
        self.assertEqual(host['perfil'], 'morador', host)
        self.assertTrue(host['revisao'], host)
        help_heard = self.heard(host, 'Help', self.positions['pedido'], PLAYER)
        unrecognized = self.heard(neighbor, 'Noise', self.positions['pedido'])
        self.assertGreater(help_heard['instante'], anonymous['instante'], (anonymous, help_heard))
        self.assertEqual(help_heard['instante'], unrecognized['instante'], (help_heard, unrecognized))
        self.assertEqual((host['regra'], neighbor['regra']), ('socorro', 'rotina'), (host, neighbor))
        self.assertGreater(host['serial'], routine['serial'], host)
        self.notices(baseline['privacy'])
        self.assertEqual(baseline['hide'], '')
        self.near(baseline['caller_hidden'], self.positions['oculto'])
        self.assertIs(baseline['visible'], False, (host, baseline['caller_hidden']))
        before = baseline['before_save']
        self.assertEqual((before['regra'], before['fase'], before['serial']), ('socorro', 'Running', host['serial']), before)
        self.assertNotEqual(before['humor'], JOY, before)
        self.assertEqual(baseline['save'], '')
        arrived = self.arrival(baseline, before)
        neighbor_final = baseline['neighbor_final']
        self.assertEqual((neighbor_final['regra'], neighbor_final['serial']), ('rotina', neighbor['serial']), neighbor_final)
        self.assertNotEqual(neighbor_final['humor'], JOY, neighbor_final)
        self.near(neighbor_final['pes'], self.positions['rotina'])
        self.notices(baseline['notices'])

        original = self.save.read_bytes()
        reopened = self.play(
            ('fresh_player', 'lugar', PLAYER), ('load', 'carregar', str(self.save)),
            ('loaded_player', 'lugar', PLAYER), ('restored', 'estado', HOST),
            *trajectory(finish, sight=True), ('notices', 'avisos', None), ('failure', 'falha', None),
        )
        self.assertEqual(reopened['load'], '')
        self.near(reopened['fresh_player'], self.positions['pedido'])
        self.near(reopened['loaded_player'], self.positions['oculto'])
        restored = reopened['restored']
        for field in ('regra', 'fase', 'serial', 'perfil', 'revisao', 'humor'):
            self.assertEqual(restored[field], before[field], f'{field}: salvo={before}; restaurado={restored}')
        self.near(restored['pes'], before['pes'], delta=.001)
        self.near(self.arrival(reopened, restored)['pes'], arrived['pes'])
        self.notices(reopened['notices'], accepted=0, copied=0)
        self.assertTrue(self.save.read_bytes() == original, 'a reabertura alterou o arquivo original')

    def test_locked_door_waits_then_abandons_without_restarting_on_unlock(self):
        arming, accept, blocked, expire, finish = (self.frames[key] for key in ('armar', 'aceitar', 'bloquear', 'expirar', 'concluir'))
        result = self.play(
            (None, 'trancar', True), (None, 'passar', arming), ('closed', 'folha', 0),
            ('help_key', 'tecla', ['help', 'F1']), (None, 'passar', accept), ('called', 'estado', HOST),
            (None, 'passar', blocked), ('waiting', 'estado', HOST), ('wait_notices', 'avisos', None),
            *trajectory(expire - accept - blocked), ('before_unlock', 'estado', HOST), (None, 'trancar', False),
            (None, 'passar', finish), ('final', 'estado', HOST), ('notices', 'avisos', None), ('failure', 'falha', None),
        )
        self.near(result['closed'], [0, 1.45], delta=.001)
        called, waiting = result['called'], result['waiting']
        self.assertIs(result['help_key'], True, called)
        self.heard(called, 'Help', self.positions['pedido'], PLAYER)
        self.assertEqual((waiting['regra'], waiting['fase'], waiting['motivo'], waiting['serial']),
                         ('socorro', 'Running', 'PathBlocked', called['serial']), (called, waiting))
        self.assertLess(waiting['pes'][0], 0, waiting)
        self.assertNotEqual(waiting['humor'], JOY, waiting)
        self.notices(result['wait_notices'])
        frame, previous, expired = self.first(result, lambda state: state['motivo'] == 'ObservationExpired')
        self.assertEqual((expired['regra'], expired['fase'], expired['serial']), ('socorro', 'Failed', called['serial']),
                         f'{frame}: anterior={previous}; vencido={expired}')
        self.assertLess(expired['pes'][0], 0, expired)
        for label, state in result.items():
            if label.startswith('frame-') or label in ('before_unlock', 'final'):
                self.assertLess(state['pes'][0], 0, (label, state))
                self.assertNotEqual(state['humor'], JOY, (label, state))
        final = result['final']
        self.assertEqual((final['regra'], final['fase']), ('rotina', 'Completed'), final)
        self.assertGreater(final['serial'], expired['serial'], final)
        self.near(final['pes'], self.positions['rotina'])
        self.notices(result['notices'])

    def test_explicit_order_interrupts_help_and_outlives_the_request(self):
        arming, accept, expire, finish = (self.frames[key] for key in ('armar', 'aceitar', 'expirar', 'concluir'))
        result = self.play(
            (None, 'passar', arming), ('help_key', 'tecla', ['help', 'F1']),
            (None, 'passar', accept + arming // 2), ('rescue', 'estado', HOST),
            ('order_key', 'tecla', ['direct', 'F3']), (None, 'passar', accept),
            ('interrupted', 'estado', HOST), ('snapshot', 'partida', None),
            (None, 'passar', expire), ('after_deadline', 'estado', HOST),
            *trajectory(2 * finish), ('final', 'estado', HOST), ('notices', 'avisos', None), ('failure', 'falha', None),
        )
        rescue, interrupted = result['rescue'], result['interrupted']
        self.assertIs(result['help_key'], True, rescue)
        self.assertIs(result['order_key'], True, interrupted)
        self.assertEqual((rescue['regra'], rescue['fase'], rescue['andando']), ('socorro', 'Running', True), rescue)
        self.assertNotEqual(rescue['humor'], JOY, rescue)
        self.assertEqual((interrupted['fase'], interrupted['motivo'], interrupted['serial']),
                         ('Interrupted', 'Explicit', rescue['serial']), (rescue, interrupted))
        self.assertNotEqual(interrupted['humor'], JOY, interrupted)
        saved = result['snapshot']['blueprints']['npcs'][HOST]
        self.assertEqual((saved['dono'], saved['lugar'], saved['cognicao']['fase'], saved['cognicao']['serial']),
                         (ORDER_RULE, ORDER_POINT, 'interrompida', rescue['serial']), saved)
        self.assertIs(saved['andando'], True, saved)
        self.near(saved['destino'], self.positions['explicito'])
        after = result['after_deadline']
        self.assertEqual((after['motivo'], after['andando'], after['serial']), ('Explicit', True, rescue['serial']), after)
        self.assertGreater(math.dist(after['pes'], interrupted['pes']), .14, (interrupted, after))
        self.assertNotEqual(after['humor'], JOY, after)
        self.first(result, lambda state: math.dist(state['pes'], self.positions['explicito']) <= .14)
        for label, state in result.items():
            if label.startswith('frame-'):
                self.assertNotEqual(state['humor'], JOY, (label, state))
        final = result['final']
        self.assertEqual((final['regra'], final['fase'], final['andando']), ('rotina', 'Completed', False), final)
        self.assertGreater(final['serial'], rescue['serial'], final)
        self.near(final['pes'], self.positions['rotina'])
        self.notices(result['notices'])


if __name__ == '__main__':
    unittest.main()
