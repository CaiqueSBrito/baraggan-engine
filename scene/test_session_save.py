"""Partida salva sem ocorrência (src/gameplay/session.cpp), na sala sintética de `targets_probe.cpp`, sem GPU.

Cada `play` é uma execução do jogo: salvar numa e carregar noutra é fechar e abrir. A energia, a hora, o período e o céu são
de main.cpp e só se conferem no jogo; aqui um lugar falso faz as vezes dele. Rodar: `python3 -m unittest test_session_save`.
"""
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from test_blueprint_machine import graph, warn
from test_targets import ANA, BOX, DOOR, LAMP, OTHER, PICTURE, RULE, Bench, scene

SAVED = 'A partida atual foi mantida.'
START = ('evento.inicio', {})


def rule(nodes, *edges, **parameters):
    return scene({RULE: (graph(nodes, *edges, parameters=dict.fromkeys(parameters, 'alvo')), parameters)})


def scenario():
    """Ao usar a caixa: dica, o quadro some, a caixa anda e, 120 s de relógio depois (600 quadros), a mirada some."""
    return rule({
        'pedida': ('acao.pedida', {'acao': 'usar', 'grupo': 'objeto'}),
        'dica': ('tela.dica', {'texto': 'Leve a caixa'}),
        'sumir': ('alvo.mostrar', {'alvo': 'quadro', 'visivel': False}),
        'andar': ('alvo.mover', {'para': 'lugar'}),
        'prazo': ('alvo.prazo', {'nome': 'secar', 'segundos': 120, 'pelo_relogio': True}),
        'esperar': ('fluxo.esperar', {'segundos': 120, 'pelo_relogio': True}),
        'mirada': ('alvo.mostrar', {'visivel': False}),
        'venceu': ('alvo.venceu', {'nome': 'secar'}), 'nome': ('alvo.nome', {}), 'avisar': ('tela.avisar', {'segundos': 1}),
    }, 'pedida.saida dica.entrada', 'dica.saida sumir.entrada', 'sumir.saida andar.entrada', 'pedida.alvo andar.alvo',
        'andar.saida prazo.entrada', 'pedida.alvo prazo.alvo', 'prazo.saida esperar.entrada', 'esperar.saida mirada.entrada',
        'pedida.alvo mirada.alvo', 'venceu.saida avisar.entrada', 'venceu.alvo nome.alvo', 'nome.nome avisar.texto',
        quadro=PICTURE, lugar=ANA)


class SessionSave(Bench):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.file = Path(folder.name) / 'livre.json'

    def document(self):
        return json.loads(self.file.read_text(encoding='utf-8'))

    def refused(self, cause, **options):
        """Carregar recusa com `cause` e nada muda na partida."""
        before, answer, after = self.play(('mover', ['jogador', [-1, 0, 1]]), ('mover', [BOX, [-2, 0, -1]]), ('quadros', 3),
                                          ('partida', 0), ('carregar', str(self.file)), ('partida', 0), **options)[2:]
        self.assertEqual(answer, f'Sessão salva recusada: {cause}. {SAVED}')
        self.assertEqual(after, before)

    def test_distant_position_requires_terrain_and_survives_reopening(self):
        feet = [12000.125, 0, -13000.375]
        moved, saved = self.play(('mover', ['jogador', feet]), ('salvar', str(self.file)), grade_extensa=True)
        self.assertEqual((moved, saved), ('', ''))
        self.assertEqual(self.document()['exploracao']['posicao_xz'], [feet[0], feet[2]])
        loaded, at = self.play(('carregar', str(self.file)), ('lugar', 'jogador'), grade_extensa=True)
        self.assertEqual(loaded, '')
        self.near(at, feet)
        self.refused('o arquivo está incompleto ou foi alterado')

    def test_occupied_destination_preserves_player_and_camera(self):
        before, refusal, after = self.play(('partida', 0), ('mover', ['jogador', [-3, 0, 1]]), ('partida', 0))
        self.assertIn('não há espaço', refusal)
        self.assertEqual(after, before)

    def test_everything_comes_back_after_closing(self):
        cena = scenario()
        act = [('mover', ['jogador', [-1, 0, .5]]), ('quadros', 1), ('abrir', 0), ('olhar', [-.11, 1.2, .5]), ('usar', 0),
               ('olhar', [-3, .5, 1]), ('pedir', False), ('quadros', 300)]
        saved = self.play(*act, ('salvar', str(self.file)), ('partida', 0), cena=cena)
        self.assertEqual(saved[1:4], ['[E] Interruptor de luz', True, ''])
        look = [('luzes', 0), ('folha', 0), ('dica', 0), ('mira', 0), ('lugar', BOX), ('desenhos', 0), ('avisos', 0)]
        empty, partida, *now = self.play(('carregar', str(self.file)), ('partida', 0), *look, cena=cena)
        self.assertEqual(empty, '')
        self.assertEqual(partida, saved[4])
        lights, leaf, hint, _, place, drawn, _ = now
        self.assertEqual((lights, hint), ({LAMP: True, OTHER: True}, 'Leve a caixa'))
        self.assertGreater(abs(leaf[0]), .3)
        self.near(place, [-1.5, 0, 2.3])
        self.assertEqual({one[0]: one[3] for one in drawn}, {BOX: 1, PICTURE: 0})
        # A espera e o prazo contam o que faltava, e a espera ainda sabe quem estava na mira.
        early, there, late, gone = self.play(('carregar', str(self.file)), ('quadros', 295), ('avisos', 0), ('desenhos', 0),
                                             ('quadros', 10), ('avisos', 0), ('desenhos', 0), cena=cena)[1:]
        self.assertEqual((early, late), ([], ['caixote']))
        self.assertEqual(({one[0]: one[3] for one in there}, [[one[0], one[3]] for one in gone]), ({BOX: 1, PICTURE: 0}, [[BOX, 0]]))

    def test_what_the_file_does_not_mention_goes_back_to_the_plan(self):
        beam = ('raio', [[-4.5, .5, 1], [-1, .5, 1]])
        for without in ('saved', 'mundo'):
            with self.subTest(without=without):
                self.assertEqual(self.play(('salvar', str(self.file))), [''])
                if without == 'mundo':
                    document = self.document()
                    del document['mundo']
                    self.file.write_text(json.dumps(document), encoding='utf-8')
                out = self.play(('mover', [BOX, [-2, 0, -.5]]), ('mostrar', [PICTURE, False]), ('mostrar', [ANA, False]),
                                ('mover', [ANA, [-1, 0, -1]]), ('carregar', str(self.file)), beam, ('lugar', BOX), ('pessoas', 0),
                                ('lugar', ANA), ('demolir', 0), ('quadros', 1), beam)[4:]
                self.assertEqual((out[0], out[1], out[3], out[5]), ('', 13, [ANA], 13))
                self.near(out[2], [-3, 0, 1])
                self.near(out[4], [-1.5, 0, 2.3])

    def test_person_without_a_blueprint_comes_back_where_a_rule_left_her(self):
        self.play(('mover', [ANA, [-1, 0, -1]]), ('mostrar', [ANA, False]), ('salvar', str(self.file)))
        out = self.play(('carregar', str(self.file)), ('lugar', ANA), ('pessoas', 0), ('mostrar', [ANA, True]), ('pessoas', 0))
        self.near(out[1], [-1, 0, -1])
        self.assertEqual((out[2], out[4]), ([], [ANA]))

    def test_broken_file_changes_nothing(self):
        broken = 'o arquivo está incompleto ou foi alterado'
        self.play(('salvar', str(self.file)))
        whole, document = self.file.read_bytes(), self.document()
        for name, data in (('cut', whole[:len(whole) // 2]), ('empty', b''), ('other', b'[]'),
                           ('field', json.dumps({k: v for k, v in document.items() if k != 'camera'}).encode())):
            with self.subTest(name):
                self.file.write_bytes(data)
                self.refused(broken)
        self.assertEqual(document['versao'], 2)
        self.file.write_text(json.dumps(document | {'versao': 1}), encoding='utf-8')
        self.assertEqual(self.play(('carregar', str(self.file)))[0], '')
        self.file.write_text(json.dumps(document | {'versao': 3}), encoding='utf-8')
        self.refused('a versão do arquivo não serve para esta versão do jogo')
        self.file.write_text(json.dumps(document | {'mundo': {'lugar': {}}}), encoding='utf-8')
        self.refused('falta a hora')

    def test_another_character_is_refused(self):
        self.play(('salvar', str(self.file)), jogador='ana')
        self.refused('ela é do personagem "ana", e esta partida é de "bane"')

    def test_piece_that_is_gone_is_refused_by_name(self):
        self.play(('salvar', str(self.file)))
        document = self.document()
        gone = 'uma regra mudou "A/instance/vaso", que não existe mais neste lugar'
        for state, cause in (({'escondidos': ['A/instance/vaso']}, gone), ({'movidos': {'A/instance/vaso': [0, 0, 0]}}, gone),
                             ({'escondidos': [DOOR]}, f'uma regra mudou "{DOOR}", que não existe mais neste lugar'),
                             ({'movidos': {BOX: [0, 0]}}, 'a parte "alvos" do arquivo está errada')):
            with self.subTest(state):
                document['mundo']['alvos'] = state
                self.file.write_text(json.dumps(document), encoding='utf-8')
                self.refused(cause)

    def test_place_with_more_than_32_doors(self):
        count = 40
        cena = scene()
        cena['doors'] += [f'A/wall/fora{i}/door' for i in range(1, count)]
        cena['sound']['bodies'] += [0] * (count - 1)
        for one in cena['entities'].values():
            if 'bodies' in one:
                one['bodies'][0] += count - 1
        options = dict(cena=cena, portas=count)
        shut, far = self.play(('folha', 35), ('abrir', 35), ('folha', 35), **options)
        self.assertNotEqual(shut, far)
        self.assertEqual(self.play(('abrir', 35), ('salvar', str(self.file)), **options), [''])
        done, leaf = self.play(('carregar', str(self.file)), ('folha', 35), **options)
        self.assertEqual(done, '')
        self.near(leaf, far)

    def test_file_messages_and_names(self):
        self.assertEqual(self.play(('carregar', str(self.file))), ['Ainda não existe uma sessão salva.'])
        self.assertEqual(self.play(('carregar', str(self.file.parent))), ['Não foi possível abrir a sessão salva.'])
        self.assertEqual(self.play(('salvar', str(self.file.parent / 'nada' / 'livre.json'))),
                         ['Não foi possível salvar. O salvamento anterior não foi substituído.'])
        one, other, again, game = self.play(*(('arquivo', [package, published]) for package, published in (
            ('/a/casa.vig', False), ('/b/casa.vig', False), ('/a/casa.vig', False), ('/a/casa.vig', True))))
        self.assertRegex(one, r'^/dados/livre-[0-9a-f]{8}\.json$')
        self.assertEqual((again, game), (one, '/dados/livre.json'))
        self.assertNotEqual(other, one)


if __name__ == '__main__':
    unittest.main()
