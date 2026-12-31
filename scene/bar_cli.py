"""CLI `./bar`: traduz comandos curtos para a API de autoria (change, bar_tx, bar_snap, bar_cmd_*).

Não mantém mundo, histórico nem regras próprias. Imports das operações ficam dentro das funções
porque `--project` precisa definir UMBRA_PROJECT antes de `project` ser lido.
"""
import importlib
import json
import re
import subprocess
import sys
from argparse import Namespace
from pathlib import Path

HERE = Path(__file__).resolve().parent
BOOL_FLAGS = {'json', 'verbose', 'preview'}
# Valores que são texto literal, nunca JSON (IDs numéricos, caminhos e revisões).
RAW_FLAGS = {'project', 'plan', 'district', 'batch', 'capture', 'agent', 'revision', 'token', 'output',
             'confirm', 'expect_key', 'baseline', 'candidate'}
# Aceitam JSON em linha, o caminho de um arquivo ou "-".
FILE_FLAGS = {'changes', 'proposal', 'manifest'}
SCOPE_FLAGS = ('plan', 'district')
CONTROL_FLAGS = {'json', 'verbose', 'project', 'plan', 'district', 'offset', 'limit', 'capture', 'batch'}
PAGE = 50
CAPTURE = 'capture aerial'
# Têm efeito próprio fora da transação ou dependem do estado já gravado: não entram em receita.
SOLO_COMMANDS = ('select', 'capture', 'occurrence')
SOLO_OPERATIONS = {'terrain export'}
# Saída reaplicável ou de referência: nunca é paginada.
WHOLE_RESULTS = {'catalog', 'change catalog', 'preview', 'change preview', 'occurrence show', 'occurrence save',
                 'occurrence parking'}
CHANGE_OPS = {
    'catalog': 'Listar operações, campos, limites e unidades de change',
    'show': 'Consultar conteúdo atual de uma seção e a revisão',
    'preview': 'Gerar prévia sem gravar; recebe --changes',
    'apply': 'Gravar uma prévia com a revisão consultada; recebe --proposal',
    'undo': 'Desfazer a última proposta gravada',
    'redo': 'Refazer a última proposta desfeita',
}
SNAP_COMMANDS = {
    'history': 'Histórico de revisões gravadas',
    'diff': 'Comparar revisões por região e ID',
    'snapshot create': 'Criar um ponto de restauração nomeado',
    'snapshot list': 'Listar snapshots',
    'snapshot restore': 'Restaurar um snapshot: primeiro --preview, depois --proposal com a saída da prévia',
}
USAGE = """uso: ./bar COMANDO [ARGUMENTOS] [--chave valor] [--json] [--verbose] [--preview]

Comandos:
  catalog                     catálogo unificado (change, histórico, módulos bar_cmd_*)
  catalog resources           modelos, prefabs e materiais do projeto/cena
  world open | region list    mundo principal do projeto e suas regiões
  occurrence list|show|save|parking   localizar, consultar e gravar ocorrências e vagas no mundo
  cache status|explain|clean  consultar e limpar artefatos do projeto
  region dependencies|inspect|rebuild   consultar e reconstruir regiões
  bench startup|streaming|world|driving|animation|compare
  live drive|animation|...     controlar e consultar a sessão live
  vehicle ...                 biblioteca de veículos
  animation ...               biblioteca de animações
  blueprint ...               autoria e biblioteca de blueprints
  ai ...                      autoria e diagnóstico de inteligência
  change catalog|show|preview|apply|undo|redo
  show|preview|apply|undo|redo     aliases de change
  history | diff | snapshot create|list|restore
  run ARQUIVO                 receita: lista de passos ou {"steps": [...], "revision": "..."};
                              cada passo é uma proposta de change ou {"cmd": "NOME", ...argumentos}.
                              Tudo é gravado de uma vez, como uma entrada do histórico. Passos com
                              change, histórico, snapshot, seleção, ocorrência ou captura são recusados

Use ./bar help GRUPO ou ./bar help GRUPO COMANDO para descobrir opções e subcomandos.

Opções globais:
  --project CAMINHO           pasta do projeto (define UMBRA_PROJECT antes da leitura)
  --plan ARQ | --district ARQ escopo explícito de autoria; por padrão usa o mundo do projeto, se houver
  --json                      saída compacta em JSON; erros também em JSON (exit 1)
  --verbose                   mostra as listas inteiras e inclui o detalhe do erro
  --revision REV              revisão consultada; recusa se a cena mudou ou se a receita traz outra
  --offset N --limit N        página das listas do resultado (padrão: 0 e 50); "pages" traz total e
                              next_offset por campo. Prévias de change, catálogos e vetores saem
                              inteiros; mapas em "data" só são paginados com --limit
  --batch ARQUIVO             o mesmo que run ARQUIVO; dispensa o comando
  --preview                   simula e devolve proposal para apply ou snapshot restore, sem gravar
  --budget JSON               em run, compara o orçamento do estado final previsto com os limites
  --capture ARQUIVO           grava a vista aérea da cena depois do sucesso; não vale com prévia
  --agent ID                  identifica o agente que propõe a mudança
  --changes, --proposal, --manifest   JSON em linha, arquivo ou "-" para stdin
  --chave valor               argumentos das operações; valor JSON ou texto; "-" lê stdin

Exemplos:
  ./bar catalog --json
  ./bar show --section district --json
  ./bar change preview --changes proposta.json --revision REV --json
  ./bar apply --proposal proposta-previa.json --json
  ./bar run vila.json --preview --json
  ./bar --batch vila.json --revision REV --capture vila.png --json
  ./bar undo
"""


def _snake(key):
    return key.replace('-', '_')


def _value(raw):
    if raw == '-':
        raw = sys.stdin.read()
    try:
        return json.loads(raw)
    except ValueError:
        if re.fullmatch(r'[+-]?\.\d+(?:[eE][+-]?\d+)?', raw):
            return float(raw)
        return raw


def _split(argv):
    words, flags = [], {}
    index = 0
    while index < len(argv):
        token = argv[index]
        if token == '--':
            words.extend(argv[index + 1:])
            break
        if token.startswith('--') and len(token) > 2:
            if token.startswith('--project='):
                value = token.partition('=')[2]
                if not value:
                    raise ValueError('opção sem valor: --project')
                flags['project'] = value
                index += 1
                continue
            key = _snake(token[2:])
            if key in BOOL_FLAGS:
                flags[key] = True
                index += 1
                continue
            if index + 1 >= len(argv):
                raise ValueError(f'opção sem valor: {token}')
            raw = argv[index + 1]
            if key == 'project' and (not raw or raw.startswith('--')):
                raise ValueError('opção sem valor: --project')
            # Só o que abre um objeto ou uma lista é JSON em linha; o resto é caminho, inclusive "-".
            literal = key in RAW_FLAGS or key in FILE_FLAGS and not raw.lstrip().startswith(('{', '['))
            flags[key] = raw if literal else _value(raw)
            index += 2
            continue
        words.append(token)
        index += 1
    return words, flags


# Só importe o registrador quando sua raiz for solicitada.
REGISTRARS = {'live': 'live', 'vehicle': 'vehicle_authoring',
              'animation': 'animation_cli', 'blueprint': 'blueprint', 'ai': 'intelligence_cli'}


def _adapter(root):
    from bar_argparse import Adapter
    normalizer = (lambda args, result: {'data': result} if args.command == 'catalog' else result) if root == 'blueprint' else None
    return Adapter(importlib.import_module(REGISTRARS[root]).register, normalizer)


def _globals(argv):
    remaining, flags = [], {}
    help_requested = False
    error = None
    index = 0
    while index < len(argv):
        token = argv[index]
        if token == '--':
            remaining.extend(argv[index:])
            break
        if token in ('--json', '--verbose'):
            flags[token[2:]] = True
        elif token in ('-h', '--help'):
            help_requested = True
        elif token == '--project':
            if index + 1 >= len(argv) or not argv[index + 1] or argv[index + 1].startswith('-'):
                error = 'opção sem valor: --project'
            else:
                index += 1
                flags['project'] = argv[index]
        elif token.startswith('--project='):
            value = token.partition('=')[2]
            if value:
                flags['project'] = value
            else:
                error = 'opção sem valor: --project'
        else:
            remaining.append(token)
        index += 1
    return remaining, flags, help_requested, error


def _set_project(flags):
    import os
    if 'project' in flags:
        os.environ['UMBRA_PROJECT'] = flags['project']


def _registry(*, adapters=False):
    # Nome com espaços -> (dono, descrição). Dono: 'catalog', 'run', 'change', 'snap' ou módulo bar_cmd_*.
    registry = {
        'catalog': ('catalog', 'Catálogo unificado de todos os comandos'),
        'catalog resources': ('resources', 'Listar modelos, prefabs e materiais disponíveis no projeto e na cena'),
        'run': ('run', 'Executa uma receita de arquivo ou stdin'),
    }
    for op, text in CHANGE_OPS.items():
        registry[f'change {op}'] = ('change', text)
    for op, text in CHANGE_OPS.items():
        if op != 'catalog':
            registry.setdefault(op, ('change', text))
    for name, text in SNAP_COMMANDS.items():
        registry[name] = ('snap', text)
    for path in sorted(HERE.glob('bar_cmd_*.py')):
        module = importlib.import_module(path.stem)
        for name, text in module.COMMANDS.items():
            if name in registry:
                raise ValueError(f'comando duplicado: {name}')
            registry[name] = (module, text)
    if adapters:
        for root in REGISTRARS:
            adapter = _adapter(root)
            for name, text in adapter.commands.items():
                if name in registry:
                    raise ValueError(f'comando duplicado: {name}')
                registry[name] = (adapter, text)
    return registry


def _resolve(words, registry):
    for length in range(len(words), 0, -1):
        name = ' '.join(words[:length])
        if name in registry:
            return name, words[length:]
    raise ValueError(f'comando desconhecido: {" ".join(words) or "(vazio)"}; consulte ./bar catalog')


def _need(params, key):
    if key not in params:
        raise ValueError(f'informe --{key.replace("_", "-")}')
    return params[key]


def _content(params, key):
    import change
    value = _need(params, key)
    return change._input(value) if isinstance(value, str) else value


def _proposal(params):
    data = _content(params, 'proposal')
    return data.get('proposal', data) if isinstance(data, dict) else data


def _stale(cause):
    from structure import Invalid
    return Invalid('studio', 'revision', cause, 'Consulte novamente antes de alterar a cena', code='stale_revision')


def _change(doc, op, params, dispatch):
    import change
    if params.get('preview') and op in ('apply', 'undo', 'redo'):
        raise ValueError(f'--preview não vale para {op}; use change preview para conferir antes de gravar')
    if op == 'catalog':
        return change._catalog_command(Namespace(section=params.get('section'), op=params.get('op')))
    if op == 'show':
        return change._show(doc, _need(params, 'section'), params.get('entity'))
    if op == 'preview':
        return change._preview(doc, _content(params, 'changes'), params.get('revision'))
    if op == 'apply':
        proposal = _proposal(params)
        if isinstance(proposal, dict) and 'bar' in proposal:
            import bar_tx
            return dict(ok=True, source=str(doc.path)) | bar_tx.apply(doc, proposal, params, dispatch)
        return change._receipt(doc.publish('apply', proposal, author=params.get('agent')))
    return change._receipt(doc.publish(op))


def _dispatch(registry):
    def dispatch(doc, name, params):
        if params.get('batch') is True and name.split() and name.split()[0] in REGISTRARS:
            raise ValueError(f'{name} não pode ser usado dentro de uma receita')
        if name not in registry:
            raise ValueError(f'comando desconhecido: {name}; consulte ./bar catalog')
        owner, _ = registry[name]
        if owner in ('catalog', 'resources', 'run'):
            raise ValueError(f'{name} não pode ser usado dentro de uma receita')
        batch = params.get('batch') is True
        project_command = name in getattr(owner, 'PROJECT_COMMANDS', ())
        if batch and (project_command or isinstance(owner, str) or name.split()[0] in SOLO_COMMANDS or name in SOLO_OPERATIONS):
            raise ValueError(f'{name} não pode ser usado dentro de uma receita')
        if project_command:
            return dict(ok=True) | owner.execute(None, name, params)
        import studio
        # bar_snap confere a revisão por conta própria.
        if doc is not None and owner != 'snap' and params.get('revision') not in (None, studio.revision(doc)):
            raise _stale('revisão mudou')
        if batch:
            # Quem grava é a receita, uma única vez; o passo só devolve as propostas.
            return owner.execute(doc, name, dict(params, preview=True))
        if owner == 'change':
            return _change(doc, name.split()[-1], params, dispatch)
        if name == 'occurrence save' and 'manifest' in params:
            params = dict(params, manifest=_content(params, 'manifest'))
        if name in ('occurrence save', 'occurrence parking') and 'proposal' in params:
            params = dict(params, proposal=_proposal(params))
        if owner == 'snap':
            import bar_snap
            if name == 'snapshot restore' and 'proposal' in params:
                params = dict(params, proposal=_proposal(params))
            result = bar_snap.execute(doc, name, params)
        else:
            result = owner.execute(doc, name, params)
        head = dict(ok=True, source=str(doc.path))
        if 'steps' in result:
            import bar_tx
            # IDs resolvidos e demais dados do comando acompanham o resultado da transação.
            extra = {key: value for key, value in result.items() if key != 'steps'}
            return head | extra | bar_tx.run(doc, result['steps'], params, dispatch)
        if 'restore' in result:
            import bar_tx
            restored = bar_tx.restore(doc, result['restore'], params)
            if params.get('preview'):
                restored['proposal'] = result['proposal']
            return head | restored
        if 'revision' not in result:
            head['revision'] = studio.revision(doc)
        return head | result
    return dispatch


def _recipe(doc, data, params, dispatch):
    import bar_tx
    if isinstance(data, list):
        steps, revision = data, None
    elif isinstance(data, dict) and isinstance(data.get('steps'), list):
        steps, revision = data['steps'], data.get('revision')
    else:
        raise ValueError('receita deve ser uma lista ou um objeto com "steps"')
    if revision is not None:
        if params.get('revision') not in (None, revision):
            raise _stale('--revision difere da revisão da receita')
        params = dict(params, revision=revision)
    return dict(ok=True, source=str(doc.path)) | bar_tx.run(doc, steps, params, dispatch, recipe=True)


def _load(source):
    if source == '-':
        return json.loads(sys.stdin.read())
    return json.loads(Path(source).read_text(encoding='utf-8'))


def _catalog_all(registry):
    import change
    return dict(
        ok=True,
        commands={name: text for name, (_, text) in sorted(registry.items())},
        change=change._catalog(),
    )


def _catalog_resources(doc):
    import change
    import project
    import studio
    data = studio.contents(doc.data)
    folder = project.MODELS
    models = sorted(path.relative_to(folder).as_posix() for path in folder.rglob('*.glb') if path.is_file())
    world = doc.world or {}
    surface = world.get('surface') or change.biome_preset() or {}
    materials = {entry['id'] for entry in surface.get('palette', ())}
    if 'material' in world:
        materials.add(world['material'])
    return dict(ok=True, source=str(doc.path), models=models, imports=sorted(data['imports']),
                prefabs=sorted(data.get('prefabs', {})), materials=sorted(materials))


def _count(flags, key, default, least):
    value = flags.get(key, default)
    if type(value) is not int or value < least:
        raise ValueError(f'--{key} deve ser um inteiro a partir de {least}')
    return value


def _vector(value):
    # Números ou pontos: posição, retângulo ou traçado, que perdem o sentido se cortados.
    return isinstance(value, (list, tuple)) and len(value) > 0 and all(
        type(item) in (int, float) or _vector(item) for item in value)


def _page(result, offset, limit, whole_maps):
    """Corta as listas do resultado e anota em `pages` o total e o próximo início de cada campo."""
    pages = {}

    def cut(items, path):
        rest = offset + limit
        pages[path] = dict(total=len(items), next_offset=rest if rest < len(items) else None)
        return items[offset:rest]

    def walk(value, path):
        if isinstance(value, dict):
            if path == 'proposal':
                return value
            if path == 'data':
                # Conteúdo consultado: um mapa por ID só é cortado a pedido, e nunca por dentro.
                return value if whole_maps else dict(cut(list(value.items()), path))
            return {key: walk(item, f'{path}.{key}' if path else str(key)) for key, item in value.items()}
        if isinstance(value, (list, tuple)) and not _vector(value):
            return cut(value, path)
        return value

    result = walk(result, '')
    return result | dict(pages=pages) if pages else result


def _capture(scope, output, result, dispatch):
    """Anexa a captura ao resultado; uma falha aqui não esconde que a operação já foi concluída."""
    import change
    try:
        return result | dict(capture=dispatch(change._document(scope), CAPTURE, dict(output=output)))
    except (OSError, ValueError, OverflowError) as error:
        failure = dict(ok=False, error=str(error), detail=getattr(error, 'detail', None))
        return result | dict(ok=False, error=f'operação concluída, mas a captura falhou: {error}', capture=failure)


def _print_result(result, as_json):
    print(json.dumps(result, ensure_ascii=False, allow_nan=False, indent=None if as_json else 2))


def _status(result, name):
    if result.get('ok', True) is False:
        return 2 if name == 'bench compare' and result.get('code') == 'regression' else 1
    return 0


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    remaining, globals_, help_requested, global_error = _globals(argv)
    as_json = globals_.get('json', False)
    verbose = globals_.get('verbose', False)
    try:
        if global_error:
            raise ValueError(global_error)
        _set_project(globals_)
        if remaining[:1] == ['help']:
            remaining = remaining[1:]
            help_requested = True
        if remaining and remaining[0] in REGISTRARS:
            registry = _registry()
            adapter = _adapter(remaining[0])
            for name, text in adapter.commands.items():
                if name in registry:
                    raise ValueError(f'comando duplicado: {name}')
                registry[name] = (adapter, text)
            if help_requested:
                name, rest = _resolve(remaining, registry)
                if rest:
                    raise ValueError(f'argumentos posicionais não aceitos: {" ".join(rest)}')
                text = adapter.help(name)
                if as_json:
                    _print_result(dict(ok=True, command=name, help=text), True)
                else:
                    print(text, end='')
                return 0
            result = adapter.execute(remaining, as_json=as_json)
            if isinstance(result, str):
                print(result)
                return 0
            _print_result(result, as_json)
            return _status(result, remaining[0])
        words, flags = _split(remaining)
        flags.update(globals_)
        if not argv or help_requested:
            extra = flags.keys() - {'json', 'verbose', 'project'}
            if extra:
                raise ValueError(f'opções desconhecidas na ajuda: {", ".join(sorted(extra))}')
            if not words:
                if as_json:
                    _print_result(dict(ok=True, command=None, help=USAGE), True)
                else:
                    print(USAGE)
                return 0
            registry = _registry()
            name, rest = _resolve(words, registry)
            if rest:
                raise ValueError(f'argumentos posicionais não aceitos: {" ".join(rest)}')
            text = registry[name][1]
            if as_json:
                _print_result(dict(ok=True, command=name, help=text), True)
            else:
                print(text)
            return 0
        registry = _registry(adapters=words == ['catalog'])
        # Tudo que pode ser recusado pelos argumentos vem antes de gravar.
        offset, limit = _count(flags, 'offset', 0, 0), _count(flags, 'limit', PAGE, 1)
        if words:
            name, rest = _resolve(words, registry)
        elif 'batch' in flags:
            name, rest = 'run', []
        else:
            raise ValueError('informe um comando; consulte ./bar --help')
        if 'batch' in flags and name != 'run':
            raise ValueError('--batch não aceita outro comando além de run')
        owner = registry[name][0]
        project_command = name in getattr(owner, 'PROJECT_COMMANDS', ())
        if project_command:
            for key in ('plan', 'district', 'capture'):
                if key in flags:
                    raise ValueError(f'--{key} não vale para {name}')
        if 'capture' in flags:
            if flags.get('preview') or name in ('preview', 'change preview'):
                raise ValueError('--capture não vale com prévia: a captura mostra a cena gravada')
            if CAPTURE not in registry:
                raise ValueError(f'--capture depende do comando {CAPTURE}, ausente do catálogo')
        scope = Namespace(plan=flags.get('plan'), district=flags.get('district'))
        params = {key: value for key, value in flags.items() if key not in CONTROL_FLAGS and key not in SCOPE_FLAGS}
        dispatch = _dispatch(registry)
        if name == 'catalog':
            result = _catalog_all(registry)
        elif project_command:
            if rest:
                raise ValueError(f'argumentos posicionais não aceitos: {" ".join(rest)}')
            result = dispatch(None, name, params)
        else:
            import change
            doc = None if name in ('change catalog',) else change._document(scope)
            if name == 'catalog resources':
                if rest or params:
                    raise ValueError('catalog resources só aceita opções de escopo e saída')
                result = _catalog_resources(doc)
            elif name == 'run':
                sources = [*rest, *([flags['batch']] if 'batch' in flags else [])]
                if len(sources) != 1:
                    raise ValueError('informe um único arquivo: ./bar run ARQUIVO ou ./bar --batch ARQUIVO')
                result = _recipe(doc, _load(sources[0]), params, dispatch)
            else:
                if rest:
                    raise ValueError(f'argumentos posicionais não aceitos: {" ".join(rest)}')
                result = dispatch(doc, name, params)
        if (name not in WHOLE_RESULTS and name != 'bench compare' and not verbose and
                (not name.startswith('bench ') or 'limit' in flags or 'offset' in flags)):
            result = _page(result, offset, limit, 'limit' not in flags)
        if 'capture' in flags:
            result = _capture(scope, flags['capture'], result, dispatch)
        _print_result(result, as_json)
        return _status(result, name)
    except (OSError, ValueError, OverflowError, RuntimeError, subprocess.SubprocessError) as error:
        detail = getattr(error, 'detail', None)
        if as_json:
            _print_result(dict(ok=False, error=str(error), detail=detail), True)
        else:
            print(error, file=sys.stderr)
            if verbose and detail is not None:
                print(json.dumps(detail, ensure_ascii=False), file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
