"""Criaturas de uma cena (habitat.cpp) carregadas de um manifesto de ocorrência, sem casa nem personagens do jogo.

Compila `habitat_probe.cpp` em pasta temporária, como test_creature.py.
"""
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import project
import species_schema as schema
import test_creature
from test_creature import attack, being, hound, part, sense, whisper

SCENE = Path(__file__).resolve().parent
SOURCES = (*test_creature.SOURCES[:-1], 'src/actors/habitat.cpp', 'src/case/occurrence_spec.cpp', 'tests/native/habitat_probe.cpp')
CREATURE = 1 << 16  # Habitat::firstCreature


def person(x, z, **extra):
    return dict(pes=[x, 0, z]) | extra


def box(ident, low, high):
    return dict(parte=ident, de=low, ate=high)


def shot(start, end, harm=0., **extra):
    return dict(de=start, para=end, dano=harm) | extra


class HabitatTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.probe = test_creature.compile_probe(Path(folder.name), SOURCES)

    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        for name in ('criaturas', 'ocorrencias'):
            (self.root / name).mkdir()
        self.manifest = json.loads((project.OCCURRENCES / 'vig-002.json').read_text(encoding='utf-8'))
        self.manifest.pop('criaturas', None)

    def publish(self, sheet, **changes):
        sheet = schema.validate(sheet) | dict(publicada='0' * 64) | changes
        (self.root / 'criaturas' / f'{sheet["id"]}.json').write_text(json.dumps(sheet))

    def play(self, creatures, steps, **options):
        path = self.root / 'ocorrencias' / 'prova.json'
        path.write_text(json.dumps(self.manifest | dict(id='prova', criaturas=creatures)))
        run = subprocess.run([self.probe], input=json.dumps(dict(manifesto=str(path), passos=steps) | options),
                             capture_output=True, text=True)
        if run.returncode:
            raise ValueError(run.stderr.strip())
        return json.loads(run.stdout)

    def events(self, run, who, kind):
        return [e for frame in run['quadros'] for e in frame[who]['eventos'] if e['tipo'] == kind]

    def test_two_species_from_the_manifest_share_the_scene(self):
        self.publish(hound())
        self.publish(whisper())
        run = self.play([being('cao'), being('cao', (-4, 0, -2)) | dict(id='par'), being('sussurro', (4, 0, 2))],
                        [dict(vezes=90, luz=.1, pessoas=[person(-1, 1)])])
        first, last = run['quadros'][10], run['quadros'][-1]
        self.assertEqual([first['cao-1']['especie'], first['sussurro-1']['especie']], ['cao', 'sussurro'])
        self.assertIn('cacar', [frame['cao-1']['decisao'] for frame in run['quadros']])
        self.assertIn(0, [e['presenca'] for e in self.events(run, 'cao-1', 'contato')])
        # O sussurro só surge depois da névoa e segue as emoções de quem está vivo.
        self.assertEqual(last['sussurro-1']['estagio'], 'vulto')
        self.assertEqual({p['sentido'] for p in last['sussurro-1']['percebe']}, {'emocoes'})
        # Percebe a de outra espécie, mas não a si nem ao par, que assim não vira presa.
        seen = {p['presenca'] for frame in run['quadros'] for p in frame['cao-1']['percebe']}
        self.assertEqual(seen - {-1, 0}, {CREATURE + 2})

    def test_senses_receive_what_people_actually_do(self):
        ears = hound(sentidos=[sense('audicao', threshold=.01), sense('visao', reach=.1)])
        self.publish(ears)

        def heard(**doing):
            run = self.play([being('cao')], [dict(vezes=3, pessoas=[person(0, 0, **doing)])])
            return max([p['forca'] for p in run['quadros'][-1]['cao-1']['percebe']], default=0)
        still, walking, running, talking = heard(), heard(velocidade=1.5), heard(velocidade=3.5), heard(voz=1.)
        self.assertEqual(still, 0)
        self.assertGreater(running, walking)
        self.assertGreater(walking, 0)
        self.assertGreater(talking, walking)
        self.assertEqual(heard(velocidade=3.5, viva=False), 0)

    def test_blood_is_smelled_from_farther_than_a_clean_body(self):
        self.publish(hound(sentidos=[sense('olfato', threshold=.01), sense('visao', reach=.1)]))

        def smelled(blood):
            run = self.play([being('cao')], [dict(vezes=3, pessoas=[person(0, 0, sangue=blood)])])
            return max([p['forca'] for p in run['quadros'][-1]['cao-1']['percebe'] if p['sentido'] == 'olfato'], default=0)
        clean, wounded = smelled(0), smelled(1)
        self.assertGreater(clean, 0)
        self.assertGreater(wounded, 1.5 * clean)

    def test_the_torch_dispels_only_where_it_points(self):
        self.publish(whisper())
        start = dict(vezes=45, luz=.1)
        lit, dark = (self.play([being('sussurro', (0, 0, 2.5))], [start, dict(vezes=5, lanterna=target)])
                     for target in ([0, .8, 2.5], [0, .8, -2.5]))
        self.assertEqual(lit['quadros'][44]['sussurro-1']['estagio'], 'vulto')
        ended = [[e for frame in run['quadros'][45:] for e in frame['sussurro-1']['eventos'] if e['tipo'] == 'estagio']
                 for run in (lit, dark)]
        self.assertTrue(ended[0])
        self.assertEqual(ended[1], [])

    def test_a_shot_finds_the_nearest_creature_and_its_part(self):
        self.publish(hound())
        # Virada para +X (90 graus): a cabeça fica à frente e a perna, à esquerda dela.
        boxes = dict(cao=[box('cabeca', [-.1, .5, .2], [.1, .7, .4]), box('perna', [.05, 0, -.1], [.15, .4, .1]),
                          box('cauda', [-.05, .3, -.5], [.05, .4, -.3])])
        both = [being('cao', (-2, 0, 0)), being('cao', (2, 0, 0)) | dict(id='atras')]
        shots = [shot([-1.7, .6, -2], [-1.7, .6, 0]), shot([-2, .2, -2], [-2, .2, 0]), shot([-2.4, .35, 2], [-2.4, .35, 0]),
                 shot([-4, .35, 0], [2, .35, 0], 1.), shot([-4, .6, 0], [2, .6, 0], alcance=1.), shot([-2, 1.9, 0], [2, 1.9, 0])]
        run = self.play(both, [dict(tiros=shots)], caixas=boxes)
        self.assertEqual([s['parte'] for s in run['tiros']], ['cabeca', 'perna', 'cauda', 'cauda', '', ''])
        self.assertAlmostEqual(run['tiros'][1]['distancia'], 1.85, places=4)
        self.assertEqual([s['criatura'] for s in run['tiros']], ['cao-1'] * 4 + ['', ''])
        frame = run['quadros'][0]
        self.assertEqual([frame['cao-1']['perdidas'], frame['atras']['perdidas']], [['cauda'], []])
        self.assertLess(frame['cao-1']['vida'], frame['atras']['vida'])
        # A cauda arrancada não segura mais o tiro.
        again = self.play(both, [dict(tiros=[shots[3]]), dict(tiros=[shot([-2.4, .35, 2], [-2.4, .35, 0])])], caixas=boxes)
        self.assertEqual(again['tiros'][1]['parte'], '')

    def test_a_severed_limb_stays_lost_after_reopening(self):
        sheet = hound()
        sheet['corpo']['partes'][2] |= dict(resistencia=2., dano_na_vida=.25, ossos=['Cauda'])
        self.publish(sheet)
        boxes = dict(cao=[box('cauda', [-.1, .3, -.5], [.1, .4, -.3])])
        tail = shot([-2.4, .35, 2], [-2.4, .35, 0], 1.)
        here = [being('cao', (-2, 0, 0))]
        once, run = [self.play(here, [dict(tiros=[tail] * n)], caixas=boxes) for n in (1, 2)]
        first, second = [r['quadros'][0]['cao-1'] for r in (once, run)]
        self.assertEqual([first['perdidas'], second['perdidas']], [[], ['cauda']])
        self.assertAlmostEqual(second['vida'], 4.5, places=4)
        after = self.play(here, [dict(vezes=3)], restaurar=run['estado'])
        for frame in after['quadros']:
            self.assertEqual([frame['cao-1']['perdidas'], frame['cao-1']['viva']], [['cauda'], True])
            self.assertNotIn('perda', [e['tipo'] for e in frame['cao-1']['eventos']])
        self.assertEqual(after['estado']['lista'][0]['estado']['corpo'], run['estado']['lista'][0]['estado']['corpo'])

    def test_a_shot_follows_the_body_onto_a_wall(self):
        self.publish(hound())
        state = self.play([being('cao')], [dict()])['estado']
        # Presa à parede em x = -4: as costas para +X e a cabeça para cima.
        state['lista'][0]['estado'] |= dict(pes=[-4, 1.5, 0], apoio=[1, 0, 0], ereta=False, giro=[-.5, -.5, -.5, .5])
        boxes = dict(cao=[box('cabeca', [-.1, .5, .2], [.1, .7, .4]), box('cauda', [-.1, .3, -.5], [.1, .4, -.3])])
        run = self.play([being('cao')], [dict(tiros=[shot([0, 1.8, 0], [-4, 1.8, 0]), shot([0, 1.1, 0], [-4, 1.1, 0]),
                                                     shot([-4, 2.5, 1], [-4, 2.5, 0])])], caixas=boxes, restaurar=state)
        self.assertEqual([s['parte'] for s in run['tiros']], ['cabeca', 'cauda', ''])
        self.assertAlmostEqual(run['tiros'][0]['distancia'], 4 - .7, places=4)

    def test_without_boxes_a_shot_hurts_only_the_body(self):
        self.publish(hound())
        run = self.play([being('cao')], [dict(tiros=[shot([0, .4, 0], [-4, .4, 0], .5)])])
        self.assertEqual([run['tiros'][0]['criatura'], run['tiros'][0]['parte']], ['cao-1', ''])
        self.assertEqual([run['quadros'][0]['cao-1']['vida'], run['quadros'][0]['cao-1']['perdidas']], [4.5, []])

    def test_a_dead_body_on_the_floor_takes_a_shot_at_its_own_height(self):
        self.publish(hound())
        kill = shot([-1, .4, 0], [-6, .4, 0], 10.)
        lay = dict(criatura='cao-1', pes=[-2, 0, 0])
        low, knee, high = shot([-2, .1, 2], [-2, .1, 0]), shot([-2, .5, 2], [-2, .5, 0]), shot([-2, 1, 2], [-2, 1, 0])
        run = self.play([being('cao')], [dict(tiros=[kill]), dict(deitar=[lay], tiros=[low, knee, high])])
        self.assertFalse(run['quadros'][0]['cao-1']['viva'])
        # Caída, só a caixa baixa em volta do corpo recebe o tiro; a altura de pé e 1 m acima passam.
        self.assertEqual([s['criatura'] for s in run['tiros'][1:]], ['cao-1', '', ''])
        self.assertAlmostEqual(run['tiros'][1]['distancia'], 2 - .24, places=3)

    def test_laying_a_living_creature_changes_nothing(self):
        self.publish(hound())
        people = [person(-1, 1, velocidade=1.)]
        plain = self.play([being('cao')], [dict(vezes=30, pessoas=people)])
        laid = self.play([being('cao')], [dict(vezes=30, pessoas=people, deitar=[dict(criatura='cao-1', pes=[-2, 0, 0])])])
        self.assertTrue(plain['quadros'][-1]['cao-1']['viva'])
        self.assertEqual(laid['quadros'], plain['quadros'])
        self.assertEqual(laid['estado'], plain['estado'])

    def test_a_laid_body_keeps_its_place_through_a_save(self):
        self.publish(hound())
        kill = shot([-1, .4, 0], [-6, .4, 0], 10.)
        lay = dict(criatura='cao-1', pes=[-2, 0, 0])
        saved = self.play([being('cao')], [dict(tiros=[kill]), dict(deitar=[lay])])['estado']
        restored = self.play([being('cao')], [dict(vezes=1)], restaurar=saved)
        self.assertFalse(restored['quadros'][0]['cao-1']['viva'])
        self.assertEqual(restored['quadros'][0]['cao-1']['pes'], [-2, 0, 0])
        # A posição guardada é a do corpo; deitá-lo de novo nela devolve a caixa baixa.
        relaid = self.play([being('cao')], [dict(deitar=[lay], tiros=[shot([-2, .1, 2], [-2, .1, 0]),
                                                                       shot([-2, .5, 2], [-2, .5, 0])])], restaurar=saved)
        self.assertEqual([s['criatura'] for s in relaid['tiros']], ['cao-1', ''])

    def changing(self):
        sheet = hound()
        sheet['corpo'] |= dict(mutacoes=[dict(id='muda', nome='Muda', causa='perda', partes=['cauda'], perdas=1,
                                              estado='viva', transicao=.6, retira=['perna'], acrescenta=['garra'],
                                              libera=['rasgo'])])
        sheet['corpo']['partes'].append(part('garra'))
        sheet['habilidades'].append(attack('rasgo', liberada=False, partes=['garra'], alcance=2.,
                                           custo=dict(opcao='faz_ruido', nota='')))
        return sheet

    def test_reloading_in_the_middle_of_a_mutation_and_of_an_attack_changes_nothing(self):
        self.publish(self.changing())
        self.publish(whisper())
        boxes = dict(cao=[box('cauda', [-.2, 0, -.2], [.2, .8, .2])])
        steps = [dict(vezes=35, luz=.1, pessoas=[person(-1, 1, velocidade=1.)], ruidos=[dict(ponto=[3, 1, 0], forca=.9)]),
                 dict(vezes=60, luz=.1, pessoas=[person(-1, 2)], tiros=[shot([4, .5, 2.9], [-4, .5, 2.9])]),
                 dict(vezes=60, luz=.7, pessoas=[person(2, 1, viva=False)])]
        beings = [being('cao'), being('sussurro', (-4, 0, 2))]
        plain = self.play(beings, steps[:1], caixas=boxes)
        spot = plain['quadros'][-1]['cao-1']['pes']
        steps[1]['tiros'] = [shot([spot[0], 2.5, spot[2]], [spot[0], .1, spot[2]], 1.)]
        kept, adopted, fresh = (self.play(beings, steps, caixas=boxes, recarregar=how) for how in ('', 'adotar', 'novo'))
        self.assertEqual([e['valor'] for e in self.events(kept, 'cao-1', 'mutacao')], [0, 1])
        self.assertTrue(any(0 < frame['cao-1']['mutacao'] < 1 for frame in kept['quadros']))
        self.assertTrue(self.events(kept, 'cao-1', 'contato'))
        self.assertTrue(self.events(kept, 'cao-1', 'ruido'))
        for other in (adopted, fresh):
            self.assertEqual(kept['quadros'], other['quadros'])
            self.assertEqual(kept['estado'], other['estado'])

    def test_the_host_takes_the_creature_along(self):
        self.publish(hound() | dict(base=dict(classe='simbiotico', inteligencia=4, vinculo=dict(
            aceitos='', efeito='', morre_junto=True))))
        beings = [being('cao', hospedeiro='mara'), being('cao', (3, 0, 0)) | dict(id='sem-hospedeiro')]
        steps = [dict(vezes=5, pessoas=[person(1, 2, nome='A/npc/mara'), person(2, 2, nome='A/npc/ana', viva=False)]),
                 dict(vezes=5, pessoas=[person(1, 2, nome='A/npc/mara', viva=False)])]
        run = self.play(beings, steps)
        self.assertTrue(run['quadros'][4]['cao-1']['viva'])
        self.assertFalse(run['quadros'][5]['cao-1']['viva'])
        self.assertEqual(len(self.events(run, 'cao-1', 'morte')), 1)
        self.assertTrue(run['quadros'][-1]['sem-hospedeiro']['viva'])

    def test_a_held_creature_does_not_act(self):
        self.publish(hound())
        run = self.play([being('cao')], [dict(vezes=20, prender=.5, pessoas=[person(-1, 0)]), dict(vezes=30, pessoas=[person(-1, 0)])])
        spots = [frame['cao-1']['pes'] for frame in run['quadros']]
        self.assertEqual(spots[0], spots[12])
        self.assertNotEqual(spots[0], spots[-1])

    def test_a_save_from_another_version_is_refused_with_the_reason(self):
        self.publish(hound())
        saved = self.play([being('cao')], [dict(vezes=3)])['estado']
        self.play([being('cao')], [dict(vezes=1)], restaurar=saved)
        with self.assertRaisesRegex(ValueError, 'a criatura "cao-1" não está mais'):
            self.play([being('cao') | dict(id='outra')], [dict()], restaurar=saved)
        with self.assertRaisesRegex(ValueError, 'a criatura "outra" entrou na ocorrência depois'):
            self.play([being('cao'), being('cao') | dict(id='outra')], [dict()], restaurar=saved)
        # Mudar a ficha ajusta o estado; só o que ela já não tem como representar é recusado.
        self.publish(hound(), publicada='1' * 64)
        self.play([being('cao')], [dict()], restaurar=saved)
        changed = hound()
        changed['habilidades'][0]['dano'] = .5
        self.publish(changed)
        self.play([being('cao')], [dict()], restaurar=saved)
        saved['lista'][0]['estado']['forma'] = 'extinta'
        with self.assertRaisesRegex(ValueError, 'a espécie "cao" mudou depois deste salvamento'):
            self.play([being('cao')], [dict()], restaurar=saved)

    def test_a_wounded_creature_keeps_its_share_of_life_when_the_sheet_changes(self):
        self.publish(hound())
        saved = self.play([being('cao')], [dict(vezes=1)])['estado']
        body = saved['lista'][0]['estado']['corpo']
        part = next(iter(body['partes']))
        full = body.pop('vida_cheia')
        body['vida'], body['partes'][part]['dano'] = full * .75, full * .25
        changed = hound()
        changed['corpo']['vida'] = full * 5
        new = dict(changed['corpo']['partes'][0], id='chifre', nome='Chifre')
        changed['corpo']['partes'].append(new)
        self.publish(changed)
        after = self.play([being('cao')], [dict(vezes=1)], restaurar=saved)['estado']['lista'][0]['estado']['corpo']
        self.assertAlmostEqual(after['vida'], full * 5 * .75, places=4)
        self.assertEqual(after['partes']['chifre'], {'dano': 0, 'perdida': False})
        self.assertAlmostEqual(after['partes'][part]['dano'], full * .25, places=4)

    def test_transport_member_keeps_identity_and_refuses_changed_species(self):
        self.publish(hound())
        out = self.play([being('cao', (2, 0, -3))], [], transporte=True)
        native, carried = out['destino']['lista']
        self.assertEqual([native['id'], carried['id']], ['cao-1', 'origem/cao-1'])
        self.assertEqual(carried['estado']['individuo'], 'cao-1')
        self.assertEqual(carried['estado']['pes'], [2, 0, -3])
        self.assertEqual(carried['estado']['corpo'], out['carga']['estado']['corpo'])
        self.assertNotEqual(carried['estado']['corpo'], native['estado']['corpo'])
        self.assertGreater(carried['estado']['exposta'], 0)
        self.assertEqual(out['reaberto'], out['destino'])
        self.assertEqual(len(out['recusas']), 3)
        for refusal, reason in zip(out['recusas'], ('publicada ou disponível',
                                                     'mudou depois deste salvamento',
                                                     'identificador repetido')):
            with self.subTest(reason=reason):
                self.assertIn(reason, refusal['motivo'])
                self.assertTrue(refusal['intacto'])

    def test_only_a_published_species_can_be_played(self):
        with self.assertRaisesRegex(ValueError, r'criaturas\[0\].especie: a espécie "cao" não existe'):
            self.play([being('cao')], [dict()])
        self.publish(hound(), publicada='')
        with self.assertRaisesRegex(ValueError, r'criaturas\[0\].especie: a espécie "cao" ainda não foi publicada'):
            self.play([being('cao')], [dict()])

    def test_a_steady_scene_does_not_allocate(self):
        quiet = hound(sentidos=[sense('visao')], comportamentos=[]) | dict(habilidades=[])
        quiet['corpo']['partes'] = [part('todo')]
        self.publish(quiet)
        run = self.play([being('cao'), being('cao', (3, 0, 0)) | dict(id='outra')],
                        [dict(vezes=n, medir=n > 30, pessoas=[person(0, 0, velocidade=1.)]) for n in (30, 60)])
        self.assertEqual(run['alocacoes'], 0)


if __name__ == '__main__':
    unittest.main()
