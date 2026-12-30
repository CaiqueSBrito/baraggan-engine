"""Adaptador de terminal para a prateleira de espécies (`species.Shelf.request`)."""
import argparse
import re

import blueprint
from structure import Invalid

SCHEMA_ERROR_RE = re.compile(r'^(/[a-zA-Z0-9_/-]*): (.+)$')
ERROR_BY_OP = {
    'list': ('species', 'Confira os arquivos em criaturas/.'),
    'open': ('id', 'Consulte as espécies existentes com ./engine/run species list.'),
    'new': ('name', 'Informe um nome com ao menos uma letra ou número.'),
    'check': ('species', 'Confira a ficha JSON contra o esquema de espécie.'),
    'save': ('token', 'Consulte a versão atual com ./engine/run species show e use o token lido.'),
    'import': ('file', 'Informe um arquivo GLB legível e compatível com --target.'),
    'mesh': ('resource', 'Confira o modelo, a escala e o clipe informados.'),
    'publish': ('species', 'Confira o ID, o token atual em ./engine/run species show e os bloqueios em ./engine/run species check.'),
}


def _entity(ident=None, data=None):
    if isinstance(ident, str) and ident:
        return f'species/{ident}'
    if isinstance(data, dict) and isinstance(data.get('id'), str) and data['id']:
        return f'species/{data["id"]}'
    return 'species'


def _shelf():
    import project
    import species

    return species.Shelf(project.CREATURES, project.SCENES, project.BUILD / 'dev' / 'especies', project.BUILD / 'especies')


def _read_species(path):
    try:
        return blueprint._input(path)
    except (OSError, ValueError) as error:
        raise Invalid('species', 'species', str(error),
                      'Informe um arquivo JSON válido ou - para entrada padrão.') from error


def _translate_error(op, entity, error):
    text = str(error)
    match = SCHEMA_ERROR_RE.match(text)
    if match:
        return Invalid(entity, match.group(1), match.group(2),
                       'Ajuste o campo conforme o esquema de espécie e confira com ./engine/run species check.')
    field, fix = ERROR_BY_OP.get(op, (op, 'Confira os argumentos com ./engine/run species --help.'))
    return Invalid(entity, field, text, fix)


def _request(shelf, action, entity):
    try:
        return shelf.request(action)
    except (OSError, ValueError, KeyError, TypeError, IndexError, AttributeError) as error:
        raise _translate_error(action['op'], entity, error) from error


def _list_command(_args):
    return _request(_shelf(), {'op': 'list'}, 'species')


def _show_command(args):
    return _request(_shelf(), {'op': 'open', 'id': args.id}, _entity(args.id))


def _new_command(args):
    return _request(_shelf(), {'op': 'new', 'nome': args.name}, 'species')


def _check_command(args):
    shelf = _shelf()
    if args.species is not None:
        data = _read_species(args.species)
        return _request(shelf, {'op': 'check', 'especie': data}, _entity(data=data))
    entity = _entity(args.id)
    opened = _request(shelf, {'op': 'open', 'id': args.id}, entity)
    return _request(shelf, {'op': 'check', 'especie': opened['especie']}, entity)


def _save_command(args):
    shelf = _shelf()
    data = _read_species(args.species)
    return _request(shelf, {'op': 'save', 'especie': data, 'token': args.token}, _entity(data=data))


def _import_command(args):
    shelf = _shelf()
    data = _read_species(args.species)
    action = {'op': 'import', 'especie': data, 'alvo': args.target, 'arquivo': str(args.file)}
    return _request(shelf, action, _entity(data=data))


def _mesh_command(args):
    shelf = _shelf()
    if args.species is not None:
        import species_schema

        data = _read_species(args.species)
        entity = _entity(data=data)
        try:
            value = species_schema.validate(data)
        except (ValueError, KeyError, TypeError, IndexError, AttributeError) as error:
            raise _translate_error('check', entity, error) from error
        model = value['corpo']['modelo']
        resource = model['recurso']
        animations = value['movimento']['animacoes']
        z_up = model['eixo_z_para_cima']
        scale = model['escala']
    elif args.id is not None:
        entity = _entity(args.id)
        value = _request(shelf, {'op': 'open', 'id': args.id}, entity)['especie']
        model = value['corpo']['modelo']
        resource = model['recurso']
        animations = value['movimento']['animacoes']
        z_up = model['eixo_z_para_cima']
        scale = model['escala']
    else:
        entity = 'species'
        resource = args.resource
        animations = ''
        z_up = False
        scale = 1.0
    if args.animations is not None:
        animations = args.animations
    if args.z_up is not None:
        z_up = args.z_up
    if args.scale is not None:
        scale = args.scale
    action = {
        'op': 'mesh',
        'recurso': resource,
        'animacoes': animations,
        'eixo_z_para_cima': z_up,
        'escala': scale,
        'clipe': args.clip,
    }
    return _request(shelf, action, entity)


def _publish_command(args):
    return _request(_shelf(), {'op': 'publish', 'id': args.id, 'token': args.token}, _entity(args.id))


def _guard(function):
    def handler(args):
        try:
            return function(args)
        except Invalid as error:
            return dict(ok=False, error=str(error), detail=error.detail)
    return handler


def register(commands):
    group = commands.add_parser('species', help='Prateleira de espécies da Baraggan Engine', allow_abbrev=False)
    operations = group.add_subparsers(dest='operation', required=True)

    list_cmd = operations.add_parser('list', help='Listar espécies da prateleira', allow_abbrev=False)
    list_cmd.set_defaults(handler=_guard(_list_command))

    show_cmd = operations.add_parser('show', help='Abrir uma espécie e sua análise', allow_abbrev=False)
    show_cmd.add_argument('id', help='Identificador da espécie.')
    show_cmd.set_defaults(handler=_guard(_show_command))

    new_cmd = operations.add_parser('new', help='Criar uma ficha de espécie em memória (sem gravar)', allow_abbrev=False)
    new_cmd.add_argument('name', help='Nome da espécie.')
    new_cmd.set_defaults(handler=_guard(_new_command))

    check_cmd = operations.add_parser('check', help='Conferir esquema e análise de uma espécie', allow_abbrev=False)
    source = check_cmd.add_mutually_exclusive_group(required=True)
    source.add_argument('--species', type=str, metavar='FILE',
                        help='Ficha JSON da espécie ou - para stdin.')
    source.add_argument('--id', metavar='ID', help='Identificador da espécie salva na prateleira.')
    check_cmd.set_defaults(handler=_guard(_check_command))

    save_cmd = operations.add_parser('save', help='Validar e salvar uma ficha de espécie', allow_abbrev=False)
    save_cmd.add_argument('--species', type=str, required=True, metavar='FILE',
                          help='Ficha JSON da espécie ou - para stdin.')
    save_cmd.add_argument('--token', default=None, metavar='TOKEN',
                          help='Token da versão aberta (obrigatório para espécie já existente).')
    save_cmd.set_defaults(handler=_guard(_save_command))

    import_cmd = operations.add_parser('import', help='Importar modelo ou animações GLB para a prateleira',
                                       allow_abbrev=False)
    import_cmd.add_argument('--species', type=str, required=True, metavar='FILE',
                            help='Ficha JSON da espécie ou - para stdin.')
    import_cmd.add_argument('--target', required=True, choices=('modelo', 'animacoes'),
                            help='Alvo da importação.')
    import_cmd.add_argument('--file', required=True, metavar='GLB',
                            help='Caminho do arquivo GLB.')
    import_cmd.set_defaults(handler=_guard(_import_command))

    mesh_cmd = operations.add_parser('mesh', help='Gerar prévia de malha de uma espécie ou recurso GLB',
                                     allow_abbrev=False)
    mesh_source = mesh_cmd.add_mutually_exclusive_group(required=True)
    mesh_source.add_argument('--species', type=str, metavar='FILE',
                             help='Ficha JSON da espécie ou - para stdin.')
    mesh_source.add_argument('--id', metavar='ID', help='Identificador da espécie salva na prateleira.')
    mesh_source.add_argument('--resource', metavar='PATH',
                             help='Caminho relativo do recurso GLB.')
    mesh_cmd.add_argument('--animations', default=None, metavar='PATH',
                          help='Caminho relativo do arquivo GLB de animações.')
    mesh_cmd.add_argument('--scale', type=float, default=None, metavar='FACTOR',
                          help='Fator de escala do modelo.')
    mesh_cmd.add_argument('--z-up', action=argparse.BooleanOptionalAction,
                          default=None, help='Tratar o eixo Z do modelo como para cima.')
    mesh_cmd.add_argument('--clip', default='', metavar='NAME',
                          help='Nome do clipe de animação para a prévia.')
    mesh_cmd.set_defaults(handler=_guard(_mesh_command))

    publish_cmd = operations.add_parser('publish', help='Publicar uma espécie em pacote .vig', allow_abbrev=False)
    publish_cmd.add_argument('id', help='Identificador da espécie.')
    publish_cmd.add_argument('--token', required=True, metavar='TOKEN', help='Token da versão aberta.')
    publish_cmd.set_defaults(handler=_guard(_publish_command))
