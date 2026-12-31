"""Provas do domínio de criaturas (nodes/criaturas.* + domains/criaturas.* + blueprints prontos + autoria studio.creatures).

Compila `criaturas_probe.cpp` com a física real nas opções Jolt da build existente e testa
uma espécie sintética própria (sem depender da VIG-001).
"""
import copy
import json
import math
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import blueprint
import change
import editing
import intelligence_compiler
import intelligence_source
import library_blueprints
import project
import species_schema
import studio
from test_blueprint_machine import graph, warn
from test_creature import acts, attack, needs, part, sense
from test_ragdoll import ENGINE, RAGDOLL_SOURCES, compile_probe
import test_targets

SOURCES = tuple('src/blueprint/nodes/energia.cpp' if s == 'tests/native/blueprint_probe_park.cpp' else s
                for s in test_targets.SOURCES if s != 'tests/native/targets_probe.cpp') + (
    'src/actors/creature.cpp',
    'src/actors/creature_species.cpp',
    'src/actors/habitat.cpp',
    'src/animation/motion.cpp',
    'src/animation/state_poses.cpp',
    *RAGDOLL_SOURCES,
    'src/world/weather.cpp',
    'src/blueprint/domains/criaturas.cpp',
    'src/blueprint/domains/som.cpp',
    'src/blueprint/domains/inteligencia.cpp',
    'tests/native/criaturas_probe.cpp',
)
ALERT_CLIP = 'aviso-percepcao-sonda'
HELP_FACT = 'pedido'
CALLER = 'A/npc/guia'
DECOY = 'A/npc/guia-falso'
BEAST = 'alfa'
FAR = [-7.5, 0, -7.5]
SCREENED = [3, 0, 0]
EXPOSED = [.4, 0, 3]


def load_ready(name):
    return copy.deepcopy(json.loads((ENGINE / f'blueprints/{name}.json').read_text(encoding='utf-8'))['graph'])


def test_species(spec_id='fera-teste'):
    """Espécie sintética própria para testes do domínio, sem nada da ocorrência."""
    return species_schema.validate(dict(
        formato=1,
        id=spec_id,
        nome='Fera',
        publicada='2026-12-26',
        base=dict(classe='corporeo', inteligencia=3, vinculo=dict(morre_junto=True)),
        corpo=dict(
            tipo='corpo',
            modelo=dict(recurso='', altura=1.2, raio=.3, escala=1., eixo_z_para_cima=False),
            vida=10.,
            partes=[
                part('cabeca', resistance=4., dependem=[needs('sentido', 'visao')]),
                part('pata', resistance=2., arranca=True),
                part('nucleo', resistance=3., letal=True),
            ],
            estagios=[],
            formas=[
                dict(id='normal', nome='Normal', partes=['cabeca', 'pata', 'nucleo']),
                dict(id='feroz', nome='Feroz', partes=['cabeca', 'pata', 'nucleo']),
            ],
            mutacoes=[
                dict(
                    id='virar-feroz',
                    nome='Virar feroz',
                    causa='alimentacao',
                    partes=[],
                    perdas=0,
                    segundos=0.,
                    quantidade=1.,
                    estado='',
                    consome='carne',
                    agente='',
                    transicao=.5,
                    retira=[],
                    acrescenta=[],
                    forma='feroz',
                    libera=[],
                ),
            ],
        ),
        movimento=dict(
            deslocamentos=dict(chao=dict(velocidade=2.2)),
            animacoes='',
            clipes={},
            passada=.5,
        ),
        mente=dict(
            sentidos=[
                sense('visao', reach=10., threshold=.02, angle=360., through=False),
                sense('audicao', reach=10., threshold=.02, angle=360., through=True),
            ],
            memoria=dict(guarda=['som', 'posicao', 'ameaca'], segundos=4.),
            rotina=[dict(acao='repousar', segundos=2.)],
            comportamentos=acts(('presenca', 'cacar'), ('som', 'investigar_som')),
        ),
        habilidades=[
            attack('garra', alcance=1.6, preparo=.2, duracao=.25, recuo=.25, recarga=1.2, dano=1.5, pd=2, arco=.25),
        ],
        mundo=dict(assinatura='marca', contramedidas=[]),
    ))


def make_scene(*, creatures=None, species=None, rules=None, objects=None, npcs=None, properties=None, bodies=4):
    entities = {}
    graphs = {}
    bindings = {}
    rules_meta = {}
    for oid, obj in (objects or {}).items():
        entities[oid] = dict(kind='asset', position=obj['position'], yaw=0, scale=1,
                             resource='caixa', solid=obj.get('solid', False), sound=0, name=obj.get('name', oid))
    for nid, npc in (npcs or {}).items():
        entities[nid] = dict(kind='npc', **npc)
    for rid, (g, refs) in (rules or {}).items():
        entities[rid] = dict(kind='regra', name=rid)
        graphs[rid] = g
        bindings[rid] = dict(graph=rid, refs=refs)
        rules_meta[rid] = dict(name=rid, auto=True)
    data = dict(
        root='A',
        removed=[],
        layers=[],
        lamps=[],
        names={'caixa': 0},
        doors=[],
        sound=dict(layers=[], bodies=[0] * bodies, floors=[0], panes=[]),
        devices=[],
        entities=entities,
        studio=dict(
            instances={oid: {} for oid in (objects or {})},
            graphs=graphs,
            bindings=bindings,
            npcs=npcs or {},
            rules=rules_meta,
            properties=properties or {},
        ),
    )
    if creatures:
        data['creatures'], data['species'] = creatures, species or {}
    return data


def action_rule(action_name, node_type, values, *, parameters=None, extra_nodes=None, extra_edges=()):
    nodes = {'pedida': ('acao.pedida', {'acao': action_name}), 'acao': (node_type, values)}
    if extra_nodes:
        nodes.update(extra_nodes)
    edges = ['pedida.saida acao.entrada', *extra_edges]
    return graph(nodes, *edges, parameters=parameters or {})


def npc(position):
    return dict(name='Guia', position=position, yaw=0, height=1.7, radius=.25, model='mara')


def creature(position):
    return dict(especie='fera-teste', posicao=position, direcao=0)


def subject(id):
    return f'criatura/livre/{id}'


def npc_sound(action, emitter, *, help_call=False):
    pin = 'de' if help_call else 'em'
    return action_rule(action, 'som.pedir_ajuda' if help_call else 'som.ruido',
                       {pin: 'emissor', 'intensidade': .9}, parameters={'emissor': 'alvo'}), {'emissor': emitter}


def creature_world(snapshot):
    return snapshot['mundo']['criaturas']


def saved_creature(snapshot, id):
    return next(entry['estado'] for entry in creature_world(snapshot)['habitat']['lista'] if entry['id'] == id)


def private_memory(snapshot):
    return snapshot['mundo'].get('inteligencia', {}).get('individuos', {})


class CriaturasBlueprintTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.probe = compile_probe(Path(cls.tmp.name) / 'probe_build', SOURCES,
                                  flags=('-iquote', ENGINE / 'src', '-Wl,--wrap=_Znwm', '-O1'))
        cls.spec = test_species()

    def run_plan(self, cena, steps, **extra):
        plan = dict(cena=cena, passos=[dict([s]) for s in steps], **extra)
        return subprocess.run([str(self.probe)], input=json.dumps(plan), capture_output=True, text=True, timeout=60)

    def play(self, cena, *steps, **extra):
        done = self.run_plan(cena, steps, **extra)
        self.assertEqual(done.returncode, 0, done.stderr)
        return json.loads(done.stdout)

    def save_path(self, name):
        return str(Path(self.tmp.name) / name)

    def observe(self, scene, *steps, **options):
        answers = self.play(scene, *((verb, argument) for _, verb, argument in steps), **options)
        self.assertEqual(len(answers), len(steps), steps)
        return {label: answer for (label, _, _), answer in zip(steps, answers) if label is not None}

    def near_point(self, actual, expected):
        self.assertLessEqual(math.dist(actual, expected), .04, f'ponto esperado={expected}; registrado={actual}')

    def observing_species(self, *, hearing_only=False):
        spec = copy.deepcopy(self.spec)
        spec['habilidades'] = []
        spec['mente']['comportamentos'] = acts(('sempre', 'rotina'))
        if hearing_only:
            spec['mente']['sentidos'] = [sense('audicao', reach=5., threshold=.02)]
            spec['corpo']['partes'][0]['dependem'] = []
        return spec

    def cognition_folder(self, name, *, facts, voices):
        root = Path(self.tmp.name) / name
        root.mkdir()
        (root / 'projeto.json').write_text(json.dumps({'nome': 'Sonda de criaturas', 'planta': 'casa.json'}), encoding='utf-8')
        rule = dict(acao='npc.falar', objetivo='rotina', prioridade=1, condicoes=[], efeitos=[], fatores={})
        profile = dict(tracos={}, conhecimento=[], objetivos={'rotina': 1}, regras={'rotina': rule})
        profiles = dict(formato=3, perfis={'escuta': profile}, individuos={
            subject(id): dict(perfil='escuta', ajuste={'conhecimento': [HELP_FACT]} if id in facts else {})
            for id in facts | voices
        })
        grants = dict(formato=3, fatos={subject(id): [HELP_FACT] for id in sorted(facts)},
                      vozes={subject(id): [CALLER] for id in sorted(voices)},
                      memoria={HELP_FACT: dict(sujeito=CALLER, validade=30, importancia=1, relatos=[])})
        with patch.dict(os.environ, {'UMBRA_PROJECT': str(root)}):
            profile_path, grant_path = intelligence_source.source_files()
            profile_path.parent.mkdir()
            profile_path.write_text(json.dumps(profiles), encoding='utf-8')
            grant_path.write_text(json.dumps(grants), encoding='utf-8')
            published = intelligence_compiler.compile_project()
        self.assertEqual(published['status'], 'published', published)
        return str(Path(published['arquivo']).parent), intelligence_compiler.behavior_revision(profile)

    def test_help_memory_requires_hearing_recognition_and_permission(self):
        caller_at = [-1, 0, -2]
        positions = {
            'ouve': [-2.4, 0, -2], 'sem-voz': [-1, 0, -.5], 'sem-fato': [-2, 0, -.5],
            'sem-perfil': [.1, 0, -2], 'fora': [7, 0, 7],
        }
        folder, revision = self.cognition_folder('escuta-privada', facts={'ouve', 'sem-voz', 'fora'},
                                                voices={'ouve', 'sem-fato', 'fora'})
        privacy = graph({
            'ev': ('criatura.percebeu', {'sentido': 'audicao'}),
            'igual': ('alvo.igual', {'b': 'emissor'}),
            'cond': ('fluxo.condicao', {}),
            'vazou': warn('fonte viva'),
            'pista': warn('pista anônima'),
        }, 'ev.saida cond.entrada', 'ev.ponto igual.a', 'igual.resultado cond.teste',
            'cond.verdadeiro vazou.entrada', 'cond.falso pista.entrada', parameters={'emissor': 'alvo'})
        scene = make_scene(creatures={id: creature(at) for id, at in positions.items()},
                           species={'fera-teste': self.observing_species(hearing_only=True)},
                           npcs={CALLER: npc(caller_at)}, rules={
                               'A/regra/ruido': npc_sound('ruido', CALLER),
                               'A/regra/ajuda': npc_sound('ajuda', CALLER, help_call=True),
                               'A/regra/privada': (privacy, {'emissor': CALLER}),
                           })

        def states(prefix):
            return ((f'{prefix}-{id}', 'estado', id) for id in positions)

        result = self.observe(
            scene, (None, 'quadros', 2), ('antes', 'partida', None), *states('antes'),
            ('ruido', 'pedir', 'ruido'), (None, 'quadros', 1), *states('ruido'),
            (None, 'quadros', 1), ('apos-ruido', 'partida', None), ('avisos-ruido', 'avisos', None),
            (None, 'limpar_avisos', None),
            ('ajuda', 'pedir', 'ajuda'), (None, 'quadros', 1), *states('ajuda'),
            (None, 'quadros', 1), ('apos-ajuda', 'partida', None), ('avisos-ajuda', 'avisos', None),
            ('falha', 'falha', None), cognicao=folder, acoes=['ruido', 'ajuda'],
            olho=[FAR[0], 1.6, FAR[2]],
        )
        self.assertEqual(result['falha'], '')
        self.assertIs(result['ruido'], True)
        self.assertIs(result['ajuda'], True)
        self.assertEqual(private_memory(result['antes']), {})
        self.assertEqual(private_memory(result['apos-ruido']), {})
        after = private_memory(result['apos-ajuda'])
        self.assertEqual(set(after), {subject('ouve')}, after)
        individual = after[subject('ouve')]
        self.assertEqual((individual['perfil'], individual['revisao'], individual['relacoes']), ('escuta', revision, {}))
        self.assertEqual(set(individual['lembrancas']), {HELP_FACT})
        memory = individual['lembrancas'][HELP_FACT]
        self.assertEqual((memory['cadeia'], memory['acredita']), ([subject('ouve')], True), memory)
        self.assertGreater(memory['observado'], 0, memory)
        self.assertEqual(memory['observado'], memory['aprendido'], memory)
        self.assertGreater(memory['confianca'], 0, memory)
        self.assertNotIn('fontes_percebidas', creature_world(result['apos-ajuda']))

        close = set(positions) - {'fora'}
        self.assertEqual(result['avisos-ruido'], ['pista anônima'] * len(close))
        self.assertEqual(result['avisos-ajuda'], ['pista anônima'] * len(close))
        for id in positions:
            with self.subTest(individuo=id):
                before = result[f'antes-{id}']
                self.assertEqual(before['perceptos'], [], before)
                for stage in ('ruido', 'ajuda'):
                    after = result[f'{stage}-{id}']
                    actual = after['perceptos']
                    if id in close:
                        self.assertEqual(len(actual), 1, f'{stage}: {after}')
                        seen = actual[0]
                        self.assertEqual((seen['sentido'], seen['identificada'], seen['ameaca']),
                                         ('audicao', False, False), f'{stage}: {after}')
                        self.near_point(seen['ponto'][::2], caller_at[::2])
                        if stage == 'ajuda':
                            self.near_point(seen['ponto'], [caller_at[0], 1, caller_at[2]])
                    else:
                        self.assertEqual(actual, [], f'{stage}: {after}')
                    # Lembrar o fato não concede uma conduta nem torna o emissor uma ameaça.
                    for field in ('fazendo', 'ordem', 'decisao_ponto', 'pes', 'vida', 'hospedeiro'):
                        self.assertEqual(after[field], before[field], f'{stage}, {field}: antes={before}; depois={after}')

    def test_identity_does_not_follow_a_slot(self):
        folder, _ = self.cognition_folder('identidade-reaberta', facts={BEAST}, voices={BEAST})
        decoy_at = [2.2, 0, 0]  # Atrás do pilar, ainda ao alcance do ouvido.
        report = graph({
            'ev': ('criatura.percebeu', {'sentido': 'visao'}),
            'report': ('som.tocar', {'som': ALERT_CLIP}),
        }, 'ev.saida report.entrada', 'ev.ponto report.em')
        scene = make_scene(creatures={BEAST: creature([.4, 0, 0])}, species={'fera-teste': self.observing_species()},
                           npcs={CALLER: npc(EXPOSED), DECOY: npc(decoy_at)}, bodies=5, rules={
                               'A/regra/viu': (report, {}),
                               'A/regra/guia': npc_sound('ajuda', CALLER, help_call=True),
                               'A/regra/homonimo': npc_sound('impostor', DECOY, help_call=True),
                           })
        plan = dict(cognicao=folder, acoes=['ajuda', 'impostor'], obstaculo=True, olho=[FAR[0], 1.6, FAR[2]])
        p0 = [EXPOSED[0], .85, EXPOSED[2]]
        reveal = [-2, 0, 2]
        p1 = [reveal[0], .85, reveal[2]]
        save = self.save_path('fontes-percebidas.save')
        first = self.observe(
            scene, ('ordem', 'ordem_npcs', None), (None, 'quadros', 2), ('toques', 'toques', None),
            ('ajuda', 'pedir', 'ajuda'), (None, 'quadros', 1),
            ('estado', 'estado', BEAST), ('partida', 'partida', None), ('salvo', 'salvar', save),
            ('falha', 'falha', None), **plan,
        )
        self.assertEqual(first['falha'], '')
        self.assertEqual(first['ordem'], [CALLER, DECOY])
        self.assertIs(first['ajuda'], True)
        self.assertEqual(first['salvo'], '')
        self.assertEqual(len(first['toques']), 1, first['toques'])
        self.near_point(first['toques'][0]['ponto'], p0)
        saved = json.loads(Path(save).read_text(encoding='utf-8'))
        memory = private_memory(first['partida'])
        self.assertEqual(set(memory), {subject(BEAST)}, memory)
        self.assertIn(HELP_FACT, memory[subject(BEAST)]['lembrancas'])
        sources = creature_world(saved)['fontes_percebidas']
        self.assertEqual(sources['formato'], 1)
        self.assertEqual(sources['fontes'], [f'npc/{CALLER}'], sources)
        self.assertEqual(set(sources['individuos']), {BEAST}, sources)
        original_sight = next(p for p in first['estado']['perceptos'] if p['sentido'] == 'visao')
        self.assertTrue(original_sight['identificada'], original_sight)

        # O mesmo guia sai da vista antes do primeiro quadro. Seu homônimo passa ao slot anterior.
        reopened = self.observe(
            scene, ('ordem', 'ordem_npcs', None), ('carga', 'carregar', save), ('restaurado', 'partida', None),
            ('ocultou', 'mostrar', [CALLER, False]), ('impostor', 'pedir', 'impostor'), (None, 'quadros', 1),
            ('oculto', 'estado', BEAST), ('toques-oculto', 'toques', None),
            ('partida-oculto', 'partida', None), (None, 'mover_npc', [CALLER, reveal]),
            ('reexpos', 'mostrar', [CALLER, True]), (None, 'quadros', 2),
            ('visivel', 'estado', BEAST), ('toques-visivel', 'toques', None),
            ('novo-ponto', 'partida', None), ('falha', 'falha', None), inverter_npcs=True, **plan,
        )
        self.assertEqual(reopened['ordem'], [DECOY, CALLER])
        self.assertEqual(reopened['carga'], '')
        self.assertEqual(reopened['ocultou'], '')
        self.assertIs(reopened['impostor'], True)
        self.assertEqual(reopened['reexpos'], '')
        self.assertEqual(reopened['falha'], '')
        self.assertEqual(reopened['toques-oculto'], [])
        self.assertEqual(reopened['toques-visivel'], [], 'a mesma fonte em outro slot não é outra percepção')
        self.assertEqual(creature_world(reopened['restaurado'])['fontes_percebidas'], sources)
        heard = reopened['oculto']['perceptos']
        self.assertEqual([(p['sentido'], p['identificada'], p['ameaca']) for p in heard],
                         [('audicao', False, False)], heard)
        self.near_point(heard[0]['ponto'], [decoy_at[0], 1, decoy_at[2]])
        sight = reopened['visivel']['perceptos']
        self.assertEqual([(p['sentido'], p['identificada'], p['ameaca']) for p in sight],
                         [('visao', True, False)], sight)
        self.assertNotEqual(sight[0]['presenca'], original_sight['presenca'])
        self.near_point(sight[0]['ponto'], p1)
        for state, point in (('oculto', p0), ('visivel', p1)):
            observed = reopened[state]
            records = [entry for entry in observed['memoria_perceptiva'] if entry['guarda'] != 'som']
            self.assertEqual([(m['guarda'], m['identificada']) for m in records], [('posicao', True)], observed)
            self.near_point(records[0]['ponto'], point)
            self.assertEqual((observed['ordem'], observed['vida']), ('nenhuma', first['estado']['vida']), observed)
        for step in ('restaurado', 'partida-oculto', 'novo-ponto'):
            self.assertEqual(private_memory(reopened[step]), memory, step)
            self.assertEqual(creature_world(reopened[step])['fontes_percebidas']['fontes'], [f'npc/{CALLER}'], step)

        legacy = copy.deepcopy(saved)
        del creature_world(legacy)['fontes_percebidas']
        del legacy['mundo']['inteligencia']
        legacy_path = self.save_path('fontes-legado.save')
        Path(legacy_path).write_text(json.dumps(legacy), encoding='utf-8')
        old = self.observe(
            scene, ('carga', 'carregar', legacy_path), ('ocultou', 'mostrar', [CALLER, False]),
            (None, 'quadros', 2), ('partida', 'partida', None), ('toques', 'toques', None),
            ('estado', 'estado', BEAST), inverter_npcs=True, **plan,
        )
        self.assertEqual(old['carga'], '')
        self.assertEqual(old['ocultou'], '')
        self.assertEqual(old['toques'], [])
        self.assertEqual(private_memory(old['partida']), {})
        self.assertNotIn('fontes_percebidas', creature_world(old['partida']))
        records = [m for m in old['estado']['memoria_perceptiva'] if m['guarda'] == 'posicao']
        self.assertEqual(len(records), 1, records)
        self.assertFalse(records[0]['identificada'], records)
        self.near_point(records[0]['ponto'], p0)

        for case, reason in (('nome-duplicado', 'ID de fonte repetido'), ('indice-fora', 'índice de fonte inválido'),
                             ('membro-desconhecido', 'indivíduo inválido')):
            with self.subTest(save=case):
                bad = copy.deepcopy(saved)
                table = creature_world(bad)['fontes_percebidas']
                refs = table['individuos'][BEAST]
                if case == 'nome-duplicado':
                    table['fontes'].append(table['fontes'][0])
                elif case == 'indice-fora':
                    refs[refs.index(0)] = len(table['fontes'])
                else:
                    table['individuos']['criatura-ausente'] = table['individuos'].pop(BEAST)
                bad_path = self.save_path(f'{case}.save')
                Path(bad_path).write_text(json.dumps(bad), encoding='utf-8')
                refused = self.observe(
                    scene, ('antes', 'partida', None), ('carga', 'carregar', bad_path),
                    ('depois', 'partida', None), ('recuperou', 'carregar', save),
                    ('recuperada', 'partida', None), inverter_npcs=True, **plan,
                )
                self.assertIn('Sessão salva recusada:', refused['carga'])
                self.assertIn(f'criaturas.fontes_percebidas: {reason}', refused['carga'])
                self.assertEqual(refused['antes'], refused['depois'], case)
                self.assertEqual(refused['recuperou'], '')
                self.assertEqual(private_memory(refused['recuperada']), memory)

    def test_zero_allocation_with_empty_beasts_domain(self):
        cena = make_scene(creatures={}, species={})
        res = self.play(cena, ('quadros', 2), ('quadros', 20))
        self.assertEqual(res[-1], 0)

    def test_perception_graph_legacy_migrates_and_preserves_effect(self):
        ready = load_ready('criatura-que-ataca')
        legacy = copy.deepcopy(ready)
        legacy['nodes'].append({'id': 'e_jogador', 'type': 'alvo.igual', 'values': {}, 'x': 292, 'y': 750})
        legacy['edges'].remove(['ev_percebeu.viu_jogador', 'cond_som.teste'])
        legacy['edges'].extend([['ev_percebeu.alvo', 'e_jogador.a'], ['jogador.jogador', 'e_jogador.b'],
                                ['e_jogador.resultado', 'cond_som.teste']])
        noise = action_rule('interact', 'som.ruido', {'intensidade': .9},
                            extra_nodes={'pessoa': ('jogador.quem', {})}, extra_edges=('pessoa.jogador acao.em',))
        rule_id = 'A/regra/alerta'

        def scene(candidate=None):
            rules = {'A/regra/ruido': (noise, {})}
            if candidate is not None:
                rules[rule_id] = (candidate, {})
            result = make_scene(creatures={BEAST: creature([.4, 0, 0])},
                                species={'fera-teste': self.observing_species()}, bodies=5, rules=rules)
            if candidate in (ready, legacy):
                result['studio']['bindings'][rule_id]['values'] = {'som_percebeu': ALERT_CLIP}
            return result

        live_only = graph({
            'ev': ('criatura.percebeu', {}),
            'host': ('criatura.hospedar', {'ligada': True}),
        }, 'ev.saida host.entrada', 'ev.criatura host.criatura', 'ev.alvo host.hospedeiro')
        shared = copy.deepcopy(legacy)
        shared['edges'].append(['ev_ataque.saida', 'cond_som.entrada'])
        plan = dict(acoes=['interact'], obstaculo=True, olho=[FAR[0], 1.6, FAR[2]])
        for candidate, wire in ((live_only, 'ev.alvo → host.hospedeiro'),
                                (shared, 'ev_percebeu.alvo → e_jogador.a')):
            invalid = scene(candidate)
            with self.subTest(fio=wire):
                with self.assertRaises(ValueError) as rejected:
                    blueprint.validate(invalid['studio'], invalid['entities'])
                self.assertIn(wire, str(rejected.exception))
                refused = self.run_plan(invalid, (('quadros', 1), ('toques', None)), **plan)
                self.assertNotEqual(refused.returncode, 0)
                self.assertIn(f'{wire}: o alvo percebido não é uma entidade viva', refused.stderr)
                self.assertEqual(refused.stdout, '', refused.stdout)

        setup = ((None, 'quadros', 2), (None, 'mover', SCREENED), (None, 'quadros', 10),
                 ('ruido', 'pedir', 'interact'), (None, 'quadros', 1))
        save = self.save_path('alerta-legado.save')
        effects = {}
        for version, candidate in ((1, legacy), (2, ready)):
            with self.subTest(versao=version):
                steps = [('salvo', 'salvar', save)] if version == 1 else []
                effects[version] = self.observe(
                    scene(candidate), *setup, (None, 'quadros', 2), ('oculto', 'toques', None),
                    (None, 'mover', EXPOSED), (None, 'quadros', 3), ('visivel', 'toques', None),
                    ('estado', 'estado', BEAST), ('partida', 'partida', None), ('falha', 'falha', None), *steps, **plan,
                )
                result = effects[version]
                self.assertIs(result['ruido'], True)
                self.assertEqual(result['falha'], '')
                self.assertEqual(result['oculto'], [])
                self.assertEqual(len(result['visivel']), 1, result['visivel'])
                alert = result['visivel'][0]
                self.assertEqual(alert['som'], ALERT_CLIP)
                self.assertAlmostEqual(alert['volume'], .6, places=5)
                feet = result['estado']['pes']
                self.near_point(alert['ponto'][::2], feet[::2])
                height = self.spec['corpo']['modelo']['altura']
                self.assertTrue(feet[1] < alert['ponto'][1] < feet[1] + height, alert)
        self.assertEqual(effects[1]['visivel'], effects[2]['visivel'])
        # `test_attack_audio_and_events` cobre `criatura.fez` por bote verdadeiro, sem fabricar percepções.
        self.assertEqual(effects[1]['salvo'], '')
        author = json.loads(Path(save).read_text(encoding='utf-8'))

        def impression(snapshot):
            return snapshot['blueprints']['objetos'][rule_id]['impressao']

        self.assertEqual(impression(author), library_blueprints.fingerprint(legacy))
        self.assertEqual(impression(author), impression(effects[1]['partida']))
        self.assertEqual(impression(effects[2]['partida']), library_blueprints.fingerprint(ready))
        restored = self.observe(
            scene(legacy), ('carga', 'carregar', save), (None, 'quadros', 3),
            ('toques', 'toques', None), ('partida', 'partida', None), ('falha', 'falha', None), **plan,
        )
        self.assertEqual(restored['carga'], '')
        self.assertEqual(restored['falha'], '')
        self.assertEqual(restored['toques'], [])
        self.assertEqual(impression(restored['partida']), impression(author))

        raw = self.observe(
            scene(), *setup, ('audicao', 'sinais_percepcao', None), (None, 'mover', EXPOSED),
            (None, 'quadros', 1), ('visao', 'sinais_percepcao', None),
            ('estado-visao', 'estado', BEAST), **plan,
        )
        for sense_id, visual in (('audicao', False), ('visao', True)):
            with self.subTest(sentido=sense_id):
                signals = [signal for signal in raw[sense_id] if signal['sentido'] == sense_id]
                self.assertEqual(len(signals), 1, raw[sense_id])
                signal = signals[0]
                self.assertIsInstance(signal['alvo'], list, signal)
                self.assertEqual(signal['alvo'], signal['ponto'], signal)
                self.assertIs(signal['viu_jogador'], visual, signal)
                self.near_point(signal['ponto'][::2], (EXPOSED if visual else SCREENED)[::2])

        delayed = graph({
            'ev': ('criatura.percebeu', {'sentido': 'visao'}),
            'cond': ('fluxo.condicao', {}),
            'wait': ('fluxo.esperar', {'segundos': .2}),
            'ir': ('criatura.ir', {'modo': 'investigar'}),
        }, 'ev.saida cond.entrada', 'ev.viu_jogador cond.teste', 'cond.verdadeiro wait.entrada',
            'wait.saida ir.entrada', 'ev.criatura ir.criatura', 'ev.ponto ir.para')
        held = self.observe(
            scene(delayed), (None, 'quadros', 2), (None, 'mover', EXPOSED), (None, 'quadros', 2),
            ('espera', 'estado', BEAST), (None, 'mover', SCREENED), (None, 'quadros', 2),
            ('oculto', 'estado', BEAST), (None, 'quadros', 14), ('ordem', 'estado', BEAST),
            ('partida', 'partida', None), ('falha', 'falha', None), **plan,
        )
        self.assertEqual(held['falha'], '')
        self.assertEqual(held['espera']['ordem'], 'nenhuma')
        self.assertFalse(any(p['sentido'] == 'visao' for p in held['oculto']['perceptos']), held['oculto'])
        self.assertEqual(held['ordem']['ordem'], 'investigar', held['ordem'])
        p0 = next(p['ponto'] for p in held['espera']['perceptos'] if p['sentido'] == 'visao')
        order = saved_creature(held['partida'], BEAST)['ordem']
        self.assertEqual(order['modo'], 'investigar')
        self.near_point(order['ponto'], p0)

    def test_attack_audio_and_events(self):
        seen_log = graph(
            {
                'ev_v': ('criatura.percebeu', {'sentido': 'visao'}),
                'avisar': ('tela.avisar', {'texto': 'viu', 'segundos': 2}),
                'ev_hit': ('criatura.fez', {'o_que': 'acertou'}),
                'av_hit': ('tela.avisar', {'texto': 'acertou', 'segundos': 2}),
                'ev_wall': ('criatura.fez', {'o_que': 'bateu na casa'}),
                'av_wall': ('tela.avisar', {'texto': 'bateu', 'segundos': 2}),
            },
            'ev_v.saida avisar.entrada',
            'ev_hit.saida av_hit.entrada',
            'ev_wall.saida av_wall.entrada',
        )
        ferir_pata = action_rule(
            'ferir', 'criatura.ferir',
            {'criatura': 'fera', 'dano': 2, 'agente': 'tiro', 'parte': 'pata'},
            parameters={'fera': 'alvo'},
        )
        cena = make_scene(
            creatures={'alfa': dict(especie='fera-teste', posicao=[0, 0, 3.0], direcao=180)},
            species={'fera-teste': self.spec},
            rules={
                'A/regra/obs': (seen_log, {}),
                'A/regra/ferir': (ferir_pata, {'fera': 'criatura/alfa'}),
            },
        )
        res = self.play(
            cena,
            ('olho', [0, 0, 0]),
            ('quadros', 180),
            ('passos_som', None),
            ('pedir', 'ferir'),
            ('quadros', 5),
            ('avisos', None),
            ('falha', None),
            acoes=['ferir'],
        )
        self.assertGreater(res[2], 0)
        notices = res[5]
        self.assertTrue(any(n == 'viu' for n in notices), notices)
        self.assertTrue(any(n == 'acertou' for n in notices), notices)
        self.assertEqual(res[6], '')

        # Teste separado: bote bloqueado pelo pilar central gera "bateu na casa".
        cena_wall = make_scene(
            creatures={'alfa': dict(especie='fera-teste', posicao=[2.4, 0, 0.0], direcao=-90)},
            species={'fera-teste': self.spec},
            rules={'A/regra/obs': (seen_log, {})},
            bodies=5,
        )
        res_wall = self.play(
            cena_wall,
            ('olho', [0.4, 0, 0.0]),
            ('quadros', 180),
            ('avisos', None),
            obstaculo=True,
        )
        self.assertTrue(any(n == 'bateu' for n in res_wall[2]), res_wall[2])

    def test_flee_blueprint_with_mid_flee_save_restore(self):
        escaped = graph(
            {'ev': ('evento.recebido', {'nome': 'escapou'}), 'av': ('tela.avisar', {'texto': 'escapou', 'segundos': 3})},
            'ev.saida av.entrada',
        )
        ferir_pata = action_rule(
            'ferir', 'criatura.ferir',
            {'criatura': 'fera', 'dano': 2, 'agente': 'tiro', 'parte': 'pata'},
            parameters={'fera': 'alvo'},
        )
        cena = make_scene(
            creatures={'alfa': dict(especie='fera-teste', posicao=[0, 0, 0], direcao=0)},
            species={'fera-teste': self.spec},
            objects={'A/instance/refugio': dict(position=[0, 0, 4.0], name='Refúgio')},
            properties={'A/instance/refugio': {'refugio': 1}},
            rules={
                'A/regra/foge': (load_ready('criatura-que-foge'), {'saida': 'A/instance/refugio'}),
                'A/regra/esc': (escaped, {}),
                'A/regra/ferir': (ferir_pata, {'fera': 'criatura/alfa'}),
            },
        )
        save = self.save_path('flee.save')
        r1 = self.play(
            cena,
            ('olho', [0, 0, -4]),
            ('pedir', 'ferir'),
            ('quadros', 10),
            ('estado', 'alfa'),
            ('salvar', save),
            acoes=['ferir'],
        )
        self.assertEqual(r1[3]['ordem'], 'fugir')
        r2 = self.play(
            cena,
            ('carregar', save),
            ('estado', 'alfa'),
            ('quadros', 240),
            ('estado', 'alfa'),
            ('avisos', None),
            ('falha', None),
            acoes=['ferir'],
        )
        self.assertEqual(r2[1]['ordem'], 'fugir')
        self.assertFalse(r2[3]['visivel'])
        self.assertIn('escapou', r2[4])
        self.assertEqual(r2[5], '')

    def test_buried_blueprint_save_and_deadline(self):
        soterrada = load_ready('criatura-soterrada')
        cena = make_scene(
            creatures={'alfa': dict(especie='fera-teste', posicao=[0, 0, 0], direcao=0)},
            species={'fera-teste': self.spec},
            rules={'A/regra/sot': (soterrada, {})},
        )
        cena['studio']['bindings']['A/regra/sot']['values'] = {'segundos': 1.0, 'raio': 4.0}
        save = self.save_path('buried.save')
        r1 = self.play(
            cena,
            ('emitir', {'nome': 'desabou', 'alvo': [0, 0, 0]}),
            ('quadros', 5),
            ('estado', 'alfa'),
            ('salvar', save),
        )
        self.assertFalse(r1[2]['visivel'])
        self.assertEqual(r1[2]['fazendo'], 'presa')
        r2 = self.play(
            cena,
            ('carregar', save),
            ('estado', 'alfa'),
            ('quadros', 90),
            ('estado', 'alfa'),
            ('avisos', None),
            ('falha', None),
        )
        self.assertFalse(r2[1]['visivel'])
        self.assertEqual(r2[1]['fazendo'], 'presa')
        self.assertTrue(r2[3]['visivel'])
        self.assertTrue(any('saiu dos escombros.' in a for a in r2[4]), r2[4])
        self.assertEqual(r2[5], '')

    def test_host_launch_expose_and_double_damage(self):
        npc_id = 'A/npc/guia'
        rules = {
            'A/regra/host': (action_rule(
                'hospedar', 'criatura.hospedar',
                {'criatura': 'fera', 'ligada': True, 'hospedeiro': 'pessoa'},
                parameters={'fera': 'alvo', 'pessoa': 'alvo'},
            ), {'fera': 'criatura/alfa', 'pessoa': npc_id}),
            'A/regra/unhost': (action_rule(
                'soltar', 'criatura.hospedar',
                {'criatura': 'fera', 'ligada': False},
                parameters={'fera': 'alvo'},
            ), {'fera': 'criatura/alfa'}),
            'A/regra/launch': (action_rule(
                'lancar', 'criatura.ir',
                {'criatura': 'fera', 'modo': 'lançar', 'para': 'pessoa'},
                parameters={'fera': 'alvo', 'pessoa': 'alvo'},
            ), {'fera': 'criatura/alfa', 'pessoa': npc_id}),
            'A/regra/expose': (action_rule(
                'expor', 'criatura.expor',
                {'criatura': 'fera', 'parte': 'nucleo', 'segundos': 3},
                parameters={'fera': 'alvo'},
            ), {'fera': 'criatura/alfa'}),
            'A/regra/hit': (action_rule(
                'ferir', 'criatura.ferir',
                {'criatura': 'fera', 'dano': 1.5, 'agente': 'tiro', 'parte': 'nucleo'},
                parameters={'fera': 'alvo'},
            ), {'fera': 'criatura/alfa'}),
        }
        cena = make_scene(
            creatures={'alfa': dict(especie='fera-teste', posicao=[0, 0, 0], direcao=0,
                                    adaptacoes=[dict(agente='tiro', fator=0.25)])},
            species={'fera-teste': self.spec},
            npcs={npc_id: dict(name='Guia', position=[1, 0, 1], yaw=0, height=1.7, radius=.25, model='')},
            rules=rules,
        )
        save_host = self.save_path('hosted.save')
        r1 = self.play(
            cena,
            ('pedir', 'hospedar'),
            ('estado', 'alfa'),
            ('mover_npc', [npc_id, [3, 0, 2]]),
            ('quadros', 3),
            ('estado', 'alfa'),
            ('salvar', save_host),
            acoes=['hospedar', 'soltar', 'lancar', 'expor', 'ferir'],
        )
        self.assertTrue(r1[1]['hospedada'])
        self.assertEqual(r1[1]['fazendo'], 'hospedada')
        self.assertFalse(r1[1]['visivel'])
        self.assertAlmostEqual(r1[4]['pes'][0], 3.0, delta=0.05)

        save_exp = self.save_path('exposed.save')
        r2 = self.play(
            cena,
            ('carregar', save_host),
            ('estado', 'alfa'),
            ('pedir', 'soltar'),
            ('pedir', 'lancar'),
            ('pedir', 'expor'),
            ('quadros', 3),
            ('estado', 'alfa'),
            ('salvar', save_exp),
            acoes=['hospedar', 'soltar', 'lancar', 'expor', 'ferir'],
        )
        self.assertTrue(r2[1]['hospedada'])
        self.assertEqual(r2[6]['ordem'], 'lançar')
        self.assertEqual(r2[6]['parte_exposta'], 'nucleo')

        # Recarrega com núcleo exposto: dano 1.5 com adaptação 0.25 ignora redução e dobra → 3.0 → letal!
        r3 = self.play(
            cena,
            ('carregar', save_exp),
            ('estado', 'alfa'),
            ('pedir', 'ferir'),
            ('estado', 'alfa'),
            ('falha', None),
            acoes=['hospedar', 'soltar', 'lancar', 'expor', 'ferir'],
        )
        self.assertEqual(r3[1]['parte_exposta'], 'nucleo')
        self.assertFalse(r3[3]['viva'])
        self.assertIn('nucleo', r3[3]['perdidas'])
        self.assertEqual(r3[4], '')

    def test_investigate_and_return_resume_autonomy(self):
        rules = {
            'A/regra/inv': (action_rule(
                'investigar', 'criatura.ir',
                {'criatura': 'fera', 'modo': 'investigar', 'para': 'ponto'},
                parameters={'fera': 'alvo', 'ponto': 'alvo'},
            ), {'fera': 'criatura/alfa', 'ponto': 'A/instance/marco'}),
            'A/regra/ret': (action_rule(
                'voltar', 'criatura.ir',
                {'criatura': 'fera', 'modo': 'voltar', 'para': 'ponto'},
                parameters={'fera': 'alvo', 'ponto': 'alvo'},
            ), {'fera': 'criatura/alfa', 'ponto': 'A/instance/origem'}),
        }
        cena = make_scene(
            creatures={'alfa': dict(especie='fera-teste', posicao=[0, 0, 0], direcao=0)},
            species={'fera-teste': self.spec},
            objects={
                'A/instance/marco': dict(position=[2.0, 0, 0], name='Marco'),
                'A/instance/origem': dict(position=[0, 0, 0], name='Origem'),
            },
            rules=rules,
        )
        save = self.save_path('investigate.save')
        r1 = self.play(
            cena,
            ('olho', [-6, 0, -6]),
            ('pedir', 'investigar'),
            ('quadros', 10),
            ('estado', 'alfa'),
            ('salvar', save),
            acoes=['investigar', 'voltar'],
        )
        self.assertEqual(r1[3]['ordem'], 'investigar')
        r2 = self.play(
            cena,
            ('carregar', save),
            ('quadros', 120),
            ('estado', 'alfa'),
            ('pedir', 'voltar'),
            ('estado', 'alfa'),
            ('quadros', 120),
            ('estado', 'alfa'),
            acoes=['investigar', 'voltar'],
        )
        self.assertEqual(r2[2]['ordem'], 'nenhuma')
        self.assertEqual(r2[4]['ordem'], 'voltar')
        self.assertEqual(r2[6]['ordem'], 'nenhuma')

    def test_mutation_goes_on_after_loading(self):
        cena = make_scene(
            creatures={'alfa': dict(especie='fera-teste', posicao=[0, 0, 3], direcao=180)},
            species={'fera-teste': self.spec},
            rules={
                'A/regra/muda': (graph({'fez': ('criatura.fez', {'o_que': 'mudou de forma'}),
                                        'avisar': ('tela.avisar', {'texto': 'mudou de forma.', 'segundos': 2})},
                                       'fez.saida avisar.entrada'), {}),
                'A/regra/feed': (action_rule(
                    'alimentar', 'criatura.alimentar',
                    {'criatura': 'fera', 'alimento': 'carne', 'quantidade': 1},
                    parameters={'fera': 'alvo'},
                ), {'fera': 'criatura/alfa'}),
            },
        )
        save = self.save_path('mutate.save')
        r1 = self.play(
            cena,
            ('olho', [0, 0, 0]),
            ('olhar', [0, 0, 1]),
            ('pedir', 'alimentar'),
            ('quadros', 10),
            ('estado', 'alfa'),
            ('salvar', save),
            acoes=['alimentar'],
        )
        self.assertGreaterEqual(r1[4]['mutacao'], 0)
        r2 = self.play(
            cena,
            ('carregar', save),
            ('quadros', 45),
            ('estado', 'alfa'),
            ('avisos', None),
            ('falha', None),
            acoes=['alimentar'],
        )
        self.assertEqual(r2[2]['forma'], 'feroz')
        self.assertTrue(any('mudou de forma.' in a for a in r2[3]), r2[3])
        self.assertEqual(r2[4], '')

    def test_death_blueprint_and_save_restore(self):
        done_ev = graph(
            {'ev': ('evento.recebido', {'nome': 'ameaca_eliminada'}), 'av': ('tela.avisar', {'texto': 'eliminada', 'segundos': 2})},
            'ev.saida av.entrada',
        )
        cena = make_scene(
            creatures={'alfa': dict(especie='fera-teste', posicao=[0, 0, 3], direcao=180)},
            species={'fera-teste': self.spec},
            rules={
                'A/regra/morre': (load_ready('criatura-que-morre'), {}),
                'A/regra/done': (done_ev, {}),
                'A/regra/kill': (action_rule(
                    'ferir', 'criatura.ferir',
                    {'criatura': 'fera', 'dano': 20, 'agente': 'tiro'},
                    parameters={'fera': 'alvo'},
                ), {'fera': 'criatura/alfa'}),
            },
        )
        save = self.save_path('dead.save')
        r1 = self.play(
            cena,
            ('pedir', 'ferir'),
            ('quadros', 3),
            ('estado', 'alfa'),
            ('avisos', None),
            ('salvar', save),
            acoes=['ferir'],
        )
        self.assertFalse(r1[2]['viva'])
        self.assertEqual(r1[2]['fazendo'], 'morta')
        self.assertTrue(any('morreu.' in a for a in r1[3]), r1[3])
        self.assertIn('eliminada', r1[3])
        r2 = self.play(cena, ('carregar', save), ('estado', 'alfa'), acoes=['ferir'])
        self.assertFalse(r2[1]['viva'])
        self.assertEqual(r2[1]['fazendo'], 'morta')

    def test_event_queue_eight_and_ninth_halts(self):
        g = graph(
            {
                'ev': ('criatura.fez', {'o_que': 'deixou rastro'}),
                'w': ('fluxo.esperar', {'segundos': 0.2}),
                'av': ('tela.avisar', {'texto': 'rastro', 'segundos': 1}),
            },
            'ev.saida w.entrada',
            'w.saida av.entrada',
        )
        cena = make_scene(
            creatures={'alfa': dict(especie='fera-teste', posicao=[0, 0, 3], direcao=180)},
            species={'fera-teste': self.spec},
            rules={'A/regra/q': (g, {})},
        )
        # 1 dispara imediato + 8 na fila = 9 sinais sem erro.
        steps = [('sinal_criatura', {'criatura': 'alfa', 'o_que': 'deixou rastro'}) for _ in range(9)]
        steps.extend([('quadros', 160), ('avisos', None), ('falha', None)])
        r_ok = self.play(cena, *steps)
        self.assertEqual(len(r_ok[-2]), 9)
        self.assertEqual(r_ok[-1], '')

        # 1 dispara imediato + 9 na fila = 10 sinais → para com "mais de 8 eventos esperando".
        steps_over = [('sinal_criatura', {'criatura': 'alfa', 'o_que': 'deixou rastro'}) for _ in range(10)]
        steps_over.extend([('quadros', 5), ('falha', None)])
        r_over = self.play(cena, *steps_over)
        self.assertIn('mais de 8 eventos esperando', r_over[-1])

    def test_corrupt_saves_are_rejected_without_mutating_state(self):
        cena = make_scene(
            creatures={'alfa': dict(especie='fera-teste', posicao=[0, 0, 0], direcao=0)},
            species={'fera-teste': self.spec},
            rules={},
        )
        base_save = self.save_path('valid.save')
        snap = self.play(cena, ('salvar', base_save), ('partida', None))[1]
        self.assertIn('criaturas', snap['mundo'])

        bad_cases = []
        c1 = copy.deepcopy(snap); c1['mundo']['criaturas'] = {}
        bad_cases.append(c1)
        c2 = copy.deepcopy(snap); c2['mundo']['criaturas']['habitat']['lista'][0]['id'] = 'fantasma'
        bad_cases.append(c2)
        c3 = copy.deepcopy(snap); c3['mundo']['criaturas']['habitat']['lista'][0]['estado']['ordem'] = {'modo': 'voar'}
        bad_cases.append(c3)
        c4 = copy.deepcopy(snap); c4['mundo']['criaturas']['habitat']['lista'][0]['estado']['parte_exposta'] = {'parte': 'asa', 'tempo': 1}
        bad_cases.append(c4)
        c5 = copy.deepcopy(snap); c5['mundo']['criaturas']['hospedeiros'] = {'inexistente': 'A/npc/x'}
        bad_cases.append(c5)

        for idx, bad in enumerate(bad_cases):
            bad_path = self.save_path(f'bad_{idx}.save')
            Path(bad_path).write_text(json.dumps(bad), encoding='utf-8')
            res = self.play(cena, ('estado', 'alfa'), ('carregar', bad_path), ('estado', 'alfa'))
            self.assertIn('Sessão salva recusada:', res[1], f'caso {idx}: {res[1]}')
            self.assertEqual(res[0], res[2], f'caso {idx} alterou o estado vivo')

    def test_loose_creature_is_an_alvo_in_any_house(self):
        # A criatura sem `casa` serve a um parâmetro alvo de qualquer residência; com `casa`, só à dela.
        entities = {'A/regra/r': dict(kind='regra', name='r')}

        def scene(parameter, ref, creatures=None):
            rule = action_rule('interact', 'criatura.prender', {'criatura': 'fera', 'segundos': 2},
                               parameters={'fera': parameter})
            return dict(graphs={'r': rule}, bindings={'A/regra/r': dict(graph='r', refs={'fera': ref})},
                        creatures=creatures or {'criatura-1': {}})

        blueprint.validate(scene('alvo', 'criatura/criatura-1'), entities)
        with self.assertRaisesRegex(ValueError, 'entidade desconhecida: criatura/outra'):
            blueprint.validate(scene('alvo', 'criatura/outra'), entities)
        with self.assertRaisesRegex(ValueError, 'entidade desconhecida: criatura/criatura-1'):
            blueprint.validate(scene('npc', 'criatura/criatura-1'), entities)
        with self.assertRaisesRegex(ValueError, 'escolha uma referência da mesma residência'):
            blueprint.validate(scene('alvo', 'criatura/criatura-1', {'criatura-1': dict(casa='B')}), entities)
        blueprint.validate(scene('alvo', 'criatura/criatura-1', {'criatura-1': dict(casa='A')}), entities)

    def test_clear_refusals_for_all_nine_nodes(self):
        # Validações de catálogo/grafo: criatura.fez e criatura.percebeu.
        for bad_graph, expected in (
            (graph({'e': ('criatura.fez', {'o_que': 'dancar'}), 'a': ('tela.avisar', {'texto': 'x', 'segundos': 1})}, 'e.saida a.entrada'), 'o_que'),
            (graph({'e': ('criatura.percebeu', {'sentido': 'sonar'}), 'a': ('tela.avisar', {'texto': 'x', 'segundos': 1})}, 'e.saida a.entrada'), 'sentido'),
        ):
            with self.assertRaises(ValueError) as ctx:
                blueprint.validate(dict(graphs={'g': bad_graph}, bindings={}), {})
            self.assertIn(expected, str(ctx.exception))

        # Cena sem domínio criaturas.
        no_beasts = make_scene(
            objects={'A/instance/caixa': dict(position=[0, 0, 0], name='Caixa')},
            rules={'A/regra/e': (action_rule(
                'usar', 'criatura.prender', {'criatura': 'x', 'segundos': 2}, parameters={'x': 'alvo'},
            ), {'x': 'A/instance/caixa'})},
        )
        r_nb = self.play(no_beasts, ('pedir', 'usar'), ('quadros', 1), ('falha', None), sem_beasts=True)
        self.assertIn('esta cena não tem criaturas', r_nb[2])

        # Recusas em tempo de execução para os 7 nós de consulta/ação.
        cases = [
            (graph({'pedida': ('acao.pedida', {'acao': 'interact'}),
                    'acao': ('criatura.estado', {'criatura': 'x'}),
                    'av': ('tela.avisar', {'texto': 'ok', 'segundos': 1})},
                   'pedida.saida av.entrada', 'acao.fazendo av.texto',
                   parameters={'x': 'alvo'}),
             {'x': 'A/instance/caixa'}, 'não é uma criatura'),
            (action_rule('interact', 'criatura.ferir', {'criatura': 'f', 'dano': 1, 'agente': 'tiro', 'parte': 'asa'},
                         parameters={'f': 'alvo'}),
             {'f': 'criatura/alfa'}, 'não tem a parte'),
            (action_rule('interact', 'criatura.ferir', {'criatura': 'f', 'dano': 1, 'agente': 'laser'},
                         parameters={'f': 'alvo'}),
             {'f': 'criatura/alfa'}, 'agente'),
            (action_rule('interact', 'criatura.prender', {'criatura': 'x', 'segundos': 2},
                         parameters={'x': 'alvo'}),
             {'x': 'A/instance/caixa'}, 'não é uma criatura'),
            (action_rule('interact', 'criatura.expor', {'criatura': 'f', 'parte': 'asa', 'segundos': 2},
                         parameters={'f': 'alvo'}),
             {'f': 'criatura/alfa'}, 'não tem a parte'),
            (action_rule('interact', 'criatura.expor', {'criatura': 'f', 'parte': '', 'segundos': 2},
                         parameters={'f': 'alvo'}),
             {'f': 'criatura/alfa'}, 'informe o nome da parte'),
            (action_rule('interact', 'criatura.ir', {'criatura': 'f', 'modo': 'voar', 'para': 'x'},
                         parameters={'f': 'alvo', 'x': 'alvo'}),
             {'f': 'criatura/alfa', 'x': 'A/instance/caixa'}, 'modo'),
            (action_rule('interact', 'criatura.hospedar', {'criatura': 'f', 'ligada': True},
                         parameters={'f': 'alvo'}),
             {'f': 'criatura/alfa'}, 'hospedeiro'),
            (action_rule('interact', 'criatura.hospedar', {'criatura': 'f', 'ligada': True, 'hospedeiro': 'x'},
                         parameters={'f': 'alvo', 'x': 'alvo'}),
             {'f': 'criatura/alfa', 'x': 'A/instance/caixa'}, 'pessoa da cena'),
            (action_rule('interact', 'criatura.alimentar', {'criatura': 'f', 'alimento': '', 'quantidade': 1},
                         parameters={'f': 'alvo'}),
             {'f': 'criatura/alfa'}, 'alimento'),
            (action_rule('interact', 'criatura.alimentar', {'criatura': 'x', 'alimento': 'carne', 'quantidade': 1},
                         parameters={'x': 'alvo'}),
             {'x': 'A/instance/caixa'}, 'não é uma criatura'),
        ]
        for idx, (g, refs, expected) in enumerate(cases):
            # Alguns casos são recusados já na validação do grafo/catálogo (ex.: agente/modo/faixa).
            try:
                blueprint.validate(dict(graphs={'g': g}, bindings={}), {})
            except ValueError as exc:
                self.assertIn(expected, str(exc), f'caso {idx}')
                continue
            cena = make_scene(
                creatures={'alfa': dict(especie='fera-teste', posicao=[0, 0, 0], direcao=0)},
                species={'fera-teste': self.spec},
                objects={'A/instance/caixa': dict(position=[2, 0, 0], name='Caixa')},
                rules={'A/regra/t': (g, refs)},
            )
            res = self.play(cena, ('pedir', 'interact'), ('quadros', 1), ('falha', None), acoes=['interact'])
            self.assertIn(expected, res[2], f'caso {idx}: {res[2]}')

    def test_studio_creatures_validation_and_change_flow(self):
        # Validação unitária de _validate_creatures.
        doc = editing.Document(project.PLAN, False)
        studio._validate_creatures(doc, {
            'criatura-1': dict(especie='fera-teste', posicao=[1, 0, 2], direcao=90),
        })
        with self.assertRaises(ValueError):
            studio._validate_creatures(doc, {'BAD ID': dict(especie='fera-teste', posicao=[0, 0, 0], direcao=0)})
        with self.assertRaises(ValueError):
            studio._validate_creatures(doc, {'c-1': dict(especie='fera-teste', posicao=[0, 0], direcao=0)})
        with self.assertRaises(ValueError):
            studio._validate_creatures(doc, {'c-1': dict(especie='fera-teste', posicao=[0, 0, 0], direcao=0, extra=1)})
        with self.assertRaisesRegex(ValueError, 'casa jogável não encontrada: Z'):
            studio._validate_creatures(doc, {'c-1': dict(especie='fera-teste', posicao=[0, 0, 0], direcao=0, casa='Z')})
        self.assertIn('creatures', change.STUDIO_SECTIONS)
        self.assertIn('creatures', change.SHOW_SECTIONS)
        self.assertIn('creatures', change._catalog()['sections']['studio']['sections'])
        for name in ('criatura-que-ataca', 'criatura-que-foge', 'criatura-soterrada', 'criatura-que-morre', 'criatura-que-muda'):
            self.assertEqual(library_blueprints.load(name)['id'], name)


if __name__ == '__main__':
    unittest.main()
