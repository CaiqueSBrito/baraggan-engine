"""Rotina dos moradores da VIG-001 na casa preparada, com e sem perfil de inteligência (`case_probe.cpp`, modo `noite`).
Rodar: `python3 -m unittest test_case_routine`. Usa o banco de test_case_save e a cena publicada do projeto, só para leitura.
Os perfis são dados de prova, publicados numa pasta temporária.
"""
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import bake
import intelligence_compiler
import project
from test_case_save import FLAGS, PHYSICS, SOURCES
from test_ragdoll import compile_probe

SCENE = project.BUILD / 'casa.vig'
OCCURRENCE = project.ROOT / 'ocorrencias/vig-001.json'
OUTSIDE = [-14, 0, -14]
FPS = 60
CLOCK = 12  # Segundos do caso por segundo de simulação.
START = 20.5 * 3600
# Os pontos de `agendas` em projeto/nativo/behavior.cpp: casa, tarefa e cama.
STATIONS = {
    'mara': [[4.12, 0, 1.07], [.64, 0, 10.6], [4.04, 3, 11.96]],
    'daren': [[6.21, 0, 9.84], [4.88, 0, 10.55], [5.22, 3, 10.73]],
    'lia': [[1., 3, 11.54], [.36, 3, 5.48], [-.94, 3, 11.85]],
    'nilo': [[.37, 0, 4.87], [.06, 3, 1.65], [.03, 3, .27]],
}
# Alvo da tarefa e da cama, horário de dormir, permanências em casa e na tarefa, e a tarefa que fecha a noite.
ROUTINES = {
    'mara': ('cozinha/asset/fogao', 'casal/asset/bed', '22:15', '05:45', 2.8, 1.6, '22:05'),
    'daren': ('lavanderia/asset/workbench', 'casal/asset/bed', '21:50', '05:10', 3.6, 1.8, '21:40'),
    'lia': ('hall/asset/garden', 'lia/asset/rug', '23:35', '07:10', 3.2, 1.2, None),
    'nilo': ('nilo/asset/railway', 'nilo/asset/toys', '21:25', '06:40', 2.4, 1.4, None),
}


def tick(hour, minute=0, second=0):
    """Quadro em que o relógio do caso chega à hora, da noite de 20:30 em diante."""
    seconds = hour * 3600 + minute * 60 + second
    return round(((seconds - START) % 86400) / CLOCK * FPS)


def clock(seconds):
    minutes = round(seconds / 60)
    return f'{minutes // 60 % 24:02}:{minutes % 60:02}'


def profile(name, patience=1, more=False):
    task, bed, sleep, wake, home, busy, closing = ROUTINES[name]

    def walk(target, objective='rotina', window=None, stay=None):
        execution = dict(alvo=target, ritmo=1, expressao=None)
        if window:
            execution['horario'] = dict(zip(('de', 'ate'), window))
        if stay:
            execution['permanencia'] = stay * patience
        return dict(acao='npc.andar', objetivo=objective, prioridade=0, condicoes=['relogio.entre'] if window else [],
                    efeitos=[], fatores={}, execucao=execution)
    rules = {
        'ficar-em-casa': walk(f'A/npc/{name}', stay=home),
        'cuidar-da-tarefa': walk(f'A/room/{task}', stay=busy),
        'dormir': walk(f'A/room/{bed}', 'descansar', (sleep, wake)),
    }
    if closing:
        rules['fechar-a-noite'] = walk(f'A/room/{task}', 'descansar', (closing, sleep))
    if more:
        rules['conferir-de-madrugada'] = walk(f'A/room/{task}', 'descansar', ('03:00', '03:05'))
    return dict(tracos={'zelo': .5} if more else {}, objetivos={'rotina': 10, 'descansar': 20}, conhecimento=[], regras=rules)


def cognition(names=tuple(ROUTINES), **changes):
    """O pacote com um perfil de prova por morador. `changes` mudam a revisão: `patience` multiplica as permanências e
    `more` acrescenta um traço e uma regra."""
    document = dict(formato=3, perfis={f'prova-{name}': profile(name, **changes) for name in names},
                    individuos={f'A/npc/{name}': dict(perfil=f'prova-{name}', ajuste={}) for name in names})
    grants = dict(formato=2, fatos={}, vozes={})
    return intelligence_compiler.prepare_snapshot((json.dumps(document).encode(), json.dumps(grants).encode()))[0]


def run_night(probe, seconds, *, package=None, steps=(), sample=15):
    """Roda a sonda e devolve o relatório e o que ela escreveu no erro padrão. `pacote` num passo são os bytes de outro."""
    with TemporaryDirectory() as folder:
        folder = Path(folder)
        (folder / 'saves').mkdir()
        steps = [dict(step) for step in steps]
        for number, step in enumerate(steps):
            if step.get('pacote') is not None:
                other = folder / f'outro-{number}.vig'
                other.write_bytes(step['pacote'])
                step['pacote'] = str(other)
        request = dict(pacote=str(SCENE), ocorrencia=str(OCCURRENCE), jogador=OUTSIDE, postos=STATIONS,
                       segundos=seconds, amostra=sample, passos=sorted(steps, key=lambda step: step['tick']))
        if package is not None:
            path = folder / 'pacote/inteligencia.vig'
            path.parent.mkdir()
            path.write_bytes(package)
            request['inteligencia'] = str(path)
        (folder / 'noite.json').write_text(json.dumps(request), encoding='utf-8')
        done = subprocess.run([str(probe), 'noite', 'bane', f'ficha={folder / "noite.json"}'], capture_output=True, text=True,
                              env=os.environ | {'VIGILIA_PASTA_SALVA': str(folder / 'saves')}, timeout=1200)
    if done.returncode:
        raise AssertionError(done.stderr)
    return json.loads(done.stdout), done.stderr


def shifts(line):
    """Quantas vezes o morador trocou a casa pela tarefa ou a tarefa pela casa."""
    places = [part['posto'] for part in line if part['posto'] in ('casa', 'tarefa')]
    return sum(before != after for before, after in zip(places, places[1:]))


def rest(line):
    """Quando ele chegou à cama e quando saiu dela."""
    bed = [part for part in line if part['posto'] == 'cama']
    return (bed[0]['de'], bed[-1]['ate']) if bed else None


def hour(text, line):
    """Segundos de um HH:MM na mesma contagem da linha do tempo, que não volta a zero à meia-noite."""
    seconds = int(text[:2]) * 3600 + int(text[3:]) * 60
    return seconds + 86400 * (seconds < line[0]['de'] - 1)


class CaseRoutine(unittest.TestCase):
    NIGHT = 11 * 3600 / CLOCK      # De 20:30 a 07:30.
    EVENING = 1.25 * 3600 / CLOCK  # Até 21:45, com o Nilo já na cama.
    # Chegada à cama e saída dela na rotina sem perfil, antes de os perfis existirem.
    BEDTIMES = {'mara': ('22:24', '05:45'), 'daren': ('21:57', '05:10'), 'lia': ('23:35', '07:10'), 'nilo': ('21:33', '06:40')}

    @classmethod
    def setUpClass(cls):
        for path in (SCENE, SCENE.with_suffix('.sectors'), SCENE.with_suffix('.studio')):
            if not path.is_file():
                raise unittest.SkipTest(f'cena não preparada: falta {path}')
        with SCENE.open('rb') as file:
            if (magic := file.read(4)) != bake.MAGIC:
                raise unittest.SkipTest(f'{SCENE} é do formato {magic!r}; este código lê {bake.MAGIC!r}')
        cls.tmp = cls.enterClassContext(TemporaryDirectory())
        cls.probe = compile_probe(Path(cls.tmp) / 'case', SOURCES, PHYSICS, FLAGS)
        cls.package = cognition()

    def night(self, seconds, **options):
        return run_night(self.probe, seconds, **options)

    def assertRest(self, lines):
        for name, (down, up) in self.BEDTIMES.items():
            with self.subTest(name=name):
                found = rest(lines[name])
                self.assertIsNotNone(found, 'não deitou')
                for got, want in zip(found, (down, up)):
                    self.assertAlmostEqual(got, hour(want, lines[name]), delta=300, msg=f'{clock(got)} em vez de {want}')

    def test_noite_inteira_com_e_sem_perfil(self):
        with ThreadPoolExecutor(2) as pool:
            plain, guided = pool.map(lambda package: self.night(self.NIGHT, package=package)[0]['linha'], (None, self.package))
        self.assertRest(plain)
        self.assertRest(guided)
        for name in ROUTINES:
            with self.subTest(name=name):
                self.assertEqual({part['regra'] for part in plain[name]}, {''})
                self.assertGreaterEqual(shifts(plain[name]), 10)
                self.assertGreaterEqual(shifts(guided[name]), shifts(plain[name]) / 2)
                rules = {part['regra'] for part in guided[name]} - {''}
                self.assertEqual(rules, set(profile(name)['regras']))
                asleep = [part['regra'] for part in guided[name] if part['posto'] == 'cama']
                self.assertEqual(asleep[0], 'dormir')

    def test_caso_tem_prioridade_e_o_perfil_retoma(self):
        cases = {
            'mara': (tick(20, 34, 45), dict(verbo='falar', quem='mara', segundos=10), None, 10),
            'daren': (tick(20, 50), dict(verbo='condicao', quem='daren', critico=True),
                      dict(verbo='condicao', quem='daren', critico=False), 10),
            'nilo': (tick(21, 5), dict(verbo='susto', quem='nilo'), None, 8),
        }
        for name, (start, event, release, lasts) in cases.items():
            with self.subTest(name=name):
                end = start + lasts * FPS
                looks = (start, start + 30, end - 60, end + 120)
                steps = [dict(tick=at, verbo='estado') for at in looks] + [event | dict(tick=start)]
                if release:
                    steps.append(release | dict(tick=end))
                before, early, late, after = (state[name] for state in self.night(end / FPS + 4, package=self.package,
                                                                                 steps=steps)[0]['roteiro'])
                self.assertIsNotNone(before['ordem'])
                for state in (early, late):
                    self.assertTrue(state['reservado'], state)
                    self.assertIsNone(state['ordem'])
                    self.assertFalse(state['andando'])
                    self.assertEqual(state['serial'], before['serial'])
                if name != 'nilo':  # O assustado se esconde, e quem o leva é o caso.
                    self.assertEqual(early['pes'], late['pes'])
                self.assertFalse(after['reservado'], after)
                self.assertIsNotNone(after['ordem'])
                self.assertEqual(after['regra'], before['regra'])
                self.assertEqual(after['serial'] > before['serial'], before['andando'])

    def test_reabrir_no_meio_da_marcha_e_da_permanencia(self):
        whole = self.night(self.EVENING, package=self.package)[0]['linha']
        for phase, at in (('andando', tick(20, 34, 45)), ('concluida', tick(20, 37, 30))):
            with self.subTest(phase=phase):
                steps = [dict(tick=at + shift, verbo=verb) for shift, verb in
                         ((0, 'estado'), (0, 'salvar'), (0, 'recarregar'), (0, 'estado'), (1, 'estado'))]
                result = self.night(self.EVENING, package=self.package, steps=steps)[0]
                before, saved, loaded, *later = result['roteiro']
                self.assertEqual((saved, loaded), ('', ''))
                self.assertTrue(before['mara'][phase], before['mara'])
                for state in later:
                    for name in ROUTINES:
                        for field in ('regra', 'serial', 'ordem', 'andando', 'concluida'):
                            self.assertEqual(state[name][field], before[name][field], (name, field))
                for name, line in whole.items():
                    again = result['linha'][name]
                    parts = [[(part['posto'], part['regra'], part['serial']) for part in one] for one in (line, again)]
                    self.assertEqual(*parts, name)
                    for old, new in zip(line, again):
                        self.assertAlmostEqual(old['de'], new['de'], delta=60, msg=(name, old, new))

    def test_reabrir_sem_o_perfil_ou_com_outra_revisao(self):
        at = tick(20, 34, 45)
        everyone, others = set(ROUTINES), set(ROUTINES) - {'mara'}
        # Pacote de agora, quem tem perfil nele e quem continua com a mesma revisão.
        cases = {
            'pacote retirado': (None, set(), set()),
            'perfil removido': (cognition(sorted(others)), others, others),
            'outros números': (cognition(patience=1.5), everyone, set()),
            'traço e regra a mais': (cognition(more=True), everyone, set()),
        }
        for label, (package, guided, kept) in cases.items():
            with self.subTest(label=label):
                steps = [dict(tick=at, verbo='estado'), dict(tick=at, verbo='salvar'),
                         dict(tick=at, verbo='recarregar', pacote=package), dict(tick=at, verbo='estado'),
                         dict(tick=at + FPS, verbo='estado')]
                result = self.night(self.EVENING, package=self.package, steps=steps)[0]
                before, saved, loaded, reopened, later = result['roteiro']
                self.assertEqual((saved, loaded), ('', ''))
                self.assertTrue(before['mara']['andando'], before['mara'])
                for name in ROUTINES:
                    self.assertEqual(reopened[name]['pes'], before[name]['pes'], name)
                    self.assertEqual(reopened[name]['serial'], before[name]['serial'] if name in kept else 0, name)
                    self.assertEqual(bool(later[name]['regra']), name in guided, name)
                    after = [part for part in result['linha'][name] if part['de'] > reopened['hora'] + CLOCK]
                    self.assertEqual({bool(part['regra']) for part in after}, {name in guided}, name)
                    self.assertGreaterEqual(shifts(after), 2, name)
                down, _ = rest(result['linha']['nilo'])
                # Da hora de dormir, se ele já está em cima, à chegada de quem vem do térreo.
                self.assertGreaterEqual(down, hour(ROUTINES['nilo'][2], result['linha']['nilo']))
                self.assertLessEqual(down, hour(self.BEDTIMES['nilo'][0], result['linha']['nilo']) + 300)

    def test_save_de_versao_futura_recusa_sem_tocar_na_partida(self):
        at = tick(20, 34, 45)
        whole = self.night(200, package=self.package)[0]['linha']
        # Com o perfil de agora e sem ele: a versão é conferida antes de descartar a decisão do corpo emprestado.
        for label, change in (('com perfil', {}), ('sem perfil', dict(pacote=None))):
            with self.subTest(label=label):
                steps = [dict(tick=at, verbo='estado'), dict(tick=at, verbo='salvar'),
                         dict(tick=at, verbo='adulterar', campo='/blueprints/npcs/A~1npc~1mara/cognicao/formato', valor=2),
                         dict(tick=at, verbo='arquivo'), dict(tick=at, verbo='recarregar') | change,
                         dict(tick=at, verbo='arquivo'), dict(tick=at, verbo='estado')]
                result = self.night(200, package=self.package, steps=steps)[0]
                before, saved, file, refusal, untouched, after = result['roteiro']
                self.assertEqual(saved, '')
                mind = json.loads(file)['blueprints']['npcs']['A/npc/mara']['cognicao']
                self.assertEqual((mind['formato'], mind['emprestado']), (2, True))
                self.assertIn('A/npc/mara.cognicao.formato: versão desconhecida', refusal)
                self.assertIn('A partida atual foi mantida.', refusal)
                self.assertEqual(untouched, file)
                self.assertEqual(after, before)
                self.assertEqual(result['linha'], whole)

    def test_pacote_invalido_mantem_a_rotina_e_diz_o_motivo(self):
        plain, _ = self.night(225)
        broken, said = self.night(225, package=b'{"formato": 3}')
        self.assertEqual(broken['linha'], plain['linha'])
        self.assertIn('inteligencia.vig recusado: ', said)


if __name__ == '__main__':
    unittest.main()
