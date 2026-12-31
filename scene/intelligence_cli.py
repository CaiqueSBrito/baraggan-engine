"""Comandos BAR para a sessão de autoria de inteligência."""
import json
import os
from pathlib import Path
import sys


_FIELDS = {
    'list': set(), 'catalog': set(), 'check': set(), 'history': set(), 'routes': set(),
    'show': {'profile', 'individual'},
    'create': {'profile', 'revision'}, 'delete': {'profile', 'revision'},
    'duplicate': {'profile', 'name', 'revision'}, 'rename': {'profile', 'name', 'revision'},
    'edit': {'profile', 'individual', 'revision', 'changes'},
    'bind': {'profile', 'individual', 'individuals', 'revision'},
    'protect': {'profile', 'individual', 'revision', 'field', 'enabled'},
    'compare': {'proposal', 'source'},
    'select': {'proposal', 'fields'},
    'validate': {'proposal'}, 'apply': {'proposal'},
    'undo': {'revision'}, 'redo': {'revision'}, 'bake': {'revision', 'incremental'},
    'plan': {'profile', 'individual', 'description', 'max_cost_microusd', 'route', 'fields',
             'allowed', 'draft', 'revision', 'max_attempts', 'max_output_tokens'},
    'simulate': {'individual', 'scenario', 'source', 'proposal'},
    'explain': {'individual', 'trace'},
    'replay': {'individual', 'scenario', 'trace', 'source', 'proposal'},
    'bench': {'scenario', 'population', 'warmup_ticks', 'source', 'proposal'},
}
_FIELDS['generate'] = _FIELDS['plan']
_FIELDS['estimate'] = _FIELDS['plan'] - {'max_cost_microusd'}


def register(commands):
    root = commands.add_parser('ai', help='Autoria de inteligência', allow_abbrev=False)
    operations = root.add_subparsers(dest='ai_command', required=True)
    profile = operations.add_parser('profile', help='Consultar, criar, duplicar, renomear e excluir perfis', allow_abbrev=False)
    profiles = profile.add_subparsers(dest='profile_command', required=True)
    parsers = [(profiles.add_parser(name, help=description, allow_abbrev=False), name)
               for name, description in (('list', 'Listar perfis'), ('show', 'Consultar perfil'), ('create', 'Criar perfil vazio'),
                                         ('duplicate', 'Duplicar perfil'), ('rename', 'Renomear perfil e manter os vínculos'),
                                         ('delete', 'Excluir perfil sem vínculos'))]
    for name in ('catalog', 'edit', 'bind', 'protect', 'compare', 'select', 'validate', 'apply',
                 'history', 'undo', 'redo', 'routes', 'estimate', 'plan', 'generate', 'simulate', 'explain', 'replay', 'bench', 'check', 'bake'):
        parsers.append((operations.add_parser(name, help=f'Inteligência: {name}', allow_abbrev=False), name))
    for parser, op in parsers:
        parser.set_defaults(handler=execute, op=op)
        parser.add_argument('--scene', help='Cena relativa ao projeto')
        parser.add_argument('--request', help='Objeto JSON, arquivo ou - para stdin')
        fields = _FIELDS[op]
        for field in ('profile', 'name', 'individual', 'revision', 'route', 'description'):
            if field in fields:
                parser.add_argument('--' + field.replace('_', '-'))
        if 'scenario' in fields:
            parser.add_argument('--scenario', help='ID de arquivo relativo ao projeto, JSON inline, arquivo ou - para stdin')
        for field in ('changes', 'proposal', 'fields', 'field', 'trace', 'individuals'):
            if field in fields:
                parser.add_argument('--' + field, help='JSON, arquivo ou - para stdin')
        if 'incremental' in fields:
            parser.add_argument('--incremental', action='store_true', default=None,
                                help='Selecionar publicação incremental')
        if 'source' in fields:
            parser.add_argument('--source', choices=('approved', 'candidate', 'published'))
        for field in ('max_cost_microusd', 'population', 'warmup_ticks'):
            if field in fields:
                parser.add_argument('--' + field.replace('_', '-'), type=int)
        if 'enabled' in fields:
            group = parser.add_mutually_exclusive_group()
            group.add_argument('--enable', dest='enabled', action='store_true', default=None)
            group.add_argument('--disable', dest='enabled', action='store_false')


def _json(raw):
    import blueprint
    if raw == '-' or not raw.lstrip().startswith(('{', '[', '"')):
        return blueprint._input(raw)
    return json.loads(raw)


def _action(args):
    values = vars(args)
    structured = ('request', 'changes', 'proposal', 'fields', 'field', 'trace', 'individuals')
    if sum(values.get(key) == '-' for key in (*structured, 'scenario')) > 1:
        raise ValueError('stdin só pode fornecer um argumento JSON')
    request = _json(args.request) if args.request is not None else {}
    if not isinstance(request, dict) or request.keys() - _FIELDS[args.op]:
        raise ValueError('--request contém campos não permitidos para esta operação')
    action = dict(request)
    for key in _FIELDS[args.op]:
        value = values.get(key)
        if value is not None:
            if key in action:
                raise ValueError(f'campo repetido em --request e --{key.replace("_", "-")}')
            if key in structured or (key == 'scenario' and
                                     (value == '-' or value.lstrip().startswith(('{', '[', '"')))):
                value = _json(value)
            action[key] = value
    if args.op == 'bind' and 'individual' in action and 'individuals' in action:
        raise ValueError('use individual ou individuals, não ambos')
    action['op'] = 'plan' if args.op == 'generate' else args.op
    return action


def _confirm(stdin_used):
    print('Digite GERAR para confirmar: ', end='', file=sys.stderr, flush=True)
    if not stdin_used:
        return sys.stdin.readline().rstrip('\r\n') == 'GERAR'
    terminal = 'CONIN$' if os.name == 'nt' else '/dev/tty'
    try:
        with open(terminal, encoding='utf-8') as source:
            return source.readline().rstrip('\r\n') == 'GERAR'
    except OSError:
        return False


def execute(args):
    import intelligence_studio
    import occurrence
    import project

    action = _action(args)
    scene = None
    if args.scene is not None:
        if Path(args.scene).is_absolute():
            raise ValueError('cena deve ser relativa ao projeto')
        scene = Path(occurrence._resolve_scene_path(args.scene)).resolve()
        if not scene.is_relative_to(Path(project.ROOT).resolve()):
            raise ValueError('cena fora do projeto')
    session = intelligence_studio.Studio(scene=scene)
    try:
        result = session.request(action)
        if args.op == 'replay' and result['report']['ok'] is False:
            return {**result, 'ok': False}
        if args.op != 'generate' or not result.get('ok', True):
            return result
        plan = result['plan']
        projection = {key: plan[key] for key in ('ceiling', 'reservation', 'max_reserved', 'max_attempts')
                      if key in plan}
        print(json.dumps({'plan': projection}, ensure_ascii=False, allow_nan=False), file=sys.stderr)
        stdin_used = any(vars(args).get(key) == '-' for key in
                         ('request', 'changes', 'proposal', 'fields', 'field', 'trace', 'individuals', 'scenario'))
        if not _confirm(stdin_used):
            return {'ok': False, 'error': 'geração não confirmada'}
        try:
            result = session.request({'op': 'generate', 'token': plan['token']})
            if result.get('ok', True) and result['job']['state'] == 'running':
                result = session.wait()
            return result
        except KeyboardInterrupt:
            return session.request({'op': 'cancel'})
    finally:
        session.close()
