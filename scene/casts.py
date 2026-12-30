"""Elencos de ocorrência do projeto (`elencos.json`): hospedeiro, espécies próprias e catálogo de provas."""
import argparse
import json
from pathlib import Path
import re
import sys

import editing
import house
import project
from structure import Invalid

ID_RE = re.compile(r'[a-z0-9][a-z0-9-]{0,31}')
EVIDENCE_RE = re.compile(r'[a-z][a-z0-9]*(?:_[a-z0-9]+)*')
KEYS = ('rotulo', 'hospedeiro', 'cabine', 'especies', 'provas')
EVIDENCE_KEYS = ('id', 'titulo', 'nota')
_cache = (None, {})


def _fields(value, owner, field, keys):
    if not isinstance(value, dict):
        raise Invalid(owner, field, 'objeto inválido', f'Use um objeto com: {", ".join(keys)}.')
    for key in (*keys, *value):
        if key not in value:
            raise Invalid(owner, f'{field}.{key}', 'campo obrigatório ausente', f'Inclua "{key}".')
        if key not in keys:
            raise Invalid(owner, f'{field}.{key}', 'campo desconhecido', f'Use somente: {", ".join(keys)}.')


def _text(value, owner, field):
    if not isinstance(value, str) or not value.strip():
        raise Invalid(owner, field, 'texto inválido', 'Informe um texto não vazio.')


def _ident(value, owner, field, pattern=ID_RE):
    if not isinstance(value, str) or not pattern.fullmatch(value):
        raise Invalid(owner, field, f'identificador inválido: {value!r}', 'Use letras minúsculas sem acento e dígitos.')


def _list(value, owner, field):
    if not isinstance(value, list):
        raise Invalid(owner, field, 'lista inválida', 'Use uma lista.')
    return value


def validate(data):
    owner = 'elencos.json'
    if not isinstance(data, dict):
        raise Invalid(owner, 'raiz', 'conteúdo inválido', 'Use um objeto com um elenco por identificador.')
    for ident, cast in data.items():
        _ident(ident, owner, ident)
        _fields(cast, owner, ident, KEYS)
        _text(cast['rotulo'], owner, f'{ident}.rotulo')
        _ident(cast['hospedeiro'], owner, f'{ident}.hospedeiro')
        if not isinstance(cast['cabine'], bool):
            raise Invalid(owner, f'{ident}.cabine', 'booleano inválido', 'Use true ou false.')
        for index, species in enumerate(_list(cast['especies'], owner, f'{ident}.especies')):
            _ident(species, owner, f'{ident}.especies[{index}]')
        seen = set()
        for index, evidence in enumerate(_list(cast['provas'], owner, f'{ident}.provas')):
            field = f'{ident}.provas[{index}]'
            _fields(evidence, owner, field, EVIDENCE_KEYS)
            _ident(evidence['id'], owner, f'{field}.id', EVIDENCE_RE)
            if evidence['id'] in seen:
                raise Invalid(owner, f'{field}.id', f'prova repetida: {evidence["id"]}', 'Use um id por prova.')
            seen.add(evidence['id'])
            _text(evidence['titulo'], owner, f'{field}.titulo')
            _text(evidence['nota'], owner, f'{field}.nota')
    return data


def load():
    """Elencos do projeto ativo por identificador; vazio quando ele não tem `elencos.json`."""
    global _cache
    path = project.CASTS
    try:
        status = path.stat()
    except FileNotFoundError:
        return {}
    stamp = path, status.st_mtime_ns, status.st_size
    if _cache[0] != stamp:
        try:
            data = house.read_json(path)
        except json.JSONDecodeError as error:
            raise Invalid('elencos.json', 'raiz', f'JSON inválido: {error}', 'Corrija a sintaxe do arquivo.') from error
        _cache = stamp, validate(data)
    return _cache[1]


def render_evidence(cast):
    """Tabela C++ das provas de um elenco, para o módulo nativo do jogo."""
    rows = []
    for evidence in cast['provas']:
        name = ''.join(part.capitalize() for part in evidence['id'].split('_'))
        texts = (json.dumps(evidence[key], ensure_ascii=False) for key in EVIDENCE_KEYS)
        rows.append(f'VENN_EVIDENCE({name}, {", ".join(texts)})\n')
    return '// Gerado de elencos.json por engine/scene/casts.py; não edite.\n' + ''.join(rows)


def main():
    parser = argparse.ArgumentParser(description='Gera a tabela C++ das provas de um elenco do projeto ativo.')
    parser.add_argument('elenco')
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    try:
        casts = load()
        if args.elenco not in casts:
            raise Invalid('elencos.json', args.elenco, 'elenco inexistente', f'Use {", ".join(casts) or "um elenco cadastrado"}.')
        args.output.parent.mkdir(parents=True, exist_ok=True)
        editing._replace(args.output, render_evidence(casts[args.elenco]))
    except (OSError, ValueError) as error:
        sys.exit(f'{parser.prog}: {error}')


if __name__ == '__main__':
    main()
