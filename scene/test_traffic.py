"""Trânsito com pedestres: carro não bate em gente, poste ou carro parado; ninguém fica parado por muito tempo;
cada carro anda; mesma semente, mesmo resultado; salvar e restaurar no meio não muda nada."""
from pathlib import Path
import json
import shutil
import subprocess
import tempfile
import unittest

import probes

ENGINE = Path(__file__).resolve().parents[1]

SCENE = Path(__file__).resolve().parent
JSON_HEADERS = ENGINE / 'build' / '_deps' / 'json-src' / 'single_include'
SDK_HEADERS = Path.home() / '.local' / 'share' / 'vigilia-sdk' / 'usr' / 'include'
STEPS_PER_MINUTE = 60 * 30  # passo fixo de 1/30 s
MINUTES = 30
MAX_IDLE = 60.0  # s parado, no máximo, para um carro ativo
MIN_KM = 1.5  # km, no mínimo, para cada carro que saiu da garagem
HOURS = {
    'people': [0.02, 0, 0, 0, 0, 0.08, 0.35, 0.85, 0.9, 0.65, 0.6, 0.7, 0.95, 0.75, 0.6, 0.65,
               0.8, 1, 1, 0.8, 0.45, 0.25, 0.12, 0.06],
    'cars': [0.1, 0.08, 0.08, 0.08, 0.08, 0.15, 0.45, 0.95, 0.95, 0.65, 0.6, 0.65, 0.8, 0.7, 0.6,
             0.65, 0.8, 1, 1, 0.75, 0.5, 0.35, 0.25, 0.15],
}
VEHICLE = {'size': [1.58, 1.4, 3.75], 'axles': [1.175, -1.175], 'track': 1.32, 'radius': 0.29,
           'cruise': 11.0, 'body': 0, 'wheels': 1, 'lamps': 5, 'brakes': 6}
# Carros estacionados (centro, meia-caixa, topo) e um poste; ficam perto da calçada do anel.
BODIES = [[-20, -64.0, 2.2, 0.9, 1.5], [30, 64.0, 2.2, 0.9, 1.5], [-62, -30, 0.15, 0.15, 3.0]]


def way(id_, line):
    return {'id': id_, 'name': id_, 'width': 6, 'sidewalk': 1.8, 'median': 0, 'people': 1, 'cars': 1,
            'flow': 'auto', 'line': line}


def town():
    """Quarteirão em anel (o trânsito só mantém faixas em laço fechado), com uma faixa de pedestres e 12 carros."""
    corners = [(-60, -60), (60, -60), (60, 60), (-60, 60)]
    ways = [way(str(i), [list(corners[i]), list(corners[(i + 1) % 4])]) for i in range(4)]
    nodes = [{'x': x, 'z': z, 'radius': 4.2, 'ways': [i, (i - 1) % 4]} for i, (x, z) in enumerate(corners)]
    return {
        'seed': 7, 'people': 45, 'cars': 12, 'open': 8, 'close': 20, 'hours': HOURS,
        'ways': ways, 'nodes': nodes,
        'crossings': [{'way': 0, 'x': 0, 'z': -60, 'length': 6, 'along': [0, 1]}],
        'shops': [], 'slots': [0, 1, 2], 'vehicles': [VEHICLE] * 12, 'umbrellas': [0, 3],
    }


class Transito(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp())
        exe = cls.tmp / 'traffic_probe'
        env = probes.environment()
        command = ['g++', '-std=c++23', '-O2', '-I', JSON_HEADERS, '-I', SDK_HEADERS]
        sources = ('tests/native/traffic_probe.cpp', 'src/world/passersby.cpp', 'src/world/city.cpp', 'src/world/traffic.cpp')
        objects = probes.compile_all(cls.tmp, [(command, source) for source in sources], env)
        subprocess.run(['g++', *objects, '-o', exe], env=env, check=True)
        cls.exe = exe
        cls.r = {}
        for hour in (8, 12, 18):
            cls.r[hour] = cls.run_probe(hour, 'medida', MINUTES * STEPS_PER_MINUTE)
        cls.r['determinismo'] = cls.run_probe(12, 'determinismo', 3000)
        cls.r['salvar'] = cls.run_probe(12, 'salvar', 3000)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp)

    @classmethod
    def run_probe(cls, hour, modo, steps):
        payload = {'city': town(), 'bodies': BODIES, 'viewer': [0, -50],
                   'steps': steps, 'hour': hour, 'modo': modo}
        out = subprocess.run([str(cls.exe)], input=json.dumps(payload), capture_output=True, text=True, check=True)
        return json.loads(out.stdout)

    def test_carro_nao_bate_em_gente_nem_em_objeto(self):
        for hour in (8, 12, 18):
            with self.subTest(hour=hour):
                m = self.r[hour]
                self.assertEqual(m['carHit'], 0)
                self.assertEqual(m['pedHit'], 0)
                self.assertEqual(m['poleHit'], 0)

    def test_carro_nao_fica_parado_demais(self):
        for hour in (8, 12, 18):
            with self.subTest(hour=hour):
                self.assertLess(self.r[hour]['idle'], MAX_IDLE)

    def test_cada_carro_que_saiu_anda_o_minimo(self):
        for hour in (8, 12, 18):
            with self.subTest(hour=hour):
                ativos = [k for k in self.r[hour]['km'] if k > 0]
                self.assertTrue(ativos)
                self.assertGreaterEqual(min(ativos), MIN_KM)

    def test_fast_travel_reuses_fleet_in_another_disconnected_town(self):
        city = town()
        for street in town()['ways']:
            city['ways'].append(way('leste-' + street['id'], [[x + 1200, z] for x, z in street['line']]))
        for node in town()['nodes']:
            city['nodes'].append(dict(node, x=node['x'] + 1200, ways=[i + 4 for i in node['ways']]))
        payload = dict(city=city, bodies=[], viewer=[0, 0], steps=450, hour=12, modo='viagem',
                       destinos=[[0, 0], [600, 0], [1200, 0], [0, 0]])
        result = subprocess.run([str(self.exe)], input=json.dumps(payload), capture_output=True, text=True, check=True)
        start, empty, east, back = json.loads(result.stdout)
        self.assertEqual(empty['active'], 0)
        for district in (start, east, back):
            self.assertGreater(district['active'], 0)
            self.assertLess(max(district['distancias']), 100)
            self.assertEqual(district['carHit'] + district['pedHit'], 0)

    def test_mesma_semente_mesmo_resultado(self):
        self.assertTrue(self.r['determinismo']['same'])

    def test_salvar_e_restaurar_continua_igual(self):
        self.assertTrue(self.r['salvar']['same'])


if __name__ == '__main__':
    unittest.main()
