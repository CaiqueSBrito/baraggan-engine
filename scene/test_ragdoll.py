"""Queda física do corpo com ossos (ragdoll.cpp) em salas sintéticas, medida por `ragdoll_probe.cpp`.

Compila a sonda em pasta temporária com as opções da build existente e liga o Jolt. O pedido é montado aqui, gravado
em JSON e lido pela sonda, que devolve um relatório por caso. Cada caso confere que a queda começa, assenta, não
atravessa a sala e que a pose parada fica parada.
"""
import json
import math
import subprocess
import tempfile
import unittest
from pathlib import Path

import probes
import project

SCENE = Path(__file__).resolve().parent
ENGINE = SCENE.parent
BUILD = ENGINE / 'build'
JOLT = BUILD / '_deps/jolt-build/libJolt.a'
MESHOPT = BUILD / '_deps/meshoptimizer-build/libmeshoptimizer.a'
# Fontes que a sonda usa. ragdoll.cpp e solids.cpp usam Jolt, então compilam com as flags de venn_rubble.
SOURCES = ('src/world/navigation.cpp', 'src/gameplay/exploration.cpp', 'src/gameplay/playable.cpp',
           'src/actors/actors.cpp', 'src/actors/creature.cpp', 'src/actors/fallen.cpp', 'src/animation/gesture.cpp',
           'src/animation/motion.cpp', 'src/animation/state_poses.cpp', 'src/physics/ragdoll.cpp',
           'src/physics/solids.cpp', 'tests/native/ragdoll_probe.cpp')
RAGDOLL_SOURCES = ('src/physics/ragdoll.cpp', 'src/physics/solids.cpp')
MODELS = ('mara', 'daren', 'lia', 'nilo')
RECUSAS = {'repetido', 'nulo', 'modelo', 'junta_a_mais', 'parte_a_menos', 'sem_campo', 'poucas_juntas', 'criatura_pulada'}
IMPULSO = {'ponto': [0, 0.35, 0.1], 'direcao': [0, 0, -1], 'forca': 60}
# Limites medidos em 500 quedas sorteadas no laboratório de queda (ajustes do Queda1). `dobra` é a folga abaixo da
# dobra inicial de cada junta.
LIMITES = {'tempo': 3.0, 'dentro_final': 0.04, 'dentro': 0.15, 'folga': 0.08, 'dobra': 20, 'tranco': 0.03,
           'quadril': 0.24, 'peito': 0.30}  # Corpo deitado em piso livre: quadril e peito, em metros.


def gente(modelo, cenario, nome, giro, velocidade, **extra):
    return {'nome': f'{modelo}-{cenario}-{nome}', 'cenario': cenario, 'modelo': modelo, 'giro': giro,
            'velocidade': velocidade, **extra}


def make_request():
    casos = []
    for m in MODELS:
        casos += [
            gente(m, 'plano', 'parado', 0, [0, 0, 0]),
            gente(m, 'plano', 'andando', 0, [0, 0, 1.2]),
            gente(m, 'plano', 'correndo', 0, [0, 0, 3]),
            gente(m, 'plano', 'empurrado', 0, [0, 0, 0], impulso=IMPULSO),
            gente(m, 'escada', 'descendo', math.pi, [0, 0, -1]),
            gente(m, 'escada', 'descendo_rapido', math.pi, [0, 0, -2.5]),
            gente(m, 'parede', 'batendo', math.pi / 2, [3, 0, 0]),
            gente(m, 'porta', 'fechada', math.pi / 2, [1.5, 0, 0], aberta=False),
            gente(m, 'porta', 'aberta', math.pi / 2, [1.5, 0, 0], aberta=True),
        ]
    # vig-001: cinco malhas e 40 juntas com malha; cai como as outras criaturas.
    casos.append(gente('vig-001', 'plano', 'parado', 0, [0, 0, 0]))
    # Bicho: o mesmo esqueleto sem papéis de gente, no tamanho pedido.
    casos.append(gente('mara', 'plano', 'bicho', 0, [0, 0, 0.3], bicho=0.06))
    casos.append(gente('daren', 'escada', 'bicho', math.pi, [0, 0, -1.5], bicho=1.0))
    return {'casos': casos, 'custo': {'modelo': 'mara', 'corpos': [1, 8]}, 'recusas': {'modelo': 'mara'}}


REQUEST = make_request()
CASES = REQUEST['casos']
GENTE = [c for c in CASES if 'bicho' not in c and c['modelo'] != 'vig-001']
CRIATURAS = [c for c in CASES if 'bicho' in c or c['modelo'] == 'vig-001']


def compile_probe(folder, sources=SOURCES, physics=RAGDOLL_SOURCES, flags=()):
    """Compila a sonda em `folder` com as opções do Jolt para `RAGDOLL_SOURCES` e os extras de `physics`.
    Liga com Jolt e meshoptimizer e devolve o executável."""
    env = probes.environment()
    missing = [source for source in sources if not (ENGINE / source).exists()]
    if missing:
        raise unittest.SkipTest(f'fontes ainda não existem: {", ".join(missing)}')
    extra = [*map(str, flags), '-ffunction-sections', '-fdata-sections', '-w']
    main = probes.template('CMakeFiles/vigilia-engine.dir/src/app/main.cpp.o', env) + extra
    rubble = probes.template('CMakeFiles/venn_rubble.dir/src/physics/rubble.cpp.o', env) + extra
    objects = probes.compile_all(folder, [
        (rubble if source in physics or source in RAGDOLL_SOURCES else main, source) for source in sources
    ], env)
    probe = folder / 'probe'
    subprocess.run([main[0], '-pthread', '-Wl,--gc-sections', *map(str, flags), *map(str, objects), str(JOLT), str(MESHOPT),
                    '-o', str(probe)],
                   cwd=BUILD, env=env, check=True)
    return probe


def run_probe(probe, folder, request, *, package=None, species=()):
    """Roda a sonda com `request` gravado em JSON e devolve o relatório. Falha com o stderr se a sonda falhar."""
    pedido = folder / 'pedido.json'
    pedido.write_text(json.dumps(request, ensure_ascii=False), encoding='utf-8')
    package = package if package is not None else project.BUILD / 'elenco.vig'
    found = subprocess.run([str(probe), str(package), str(pedido), *map(str, species)], cwd=folder,
                           capture_output=True, text=True)
    if found.returncode:
        raise AssertionError(f'sonda saiu com {found.returncode}: {found.stderr.strip()}')
    return json.loads(found.stdout)


class PlacementTests(unittest.TestCase):
    def test_descarga_inicia_queda_no_apoio_escolhido_sem_deformar(self):
        places = [([1, .4, 0], 0, .35), ([1, 1.3, 1], 1.15, -.33), ([1, -.5, -1], -1, .45)]
        request = {'casos': [], 'folga_descarga': True, 'arrancada': dict(modelo='rasga-mato', parte='perna-esquerda'),
                   'descargas': [dict(modelo='mara', pes=p, giro=yaw, inclinacao=pitch) for p, yaw, pitch in places]}

        def xz(p):
            return p[0], p[2]
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)
            result = run_probe(compile_probe(path), path, request,
                               species=(project.BUILD / 'especies' / 'rasga-mato.vig',))
        self.assertEqual({k: result['arrancada'][k] for k in ('corpos', 'quedas', 'assentada', 'igual')},
                         dict(corpos=2, quedas=1, assentada=True, igual=True))
        # A pele cobre o corpo todo, mas o tiro no crânio é da cabeça, dona do osso, e não do tronco.
        self.assertEqual(result['arrancada']['frente'], 'cabeca')
        # As duas tampas do corte já existem na malha inteira: separar não cria nem perde triângulo.
        self.assertEqual(result['arrancada']['separada'], result['arrancada']['inteira'])
        for (point, _, _), sample in zip(places, result['descargas'], strict=True):
            with self.subTest(point=point):
                self.assertGreater(math.dist(xz(sample['natural']), xz(point)), .12, sample)
                self.assertLess(math.dist(xz(sample['normal']), xz(sample['natural'])), .0001)
                self.assertAlmostEqual(sample['normal'][1], point[1], places=4)
                self.assertLess(math.dist(sample['primeiro'], point), .0001)
                self.assertLess(math.dist(sample['seguinte'], point), .05)
                self.assertAlmostEqual(sample['quadril'][1], sample['natural'][1], places=4)
                self.assertGreater(math.dist(sample['quadril'], sample['quadril_depois']), .001)
                normal, landed = sample['ordinaria'], sample['descarga']
                self.assertEqual(landed['id'], 'corpo')
                self.assertEqual(landed['modelo'], 'mara')
                self.assertEqual(landed['ossos'], normal['ossos'])
                self.assertEqual(landed['cruzam'], normal['cruzam'])
                self.assertEqual(landed['perdidas'], normal['perdidas'])
                shift = [a - b for a, b in zip(landed['lugar'], normal['lugar'], strict=True)]
                self.assertGreater(len(landed['partes']), 2)
                for part, old in zip(landed['partes'], normal['partes'], strict=True):
                    self.assertLess(math.dist(part[:3], [a + b for a, b in zip(old[:3], shift, strict=True)]), .0001)
                    self.assertEqual(part[3:7], old[3:7])
        for index, contact in enumerate(result['folga_descarga']):
            with self.subTest(abertura=('centro', '+1 m', '-1 m')[index]):
                support = xz(contact['apoio'])
                self.assertLessEqual(math.dist(xz(contact['com_folga']), support), .05, contact['com_folga'])
                original, clear, turned = (contact[k] for k in ('pose_original', 'pose_livre', 'pose_contornou'))
                self.assertLess(math.dist(xz(turned['lugar']), support), .0001)
                self.assertAlmostEqual(clear['lugar'][1], original['lugar'][1], places=4)
                self.assertAlmostEqual(turned['lugar'][1], clear['lugar'][1], places=4)
                for clear_part, old in zip(clear['partes'], original['partes'], strict=True):
                    self.assertEqual(clear_part[3:7], old[3:7])
                for key in ('id', 'modelo', 'ossos', 'perdidas', 'cruzam'):
                    self.assertEqual(turned[key], clear[key], key)
                for clear_part, turned_part in zip(clear['partes'], turned['partes'], strict=True):
                    self.assertAlmostEqual(math.dist(clear['lugar'], clear_part[:3]),
                                           math.dist(turned['lugar'], turned_part[:3]), places=4)
                for key in ('recusou', 'queda_inalterada', 'figura_inalterada', 'nominal_livre', 'nominal_recusado'):
                    self.assertTrue(contact[key], key)
                if index == 0:
                    self.assertGreater(math.dist(xz(contact['sem_verificar']), support), .05)
                    self.assertTrue(contact['sem_apoio_recusou'])
                    # Uma rotação só em Y teria componentes X e Z nulas no giro relativo ao controle.
                    x, y, z, w = clear['partes'][0][3:7]
                    a, b, c, d = turned['partes'][0][3:7]
                    self.assertGreater(math.hypot(a*w - d*x - b*z + c*y,
                                                  c*w - d*z - a*y + b*x), .01)


class RagdollTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        for needed in (project.BUILD / 'elenco.vig', project.BUILD / 'movimento.vig', JOLT):
            if not needed.exists():
                raise unittest.SkipTest(f'{needed.name} ausente: rode a build antes')
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        path = Path(folder.name)
        cls.report = run_probe(compile_probe(path), path, REQUEST)
        cls.by_name = {c['nome']: c for c in cls.report['casos']}

    def test_queda_para_na_cota_da_via(self):
        request = {'casos': [gente('corpo', 'via-terreno', 'parado', 0, [0, 0, 0])]}
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)
            case, = run_probe(compile_probe(path), path, request, package=BUILD / 'livre/elenco.vig')['casos']
        self.assertTrue(case.get('comecou'), case)
        self.assertTrue(case['assentou'], case)
        height = case['quadril'][1]
        self.assertTrue(2 <= height < 2.6, f'quadril em {height}, esperado em [2, 2.6)')

    def test_relatorio_tem_um_caso_por_pedido(self):
        self.assertEqual([c['nome'] for c in self.report['casos']], [c['nome'] for c in CASES])

    def test_quedas_de_gente_assentam_e_ficam_paradas(self):
        for pedido in GENTE:
            real = self.by_name[pedido['nome']]
            with self.subTest(caso=pedido['nome']):
                self.assertNotIn('erro', real)
                self.assertTrue(real['comecou'], 'a queda não começou')
                self.assertTrue(real['assentou'])
                self.assertTrue(real['finito'])
                self.assertLessEqual(real['tempo'], LIMITES['tempo'])
                self.assertLessEqual(real['dentro'], LIMITES['dentro'])
                self.assertLessEqual(real['dentro_final'], LIMITES['dentro_final'])
                self.assertLessEqual(real['folga'], LIMITES['folga'])
                self.assertGreaterEqual(real['dobra'], min(real['dobra_inicial'], 0) - LIMITES['dobra'])
                self.assertLess(real['parte_da_pose'], 0.001)
                if 'impulso' not in pedido:
                    self.assertLessEqual(real['tranco'], LIMITES['tranco'])
                for chave in ('repete', 'retoma', 'final_igual', 'parado', 'solto', 'ida_e_volta'):
                    self.assertTrue(real[chave], chave)
                self.assertLess(real['mostra'], 0.001)
                self.assertLess(real['de_pe'], 0.6)
                if pedido['cenario'] == 'plano':
                    self.assertLessEqual(real['quadril'][1], LIMITES['quadril'])
                    self.assertLessEqual(real['peito'], LIMITES['peito'])

    def test_criaturas_assentam_sem_papeis_de_gente(self):
        for pedido in CRIATURAS:
            real = self.by_name[pedido['nome']]
            with self.subTest(caso=pedido['nome']):
                self.assertNotIn('erro', real)
                self.assertTrue(real['comecou'], 'a queda não começou')
                self.assertTrue(real['assentou'])
                self.assertTrue(real['finito'])
                self.assertLessEqual(real['tempo'], LIMITES['tempo'])
                self.assertLessEqual(real['dentro_final'], LIMITES['dentro_final'])
                self.assertLessEqual(real['folga'], LIMITES['folga'])
                for chave in ('repete', 'final_igual', 'parado'):
                    self.assertTrue(real[chave], chave)
                # Quem assenta antes de 0,5 s, a hora do instantâneo, não tem meio de queda a retomar.
                if real['tempo'] > 0.5:
                    for chave in ('retoma', 'ida_e_volta'):
                        self.assertTrue(real[chave], chave)

    def test_porta_aberta_deixa_o_corpo_mais_longe(self):
        for modelo in MODELS:
            with self.subTest(modelo=modelo):
                fechada = self.by_name[f'{modelo}-porta-fechada']['quadril'][0]
                aberta = self.by_name[f'{modelo}-porta-aberta']['quadril'][0]
                self.assertGreater(aberta, fechada)

    def test_custo_medido_para_um_e_oito_corpos(self):
        custo = self.report['custo']
        self.assertEqual([c['corpos'] for c in custo], [1, 8])
        for c in custo:
            with self.subTest(corpos=c['corpos']):
                self.assertGreater(c['media_us'], 0)
                self.assertGreaterEqual(c['pior_us'], c['media_us'])

    def test_creature_whose_model_changed_is_skipped_not_refused(self):
        recusas = self.report['recusas']
        self.assertTrue(recusas['criatura_pulada'])  # Criatura: pulada, sem lançar.
        self.assertTrue(recusas['junta_a_mais'])  # Gente com o modelo diferente continua recusada.

    def test_recusas_todas_verdadeiras(self):
        recusas = self.report['recusas']
        self.assertEqual(set(recusas), RECUSAS)
        for nome in sorted(RECUSAS):
            with self.subTest(recusa=nome):
                self.assertTrue(recusas[nome])


if __name__ == '__main__':
    unittest.main()
