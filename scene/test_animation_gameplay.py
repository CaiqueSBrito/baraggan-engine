"""Beber no Blueprint em uma partida nativa, saves no disco e outra execução, sem desenho de poses."""
import copy
import json
from pathlib import Path
import shlex
import struct
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import blueprint
import probes
from test_blueprint_machine import graph, scene

ANA, BIA, REGRA = 'A/npc/ana', 'A/npc/bia', 'A/regra/beber'
MAIN = 'CMakeFiles/vigilia-engine.dir/src/app/main.cpp.o'
KEYS = dict(zip(('beber', 'parar', 'trocar', 'invalido', 'ajustes', 'gatilho', 'estado', 'peso',
                 'legado', 'esconder', 'movimento', 'outra'), ('F2', 'F3', 'F4', 'F8', '1', '2', '3', '4', '5', '6', '7', '8'), strict=True))


def graph_beber():
    nodes, edges = {}, []
    shared = {'sede': 100, 'execucao': 0, 'fins': 0, 'cortes': 0, 'fatos_fim': 0, 'fatos_corte': 0, 'recusas': 0}

    def put(key, kind, **values):
        nodes[key] = (kind, values)
        return key

    def wire(source, pin, dest, entry='entrada'):
        edges.append(f'{source}.{pin} {dest}.{entry}')

    def action(key):
        return put(key, 'acao.pedida', acao=key)

    def alter(source, pin, key, name, amount):
        write = key + '-gravar'
        read = key + '-ler'
        add = put(key + '-somar', 'valor.somar', b=amount)
        nodes[read] = ('variavel.ler', {}, {'variavel': name})
        nodes[write] = ('variavel.gravar', {}, {'variavel': name})
        wire(read, 'valor', add, 'a')
        wire(add, 'resultado', write, 'valor')
        wire(source, pin, write)

    start = put('inicio', 'evento.inicio')
    set_flag = put('banco-inicial', 'animacao.parametro', npc='ana', parametro='acordada', sim=True)
    wire(start, 'saida', set_flag)
    returned = put('voltou', 'partida.carregou')
    set_flag = put('banco-restaurado', 'animacao.parametro', npc='ana', parametro='carregada', sim=True)
    wire(returned, 'saida', set_flag)
    play = put('tocar', 'animacao.tocar', npc='ana', estado='bebendo')
    wire(action('beber'), 'saida', play)
    alter(play, 'recusado', 'tocou-nao', 'recusas', 1)
    nodes['gravar-exec'] = ('variavel.gravar', {}, {'variavel': 'execucao'})
    wait = put('aguardar', 'animacao.aguardar', npc='ana')
    wire(play, 'feito', 'gravar-exec')
    wire(play, 'execucao', 'gravar-exec', 'valor')
    wire('gravar-exec', 'saida', wait)
    wire(play, 'execucao', wait, 'execucao')
    alter(wait, 'terminou', 'fim-exec', 'fins', 1)
    alter(wait, 'interrompida', 'corte-exec', 'cortes', 1)
    nodes['ler-exec'] = ('variavel.ler', {}, {'variavel': 'execucao'})
    stop = put('parar-exec', 'animacao.parar', npc='ana', retorno='parado', mistura=.4)
    wire(action('parar'), 'saida', stop)
    wire('ler-exec', 'valor', stop, 'execucao')
    alter(stop, 'recusado', 'parou-nao', 'recusas', 1)
    marker = put('gole', 'animacao.marcador', npc='ana', marcador='gole')
    alter(marker, 'saida', 'bebeu', 'sede', -25)
    end = put('fim', 'animacao.terminou', npc='ana', estado_ou_camada='bebendo')
    cut = put('corte', 'animacao.interrompida', npc='ana', estado_ou_camada='bebendo')
    alter(end, 'saida', 'fim-fato', 'fatos_fim', 1)
    alter(cut, 'saida', 'corte-fato', 'fatos_corte', 1)
    for key, kind, values in (
        ('trocar', 'controlador', {'controlador': 'reserva'}),
        ('invalido', 'controlador', {'controlador': 'sem-preparo'}),
        ('ajustes', 'parametro', {'parametro': 'contagem', 'numero': 2}),
        ('gatilho', 'gatilho', {'gatilho': 'pedido'}),
        ('estado', 'estado', {'estado': 'parado'}),
        ('peso', 'peso', {'camada': 'bracos', 'peso': .25}),
        ('legado', 'peso', {'camada': 'bracos'}),
    ):
        node = put(f'{key}-cmd', 'animacao.' + kind, npc='ana', **values)
        wire(action(key), 'saida', node)
        alter(node, 'recusado', f'{key}-nao', 'recusas', 1)
    wire(action('esconder'), 'saida', put('sumir', 'alvo.mostrar', alvo='ana', visivel=False))
    wire(action('movimento'), 'saida', put('marcha', 'npc.movimento', npc='ana', estado='Cautela'))
    wire(action('outra'), 'saida', put('tocar-bia', 'animacao.tocar', npc='bia', estado='bebendo'))
    return graph(nodes, *edges, parameters={'ana': 'npc', 'bia': 'npc'},
                 variables={k: dict(tipo='number', valor=v, ajustavel=False, escopo='partida') for k, v in shared.items()})


def bank(folder):
    folder.mkdir()
    # Duas poses neutras, só para passar pela validação real de pacote e de compatibilidade do modelo.
    poses = struct.pack('<14f', *([0, 0, 0, 0, 0, 0, 1] * 2))
    (folder / 'animacao.bin').write_bytes(poses * 2)
    states = {'parado': {'type': 'auto'}, 'alerta': {'type': 'auto'}, 'bebendo': {'type': 'clip', 'clip': 'beber'}}
    controller = dict(entry='parado', states=states, parameters={
        'acordada': {'type': 'bool'}, 'contagem': {'type': 'int'}, 'pedido': {'type': 'trigger'}},
        transitions=[{'from': 'parado', 'to': 'alerta', 'when': [{'param': 'pedido'}, {'param': 'contagem', 'op': '==', 'value': 2}]}],
        layers=[dict(id='bracos', clip='gesto', mode='override', weight=0, mask={'bracos': 1})])
    alt = copy.deepcopy(controller)
    alt['parameters']['carregada'] = {'type': 'bool'}
    missing = dict(entry='parado', states=states | {'bebendo': dict(type='clip', clip='ausente')})
    clip = dict(duration=1, loop=False)
    doc = dict(format=1, clips={'beber': clip | dict(markers=[dict(id='gole', time=.5)]), 'gesto': clip, 'ausente': clip},
               controllers={'normal': controller, 'reserva': alt, 'sem-preparo': missing}, models={'pessoa': 'normal'},
               poses={'pessoa': dict(parents=[-1], clips={'beber': dict(frames=2, offset=0), 'gesto': dict(frames=2, offset=len(poses))})})
    (folder / 'animacao.json').write_text(json.dumps(doc), encoding='utf-8')


class AnimationGameplay(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        root = Path(folder.name)
        env = probes.environment()
        command = [*probes.template(MAIN, env), '-iquote', str(probes.ENGINE / 'src')]
        result = subprocess.run(['ninja', '-t', 'commands', 'vigilia-engine'], cwd=probes.BUILD,
                                env=env, text=True, capture_output=True, check=True)
        words = shlex.split(result.stdout.splitlines()[-1])
        link = words[words.index('&&') + 1:]
        link = link[:link.index('&&')]
        [obj] = probes.compile_all(root / 'obj', [(command, 'tests/native/test_animation_gameplay_probe.cpp')], env)
        cls.exe = root / 'animation_gameplay_probe'
        link[link.index(MAIN)] = str(obj)
        link[link.index('-o') + 1] = str(cls.exe)
        subprocess.run(link, cwd=probes.BUILD, env=env, check=True)
        cls.package = root / 'pacote'
        bank(cls.package)

    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.saved = Path(folder.name) / 'partida.json'
        self.graph = graph_beber()
        self.data = scene({REGRA: self.graph}, {REGRA: {'ana': ANA, 'bia': BIA}}, npcs={
            ANA: {'position': [0, 0, 3], 'movimentos': ['Cautela']}, BIA: {'position': [2, 0, 4]}},
            actions={action: dict(rotulo=action.title(), tecla=key) for action, key in KEYS.items()})

    def run_game(self, *steps, package=None):
        plan = dict(blueprints=self.data, pacote=str(package or self.package), steps=[{k: KEYS[v] if k == 'tecla' else v} for k, v in steps])
        return subprocess.run([self.exe], input=json.dumps(plan), text=True, capture_output=True, timeout=20)

    def play(self, *steps, package=None):
        result = self.run_game(*steps, package=package)
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout)

    def actor(self, state, npc=ANA):
        return state['animacao']['entities'][npc]

    def numbers(self, state, *keys):
        return tuple(state['blueprints']['partida'][k] for k in keys)

    def test_interromper_antes_e_depois_reabrindo_em_processos_novos(self):
        for frames, expected_sede in ((29, 100), (30, 75)):
            with self.subTest(frames=frames):
                create = ('quadros', 1), ('tecla', 'esconder'), ('tecla', 'beber'), ('tecla', 'outra')
                crossed, stopped, saved = self.play(*create, ('quadros', frames), ('estado', 0),
                                                    ('tecla', 'parar'), ('quadros', 45), ('estado', 0), ('salvar', str(self.saved)))
                self.assertEqual(saved, '')
                self.assertEqual(crossed['visiveis'], [BIA])
                self.assertEqual(self.numbers(crossed, 'sede'), (expected_sede,))
                self.assertEqual(self.numbers(stopped, 'sede', 'fins', 'cortes', 'fatos_corte'), (expected_sede, 0, 1, 1))
                for _ in range(2):
                    loaded, after = self.play(('carregar', str(self.saved)), ('quadros', 75), ('estado', 0))
                    self.assertEqual(loaded, '')
                    self.assertEqual(after['visiveis'], [BIA])
                    self.assertEqual(self.numbers(after, 'sede', 'fins', 'cortes', 'fatos_corte'), (expected_sede, 0, 1, 1))

    def test_progresso_aguarda_execucao_e_nao_reaplica_ao_reabrir(self):
        for frames, sede in ((12, 100), (38, 75)):
            with self.subTest(frames=frames):
                before, saved = self.play(('quadros', 1), ('tecla', 'beber'), ('quadros', frames), ('estado', 0), ('salvar', str(self.saved)))
                self.assertEqual(saved, '')
                self.assertEqual(self.numbers(before, 'sede', 'fins'), (sede, 0))
                loaded, resumed, paused, done = self.play(('carregar', str(self.saved)), ('estado', 0),
                                                          ('pausa', True), ('quadros', 120), ('estado', 0),
                                                          ('pausa', False), ('quadros', 61), ('estado', 0))
                self.assertEqual(paused, resumed)
                self.assertEqual(loaded, '')
                self.assertEqual(self.actor(resumed), self.actor(before))
                self.assertEqual(self.numbers(done, 'sede', 'fins', 'cortes', 'fatos_fim'), (75, 1, 0, 1))
                execution = self.actor(before)['run']['execution']
                ended = [event for event in self.actor(done)['finished'] if event['execution'] == execution]
                self.assertEqual(ended, [dict(completed=True, execution=execution, layer=False, source='bebendo')])

    def test_acoes_troca_primeira_regra_recusa_transacional_e_legado(self):
        base, altered, requested, cleared, swapped, refused, saved = self.play(
            ('quadros', 1), ('estado', 0), ('tecla', 'ajustes'), ('tecla', 'gatilho'), ('tecla', 'peso'), ('tecla', 'movimento'),
            ('quadros', 1), ('estado', 0), ('tecla', 'estado'), ('quadros', 1), ('estado', 0),
            ('tecla', 'legado'), ('quadros', 1), ('estado', 0),
            ('tecla', 'beber'), ('quadros', 10), ('tecla', 'trocar'), ('revisao', True), ('quadros', 1), ('estado', 0),
            ('tecla', 'invalido'), ('estado', 0), ('salvar', str(self.saved)))
        self.assertEqual(saved, '')
        self.assertEqual(self.actor(base)['parameters']['acordada'], 1)  # evento.inicio executa antes de animate.
        self.assertEqual(self.actor(altered)['parameters']['pedido'], 0)
        self.assertEqual(self.actor(altered)['parameters']['contagem'], 2)
        self.assertEqual(self.actor(altered)['layers'][-1]['state'], 'alerta')
        self.assertEqual(self.actor(altered)['weights']['bracos'], .25)
        self.assertEqual(altered['blueprints']['npcs'][ANA]['movimento'], 'Cautela')
        self.assertEqual(self.actor(requested)['layers'][-1]['state'], 'parado')
        self.assertNotIn('weights', self.actor(cleared))
        self.assertEqual(self.actor(swapped)['controller'], 'reserva')
        self.assertEqual(self.numbers(swapped, 'sede', 'cortes', 'fatos_corte'), (100, 1, 1))
        self.assertEqual(refused['animacao'], swapped['animacao'])
        self.assertEqual(self.numbers(refused, 'recusas'), (1,))
        loaded, after = self.play(('carregar', str(self.saved)), ('quadros', 1), ('estado', 0))
        self.assertEqual(loaded, '')
        self.assertEqual(self.actor(after)['controller'], 'reserva')
        self.assertEqual(self.actor(after)['parameters']['carregada'], 1)  # partida.carregou viu a troca.
        document = json.loads(self.saved.read_text())
        broken = copy.deepcopy(document)
        self.actor(broken)['controller'] = 'sumiu'
        self.saved.write_text(json.dumps(broken))
        before, msg, after = self.play(('quadros', 1), ('tecla', 'beber'), ('quadros', 11), ('estado', 0),
                                       ('carregar', str(self.saved)), ('estado', 0))
        self.assertIn('A partida atual foi mantida.', msg)
        self.assertIn('sumiu', msg)
        self.assertEqual(before, after)
        self.saved.write_text(json.dumps(document))
        [missing] = self.play(('carregar', str(self.saved)), package=self.saved.parent / 'ausente')
        self.assertIn('falta o pacote de animação', missing)
        document.pop('animacao')
        document['versao'] = 1
        self.saved.write_text(json.dumps(document))
        msg, legacy = self.play(('carregar', str(self.saved)), ('estado', 0))
        self.assertEqual(msg, '')
        self.assertEqual(self.actor(legacy)['controller'], 'normal')
        self.assertEqual(self.actor(legacy)['layers'][-1]['state'], 'parado')
        self.assertEqual(self.numbers(legacy, 'sede', 'cortes', 'recusas'), (100, 1, 1))

    def test_validadores_de_autoria_e_nativo_recusam_os_mesmos_pinos(self):
        catalog = blueprint.catalog()
        self.assertEqual(catalog['animacao.aguardar']['kind'], 'flow')
        self.assertEqual(catalog['animacao.aguardar']['target'], 'npc')
        legacy = dict(nodes=[dict(id='aguardar', type='animacao.aguardar')], edges=[], parameters={})
        with self.assertRaisesRegex(ValueError, 'animacao.aguardar só existe no formato 2'):
            blueprint._graph(legacy, 'Beber antigo')
        self.assertEqual(set(catalog['animacao.aguardar']['outputs']), {'terminou', 'interrompida'})
        blueprint._graph(self.graph, 'Beber', KEYS)
        nodes = {node['id']: node['values'] for node in self.graph['nodes']}
        for target, pin, value, error in (('banco-inicial', 'numero', 1, 'preencha só numero ou só sim'),
                                          ('tocar', 'estado', '   ', 'estado vazio'),
                                          ('peso-cmd', 'peso', 2, 'peso fora de 0 a 1'),
                                          ('aguardar', 'npc', 'sem-npc', 'parâmetro inexistente ou de tipo errado')):
            with self.subTest(pin=pin):
                prior = nodes[target].copy()
                nodes[target][pin] = value
                with self.assertRaisesRegex(ValueError, error):
                    blueprint._graph(self.graph, 'Beber', KEYS)
                result = self.run_game()
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(error, result.stderr)
                nodes[target].clear()
                nodes[target].update(prior)


class AnimationFlowCatalog(unittest.TestCase):
    def test_flow_with_target_requires_a_matching_required_reference(self):
        original = blueprint._CATALOG.read_text(encoding='utf-8')
        fixture = 'flow, "npc", "entrada:exec,npc:npc!,execucao:number!|'
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / 'blueprint.inc'
            for bad in ('flow, "npc", "entrada:exec,npc:npc,execucao:number!|',
                        'flow, "npc", "entrada:exec,npc:lugar!,execucao:number!|',
                        'flow, "cena", "entrada:exec,npc:npc!,execucao:number!|'):
                with self.subTest(bad=bad):
                    path.write_text(original.replace(fixture, bad), encoding='utf-8')
                    with mock.patch.object(blueprint, '_CATALOG', path):
                        with self.assertRaisesRegex(ValueError, 'alvo inválido em animacao.aguardar'):
                            blueprint.catalog.__wrapped__()
