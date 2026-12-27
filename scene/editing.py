"""Transformações por ID. O pacote de desenho nunca é uma fonte de autoria."""
from copy import deepcopy
import fcntl
from functools import cached_property, lru_cache
import hashlib
from itertools import takewhile
import json
import math
import os
from pathlib import Path
from tempfile import NamedTemporaryFile

import district
import house
from structure import Invalid, number, vector

MIN_SCALE, MAX_SCALE = .01, 100
MAX_YAW = 36000


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, allow_nan=False).encode()).hexdigest()


def revision(building, asset):
    # Não incluir móveis vizinhos. Incluir o pavimento, vãos e a cadeia portante,
    # mesmo se um apoio remoto tiver mudado sem mover a peça selecionada.
    items = building.entities
    pending = [e.id for e in items.values() if e.kind not in ('asset', 'light') and asset.rooms[0] in e.rooms]
    pending.extend(e.id for e in items.values() if e.components.get('mount') == asset.id)
    pending.extend(asset.rooms)
    dependencies = {building.id: items[building.id].components, asset.id: asset.components}
    while pending:
        key = pending.pop()
        if key not in dependencies:
            e = items[key]
            dependencies[key] = (e.components, [b.get('local', b) for b in e.boxes])
            pending.extend(e.components.get('supports', ()))
    return digest(dependencies)


def pose(entity):
    return {k: entity.components[k] for k in house.TRANSFORM}


@lru_cache(maxsize=128)
def _shape(resource, modified):
    # Mesmo leitor, nós glTF e convenção de eixos do bake, sem decodificar texturas.
    import bake
    import numpy as np
    glb = bake.Glb(resource)
    low, high = np.full(3, np.inf), np.full(3, -np.inf)
    for primitive, world in glb.primitives(np.eye(4)):
        points = glb.accessor(primitive['attributes']['POSITION']) @ world[:3, :3].T + world[:3, 3]
        low = np.minimum(low, points.min(axis=0))
        high = np.maximum(high, points.max(axis=0))
    if not np.all(np.isfinite([low, high])):
        raise ValueError('modelo sem geometria finita')
    return (low+high)*.5, (high-low)*.5


def footprint(entity):
    """Volume orientado de um modelo: centro X e Z, metades, eixo e alturas."""
    fields = entity.components
    try:
        import project
        resource = fields['resource']
        center, half = _shape(resource, (project.MODELS / resource).stat().st_mtime_ns)
    except (ImportError, OSError, ValueError, KeyError) as error:
        raise Invalid(entity.id, 'resource', str(error), 'Confira o GLB e o ambiente Python do bake') from error
    x, y, z = fields['position']
    angle = math.radians(fields['yaw'])
    a, b = math.cos(angle), -math.sin(angle)
    cx, cy, cz = center * fields['scale']
    u, h, v = half * fields['scale']
    return x+a*cx-b*cz, z+b*cx+a*cz, u, v, a, b, y+cy-h, y+cy+h


def _validate_model(building, entity):
    shape, fields = footprint(entity), entity.components
    if fields['collider'] == 'footprint' and fields['role'] != 'rug':
        building.check_footprint(entity.id, shape)


def _replace(path, text):
    with NamedTemporaryFile(mode='w', encoding='utf-8', dir=path.parent, delete=False) as file:
        try:
            file.write(text)
            file.flush()
            if path.exists():
                os.fchmod(file.fileno(), path.stat().st_mode & 0o777)
            os.fsync(file.fileno())
            os.replace(file.name, path)
        finally:
            Path(file.name).unlink(missing_ok=True)


def _lot_lines(lines, rows):
    """Acrescenta ou retira linhas de lotes; as que ficam conservam o texto original."""
    at = [i for i, line in enumerate(lines) if line.lstrip().startswith('{"id":') and '"classification":' in line]
    if len(at) == len(rows) or not at or at[-1]-at[0]+1 != len(at):
        return lines
    first = lines[at[0]]
    indent, ending = first[:first.index('{')], first[len(first.rstrip('\r\n')):]
    known = {}
    for i in at:
        row = lines[i].strip().removesuffix(',')
        try:
            known[json.loads(row)['id']] = row
        except ValueError:
            return lines
    block = [known.get(row['id']) or json.dumps(row, ensure_ascii=False, allow_nan=False) for row in rows]
    return [*lines[:at[0]], *(indent+row+','+ending for row in block[:-1]), indent+block[-1]+ending, *lines[at[-1]+1:]]


def _settled(old, new):
    """Chaves de `new` na ordem de `old` (o disco); as novas vêm depois, em ordem alfabética."""
    if isinstance(new, dict):
        base = old if isinstance(old, dict) else {}
        keys = [k for k in base if k in new] + sorted(k for k in new if k not in base)
        return {k: _settled(base.get(k), new[k]) for k in keys}
    if isinstance(new, list):
        same = isinstance(old, list) and len(old) == len(new)
        return [_settled(old[i] if same else {}, item) for i, item in enumerate(new)]
    return new


def _encode(original, data):
    # As plantas e bairros do projeto usam uma linha por modelo ou construção.
    # Conservar os demais bytes, inclusive a precisão das medidas do projeto.
    lines = original.splitlines(keepends=True)
    if 'buildings' in data:
        lines = _lot_lines(lines, data['buildings'])
        rows = iter(data['buildings'])
        field = 'classification'
    else:
        rows = iter(house.assets(data).values())
        field = 'file'
    for i, line in enumerate(lines):
        if line.lstrip().startswith('{"id":') and f'"{field}":' in line:
            old = line[line.index('{'):line.rindex('}')+1]
            row = next(rows, None)
            if row is None:
                break
            try:
                if json.loads(old) != row:
                    lines[i] = line.replace(old, json.dumps(row, ensure_ascii=False, allow_nan=False))
            except ValueError:
                break
    else:
        text = ''.join(lines)
        if json.loads(text) == data:
            return text
    return json.dumps(data, ensure_ascii=False, allow_nan=False, indent=2) + '\n'


class Document:
    def __init__(self, path, neighborhood=False):
        self.path = Path(path).resolve()
        self.neighborhood = neighborhood
        self.history = self.path.parent / '.vigilia-history' / self.path.name
        self.data = house.read_json(self.path)
        self.buildings = self._build(self.data)

    def _build(self, data):
        if self.neighborhood:
            return district.load(self.path, data=data)
        return {'A': house.load(self.path, data=data).building}

    def asset(self, target):
        root = target.partition('/')[0] if isinstance(target, str) else None
        building = self.buildings.get(root)
        entity = building and building.entities.get(target)
        if not entity or entity.kind != 'asset':
            raise Invalid(target, 'id', 'modelo editável não encontrado', 'Consulte query --kind asset')
        return building, entity

    def _fields(self, data, target, values=None):
        root, _, local = target.partition('/')
        if self.neighborhood:
            spec = next(b for b in data['buildings'] if b['id'] == root)
            overrides = spec.get('overrides', {})
            if values is not None:
                if values:
                    spec.setdefault('overrides', {})[local] = values
                else:
                    overrides.pop(local, None)
                    if not overrides:
                        spec.pop('overrides', None)
            return overrides.get(local, {}).copy()
        item = house.assets(data)[local]
        if values is not None:
            for field in house.TRANSFORM:
                item.pop(field, None)
            item.update(values)
        return {k: item[k] for k in house.TRANSFORM if k in item}

    def _stage(self, edits, *, base=None, restore=False, require_revision=False):
        """Transformações conferidas neste documento e aplicadas sobre `base`, que pode ter outros lotes."""
        data = deepcopy((base or self).data)
        changes, inverse = [], []
        seen = set()
        for edit in edits:
            if not isinstance(edit, dict):
                raise Invalid('scene', 'changes', 'operação inválida', 'Use a saída da prévia')
            target = edit.get('id')
            building, entity = self.asset(target)
            if target in seen:
                raise Invalid(target, 'id', 'alvo repetido', 'Agrupe os campos do modelo em uma operação')
            seen.add(target)
            token = revision(building, entity)
            if (require_revision or 'revision' in edit) and token != edit.get('revision'):
                raise Invalid(target, 'revision', 'conflito: alvo ou apoio mudou', 'Consulte novamente e refaça a prévia')
            fields = edit.get('after')
            if not isinstance(fields, dict) or fields.keys() - set(house.TRANSFORM):
                raise Invalid(target, 'after', 'transformação inválida', 'Use position, yaw e scale')
            original = self._fields(self.data, target)
            if restore:
                updated = fields
            else:
                updated = original.copy()
                for field, value in fields.items():
                    if field == 'position':
                        x, y, z = vector(value, target, field)
                        value = [x, y-3*building.entities[entity.rooms[0]].components['floor'], z]
                    else:
                        number(value, target, field)
                        if field == 'scale' and not MIN_SCALE <= value <= MAX_SCALE:
                            raise Invalid(target, field, 'escala fora da faixa', 'Use um fator de 0,01 a 100')
                        if field == 'yaw' and abs(value) > MAX_YAW:
                            raise Invalid(target, field, 'rotação fora da faixa', 'Use até 100 voltas em graus')
                    if fields[field] != entity.components[field]:
                        updated[field] = value
            if updated == original:
                continue
            self._fields(data, target, updated)
            changes.append(dict(id=target, revision=token, before=pose(entity)))
            inverse.append(dict(id=target, after=original))
        if not changes:
            raise Invalid('scene', 'changes', 'nenhuma alteração', 'Escolha um modelo e ajuste sua transformação')
        buildings = self._build(data)
        for change, undo in zip(changes, inverse):
            target = change['id']
            building = buildings[target.split('/')[0]]
            entity = building.entities[target]
            _validate_model(building, entity)
            change['after'] = pose(entity)
            undo['revision'] = revision(building, entity)
        report = dict(changes=changes, regenerate=['geometry', 'colliders', 'lighting'],
                      source=str(self.path), neighborhood=self.neighborhood)
        return report, data, inverse

    def _transaction(self, edits, studio, token, *, layout=None, buildings=None, restore=False, require_revision=False):
        if studio is None:
            if layout is not None or buildings is not None:
                raise ValueError('Planta sem revisão de autoria')
            return self._stage(edits, restore=restore, require_revision=require_revision)
        import construction
        import studio as library
        if token != library.revision(self):
            raise Invalid('studio', 'revision', 'revisão mudou', 'Reabra a cena e gere outra prévia')
        before = library.contents(self.data)
        # Lotes, poses e planta nesta ordem: cada etapa parte do que a anterior deixou.
        base = self
        if buildings is not None:
            if not self.neighborhood:
                raise ValueError('Uma residência isolada não tem lotes')
            base = self._candidate(dict(self.data, buildings=buildings))
        if edits:
            report, data, inverse = self._stage(edits, base=base, restore=restore, require_revision=require_revision)
        else:
            if studio == before and layout is None and buildings in (None, self.data.get('buildings')):
                raise ValueError('Nenhuma alteração de autoria')
            report = dict(changes=[], source=str(self.path), neighborhood=self.neighborhood, regenerate=['studio'])
            data, inverse = deepcopy(base.data) if layout is not None else base.data.copy(), []
        previous = None
        if layout is not None:
            root = layout['house']
            previous = dict(house=root, design=construction.design(construction.source(self, root)[0]))
            construction.stage(self, data, root, layout['design'])
            report.update(construction=layout, regenerate=['geometry', 'colliders', 'lighting', 'studio'])
        if buildings is not None:
            report.update(buildings=buildings, regenerate=['geometry', 'colliders', 'lighting', 'studio'])
        if studio == library.contents({}):
            data.pop('studio', None)
        else:
            data['studio'] = studio
        candidate = self._candidate(data)
        items = library.validate(candidate, studio)
        if not restore and studio != before:
            import blueprint
            known = blueprint.lost_states(before)
            for place, reason in blueprint.lost_states(studio).items():
                if place not in known:
                    raise ValueError(reason)
        if buildings is not None:
            import neighborhood
            neighborhood.check(candidate, items)
        report.update(data=studio, revision=token, affected=library.affected(before, studio))
        undo = dict(changes=inverse, data=before, revision=library.revision(candidate))
        if buildings is not None:
            # As linhas anteriores já trazem as poses e a planta de cada casa.
            undo.update(changes=[], buildings=self.data['buildings'])
        elif previous is not None:
            undo['construction'] = previous
            for change in inverse:
                change['revision'] = revision(*candidate.asset(change['id']))
        return report, data, undo

    def _candidate(self, data):
        from copy import copy
        candidate = copy(self)
        candidate.data = data
        candidate.buildings = self._build(data)
        return candidate

    def preview(self, edits, *, studio=None, token=None, layout=None, buildings=None):
        return self._transaction(edits, studio, token, layout=layout, buildings=buildings)[0]

    @cached_property
    def stacks(self):
        if not self.history.exists():
            return {'undo': [], 'redo': []}
        journal = house.read_json(self.history)
        # Se a publicação foi interrompida entre os dois renames, vale o cursor antigo.
        return journal['old'] if digest(self.data) == journal['before'] else journal['new']

    def own(self, author):
        """Quantos passos seguidos do topo de cada pilha foram gravados por `author`."""
        return {command: sum(1 for _ in takewhile(lambda entry: isinstance(entry, dict) and entry.get('author') == author,
                                                  reversed(entries)))
                for command, entries in self.stacks.items()}

    def publish(self, command, proposal=None, author=None):
        # Travar o diretório, não o inode substituído pelo rename. Reconsultar os alvos
        # sob a trava preserva alterações independentes de outras janelas e do terminal.
        fd = os.open(self.path.parent, os.O_DIRECTORY)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX)
            current = Document(self.path, self.neighborhood)
            old = current.stacks
            new = {k: list(v) for k, v in old.items()}
            if command == 'apply':
                if (not isinstance(proposal, dict) or proposal.get('source') != str(self.path) or
                        proposal.get('neighborhood') != self.neighborhood or not isinstance(proposal.get('changes'), list)):
                    raise Invalid('scene', 'proposal', 'proposta de outra fonte ou inválida', 'Gere preview --json para esta cena')
                entry = proposal
                new['redo'].clear()
            else:
                if not new[command]:
                    raise Invalid('scene', command, 'histórico vazio', 'Consulte a cena atual')
                entry = new[command].pop()
                if self.stacks[command] != old[command]:
                    raise Invalid('scene', 'revision', 'histórico mudou', 'Reabra a cena antes de alterar o histórico')
            # As entradas anteriores à biblioteca são listas de transformações.
            if isinstance(entry, list):
                entry = dict(changes=entry)
            report, data, inverse = current._transaction(entry['changes'], entry.get('data'), entry.get('revision'),
                                                        layout=entry.get('construction'),
                                                        buildings=entry.get('buildings'),
                                                        restore=command != 'apply', require_revision=True)
            if command == 'apply' and 'studio' in data:
                # A janela manda chaves em ordem alfabética; o arquivo mantém a ordem do disco.
                data['studio'] = _settled(current.data.get('studio', {}), data['studio'])
            if author:
                inverse = dict(inverse if isinstance(inverse, dict) else dict(changes=inverse), author=author)
            new['redo' if command == 'undo' else 'undo'].append(inverse)
            original = self.path.read_text(encoding='utf-8')
            text = entry.get('text') if command != 'apply' else None
            if text is None or json.loads(text) != data:
                text = _encode(original, data)
            if isinstance(inverse, dict) and _encode(text, current.data) != original:
                # O arquivo mudou de forma ao receber o conteúdo: só o texto guardado volta aos mesmos bytes.
                inverse['text'] = original
            journal = dict(before=digest(current.data), old=old, new=new)
            self.history.parent.mkdir(exist_ok=True)
            _replace(self.history, json.dumps(journal, ensure_ascii=False, allow_nan=False))
            _replace(self.path, text)
            return report
        finally:
            os.close(fd)
