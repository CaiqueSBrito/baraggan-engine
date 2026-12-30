"""Provas do domínio de criaturas (nodes/criaturas.* + domains/criaturas.* + blueprints prontos + autoria studio.creatures).

Compila `criaturas_probe.cpp` com `test_creature.compile_probe` usando a build existente e testa
uma espécie sintética própria (sem depender da VIG-001).
"""
import copy
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import blueprint
import change
import editing
import library_blueprints
import project
import species_schema
import studio
from test_blueprint_machine import graph
from test_creature import ENGINE, acts, attack, compile_probe, needs, part, sense
import test_targets

SOURCES = tuple('src/blueprint/nodes/energia.cpp' if s == 'tests/native/blueprint_probe_park.cpp' else s
                for s in test_targets.SOURCES if s != 'tests/native/targets_probe.cpp') + (
    'src/actors/creature.cpp',
    'src/actors/creature_species.cpp',
    'src/actors/habitat.cpp',
    'src/blueprint/domains/criaturas.cpp',
    'tests/native/criaturas_probe.cpp',
)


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


class CriaturasBlueprintTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.probe = compile_probe(Path(cls.tmp.name) / 'probe_build', SOURCES, ('-iquote', ENGINE / 'src'))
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

    def test_zero_allocation_with_empty_beasts_domain(self):
        cena = make_scene(creatures={}, species={})
        res = self.play(cena, ('quadros', 2), ('quadros', 20))
        self.assertEqual(res[-1], 0)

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
