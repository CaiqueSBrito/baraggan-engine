"""Save do personagem (`caso.jogador`) no Case de verdade (src/case/case_save.cpp), no banco de prova `case_probe.cpp`.
Rodar: `python3 -m unittest test_case_save`. Compila com a build existente (ver test_ragdoll.compile_probe).
Cada teste grava e carrega numa pasta temporária (VIGILIA_PASTA_SALVA), nunca na do jogador. Sala sintética;
som, GPU, escombros e Incident são dublês de ligação. A física do veículo e das quedas usa o Jolt.
"""
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import project
from test_blueprint_machine import graph
from test_ragdoll import ENGINE, RAGDOLL_SOURCES, compile_probe
from test_criaturas_blueprint import make_scene, test_species as synthetic_species

FERA = 'criatura/fera'
ELENCO = 'criatura/fera-teste'
MARA = 'A/npc/mara'
SOLTO = 'A/npc/solto'


def creature_fixture(manifesto, steps):
    """A ficha vive só no banco de prova. Uma segunda criatura fica na cena, fora do manifesto."""
    species = synthetic_species()
    species['mente']['sentidos'][0]['alcance'] = 6.
    member = dict(id='fera', especie=species['id'], posicao=[0, 0, 0], direcao=0)
    read = lambda name: json.loads((ENGINE / 'blueprints' / f'{name}.json').read_text(encoding='utf-8'))
    config = read('conjuntos')['ocorrencia']['valores']
    names = ('criatura-que-ataca', 'criatura-que-morre', 'criatura-que-muda', 'criatura-soterrada',
             'ferimento-de-pessoa', 'saude-do-jogador', 'armadilha', 'camera-de-vigilancia', 'sensor-de-movimento')
    readies = {name: read(name) for name in names}
    rules = {f'A/regra/{name}': (one['graph'], {}) for name, one in readies.items()}
    for name, ruleset in rules.items():
        for key, value in config.get(name.rsplit('/', 1)[-1], {}).items():
            ruleset[0]['variables'][key]['valor'] = value
    cast = graph({
        'ev': ('evento.recebido', {'nome': 'ler_elenco'}),
        'estado': ('criatura.estado', {'criatura': 'bicho'}),
        'aparece': ('valor.e', {}),
        'se': ('fluxo.condicao', {}),
        'prender': ('criatura.prender', {'criatura': 'bicho', 'segundos': 10}),
        'aviso': ('tela.avisar', {'texto': 'O comando passou pelo elenco.', 'segundos': 4}),
    }, 'ev.saida se.entrada', 'estado.viva aparece.a', 'estado.visivel aparece.b', 'aparece.resultado se.teste',
       'se.verdadeiro prender.entrada', 'prender.saida aviso.entrada', parameters={'bicho': 'alvo'})
    rules['A/regra/elenco'] = (cast, {'bicho': ELENCO})
    if manifesto:
        command = graph({
            'order': ('evento.recebido', {'nome': 'marcar_ficha'}),
            'hold': ('criatura.prender', {'criatura': 'bicho', 'segundos': .25}),
            'kill': ('evento.recebido', {'nome': 'abater_ficha'}),
            'harm': ('criatura.ferir', {'criatura': 'bicho', 'agente': 'tiro', 'dano': 20}),
            'death': ('evento.recebido', {'nome': 'ameaca_eliminada'}),
            'result': ('partida.encerrar', {'resultado': 'sucesso'}),
        }, 'order.saida hold.entrada', 'kill.saida harm.entrada', 'death.saida result.entrada',
           parameters={'bicho': 'alvo'})
        rules['A/regra/ficha'] = (command, {'bicho': FERA})

    def npc(name, pos):
        return dict(name=name, position=pos, height=1.7, radius=.25, yaw=180, model='mara')

    cena = make_scene(creatures={'livre': member | {'id': 'livre'}}, species={species['id']: species},
                      npcs={MARA: npc('Mara', [18, 0, 36]), SOLTO: npc('Solto', [0, 0, 4])}, rules=rules)
    cena['studio']['items'] = {key: item for one in readies.values() for key, item in one['dados'].get('items', {}).items()}
    return dict(especie=species, manifesto=manifesto, individuo=member, cena=cena, passos=steps)

# Fora do banco de prova: entrada, telas e GPU (main, menu, title, renderer, camera, gamepad, audio), Incident e Demolition
# dublês, escombros, o contador de alocações (profile, que define o mesmo wrap de new), o editor e
# a entrada independente do validador de animação (state_check).
NATIVE = project.ROOT / 'nativo'
LEFT_OUT = {'main.cpp', 'module.cpp', 'menu.cpp', 'windows_game.cpp', 'title.cpp', 'camera.cpp', 'gamepad.cpp', 'renderer.cpp',
            'audio.cpp', 'incident.cpp', 'demolition.cpp', 'rubble.cpp', 'profile.cpp', 'state_check.cpp'}
PHYSICS = ('src/physics/vehicle.cpp', *RAGDOLL_SOURCES)
SOURCES = ('tests/native/case_probe.cpp',
           *(str(p) for p in sorted(NATIVE.glob('*.cpp')) if p.name != 'modulo.cpp'),
           *(p.relative_to(ENGINE).as_posix() for p in sorted((ENGINE / 'src').rglob('*.cpp'))
             if p.name not in LEFT_OUT and not p.is_relative_to(ENGINE / 'src/editor')),
           *(f'build/_deps/imgui-src/{name}.cpp' for name in ('imgui', 'imgui_draw', 'imgui_tables', 'imgui_widgets', 'misc/cpp/imgui_stdlib')))
FLAGS = ('-I', ENGINE / 'build', '-I', ENGINE / 'build/_deps/jolt-src', '-iquote', ENGINE / 'src', '-iquote', NATIVE,
         '-Wl,--wrap=_Znwm', '-O1')


class CaseSave(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = TemporaryDirectory()
        cls.probe = compile_probe(Path(cls.tmp.name) / 'case', SOURCES, PHYSICS, FLAGS)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def setUp(self):
        self.saves = TemporaryDirectory()
        self.addCleanup(self.saves.cleanup)

    def run_probe(self, *args):
        env = {**os.environ, 'VIGILIA_PASTA_SALVA': self.saves.name}
        done = subprocess.run([str(self.probe), *args], env=env, capture_output=True, text=True, timeout=60)
        self.assertEqual(done.returncode, 0, done.stderr)
        return json.loads(done.stdout)

    def save_file(self):
        found = list(Path(self.saves.name).glob('case-*.json'))
        self.assertEqual(len(found), 1)
        return found[0]

    def assertPosition(self, actual, expected):
        for got, want in zip(actual, expected):
            self.assertAlmostEqual(got, want, places=3)

    def creatures(self, *steps, manifesto=True):
        fixture = Path(self.saves.name) / 'ficha.json'
        fixture.write_text(json.dumps(creature_fixture(manifesto, steps)), encoding='utf-8')
        return self.run_probe('criaturas', 'bane', f'ficha={fixture}')['roteiro']

    def travel(self, step, **options):
        from test_driving import PROFILE
        path = Path(self.saves.name) / 'viagem-prova.json'
        path.write_text(json.dumps(dict(perfil=PROFILE, passo=step, **options)))
        return self.run_probe('viagem', 'bane', f'ficha={path}')

    def test_viagem_preserva_banco_e_nao_repete_estacionamento(self):
        self.travel('aceitar')
        start = self.travel('iniciar')
        self.assertEqual(start['recusa'], '')
        self.assertTrue(start['embarcado'])
        self.assertEqual(start['chegada']['assento'], 'motorista')
        self.assertPosition(start['chegada']['posicao'], [8, 0, 12])
        free = self.travel('suspender', descer=True, passageiro=True)
        self.assertTrue(free['embarcado'])
        self.assertEqual(free['chegada'], start['partida'])
        self.assertEqual(free['partida']['assento'], 'passageiro')
        for step in ('retomar', 'reabrir'):
            with self.subTest(step=step):
                restored = self.travel(step, descer=step == 'reabrir')
                self.assertTrue(restored['embarcado'])
                self.assertEqual(restored['chegada'], free['partida'])
        foot = self.travel('suspender')
        self.assertFalse(foot['embarcado'])
        self.assertNotIn('assento', foot['chegada'])
        self.assertPosition(foot['pes'], [5, 5])
        self.assertEqual(self.travel('retomar')['chegada'], foot['partida'])

    def test_viagem_recusada_mantem_veiculo_e_contrato(self):
        self.travel('aceitar', embarcado=True)
        path = Path(self.saves.name) / 'viagem.json'
        original = path.read_bytes()
        for options in ({'cabine': False}, {'altura': 8}):
            with self.subTest(options=options):
                self.assertTrue(self.travel('iniciar', **options)['recusa'])
                self.assertEqual(path.read_bytes(), original)
        self.assertEqual(self.travel('iniciar')['chegada']['assento'], 'motorista')

    def test_veiculo_reabre_sem_repetir_eventos_e_recusa_rotacao_nula(self):
        from test_driving import PROFILE
        path = Path(self.saves.name) / 'perfil.json'
        path.write_text(json.dumps(PROFILE))
        result = self.run_probe('veiculo', 'bane', f'ficha={path}')
        self.assertTrue(result['longe'])
        for action in ('embarque', 'motor', 'salvar', 'saida', 'carregar'):
            self.assertEqual(result[action], '', action)
        self.assertGreater(result['em_movimento'], 1)
        self.assertTrue(result['recusa'])
        self.assertTrue(result['vaga_invalida'])
        self.assertTrue(result['sem_deslocamento'])
        self.assertEqual(result['eventos'], ['embarcou', 'pátio'])
        before, after = result['antes'], result['depois']
        self.assertEqual(after['assento'], 'motorista')
        self.assertLess(result['erro_olhar'], 1e-5)
        self.assertTrue(after['motor'] and after['farois'])
        self.assertGreater(after['posicao'][0], 1)
        self.assertPosition(before['posicao'], after['posicao'])
        self.assertEqual(result['repetidos'], [])
        self.assertTrue(result['identidade'])
        self.assertFalse(result['farois_troca'])
        self.assertTrue(result['adulterado'])
        self.assertFalse(result['farois'])
        self.assertEqual(result['legado'], '')
        self.assertEqual(result['partida'], '')
        self.assertGreater(result['velocidade_legado'], 1)
        self.assertTrue(result['atualizado']['motor'])
        for state in (before, after, result['atualizado']):
            self.assertNotIn('combustivel', state)
            self.assertNotIn('gasto', state)

    def test_elenco_humano_sem_ameaca_nao_adquire_conhecimento(self):
        contact, witness = 'A/npc/lia', 'A/npc/nilo'
        greeting = 'Saudação de prova'
        invalid_notice = 'A ação recusada prosseguiu.'
        greet = graph({
            'request': ('acao.pedida', {'acao': 'interact'}),
            'person': ('pessoa.estado', {'pessoa': 'person'}),
            'check': ('fluxo.condicao', {}),
            'notice': ('tela.avisar', {'texto': greeting, 'segundos': 4}),
        }, 'request.saida check.entrada', 'person.viva check.teste', 'check.verdadeiro notice.entrada',
           parameters={'person': 'alvo'})
        harm = graph({
            'request': ('acao.pedida', {'acao': 'watch'}),
            'harm': ('criatura.ferir', {'criatura': 'person', 'agente': 'tiro', 'dano': 1}),
            'notice': ('tela.avisar', {'texto': invalid_notice, 'segundos': 4}),
        }, 'request.saida harm.entrada', 'harm.saida notice.entrada', parameters={'person': 'alvo'})
        scene = make_scene(
            npcs={
                contact: dict(name='Lia', position=[5, 0, 7], height=1.7, radius=.25, yaw=180, model='mara'),
                witness: dict(name='Nilo', position=[7, 0, 7], height=1.7, radius=.25, yaw=180, model='mara'),
            },
            rules={'A/regra/saudacao': (greet, {'person': contact}),
                   'A/regra/ameaca-invalida': (harm, {'person': contact})},
        )
        fixture = Path(self.saves.name) / 'elenco-humano.json'

        def play(*steps):
            fixture.write_text(json.dumps(dict(sem_ameaca=True, cena=scene, passos=steps)), encoding='utf-8')
            return self.run_probe('criaturas', 'bane', f'ficha={fixture}')['roteiro']

        before, greeted, saved, refused = play(
            ('estado', 0), ('acao', 'interact'), ('estado', 0), ('salvar', 0), ('acao', 'watch'), ('estado', 0),
        )
        self.assertEqual(before['pessoas'].keys(), {contact, witness})
        for person in before['pessoas'].values():
            self.assertEqual((person['estado'], person['causa']), ('saudavel', ''))
        self.assertEqual(before['alvos'], {})
        self.assertGreater(before['vida_jogador'], 0)
        self.assertEqual(before['feridas_jogador'], 0)
        self.assertEqual(before['amostras'], [])
        self.assertEqual(before['desfecho'], '')
        self.assertEqual(before['falha'], '')
        self.assertEqual(greeted['aviso'], greeting)
        self.assertEqual(greeted['falha'], '')
        self.assertIn('criatura.ferir: o alvo não é uma criatura', refused['falha'])
        self.assertNotEqual(refused['aviso'], invalid_notice)
        self.assertEqual(saved, '')
        document = json.loads(self.save_file().read_text(encoding='utf-8'))
        self.assertNotIn('individuos', document.get('mundo', {}).get('inteligencia', {}))

        # Outro processo abre a mesma ocorrência antes de carregar o arquivo.
        loaded, restored, greeted_again = play(('carregar', 0), ('estado', 0), ('acao', 'interact'), ('estado', 0))
        self.assertEqual(loaded, '')
        self.assertNotEqual(restored['aviso'], greeting)
        self.assertEqual(restored['falha'], '')
        self.assertEqual(greeted_again['aviso'], greeting)
        self.assertEqual(greeted_again['falha'], '')
        for step, state in (('saudacao', greeted), ('recusa', refused),
                            ('carga', restored), ('nova saudacao', greeted_again)):
            with self.subTest(passo=step):
                for key in ('pessoas', 'alvos', 'vida_jogador', 'feridas_jogador', 'amostras', 'desfecho'):
                    self.assertEqual(state[key], before[key], key)

    def test_criaturas_da_ocorrencia_e_elenco_nao_compartilham_ficha(self):
        for manifesto in (False, True):
            with self.subTest(manifesto=manifesto):
                before, errors, after = self.creatures(('estado', 0), ('invalidos', 0),
                                                       ('evento', ['ler_elenco']), ('estado', 0), manifesto=manifesto)
                self.assertTrue(all('o alvo não é uma criatura' in error for error in errors))
                self.assertEqual(before['alvos'].keys(), {ELENCO, FERA} if manifesto else {ELENCO})
                self.assertEqual(before['alvos'][ELENCO], after['alvos'][ELENCO])
                self.assertEqual(after['alvos'][ELENCO]['indice'], int(manifesto))
                self.assertEqual(after['aviso'], 'O comando passou pelo elenco.')
                self.assertEqual(after['falha'], '')

    def test_criatura_persegue_e_fere_sem_repetir_o_contato(self):
        _, ignore, tracked, free, cast_hit, cast, player_hit, player = self.creatures(
            ('estado', 0), ('evento', ['golpe_na_pessoa', SOLTO, -1]), ('estado', 0),
            ('ate_contato', SOLTO), ('estado', 0),
            ('mover', [SOLTO, [-15, 0, 28]]), ('mover', [MARA, [0, 0, 6]]),
            ('ate_contato', MARA), ('estado', 0),
            ('mover', [MARA, [16, 0, 20]]), ('mover', ['jogador', [0, 0, 8]]),
            ('ate_contato', 'player'), ('estado', 0),
        )
        self.assertEqual(ignore['pessoas'][SOLTO]['estado'], 'saudavel')
        for trace in (tracked, cast_hit, player_hit):
            self.assertTrue(trace['contato'], trace)
            self.assertGreater(trace['percurso'], .4)
        self.assertEqual(free['pessoas'][SOLTO]['estado'], 'ferida')
        self.assertEqual(cast['pessoas'][MARA]['estado'], 'ferida')
        self.assertEqual(cast['pessoas'][MARA]['causa'], 'criatura')
        self.assertEqual(free['vida_jogador'], cast['vida_jogador'])
        self.assertLess(player['vida_jogador'], cast['vida_jogador'])
        self.assertEqual(player['feridas_jogador'], 1)
        self.assertEqual(player['falha'], '')

    def test_pular_data_nao_avanca_o_habitat(self):
        before, after = self.creatures(('evento', ['marcar_ficha']), ('estado', 0), ('pulo', 86400), ('estado', 0))
        self.assertEqual(after['alvos'][FERA], before['alvos'][FERA])

    def test_ficha_recebe_tiro_e_armadilha_e_volta_caida(self):
        held, trapped, shot, dead, saved, loaded, restored = self.creatures(
            ('evento', ['marcar_ficha']), ('estado', 0), ('quadros', 20),
            ('aparelho', 'camera'), ('aparelho', 'sensor'), ('aparelho', 'armadilha'),
            ('quadros', 8), ('estado', 0),
            ('tiro', 9), ('estado', 0), ('evento', ['abater_ficha']),
            ('caido', [2, 0, 3]), ('estado', 0), ('salvar', 0),
            ('caido', [4, 0, 3]), ('carregar', 0), ('estado', 0),
        )
        self.assertEqual(held['alvos'][FERA]['fazendo'], 'presa')
        self.assertEqual(trapped['alvos'][FERA]['fazendo'], 'presa')
        self.assertEqual({tuple(sample) for sample in trapped['amostras']}, {(0, 5), (1, 5), (2, 5)})
        self.assertAlmostEqual(shot['alvos'][FERA]['vida'], 9.)
        self.assertAlmostEqual(shot['parte_ferida'], 1.)
        self.assertFalse(dead['alvos'][FERA]['viva'])
        self.assertEqual(dead['desfecho'], '')
        self.assertEqual((saved, loaded), ('', ''))
        self.assertEqual(restored['caidos']['fera'], [2, 0, 3])
        self.assertEqual(restored['alvos'], dead['alvos'])
        self.assertEqual(restored['falha'], '')

    def test_legado_de_criaturas_com_e_sem_habitat(self):
        for manifesto in (True, False):
            with self.subTest(manifesto=manifesto):
                start, saved = self.creatures(('estado', 0), ('salvar', 0), manifesto=manifesto)
                self.assertEqual(saved, '')
                path = self.save_file()
                document = json.loads(path.read_text(encoding='utf-8'))
                old = dict(rombos=[dict(impacto=0, pd=2, centimetros=51)])
                document['caso']['impactos'] = [[1, 1, 1]]
                document['escombros'] = dict(gerados=0, tempo_residual=0, fragmentos=[])
                if manifesto:
                    old['estado'] = document['mundo'].pop('criaturas')['habitat']
                    old['hospedeiros'] = {'fera': SOLTO}
                document['criaturas'] = old
                for wound, condition in ((.4, 'ferida'), (1., 'morta')):
                    with self.subTest(ferida=wound):
                        old['feridos'] = [dict(id=SOLTO, ferida=wound, dor=.3, tempo=7, pes=[3, 0, 7], direcao=1.25)]
                        path.write_text(json.dumps(document), encoding='utf-8')
                        loaded, state = self.creatures(('carregar', 0), ('estado', 0), manifesto=manifesto)
                        self.assertEqual(loaded, '')
                        self.assertEqual(state['pessoas'][SOLTO]['estado'], condition)
                        self.assertEqual(state['pessoas'][SOLTO]['causa'], 'criatura')
                        if condition == 'morta':
                            self.assertEqual(state['pessoas'][SOLTO]['pes'], [3, 0, 7])
                        self.assertEqual(state['rombos'], [[2, 51, True]])
                        self.assertEqual(state['alvos'], start['alvos'])
                        if manifesto:
                            self.assertEqual(state['hospedeiro'], SOLTO)
                document['mundo'].setdefault('pessoas', {}).setdefault('gente', {})[SOLTO] = {
                    'estado': 'ferida', 'causa': 'tiro', 'corpo': 'solto',
                    'desde': 0, 'lugar': [0, 0, 4], 'giro': 0, 'de_pe': [0, 0, 4],
                }
                path.write_text(json.dumps(document), encoding='utf-8')
                loaded, state = self.creatures(('carregar', 0), ('estado', 0), manifesto=manifesto)
                self.assertEqual(loaded, '')
                self.assertEqual(state['pessoas'][SOLTO]['causa'], 'tiro')
                self.assertEqual(state['pessoas'][SOLTO]['estado'], 'ferida')
                path.unlink()

    def test_habitat_invalido_nao_altera_a_partida(self):
        self.assertEqual(self.creatures(('salvar', 0)), [''])
        path = self.save_file()
        document = json.loads(path.read_text(encoding='utf-8'))
        wild = document['mundo']['criaturas']['habitat']
        wild['lista'][0]['id'] = 'nao-existe'
        path.write_text(json.dumps(document), encoding='utf-8')
        before, refused, after = self.creatures(('evento', ['abater_ficha']), ('estado', 0),
                                                ('carregar', 0), ('estado', 0))
        self.assertIn('A partida atual foi mantida.', refused)
        self.assertEqual(before, after)
        self.assertFalse(after['alvos'][FERA]['viva'])

    def test_carrega_o_personagem_salvo(self):
        self.assertEqual(self.run_probe('salvar', 'ana')['feedback'], '')
        loaded = self.run_probe('carregar', 'bane')
        self.assertEqual(loaded['feedback'], '')
        self.assertEqual(loaded['caso_jogador'], 'ana')
        self.assertEqual(loaded['jogador'], 'ana')
        ana = self.run_probe('novo', 'ana')['inventario']
        bane = self.run_probe('novo', 'bane')['inventario']
        # Sem essa diferença, a carga de Bane passaria por carga de Ana.
        self.assertNotEqual(ana, bane)
        self.assertEqual(loaded['inventario'], ana)
        self.assertPosition(loaded['posicao_depois'], [5, 5])

    def test_save_sem_jogador_abre_com_bane(self):
        self.run_probe('salvar', 'ana')
        path = self.save_file()
        document = json.loads(path.read_text(encoding='utf-8'))
        del document['caso']['jogador']
        path.write_text(json.dumps(document), encoding='utf-8')
        loaded = self.run_probe('carregar', 'bane')
        self.assertEqual(loaded['feedback'], '')
        self.assertEqual(loaded['caso_jogador'], 'bane')
        self.assertEqual(loaded['jogador'], 'bane')

    def test_id_que_nao_existe_no_lugar_e_recusado(self):
        self.run_probe('salvar', 'ana')
        loaded = self.run_probe('carregar', 'bane', 'sem-ana')
        self.assertIn('"ana" não existe neste lugar', loaded['feedback'])
        self.assertIn('A partida atual foi mantida.', loaded['feedback'])
        self.assertEqual(loaded['caso_jogador'], 'bane')
        self.assertEqual(loaded['jogador'], 'bane')
        self.assertEqual(loaded['inventario'], loaded['inventario_antes'])
        self.assertEqual(loaded['posicao_depois'], loaded['posicao_antes'])

    def test_arquivo_incompleto_nao_muda_a_partida(self):
        self.run_probe('salvar', 'ana')
        path = self.save_file()
        document = json.loads(path.read_text(encoding='utf-8'))
        whole = {part: {name: value for name, value in document.items() if name != part} for part in ('caderno', 'tutorial', 'clinica')}
        for name, broken in {**whole, 'caderno ilegível': document | {'caderno': {'hipotese': 3}}}.items():
            with self.subTest(name):
                path.write_text(json.dumps(broken), encoding='utf-8')
                loaded = self.run_probe('carregar', 'bane')
                self.assertEqual(loaded['feedback'], 'Sessão salva inválida. A partida atual foi mantida.')
                self.assertEqual((loaded['caso_jogador'], loaded['jogador']), ('bane', 'bane'))
                self.assertEqual(loaded['inventario'], loaded['inventario_antes'])
                self.assertEqual(loaded['posicao_depois'], loaded['posicao_antes'])

    def test_save_sem_inventario_converte_ferramenta_e_estoque(self):
        self.run_probe('salvar', 'bane')
        path = self.save_file()
        document = json.loads(path.read_text(encoding='utf-8'))
        del document['mundo'], document['caso']['inventario']
        recorder = next(one for one in document['aparelhos']['itens'] if one['id'] == '__gravador_portatil__')

        def opened(taken, tool, stock, held):
            recorder['emMaos'] = held
            document['caso'].update(equipado=taken, ferramenta=tool, estoque=stock)
            path.write_text(json.dumps(document), encoding='utf-8')
            loaded = self.run_probe('carregar', 'bane')
            return loaded['feedback'], loaded['inventario']

        told, bag = opened(True, 2, [1, 2, 0], True)
        self.assertEqual((told, bag['equipado'], bag['armadilha']), ('', 'camera', 0))
        self.assertEqual([bag['itens'][one] for one in ('camera', 'sensor', 'gravador', 'uv', 'kit_amostras')],
                         [dict(mao=1, cacamba=1), dict(mao=2, cacamba=0), dict(mao=1, cacamba=0), dict(mao=0, cacamba=1), dict(mao=1, cacamba=0)])
        told, bag = opened(False, 0, [2, 2, 1], False)
        self.assertEqual((told, bag['equipado'], bag['armadilha']), ('', 'kit_amostras', 1))
        self.assertEqual([bag['itens'][one] for one in ('camera', 'sensor', 'gravador')],
                         [dict(mao=0, cacamba=3), dict(mao=0, cacamba=2), dict(mao=0, cacamba=0)])
        self.assertEqual(opened(True, 5, [2, 2, 1], True)[0], 'Sessão salva inválida. A partida atual foi mantida.')

    def test_aparelhos_postos_voltam_de_uma_sessao_anterior(self):
        self.run_probe('salvar', 'bane')
        path = self.save_file()
        document = json.loads(path.read_text(encoding='utf-8'))
        document['caso']['estado']['tempo'] = 200
        lens = dict(posicao=[1, 1.5, 2], frente=[0, 0, 1])
        document['caso']['dispositivos'] = [lens | dict(tipo=0, proxima_amostra=201.5, usado=False), lens | dict(tipo=2, proxima_amostra=0, usado=True)]
        path.write_text(json.dumps(document), encoding='utf-8')
        loaded = self.run_probe('carregar', 'bane')
        self.assertEqual(loaded['feedback'], '')
        camera, trap = loaded['postos']
        self.assertEqual((camera['item'], camera['posicao'], camera['vigia']['espera'], camera['vigia']['alcance']), ('camera', [1, 1.5, 2], 1.5, 10))
        self.assertEqual((trap['item'], 'vigia' in trap), ('armadilha', False))

    def test_relatorio_mostra_o_que_o_resultado_paga(self):
        for result, due in (('sucesso', 750), ('parcial', 750), ('fracasso', 0)):
            with self.subTest(result):
                out = self.run_probe('desfecho', 'bane', f'resultado={result}')
                self.assertEqual((out['aberto'], out['a_receber'], out['contrato']), (0, due, due))
                self.assertEqual([line for line in out['relatorio'] if line.startswith('A receber')], [f'A receber: {due}'])

    def test_estado_dos_sistemas_da_cena(self):
        self.run_probe('salvar', 'bane', 'nota=')
        # Sem regra nenhuma, só o que o inventário não conta, e aqui não há nada.
        self.assertEqual(json.loads(self.save_file().read_text(encoding='utf-8'))['mundo'], {'itens': {'itens': {}}})
        old = self.run_probe('carregar', 'bane', 'nota=desta partida')
        self.assertEqual((old['feedback'], old['nota']), ('', ''))
        self.run_probe('salvar', 'bane', 'nota=guardada')
        self.assertEqual(json.loads(self.save_file().read_text(encoding='utf-8'))['mundo']['nota'], 'guardada')
        self.assertEqual(self.run_probe('carregar', 'bane', 'nota=desta partida')['nota'], 'guardada')

    def test_estado_que_a_cena_recusa_nao_muda_a_partida(self):
        self.run_probe('salvar', 'ana', 'nota=guardada')
        path = self.save_file()
        document = json.loads(path.read_text(encoding='utf-8'))
        for world, cause in (({'nota': 3}, 'a nota não é um texto'), ([], 'a parte "mundo" do arquivo está errada')):
            with self.subTest(cause):
                path.write_text(json.dumps(document | {'mundo': world}), encoding='utf-8')
                loaded = self.run_probe('carregar', 'bane', 'nota=desta partida')
                self.assertEqual(loaded['feedback'], f'Sessão salva recusada: {cause}. A partida atual foi mantida.')
                self.assertEqual((loaded['nota'], loaded['caso_jogador'], loaded['jogador']), ('desta partida', 'bane', 'bane'))
                self.assertEqual(loaded['posicao_depois'], loaded['posicao_antes'])

    def test_deposito_em_conta_recusado_espera_antes_de_tentar_de_novo(self):
        out = self.run_probe('banco', 'bane', str(ENGINE / 'blueprints' / 'pagamento.json'))
        self.assertTrue(out['rota_banco'])
        self.assertEqual(out['tentativas_5s'], 1)
        self.assertEqual(out['recebido_5s'], 0)
        self.assertEqual(out['tentativas_7s'], 2)
        self.assertEqual(out['recebido_7s'], 0)
        self.assertEqual(out['tentativas_depois'], 3)
        self.assertEqual(out['recebido_depois'], 750)
        self.assertEqual(out['pago_pct'], 100)
        self.assertEqual(out['tentativas_final'], 3)
        self.assertEqual(json.loads(self.save_file().read_text(encoding='utf-8'))['valor_recebido'], 750)


if __name__ == '__main__':
    unittest.main()
