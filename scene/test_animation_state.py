"""Máquina de estados de animação (state_machine.cpp): estado por NPC, prioridade, interrupção, subgrafos e recusas.

A terceira passa pelo caminho do jogo (Exploration e Actors) com o elenco preparado, ligada aos objetos de
engine/build: compile a engine antes. As outras compilam só a máquina, usando a build existente (`probes.py`). Sem GPU.
Rodar: `python3 tools/monitor.py run -- env PYTHONPATH=engine/scene python3 -m unittest test_animation_state`.
"""
from pathlib import Path
import json
import shlex
import subprocess
from tempfile import TemporaryDirectory
import unittest

import probes
import project

SOURCES = ('src/animation/state_machine.cpp', 'src/animation/state_poses.cpp', 'tests/native/animation_state_probe.cpp')


class MaquinaDeEstados(unittest.TestCase):
    def test_sonda_nativa(self):
        env = probes.environment()
        command = probes.template('CMakeFiles/vigilia-engine.dir/src/animation/motion.cpp.o', env)
        with TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'animation_state_probe'
            objects = probes.compile_all(Path(tmp) / 'objetos', [(command, source) for source in SOURCES], env)
            subprocess.run(['g++', *objects, '-o', exe], env=env, check=True)
            done = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(done.returncode, 0, done.stderr)
            print(done.stdout, end='')

    def test_ensaio_pela_ferramenta(self):
        env = probes.environment()
        command = probes.template('CMakeFiles/vigilia-engine.dir/src/animation/motion.cpp.o', env)
        graph = dict(entry='auto', parameters=dict(sentar=dict(type='trigger')),
                     states=dict(auto=dict(type='auto'), sentado=dict(type='clip', clip='c')),
                     transitions=[{'from': 'auto', 'to': 'sentado', 'when': [dict(param='sentar')],
                                   'duration': 1, 'curve': 'linear'}])
        request = dict(clips=dict(c=dict(duration=2, loop=True)), controllers=dict(m=graph),
                       id='m', script=[dict(fire='sentar'), dict(step=0), dict(step=0.25)])
        with TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'state_check'
            sources = (SOURCES[0], 'src/animation/state_check.cpp')
            objects = probes.compile_all(Path(tmp) / 'objetos', [(command, source) for source in sources], env)
            subprocess.run(['g++', *objects, '-o', exe], env=env, check=True)

            def run(data):
                return subprocess.run([exe], input=json.dumps(data), capture_output=True, text=True, timeout=60)

            done = run(request)
            self.assertEqual(done.returncode, 0, done.stderr)
            last = json.loads(done.stdout)['frames'][-1]
            self.assertEqual(last['state'], 'sentado')
            self.assertEqual([(s['clip'], s['alpha']) for s in last['sources']], [('', 1.0), ('c', 0.25)])
            tree = dict(entry='a', parameters=dict(v=dict(type='float')), states=dict(a=dict(
                type='blend1d', speed='v', samples=[dict(speed=2, clip='c'), dict(speed=0, clip='c')])))
            done = run(dict(request, controllers=dict(m=tree), script=[dict(set=dict(v=0.5)), dict(step=0.5)]))
            self.assertEqual(done.returncode, 0, done.stderr)
            source, = json.loads(done.stdout)['frames'][-1]['sources']
            self.assertEqual((source['clip'], source['alpha'], source['phase']), ('', 1.0, 0.25))
            self.assertEqual([(s['index'], s['weight'], s['seconds']) for s in source['samples']],
                             [(1, 0.75, 0.5), (0, 0.25, 0.5)])
            layered = dict(graph, parameters=dict(graph['parameters'], leva=dict(type='bool')),
                           layers=[dict(id='carga', clip='c', mode='override', param='leva', fade=.5,
                                        mask=dict(bracos=1))])
            done = run(dict(request, controllers=dict(m=layered), script=[dict(set=dict(leva=True)), dict(step=.25)]))
            self.assertEqual(done.returncode, 0, done.stderr)
            layer, = json.loads(done.stdout)['frames'][-1]['layers']
            self.assertEqual((layer['id'], layer['clip'], layer['mode'], layer['weight']),
                             ('carga', 'c', 'override', .5))
            drink = dict(entry='parado', parameters=dict(beber=dict(type='trigger')),
                         states=dict(parado=dict(type='auto'), bebendo=dict(type='clip', clip='b')),
                         transitions=[{'from': 'parado', 'to': 'bebendo', 'when': [dict(param='beber')]}])
            action = dict(clips=dict(b=dict(duration=2, loop=False, markers=[dict(id='gole', time=1)])),
                          controllers=dict(m=drink), id='m')

            def frames(script):
                done = run(dict(action, script=script))
                self.assertEqual(done.returncode, 0, done.stderr)
                return json.loads(done.stdout)['frames']

            def facts(rows):
                return [event['marker'] or event['kind'] for row in rows for event in row['events']]

            # Cada ensaio é um processo novo: o segundo retoma o progresso do primeiro.
            saved = frames([dict(fire='beber'), dict(step=0), dict(step=.5), dict(save=True)])[-1]['saved']
            resumed = frames([dict(restore=saved), dict(step=.5), dict(save=True)])
            self.assertEqual(facts(resumed), ['gole'])
            self.assertEqual(facts(frames([dict(restore=resumed[-1]['saved']), dict(step=10)])), ['end'])
            done = run(dict(action, script=[dict(restore=dict(saved, controller='outro'))]))
            self.assertEqual((done.returncode, done.stdout), (1, ''))
            self.assertIn('outro controlador', done.stderr)
            carried = dict(action, controllers=dict(m=dict(drink, layers=[dict(
                id='gesto', clip='b', mode='override', weight=0, fade=.5, mask=dict(bracos=1))])))

            def rehearse(script):
                done = run(dict(carried, script=script))
                self.assertEqual(done.returncode, 0, done.stderr)
                return json.loads(done.stdout)['frames']

            saved = rehearse([dict(request='bebendo'), dict(step=0), dict(weight=dict(gesto=.5)), dict(step=.25),
                              dict(save=True)])[-1]['saved']
            last = rehearse([dict(restore=saved), dict(request=dict(state='parado', duration=1, curve='linear')),
                             dict(step=.5)])[-1]
            self.assertEqual((last['state'], last['layers'][0]['weight'], facts([last])), ('parado', .5, ['interrupted']))
            for step, reason in ((dict(request='sumiu'), 'estado recusado: sumiu'),
                                 (dict(weight=dict(gesto=2)), 'peso recusado: gesto')):
                done = run(dict(carried, script=[step]))
                self.assertEqual((done.returncode, done.stdout), (1, ''))
                self.assertIn(reason, done.stderr)
            done = run(dict(request, models=dict(mara='outro')))
            self.assertEqual((done.returncode, done.stdout), (1, ''))
            self.assertIn("'outro'", done.stderr)

    def test_integracao_no_jogo(self):
        cast = project.BUILD / 'elenco.vig'
        if not cast.is_file() or not (probes.BUILD / 'build.ninja').is_file():
            self.skipTest('prepare o projeto e compile a engine antes desta sonda')
        env = probes.environment()

        def ninja(*args):
            return subprocess.run(['ninja', *args, 'vigilia-engine'], cwd=probes.BUILD, env=env, capture_output=True,
                                  text=True, check=True).stdout

        main = 'CMakeFiles/vigilia-engine.dir/src/app/main.cpp.o'
        command = [*probes.template(main, env), '-iquote', str(probes.ENGINE / 'src')]
        # O comando de ligação do jogo, com a prova no lugar de main.cpp.
        words = shlex.split(ninja('-t', 'commands').splitlines()[-1])
        link = words[words.index('&&') + 1:]
        link = link[:link.index('&&')]
        # `ninja -n` sempre tem a reconferência dos globs a fazer: vale comparar cada objeto com o que ele leu.
        objects = [word for word in link if word.endswith('.o') and word != main]
        deps = subprocess.run(['ninja', '-t', 'deps', *objects], cwd=probes.BUILD, env=env, capture_output=True,
                              text=True, check=True).stdout
        stale, built = set(), 0
        for line in deps.splitlines():
            if line and not line.startswith(' '):
                built = (probes.BUILD / line.split(': ', 1)[0]).stat().st_mtime_ns
            elif line:
                source = probes.BUILD / line.strip()
                if not source.is_file() or source.stat().st_mtime_ns > built:
                    stale.add(str(source))
        if stale:
            self.skipTest('engine/build desatualizada; compile a engine antes desta sonda. Mudaram: ' +
                          ', '.join(sorted(stale)))
        with TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'animation_integration_probe'
            [probe] = probes.compile_all(Path(tmp) / 'objetos', [(command, 'tests/native/animation_integration_probe.cpp')], env)
            link[link.index(main)] = str(probe)
            link[link.index('-o') + 1] = str(exe)
            subprocess.run(link, cwd=probes.BUILD, env=env, check=True)
            done = subprocess.run([exe, cast, tmp], capture_output=True, text=True, timeout=120)
            self.assertEqual(done.returncode, 0, done.stderr)
            print(done.stdout, end='')


if __name__ == '__main__':
    unittest.main()
