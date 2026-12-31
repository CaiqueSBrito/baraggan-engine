"""Adaptador de terminal para a biblioteca de animações (`animation_library.request`)."""
import argparse
import json
from pathlib import Path

import animation_library
import cast_cli
from structure import Invalid

_PLAIN = ('file', 'id', 'source', 'search', 'category', 'name', 'speed', 'reverse', 'loop', 'root_motion',
          'clips', 'add', 'body', 'mode', 'translate', 'clip', 'profile', 'all', 'mesh_frame',
          'revision', 'model', 'instance', 'controller', 'profiles', 'character', 'expect_file')
_CREDITS = dict(author='autor', license='licenca', url='url', notes='notas')


def _marker(text):
    name, separator, seconds = text.rpartition('=')
    try:
        if not separator:
            raise ValueError
        return dict(name=name, time=float(seconds))
    except ValueError:
        raise Invalid('animation', 'markers', f'marcador inválido: {text!r}', 'Use NOME=SEGUNDOS.') from None


def _changed_pairs(pairs, unpairs):
    changes = {}
    for text in pairs or ():
        target, separator, origin = text.partition('=')
        if not separator or not target or not origin:
            raise Invalid('animation', 'pairs', f'par inválido: {text!r}', 'Use OSSO_DO_CORPO=OSSO_DA_FONTE.')
        changes[target] = origin
    return changes | dict.fromkeys(unpairs or ())


def _run(args):
    values = vars(args)
    action = {'op': args.operation}
    action.update({key: values[key] for key in _PLAIN if values.get(key) is not None})
    credits = {target: values[key] for key, target in _CREDITS.items() if values.get(key) is not None}
    if credits:
        action['credits'] = credits
    if values.get('trim') is not None:
        action['trim'] = values['trim']
    elif values.get('no_trim'):
        action['trim'] = None
    if values.get('marker'):
        action['markers'] = [_marker(text) for text in values['marker']]
    elif values.get('no_markers'):
        action['markers'] = []
    if values.get('pair') or values.get('unpair'):
        action['changes'] = _changed_pairs(values.get('pair'), values.get('unpair'))
    for key in ('definition', 'script'):
        if path := values.get(key):
            action[key] = json.loads(path.read_text(encoding='utf-8'))
    return animation_library.request(action)


def register(commands):
    group = commands.add_parser('animation', help='Biblioteca de animações do projeto', allow_abbrev=False)
    operations = group.add_subparsers(dest='operation', required=True)

    def add(name, text):
        parser = operations.add_parser(name, help=text, allow_abbrev=False)
        parser.add_argument('--project', metavar='PASTA', help='Pasta do projeto.')
        parser.set_defaults(handler=cast_cli._guard(_run))
        return parser

    def credits(parser):
        for flag, text in (('author', 'Autor'), ('license', 'Licença'), ('url', 'Endereço'), ('notes', 'Observações')):
            parser.add_argument(f'--{flag}', metavar='TEXTO', help=f'{text}; vazio apaga.')

    def draft(parser):
        parser.add_argument('--body', metavar='CORPO', help='Valor listado por `bodies`.')
        parser.add_argument('--mode', metavar='MODO', help='humanoide ou proprio; sem ele, pela leitura.')
        parser.add_argument('--pair', action='append', metavar='CORPO=FONTE', help='Corrigir um par (repetível).')
        parser.add_argument('--unpair', action='append', metavar='OSSO', help='Retirar o par de um osso do corpo.')
        parser.add_argument('--translate', action='append', metavar='OSSO',
                            help='Osso do corpo que recebe o deslocamento (repetível).')

    bodies = add('bodies', 'Listar os corpos do projeto e da engine')
    bodies.add_argument('--search', metavar='TEXTO', help='Palavras no caminho.')
    bodies.add_argument('--all', action='store_true', default=None, help='Incluir modelos sem pele.')

    proposal = add('suggest', 'Propor o pareamento de uma fonte com um corpo, sem gravar')
    proposal.add_argument('source', metavar='FONTE', help='Identificador da fonte.')
    draft(proposal)

    for operation, summary in (('check', 'Validar um pareamento sem gravar'),
                               ('profile-save', 'Gravar ou revisar um perfil de retargeting')):
        parser = add(operation, summary)
        parser.add_argument('--id', metavar='PERFIL', help='Perfil a revisar; sem ele, um novo.')
        parser.add_argument('--name', metavar='NOME', help='Nome do perfil.')
        parser.add_argument('--source', metavar='FONTE', help='Identificador da fonte.')
        draft(parser)

    add('profile-list', 'Listar os perfis e a situação de cada um')
    for name, text in (('profile-show', 'Mostrar um perfil e os ossos'), ('profile-remove', 'Retirar um perfil')):
        add(name, text).add_argument('id', metavar='PERFIL', help='Identificador do perfil.')

    trial = add('retarget', 'Ensaiar um clipe em um corpo, sem gravar')
    trial.add_argument('clip', metavar='CLIPE', help='Identificador do clipe.')
    trial.add_argument('--profile', metavar='PERFIL', help='Perfil salvo; sem ele, um rascunho com --body.')
    trial.add_argument('--character', metavar='ID', help='Personagem do catálogo de elenco.')
    trial.add_argument('--expect-file', metavar='ARQUIVO', help='Arquivo esperado do cartão do personagem.')
    trial.add_argument('--mesh-frame', type=int, metavar='N', help='Incluir a malha deformada do quadro (-1: repouso).')
    draft(trial)

    inspect = add('inspect', 'Conferir esqueletos e clipes de um arquivo sem gravar')
    inspect.add_argument('file', metavar='ARQ', help='Arquivo .glb, .gltf ou .fbx.')

    importer = add('import', 'Importar clipes para a biblioteca')
    importer.add_argument('file', metavar='ARQ', help='Arquivo .glb, .gltf ou .fbx.')
    importer.add_argument('--clip', action='append', dest='clips', metavar='NOME', help='Só este clipe (repetível).')
    importer.add_argument('--category', metavar='TEXTO', help='Categoria dos clipes importados.')
    credits(importer)

    listing = add('list', 'Listar e buscar clipes')
    listing.add_argument('--search', metavar='TEXTO', help='Palavras no nome, categoria, fonte ou créditos.')
    listing.add_argument('--category', metavar='TEXTO', help='Só esta categoria.')

    for name, text in (('show', 'Mostrar um clipe e sua fonte'), ('remove', 'Retirar um clipe da biblioteca')):
        add(name, text).add_argument('id', metavar='ID', help='Identificador do clipe.')

    for operation, summary in (('set', 'Ajustar um clipe sem alterar a fonte'),
                               ('preview', 'Amostrar as juntas de um clipe, com ajustes opcionais, sem gravar')):
        parser = add(operation, summary)
        parser.add_argument('id', metavar='ID', help='Identificador do clipe.')
        parser.add_argument('--name', metavar='NOME', help='Nome exibido.')
        parser.add_argument('--category', metavar='TEXTO', help='Categoria.')
        trim = parser.add_mutually_exclusive_group()
        trim.add_argument('--trim', nargs=2, type=float, metavar=('INICIO', 'FIM'), help='Recorte em segundos.')
        trim.add_argument('--no-trim', action='store_true', help='Voltar ao clipe inteiro.')
        parser.add_argument('--speed', type=float, metavar='X', help='Multiplicador de velocidade.')
        for flag, text in (('reverse', 'Tocar ao contrário.'), ('loop', 'Repetir.'),
                           ('root-motion', 'Usar o deslocamento da raiz.')):
            parser.add_argument(f'--{flag}', action=argparse.BooleanOptionalAction, help=text)
        markers = parser.add_mutually_exclusive_group()
        markers.add_argument('--marker', action='append', metavar='NOME=SEGUNDOS',
                             help='Marcador no tempo da fonte; a lista informada substitui a anterior.')
        markers.add_argument('--no-markers', action='store_true', help='Remover os marcadores.')

    owner = add('credits', 'Alterar os créditos de uma fonte')
    owner.add_argument('source', metavar='FONTE', help='Identificador da fonte.')
    credits(owner)

    again = add('reimport', 'Reler a fonte mantendo IDs e ajustes')
    again.add_argument('source', metavar='FONTE', help='Identificador da fonte.')
    again.add_argument('--file', metavar='ARQ', help='Arquivo novo; sem ele, o de origem.')
    again.add_argument('--add', action='append', metavar='NOME', help='Trazer também este clipe (repetível).')

    add('verify', 'Conferir se as fontes preservadas estão íntegras')
    add('undo', 'Desfazer a última alteração da biblioteca')

    add('controller-list', 'Listar Animation Blueprints e seus vínculos')
    add('controller-show', 'Ler o grafo e seus usuários').add_argument('id', metavar='ID')
    for op, text in (('controller-check', 'Validar um grafo sem gravar'),
                     ('controller-apply', 'Validar e salvar um grafo')):
        graph = add(op, text)
        graph.add_argument('id', metavar='ID')
        graph.add_argument('definition', type=Path, metavar='GRAFO.json')
        graph.add_argument('--revision', help='Revisão esperada da biblioteca.')
    rehearsal = add('controller-preview', 'Ensaiar estados, marcadores e retomada, sem gravar')
    rehearsal.add_argument('id', metavar='ID')
    rehearsal.add_argument('script', type=Path, metavar='PASSOS.json',
                           help='Lista de passos: set, fire, step, request, weight, save ou restore.')
    rehearsal.add_argument('--definition', type=Path, metavar='GRAFO.json', help='Ensaiar um rascunho em vez do grafo salvo.')
    rehearsal.add_argument('--revision', help='Revisão esperada da biblioteca.')
    binding = add('controller-bind', 'Vincular um controlador ao modelo ou a uma instância')
    binding.add_argument('--model', required=True, metavar='MODELO', help='ID no catálogo do elenco.')
    binding.add_argument('--instance', metavar='NPC', help='ID do NPC; sem controlador explícito, volta a herdar do modelo.')
    choice = binding.add_mutually_exclusive_group()
    choice.add_argument('--controller', metavar='ID', help='Controlador salvo.')
    choice.add_argument('--off', action='store_const', const='', dest='controller', help='Desativar neste vínculo.')
    binding.add_argument('--profile', action='append', dest='profiles', metavar='PERFIL',
                         help='Perfil do modelo, em ordem de preferência (repetível).')
    binding.add_argument('--revision', help='Revisão esperada da biblioteca.')
    add('controller-prepare', 'Compilar o pacote nativo de animações em .umbra/')
    add('controller-verify', 'Verificar controladores e vínculos de animação sem gravar')
