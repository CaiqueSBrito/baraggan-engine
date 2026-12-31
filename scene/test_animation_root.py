"""Raiz e apoio no circuito nativo sem renderizador, em cenas e saves isolados."""
import json
from pathlib import Path
import shlex
import subprocess
from tempfile import TemporaryDirectory
import unittest

import probes
import project
from test_animation_gameplay import MAIN
from test_blueprint_machine import graph, scene

WALKER, CONTROL, RULE, GOAL = 'A/npc/anda', 'A/npc/controle', 'A/regra/rota', 'A/alvo/beira'


def studio_scene():
    npcs = {ident: dict(name=name, model='pessoa', position=position, radius=.20, speed=.65, life=0)
            for ident, name, position in ((WALKER, 'Andante', [0, 0, 0]), (CONTROL, 'Controle', [1.1, 0, 0]))}
    nodes = {
        'andar': ('acao.pedida', {'acao': 'andar'}),
        'rota': ('npc.andar', {'npc': 'quem', 'destino': 'onde'}),
        'animar': ('acao.pedida', {'acao': 'animar'}),
        'tocar': ('animacao.tocar', {'npc': 'quem', 'estado': 'passada', 'mistura': 0}),
        'esconder': ('acao.pedida', {'acao': 'esconder'}),
        'sumir': ('alvo.mostrar', {'alvo': 'quem', 'visivel': False}),
        'marcador': ('animacao.marcador', {'npc': 'quem', 'marcador': 'meio'}),
        'ler': ('variavel.ler', {}, {'variavel': 'marcas'}),
        'somar': ('valor.somar', {'b': 1}),
        'gravar': ('variavel.gravar', {}, {'variavel': 'marcas'}),
    }
    route = graph(nodes, 'andar.saida rota.entrada', 'animar.saida tocar.entrada', 'esconder.saida sumir.entrada',
                  'marcador.saida gravar.entrada', 'ler.valor somar.a', 'somar.resultado gravar.valor',
                  parameters={'quem': 'npc', 'onde': 'lugar'},
                  variables={'marcas': dict(tipo='number', valor=0, ajustavel=False, escopo='partida')})
    actions = {action: dict(rotulo=action.title(), tecla=key)
               for action, key in (('andar', 'F2'), ('animar', 'F3'), ('esconder', 'F4'))}
    studio = scene({RULE: route}, {RULE: {'quem': WALKER, 'onde': GOAL}}, npcs=npcs, instances={}, actions=actions)
    entities = {ident: dict(kind='npc', position=npc['position'], name=npc['name']) for ident, npc in npcs.items()}
    entities[RULE] = dict(kind='regra', name='Rota')
    entities[GOAL] = dict(kind='object', position=[0, 0, 0])
    return dict(root='prova', entities=entities, studio=studio, removed=[], lamps=[], layers=[],
                sound=dict(layers=[], bodies=[], floors=[], panes=[]))


def march_scene():
    result = studio_scene()
    nodes = {
        'andar': ('acao.pedida', {'acao': 'andar'}),
        'rota': ('npc.andar', {'npc': 'quem', 'destino': 'onde'}),
        'voltar': ('acao.pedida', {'acao': 'voltar'}),
        'retorno': ('npc.andar', {'npc': 'quem', 'destino': 'inicio'}),
        'acenar': ('acao.pedida', {'acao': 'acenar'}),
        'peso': ('animacao.peso', {'npc': 'quem', 'camada': 'braco', 'peso': 1}),
        'ler_recusas': ('variavel.ler', {}, {'variavel': 'recusas'}),
        'somar_recusas': ('valor.somar', {'b': 1}),
        'recusa': ('variavel.gravar', {}, {'variavel': 'recusas'}),
        'marcador': ('animacao.marcador', {'npc': 'quem', 'marcador': 'alto'}),
        'ler_marcas': ('variavel.ler', {}, {'variavel': 'marcas'}),
        'somar_marcas': ('valor.somar', {'b': 1}),
        'gravar_marcas': ('variavel.gravar', {}, {'variavel': 'marcas'}),
        'terminou': ('animacao.terminou', {'npc': 'quem', 'estado_ou_camada': 'braco'}),
        'ler_fins': ('variavel.ler', {}, {'variavel': 'fins'}),
        'somar_fins': ('valor.somar', {'b': 1}),
        'gravar_fins': ('variavel.gravar', {}, {'variavel': 'fins'}),
        'baixar': ('animacao.peso', {'npc': 'quem', 'camada': 'braco', 'peso': 0}),
        'externo': ('acao.pedida', {'acao': 'externo'}),
        'tocar': ('animacao.tocar', {'npc': 'quem', 'estado': 'externo', 'mistura': .55}),
        'cautela': ('acao.pedida', {'acao': 'cautela'}),
        'movimento_cautela': ('npc.movimento', {'npc': 'quem', 'estado': 'Cautela'}),
        'normal': ('acao.pedida', {'acao': 'normal'}),
        'movimento_normal': ('npc.movimento', {'npc': 'quem', 'estado': 'Normal'}),
    }
    route = graph(nodes, 'andar.saida rota.entrada', 'voltar.saida retorno.entrada',
                  'acenar.saida peso.entrada', 'peso.recusado recusa.entrada',
                  'ler_recusas.valor somar_recusas.a', 'somar_recusas.resultado recusa.valor',
                  'marcador.saida gravar_marcas.entrada', 'ler_marcas.valor somar_marcas.a',
                  'somar_marcas.resultado gravar_marcas.valor',
                  'terminou.saida gravar_fins.entrada', 'gravar_fins.saida baixar.entrada',
                  'ler_fins.valor somar_fins.a', 'somar_fins.resultado gravar_fins.valor',
                  'externo.saida tocar.entrada', 'cautela.saida movimento_cautela.entrada',
                  'normal.saida movimento_normal.entrada',
                  parameters={'quem': 'npc', 'onde': 'lugar', 'inicio': 'lugar'},
                  variables={name: dict(tipo='number', valor=0, ajustavel=False, escopo='partida')
                             for name in ('recusas', 'marcas', 'fins')})
    actions = {action: dict(rotulo=action.title(), tecla=key)
               for action, key in (('andar', 'F2'), ('acenar', 'F3'), ('voltar', 'F6'),
                                   ('externo', 'F7'), ('cautela', 'F8'), ('normal', 'F9'))}
    start = 'A/alvo/inicio'
    result['studio'] = scene({RULE: route}, {RULE: {'quem': WALKER, 'onde': GOAL, 'inicio': start}},
                             npcs=result['studio']['npcs'], instances={}, actions=actions)
    result['studio']['motion'] = {
        '*': {'styles': {'idle': ['Neutral'], 'walk': ['Neutral'], 'run': ['Neutral']}},
        WALKER: {'movement': 'marcha-prova'},
        '@marcha-prova': {'name': 'Marcha de prova', 'states': [{'name': 'Cautela', 'styles': ['Old']}]},
    }
    result['entities'][start] = dict(kind='object', position=[0, 0, 0])
    return result


class AnimationRoot(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cast = project.BUILD / 'elenco.vig'
        if not cls.cast.is_file():
            raise AssertionError(f'Raiz/IK exige o elenco já preparado: {cls.cast}')
        if not (probes.BUILD / MAIN).is_file():
            raise AssertionError(f'Raiz/IK exige a build nativa concluída: {probes.BUILD / MAIN}')
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        root = Path(folder.name)
        cls.env = env = probes.environment()
        try:
            command = probes.template(MAIN, env)
        except unittest.SkipTest as error:
            raise AssertionError(f'Raiz/IK não pode usar a build nativa: {error}') from error
        result = subprocess.run(['ninja', '-t', 'commands', 'vigilia-engine'], cwd=probes.BUILD,
                                env=env, text=True, capture_output=True, check=True)
        words = shlex.split(result.stdout.splitlines()[-1])
        link = words[words.index('&&') + 1:]
        link = link[:link.index('&&')]
        source = probes.ENGINE / 'tests/native/test_animation_root_probe.cpp'
        obj = root / 'test_animation_root_probe.o'
        cls.exe = root / 'animation_root_probe'
        subprocess.run([*command, '-iquote', str(probes.ENGINE / 'src'), '-c', source, '-o', obj],
                       cwd=probes.BUILD, env=env, check=True)
        link[link.index(MAIN)] = str(obj)
        link[link.index('-o') + 1] = str(cls.exe)
        subprocess.run(link, cwd=probes.BUILD, env=env, check=True)

    def test_pacote_comprimido_compartilhado(self):
        with TemporaryDirectory() as folder:
            result = subprocess.run([self.exe, self.cast, folder, 'pacote'],
                                    env=self.env, text=True, capture_output=True, timeout=25)
        self.assertEqual(result.returncode, 0, result.stderr)
        metrics = json.loads(result.stdout)
        self.assertLess(metrics['bytes_comprimidos'], metrics['bytes_antigos'])

    def test_marcha_nativa_continua_durante_e_apos_aceno(self):
        with TemporaryDirectory() as folder:
            result = subprocess.run([self.exe, self.cast, folder, 'marcha'], input=json.dumps(march_scene()),
                                    env=self.env, text=True, capture_output=True, timeout=25)
        self.assertEqual(result.returncode, 0, result.stderr)
        metrics = json.loads(result.stdout)
        print('\nMarcha nativa (CPU):', json.dumps(metrics, ensure_ascii=False, sort_keys=True))

    def test_root_displaces_npcs_and_animates_the_realized_pose(self):
        with TemporaryDirectory() as folder:
            result = subprocess.run([self.exe, self.cast, folder], input=json.dumps(studio_scene()),
                                    env=self.env, text=True, capture_output=True, timeout=25)
        self.assertEqual(result.returncode, 0, result.stderr)
        metrics = json.loads(result.stdout)
        print('\nRaiz/IK (CPU):', json.dumps(metrics, ensure_ascii=False, sort_keys=True))
