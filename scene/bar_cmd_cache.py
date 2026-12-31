"""Inspeção e limpeza seletiva dos artefatos gerenciados do projeto."""
from functools import partial
import os
from pathlib import Path
import re

from structure import Invalid

COMMANDS = {
    'cache status': 'Listar artefatos e bytes; opcionalmente filtre com --scope bake|model-stages|cast-stages',
    'cache explain': 'Examinar uma entrada: --scope ESCOPO --id ID [--expect-key SHA256]',
    'cache clean': 'Prévia ou exclusão exata: --scope ESCOPO --id ID [--preview | --confirm TOKEN]',
}
PROJECT_COMMANDS = frozenset(COMMANDS)
_OPTIONS = {
    'cache status': {'scope'},
    'cache explain': {'scope', 'id', 'expect_key'},
    'cache clean': {'scope', 'id', 'preview', 'confirm'},
}
_SCOPES = ('bake', 'model-stages', 'cast-stages')


def _hex(value, option):
    if not isinstance(value, str) or not re.fullmatch(r'[0-9a-fA-F]{64}', value):
        raise ValueError(f'--{option} deve ser um SHA256 hexadecimal de 64 caracteres')
    return value


def _project_without_links():
    raw = os.environ.get('UMBRA_PROJECT')
    if not raw:
        return
    path = Path(raw).expanduser()
    if not path.is_absolute():
        path = Path.cwd() / path
    current = Path(path.anchor)
    for part in path.parts[1:]:
        current /= part
        if current.is_symlink():
            raise Invalid('cache', 'project', 'caminho do projeto contém link simbólico',
                          'Informe o caminho real do projeto.', code='symlink')


def _scope(scope, *, verify=False):
    if scope == 'bake':
        import bake
        directory = bake.managed_cache()
        cache = bake.Cache()
        return directory, cache.catalog_parts(), cache.inspect_entry
    import stage_store
    return (stage_store.project_directory(scope), stage_store.PARTS,
            partial(stage_store.inspect_entry, verify=True) if verify else stage_store.inspect_entry)


def execute(doc, name, params):
    extra = params.keys() - _OPTIONS[name]
    if extra:
        raise ValueError(f'{name}: opções desconhecidas: {", ".join(sorted(extra))}')
    scope = params.get('scope')
    if scope is not None and scope not in _SCOPES:
        raise ValueError('--scope deve ser bake, model-stages ou cast-stages')
    if name != 'cache status' and scope is None:
        raise ValueError('informe --scope')
    if name != 'cache status':
        entry = params.get('id')
        if not isinstance(entry, str) or not entry:
            raise ValueError('informe --id com o ID de uma entrada do status')
    if 'expect_key' in params:
        _hex(params['expect_key'], 'expect-key')
    if 'confirm' in params:
        _hex(params['confirm'], 'confirm')
        if params.get('preview'):
            raise ValueError('--preview não pode ser combinado com --confirm')
    if name == 'cache clean':
        _project_without_links()

    import artifact_cache
    import project
    root = project.ROOT
    if name == 'cache status':
        scopes = {}
        for item in (scope,) if scope is not None else _SCOPES:
            try:
                directory, parts, inspect = _scope(item)
            except Invalid as error:
                if item != 'bake' or scope is not None:
                    raise
                scopes[item] = dict(unmanaged=True, reason=str(error))
                continue
            scopes[item] = dict(path=str(directory)) | artifact_cache.inventory(root, directory, parts, inspect)
        return dict(project=str(root), scopes=scopes, bytes=sum(value.get('bytes', 0) for value in scopes.values()))
    directory, parts, inspect = _scope(scope, verify=True)
    result = artifact_cache.selection(root, directory, parts, inspect, entry,
                                      expected_key=params.get('expect_key'), confirm=params.get('confirm'),
                                      clean=name == 'cache clean')
    return dict(project=str(root), scope=scope, cache_path=str(directory)) | result
