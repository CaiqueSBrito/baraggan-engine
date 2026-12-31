"""Catálogo leve e blocos imutáveis do elenco. O índice é o último arquivo publicado."""
from concurrent.futures import FIRST_COMPLETED, ThreadPoolExecutor, wait
from functools import cache
import hashlib
import json
from pathlib import Path
import re
import time

import host
import project
import stage_store


def _path(key):
    if not isinstance(key, str) or not re.fullmatch('[0-9a-f]{64}', key):
        raise ValueError('Chave de bloco do elenco inválida.')
    return Path('elenco') / (key + '.bin')


def files(index):
    """Só blocos alcançáveis, sem copiar cache, dependências de autoria ou versões antigas."""
    with index.open('rb') as stream:
        if stream.read(1) != b'{':  # VACT autônomo do elenco livre.
            return ()
        stream.seek(0)
        table = json.load(stream)
    if table['format'] != 1:
        raise ValueError('Versão desconhecida do catálogo de personagens.')
    return [_path(key) for key in dict.fromkeys(key for row in table['models']
            for group in ('parts', 'layers') for key in row[group])]


def _write(path, data):
    import bake
    with bake.staged(path) as stream:
        stream.write(json.dumps(data, ensure_ascii=False, separators=(',', ':')).encode())
        bake.replace(stream, path)


class _Chunks:
    """Mantém só vistas do bloco corrente; separa esqueleto, clipes, LODs e pares BC7."""
    def __init__(self, root):
        self.root = root
        self.buffers = []
        self.parts = []
        self.layers = []
        self.sizes = {}
        self.total = 0

    def write(self, data):
        buf = memoryview(data)
        if buf.nbytes:
            self.buffers.append(buf.cast('B'))

    def tell(self):
        return self.total

    def finish(self, info=None):
        import bake
        digest = hashlib.sha256(bytes(info) if info is not None else b'')
        size = 0
        for buf in self.buffers:
            digest.update(buf)
            size += len(buf)
        key = digest.hexdigest()
        path = self.root / _path(key)
        if not path.is_file() or path.stat().st_size != size:
            with bake.staged(path) as stream:
                stream.writelines(self.buffers)
                try:
                    bake.replace(stream, path)
                except PermissionError:
                    # Um leitor do Windows pode já ter aberto o bloco idêntico da outra tarefa.
                    if not path.is_file() or path.stat().st_size != size:
                        raise
        self.buffers.clear()
        (self.parts if info is None else self.layers).append(key)
        self.sizes[key] = size
        self.total += size

    def layer(self, pair, info):
        for data in pair:
            self.write(data)
        self.finish(info)


class _Inputs(set):
    # Também registra candidatos ausentes: um PNG ou clipe novo pode mudar a escolha.
    watch = set.add


def _cook(entry, motion, finishes, root, stages):
    import actors
    deps = _Inputs()
    bank = actors.MaterialBank(deps)
    with actors._use_stages(stages):
        kind = entry.get('kind', actors.KIND_HELD)
        if kind == actors.KIND_CHARACTER:
            model = actors.resident(entry, motion, bank, deps)
        elif kind == actors.KIND_CREATURE:
            model = actors.creature(entry['species'], bank, deps, finishes)
        elif kind == actors.KIND_PLAYER:
            model = actors.armed_player(entry, motion, bank, deps)
        elif kind == actors.KIND_VIEW:
            model = actors.viewmodel(entry, bank, deps)
        else:
            model = actors.held(entry, bank, deps)
    chunks = _Chunks(root)
    actors._write_vact(None, [model], bank.tiles, bank.layer_info, chunks=chunks)
    kind, ident, name, height, radius = model[:5]
    row = dict(id=ident, name=name, kind=kind, height=float(height), radius=float(radius),
               parts=chunks.parts, layers=chunks.layers)
    return row, chunks.sizes, deps


def _schedule(pending, run, priority, progress):
    total = len(pending)
    active = {}
    # Dois corpos grandes já disputam o cache da CPU. Reserve 4 GiB para editor e sistema.
    with ThreadPoolExecutor(max_workers=2, thread_name_prefix='elenco') as pool:
        while active or pending:
            while pending and len(active) < 2:
                available, peak = host.memory()
                if active and available < (4 << 30) + max(3 << 30, peak):
                    break
                try:
                    selected = priority.read_text(encoding='utf-8')
                except FileNotFoundError:
                    selected = ''
                ident = selected if selected in pending else next(iter(pending))
                entry, recipe, reason = pending.pop(ident)
                done = total - len(pending) - len(active) - 1
                progress(f"Preparando {entry['name']} ({done + 1}/{total})", done / total)
                active[pool.submit(run, entry, recipe, reason)] = ident
            for task in wait(active, return_when=FIRST_COMPLETED).done:
                del active[task]
                task.result()


def _recipe(entry, finishes, materials):
    spec = {k: v for k, v in entry.items() if k not in ('name', 'height', 'radius')}
    if donor := spec.get('moves_like'):
        spec['moves_like'] = {k: donor[k] for k in ('id', 'file', 'animations')}
    if 'species' in spec:
        spec['finishes'] = finishes
        spec['species'] = {k: v for k, v in spec['species'].items() if k != 'nome'}
    else:
        spec['materials_index'] = materials(entry['file'].parent / 'materiais')
    return hashlib.sha256(json.dumps(spec, sort_keys=True, default=str).encode()).hexdigest()


def build(staging, progress, version, token):
    started = time.monotonic()
    import actors
    root = project.BUILD
    dev = root / 'dev'
    cache_dir = dev / 'elenco'
    cache_dir.mkdir(exist_ok=True)
    (root / 'elenco').mkdir(exist_ok=True)
    actors.build_character_guid_map.cache_clear()
    catalog, people, extras = actors.load_catalog()
    held = actors.load_held(catalog, {e['id'] for e in (*people, *extras)})
    entries = people + extras + actors.view_entries(extras) + held
    finishes = actors.load_finishes(catalog)
    stamps = cache(token)
    rows, reports, pending = {}, {}, {}

    @cache
    def materials(folder):
        return [(str(p), stamps(p) if p.suffix == '.meta' else None)
                for p in sorted(folder.rglob('*')) if p.suffix in ('.mat', '.meta')]

    @cache
    def block_size(key):
        path = root / _path(key)
        return path.stat().st_size if path.is_file() else None

    def record_path(ident):
        return cache_dir / (hashlib.sha256(ident.encode()).hexdigest() + '.json')

    def done(record, reason, start, cached):
        row = record['model']
        ident = row['id']
        rows[ident] = record
        reports[ident] = dict(id=ident, name=row['name'], reason=reason, cached=cached,
                              duration_s=time.monotonic() - start, bytes=sum(record['sizes'].values()))

    def metadata(entry, record):
        row = record['model']
        current = dict(name=entry['name'] or entry['id'],
                       height=entry.get('height') or record['height'],
                       radius=entry.get('radius') or record['radius'])
        if any(row[k] != v for k, v in current.items()):
            row.update(current)
            return True
        return False

    @cache
    def inspection(path):
        return actors.inspect_glb_character(path)

    def prepare(entry, recipe, reason):
        start = time.monotonic()
        # Os blocos guardam a medida natural, inclusive se a primeira edição já a substituiu.
        source = dict(entry, height=None, radius=None) if 'height' in entry else entry
        model, sizes, deps = _cook(source, catalog.parent / 'movimento', finishes, root, stages)
        record = dict(version=version, recipe=recipe, model=model, sizes=sizes,
                      height=model['height'], radius=model['radius'],
                      inputs={str(p): stamps(p) for p in sorted(deps)})
        if entry.get('kind') == actors.KIND_CHARACTER:
            info = inspection(entry['file'])
            stat = entry['file'].stat()
            record['inspection'] = dict(path=str(entry['file']), size=stat.st_size, modified=stat.st_mtime_ns,
                                        info={k: info[k] for k in ('altura', 'raio', 'avisos', 'clipes')})
        metadata(entry, record)
        _write(record_path(entry['id']), record)
        done(record, reason, start, False)

    for entry in entries:
        start = time.monotonic()
        ident = entry['id']
        recipe = _recipe(entry, finishes, materials)
        try:
            old = json.loads(record_path(ident).read_bytes())
        except (FileNotFoundError, ValueError):
            reason = 'Sem cache'
        else:
            if old['version'] != version:
                reason = 'Processador atualizado'
            elif old['recipe'] != recipe:
                reason = 'Configuração alterada'
            elif any(block_size(k) != size for k, size in old['sizes'].items()):
                reason = 'Bloco ausente ou incompleto'
            elif changed := next((p for p, s in old['inputs'].items() if stamps(Path(p)) != s), None):
                reason = f'Dependência alterada: {Path(changed).name}'
            else:
                if metadata(entry, old):
                    _write(record_path(ident), old)
                    reason = 'Somente metadados'
                else:
                    reason = 'Sem alterações'
                done(old, reason, start, True)
                continue
        pending[ident] = entry, recipe, reason

    if pending:
        stages = actors.StageStore(stage_store.project_directory('cast-stages'), actors.STAGE_CODE)
        try:
            _schedule(pending, prepare, dev / 'elenco-priority', progress)
        finally:
            stages.trim()
    ordered = [rows[e['id']] for e in entries]
    folders = dict.fromkeys([catalog.parent, *(e['file'].parent for e in entries)])
    notes = [folder / 'Creditos.txt' for folder in folders]
    credits = '\n\n'.join(p.read_text(encoding='utf-8').strip() for p in notes if p.is_file())
    (staging / 'elenco_creditos.txt').write_text(credits, encoding='utf-8')
    _write(staging / 'elenco.vig', dict(format=1, models=[r['model'] for r in ordered]))
    _write(staging / 'elenco-library.json', {r['model']['id']: r['inspection'] for r in ordered if 'inspection' in r})
    _write(staging / 'elenco-report.json', dict(duration_s=time.monotonic() - started, peak_bytes=host.memory()[1],
           models=[reports[e['id']] for e in entries]))
    return dict(blocks={k: s for r in ordered for k, s in r['sizes'].items()},
                inputs={p: s for r in ordered for p, s in r['inputs'].items() if not Path(p).is_relative_to(catalog.parent)})
