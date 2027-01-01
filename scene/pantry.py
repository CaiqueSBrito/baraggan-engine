"""Pacotes prontos que sobrevivem ao editor: reabrir um lugar que não mudou não gera de novo.

Cada um pesa até 1 GB, então só os últimos usados ficam."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import tempfile

import bar_cmd_space
import editing
import house
import pack
import project
import unity_finishes
from structure import Invalid

KEEP = 4


def intelligence_source_digest(snapshot):
    digest = hashlib.sha256()
    for part in snapshot:
        digest.update(len(part).to_bytes(8, 'little'))
        digest.update(part)
    return digest.hexdigest()


class IntelligencePantry:
    def __init__(self, directory):
        self.directory = directory

    def entry(self, info):
        return self.directory / f'{info.st_dev:x}-{info.st_ino:x}'

    def load(self, info, digest):
        entry = self.entry(info)
        try:
            entry.lstat()
        except FileNotFoundError:
            return None

        def pairs(items):
            result = {}
            for key, value in items:
                if key in result:
                    raise ValueError('campo duplicado')
                result[key] = value
            return result

        try:
            if not entry.is_dir() or not os.path.samestat(info, (entry / 'pacote.vig').stat()):
                raise ValueError('vínculo inválido')
            data = json.loads((entry / 'recibo.json').read_text(encoding='utf-8'), object_pairs_hook=pairs)
            if (not isinstance(data, dict)
                    or data.keys() != {'formato', 'digest', 'source_digest', 'snapshot'}
                    or type(data['formato']) is not int or data['formato'] != 1
                    or not isinstance(data['digest'], str) or data['digest'] != digest
                    or not isinstance(data['source_digest'], str)
                    or not isinstance(data['snapshot'], list) or len(data['snapshot']) != 2
                    or not all(isinstance(part, str) for part in data['snapshot'])):
                raise ValueError('recibo inválido')
            snapshot = tuple(part.encode('utf-8') for part in data['snapshot'])
            if intelligence_source_digest(snapshot) != data['source_digest']:
                raise ValueError('fonte divergente')
            return data['source_digest'], snapshot
        except (OSError, ValueError, TypeError, UnicodeError, RecursionError) as error:
            raise Invalid('inteligencia.vig', 'ancora', 'âncora de inteligência inválida',
                          'Publique novamente a inteligência', code='invalid_intelligence_package') from error

    def store(self, package, digest, snapshot):
        entry = self.entry(package.stat())
        receipt = json.dumps(dict(formato=1, digest=digest, source_digest=intelligence_source_digest(snapshot),
                                  snapshot=[part.decode('utf-8') for part in snapshot]),
                             ensure_ascii=False, indent=2) + '\n'
        if entry.exists():
            editing._replace(entry / 'recibo.json', receipt)
            return entry
        self.directory.mkdir(parents=True, exist_ok=True)
        fresh = Path(tempfile.mkdtemp(prefix='.inteligencia-', dir=self.directory))
        try:
            (fresh / 'pacote.vig').hardlink_to(package)
            editing._replace(fresh / 'recibo.json', receipt)
            fresh.rename(entry)
        finally:
            shutil.rmtree(fresh, ignore_errors=True)
        return entry

    def discard(self, entry):
        shutil.rmtree(entry, ignore_errors=True)

    def keep_only(self, entry):
        try:
            for path in self.directory.iterdir():
                if path.name != entry.name:  # O MSYS2 lista os caminhos com outra barra.
                    shutil.rmtree(path, ignore_errors=True)
        except OSError:
            pass


def content(doc, plan, d, *, plans=None):
    """Identidade da geometria e da luz que um rascunho pede ao pacote."""
    removed = d.get('removed', ())
    unseen = tuple(sorted(bar_cmd_space.concealed(d) - bar_cmd_space.TABLE_ONLY))
    if plan is None:
        # Na área não há peças em edição: a pose de cada móvel também está no pacote.
        parts = [doc.data['buildings'], plan_signatures(doc) if plans is None else plans]
        key = [parts, sorted(removed), d.get('finishes', {})]
        if doc.world is not None:
            key.append(doc.world)
        if unseen:
            key.append(dict(concealed=unseen))
        return editing.digest(key)
    prefix = plan.building.id + '/'
    removed = tuple(sorted(name.removeprefix(prefix) for name in removed if name.startswith(prefix)))
    return (house.layout(plan.building), removed, *((unseen,) if unseen else ()))


def plan_signatures(doc):
    """Cada planta usada, sem o bloco de jogo: ele só muda as tabelas, refeitas a cada publicação."""
    signatures = {}
    for name in sorted({row['plan'] for row in doc.data['buildings'] if 'plan' in row}):
        data = json.loads((doc.path.parent / name).read_bytes())
        data.pop('studio', None)
        signatures[name] = hashlib.sha256(json.dumps(data).encode()).hexdigest()
    return signatures


def _fingerprint(library, regional):
    """A mesma lista que invalida a base do jogo: interface e jogo não invalidam. No mundo ativo as fontes do
    atlas são conferidas pelo índice de cada pacote."""
    if regional:
        return pack.base_signature(library)
    files = list(unity_finishes.source_files())
    for folder, _, names in os.walk(project.MODELS):
        files += [Path(folder, name) for name in names]
    return [pack.base_signature(library),
            sorted((str(file), status.st_size, status.st_mtime_ns) for file in files for status in [file.stat()])]


class Pantry:
    def __init__(self, directory, library):
        self.directory, self.library = directory, library

    def name(self, key, *, regional=False):
        """Nome do pacote deste conteúdo. Peça antes de gerar: um arquivo pode mudar durante a geração."""
        return editing.digest([key, str(project.VEHICLE), _fingerprint(self.library, regional)])

    def find(self, name):
        path = self.directory / name / 'pacote.vig'
        if not path.is_file():
            return None
        os.utime(path.parent)
        return path

    def store(self, name, package):
        """Guarda por vínculo os arquivos de `package` e solta os menos usados."""
        fresh = self.directory / f'.{os.getpid()}-{name}'
        shutil.rmtree(fresh, ignore_errors=True)
        fresh.mkdir(parents=True)
        for suffix in ('.vig', '.edit.json', '.sectors', '.texhi', '.estrutura', '.source.json'):
            if (file := package.with_suffix(suffix)).is_file():
                (fresh / f'pacote{suffix}').hardlink_to(file)
        try:
            fresh.rename(self.directory / name)
        except OSError:
            shutil.rmtree(fresh)  # Outra janela guardou o mesmo primeiro.
        kept = sorted((path for path in self.directory.iterdir() if path.name[0] != '.'), key=lambda path: path.stat().st_mtime_ns)
        for path in kept[:-KEEP]:
            shutil.rmtree(path, ignore_errors=True)
