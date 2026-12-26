"""Caminhos do projeto de conteúdo resolvidos sob demanda a partir de projeto.json."""
import json
import os
from pathlib import Path

from structure import Invalid

FORMAT = 1
_DEFAULT_ROOT = Path(__file__).resolve().parents[2] / 'projeto'
_ENGINE_ASSETS = Path(__file__).resolve().parents[1] / 'assets'
# Catálogos livres, sempre presentes na engine; o projeto soma os seus por cima.
FREE_CAST = _ENGINE_ASSETS / 'Elenco' / 'elenco.json'
FREE_SOUNDS = _ENGINE_ASSETS / 'Sounds' / 'sons.json'
_ALLOWED = frozenset(('formato', 'nome', 'descricao', 'planta', 'bairro'))
_PATH_KEYS = frozenset((
    'ROOT', 'BUILD', 'SCENES', 'OCCURRENCES', 'CREATURES', 'MODELS',
    'VOICES', 'INTERVIEWS', 'PLAN', 'DISTRICT', 'EMPTY_PLAN', 'CAST', 'SOUNDS',
))
_STATE_KEY = None
_STATE = None


def _resolve_scene_file(root, scenes, value, field, *, required, require_files):
    if value is None or (not required and value == ''):
        if required:
            raise Invalid(str(root), field, 'campo obrigatório ausente', f'Defina "{field}" em projeto.json.')
        return None
    if not isinstance(value, str) or not value.strip() or '\0' in value:
        raise Invalid(str(root), field, 'caminho inválido', f'Informe um caminho relativo dentro de cenas/ para "{field}".')
    if Path(value).is_absolute():
        raise Invalid(str(root), field, 'caminho inválido', f'Informe um caminho relativo dentro de cenas/ para "{field}".')
    scenes_resolved = scenes.resolve()
    candidate = (scenes_resolved / value).resolve()
    if not candidate.is_relative_to(scenes_resolved):
        raise Invalid(str(root), field, 'caminho escapa de cenas/', f'Mantenha "{field}" dentro de {scenes}.')
    if require_files and not candidate.is_file():
        raise Invalid(str(root), field, f'arquivo de {field} não encontrado: {value}', f'Verifique se cenas/{value} existe.')
    return value, candidate


def read_manifest(pasta, *, require_files=False):
    """Lê e valida projeto.json em uma pasta de projeto, devolvendo metadados e caminhos resolvidos."""
    root = Path(pasta).expanduser().resolve()
    if not root.is_dir():
        raise Invalid(str(root), 'pasta', f'pasta do projeto não encontrada: {root}',
                      'Verifique o caminho ou aponte UMBRA_PROJECT para uma pasta com projeto.json.')

    manifest = root / 'projeto.json'
    if not manifest.is_file():
        raise Invalid(str(root), 'projeto.json', f'manifesto ausente em {root}',
                      'Crie projeto.json com os campos nome e planta.')

    try:
        raw = manifest.read_text(encoding='utf-8')
    except (OSError, UnicodeDecodeError) as error:
        raise Invalid(str(root), 'projeto.json', f'falha ao ler o manifesto: {error}',
                      'Verifique permissões e codificação UTF-8 de projeto.json.') from error

    try:
        data = json.loads(raw)
    except json.JSONDecodeError as error:
        raise Invalid(str(root), 'projeto.json', f'JSON inválido: {error}',
                      'Corrija a sintaxe JSON de projeto.json.') from error

    if not isinstance(data, dict):
        raise Invalid(str(root), 'projeto.json', 'conteúdo deve ser um objeto JSON',
                      'Use um objeto com formato, nome e planta.')

    unknown = sorted(key for key in data if key not in _ALLOWED)
    if unknown:
        field = unknown[0]
        raise Invalid(str(root), field, 'campo desconhecido',
                      'Use apenas formato, nome, descricao, planta e bairro em projeto.json.')

    if 'formato' in data:
        fmt = data['formato']
        if type(fmt) is not int:
            raise Invalid(str(root), 'formato', 'formato de projeto inválido',
                          'Use formato: 1 em projeto.json.')
        if fmt > FORMAT:
            raise Invalid(str(root), 'formato',
                          f'formato {fmt} mais novo que o suportado pela engine ({FORMAT})',
                          'Atualize a engine para abrir este projeto.')
        if fmt < 1:
            raise Invalid(str(root), 'formato', 'formato de projeto inválido',
                          'Use formato: 1 em projeto.json.')
    else:
        fmt = FORMAT

    nome = data.get('nome')
    if not isinstance(nome, str) or not nome.strip():
        raise Invalid(str(root), 'nome', 'nome inválido', 'Informe um texto não vazio para "nome".')

    descricao = data.get('descricao')
    if descricao is None:
        descricao = ''
    elif not isinstance(descricao, str):
        raise Invalid(str(root), 'descricao', 'descrição inválida', 'Use texto no campo "descricao" de projeto.json.')

    scenes = root / 'cenas'
    planta_rel, planta_path = _resolve_scene_file(
        root, scenes, data.get('planta'), 'planta', required=True, require_files=require_files,
    )
    bairro_info = _resolve_scene_file(
        root, scenes, data.get('bairro'), 'bairro', required=False, require_files=require_files,
    )
    if bairro_info is None:
        bairro_rel, bairro_path = None, None
    else:
        bairro_rel, bairro_path = bairro_info

    cast = root / 'elenco' / 'elenco.json'
    sounds = root / 'sons' / 'sons.json'
    return {
        'formato': fmt,
        'nome': nome.strip(),
        'descricao': descricao,
        'planta': planta_rel,
        'bairro': bairro_rel,
        'ROOT': root,
        'BUILD': root / '.umbra',
        'SCENES': scenes,
        'OCCURRENCES': root / 'ocorrencias',
        'CREATURES': root / 'criaturas',
        'MODELS': root / 'modelos',
        'VOICES': root / 'vozes',
        'INTERVIEWS': root / 'interviews.json',
        'PLAN': planta_path,
        'DISTRICT': bairro_path,
        'EMPTY_PLAN': scenes / 'plantas' / 'vazia.json',
        'CAST': cast if cast.is_file() else FREE_CAST,
        'SOUNDS': sounds if sounds.is_file() else FREE_SOUNDS,
    }


def _resolve():
    env = os.environ.get('UMBRA_PROJECT')
    if env is not None:
        if not env.strip():
            raise Invalid('project', 'UMBRA_PROJECT', 'variável vazia',
                          'Informe o caminho de uma pasta de projeto com projeto.json.')
        root = Path(env)
    else:
        root = _DEFAULT_ROOT
    return read_manifest(root, require_files=False)


def _load():
    global _STATE_KEY, _STATE
    env = os.environ.get('UMBRA_PROJECT')
    if _STATE is None or _STATE_KEY != env:
        _STATE = _resolve()
        _STATE_KEY = env
    return _STATE


def district_path():
    """Devolve o caminho do bairro configurado ou None quando ausente."""
    return _load()['DISTRICT']


def name():
    """Devolve o nome do projeto ativo."""
    return _load()['nome']


def main_place():
    """Lugar aberto quando o comando não diz qual: (arquivo, é bairro). Sem bairro, a planta do projeto."""
    state = _load()
    return (state['PLAN'], False) if state['DISTRICT'] is None else (state['DISTRICT'], True)


def __getattr__(attr):
    if attr == 'DISTRICT':
        value = _load()['DISTRICT']
        if value is None:
            raise Invalid('project', 'bairro', 'este projeto não tem bairro configurado',
                          'Crie um bairro ou informe --plan.')
        return value
    if attr in _PATH_KEYS:
        return _load()[attr]
    raise AttributeError(f'module {__name__!r} has no attribute {attr!r}')


def show(_args=None):
    state = _load()
    return {
        'formato': state['formato'],
        'nome': state['nome'],
        'descricao': state['descricao'],
        'raiz': str(state['ROOT']),
        'pastas': {
            'pacotes': str(state['BUILD']),
            'cenas': str(state['SCENES']),
            'ocorrencias': str(state['OCCURRENCES']),
            'criaturas': str(state['CREATURES']),
            'modelos': str(state['MODELS']),
            'vozes': str(state['VOICES']),
        },
        'arquivos': {
            'planta': str(state['PLAN']),
            'bairro': str(state['DISTRICT']) if state['DISTRICT'] is not None else None,
            'entrevistas': str(state['INTERVIEWS']),
            'planta_vazia': str(state['EMPTY_PLAN']),
            'elenco': str(state['CAST']),
            'sons': str(state['SOUNDS']),
        },
    }
