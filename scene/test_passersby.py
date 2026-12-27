"""Pedestres: ninguém se sobrepõe nem trava sem saída; chuva e tiro têm efeito;
salvar/restaurar não muda nada e carros não atropelam ninguém."""
from pathlib import Path
import json
import shutil
import subprocess
import tempfile
import unittest

import probes

ENGINE = Path(__file__).resolve().parents[1]
VENN = ENGINE / 'venn'
SCENE = Path(__file__).resolve().parent
JSON_HEADERS = ENGINE / 'build' / '_deps' / 'json-src' / 'single_include'
SDK_HEADERS = Path.home() / '.local' / 'share' / 'vigilia-sdk' / 'usr' / 'include'
MIN_GAP = 0.5  # m: abaixo disso duas pessoas estão sobrepostas

HOURS = {
    'people': [0.02, 0, 0, 0, 0, 0.08, 0.35, 0.85, 0.9, 0.65, 0.6, 0.7, 0.95, 0.75, 0.6, 0.65,
               0.8, 1, 1, 0.8, 0.45, 0.25, 0.12, 0.06],
    'cars': [0.1, 0.08, 0.08, 0.08, 0.08, 0.15, 0.45, 0.95, 0.95, 0.65, 0.6, 0.65, 0.8, 0.7, 0.6,
             0.65, 0.8, 1, 1, 0.75, 0.5, 0.35, 0.25, 0.15],
}


def way(id_, line):
    return {'id': id_, 'name': id_, 'width': 6, 'sidewalk': 1.8, 'median': 0, 'people': 1, 'cars': 0,
            'flow': 'dupla', 'line': line}


def town(people):
    """Duas ruas que se cruzam, com uma faixa de pedestres no cruzamento."""
    return {
        'seed': 7, 'people': people, 'cars': 0, 'open': 8, 'close': 20, 'hours': HOURS,
        'ways': [way('x', [[-112, -11.8], [150, -11.8]]), way('z', [[7.75, -100], [7.75, 100]])],
        'nodes': [{'x': 7.75, 'z': -11.8, 'radius': 4.2, 'ways': [0, 1]}],
        'crossings': [{'way': 0, 'x': 7.75, 'z': -11.8, 'length': 6, 'along': [0, 1]}],
        'shops': [], 'slots': [0, 1, 2], 'vehicles': [], 'umbrellas': [0, 3],
    }


class Pedestres(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp())
        exe = cls.tmp / 'passersby_probe'
        env = probes.environment()
        command = ['g++', '-std=c++23', '-O2', '-I', VENN, '-I', JSON_HEADERS, '-I', SDK_HEADERS]
        sources = ('scene/passersby_probe.cpp', 'venn/passersby.cpp', 'venn/city.cpp', 'venn/traffic.cpp')
        objects = probes.compile_all(cls.tmp, [(command, source) for source in sources], env)
        subprocess.run(['g++', *objects, '-o', exe], env=env, check=True)
        payload = {'city': town(45), 'models': [{'id': 'a', 'name': 'a', 'height': 1.7, 'radius': 0.25}],
                   'bodies': [], 'player': [7.75, -11.8],
                   'car': {'base': [0, -11.8], 'axis': [1, 0], 'half': [2.2, 0.9], 'speed': 8, 'lo': -60, 'hi': 60}}
        out = subprocess.run([str(exe)], input=json.dumps(payload), capture_output=True, text=True, check=True)
        cls.r = json.loads(out.stdout)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp)

    def test_meia_hora_sem_sobreposicao_nem_travamento(self):
        m = self.r['meia-hora']
        self.assertEqual(m['overlapSteps'], 0)
        self.assertGreaterEqual(m['minDist'], MIN_GAP)
        self.assertEqual(m['stuck'], 0)
        self.assertGreater(m['alive'], 0)

    def test_tiro_afasta_quem_esta_perto(self):
        t = self.r['tiro']
        self.assertEqual(t['walkingNear'], 0)
        self.assertGreater(t['fleeingNear'], 0)
        self.assertEqual(t['overlapSteps'], 0)
        self.assertGreaterEqual(t['minDist'], MIN_GAP)

    def test_cruzamento_nao_atropela_com_carro_passando(self):
        c = self.r['cruzamento']
        self.assertEqual(c['crossWithCar'], 0)
        self.assertEqual(c['overlapSteps'], 0)
        self.assertGreaterEqual(c['minDist'], MIN_GAP)
        self.assertEqual(c['stuck'], 0)

    def test_chuva_abre_guarda_chuva_entre_2_e_6_segundos(self):
        c = self.r['chuva']
        self.assertGreater(c['opens'], 0)
        self.assertGreaterEqual(c['openWetMin'], 2.0)
        self.assertLessEqual(c['openWetMax'], 6.0)
        self.assertEqual(c['overlapSteps'], 0)
        self.assertGreaterEqual(c['minDist'], MIN_GAP)

    def test_madrugada_esvazia_a_rua(self):
        self.assertEqual(self.r['madrugada']['alive'], 0)

    def test_mesma_semente_mesmo_resultado(self):
        self.assertTrue(self.r['determinismo']['same'])

    def test_salvar_e_restaurar_continua_igual(self):
        self.assertTrue(self.r['salvar']['same'])


if __name__ == '__main__':
    unittest.main()
