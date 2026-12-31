"""Prévia e histórico interno das fontes de inteligência."""
import hashlib

import editing
import intelligence_compiler
import intelligence_source as source
import project
from structure import Invalid


def _hash(data):
    return hashlib.sha256(data).hexdigest()


def _fingerprint(bundle):
    return [_hash(part) for part in bundle]


def _stale():
    raise Invalid('inteligencia', 'revision', 'fonte mudou', 'Gere a prévia novamente', code='stale_revision')


def _validate(current, candidate):
    before = source.validate_bundle(current)
    after = source.validate_bundle((candidate, current[1]))
    if editing.digest(before) == editing.digest(after):
        raise Invalid('inteligencia', 'changes', 'nenhuma alteração', 'Altere o comportamento ou os metadados',
                      code='no_changes')
    intelligence_compiler.prepare_snapshot((candidate, current[1]))
    return after


class Document:
    def __init__(self, *, guard=None):
        self.guard = guard
        self.paths = source.source_files()
        self.path = self.paths[0]
        self.history_path = project.BUILD / '.vigilia-history' / 'inteligencia' / self.path.name

    def read(self):
        return source.read_source(self.paths)

    def preview(self, base: tuple[bytes, bytes], candidate: bytes):
        current = self.read()
        if current != base:
            _stale()
        return _validate(current, candidate)

    def history(self):
        stacks = editing.read_stacks(self.history_path, lambda: _hash(self.read()[0]))
        return {name: len(entries) for name, entries in stacks.items()}

    def publish(self, command, *, author=None, batch):
        self.path.parent.mkdir(parents=True, exist_ok=True)
        with editing.authoring_lock(self.path.parent):
            current = self.read()
            if current != batch['base']:
                _stale()
            if self.guard is not None:
                self.guard(current)
            old = editing.read_stacks(self.history_path, lambda: _hash(current[0]))
            stacks = {name: list(entries) for name, entries in old.items()}
            popped = None
            if command == 'apply':
                candidate = batch['state']
                _validate(current, candidate)
                stacks['redo'].clear()
            elif command in ('undo', 'redo'):
                if not stacks[command]:
                    raise Invalid('inteligencia', command, 'histórico vazio', 'Consulte o histórico', code='empty_history')
                popped = stacks[command].pop()
                if popped['expect'] != _fingerprint(current):
                    _stale()
                candidate = popped['text'].encode('utf-8')
                _validate(current, candidate)
            else:
                raise ValueError('Comando de histórico inválido')
            inverse = dict(text=current[0].decode('utf-8'), expect=_fingerprint((candidate, current[1])))
            if author is not None:
                inverse['author'] = author
            stacks['redo' if command == 'undo' else 'undo'].append(inverse)
            if self.read() != current:
                _stale()
            if not self.paths[1].exists():
                editing._replace(self.paths[1], current[1])
            editing.publish_history(self.history_path, self.path, candidate, before=_hash(current[0]), stacks=stacks,
                                    command=command, popped=popped, previous_redo=old['redo'])
            return {name: len(entries) for name, entries in stacks.items()}
