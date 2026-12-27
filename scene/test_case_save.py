"""Save do personagem (`caso.jogador`) no Case de verdade (venn/case_save.cpp), no banco de prova `case_probe.cpp`.
Rodar: `python3 -m unittest test_case_save`. Compila com a build existente (ver test_creature.compile_probe).
Cada teste grava e carrega numa pasta temporária (VIGILIA_PASTA_SALVA), nunca na do jogador. Sala sintética;
som, GPU, física e Incident são dublês de ligação.
"""
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

from test_creature import ENGINE, compile_probe

# Fora do banco de prova: entrada, telas e GPU (main, menu, title, renderer, camera, gamepad, audio), Incident e Demolition
# dublês, a física Jolt (rubble, ragdoll, solids), o contador de alocações (profile, que define o mesmo wrap de new) e o editor.
LEFT_OUT = {'main.cpp', 'menu.cpp', 'title.cpp', 'camera.cpp', 'gamepad.cpp', 'renderer.cpp',
            'audio.cpp', 'incident.cpp', 'demolition.cpp', 'rubble.cpp', 'ragdoll.cpp', 'solids.cpp', 'profile.cpp'}
SOURCES = ('scene/case_probe.cpp', *(f'venn/{p.name}' for p in sorted((ENGINE / 'venn').glob('*.cpp'))
                                      if p.name not in LEFT_OUT and not p.name.startswith('editor')),
           *(f'venn/{folder}/{p.name}' for folder in ('nodes', 'domains')
             for p in sorted((ENGINE / 'venn' / folder).glob('*.cpp'))),
*(f'build/_deps/imgui-src/{name}.cpp' for name in ('imgui', 'imgui_draw', 'imgui_tables', 'imgui_widgets', 'misc/cpp/imgui_stdlib')))
FLAGS = ('-I', ENGINE / 'build', '-I', ENGINE / 'build/_deps/jolt-src', '-iquote', ENGINE / 'venn')


class CaseSave(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = TemporaryDirectory()
        cls.probe = compile_probe(Path(cls.tmp.name) / 'case', SOURCES, FLAGS)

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


if __name__ == '__main__':
    unittest.main()
