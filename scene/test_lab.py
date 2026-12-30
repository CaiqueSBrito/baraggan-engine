"""Sala de teste do Criador (creature_lab.cpp): controles e prova de coerência com espécies feitas só de JSON.

Compila `lab_probe.cpp` em pasta temporária, como test_creature.py.
"""
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import species_schema as schema
import test_creature
from test_creature import acts, attack, climber, hound, part, sense, whisper

SOURCES = (*test_creature.SOURCES[:-1], 'src/actors/habitat.cpp', 'src/editor/creature_lab.cpp', 'tests/native/lab_probe.cpp')
STEP = 1 / 30


def do(op, **fields):
    return dict(op=op, **fields)


def go(steps):
    return do('passar', passos=steps)


def bare(sheet):
    """Partes sem dependências, para fichas que trocam os sentidos do cão."""
    for item in sheet['corpo']['partes']:
        item.pop('dependem', None)
    return sheet | dict(habilidades=[])


def blind(**mind):
    """Cão com um só sentido."""
    return bare(hound(**dict(sentidos=[sense('respiracao', threshold=.02)], comportamentos=acts(('presenca', 'cacar')),
                        memoria=dict(guarda=['posicao'], segundos=2.)) | mind))


def mutation(ident, cause, **fields):
    return dict(id=ident, nome=ident, causa=cause, transicao=.5, retira=['cauda']) | fields


class LabTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.probe = test_creature.compile_probe(Path(folder.name), SOURCES)

    def ask(self, sheet, **script):
        run = subprocess.run([self.probe], input=json.dumps(dict(especie=schema.validate(sheet)) | script),
                             capture_output=True, text=True)
        if run.returncode:
            raise ValueError(run.stderr.strip())
        return json.loads(run.stdout)

    def play(self, sheet, *actions):
        """Estado depois de cada ação."""
        return self.ask(sheet, acoes=actions)['estados']

    def prove(self, sheet, **options):
        return self.ask(sheet, prova=options)

    def test_a_draft_that_cannot_run_names_the_field(self):
        empty = schema.SPECIES.default() | dict(formato=1, id='vazia')
        with self.assertRaisesRegex(ValueError, '/corpo/estagios: crie ao menos um estágio'):
            self.play(empty)

    def test_time_only_moves_in_whole_steps(self):
        states = self.play(hound(), go(1), do('correr', segundos=.04), do('correr', segundos=.04), do('correr', segundos=60),
                           do('tocar', sim=False), do('correr', segundos=1), do('pular', segundos=10), do('pular', segundos=60))
        steps = [round(state['tempo'] / STEP) for state in states]
        # Um quadro longo da janela não vira uma rajada de passos.
        self.assertEqual(steps, [1, 2, 3, 6, 6, 6, 306, 2106])

    def test_the_same_controls_give_the_same_result_however_they_are_sliced(self):
        def story(slice_ms):
            states = self.play(hound(), do('visitante', como='andando'), do('pular', segundos=40, fatia=slice_ms),
                               do('ruido'), do('ferir', parte='perna'), do('pular', segundos=30, fatia=slice_ms))
            return [{key: value for key, value in state.items() if key != 'ms'} for state in states]
        self.assertEqual(story(1e9), story(.01))

    def test_the_visitor_is_perceived_only_while_there(self):
        near, gone, back = (state['percebe'] for state in self.play(
            hound(), do('levar', ponto=[-2, 0, 0]), go(10), do('visitante', como='ausente'), go(10),
            do('visitante', como='parado'), go(10))[1::2])
        self.assertIn('visao', near)
        self.assertEqual(gone, {})
        self.assertIn('visao', back)

    def test_the_visitor_walks_both_rooms_and_respects_what_is_solid(self):
        rows = self.play(hound(), do('levar', ponto=[-1.8, 0, -2.7], cabe=False), do('visitante', como='andando'),
                         *[go(30)] * 40)
        spots = [state['visitante'] for state in rows[2:]]
        self.assertTrue(any(x < 0 for x, _, _ in spots) and any(x > 2 for x, _, _ in spots))
        shut = self.play(hound(), do('porta', aberta=False), do('levar', ponto=[-1, 0, 0]), do('visitante', como='andando'),
                         *[go(30)] * 40)
        spots = [state['visitante'] for state in shut[3:]]
        self.assertGreater(max(z for _, _, z in spots) - min(z for _, _, z in spots), 1)
        self.assertLess(max(x for x, _, _ in spots), 1)

    def test_noise_draws_who_listens(self):
        ears = bare(hound(sentidos=[sense('audicao')], comportamentos=acts(('som', 'investigar_som'))))
        quiet, loud = (self.play(ears, do('levar', ponto=[-1, 0, 1.6]), do('visitante', como='ausente'), *extra, go(20))
                       for extra in ([], [do('ruido')]))
        self.assertEqual(quiet[-1]['decisao'], 'rotina')
        self.assertEqual(loud[-1]['decisao'], 'investigar_som')
        self.assertGreater(loud[-1]['pes'][0], quiet[-1]['pes'][0])

    def test_light_off_on_and_sun(self):
        off, on, sun = self.play(hound(), do('luz', como='apagada'), do('luz', como='acesa'), do('luz', como='sol'))
        self.assertLess(off['luz'], .15)  # Conta como escuro.
        self.assertGreater(on['luz'], .5)  # Conta como luz.
        self.assertEqual([state['sol'] for state in (off, on, sun)], [0, 0, 1])
        self.assertEqual(sun['sombra'], 0)

    def test_only_who_squeezes_passes_the_closed_door(self):
        thin = bare(hound(sentidos=[sense('batimentos', reach=20., threshold=.001)], comportamentos=acts(('presenca', 'aproximar'))))
        thin['corpo']['modelo'] = dict(altura=.3, raio=.05)
        ways = dict(chao=dict(velocidade=2.)), dict(chao=dict(velocidade=2.), fresta=dict(velocidade=2., folga=.015))
        reached = []
        for gaits in ways:
            thin['movimento']['deslocamentos'] = gaits
            end = self.play(thin, do('porta', aberta=False), do('levar', ponto=[3, 0, 0]), do('pular', segundos=15))[-1]
            reached.append(end['pes'][0] > 1.2)
        self.assertEqual(reached, [False, True])

    def test_only_who_climbs_or_flies_reaches_the_ledge(self):
        for gaits, height in ((dict(chao=1.), 0), (dict(chao=1., parede=1.), 1.6), (dict(voo=2.), 1.6)):
            with self.subTest(gaits):
                end = self.play(climber(**gaits), do('visitante', como='ausente'), do('ruido_alto'), go(300))[-1]
                self.assertAlmostEqual(end['pes'][1], height, places=2)

    def test_wounding_and_tearing_parts(self):
        hurt, torn, dead = self.play(hound(), do('ferir', parte='perna'), do('destruir', parte='cauda'),
                                     do('destruir', parte='coracao'))
        self.assertEqual(hurt['danos']['perna'], .25)
        self.assertEqual((hurt['perdidas'], torn['perdidas']), ([], ['cauda']))
        self.assertLess(torn['vida'], hurt['vida'])
        self.assertTrue(torn['viva'])
        self.assertFalse(dead['viva'])
        self.assertIn('Morre', self.play(hound(), do('destruir', parte='coracao'), go(1))[-1]['linha'])

    def test_a_removed_sense_goes_silent_and_comes_back(self):
        rows = self.play(hound(), do('levar', ponto=[-2, 0, 0]), do('retirar', sentido='visao'), go(9),
                         do('retirar', sentido='visao', sim=False), go(9), do('retirar', sentido='visao'), do('reiniciar'), go(9))
        self.assertNotIn('visao', rows[2]['percebe'])
        self.assertIn('visao', rows[4]['percebe'])
        self.assertIn('visao', rows[7]['percebe'])  # Outro exemplar nasce inteiro.

    def test_restart_forgets_everything(self):
        rows = self.play(hound(), go(60), do('servir', alimento='carne'), do('destruir', parte='cauda'), do('reiniciar'))
        end = rows[-1]
        self.assertEqual((end['tempo'], end['perdidas'], end['chao'], end['vida']), (0, [], 0, 5))
        self.assertEqual(end['linha'], ['Solta na sala'])

    def test_every_cause_of_mutation_can_be_provoked(self):
        cases = (('perda', dict(perdas=1, partes=['perna']), do('destruir', parte='perna'), []),
                 ('tempo', dict(segundos=3., estado='viva'), go(90), []),
                 ('alimentacao', dict(quantidade=1., consome='carne'), do('dar', alimento='carne'), []),
                 ('exposicao', dict(segundos=1., agente='fogo'), do('expor', agente='fogo'), ['fogo']))
        for cause, fields, action, agents in cases:
            with self.subTest(cause):
                sheet = hound()
                sheet['corpo']['mutacoes'] = [mutation('muda', cause, **fields)]
                answer = self.ask(sheet, acoes=[action, go(40)])
                self.assertEqual(answer['agentes'], agents)
                self.assertEqual(answer['alimentos'], ['carne'] if cause == 'alimentacao' else [])
                self.assertIn('Começa a mutação muda', answer['estados'][-1]['linha'])
                self.assertIn('Termina a mutação muda', answer['estados'][-1]['linha'])

    def test_progress_towards_a_mutation_is_shown(self):
        sheet = hound()
        sheet['corpo']['mutacoes'] = [mutation('muda', 'alimentacao', quantidade=3., consome='carne')]
        rows = self.play(sheet, do('dar', alimento='carne'), do('dar', alimento='osso'), do('dar', alimento='carne'))
        self.assertEqual([row['mutacoes'] for row in rows], [[1], [1], [2]])

    def test_food_on_the_floor_is_found_and_eaten(self):
        sheet = bare(hound(sentidos=[sense('olfato')], comportamentos=[], rotina=[dict(acao='alimentar', segundos=60.)]))
        sheet['corpo']['mutacoes'] = [mutation('muda', 'alimentacao', quantidade=1., consome='carne')]
        rows = self.play(sheet, do('levar', ponto=[-1, 0, 0]), do('servir', alimento='carne'),
                         do('visitante', como='ausente'), do('pular', segundos=8))
        self.assertEqual([row['chao'] for row in rows], [0, 1, 1, 0])
        self.assertIn('Come carne', rows[-1]['linha'])
        self.assertIn('Termina a mutação muda', rows[-1]['linha'])

    def test_the_dead_host_takes_the_creature_only_with_a_bond(self):
        bond = dict(classe='simbiotico', inteligencia=4, vinculo=dict(aceitos='', efeito='', morre_junto=True))
        for base, alive in ((hound()['base'], True), (bond, False)):
            self.assertEqual(self.play(hound() | dict(base=base), do('hospedeiro'))[0]['viva'], alive)

    def test_a_stage_can_be_interrupted_by_what_harms_it(self):
        answer = self.ask(whisper(), acoes=[do('luz', como='apagada'), do('visitante', como='ausente'), go(10),
                                            do('encerrar'), go(40)])
        self.assertEqual(answer['agentes'], ['luz', 'sol'])
        rows = answer['estados']
        self.assertEqual(rows[2]['estagio'], 'nevoa')
        self.assertEqual(rows[3]['estagio'], '')
        self.assertIn('Perde o estágio Névoa', rows[-1]['linha'])
        self.assertEqual(rows[-1]['estagio'], 'vulto')
        exposed = self.play(whisper(), do('luz', como='apagada'), go(10), do('expor', agente='luz'), go(1))
        self.assertIn('Perde o estágio Névoa', exposed[-1]['linha'])

    # Prova de coerência.
    def test_a_coherent_body_changes_without_its_sense(self):
        proof = self.prove(blind())
        self.assertEqual(proof['provas'], dict(respiracao='muda'), proof['detalhes'])

    def test_a_coherent_manifestation_changes_without_its_sense(self):
        proof = self.prove(whisper())
        self.assertEqual(proof['provas'], dict(emocoes='muda'), proof['detalhes'])

    def test_knowledge_no_sense_brought_is_accused(self):
        for sheet, own in ((blind(), 'respiracao'), (whisper(), 'emocoes')):
            for label in (own, 'visao'):  # Diga a memória que veio do sentido retirado ou de um que ela não tem.
                with self.subTest(species=sheet['id'], label=label):
                    proof = self.prove(sheet, trapaca=label)
                    self.assertEqual(proof['provas'], {own: 'igual'}, proof['detalhes'])
                    self.assertIn('nenhum sentido lhe trouxe', proof['detalhes'][own])

    def test_another_source_explains_equal_behaviour(self):
        # Emoções e pensamentos chegam sempre juntos, a tudo que vive; as emoções são mais fortes.
        twice = blind(sentidos=[sense('emocoes', threshold=.001), sense('pensamentos', threshold=.001)])
        proof = self.prove(twice)
        self.assertIn('explicada', proof['provas'].values(), proof['detalhes'])
        ident = next(key for key, value in proof['provas'].items() if value == 'explicada')
        self.assertRegex(proof['detalhes'][ident], 'emoções|pensamentos')
        self.assertNotIn('igual', proof['provas'].values())

    def test_a_sense_nothing_reacts_to_is_not_called_coherent(self):
        proof = self.prove(blind(comportamentos=[]))
        self.assertEqual(proof['provas'], dict(respiracao='igual'))
        self.assertIn('nada na ficha reage', proof['detalhes']['respiracao'])

    def test_a_sense_without_stimulus_is_not_recorded(self):
        proof = self.prove(blind(sentidos=[sense('respiracao', threshold=.02), sense('agua')]))
        self.assertEqual(proof['provas']['agua'], '')
        self.assertIn('Nenhum estímulo de água', proof['detalhes']['agua'])

    def test_the_proof_does_not_depend_on_the_slices(self):
        whole, sliced = self.prove(hound()), self.prove(hound(), fatia=2.)
        self.assertGreater(sliced['fatias'], 1)
        for key in ('provas', 'detalhes'):
            self.assertEqual(whole[key], sliced[key])


if __name__ == '__main__':
    unittest.main()
