"""Adaptador de terminal para o elenco (`cast.Shelf.request`)."""
import os
from pathlib import Path

import cast
import project
from structure import Invalid


def _apply_project(args):
    if getattr(args, 'project', None):
        os.environ['UMBRA_PROJECT'] = str(Path(args.project).expanduser().resolve())
        project._STATE = None


def _guard(function):
    def handler(args):
        _apply_project(args)
        try:
            return function(args)
        except Invalid as error:
            return dict(ok=False, error=str(error), detail=error.detail)
        except (OSError, ValueError, KeyError, TypeError, IndexError) as error:
            return dict(ok=False, error=str(error))
    return handler


def _list_command(_args):
    return cast.Shelf(oven_rebuild=False).request({'op': 'list'})


def _report_command(_args):
    return cast.Shelf(oven_rebuild=False).request({'op': 'report'})


def _check_command(args):
    action = {'op': 'check', 'file': args.file}
    if args.clips_file is not None:
        action['clips_file'] = args.clips_file
    return cast.Shelf(oven_rebuild=False).request(action)


def _add_command(args):
    action = {
        'op': 'add',
        'file': args.file,
        'id': args.id,
        'name': args.name,
    }
    if args.moves_like is not None:
        action['moves_like'] = args.moves_like
    if args.clip:
        action['clips'] = args.clip
    if args.height is not None:
        action['height'] = args.height
    if args.radius is not None:
        action['radius'] = args.radius
    return cast.Shelf(oven_rebuild=False).request(action)


def _set_command(args):
    action = {'op': 'set', 'id': args.id}
    if args.name is not None:
        action['name'] = args.name
    if args.file is not None:
        action['file'] = args.file
    if args.clear_moves_like:
        action['moves_like'] = ''
    elif args.moves_like is not None:
        action['moves_like'] = args.moves_like
    if args.clip:
        action['clips'] = args.clip
    if args.height is not None:
        action['height'] = args.height
    if args.radius is not None:
        action['radius'] = args.radius
    return cast.Shelf(oven_rebuild=False).request(action)


def _remove_command(args):
    return cast.Shelf(oven_rebuild=False).request({'op': 'remove', 'id': args.id})


def _undo_command(_args):
    return cast.Shelf(oven_rebuild=False).request({'op': 'undo'})


def _movement_set_command(args):
    action = {'op': 'movement_set', 'id': args.id}
    if args.name is not None:
        action['name'] = args.name
    if args.state:
        action['add_states'] = args.state
    if args.remove_state:
        action['remove_states'] = args.remove_state
    if args.run_from is not None:
        action['run_from'] = args.run_from
    if args.rate is not None:
        action['rate'] = args.rate
    if args.crouch_depth is not None:
        action['depth'] = args.crouch_depth
    if args.weight:
        action['weights'] = args.weight
    if args.reset:
        action['reset'] = args.reset
    return cast.Shelf(oven_rebuild=False).request(action)


def _movement_remove_command(args):
    return cast.Shelf(oven_rebuild=False).request({'op': 'movement_remove', 'id': args.id})


def register(commands):
    group = commands.add_parser('cast', help='Elenco de personagens do projeto', allow_abbrev=False)
    operations = group.add_subparsers(dest='operation', required=True)

    list_cmd = operations.add_parser('list', help='Listar personagens do elenco', allow_abbrev=False)
    list_cmd.add_argument('--project', metavar='PASTA', help='Pasta do projeto.')
    list_cmd.set_defaults(handler=_guard(_list_command))

    report_cmd = operations.add_parser('report', help='Mostrar tempo, memória e motivo da última preparação do elenco',
                                       allow_abbrev=False)
    report_cmd.add_argument('--project', metavar='PASTA', help='Pasta do projeto.')
    report_cmd.set_defaults(handler=_guard(_report_command))

    check_cmd = operations.add_parser('check', help='Conferir um arquivo de personagem sem gravar', allow_abbrev=False)
    check_cmd.add_argument('file', metavar='ARQ', help='Arquivo .glb, .gltf ou .fbx.')
    check_cmd.add_argument('--clips-file', metavar='ARQ', help='GLB/glTF/FBX opcional com animações extras.')
    check_cmd.add_argument('--project', metavar='PASTA', help='Pasta do projeto.')
    check_cmd.set_defaults(handler=_guard(_check_command))

    add_cmd = operations.add_parser('add', help='Importar um personagem para o projeto', allow_abbrev=False)
    add_cmd.add_argument('file', metavar='ARQ', help='Arquivo .glb, .gltf ou .fbx.')
    add_cmd.add_argument('--id', required=True, metavar='ID', help='Identificador único do personagem.')
    add_cmd.add_argument('--name', required=True, metavar='NOME', help='Nome exibido no editor.')
    add_cmd.add_argument('--moves-like', metavar='ID', help='Copiar movimento de outro personagem.')
    add_cmd.add_argument('--clip', action='append', metavar='NOME=CLIPE', help='Ligar um papel a um clipe.')
    add_cmd.add_argument('--height', type=float, metavar='M', help='Altura padrão em metros.')
    add_cmd.add_argument('--radius', type=float, metavar='M', help='Raio padrão em metros.')
    add_cmd.add_argument('--project', metavar='PASTA', help='Pasta do projeto.')
    add_cmd.set_defaults(handler=_guard(_add_command))

    set_cmd = operations.add_parser('set', help='Alterar dados ou clipes de um personagem', allow_abbrev=False)
    set_cmd.add_argument('id', metavar='ID', help='Identificador do personagem.')
    set_cmd.add_argument('--name', metavar='NOME', help='Novo nome exibido.')
    set_cmd.add_argument('--file', metavar='ARQ', help='Novo arquivo .glb, .gltf ou .fbx.')
    moves = set_cmd.add_mutually_exclusive_group()
    moves.add_argument('--moves-like', metavar='ID', help='Copiar movimento de outro personagem.')
    moves.add_argument('--clear-moves-like', action='store_true', help='Remover a referência de movimento.')
    set_cmd.add_argument('--clip', action='append', metavar='NOME=CLIPE', help='Ligar ou limpar (NOME=) um clipe.')
    set_cmd.add_argument('--height', type=float, metavar='M', help='Nova altura padrão em metros.')
    set_cmd.add_argument('--radius', type=float, metavar='M', help='Novo raio padrão em metros.')
    set_cmd.add_argument('--project', metavar='PASTA', help='Pasta do projeto.')
    set_cmd.set_defaults(handler=_guard(_set_command))

    remove_cmd = operations.add_parser('remove', help='Remover um personagem sem uso do elenco', allow_abbrev=False)
    remove_cmd.add_argument('id', metavar='ID', help='Identificador do personagem.')
    remove_cmd.add_argument('--project', metavar='PASTA', help='Pasta do projeto.')
    remove_cmd.set_defaults(handler=_guard(_remove_command))

    undo_cmd = operations.add_parser('undo', help='Desfazer a última alteração de elenco', allow_abbrev=False)
    undo_cmd.add_argument('--project', metavar='PASTA', help='Pasta do projeto.')
    undo_cmd.set_defaults(handler=_guard(_undo_command))

    mov_set_cmd = operations.add_parser('movement-set', help='Criar ou alterar um movimento nomeado', allow_abbrev=False)
    mov_set_cmd.add_argument('id', metavar='ID', help='Identificador único do movimento.')
    mov_set_cmd.add_argument('--name', metavar='NOME', help='Nome exibido do movimento.')
    mov_set_cmd.add_argument('--state', action='append', metavar='NOME=ESTILO[,ESTILO][@QUANDO]',
                             help='Acrescentar ou substituir um estado do movimento.')
    mov_set_cmd.add_argument('--remove-state', action='append', metavar='NOME',
                             help='Remover um estado pelo nome.')
    mov_set_cmd.add_argument('--run-from', type=float, metavar='M/S', help='Velocidade em que começa a corrida.')
    mov_set_cmd.add_argument('--rate', nargs=2, type=float, metavar=('MIN', 'MAX'),
                             help='Limites de ritmo da passada.')
    mov_set_cmd.add_argument('--crouch-depth', type=float, metavar='M', help='Altura extra ao agachar (m).')
    mov_set_cmd.add_argument('--weight', action='append', metavar='GRUPO=VALOR', help='Peso de um grupo de busca.')
    mov_set_cmd.add_argument('--reset', action='append', choices=('speeds', 'rate', 'depth', 'weights'),
                             help='Voltar um campo opcional ao padrão.')
    mov_set_cmd.add_argument('--project', metavar='PASTA', help='Pasta do projeto.')
    mov_set_cmd.set_defaults(handler=_guard(_movement_set_command))

    mov_remove_cmd = operations.add_parser('movement-remove', help='Remover um movimento nomeado sem uso', allow_abbrev=False)
    mov_remove_cmd.add_argument('id', metavar='ID', help='Identificador do movimento.')
    mov_remove_cmd.add_argument('--project', metavar='PASTA', help='Pasta do projeto.')
    mov_remove_cmd.set_defaults(handler=_guard(_movement_remove_command))
