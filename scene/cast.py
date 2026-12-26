"""Catálogo do elenco (elenco.json): o do projeto somado ao livre, sem NumPy."""
import json
from pathlib import Path

import project

_LISTS = ('characters', 'extras', 'held')
_TABLES = ('motion', 'finishes')


def _load_json(path):
    try:
        data = json.loads(Path(path).read_text(encoding='utf-8'))
    except json.JSONDecodeError as error:
        raise ValueError(f'{path}: JSON inválido: {error}') from error
    if not isinstance(data, dict):
        raise ValueError(f'{path}: o catálogo deve ser um objeto JSON')
    for key in _LISTS:
        if key in data and not isinstance(data[key], list):
            raise ValueError(f'{path}: "{key}" deve ser uma lista')
    for key in _TABLES:
        if key in data and not isinstance(data[key], dict):
            raise ValueError(f'{path}: "{key}" deve ser um objeto')
    return data


def read(path=None):
    """Catálogo de `path` (padrão: o do projeto), com as cinco chaves sempre presentes.

    Sem `held`, herda o da engine; `motion` soma os perfis do livre com os do projeto.
    """
    path = Path(project.CAST if path is None else path).resolve()
    free = project.FREE_CAST.resolve()
    data = _load_json(path)
    base = data if path == free else _load_json(free)
    result = {key: data.get(key, []) for key in _LISTS}
    result['held'] = data.get('held', base.get('held', []))
    result['motion'] = {**base.get('motion', {}), **data.get('motion', {})}
    result['finishes'] = data.get('finishes', {})
    return result


def locate(file, path=None):
    """Arquivo de um `file` do catálogo: na pasta do catálogo, ou na do livre quando não existe ali."""
    catalog = Path(project.CAST if path is None else path).resolve().parent
    local = catalog / file
    if local.exists():
        return local
    free = project.FREE_CAST.parent / file
    return free if free.exists() else local


def usual(data=None):
    """Personagem de sempre: o extra de `kind: player`, com arma; sem ele, o primeiro personagem, sem arma."""
    data = read() if data is None else data
    for extra in data['extras']:
        if extra.get('kind') == 'player':
            return dict(id=extra['id'], name=extra['name'], armed=True)
    if not data['characters']:
        raise ValueError('o elenco precisa de pelo menos um personagem')
    first = data['characters'][0]
    return dict(id=first['id'], name=first['name'], armed=False)
