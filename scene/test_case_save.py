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
           *(f'venn/nodes/{p.name}' for p in sorted((ENGINE / 'venn' / 'nodes').glob('*.cpp'))))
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
        self.assertEqual(self.run_probe('salvar', 'ana')['feedback'], 'Sessão salva.')
        loaded = self.run_probe('carregar', 'bane')
        self.assertEqual(loaded['feedback'], 'Sessão carregada.')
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
        self.assertEqual(loaded['feedback'], 'Sessão carregada.')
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


if __name__ == '__main__':
    unittest.main()
