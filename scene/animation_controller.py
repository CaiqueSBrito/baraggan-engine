"""Autoria de Animation Blueprints no catálogo e histórico da biblioteca de animações."""
import json
from pathlib import Path
import subprocess

import animation_library as library
from host import WINDOWS
from structure import Invalid, key

_VALIDATOR = Path(__file__).resolve().parents[1] / 'build' / ('animation-check.exe' if WINDOWS else 'animation-check')


def _controllers(data):
    controllers = data.get('controllers', {})
    if not isinstance(controllers, dict):
        raise Invalid('animation', 'controllers', 'catálogo de controladores inválido',
                      'Restaure o catálogo de animações do projeto.')
    return controllers


def clip_metadata(data):
    """Duração e marcadores no tempo de execução (recorte, velocidade e inversão), sem depender do arquivo fonte."""
    clips = {}
    for ident, clip in data['clips'].items():
        library._validate(ident, clip)
        clips[ident] = dict(duration=library.duration(clip), loop=clip['loop'])
        if clip['markers']:
            clips[ident]['markers'] = [dict(id=marker['id'], time=marker['time'])
                                       for marker in library.playback_markers(clip)]
    return clips


def _native(document):
    """Editor, terminal e empacotamento passam pelo compilador que a engine usa."""
    if not _VALIDATOR.is_file():
        raise Invalid('animation', 'controllers', 'validador nativo ainda não foi compilado',
                      'Compile o alvo animation-check da Baraggan Engine.')
    result = subprocess.run([_VALIDATOR], input=json.dumps(document, allow_nan=False), encoding='utf-8',
                            capture_output=True)
    report = json.loads(result.stdout) if result.stdout.strip() else {}
    if result.returncode:
        raise Invalid('animation', 'controllers',
                      report.get('error') or result.stderr.strip() or 'controlador recusado pelo motor',
                      'Confira o estado de entrada, os vínculos e as condições. Nada foi gravado.')
    return report


def _revision(raw):
    from animation_source import digest

    return digest(raw) if raw is not None else ''


def bindings(data):
    stored = data.get('bindings', {})
    return stored.get('models', {}), stored.get('instances', {})


def runtime_definition(data):
    models, instances = bindings(data)
    return dict(format=1, clips=clip_metadata(data), controllers=_controllers(data),
                models={name: row['controller'] for name, row in models.items() if row.get('controller')},
                instances={name: row['controller'] for name, row in instances.items()})


def _users(data, ident):
    models, instances = bindings(data)
    incoming = {}
    for owner, graph in _controllers(data).items():
        for state in graph['states'].values():
            if state['type'] == 'graph':
                incoming.setdefault(state['graph'], set()).add(owner)
    used = {ident}
    pending = [ident]
    while pending:
        for owner in incoming.get(pending.pop(), ()):
            if owner not in used:
                used.add(owner)
                pending.append(owner)
    return dict(controllers=sorted(used - {ident}),
                models=sorted(name for name, row in models.items() if row.get('controller') in used),
                instances=sorted(name for name, row in instances.items() if row['controller'] in used))


def _require_revision(action, raw, ident):
    if 'revision' in action and action['revision'] != _revision(raw):
        raise Invalid(f'animation/{ident}', 'revision', 'a biblioteca mudou desde a última leitura',
                      'Reabra o controlador antes de aplicar os ajustes.')


def _list(_action):
    data, raw = library.load()
    return dict(ok=True, revision=_revision(raw), can_undo=bool(library._stack()),
                controllers=[dict(id=ident, name=graph.get('name', ident), used_by=_users(data, ident))
                             for ident, graph in sorted(_controllers(data).items())],
                bindings=data.get('bindings', {}))


def _shown(data, raw, ident):
    graph = library._get(_controllers(data), ident, 'controller')
    return dict(ok=True, id=ident, definition=graph, revision=_revision(raw), used_by=_users(data, ident),
                can_undo=bool(library._stack()))


def _show(action):
    data, raw = library.load()
    return _shown(data, raw, action['id'])


def _change(action, *, save):
    ident = key(action.get('id'), 'animation', 'controller')
    graph = action.get('definition')
    if not isinstance(graph, dict):
        raise Invalid(f'animation/{ident}', 'definition', 'o controlador deve ser um objeto',
                      'Informe a definição com a entrada, os estados, os parâmetros e as transições.')
    data, raw = library.load()
    _require_revision(action, raw, ident)
    data['controllers'] = _controllers(data) | {ident: graph}
    _native(runtime_definition(data))
    if save:
        library._commit(raw, data)
        raw = library._encode(data)
    return _shown(data, raw, ident)


def _check(action):
    return _change(action, save=False)


def _apply(action):
    return _change(action, save=True)


def _preview(action):
    ident = key(action.get('id'), 'animation', 'controller')
    data, raw = library.load()
    _require_revision(action, raw, ident)
    if 'definition' in action:
        data['controllers'] = _controllers(data) | {ident: action['definition']}
    else:
        library._get(_controllers(data), ident, 'controller')
    script = action.get('script')
    if not isinstance(script, list):
        raise Invalid(f'animation/{ident}', 'script', 'o ensaio precisa de uma lista de passos',
                      'Informe passos set, fire, step, request, weight, save ou restore.')
    result = _native(runtime_definition(data) | dict(id=ident, script=script))
    return dict(ok=True, id=ident, frames=result['frames'])


def _models():
    import cast

    catalog = cast.read()
    models = {entry['id']: entry for entry in catalog['characters']}
    models.update((entry['id'], entry) for entry in catalog.get('extras', []) if entry['kind'] == 'player')
    return models


def _bind(action):
    model = key(action.get('model'), 'animation', 'model')
    characters = _models()
    if model not in characters:
        raise Invalid('animation', 'model', f'{model} não está no catálogo do elenco',
                      'Informe um modelo de personagem cadastrado.')
    instance = action.get('instance')
    # O ID completo do NPC inclui o lugar (por exemplo A/npc/npc-001), não é um caminho em disco.
    if instance is not None and (not isinstance(instance, str) or not instance or instance != instance.strip()):
        raise Invalid('animation', 'instance', 'ID do NPC vazio ou com espaços nas pontas',
                      'Informe o identificador completo do NPC na cena.')
    data, raw = library.load()
    _require_revision(action, raw, instance or model)
    model_rows, instance_rows = bindings(data)
    models, instances = dict(model_rows), dict(instance_rows)
    controller = action.get('controller')
    if controller:
        library._get(_controllers(data), controller, 'controller')
    if instance is None:
        row = dict(models.get(model, {}))
        if controller is not None:
            row['controller'] = controller
        if 'profiles' in action:
            profiles = action['profiles']
            if not isinstance(profiles, list) or not all(isinstance(ident, str) for ident in profiles):
                raise Invalid('animation', 'profiles', 'perfis precisam ser IDs em ordem de preferência',
                              'Informe uma lista de perfis de retargeting.')
            for ident in profiles:
                library._get(data.get('profiles', {}), ident, 'profile')
            row['profiles'] = list(dict.fromkeys(profiles))
        models[model] = row
    else:
        if 'profiles' in action:
            raise Invalid('animation', 'profiles', 'os perfis pertencem ao modelo, não à instância',
                          'Configure os perfis no vínculo do modelo.')
        if controller is None:
            instances.pop(instance, None)
        else:
            instances[instance] = dict(model=model, controller=controller)
    data['bindings'] = dict(models=models, instances=instances)
    _native(runtime_definition(data))
    library._commit(raw, data)
    return dict(ok=True, bindings=data['bindings'], revision=_revision(library._encode(data)))


def _prepare(_action):
    from animation_controller_prepare import ensure

    return ensure()


def _verify(_action):
    from animation_controller_prepare import verify

    return verify()


OPERATIONS = {
    'controller-list': _list, 'controller-show': _show, 'controller-check': _check,
    'controller-apply': _apply, 'controller-preview': _preview, 'controller-bind': _bind,
    'controller-prepare': _prepare, 'controller-verify': _verify,
}
