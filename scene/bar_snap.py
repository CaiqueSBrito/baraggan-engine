"""Recuperação pelo terminal: histórico, snapshots nomeados e comparação de revisões.

Os snapshots são derivados em `.umbra/bar/snapshots/<fonte>/<nome>.json`. Este módulo nunca grava a
cena: `snapshot restore` só devolve o estado conferido, que segue a validação e a publicação comuns.
"""
import json
import os
from functools import cached_property
from itertools import product
from pathlib import Path
import re
from tempfile import NamedTemporaryFile

import editing
import house
import project
import studio
from structure import Invalid

VERSION = 1
_FIELDS = {'version', 'source', 'revision', 'data', 'digest'}
_NAME = re.compile(r'[A-Za-z0-9][A-Za-z0-9_-]{0,63}')
_MISSING = object()
_PCG_ITEMS = (('world', 'pcg', 'results'), ('world', 'pcg', 'manual'))
_PCG_CONTAINERS = (('world',), ('world', 'pcg'), *_PCG_ITEMS)


def execute(doc, name, p):
    """`name` é o comando literal; `p`, os parâmetros já lidos pelo terminal."""
    command = _COMMANDS.get(name)
    if command is None:
        raise _refused(f'comando desconhecido: {name}')
    preview = p.get('preview', False)
    if type(preview) is not bool:
        raise Invalid('snapshot', 'preview', 'valor não é booleano', 'Use true ou false')
    token = studio.revision(doc)
    if p.get('revision') not in (None, token):
        raise _refused('revisão mudou', 'stale_revision')
    return command(doc, p, token, preview)


def diff(before, after):
    """Compara documentos por caminho JSON Pointer, ID e regiões antes/depois da alteração."""
    sides = _Side(before), _Side(after)
    return list(_walk(before.data, after.data, (), None, None, sides))


def _refused(cause, code='invalid_value'):
    return Invalid('snapshot', 'name', cause, 'Consulte novamente', code=code)


def _folder(doc):
    return project.BUILD / 'bar' / 'snapshots' / editing.digest(str(doc.path))


def _path(doc, p):
    name = p.get('name')
    if not isinstance(name, str) or not _NAME.fullmatch(name):
        raise _refused('nome inválido: use de 1 a 64 letras sem acento, números, _ ou -, sem começar por _ ou -')
    return _folder(doc) / f'{name}.json'


def _load(doc, path):
    try:
        record = house.read_json(path)
    except FileNotFoundError as error:
        raise _refused(f'snapshot {path.stem} não existe') from error
    except ValueError as error:
        raise _refused(f'snapshot {path.stem} ilegível ou adulterado', 'invalid_digest') from error
    if not isinstance(record, dict):
        raise _refused(f'snapshot {path.stem} ilegível ou adulterado', 'invalid_digest')
    # A versão vem antes: outro formato pode ter campos e assinatura diferentes.
    version = record.get('version')
    if type(version) is not int or version != VERSION:
        raise _refused(f'versão de snapshot não suportada: {version}', 'invalid_version')
    try:
        intact = record.keys() == _FIELDS and record.pop('digest') == editing.digest(record)
    except ValueError:  # NaN e infinito não são gravados aqui.
        intact = False
    if not intact:
        raise _refused(f'snapshot {path.stem} adulterado', 'invalid_digest')
    if record['source'] != str(doc.path):
        raise _refused(f'snapshot {path.stem} pertence a outra fonte: {record["source"]}', 'invalid_source')
    return record


def _create(doc, p, token, preview):
    path = _path(doc, p)
    if path.exists():
        raise _refused(f'snapshot {path.stem} já existe')
    if not preview:
        record = dict(version=VERSION, source=str(doc.path), revision=token, data=doc.data)
        record['digest'] = editing.digest(record)
        _store(path, json.dumps(record, ensure_ascii=False, allow_nan=False))
    return dict(name=path.stem, path=str(path), source=str(doc.path), revision=token, preview=preview)


def _store(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    with NamedTemporaryFile(mode='w', encoding='utf-8', dir=path.parent, suffix='.tmp', delete=False) as file:
        try:
            file.write(text)
            file.flush()
            os.fsync(file.fileno())
            file.close()
            # O link publica o arquivo completo e falha se o nome já existir, mesmo em corrida.
            os.link(file.name, path)
        except FileExistsError as error:
            raise _refused(f'snapshot {path.stem} já existe') from error
        finally:
            file.close()
            Path(file.name).unlink(missing_ok=True)


def _list(doc, _p, token, _preview):
    items = []
    for path in sorted(_folder(doc).glob('*.json')):
        try:
            saved = _load(doc, path)['revision']
        except Invalid as error:
            # Um arquivo recusado aparece com o motivo, sem esconder os demais.
            items.append(dict(name=path.stem, error=error.detail))
        else:
            items.append(dict(name=path.stem, revision=saved, current=saved == token))
    return dict(source=str(doc.path), revision=token, snapshots=items)


def _restore(doc, p, token, preview):
    path = _path(doc, p)
    record = _load(doc, path)
    proposal = dict(source=str(doc.path), name=path.stem, revision=token, snapshot=record['revision'])
    if not preview:
        submitted = p.get('proposal')
        if not isinstance(submitted, dict):
            raise Invalid('snapshot', 'proposal', 'restauração exige a prévia', 'Execute snapshot restore --preview e passe o JSON em --proposal',
                          code='missing_preview')
        if submitted.get('revision') != token:
            raise _refused('revisão mudou desde a prévia', 'stale_revision')
        if submitted != proposal:
            raise Invalid('snapshot', 'proposal', 'prévia pertence a outro snapshot ou cena', 'Gere a prévia do snapshot atual')
    return dict(restore=record['data'], proposal=proposal)


def _compare(doc, p, token, _preview):
    path = _path(doc, p)
    record = _load(doc, path)
    return dict(name=path.stem, before=record['revision'], after=token, changes=diff(doc._candidate(record['data']), doc))


def _history(doc, _p, token, _preview):
    # O próximo passo a desfazer ou refazer vem primeiro.
    return dict(source=str(doc.path), revision=token,
                **{command: [_step(entry) for entry in reversed(entries)] for command, entries in doc.stacks.items()})


def _step(entry):
    """Resumo de um passo, sem os estados inteiros que a pilha guarda."""
    if isinstance(entry, list):  # Formato anterior à biblioteca: só transformações.
        entry = dict(changes=entry)
    fields = (('state', 'state'), ('patch', 'state'), ('data', 'studio'), ('studio_patch', 'studio'),
              ('construction', 'construction'), ('buildings', 'buildings'), ('lots', 'buildings'), ('world_change', 'world'))
    scopes = [label for field, label in fields if field in entry]
    lots = editing.entry_lots(entry)
    ids = [*(change['id'] for change in entry.get('changes', ())), *lots.get('set', ()), *lots.get('drop', ())]
    if 'construction' in entry:
        ids.append(entry['construction']['house'])
    return dict(author=entry.get('author'), scopes=scopes, ids=list(dict.fromkeys(ids)))


def _walk(before, after, path, owner, pcg, sides):
    if before is after:
        return
    if isinstance(before, dict) and isinstance(after, dict):
        owner = _ident(after) or _ident(before) or owner
        for key in sorted(before.keys() | after.keys()):
            old, new = before.get(key, _MISSING), after.get(key, _MISSING)
            if path in _PCG_ITEMS:
                yield from _walk(old, new, (*path, key), key, [_regions(key, old, new)], sides)
            else:
                yield from _walk(old, new, (*path, key), owner, pcg, sides)
        return
    if isinstance(before, (list, tuple)) and isinstance(after, (list, tuple)):
        old, new = _by_id(before), _by_id(after)
        if old is not None and new is not None:
            for key in [*old, *(key for key in new if key not in old)]:
                yield from _walk(old.get(key, _MISSING), new.get(key, _MISSING), (*path, key), key, pcg, sides)
            if [key for key in old if key in new] != [key for key in new if key in old]:
                yield _change('reorder', list(old), list(new), path, owner, pcg, sides)
            return
        if len(before) == len(after) and any(isinstance(item, (dict, list, tuple)) for item in (*before, *after)):
            for index, (a, b) in enumerate(zip(before, after)):
                yield from _walk(a, b, (*path, str(index)), owner, pcg, sides)
            return
    if before is _MISSING:
        op = 'add'
    elif after is _MISSING:
        op = 'remove'
    elif json.dumps(before, sort_keys=True) == json.dumps(after, sort_keys=True):
        # Mesmo critério de `editing.digest`: 1, 1.0 e true são valores distintos.
        return
    else:
        op = 'change'
    if path in _PCG_CONTAINERS:
        # Bloco inteiro criado ou removido: ainda indicar cada item e suas regiões.
        old, new = _generated(path, before), _generated(path, after)
        pcg = [_regions(key, old.get(key, _MISSING), new.get(key, _MISSING)) for key in sorted(old.keys() | new.keys())]
    value = after if before is _MISSING else before
    if len(path) >= 3 and path[:2] == ('world', 'infrastructure'):
        owner = path[2]
    yield _change(op, before, after, path, _ident(value) or owner, pcg, sides)


def _change(op, before, after, path, owner, pcg, sides):
    result = dict(path=''.join('/' + part.replace('~', '~0').replace('/', '~1') for part in path), op=op,
                  before=None if before is _MISSING else before, after=None if after is _MISSING else after)
    if owner is not None:
        result['id'] = owner
    if pcg:
        result['pcg'] = pcg
    regions = {label: impact for label, side in zip(('before', 'after'), sides)
               if (impact := side.impact(path, owner, pcg, label))}
    if regions:
        result['regions'] = regions
    return result


class _Side:
    """Localiza alterações na divisão regional da própria revisão, sem materializar uma grade inteira."""

    def __init__(self, doc):
        self.doc = doc

    @cached_property
    def frame(self):
        from bar_cmd_perf import _frame
        return _frame(self.doc)

    @cached_property
    def buildings(self):
        from bar_cmd_query import _built
        return {shape.row['id']: shape.row['rect'] for shape in _built(self.doc)}

    @cached_property
    def entities(self):
        from bar_cmd_query import _entities
        return {shape.row['id']: shape.row['rect'] for shape in _entities(self.doc)}

    def _samples(self, points):
        from terrain_grid import _span

        frame = self.frame
        grid = self.doc.world['grid']
        region = grid['region']
        rx, rz = frame.count
        nx, nz = (round(length / grid['spacing']) for length in grid['size'])
        # As amostras de borda pertencem a ambos os vizinhos; o halo afeta também sua normal.
        cells = set()
        for i, j in points:
            if 0 <= i <= nx and 0 <= j <= nz:
                cells.update(product(_span(max(0, i-1), min(nx, i+1), region, rx),
                                     _span(max(0, j-1), min(nz, j+1), region, rz)))
        return dict(cells=sorted(cells)) if cells else None

    def impact(self, path, owner, pcg, label):
        if pcg and path != ('world',):
            cells = {tuple(cell) for entry in pcg if (part := entry[label]) is not None
                     for cell in (part['region'], *part['refs'])}
            return dict(cells=sorted(cells)) if cells else None
        if path[:1] == ('world',):
            world = self.doc.world
            if world is None:
                return None
            if path[:2] == ('world', 'layers') and len(path) >= 4 and path[3] in ('delta', 'mask', 'paint'):
                layer = next((item for item in world['layers'] if item['id'] == path[2]), None)
                samples = path[4:5] if len(path) > 4 else (layer or {}).get(path[3], ())
                return self._samples(tuple(map(int, key.split(','))) for key in samples)
            if path[:2] == ('world', 'infrastructure'):
                from terrain_grid import affected
                from terrain_infra import bounds
                infra = world.get('infrastructure', {})
                specs = infra.values() if len(path) == 2 else [infra[path[2]]] if path[2] in infra else []
                cells = {cell for spec in specs for cell in affected(world['grid'], bounds(world['grid'], spec))}
                return dict(cells=sorted(cells)) if cells else None
            return dict(all=True)
        if not self.doc.neighborhood:
            return None
        if path[:2] == ('studio', 'exterior'):
            return dict(all=True)
        if len(path) >= 4 and path[:2] == ('studio', 'spatial'):
            spatial = self.doc.data.get('studio', {}).get('spatial', {})
            if path[2] in ('regions', 'constraints'):
                rect = spatial.get(path[2], {}).get(path[3])
                if rect is not None:
                    return dict(window=self.frame.window(rect if path[2] == 'regions' else rect['rect']))
        if path[:1] == ('buildings',):
            rect = self.buildings.get(owner)
            if rect is None and owner is None:
                return dict(all=True)
        elif path[:1] == ('studio',) and len(path) >= 3:
            if path[:2] == ('studio', 'spatial') and path[2] == 'hidden':
                return dict(all=True)
            candidates = (owner, *reversed(path[2:]))
            rect = next((self.buildings[key] for key in candidates if key in self.buildings), None)
            if rect is None:
                rect = next((self.entities[key] for key in candidates if key in self.entities), None)
        else:
            rect = None
        return None if rect is None else dict(window=self.frame.window(rect))


def _ident(value):
    ident = value.get('id') if isinstance(value, dict) else None
    return ident if isinstance(ident, str) else None


def _by_id(items):
    """Itens por ID na ordem da lista; None quando algum não tem ID próprio."""
    result = {_ident(item): item for item in items}
    return None if None in result or len(result) != len(items) else result


def _generated(path, value):
    """Itens de PCG contidos no valor que está em `path`, um de `_PCG_CONTAINERS`."""
    for part in ('world', 'pcg')[len(path):]:
        value = value.get(part) if isinstance(value, dict) else None
    if not isinstance(value, dict):
        return {}
    return value if path in _PCG_ITEMS else {**value.get('results', {}), **value.get('manual', {})}


def _regions(ident, before, after):
    def cells(item):
        return None if item is _MISSING else dict(region=item['region'], refs=item['refs'])
    return dict(id=ident, before=cells(before), after=cells(after))


_COMMANDS = {
    'history': _history,
    'diff': _compare,
    'snapshot create': _create,
    'snapshot list': _list,
    'snapshot restore': _restore,
}
