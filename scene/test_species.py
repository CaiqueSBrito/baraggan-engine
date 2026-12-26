"""Criador de espécies pelo mesmo caminho da janela: só `Shelf.request`."""
from copy import deepcopy
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import numpy as np

import actors
import incident
import occurrence
import project
import species
import species_mesh
import species_schema as schema
from structure import Invalid

VIG001 = project.MODELS / 'Criaturas' / 'vig-001.glb'
SEM_ANIMACAO = species.SCENE / 'props' / 'vasilha.glb'
TYPES = {1: 'SCALAR', 2: 'VEC2', 3: 'VEC3', 4: 'VEC4', 16: 'MAT4'}
COMPONENTS = {'f': 5126, 'H': 5123, 'I': 5125}
# Formato combinado com o motor e com o painel. Mudou aqui, muda nos três.
CONTRACT = {
    'formato': 1, 'id': 'nova', 'nome': 'Nova', 'publicada': '',
    'base': {'origem': '', 'classe': '', 'secundarias': [], 'inteligencia': None,
             'vinculo': None, 'influencia': None, 'local': None, 'transito': None},
    'corpo': {'tipo': '',
              'modelo': {'recurso': '', 'altura': 1, 'raio': .3, 'escala': 1, 'eixo_z_para_cima': False},
              'vida': 1, 'partes': [], 'estagios': [], 'formas': [], 'mutacoes': []},
    'movimento': {'deslocamentos': {}, 'animacoes': '',
                  'clipes': {'parado': '', 'andar': '', 'alerta': '', 'ataque': '', 'recuo': '', 'dor': '',
                             'morte': '', 'mutacao': '', 'fuga': '', 'recolhido': ''},
                  'passada': .6},
    'mente': {'sentidos': [], 'memoria': {'guarda': [], 'segundos': 5}, 'rotina': [], 'comportamentos': []},
    'habilidades': [],
    'mundo': {'ecologia': '', 'vulnerabilidade': {'opcao': '', 'nota': ''}, 'contramedidas': [],
              'assinatura': '', 'consequencia': ''},
    'teste': {'digest': '', 'provas': {}},
}


def note(option='', text=''):
    return dict(opcao=option, nota=text)


def part(ident, name, meshes=(), bones=(), depends=()):
    return dict(id=ident, nome=name, malhas=list(meshes), ossos=list(bones), resistencia=.5, letal=False,
                arranca=True, dependem=list(depends))


def stage(ident, name, skills):
    return dict(id=ident, nome=name, resistencia=2.0, surge=dict(condicao='escuro', valor=.2),
                termina=dict(condicao='tempo', valor=12.0), ambiente='A luz oscila.', percebe='Um zumbido.',
                afeta=['luz', 'som'], habilidades=list(skills))


def skill(ident, name, **fields):
    return dict(id=ident, nome=name, exclusiva=True, tipo='ataque', liberada=True, partes=[], estagios=[], sentido='',
                aquisicao=note(), processamento=note(), execucao=note(), custo=note(), limitacao=note(),
                evidencia=note(), contramedida=note(), pd=1, alcance=1.5, preparo=.3, duracao=.4, recuo=.5,
                recarga=6.0, dano=.4, arco=2.4, regenera=None) | fields


def sense(ident, medium):
    return dict(id=ident, meio=medium, alcance=8.0, limiar=.2, angulo=360.0, atravessa=True)


class Glb:
    """GLB pequeno montado em memória."""

    def __init__(self):
        self.data = dict(asset=dict(version='2.0'), scene=0, scenes=[dict(nodes=[0])], nodes=[], meshes=[],
                         accessors=[], bufferViews=[])
        self.binary = b''

    def add(self, rows, kind='f'):
        rows = np.asarray(rows, dtype='<' + {'f': 'f4', 'H': 'u2', 'I': 'u4'}[kind])
        rows = rows.reshape(len(rows), -1)
        self.data['bufferViews'].append(dict(buffer=0, byteOffset=len(self.binary), byteLength=rows.nbytes))
        self.data['accessors'].append(dict(bufferView=len(self.data['bufferViews']) - 1, count=len(rows),
                                           componentType=COMPONENTS[kind], type=TYPES[rows.shape[1]]))
        self.binary += rows.tobytes() + b'\0' * (-rows.nbytes % 4)
        return len(self.data['accessors']) - 1

    def save(self, path):
        text = json.dumps(self.data | dict(buffers=[dict(byteLength=len(self.binary))])).encode()
        text += b' ' * (-len(text) % 4)
        body = struct.pack('<I4s', len(text), b'JSON') + text + struct.pack('<I4s', len(self.binary), b'BIN\0') + self.binary
        path.write_bytes(struct.pack('<4s2I', b'glTF', 2, 12 + len(body)) + body)
        return path


def armed(path, interpolation='LINEAR'):
    """Dois triângulos: um preso à raiz, outro ao braço, que gira 90° e sobe em degrau."""
    glb = Glb()
    points = [(0, 0, 0), (1, 0, 0), (0, 1, 0), (0, 1, 0), (1, 1, 0), (0, 2, 0)]
    joints, weights = [(0, 0, 0, 0)] * 3 + [(1, 0, 0, 0)] * 3, [(1, 0, 0, 0)] * 6
    binds = [np.eye(4), np.eye(4)]
    binds[1][3, 1] = -1  # Coluna de translação, já na ordem do glTF.
    glb.data['materials'] = [dict(pbrMetallicRoughness=dict(baseColorFactor=[1, 0, 0, 1]))]
    glb.data['meshes'] = [dict(primitives=[dict(material=0, attributes=dict(
        POSITION=glb.add(points), JOINTS_0=glb.add(joints, 'H'), WEIGHTS_0=glb.add(weights)))])]
    glb.data['nodes'] = [dict(name='Raiz', children=[1, 2]), dict(name='Braço', translation=[0, 1, 0]),
                         dict(name='Casca', mesh=0, skin=0)]
    glb.data['skins'] = [dict(joints=[0, 1], inverseBindMatrices=glb.add(np.stack(binds)))]
    times, half = glb.add([0., 1.]), 2 ** -.5
    glb.data['animations'] = [dict(name='Acenar', samplers=[
        dict(input=times, output=glb.add([(0, 0, 0, 1), (0, 0, half, half)]), interpolation=interpolation),
        dict(input=times, output=glb.add([(0, 1, 0), (0, 3, 0)]), interpolation='STEP')], channels=[
        dict(sampler=0, target=dict(node=1, path='rotation')),
        dict(sampler=1, target=dict(node=1, path='translation'))])]
    return glb.save(path)


def grid(side):
    """Folha ondulada de `side` × `side` quadrados."""
    axis = np.linspace(0, 1, side + 1)
    x, y = np.meshgrid(axis, axis)
    points = np.stack((x, y, .05 * np.sin(9 * x)), axis=-1).reshape(-1, 3)
    corner = (np.arange(side)[:, None] * (side + 1) + np.arange(side)).ravel()
    quads = np.stack((corner, corner + 1, corner + side + 2, corner, corner + side + 2, corner + side + 1), axis=1)
    return points, quads.ravel()


def paths(analysis, *, blocking):
    return {w['target'].partition('/')[2] for w in analysis['avisos'] if w['bloqueia'] == blocking}


class ShelfCase(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.shelf = species.Shelf(self.root / 'criaturas', self.root / 'cenas', self.root / 'previas', self.root / 'pacotes')

    def ask(self, op, **fields):
        # A janela só troca JSON: nada pode depender do objeto em memória.
        return json.loads(json.dumps(self.shelf.request(json.loads(json.dumps(dict(op=op, **fields))))))

    def options(self, value, path):
        return {o['id']: o['motivo'] for o in self.ask('check', especie=value)['analise']['opcoes'][path]}

    def preview(self, value, **changes):
        model = value['corpo']['modelo']
        answer = self.ask('mesh', **dict(recurso=model['recurso'], animacoes=value['movimento']['animacoes'],
                                         eixo_z_para_cima=model['eixo_z_para_cima'], escala=model['escala'],
                                         clipe='') | changes)
        return answer, np.fromfile(answer['arquivo'], species_mesh.VERTEX).reshape(answer['quadros'], -1)

    def keep(self, value, token):
        """Grava, reabre e confere que nada se perdeu; devolve o que a janela teria em mãos."""
        saved = self.ask('save', especie=value, token=token)
        opened = self.ask('open', id=value['id'])
        self.assertEqual(opened['especie'], value)
        self.assertEqual(opened['token'], saved['token'])
        self.assertEqual(opened['analise'], saved['analise'])
        return saved['token'], saved['analise']

    def with_body(self):
        """Espécie com corpo completa, montada etapa a etapa com gravação entre elas."""
        value, token = (self.ask('new', nome='Rastejador do porão')[key] for key in ('especie', 'token'))
        value['base'].update(origem='Porões úmidos', classe='simbiotico', inteligencia=2,
                             vinculo=dict(aceitos='Ratos', efeito='Divide o calor', morre_junto=False))
        token, _ = self.keep(value, token)
        value = self.ask('import', especie=value, alvo='modelo', arquivo=str(armed(self.root / 'corpo.glb')))['especie']
        value['corpo'].update(tipo='corpo', partes=[
            part('tronco', 'Tronco', bones=['Raiz']),
            part('braco', 'Braço', bones=['Braço'])])
        token, _ = self.keep(value, token)
        value['movimento'].update(deslocamentos=dict(chao=dict(velocidade=1.0),
                                                     fresta=dict(velocidade=.5, folga=.1)))
        value['movimento']['clipes'].update(alerta='Acenar', ataque='Acenar')
        token, _ = self.keep(value, token)
        value['mente'].update(sentidos=[sense('vibracao', 'tronco')],
                              memoria=dict(guarda=['som', 'lugar'], segundos=4.0),
                              rotina=[dict(acao='rondar', segundos=9.0)],
                              comportamentos=[dict(quando='ameaca', fazer='esconder', ritmo=1.2),
                                              dict(quando='som', fazer='investigar_som', ritmo=.8)])
        value['corpo']['partes'][0]['dependem'] = [dict(tipo='sentido', alvo='vibracao', efeito='para', fator=0.0)]
        token, _ = self.keep(value, token)
        value['habilidades'] = [skill(
            'bote', 'Bote', partes=['braco'], sentido='vibracao', aquisicao=note('sentido:vibracao'),
            processamento=note('abrigo'), execucao=note('parte:braco'), custo=note('expoe_parte'),
            limitacao=note('ruido_forte'), evidencia=note('marca'))]
        token, _ = self.keep(value, token)
        value['mundo'] = dict(ecologia='Come mofo.', vulnerabilidade=note('bote:ruido_forte'),
                              contramedidas=[dict(id='tambor', nome='Tambor', explora='vulnerabilidade')],
                              assinatura='Riscos no rodapé', consequencia='Os ratos voltam.')
        value['habilidades'][0]['contramedida'] = note('tambor')
        return value, *self.keep(value, token)

    def with_stages(self):
        value, token = (self.ask('new', nome='Sussurro')[key] for key in ('especie', 'token'))
        value['base'].update(classe='incorporeo', inteligencia=0)
        token, _ = self.keep(value, token)
        value['corpo'].update(tipo='manifestacao', estagios=[stage('zumbido', 'Zumbido', []), stage('vulto', 'Vulto', [])])
        token, _ = self.keep(value, token)
        value['movimento']['deslocamentos'] = dict(voo=dict(velocidade=2.0), chao=dict(velocidade=1.0))
        token, _ = self.keep(value, token)
        value['mente']['sentidos'] = [sense('emocoes', 'ambiente'), sense('audicao', 'vulto')]
        token, _ = self.keep(value, token)
        value['habilidades'] = [skill(
            'calafrio', 'Calafrio', estagios=['vulto'], sentido='emocoes', aquisicao=note('sentido:emocoes'),
            processamento=note('reage'), execucao=note('estagio:vulto'), custo=note('enfraquece_estagio'),
            limitacao=note('fim_estagio'), evidencia=note('temperatura'))]
        value['corpo']['estagios'][1]['habilidades'] = ['calafrio']
        token, _ = self.keep(value, token)
        value['mundo'] = dict(ecologia='Vive de medo.', vulnerabilidade=note('calafrio:fim_estagio'),
                              contramedidas=[dict(id='lampada', nome='Lâmpada', explora='calafrio:fim_estagio')],
                              assinatura='Salas frias', consequencia='A casa esquece.')
        value['habilidades'][0]['contramedida'] = note('lampada')
        return value, *self.keep(value, token)

    def states(self, analysis):
        return [step['estado'] for step in analysis['etapas']]


class ShelfTests(ShelfCase):
    def test_new_species_has_the_agreed_shape(self):
        answer = self.ask('new', nome=' Nova ')
        self.assertEqual(answer['especie'], CONTRACT)
        self.assertIsNone(answer['token'])
        self.assertEqual(self.ask('list'), dict(itens=[], erros=[]))
        self.assertEqual(paths(answer['analise'], blocking=True), {'base/classe', 'base/inteligencia', 'corpo/tipo'})
        self.assertEqual(self.states(answer['analise']), ['vazia'] * 7)
        self.assertEqual(set(answer['analise']['travados']) & {'/corpo', '/habilidades', '/mundo'},
                         {'/corpo', '/habilidades', '/mundo'})

    def test_identifiers_are_short_and_unique(self):
        name = 'Aparição muito antiga da estação ferroviária'
        first = self.ask('new', nome=name)['especie']
        self.ask('save', especie=first, token=None)
        second = self.ask('new', nome=name)['especie']
        self.assertNotEqual(first['id'], second['id'])
        for value in (first, second):
            self.assertRegex(value['id'], r'^[a-z0-9][a-z0-9-]{0,31}$')
        with self.assertRaisesRegex(ValueError, 'letras'):
            self.ask('new', nome='…')

    def test_both_kinds_of_species_reach_publication(self):
        for build in (self.with_body, self.with_stages):
            with self.subTest(build.__name__):
                value, token, analysis = build()
                self.assertEqual(paths(analysis, blocking=True), set())
                self.assertEqual(analysis['revisar'], [])
                self.assertEqual(self.states(analysis), ['completa'] * 6 + ['vazia'])
                with mock.patch.object(actors, 'pack_species', create=True,
                                       side_effect=lambda _, output, **__: output.write_bytes(b'pacote')) as pack:
                    done = self.ask('publish', id=value['id'], token=token)
                self.assertEqual(pack.call_args.args[0]['id'], value['id'])
                self.assertEqual((self.root / 'pacotes' / f'{value["id"]}.vig').read_bytes(), b'pacote')
                state = lambda: {i['id']: i['estado'] for i in self.ask('list')['itens']}[value['id']]
                self.assertEqual(state(), 'publicada')
                # A janela ainda tem a cópia anterior à publicação.
                value['mundo']['ecologia'] = 'Mudou de casa.'
                self.ask('save', especie=value, token=done['token'])
                self.assertEqual(state(), 'alterada')

    def test_refused_or_failed_publication_leaves_the_draft(self):
        value, token, _ = self.with_stages()
        broken = deepcopy(value)
        broken['corpo']['estagios'][0]['habilidades'] = ['sumida']
        token = self.ask('save', especie=broken, token=token)['token']
        with mock.patch.object(actors, 'pack_species', create=True, side_effect=ValueError('sem malha')) as pack:
            with self.assertRaisesRegex(ValueError, 'sumida'):
                self.ask('publish', id=value['id'], token=token)
            # A janela ainda tem a ficha anterior a uma gravação feita por fora.
            fresh = self.ask('save', especie=value, token=token)['token']
            with self.assertRaisesRegex(ValueError, 'mudou no disco'):
                self.ask('publish', id=value['id'], token=token)
            pack.assert_not_called()
            with self.assertRaisesRegex(ValueError, 'sem malha'):
                self.ask('publish', id=value['id'], token=fresh)
        self.assertEqual(self.ask('open', id=value['id'])['especie'], value)

    def test_class_change_marks_everything_and_loses_nothing(self):
        value, token, _ = self.with_body()
        changed = deepcopy(value)
        changed['base']['classe'] = 'incorporeo'
        token, analysis = self.keep(changed, token)
        self.assertLessEqual({'/base/vinculo', '/corpo/tipo', '/corpo/partes', '/mente/sentidos/0/meio',
                              '/habilidades/0/partes', '/habilidades/0/execucao/opcao'}, set(analysis['revisar']))
        self.assertEqual(paths(analysis, blocking=True), set())
        back = deepcopy(changed)
        back['base']['classe'] = 'simbiotico'
        self.assertEqual(back, value)
        self.assertEqual(self.keep(back, token)[1]['revisar'], [])

        value, token, _ = self.with_stages()
        value['base']['classe'] = 'corporeo'
        self.assertLessEqual({'/corpo/tipo', '/corpo/estagios', '/mente/sentidos/1/meio', '/habilidades/0/estagios',
                              '/habilidades/0/execucao/opcao'}, set(self.keep(value, token)[1]['revisar']))

    def test_old_token_is_refused(self):
        value = self.ask('new', nome='Velha')['especie']
        first = self.ask('save', especie=value, token=None)['token']
        with self.assertRaisesRegex(ValueError, 'mudou no disco'):
            self.ask('save', especie=value, token=None)
        value['nome'] = 'Outra'
        self.ask('save', especie=value, token=first)
        with self.assertRaisesRegex(ValueError, 'mudou no disco'):
            self.ask('save', especie=value, token=first)

    def test_malformed_card_is_refused_and_listed(self):
        value = self.ask('new', nome='Torta')['especie']
        for path, wrong in ((('corpo', 'vida'), 'muita'), (('corpo', 'vida'), 1e39), (('mente', 'memoria'), []), (('extra',), 1),
                            (('movimento', 'deslocamentos'), {'nado': {'velocidade': 1}})):
            bad = deepcopy(value)
            owner = bad
            for key in path[:-1]:
                owner = owner[key]
            owner[path[-1]] = wrong
            with self.subTest(path), self.assertRaises(ValueError):
                self.ask('save', especie=bad, token=None)
        self.ask('save', especie=value, token=None)
        (self.root / 'criaturas' / 'ruim.json').write_text('{"formato": 9}')
        listed = self.ask('list')
        self.assertEqual([item['id'] for item in listed['itens']], ['torta'])
        self.assertEqual([item['id'] for item in listed['erros']], ['ruim'])

    def test_import_refuses_what_the_target_cannot_use(self):
        value = self.ask('new', nome='Importada')['especie']
        text = self.root / 'texto.glb'
        text.write_bytes(b'nao sou um glb, so um texto')
        for target, file, reason in (('modelo', text, 'GLB'), ('animacoes', SEM_ANIMACAO, 'animação'),
                                     ('modelo', self.root / 'nada.glb', 'ler')):
            with self.subTest(target=target, file=file.name), self.assertRaisesRegex(ValueError, reason):
                self.ask('import', especie=value, alvo=target, arquivo=str(file))
        self.assertFalse((self.root / 'cenas' / 'imports').exists())
        source = armed(self.root / 'clipes.glb')
        found = self.ask('import', especie=value, alvo='animacoes', arquivo=str(source))['especie']
        self.assertEqual((self.root / 'cenas' / found['movimento']['animacoes']).read_bytes(), source.read_bytes())
        self.assertEqual(self.options(found, '/movimento/clipes/andar'), {'Acenar': ''})


class AnalysisTests(ShelfCase):
    def test_grade_six_is_offered_but_blocked(self):
        value, _, _ = self.with_body()
        value['base']['inteligencia'] = 6
        analysis = self.ask('check', especie=value)['analise']
        self.assertEqual({o['id']: o['motivo'] for o in analysis['opcoes']['/base/inteligencia']},
                         {grade: 'mecânica a definir' if grade == 6 else '' for grade in range(7)})
        self.assertEqual(paths(analysis, blocking=True), {'base/inteligencia'})

    def test_grade_filters_behaviour(self):
        value = self.ask('new', nome='Mente')['especie']
        path = '/mente/comportamentos/*/fazer'
        value['base']['inteligencia'] = 2
        offered = self.options(value, path)
        self.assertEqual(offered['esconder'], '')
        self.assertIn('III', offered['armar_armadilha'])
        value['base']['inteligencia'] = 4
        self.assertIn('ainda não tem conversa', self.options(value, path)['mentir'])
        value['base']['inteligencia'] = 5
        self.assertIn('Superior conversa', self.options(value, path)['negociar'])
        self.assertEqual(self.options(value, path)['preparar_plano'], '')

    def test_broken_references_and_ranges_block(self):
        value, _, _ = self.with_body()
        cases = (
            ('corpo/partes/0/ossos', lambda v: v['corpo']['partes'][0].update(ossos=['Cauda'])),
            ('corpo/partes/0/dependem/0/alvo', lambda v: v['mente'].update(sentidos=[])),
            ('corpo/modelo/recurso', lambda v: v['corpo']['modelo'].update(recurso='imports/sumiu.glb')),
            ('corpo/partes', lambda v: v['corpo'].update(partes=[])),
            ('movimento/clipes/ataque', lambda v: v['movimento']['clipes'].update(ataque='Pular')),
            ('movimento/deslocamentos/fresta/folga', lambda v: v['movimento']['deslocamentos']['fresta'].update(folga=0)),
            ('mente/sentidos/0/meio', lambda v: v['mente']['sentidos'][0].update(meio='cauda')),
            ('mente/sentidos/0/angulo', lambda v: v['mente']['sentidos'][0].update(angulo=400)),
            ('habilidades/0/pd', lambda v: v['habilidades'][0].update(pd=6)),
            # O jogo lê os números de todas as causas, não só os da escolhida.
            ('corpo/mutacoes/0/quantidade', lambda v: v['corpo'].update(mutacoes=[
                schema.MUTATION.default() | dict(id='muda', causa='tempo', estado='viva', segundos=5.0, quantidade=-1.0)])),
            ('corpo/estagios/0/id', lambda v: v['corpo'].update(estagios=[stage('braco', 'Braço', [])])),
            ('habilidades/0/tipo', lambda v: v['habilidades'][0].update(tipo='')),
            ('habilidades/0/execucao', lambda v: v['habilidades'][0].update(execucao=note('parte:cauda'))),
        )
        for path, change in cases:
            broken = deepcopy(value)
            change(broken)
            with self.subTest(path):
                self.assertIn(path, paths(self.ask('check', especie=broken)['analise'], blocking=True))

    def test_forms_mutations_and_regrowth_follow_the_parts(self):
        value, _, _ = self.with_body()
        value['base'].update(classe='metamorfico', vinculo=None)
        value['corpo']['formas'] = [dict(id='casulo', nome='Casulo', partes=['tronco'])]
        value['habilidades'] += [skill('salto', 'Salto', exclusiva=False, liberada=False),
                                 skill('brotar', 'Brotar', exclusiva=False, tipo='regeneracao',
                                       regenera=dict(parte='braco', segundos=60.0, vida=.2))]
        value['corpo']['mutacoes'] = [dict(
            id='muda', nome='Muda', causa='exposicao', partes=[], perdas=0, segundos=5.0, estado='', consome='',
            quantidade=0.0, agente='sol', transicao=3.0, retira=['braco'], acrescenta=[], forma='casulo',
            libera=['salto'])]
        analysis = self.ask('check', especie=value)['analise']
        self.assertEqual((paths(analysis, blocking=True), analysis['revisar']), (set(), []))
        value['corpo']['partes'].pop()
        value['corpo']['formas'] = []
        value['corpo']['mutacoes'][0]['agente'] = ''
        self.assertLessEqual({'corpo/mutacoes/0/retira', 'corpo/mutacoes/0/forma', 'corpo/mutacoes/0/agente',
                              'habilidades/2/regenera/parte', 'habilidades/0/partes', 'habilidades/0/execucao'},
                             paths(self.ask('check', especie=value)['analise'], blocking=True))

    def test_step_with_something_missing_is_not_complete(self):
        value, _, _ = self.with_body()
        value['base']['secundarias'] = ['metamorfico']  # Pede uma forma alternativa.
        value['movimento']['clipes']['alerta'] = ''
        states = self.states(self.ask('check', especie=value)['analise'])
        self.assertEqual(states[1:4], ['revisar', 'revisar', 'completa'])

    def test_large_values_above_one_are_valid(self):
        value, _, _ = self.with_body()
        value['corpo']['partes'][0]['resistencia'] = 3.0
        value['habilidades'][0].update(dano=2.5, arco=3.1)
        self.assertEqual(paths(self.ask('check', especie=value)['analise'], blocking=True), set())

    def test_item_options_differ_from_the_general_ones(self):
        value, _, _ = self.with_body()
        analysis = self.ask('check', especie=value)['analise']['opcoes']
        reason = lambda path, ident: next(o['motivo'] for o in analysis[path] if o['id'] == ident)
        self.assertTrue(reason('/mente/sentidos/*/id', 'vibracao'))
        self.assertEqual(reason('/mente/sentidos/0/id', 'vibracao'), '')
        self.assertTrue(reason('/habilidades/0/limitacao/opcao', 'sem_visao'))
        self.assertEqual(reason('/base/secundarias', 'simbiotico'), 'já é a classe principal')

    def test_replaced_limitation_reaches_weakness_and_counter(self):
        value, _, _ = self.with_body()
        value['habilidades'][0]['limitacao'] = note('fora_alcance')
        self.assertEqual(self.ask('check', especie=value)['analise']['revisar'],
                         ['/habilidades/0/contramedida/opcao', '/mundo/vulnerabilidade/opcao'])

    def test_proof_belongs_to_the_tested_content(self):
        value, _, analysis = self.with_body()
        value['teste'] = dict(digest=analysis['digest'], provas=dict(vibracao='igual'))
        analysis = self.ask('check', especie=value)['analise']
        self.assertIn('Agiu igual sem vibração: usa informação que não deveria ter.',
                      [w['text'] for w in analysis['avisos']])
        self.assertEqual(paths(analysis, blocking=True), set())
        self.assertEqual(self.states(analysis)[6], 'completa')
        value['corpo']['vida'] = 2.0
        self.assertEqual(self.states(self.ask('check', especie=value)['analise'])[6], 'revisar')

    def test_what_the_game_does_not_do_yet_is_told_without_blocking(self):
        value, _, _ = self.with_body()
        value['corpo']['mutacoes'] = [schema.MUTATION.default() | dict(
            id='engorda', nome='Engorda', causa='alimentacao', consome='mofo', quantidade=2.0, retira=['braco'])]
        texts = lambda: {w['target'].partition('/')[2]: w['text'] for w in self.ask('check', especie=value)['analise']['avisos']
                         if not w['bloqueia']}
        told = texts()
        self.assertIn('só acontece na sala de teste', told['corpo/mutacoes/0/causa'])
        value['corpo']['mutacoes'][0].update(causa='tempo', estado='viva', segundos=5.0)
        told = texts()
        self.assertNotIn('corpo/mutacoes/0/causa', told)

    def test_shipped_species_is_published_as_written(self):
        shelf = species.Shelf(project.CREATURES, project.SCENES, self.root)
        for item in shelf.request(dict(op='list'))['itens']:
            opened = shelf.request(dict(op='open', id=item['id']))
            with self.subTest(item['id']):
                self.assertEqual(paths(opened['analise'], blocking=True), set())
                self.assertEqual(opened['analise']['revisar'], [])
                self.assertEqual(item['estado'], 'publicada')


class MeshTests(ShelfCase):
    def imported(self, source):
        return self.ask('import', especie=self.ask('new', nome='Malha')['especie'], alvo='modelo',
                        arquivo=str(source))['especie']

    def test_real_model_lies_on_the_floor(self):
        value = self.imported(VIG001)
        value['corpo']['modelo'].update(escala=2.0)
        answer, frames = self.preview(value)
        self.assertEqual(species_mesh.VERTEX.itemsize, 28)
        self.assertEqual(Path(answer['arquivo']).stat().st_size, answer['triangulos'] * 3 * 28)
        self.assertEqual({p['malha'] for p in answer['partes']},
                         {'Mantle', 'LeftMembrane', 'RightMembrane', 'Filaments', 'Nodule'})
        self.assertEqual(sum(p['quantos'] for p in answer['partes']), answer['triangulos'])
        self.assertEqual((answer['quadros'], len(answer['ossos']), len(answer['clipes'])), (1, 40, 9))
        points = frames[0]['position']
        np.testing.assert_allclose((points.min(axis=0), points.max(axis=0)), (answer['baixo'], answer['alto']), atol=1e-6)
        np.testing.assert_allclose(points.min(axis=0)[1], 0, atol=1e-6)
        # Deitado sem girar o eixo: a espessura do bicho fica em Y. A frente é +Z e os filamentos ficam atrás.
        np.testing.assert_allclose(np.ptp(points, axis=0), (.79, .2480, 1.0304), atol=1e-3)
        filaments = [p for p in answer['partes'] if p['malha'] == 'Filaments']
        for row in filaments:
            limbs = points[row['primeiro'] * 3:(row['primeiro'] + row['quantos']) * 3]
            self.assertLess(limbs[:, 2].max(), -.3)
        self.assertGreater(len(np.unique(frames[0]['color'], axis=0)), 10)

    def test_clip_moves_only_its_bone(self):
        value = self.imported(armed(self.root / 'braco.glb'))
        answer, frames = self.preview(value, clipe='Acenar')
        self.assertEqual(answer['partes'], [
            dict(malha='Casca', osso='Raiz', acima=[], primeiro=0, quantos=1),
            dict(malha='Casca', osso='Braço', acima=['Raiz'], primeiro=1, quantos=1)])
        self.assertEqual((answer['ossos'], answer['clipes']), (['Raiz', 'Braço'], [dict(nome='Acenar', segundos=1.0)]))
        self.assertEqual((answer['segundos'], len(frames)), (1.0, answer['quadros']))
        self.assertLessEqual(answer['quadros'], 48)
        points = frames['position']
        np.testing.assert_allclose(points[:, :3], np.broadcast_to(points[0, :3], (len(points), 3, 3)), atol=1e-6)
        np.testing.assert_allclose(points[0, 3:], [(0, 1, 0), (1, 1, 0), (0, 2, 0)], atol=1e-6)
        np.testing.assert_allclose(points[-1, 3:], [(0, 3, 0), (0, 4, 0), (-1, 3, 0)], atol=1e-6)
        middle = len(points) // 2  # A rotação já está na metade; a subida em degrau ainda não aconteceu.
        half = 2 ** -.5
        np.testing.assert_allclose(points[middle, 3:5], [(0, 1, 0), (half, 1 + half, 0)], atol=1e-6)
        np.testing.assert_allclose(frames['normal'], np.broadcast_to((0, 0, 1), frames['normal'].shape), atol=1e-6)
        self.assertEqual(frames[0]['color'][0].tolist(), [255, 0, 0, 255])
        self.assertEqual(len(self.preview(value)[1]), 1)

    def test_clips_from_another_file_match_by_name(self):
        value = self.imported(armed(self.root / 'braco.glb'))
        other = Glb()
        other.data['nodes'] = [dict(name='Outro'), dict(name='Braço')]
        times = other.add([0., .5])
        other.data['animations'] = [dict(name=name, samplers=[dict(input=times, output=other.add([(0, 1, 0), (0, 2, 0)]))],
                                         channels=[dict(sampler=0, target=dict(node=node, path='translation'))])
                                    for name, node in (('Subir', 1), ('Alheio', 0))]
        value = self.ask('import', especie=value, alvo='animacoes', arquivo=str(other.save(self.root / 'o.glb')))['especie']
        _, frames = self.preview(value, clipe='Subir')
        np.testing.assert_allclose(frames['position'][-1, 3], (0, 2, 0), atol=1e-6)
        for clip, reason in (('Alheio', 'não move'), ('Nenhum', 'não existe')):
            with self.subTest(clip), self.assertRaisesRegex(ValueError, reason):
                self.preview(value, clipe=clip)

    def test_unsupported_interpolation_is_named(self):
        value = self.imported(armed(self.root / 'curva.glb', 'CUBICSPLINE'))
        with self.assertRaisesRegex(ValueError, 'CUBICSPLINE'):
            self.preview(value, clipe='Acenar')

    def test_dense_model_is_reduced_and_small_part_survives(self):
        glb = Glb()
        points, faces = grid(200)
        colors = np.where(points[:, :1] < .5, (1., 0, 0), (0, 0, 1.))
        glb.data['meshes'] = [
            dict(primitives=[dict(attributes=dict(POSITION=glb.add(points), COLOR_0=glb.add(colors)),
                                  indices=glb.add(faces, 'I'))]),
            dict(primitives=[dict(attributes=dict(POSITION=glb.add([(0, 0, 1), (1, 0, 1), (0, 1, 1)])))])]
        glb.data['nodes'] = [dict(name='Folha', mesh=0, children=[1]), dict(name='Espinho', mesh=1)]
        answer, frames = self.preview(self.imported(glb.save(self.root / 'densa.glb')))
        count = {p['malha']: p['quantos'] for p in answer['partes']}
        self.assertLessEqual(answer['triangulos'], 24000)
        self.assertGreater(count['Folha'], 4000)
        self.assertEqual(count['Espinho'], 1)
        np.testing.assert_allclose(answer['alto'], (1, 1, 1), atol=.02)
        sheet = frames[0][:count['Folha'] * 3]
        self.assertGreater(sheet['normal'][:, 2].min(), .5)
        for side, color in ((sheet['position'][:, 0] < .4, (255, 0, 0)), (sheet['position'][:, 0] > .6, (0, 0, 255))):
            np.testing.assert_array_equal(np.unique(sheet['color'][side, :3], axis=0), [color])


class OccurrenceCreaturesTests(unittest.TestCase):
    """A chave `criaturas` é opcional: sem ela a ocorrência sai como antes."""

    def setUp(self):
        self.data = json.loads((project.OCCURRENCES / 'vig-001.json').read_text(encoding='utf-8'))
        self.data.pop('criaturas', None)
        self.creature = dict(id='c1', especie='sussurro', posicao=[0, 0, 0], direcao=0, ferimentos={'tronco': .3},
                             memoria=[dict(sentido='audicao', posicao=[1, 0, 2])], traumas=['tambor'],
                             adaptacoes=[dict(agente='som', fator=.5)], territorio=dict(centro=[0, 0, 0], raio=3),
                             hospedeiro=None)

    def test_absent_key_stays_absent(self):
        self.assertNotIn('criaturas', occurrence.validate(self.data))

    def test_individual_survives_validation(self):
        self.data['criaturas'] = [self.creature]
        self.assertEqual(occurrence.validate(self.data)['criaturas'], [self.creature])

    def test_wrong_species_points_to_the_field(self):
        self.data['criaturas'] = [self.creature | dict(especie='Com Espaço')]
        with self.assertRaises(Invalid) as caught:
            occurrence.validate(self.data)
        self.assertIn('criaturas[0].especie', str(caught.exception))


class LaunchTests(ShelfCase):
    """Antes de abrir o jogo: a espécie posta tem de ser a publicada."""

    def check(self, *placed, cast=''):
        incident.require_species(dict(elenco=cast, criaturas=[dict(especie=ident) for ident in placed]),
                                 self.root / 'criaturas', self.root / 'pacotes')

    def test_only_the_published_content_opens_the_game(self):
        value, token, _ = self.with_stages()
        with self.assertRaisesRegex(ValueError, '"sussurro" ainda não foi publicada'):
            self.check('sussurro')
        with mock.patch.object(actors, 'pack_species', side_effect=lambda _, output, **__: output.write_bytes(b'pacote')):
            token = self.ask('publish', id='sussurro', token=token)['token']
        self.check('sussurro', 'sussurro')
        package = self.root / 'pacotes' / 'sussurro.vig'
        package.unlink()
        with self.assertRaisesRegex(ValueError, 'O modelo da espécie "sussurro"'):
            self.check('sussurro')
        package.write_bytes(b'pacote')
        value['mundo']['ecologia'] = 'Mudou de casa.'
        self.ask('save', especie=value, token=token)
        with self.assertRaisesRegex(ValueError, '"sussurro" mudou depois de publicada'):
            self.check('sussurro')
        with self.assertRaisesRegex(ValueError, '"sumida" não existe'):
            self.check('sumida')

    def test_cast_species_needs_no_package_of_its_own(self):
        incident.require_species(dict(elenco='venn'), packages=self.root)
        with self.assertRaisesRegex(ValueError, '"vig-001" não existe'):
            self.check(cast='venn')


if __name__ == '__main__':
    unittest.main()
