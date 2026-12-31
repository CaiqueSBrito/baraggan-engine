"""Simulação de criaturas (creature.cpp) numa sala sintética, com espécies feitas só de JSON.

Compila `creature_probe.cpp` em pasta temporária com o compilador e as opções da build existente.
"""
import json
import math
import os
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory
import unittest

import probes
import project
import species_schema as schema

SCENE = Path(__file__).resolve().parent
ENGINE = SCENE.parent
SOURCES = ('src/actors/creature.cpp', 'src/actors/creature_species.cpp', 'src/world/navigation.cpp', 'src/audio/acoustics.cpp',
           'src/gameplay/exploration.cpp', 'src/gameplay/playable.cpp', 'src/gameplay/footing.cpp', 'tests/native/creature_probe.cpp')
# Fontes do blueprint: src/blueprint/blueprint*.cpp e os nós src/blueprint/nodes/*.cpp, em ordem e relativas à engine.
BLUEPRINT = tuple(sorted(
    [*(p.relative_to(ENGINE).as_posix() for p in (ENGINE / 'src/blueprint').glob('blueprint*.cpp')),
     *(p.relative_to(ENGINE).as_posix() for p in (ENGINE / 'src/blueprint/nodes').glob('*.cpp')),
     'src/intelligence/decision.cpp', 'src/intelligence/package.cpp']))


def compile_probe(folder, sources=SOURCES, flags=(), libraries=()):
    """Compila o banco de prova; pula se não há build de onde tirar o comando."""
    env = probes.environment()
    command = probes.template('CMakeFiles/vigilia-engine.dir/src/app/main.cpp.o', env)
    command.remove('-O3')
    command += [*flags, '-O1', '-ffunction-sections', '-fdata-sections']
    objects = probes.compile_all(folder, [(command, source) for source in sources], env)
    # Da exploração só entra a consulta de cômodo: o ligador descarta o resto e o que ele pediria.
    subprocess.run([command[0], '-Wl,--gc-sections', '-Wl,--wrap=_Znwm', *objects, *libraries, '-o', folder / 'probe'],
                   env=env, check=True)
    return folder / 'probe'


def part(ident, resistance=1., **extra):
    return dict(id=ident, nome=ident, resistencia=resistance, **extra)


def needs(kind, target, factor=None):
    return dict(tipo=kind, alvo=target, efeito='para' if factor is None else 'enfraquece', fator=factor or 0.)


def sense(ident, reach=9., threshold=.05, angle=360., through=True, medium='corpo'):
    return dict(id=ident, meio=medium, alcance=reach, limiar=threshold, angulo=angle, atravessa=through)


def attack(ident='bote', **extra):
    return dict(id=ident, nome=ident, tipo='ataque', liberada=True, alcance=1.5, preparo=.3, duracao=.3, recuo=.4,
                recarga=3., dano=.4, arco=.2) | extra


def acts(*rows):
    return [dict(quando=when, fazer=action, ritmo=1.) for when, action in rows]


def hound(**mind):
    """Espécie com corpo: vê, ouve, morde com a cabeça e varre com a cauda."""
    return dict(
        formato=1, id='cao', nome='Cão', base=dict(classe='corporeo', inteligencia=4),
        corpo=dict(tipo='corpo', modelo=dict(altura=.8, raio=.2), vida=5., partes=[
            part('cabeca', dependem=[needs('sentido', 'visao'), needs('habilidade', 'bote', .5)]),
            part('perna', dependem=[needs('deslocamento', 'chao', .5)]),
            part('cauda', arranca=True, dependem=[needs('habilidade', 'varrida')]),
            part('coracao', letal=True)]),
        movimento=dict(deslocamentos=dict(chao=dict(velocidade=2.)), passada=.5),
        mente=dict(sentidos=[sense('visao', through=False), sense('audicao')],
                   memoria=dict(guarda=['som', 'posicao'], segundos=2.),
                   comportamentos=acts(('presenca', 'cacar'), ('som', 'investigar_som'))) | mind,
        habilidades=[attack(), attack('varrida', alcance=1.)])


def whisper():
    """Espécie sem corpo: surge no escuro, some na luz e só a luz a fere."""
    return dict(
        formato=1, id='sussurro', nome='Sussurro', base=dict(classe='incorporeo', inteligencia=1),
        corpo=dict(tipo='manifestacao', modelo=dict(altura=1.2, raio=.2), vida=4., estagios=[
            dict(id='nevoa', nome='Névoa', resistencia=1., surge=dict(condicao='escuro', valor=.2),
                 termina=dict(condicao='tempo', valor=1.), afeta=['luz']),
            dict(id='vulto', nome='Vulto', resistencia=1., surge=dict(condicao='sempre'),
                 termina=dict(condicao='luz', valor=.6), afeta=['luz', 'sol'], habilidades=['toque'])]),
        movimento=dict(deslocamentos=dict(chao=dict(velocidade=1.)), passada=.5),
        mente=dict(sentidos=[sense('emocoes', medium='vulto')], memoria=dict(guarda=[], segundos=0.),
                   comportamentos=acts(('presenca', 'aproximar'))),
        habilidades=[attack('toque', sentido='emocoes', pd=1)])


def climber(**gaits):
    """Bicho pequeno que vai até o barulho; `gaits` são metros por segundo."""
    return dict(
        formato=1, id='osga', nome='Osga', base=dict(classe='corporeo', inteligencia=1),
        corpo=dict(tipo='corpo', modelo=dict(altura=.2, raio=.12), vida=5., partes=[
            part('ventosas', dependem=[needs('deslocamento', name) for name in ('parede', 'teto') if name in gaits]),
            part('asas', dependem=[needs('deslocamento', 'voo')] if 'voo' in gaits else [])]),
        movimento=dict(deslocamentos={name: dict(velocidade=speed) for name, speed in gaits.items()}, passada=.5),
        mente=dict(sentidos=[sense('audicao', reach=20.)], memoria=dict(guarda=['som'], segundos=60.),
                   comportamentos=acts(('som', 'investigar_som'))))


def watcher(**mind):
    """Espécie que vê com o olho e morde com braço e ponta."""
    return dict(
        formato=1, id='vigia', nome='Vigia', base=dict(classe='corporeo', inteligencia=4),
        corpo=dict(tipo='corpo', modelo=dict(altura=.8, raio=.2), vida=5., partes=[
            part('olho'), part('braco'), part('ponta'), part('coracao', letal=True)]),
        movimento=dict(deslocamentos=dict(chao=dict(velocidade=2.)), passada=.5),
        mente=dict(sentidos=[sense('visao', medium='olho'), sense('audicao')],
                   memoria=dict(guarda=['som', 'posicao'], segundos=2.),
                   comportamentos=acts(('presenca', 'cacar'), ('som', 'investigar_som'))) | mind,
        habilidades=[attack(partes=['braco', 'ponta'])])

def chasm():
    """Dois patamares sobre um porão, com um vão de 2 m entre eles. Paredes e piso param no vão; só o teto segue.

    Corpos: 0 a 3 são as paredes dos patamares, 4 e 5 as dos fundos. Laje 3 é o teto do vão.
    """
    walls = [[x, 0, z, x + 3, 5.84, z + .1] for x in (-4, 1) for z in (-2.1, 2)]
    return dict(corpos=[*walls, [-4.1, 0, -2.1, -4, 5.84, 2.1], [4, 0, -2.1, 4.1, 5.84, 2.1]],
                lajes=[[-4.1, -2.1, 4.1, 2.1, -.12, 0], [-4, -2, -1, 2, 2.84, 3], [1, -2, 4, 2, 2.84, 3],
                       [-1, -2.1, 1, 2.1, 5.84, 5.94], [-4.1, -2.1, -1, 2.1, 5.84, 5.94], [1, -2.1, 4.1, 2.1, 5.84, 5.94]],
                zonas=[[-4.1, -2.1, 4.1, 2.1, 0], [-4.1, -2.1, 4.1, 2.1, 3]])


def angle(a, b):
    return 2 * math.acos(min(1., abs(sum(x * y for x, y in zip(a, b)))))


def being(species, position=(-4, 0, 0), **extra):
    return dict(id=f'{species}-1', especie=species, posicao=list(position), direcao=90., ferimentos={}, memoria=[],
                traumas=[], adaptacoes=[], territorio=None, hospedeiro=None) | extra


def someone(x, z, ident=0, **emits):
    return dict(id=ident, ponto=[x, .9, z], emite=emits or dict(visao=1.))


def hurt(target, amount, agent='tiro', who=0):
    return dict(op='ferir', parte=target, dano=amount, agente=agent, criatura=who)


class CreatureTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.root = Path(folder.name)
        cls.probe = compile_probe(cls.root)

    def play(self, species, steps, beings=None, reload=False, room=None):
        """Roda o roteiro; `species` é uma ficha ou uma lista delas."""
        files = {}
        for sheet in species if isinstance(species, list) else [species]:
            files[sheet['id']] = self.root / f'{sheet["id"]}.json'
            files[sheet['id']].write_text(json.dumps(schema.validate(sheet)))
        beings = [being(ident) for ident in files] if beings is None else beings
        script = dict(criaturas=[b | dict(especie=str(files[b['especie']])) for b in beings], passos=steps,
                      recarregar=reload) | (dict(sala=room) if room else {})
        run = subprocess.run([self.probe], input=json.dumps(script), capture_output=True, text=True)
        if run.returncode:
            raise ValueError(run.stderr.strip())
        return json.loads(run.stdout)

    def frames(self, *args, who=0, **options):
        return [frame[who] for frame in self.play(*args, **options)['quadros']]

    def events(self, frames, kind):
        return [event for frame in frames for event in frame['eventos'] if event['tipo'] == kind]

    def distance(self, frame, x, z):
        return math.hypot(frame['pes'][0] - x, frame['pes'][2] - z)

    def test_weather_changes_a_route_only_for_the_matching_sense(self):
        floor = [-8, -8, 8, 8, -.2, 0]
        street = dict(corpos=[], lajes=[floor], zonas=[])
        sheltered = dict(corpos=[], lajes=[floor, [-8, -8, 8, 8, 3, 3.15]], zonas=[])

        def observe(organ, emission, climate, room=street):
            when, conduct = ('som', 'investigar_som') if organ['id'] in ('audicao', 'vibracao') else ('presenca', 'aproximar')
            species = hound(sentidos=[organ], memoria=dict(guarda=[], segundos=0.),
                            comportamentos=acts((when, conduct)))
            species['corpo']['partes'] = [part('cabeca', dependem=[needs('sentido', organ['id'])])]
            step = dict(clima=climate, presencas=[someone(3, 0, **{organ['id']: emission})])
            return self.frames(species, [step], room=room)[0]

        def detected(frame, sense_id):
            self.assertEqual([p['sentido'] for p in frame['percebe']], [sense_id])
            self.assertEqual(frame['decisao'], 'investigar_som' if sense_id in ('audicao', 'vibracao') else 'aproximar')

        def missed(frame):
            self.assertFalse(frame['percebe'])
            self.assertEqual(frame['decisao'], 'rotina')

        smell = sense('olfato', reach=10., threshold=.19)
        detected(observe(smell, .5, dict(ventoX=-8)), 'olfato')
        missed(observe(smell, .5, dict(ventoX=8)))

        vibration = sense('vibracao', reach=10., threshold=.05)
        vibration_upwind = observe(vibration, .5, dict(ventoX=-8, chuva=1))
        vibration_downwind = observe(vibration, .5, dict(ventoX=8, chuva=1))
        detected(vibration_upwind, 'vibracao')
        detected(vibration_downwind, 'vibracao')
        self.assertAlmostEqual(vibration_upwind['percebe'][0]['forca'],
                               vibration_downwind['percebe'][0]['forca'])

        hearing = sense('audicao', reach=10., threshold=.12)
        dry_hearing = observe(hearing, .45, dict(ventoX=-8))
        dry_hearing_reverse = observe(hearing, .45, dict(ventoX=8))
        detected(dry_hearing, 'audicao')
        detected(dry_hearing_reverse, 'audicao')
        self.assertEqual(dry_hearing['percebe'], dry_hearing_reverse['percebe'])
        missed(observe(hearing, .45, dict(chuva=1)))
        detected(observe(hearing, .45, dict(chuva=1), sheltered), 'audicao')

        sight = sense('visao', reach=20., threshold=.12, through=False)
        clear_sight = observe(sight, .7, dict(ventoX=-8, visibilidade=1500))
        clear_sight_reverse = observe(sight, .7, dict(ventoX=8, visibilidade=1500))
        detected(clear_sight, 'visao')
        detected(clear_sight_reverse, 'visao')
        self.assertEqual(clear_sight['percebe'], clear_sight_reverse['percebe'])
        missed(observe(sight, .7, dict(visibilidade=6)))
        detected(observe(sight, .7, dict(visibilidade=6), sheltered), 'visao')

    def test_two_species_made_of_data_share_the_room(self):
        run = self.play([hound(), whisper()], [
            dict(vezes=60, luz=.1, presencas=[someone(-1, 0, emocoes=1., visao=1.)]),
            dict(vezes=30, luz=.9)], [being('cao', (-4, 0, -1)), being('sussurro', (-4, 0, 2))])
        dog, ghost = ([frame[i] for frame in run['quadros']] for i in (0, 1))
        self.assertEqual(dog[5]['decisao'], 'cacar')
        self.assertIn('bote', [e['habilidade'] for e in self.events(dog, 'contato')])
        stages = [frame['estagio'] for frame in ghost]
        self.assertEqual([stages[0], stages[59]], ['nevoa', 'vulto'])
        # O sentido nasce no vulto: na névoa ela ainda não percebe ninguém.
        self.assertFalse(any(frame['percebe'] for frame in ghost if frame['estagio'] == 'nevoa'))
        self.assertEqual(ghost[50]['decisao'], 'aproximar')
        self.assertLess(ghost[59]['pes'][2], ghost[0]['pes'][2])
        self.assertNotEqual(ghost[-1]['estagio'], 'vulto')

    def test_pellets_that_add_up_to_the_whole_life_kill(self):
        # Nove nonos de 1,0 somam um pouco menos que 1,0 no jogo.
        species = hound() | dict(id='fragil')
        species['corpo'] = species['corpo'] | dict(vida=1., partes=[part('tronco')])
        shot = self.frames(species, [dict(acoes=[hurt('tronco', 1 / 9)] * 9)])[-1]
        self.assertFalse(shot['viva'])

    def test_bodiless_is_only_hurt_by_what_affects_the_stage(self):
        shots = self.frames(whisper(), [dict(luz=.1), dict(luz=.1, acoes=[hurt('', 9.)])])
        self.assertEqual([shots[-1]['vida'], shots[-1]['estagio']], [4., 'nevoa'])
        light = self.frames(whisper(), [dict(luz=.1), dict(luz=.1, acoes=[dict(op='expor', agente='luz', segundos=1.,
                                                                             criatura=0)])])
        self.assertEqual([e['estagio'] for e in self.events(light, 'perda')], ['nevoa'])
        self.assertTrue(light[-1]['viva'])
        self.assertEqual(light[-1]['vida'], 3.)

    def test_losing_a_part_changes_only_what_depends_on_it(self):
        steps = [dict(vezes=45, presencas=[someone(4, 2, visao=1., audicao=1.)])]
        whole = self.frames(hound(), steps)
        maimed = {name: self.frames(hound(), [dict(steps[0], acoes=[hurt(name, 1.)])])
                  for name in ('cabeca', 'perna', 'cauda')}

        def state(frame):
            return dict(frame['sentidos'], **frame['poderes'])
        full = dict(visao=1., audicao=1., bote=1., varrida=1.)
        self.assertEqual(state(whole[0]), full)
        self.assertEqual(state(maimed['cabeca'][0]), full | dict(visao=0., bote=.5))
        self.assertEqual(state(maimed['perna'][0]), full)
        self.assertEqual(state(maimed['cauda'][0]), full | dict(varrida=0.))

        def path(frames):
            return sum(math.dist(a['pes'], b['pes']) for a, b in zip(frames, frames[1:]))
        self.assertAlmostEqual(path(maimed['perna']) / path(whole), .5, places=2)
        self.assertEqual([f['pes'] for f in maimed['cauda']], [f['pes'] for f in whole])
        self.assertFalse(self.frames(hound(), [dict(acoes=[hurt('coracao', 1.)])])[0]['viva'])

    def test_reloading_every_step_changes_nothing(self):
        species = hound()
        species['corpo'] |= dict(mutacoes=[
            dict(id='muda', nome='Muda', causa='tempo', estado='viva', segundos=2., transicao=.5, retira=['cabeca'],
                 acrescenta=['garra'], libera=['rasgo'])])
        species['corpo']['partes'].append(part('garra'))
        species['habilidades'] += [
            attack('rasgo', liberada=False, partes=['garra'], alcance=2.),
            dict(id='refaz', nome='Refaz', tipo='regeneracao', liberada=True,
                 regenera=dict(parte='cauda', segundos=1.5, vida=.5))]
        steps = [dict(vezes=20, presencas=[someone(2, 2)], ruidos=[dict(ponto=[3, 1, 0], forca=.9)]),
                 dict(vezes=30, presencas=[someone(1, 2)], acoes=[hurt('cauda', 1.)]),
                 dict(vezes=60, presencas=[someone(-1, 1.5)]),
                 dict(vezes=80, ruidos=[dict(ponto=[3, 1, -1], forca=.8)])]
        kept, reloaded = (self.play(species, steps, reload=reload) for reload in (False, True))
        frames = [frame[0] for frame in kept['quadros']]
        # O roteiro precisa mesmo passar por ataque, mutação e regeneração.
        self.assertEqual([e['valor'] for e in self.events(frames, 'mutacao')], [0., 1.])
        self.assertTrue(self.events(frames, 'anuncio'))
        self.assertNotIn('cauda', frames[21]['usaveis'])
        self.assertIn('cauda', frames[-1]['usaveis'])
        self.assertEqual(kept['quadros'], reloaded['quadros'])
        self.assertEqual(kept['estados'], reloaded['estados'])

    def test_reloading_keeps_the_stages(self):
        steps = [dict(vezes=50, luz=.1, presencas=[someone(-2.5, 0, emocoes=1.)]),
                 dict(vezes=20, luz=.7, presencas=[someone(-2.5, 0, emocoes=1.)]), dict(vezes=40, luz=.1)]
        kept, reloaded = (self.play(whisper(), steps, reload=reload) for reload in (False, True))
        frames = [frame[0] for frame in kept['quadros']]
        self.assertTrue(self.events(frames, 'contato'))
        self.assertGreater(len(self.events(frames, 'estagio')), 3)
        self.assertEqual([kept['quadros'], kept['estados']], [reloaded['quadros'], reloaded['estados']])

    def test_reloading_keeps_routine_habits_and_plans(self):
        species = hound(
            sentidos=[sense('visao'), sense('audicao')],
            memoria=dict(guarda=list(schema.KEEPS), segundos=2.),
            rotina=[dict(acao='rondar', segundos=3.), dict(acao='voltar', segundos=2.)],
            comportamentos=acts(('sempre', 'aprender_habitos'), ('ferida', 'esconder'), ('sempre', 'preparar_plano'),
                                ('presenca', 'provocar_teste'), ('som', 'investigar_pistas'), ('sempre', 'rotina')))
        places = [(3, 2), (3, -1), (-3, 2), (3, 2), (3, -1)]
        steps = [step for x, z in places for step in (dict(vezes=40, presencas=[someone(x, z, visao=1., audicao=.8)]),
                                                      dict(vezes=60))]
        steps.append(dict(vezes=40, acoes=[hurt('perna', 1.)], presencas=[someone(3, -1)]))
        kept, reloaded = (self.play(species, steps, reload=reload) for reload in (False, True))
        done = {frame[0]['decisao'] for frame in kept['quadros']}
        self.assertLessEqual({'preparar_plano', 'provocar_teste', 'investigar_pistas', 'esconder', 'rotina'}, done)
        self.assertEqual(kept, reloaded | dict(alocacoes=kept['alocacoes']))

    def crossing(self, species, *extra, first=300, reload=False, start=(-3, 3, 0)):
        """Vai de um patamar ao outro atrás de um barulho."""
        steps = [dict(vezes=first, ruidos=[dict(ponto=[3, 3.1, 0], forca=.9)]), *extra]
        return self.play(species, steps, [being(species['id'], start)], reload, chasm())

    def grounds(self, frames):
        """Sequência de apoios sem repetição."""
        names = ['parede' if abs(f['apoio'][1]) < .7 else 'chao' if f['apoio'][1] > 0 else 'teto' for f in frames]
        return [name for i, name in enumerate(names) if not i or name != names[i - 1]]

    def smooth(self, frames, speed):
        for a, b in zip(frames, frames[1:]):
            self.assertLessEqual(math.dist(a['pes'], b['pes']), speed / 30 + 1e-3)
            self.assertLessEqual(angle(a['giro'], b['giro']), 8 / 30 + 1e-2)

    def test_wall_and_ceiling_cross_what_the_floor_does_not(self):
        frames = [f[0] for f in self.crossing(climber(chao=1.5, parede=1.2, teto=1.6))['quadros']]
        self.assertEqual(self.grounds(frames), ['chao', 'parede', 'teto', 'parede', 'chao'])
        self.assertEqual(self.grounds(self.events(frames, 'ruido')), ['chao', 'parede', 'teto', 'parede', 'chao'])
        self.assertLess(math.dist(frames[-1]['pes'], (3, 3, 0)), .1)
        self.smooth(frames, 1.6)
        for f in frames:
            x, y, z, w = f['giro']
            if self.grounds([f]) == ['chao'] and abs(x) + abs(z) < 1e-6:
                self.assertAlmostEqual(angle(f['giro'], (0, math.sin(f['yaw'] / 2), 0, math.cos(f['yaw'] / 2))), 0, places=3)
        over = next(f for f in frames if f['apoio'][1] < -.9 and abs(f['pes'][0]) < .2)
        x, y, z, w = over['giro']
        self.assertAlmostEqual(over['pes'][1], 5.84, places=2)
        self.assertGreater(2 * (x * z + w * y), .9)          # A frente aponta para o outro lado.
        self.assertLess(1 - 2 * (x * x + z * z), -.9)        # O alto do corpo aponta para baixo.

    def test_only_owned_gaits_are_used(self):
        for gaits in (dict(chao=1.5), dict(chao=1.5, teto=1.6)):
            with self.subTest(gaits):                       # O teto não encosta no chão: sem parede não há como subir.
                frames = [f[0] for f in self.crossing(climber(**gaits))['quadros']]
                self.assertEqual(self.grounds(frames), ['chao'])
                self.assertLess(max(f['pes'][0] for f in frames), -.8)
        # Só com chão e parede dá a volta por fora, sem nunca se pendurar.
        frames = [f[0] for f in self.crossing(climber(chao=1.5, parede=1.2), first=400)['quadros']]
        self.assertEqual(set(self.grounds(frames)), {'chao', 'parede'})
        self.assertLess(math.dist(frames[-1]['pes'], (3, 3, 0)), .1)

    def test_the_faster_gait_wins_the_route(self):
        room = chasm()
        room['lajes'].insert(1, [-1, -2, 1, 2, 2.84, 3])     # Sem vão: o chão também chega.
        room['corpos'] += [[-1, 0, z, 1, 5.84, z + .1] for z in (-2.1, 2)]
        noise = [dict(vezes=400, ruidos=[dict(ponto=[3, 3.1, 0], forca=.9)])]
        for speeds, expected in ((dict(chao=1.5, parede=1.2, teto=1.2), ['chao']),
                                 (dict(chao=.5, parede=2.), ['chao', 'parede', 'chao'])):
            with self.subTest(speeds):
                frames = self.frames(climber(**speeds), noise, beings=[being('osga', (-3, 3, 0))], room=room)
                self.assertEqual(self.grounds(frames), expected)
                self.assertLess(math.dist(frames[-1]['pes'], (3, 3, 0)), .1)

    def test_flight_goes_over_what_blocks_the_floor(self):
        room = chasm()
        room['lajes'].insert(1, [-1, -2, 1, 2, 2.84, 3])
        room['corpos'].append([-.1, 3, -2, .1, 4.6, 2])      # Muro de parede a parede.
        noise = [dict(vezes=240, ruidos=[dict(ponto=[3, 3.1, 0], forca=.9)])]
        frames = self.frames(climber(chao=1.5, voo=2.), noise, beings=[being('osga', (-3, 3, 0))], room=room)
        self.assertGreater(max(f['pes'][1] for f in frames), 4.6)
        self.assertLess(math.dist(frames[-1]['pes'], (3, 3, 0)), .1)
        self.assertEqual(self.grounds(frames), ['chao'])
        self.smooth(frames, 2.)
        grounded = self.frames(climber(chao=1.5), noise, beings=[being('osga', (-3, 3, 0))], room=room)
        self.assertLess(max(f['pes'][0] for f in grounded), 0)

    def test_a_flyer_stuck_in_a_solid_gets_out(self):
        room = chasm()
        room['corpos'].append([-3.4, 4.6, -.4, -2.6, 5, .4])  # Verga na altura da cabeça.
        noise = [dict(vezes=240, ruidos=[dict(ponto=[3, 3.1, 0], forca=.9)])]
        species = climber(chao=1.5, voo=2.)
        start = [-3, 4.6 - species['corpo']['modelo']['altura'] / 2, 0]
        frames = self.frames(species, noise, beings=[being('osga', start)], room=room)
        self.assertEqual(frames[0]['decisao'], 'Cair')
        self.assertLess(math.dist(frames[-1]['pes'], (3, 3, 0)), .1)

    def test_losing_the_part_drops_it_and_spares_the_other_gaits(self):
        species = climber(chao=1.5, parede=1.2, teto=1.6)
        before = [f[0] for f in self.crossing(species, first=160)['quadros']]
        above = next(i for i, f in enumerate(before) if f['apoio'][1] < -.9 and abs(f['pes'][0]) < .3)
        frames = [f[0] for f in self.crossing(species, dict(vezes=60, acoes=[hurt('ventosas', 1.)]), first=above)['quadros']]
        self.assertEqual(frames[above]['decisao'], 'Cair')
        self.smooth(frames[:above + 3], 1.6 + .7)            # Solta sem saltar.
        self.assertAlmostEqual(frames[-1]['pes'][1], 0, places=2)  # O porão, sob o vão.
        self.assertEqual(frames[-1]['apoio'], [0, 1, 0])
        self.assertNotEqual(frames[-1]['decisao'], 'Cair')
        # Quem também voa não cai.
        winged = climber(chao=1.5, parede=1.2, teto=1.2, voo=.2)
        held = [f[0] for f in self.crossing(winged, dict(vezes=60, acoes=[hurt('ventosas', 1.)]), first=above)['quadros']]
        self.assertGreater(held[-1]['pes'][1], 4)
        grounded = [f[0] for f in self.crossing(winged, dict(vezes=60, acoes=[hurt('ventosas', 1.), hurt('asas', 1.)]),
                                                first=above)['quadros']]
        self.assertAlmostEqual(grounded[-1]['pes'][1], 0, places=2)

    def test_a_breach_invalidates_the_route(self):
        species = climber(chao=1.5, parede=1.2, teto=1.6)
        frames = [f[0] for f in self.crossing(species, first=300)['quadros']]
        wall = next(i for i, f in enumerate(frames) if self.grounds([f]) == ['parede'] and f['pes'][1] > 4)
        body = 0 if frames[wall]['pes'][2] < 0 else 1
        side = 4 if frames[wall]['pes'][0] < -3.9 else body
        fallen = [f[0] for f in self.crossing(species, dict(vezes=40, remover=[side]), first=wall)['quadros']]
        self.assertEqual(fallen[wall]['decisao'], 'Cair')
        self.assertAlmostEqual(fallen[wall + 25]['pes'][1], 3, places=1)
        # Sem o teto sob ela, cai no porão e refaz o caminho por onde ainda há parede.
        above = next(i for i, f in enumerate(frames) if f['apoio'][1] < -.9 and abs(f['pes'][0]) < .1)
        again = [f[0] for f in self.crossing(species, dict(vezes=300, romper=3), first=above)['quadros']]
        self.assertEqual(again[above]['decisao'], 'Cair')
        self.assertAlmostEqual(again[above + 40]['pes'][1], 0, places=2)
        self.assertLess(math.dist(again[-1]['pes'], (3, 3, 0)), .1)
        # Um rombo adiante, antes de ela chegar lá: muda de rota sem pisar no que não existe mais.
        warned = [f[0] for f in self.crossing(species, dict(vezes=460, romper=3), first=20)['quadros']]
        self.assertNotIn('Cair', [f['decisao'] for f in warned])
        self.assertLess(math.dist(warned[-1]['pes'], (3, 3, 0)), .1)

    def test_reloading_on_the_wall_and_while_falling(self):
        species = climber(chao=1.5, parede=1.2, teto=1.6)
        extra = [dict(vezes=70, acoes=[hurt('ventosas', 1.)])]
        kept, reloaded = (self.crossing(species, *extra, first=150, reload=reload) for reload in (False, True))
        frames = [f[0] for f in kept['quadros']]
        self.assertLessEqual({'parede', 'teto'}, set(self.grounds(frames)))
        self.assertIn('Cair', [f['decisao'] for f in frames])
        self.assertEqual([kept['quadros'], kept['estados']], [reloaded['quadros'], reloaded['estados']])

    def test_investigating_round_a_corner_over_a_slick_takes_longer(self):
        # Parede de x -4 a 1: a ponta em x 1 é a quina, e a mancha de slip 1 a cobre.
        room = dict(corpos=[[-4, 0, -.1, 1, 1.5, .1]], lajes=[[-5, -5, 5, 5, -.12, 0]], zonas=[[-5, -5, 5, 5, 0]])
        slick = [[1, 0, 0, 1.5, 1.]]

        def chase(pace, slicks=()):
            species = hound(comportamentos=[dict(quando='som', fazer='investigar_som', ritmo=pace)])
            steps = [dict(vezes=240, presencas=[someone(3, 2, audicao=1.)])]
            return self.frames(species, steps, beings=[being('cao', (-3, 0, -2))], room=room | dict(manchas=slicks))

        def arrival(frames):
            return next((i for i, frame in enumerate(frames) if self.distance(frame, 3, 2) < .5), None)

        def passing(frames):
            # Onde o pé cruza z = 0: depois da ponta da parede, do lado de x > 1.
            for a, b in zip(frames, frames[1:]):
                if a['pes'][2] < 0 <= b['pes'][2]:
                    return (a['pes'][0] + b['pes'][0]) / 2
            return None

        dry, wet = chase(2.2), chase(2.2, slick)
        self.assertEqual(dry[10]['decisao'], 'investigar_som')
        self.assertIsNotNone(arrival(dry))
        self.assertIsNotNone(arrival(wet))
        self.assertGreater(passing(dry), 1.)
        self.assertGreater(passing(wet), 1.)
        self.assertGreater(arrival(wet), arrival(dry))
        self.assertEqual(wet, chase(2.2, slick))
        self.assertEqual(chase(1.), chase(1., slick))

    def test_noise_does_not_turn_a_heard_body_into_a_target(self):
        species = hound(memoria=dict(guarda=['som', 'posicao', 'ameaca', 'habito'], segundos=2.),
                        comportamentos=acts(('presenca', 'reconhecer_ameaca'), ('presenca', 'cacar'), ('som', 'investigar_som')))
        for strength in (.3, .8):
            with self.subTest(strength=strength):
                frames = self.frames(species, [dict(vezes=35, presencas=[someone(-2, 0, audicao=strength)])])
                self.assertEqual({f['decisao'] for f in frames}, {'investigar_som'})
                self.assertEqual({m['guarda'] for f in frames for m in f['memoria']}, {'som'})
                self.assertFalse(self.events(frames, 'anuncio'))
                self.assertLess(self.distance(frames[-1], -2, 0), self.distance(frames[0], -2, 0))

    def test_hidden_target_does_not_update_a_copied_point(self):
        species = hound(sentidos=[sense('visao', reach=5.25, angle=180., through=False)],
                        memoria=dict(guarda=['posicao'], segundos=2.),
                        comportamentos=acts(('visao', 'cacar')))
        room = dict(corpos=[[0, 0, -3, .4, 3, 3]], lajes=[[-9, -5, 6, 5, -.2, 0]], zonas=[])
        beings = [being('cao', (-1.5, 0, -2.75), direcao=0.),
                  being('cao', (-7, 0, -2.75), id='controle', direcao=0.)]
        p0, p3 = [-1.5, .75, -.75], [-2.5, .75, 1.25]
        token, hidden_ticks = 101, 65

        def show(point, **step):
            return dict(presencas=[dict(id=2, identidade=token, ponto=point, emite=dict(visao=1.))], **step)

        for hidden in ([2, 0, 1], [2, 0, -1]):
            with self.subTest(hidden=hidden):
                steps = [show(p0), show(hidden, vezes=hidden_ticks), show(p3, vezes=12)]
                observed, control = zip(*self.play(species, steps, beings=beings, room=room)['quadros'])
                seen, obscured, found = observed[0], observed[1:1+hidden_ticks], observed[1+hidden_ticks:]
                for frame, point in ((seen, p0), (found[0], p3)):
                    self.assertIn((token, 'visao', point),
                                  [(p['fonte'], p['sentido'], p['ponto']) for p in frame['percebe']])
                    self.assertEqual((frame['decisao'], frame['decisao_fonte'], frame['decisao_ponto']),
                                     ('cacar', token, point))

                self.assertFalse(any(f['percebe'] for f in obscured))
                self.assertFalse(any(f['percebe'] for f in control))
                self.assertEqual({f['decisao'] for f in control}, {'rotina'})
                search = [f for f in obscured if f['decisao'] == 'cacar']
                self.assertTrue(search)
                self.assertEqual([f['decisao'] for f in obscured],
                                 ['cacar'] * len(search) + ['rotina'] * (hidden_ticks - len(search)))
                self.assertEqual(obscured[-1]['decisao'], 'rotina')
                for frame in search:
                    self.assertEqual((frame['decisao_fonte'], frame['decisao_ponto']), (token, p0))
                # P0 exige avançar em z; P1 e P2 ficariam do outro lado, em x positivo.
                self.assertGreater(search[-1]['pes'][2] - seen['pes'][2], 1.)
                self.assertLess(max(abs(f['pes'][0] - seen['pes'][0]) for f in search), .05)
                self.assertLess(self.distance(search[-1], p0[0], p0[2]), .6)
                self.assertLess(found[-1]['pes'][0], obscured[-1]['pes'][0])

    def test_without_the_sense_it_does_not_go_to_the_player(self):
        steps = [dict(vezes=60, presencas=[someone(-1, 0)])]
        sighted = self.frames(hound(), steps)
        blind = self.frames(hound(), [dict(steps[0], acoes=[dict(op='retirar', sentido='visao', criatura=0)])])
        self.assertEqual(sighted[10]['decisao'], 'cacar')
        self.assertLess(self.distance(sighted[-1], -1, 0), 1.5)
        self.assertEqual({frame['decisao'] for frame in blind}, {'rotina'})
        self.assertEqual(blind[-1]['pes'], blind[0]['pes'])

    def test_vision_keeps_identity_after_slot_is_reused(self):
        species = hound(sentidos=[sense('visao', through=False)],
                        memoria=dict(guarda=['posicao', 'ameaca'], segundos=2.),
                        comportamentos=acts(('luz', 'reconhecer_ameaca')))
        a = dict(id=2, identidade=101, ponto=[-2, 1, 0], emite=dict(visao=1.))
        b = a | dict(identidade=102, ponto=[-2, 1, .75])
        returned = a | dict(id=3, ponto=[-1.5, 1, -.75])
        # Só a primeira aparição autoriza reconhecer uma ameaça nova.
        steps = [dict(luz=.9, presencas=[a]), dict(), dict(presencas=[b]), dict(presencas=[returned])]

        def fact(keep, source):
            return keep, 'visao', source['identidade'], source['ponto']

        a_facts = [fact('posicao', a), fact('ameaca', a)]
        b_position = fact('posicao', b)
        expected = [a_facts, a_facts, [*a_facts, b_position],
                    [fact('posicao', returned), fact('ameaca', returned), b_position]]
        for reload in (False, True):
            with self.subTest(reload=reload):
                frames = self.frames(species, steps, reload=reload)
                self.assertEqual(frames[0]['decisao'], 'reconhecer_ameaca')
                for index, (frame, source, facts) in enumerate(zip(frames, (a, None, b, returned), expected, strict=True)):
                    with self.subTest(step=index):
                        self.assertEqual([(p['sentido'], p['fonte'], p['ponto']) for p in frame['percebe']],
                                         [] if source is None else [('visao', source['identidade'], source['ponto'])])
                        self.assertCountEqual([(m['guarda'], m['sentido'], m['fonte'], m['ponto']) for m in frame['memoria']],
                                              facts)

    def test_senses_respect_walls_angle_range_and_threshold(self):
        def perceives(organ, x, z, **emits):
            return bool(self.frames(hound(sentidos=[organ, *([sense('audicao')] if organ['id'] != 'audicao' else
                                                             [sense('visao')])]),
                                    [dict(presencas=[someone(x, z, **emits)])])[0]['percebe'])
        near, wall = (-2, 0), (2, 0)
        eyes = sense('visao', through=False)
        self.assertTrue(perceives(eyes, *near, visao=1.))
        self.assertFalse(perceives(eyes, *wall, visao=1.))
        self.assertTrue(perceives(sense('visao'), *wall, visao=1.))
        narrow = sense('visao', angle=60.)
        self.assertTrue(perceives(narrow, *near, visao=1.))
        self.assertFalse(perceives(narrow, -4, 2, visao=1.))
        self.assertFalse(perceives(sense('visao', reach=1.), *near, visao=1.))
        self.assertFalse(perceives(sense('visao', threshold=.9), *near, visao=1.))
        ears = sense('audicao', threshold=.4)
        self.assertTrue(perceives(ears, *near, audicao=.7))
        self.assertFalse(perceives(ears, *wall, audicao=.7))

    def mutant(self, **cause):
        species = hound(comportamentos=[])
        species['corpo'] |= dict(
            formas=[dict(id='outra', nome='Outra', partes=['cabeca', 'cauda', 'coracao', 'asa'])],
            mutacoes=[dict(id='muda', nome='Muda', transicao=.2, forma='outra', acrescenta=['asa'],
                           libera=['varrida']) | cause])
        species['corpo']['partes'].append(part('asa'))
        species['habilidades'][1]['liberada'] = False
        return species

    def test_the_four_causes_of_mutation(self):
        eat = dict(op='alimentar', alimento='carne', quantidade=1., criatura=0)
        cases = {
            'perda': (dict(causa='perda', partes=['cauda', 'perna'], perdas=2),
                      [dict(acoes=[hurt('cauda', 1.)]), dict(vezes=20), dict(acoes=[hurt('perna', 1.)])]),
            'tempo': (dict(causa='tempo', estado='ferida', segundos=.5),
                      [dict(vezes=30), dict(acoes=[hurt('perna', .1)], vezes=10), dict(vezes=10)]),
            'alimentacao': (dict(causa='alimentacao', consome='carne', quantidade=2.),
                            [dict(acoes=[eat]), dict(acoes=[eat | dict(alimento='pão', quantidade=9.)]), dict(acoes=[eat])]),
            'exposicao': (dict(causa='exposicao', agente='sol', segundos=.5),
                          [dict(vezes=30), dict(sol=1., vezes=10), dict(sol=1., vezes=10)]),
        }
        for name, (cause, steps) in cases.items():
            with self.subTest(name):
                frames = self.frames(self.mutant(**cause), [*steps, dict(vezes=20)])
                before = sum(step.get('vezes', 1) for step in steps[:-1])
                self.assertFalse(self.events(frames[:before], 'mutacao'))
                self.assertEqual([e['valor'] for e in self.events(frames, 'mutacao')], [0., 1.])
                self.assertNotIn('asa', frames[0]['usaveis'])
                self.assertEqual([frames[0]['poderes']['varrida'], frames[-1]['poderes']['varrida']],
                                 [0., 0. if name == 'perda' else 1.])
                self.assertEqual(frames[-1]['forma'], 'outra')
                self.assertIn('asa', frames[-1]['usaveis'])
                self.assertNotIn('perna', frames[-1]['usaveis'])

    def test_a_corpse_can_come_back_changed(self):
        frames = self.frames(self.mutant(causa='tempo', estado='morta', segundos=1.),
                             [dict(acoes=[hurt('', 9.)], vezes=15), dict(vezes=40)])
        self.assertFalse(frames[14]['viva'])
        self.assertEqual([frames[-1]['viva'], frames[-1]['forma']], [True, 'outra'])

    def test_regrowth_costs_life(self):
        species = hound()
        species['habilidades'].append(dict(id='refaz', nome='Refaz', tipo='regeneracao', liberada=True,
                                           regenera=dict(parte='cauda', segundos=1., vida=.5)))
        frames = self.frames(species, [dict(acoes=[hurt('cauda', 1.)], vezes=20), dict(vezes=20)])
        self.assertNotIn('cauda', frames[19]['usaveis'])
        self.assertIn('cauda', frames[-1]['usaveis'])
        self.assertEqual(frames[-1]['vida'], 3.5)
        # Sem vida para pagar, a perda fica.
        poor = self.frames(species, [dict(acoes=[hurt('cauda', 4.6)], vezes=60)])
        self.assertNotIn('cauda', poor[-1]['usaveis'])
        self.assertAlmostEqual(poor[-1]['vida'], .4, places=5)

    def test_losing_the_organ_blinds_only_what_depends_on_it(self):
        frames = self.frames(watcher(), [dict(vezes=5), dict(acoes=[hurt('olho', 1.)], vezes=10)])
        self.assertEqual(frames[4]['sentidos'], dict(visao=1., audicao=1.))
        self.assertNotIn('olho', frames[-1]['usaveis'])
        self.assertEqual(frames[-1]['sentidos'], dict(visao=0., audicao=1.))

    def test_declared_loss_of_the_organ_does_what_the_author_chose(self):
        for factor, expected in ((None, 0.), (.5, .5)):
            with self.subTest(f'efeito {"para" if factor is None else "enfraquece"}'):
                species = watcher()
                species['corpo']['partes'][0] |= dict(dependem=[needs('sentido', 'visao', factor)])
                frames = self.frames(species, [dict(acoes=[hurt('olho', 1.)], vezes=10)])
                self.assertAlmostEqual(frames[-1]['sentidos']['visao'], expected)
                self.assertEqual(frames[-1]['sentidos']['audicao'], 1.)

    def test_a_skill_lasts_while_its_parts_do(self):
        alone = self.frames(watcher(), [dict(acoes=[hurt('braco', 1.)], vezes=10)])
        self.assertEqual(alone[-1]['poderes'], dict(bote=1.))
        both = self.frames(watcher(), [dict(acoes=[hurt('braco', 1.), hurt('ponta', 1.)], vezes=10)])
        self.assertEqual(both[-1]['poderes'], dict(bote=0.))
        species = watcher()
        species['corpo']['partes'][1] |= dict(dependem=[needs('habilidade', 'bote', .5)])
        declared = self.frames(species, [dict(acoes=[hurt('braco', 1.)], vezes=10)])
        self.assertAlmostEqual(declared[-1]['poderes']['bote'], .5)
        # Só o que depende da parte perdida muda.
        for frames in (alone, both, declared):
            self.assertEqual(frames[-1]['sentidos'], dict(visao=1., audicao=1.))

    def test_mutation_removing_the_organ_blinds_the_same_way(self):
        species = watcher()
        species['corpo'] |= dict(mutacoes=[
            dict(id='muda', nome='Muda', causa='tempo', estado='viva', segundos=.5, transicao=.5, retira=['olho'])])
        frames = self.frames(species, [dict(vezes=20), dict(vezes=40)])
        self.assertEqual(frames[10]['sentidos'], dict(visao=1., audicao=1.))
        self.assertEqual(frames[-1]['sentidos'], dict(visao=0., audicao=1.))

    def test_regrowth_brings_the_sense_back(self):
        species = watcher()
        species['habilidades'].append(dict(id='refaz', nome='Refaz', tipo='regeneracao', liberada=True,
                                           regenera=dict(parte='olho', segundos=1., vida=.5)))
        frames = self.frames(species, [dict(acoes=[hurt('olho', 1.)], vezes=20), dict(vezes=60)])
        self.assertEqual(frames[19]['sentidos']['visao'], 0.)
        self.assertEqual(frames[-1]['sentidos'], dict(visao=1., audicao=1.))

    def test_attack_is_announced_before_it_lands_and_can_be_dodged(self):
        species = hound()
        species['habilidades'][0] = attack(preparo=0., pd=2)
        frames = self.frames(species, [dict(vezes=60, presencas=[someone(-2, 0)])])
        kinds = [(i, e['tipo'], e['valor'], e['pd']) for i, f in enumerate(frames) for e in f['eventos']
                 if e['tipo'] in ('anuncio', 'contato')]
        self.assertEqual([k[1] for k in kinds[:2]], ['anuncio', 'contato'])
        self.assertGreaterEqual((kinds[1][0] - kinds[0][0]) / 30, .13)
        self.assertAlmostEqual(kinds[1][2], .4, places=5)
        self.assertEqual(kinds[1][3], 2)
        warned = kinds[0][0]
        away = self.frames(species, [dict(vezes=warned + 2, presencas=[someone(-2, 0)]),
                                     dict(vezes=20, presencas=[someone(2, 2)])])
        self.assertEqual(len(self.events(away, 'anuncio')), 1)
        self.assertFalse(self.events(away, 'contato'))

    def test_each_conduct_has_its_own_effect(self):
        keep = dict(guarda=list(schema.KEEPS), segundos=4.)

        def play(rows, steps, position=(-2, 0, 0), **mind):
            species = hound(sentidos=[sense('visao'), sense('audicao')], memoria=keep, comportamentos=acts(*rows)) | {}
            species['mente'] |= mind
            return self.frames(species, steps, beings=[being('cao', position)])
        watch = [dict(vezes=60, presencas=[someone(-3.5, 0)])]
        with self.subTest('evitar'):
            frames = play([('presenca', 'evitar')], watch)
            self.assertGreater(self.distance(frames[-1], -3.5, 0), self.distance(frames[0], -3.5, 0) + 1)
        with self.subTest('evitar a luz não exige saber de ninguém'):
            frames = play([('luz', 'evitar')], [dict(luz=.9, vezes=5)])
            self.assertEqual(frames[-1]['decisao'], 'rotina')  # Não há sombra na sala toda clara.
            frames = play([('luz', 'evitar')], [dict(luz=.9, sombra=True, vezes=90)], (-1, 0, 1.5))
            self.assertEqual(frames[0]['decisao'], 'evitar')
            self.assertGreater(frames[-1]['pes'][0], 0)
        with self.subTest('fugir_ferida'):
            frames = play([('ferida', 'fugir_ferida')], [dict(vezes=5), dict(acoes=[hurt('perna', .1)], vezes=60),
                                                       dict(vezes=130)])
            self.assertGreater(self.distance(frames[60], -2, 0), 1)
            self.assertEqual([frames[4]['decisao'], frames[60]['decisao'], frames[-1]['decisao']],
                             ['rotina', 'fugir_ferida', 'rotina'])
        with self.subTest('revidar'):
            frames = play([('ferida', 'revidar')], [dict(vezes=10, presencas=[someone(2, 2)]),
                                                  dict(vezes=90, acoes=[hurt('perna', .1)], presencas=[someone(2, 2)])])
            self.assertEqual(frames[9]['pes'], [-2, 0, 0])
            self.assertTrue(self.events(frames, 'contato'))
        with self.subTest('reconhecer_ameaca'):
            frames = play([('presenca', 'reconhecer_ameaca')], watch)
            self.assertEqual([frames[-1]['decisao'], frames[-1]['pose']], ['reconhecer_ameaca', 'alerta'])
            self.assertIn('ameaca', [m['guarda'] for m in frames[-1]['memoria']])
        with self.subTest('esconder'):
            frames = play([('presenca', 'reconhecer_ameaca'), ('ameaca', 'esconder')],
                          [dict(vezes=100, presencas=[someone(-4, -2)])], (-1, 0, 0))
            self.assertEqual(frames[-1]['decisao'], 'esconder')
            self.assertGreater(frames[-1]['pes'][0], 0)  # Só o outro lado da parede esconde.
        with self.subTest('armar_armadilha'):
            visits = [dict(vezes=5, presencas=[someone(x, z)]) for x, z in ((3, 2), (3, -1), (3, 2), (-3, 2), (3, 2))]
            frames = play([('sempre', 'aprender_habitos'), ('sempre', 'armar_armadilha')], [*visits, dict(vezes=150)])
            self.assertEqual(frames[-1]['decisao'], 'armar_armadilha')
            self.assertLess(self.distance(frames[-1], 3, 2), .3)
        with self.subTest('planejar'):
            walk = [(3, 2), (3, -1), (-3, 2), (3, 2)]
            visits = [dict(vezes=5, presencas=[someone(x, z)]) for x, z in walk]
            frames = play([('sempre', 'aprender_habitos'), ('silencio', 'planejar')], [*visits, dict(vezes=360)])
            planned = [f for f in frames if f['decisao'] == 'planejar']
            self.assertLess(min(self.distance(f, 3, -1) for f in planned), .3)  # Depois de (3, 2) ela ia a (3, -1).
        with self.subTest('provocar_teste'):
            frames = play([('sempre', 'provocar_teste')], [dict(vezes=30)])
            self.assertEqual([round(e['valor'], 3) for e in self.events(frames, 'ruido')], [.6])
        with self.subTest('preparar_plano que falha expõe'):
            sightings = [step for x, z in ((3, 2), (3, -1), (3, 2)) for step in (
                dict(vezes=10, presencas=[someone(x, z, audicao=1.)]), dict(vezes=150))]
            frames = play([('sempre', 'aprender_habitos'), ('sempre', 'preparar_plano'), ('som', 'investigar_pistas')],
                          [*sightings, dict(vezes=600)])
            order = [f['decisao'] for f in frames]
            self.assertIn('preparar_plano', order)
            self.assertIn('Ficar exposta', order[order.index('preparar_plano'):])
            self.assertTrue(self.events(frames, 'vestigio'))

    def test_fleeing_on_foot_uses_the_fuga_clip(self):
        species = hound(comportamentos=acts(('ferida', 'fugir_ferida')))
        frames = self.frames(species, [dict(vezes=5), dict(acoes=[hurt('perna', .1)], vezes=60)])
        walking = [b['pose'] for a, b in zip(frames, frames[1:])
                   if b['decisao'] == 'fugir_ferida' and b['pes'] != a['pes'] and b['pose'] != 'dor']
        self.assertTrue(walking)
        self.assertEqual(set(walking), {'fuga'})

    def test_routine_patrols_returns_and_feeds(self):
        species = hound(comportamentos=[], rotina=[dict(acao='rondar', segundos=4.), dict(acao='voltar', segundos=4.),
                                                   dict(acao='alimentar', segundos=3.)])
        meal = dict(someone(-2, 1), alimento='carne')
        frames = self.frames(species, [dict(vezes=360, presencas=[meal])], beings=[being('cao', (-3, 0, 0))])
        self.assertGreater(max(self.distance(f, -3, 0) for f in frames[:115]), .5)
        self.assertLess(self.distance(frames[235], -3, 0), .2)
        self.assertEqual([e['presenca'] for e in self.events(frames, 'alimento')], [0])
        self.assertFalse(self.events(frames, 'anuncio'))

    def test_patrol_climbs_and_descends_a_slope(self):
        species = hound(comportamentos=[], rotina=[dict(acao='rondar', segundos=60.)])
        slope = dict(corpos=[], lajes=[[-14, -14, 14, 14, -20, -19.9]], zonas=[], rampa=.3)
        dog = being('cao', (0, 0, 0), territorio=dict(centro=[0, 0, 0], raio=8.))
        heights = [f['pes'][1] for f in self.frames(species, [dict(vezes=1800)], beings=[dog], room=slope)]
        self.assertGreater(max(heights) - min(heights), 1)

    def test_vig_001_runs_from_its_file(self):
        species = json.loads((project.CREATURES / 'vig-001.json').read_text(encoding='utf-8'))
        beings = [being('vig-001', (-3, 0, 0))]
        noise = [dict(ponto=[-1, .9, 2], forca=.8)]
        frames = self.frames(species, [dict(vezes=10), dict(vezes=60, ruidos=noise)], beings=beings)
        self.assertEqual([frames[9]['decisao'], frames[20]['decisao']], ['rotina', 'investigar_som'])
        self.assertLess(self.distance(frames[-1], -1, 2), self.distance(frames[9], -1, 2) - 1)
        close = [someone(-2, 0, audicao=1.)]
        calm = self.frames(species, [dict(vezes=60, presencas=close)], beings=beings)
        self.assertFalse(self.events(calm, 'anuncio'))
        angry = self.frames(species, [dict(vezes=60, presencas=close, acoes=[hurt('membrana-esquerda', .58)])], beings=beings)
        self.assertEqual(angry[0]['sentidos']['audicao'], .5)
        warnings = self.events(angry, 'anuncio')
        self.assertTrue(warnings)
        self.assertTrue(all(e['presenca'] == -1 for e in warnings))
        self.assertTrue(self.events(angry, 'contato'))
        self.assertFalse(self.frames(species, [dict(acoes=[dict(op='hospedeiro', criatura=0)])], beings=beings)[0]['viva'])
        self.assertFalse(self.frames(species, [dict(acoes=[hurt('nodulo', 1.)])], beings=beings)[0]['viva'])

    def test_draft_runs_with_the_minimum_and_errors_name_the_field(self):
        draft = dict(formato=1, id='rascunho', corpo=dict(partes=[part('todo')]))
        self.assertTrue(self.frames(draft, [dict(vezes=3)])[-1]['viva'])
        broken = {
            '/corpo/partes: marque': dict(corpo=dict(tipo='corpo')),
            '/corpo/partes/0/dependem/0/alvo: a espécie não tem o sentido "visao"':
                dict(corpo=dict(partes=[part('todo', dependem=[needs('sentido', 'visao')])])),
            '/habilidades/0/partes/0: não existe a parte "asa"':
                dict(corpo=dict(partes=[part('todo')]), habilidades=[attack(partes=['asa'])]),
        }
        for message, change in broken.items():
            with self.subTest(message), self.assertRaisesRegex(ValueError, re.escape(message)):
                self.play(draft | change, [dict()])

    def test_state_of_another_shape_is_refused(self):
        state = self.play(hound(), [dict(vezes=2)])['estados'][0]
        for field, message in (('mutacoes', 'a espécie não tem a mutação "cauda-longa"'),
                               ('recargas', 'a espécie não tem a habilidade "cauda-longa"')):
            wrong = state | {field: state[field] | {'cauda-longa': 0.}}
            with self.subTest(field), self.assertRaisesRegex(ValueError, message):
                self.play(hound(), [dict(restaurar=wrong)])
        with self.assertRaisesRegex(ValueError, 'é da espécie "outra"'):
            self.play(hound(), [dict(restaurar=state | dict(especie='outra'))])

    def test_common_frame_does_not_allocate(self):
        species = hound(sentidos=[sense('visao')], comportamentos=acts(('presenca', 'reconhecer_ameaca')),
                        memoria=dict(guarda=['posicao', 'ameaca'], segundos=2.))
        species['corpo']['partes'], species['habilidades'] = [part('todo')], []
        self.assertEqual(self.play(species, [dict(vezes=300, presencas=[someone(-2, 0), someone(3, 2, 1)])])['alocacoes'], 0)


if __name__ == '__main__':
    unittest.main()
