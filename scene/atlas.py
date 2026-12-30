"""Atlas dinâmico: camadas acrescentadas ou trocadas sem preparar o mundo de novo.

O ID de uma camada é a posição dela em `index['layers']` e não muda: camadas novas entram no fim, e a troca de
conteúdo conserva o ID. O rótulo diz como refazer a camada (`Catalog`) e `index['stamps']` guarda o resumo de
tudo de que ela dependeu. `Atlas` acumula o que mudou e o grava num bloco TXL1, que o motor aplica por cima do
VG10; `merge` junta blocos sucessivos no que se persiste."""
import inspect
import re
import struct
from hashlib import blake2b
from pathlib import Path
from typing import NamedTuple

import numpy as np

import bake
import drapery
import evidence
import project
import scans
import unity_finishes
from grain import grain
from host import DAYLIGHT

MAGIC = b'TXL1'
VERSION = 1
MAX_IDS = unity_finishes.ATLAS_LAYER_LIMIT
HEAD = struct.Struct('<4sIII')  # mágica, versão, linhas, tamanho da tabela de IDs
ROW = struct.Struct('<IIIIQQ16s')  # id, flags, lado alto, detalhe, início, bytes, resumo
ALIGN = 16
HIGH_SIDES = (0, 2048, 4096)
LIBRARY = Path(__file__).resolve().parents[1] / 'build' / DAYLIGHT

_PROCEDURAL, _DETAIL, _UNITY = 'procedural: ', '2K: ', unity_finishes.UNITY_PREFIX
_AUXILIARY, _FINISH = 'auxiliar: ', 'acabamento: '
# Rótulo de modelo: ver `bake.model_label`; ' #n' separa a camada que deixou de ser compartilhada.
_MODEL = re.compile(r'(?P<file>.+?\.glb) — .*?(?: \(índice (?P<material>\d+)\))?(?: #\d+)?', re.IGNORECASE)


class Entry(NamedTuple):
    """Uma linha TXL1. `detail` é (primeira camada auxiliar ou página 2K, quantas); (0, 0) sem nenhuma.

    `payload` são as cadeias BC7 de cor e normal em 1024 e, com `high`, mais o par no lado alto."""
    high: int
    detail: tuple
    payload: bytes


def payload_bytes(high):
    return 2*bake.LAYER_BYTES + (2*bake.texture_bytes(high, high) if high else 0)


def _aligned(size):
    return size + -size % ALIGN


def encode(total, entries):
    """Bloco TXL1 de {id: Entry}; `total` é o tamanho da tabela de IDs depois de aplicado."""
    if not 0 <= total <= MAX_IDS or any(not 0 <= ident < total for ident in entries):
        raise ValueError(f'bloco de texturas com ID fora da tabela de {total} camadas (máximo {MAX_IDS})')
    at = _aligned(HEAD.size + len(entries)*ROW.size)
    rows, chunks = [], []
    for ident in sorted(entries):
        high, (first, count), payload = entries[ident]
        if high not in HIGH_SIDES or len(payload) != payload_bytes(high) or not 0 <= first + count <= total:
            raise ValueError(f'camada de textura {ident} inválida')
        rows.append(ROW.pack(ident, 0, high, first | count << 16, at, len(payload),
                             blake2b(payload, digest_size=16).digest()))
        chunks.append(payload)
        chunks.append(bytes(-len(payload) % ALIGN))
        at += _aligned(len(payload))
    head = HEAD.pack(MAGIC, VERSION, len(rows), total) + b''.join(rows)
    return b''.join((head, bytes(-len(head) % ALIGN), *chunks))


def decode(data):
    """(total, {id: Entry}) de um bloco TXL1; levanta ValueError sem aproveitar nada de um bloco defeituoso."""
    view = memoryview(data).cast('B')
    if len(view) < HEAD.size:
        raise ValueError('bloco de texturas truncado')
    magic, version, count, total = HEAD.unpack_from(view)
    if magic != MAGIC or version != VERSION:
        raise ValueError('bloco de texturas de formato desconhecido')
    end = HEAD.size + count*ROW.size
    if total > MAX_IDS or count > total or end > len(view):
        raise ValueError('tabela de texturas inválida')
    entries, last = {}, -1
    for row in range(count):
        ident, flags, high, detail, at, size, stamp = ROW.unpack_from(view, HEAD.size + row*ROW.size)
        first, pages = detail & 0xffff, detail >> 16
        if (not last < ident < total or flags or high not in HIGH_SIDES or size != payload_bytes(high)
                or first + pages > total or at % ALIGN or at < end or at + size > len(view)):
            raise ValueError(f'camada de textura {ident} inválida no bloco')
        payload = view[at:at+size]
        if blake2b(payload, digest_size=16).digest() != stamp:
            raise ValueError(f'camada de textura {ident} corrompida')
        entries[ident] = Entry(high, (first, pages), payload)
        last, end = ident, at + size
    return total, entries


def merge(*blocks):
    """Acumula blocos na ordem dada: a última linha de cada ID vale. Blocos vazios não contam."""
    total, entries = 0, {}
    for block in blocks:
        if block:
            size, found = decode(block)
            total = max(total, size)
            entries.update(found)
    return encode(total, entries) if entries else b''


def page_flags(group):
    """Bits 16..31 do lote para as páginas (primeira, quantas); 0 quando só a tabela do bloco as alcança."""
    first, count = group
    return first << 16 | count << 24 if 0 < first < 255 else 0


class Catalog:
    """Como refazer a camada de um rótulo: pixels, resumo do que ela usa e os arquivos de origem.

    `recipes` é {rótulo de acabamento: [rótulo de origem, ajustes]}. Rótulos sem fonte conhecida (reservas,
    acabamentos sem receita) dão None."""

    def __init__(self, materials=None, cache=None, recipes=None):
        self._given = materials
        self.cache = cache or bake.Cache()
        self.recipes = {} if recipes is None else recipes
        self.reload()

    def reload(self):
        """Esquece o que foi lido dos arquivos."""
        self.materials = bake.material_catalog() if self._given is None else self._given
        self.glbs = {}
        self._stamps = {}
        self._builtins = self._unity = None

    def glb(self, name):
        if name not in self.glbs:
            self.glbs[name] = bake.Glb(name, self.cache)
        return self.glbs[name]

    def parse(self, label):
        """(espécie, argumentos) do rótulo, ou None."""
        if label in bake.BUILTIN_LAYERS:
            return 'builtin', bake.BUILTIN_LAYERS.index(label)
        if label.startswith(_PROCEDURAL):
            name = label.removeprefix(_PROCEDURAL)
            return ('procedural', name) if name in self.materials else None
        if label.startswith(_DETAIL):
            name, number = label.removeprefix(_DETAIL).rsplit(' ', 1)
            return ('detail', (name, int(number))) if 'scan' in self.materials.get(name, ()) else None
        if label.startswith(_UNITY):
            return ('unity', label) if label in unity_finishes.catalog_names() else None
        if label.startswith(_AUXILIARY):
            parent = label.removeprefix(_AUXILIARY)
            return ('aux', parent) if self.parse(parent) else None
        if label.startswith(_FINISH):
            recipe = self.recipes.get(label)
            return ('finish', recipe) if recipe and self.parse(recipe[0]) else None
        if match := _MODEL.fullmatch(label):
            material = match['material']
            return 'model', (match['file'], None if material is None else int(material))
        return None

    def stamp(self, label):
        """Resumo de tudo o que determina os pixels, ou None sem fonte conhecida ou presente."""
        if label not in self._stamps:
            try:
                self._stamps[label] = self._stamp(label)
            except (FileNotFoundError, IndexError, KeyError):  # Arquivo ou material que o modelo perdeu.
                return None
        return self._stamps[label]

    def _stamp(self, label):
        kind = self.parse(label)
        if kind is None:
            return None
        kind, value = kind
        if kind == 'builtin':
            return bake.digest(bake.builtin_dependencies()[value])
        if kind == 'procedural':
            spec = self.materials[value]
            return bake.digest(spec, bake.material_code(spec))
        if kind == 'detail':
            name, number = value
            return bake.digest(bake.detail_dependencies(self.materials[name]), number)
        if kind == 'unity':
            group = next(group.key for group in unity_finishes.GROUPS
                         if any(_UNITY + variant.label == value for variant in group.variants))
            return bake.digest(value, bake.source(unity_finishes),
                               [bake.file_stamp(path) for path in _unity_files(group)])
        if kind == 'aux':
            parent = self.stamp(value)
            return parent and bake.digest('aux', parent)
        if kind == 'finish':
            origin, settings = value
            parent = self.stamp(origin)
            return parent and bake.digest(parent, settings, bake.source(bake.finished_layer))
        name, material = value
        return bake.digest(bake.model_dependencies(self.glb(name), material))

    def layer(self, label):
        """A camada do rótulo; None quando não há fonte para ela."""
        kind = self.parse(label)
        if kind is None:
            return None
        kind, value = kind
        if kind == 'builtin':
            self._builtins = self._builtins or bake.builtin_layers(self.cache)
            return self._builtins[value]
        if kind == 'procedural':
            return bake.material_layer(self.cache, self.materials, value)
        if kind == 'detail':
            name, number = value
            tiles = bake.detail_tiles(self.cache, self.materials[name], name)
            return bake.Layer(*tiles[2*number:2*number+2])
        if kind == 'unity':
            self._unity = self._unity or bake.unity_layers(self.cache)
            return bake.Layer(*self._unity[unity_finishes.catalog_names().index(value)])
        if kind == 'aux':
            parent = self.layer(value)
            aux = np.zeros_like(parent.base) if parent.aux is None else parent.aux
            return bake.Layer(aux, np.zeros_like(parent.normal))
        if kind == 'finish':
            origin, settings = value
            return bake.finished_layer(self.layer(origin), settings, origin.startswith(_UNITY))
        name, material = value
        return bake.model_layer(self.cache, self.glb(name), name, material, label)

    def high(self, label):
        """(lado, camada) da versão acima de 1024, ou None."""
        kind = self.parse(label)
        if not kind or kind[0] != 'model':
            return None
        name, material = kind[1]
        glb = self.glb(name)
        side = glb.high_material_side(material)
        return (side, glb.material(material, side)) if side else None

    def paths(self, label):
        """Arquivos cuja troca muda a camada, sem abrir nenhum."""
        kind = self.parse(label)
        if kind is None:
            return ()
        kind, value = kind
        if kind == 'builtin':
            if value == 2:
                return (evidence.SERIF.resolve(), evidence.SANS.resolve())
            trama = inspect.getmodule(grain)._TRAMA_MATERIAL
            return tuple(path.resolve() for path in scans.files(trama)) if value > 2 else ()
        if kind in ('procedural', 'detail'):
            name = value if kind == 'procedural' else value[0]
            spec = self.materials[name]
            files = [bake.SCENE_DIR / 'scene.json']
            if 'scan' in spec:
                files += scans.files(spec)
                if kind == 'detail':
                    files.append(scans.ROOT / f"{spec['scan']['file']}_altura.png")
            return tuple(path.resolve() for path in files)
        if kind == 'unity':
            group = next(group.key for group in unity_finishes.GROUPS
                         if any(_UNITY + variant.label == value for variant in group.variants))
            return tuple(path.resolve() for path in _unity_files(group))
        if kind == 'aux':
            return self.paths(value)
        if kind == 'finish':
            return self.paths(value[0])
        return ((project.MODELS / value[0]).resolve(),)


def _unity_files(group):
    return [path for path in unity_finishes.source_files() if path.name.rsplit('_', 1)[0] == group]


class Atlas:
    """Tabela de camadas de um pacote carregado, acumulando o que mudar até `block()`. Não altera `index`."""

    def __init__(self, index, materials=None, cache=None):
        self.names = list(index['layers'])
        stamps = index.get('stamps') or []
        self.stamps = [*stamps, *[None]*(len(self.names)-len(stamps))]
        self.aliases = dict(index.get('aliases', {}))  # Rótulo de modelo que usa a camada de outro.
        self.contents = dict(index.get('contents', {}))  # Resumo do material de modelo: ID dividido por conteúdo.
        self.recipes = dict(index.get('recipes', {}))
        self.catalog = Catalog(materials, cache, self.recipes)
        self.fresh = set()  # IDs que o próximo bloco leva.
        self._ids = {}
        for ident, label in enumerate(self.names):
            self._ids.setdefault(label, ident)

    def fields(self):
        """Chaves do índice que o atlas possui: funda com `dict(index, **atlas.fields())`."""
        return dict(layers=list(self.names), stamps=list(self.stamps), aliases=dict(self.aliases),
                    contents=dict(self.contents), recipes=dict(self.recipes))

    def find(self, label):
        return self._ids.get(label)

    def add(self, label):
        """ID do rótulo; acrescenta a camada no fim quando ele é novo."""
        ident = self._ids.get(label)
        if ident is None:
            if len(self.names) >= MAX_IDS:
                raise ValueError(f'mais de {MAX_IDS} materiais no atlas; próximo: {label}')
            stamp = self.catalog.stamp(label)
            ident = self._ids[label] = len(self.names)
            self.names.append(label)
            self.stamps.append(stamp)
            self.fresh.add(ident)
        return ident

    def material(self, name):
        """ID do material procedural `name`, acrescentado com as páginas 2K dele se ainda não estiver no atlas."""
        ident = self._ids.get(_PROCEDURAL + name)
        if ident is None:
            if name not in self.catalog.materials:
                raise ValueError(f'material desconhecido: {name}')
            ident = self.add(_PROCEDURAL + name)
            self._add_pages(name)
        return ident

    def add_aux(self, parent):
        """ID da camada auxiliar da camada `parent`, que passa a apontar para ela."""
        label = _AUXILIARY + self.names[parent]
        if (ident := self._ids.get(label)) is None:
            ident = self.add(label)
            self.fresh.add(parent)
        return ident

    def model(self, label, shared, stamp):
        """ID da camada do material de modelo `label`, cujo resumo atual é `stamp`.

        `shared` identifica o conteúdo que outros modelos podem dividir, ou None. Conteúdo novo troca a camada do
        próprio rótulo; se outro modelo ainda usa a antiga, este ganha um ID novo e o outro fica como está."""
        ident = self.aliases.get(label)
        if ident is None:
            ident = self._ids.get(label)
        if ident is None and shared is not None and (found := self.contents.get(shared)) is not None:
            if self.stamps[found] in (None, stamp):
                ident = found
        if ident is not None and self.stamps[ident] not in (None, stamp):
            others = [other for other in self.labels(ident) if other != label]
            if all(self.catalog.stamp(other) == stamp for other in others):
                self._replace(ident, stamp)
            else:
                ident = None
        if ident is None:
            name, number = label, 1
            while name in self._ids:
                number += 1
                name = f'{label} #{number}'
            ident = self.add(name)
        self.aliases[label] = ident
        if shared is not None:
            self.contents[shared] = ident
        return ident

    def labels(self, ident):
        """Rótulos cujas fontes a camada `ident` mostra."""
        name = self.names[ident]
        found = [name] if self.aliases.get(name, ident) == ident else []
        found += [label for label, at in self.aliases.items() if at == ident and label != name]
        return found

    def sources(self):
        """{arquivo absoluto: rótulos que o usam}, para vigiar trocas."""
        found = {}
        for ident in range(len(self.names)):
            for label in self.labels(ident):
                for path in self.catalog.paths(label):
                    found.setdefault(path, []).append(label)
        return {path: tuple(labels) for path, labels in found.items()}

    def refresh(self, paths=None):
        """Marca as camadas cujo conteúdo mudou e devolve os IDs delas; o ID nunca muda.

        Com `paths`, só olha as camadas desses arquivos, mesmo as de um pacote sem resumos; sem eles, compara o
        resumo de todas as que têm um. Arquivo ausente conserva a camada. Uma camada dividida em que só um dos
        modelos mudou fica: quem refaz a casa dele separa os dois."""
        self.catalog.reload()
        wanted = None if paths is None else {Path(path).resolve() for path in paths}
        changed = set()
        for ident in range(len(self.names)):
            previous = self.stamps[ident]
            if wanted is None and previous is None:
                continue
            labels = self.labels(ident)
            if wanted is not None and not any(wanted.intersection(self.catalog.paths(label)) for label in labels):
                continue
            stamps = [self.catalog.stamp(label) for label in labels]
            if previous is not None and previous in stamps:
                continue
            stamp = next((stamp for stamp in stamps if stamp is not None), None)
            if stamp is None:
                continue
            self._replace(ident, stamp)
            changed.add(ident)
            if self.names[ident].startswith(_PROCEDURAL):
                self._add_pages(self.names[ident].removeprefix(_PROCEDURAL))
        return changed

    def _replace(self, ident, stamp):
        self.stamps[ident] = stamp
        self.fresh.add(ident)
        for content in [content for content, at in self.contents.items() if at == ident]:
            del self.contents[content]

    def _page_sources(self, name):
        return dict(bake._detail_groups(self.catalog.materials, {name})).get(name, ())

    def _run(self, sources):
        """Primeiro ID do grupo de páginas 2K das fontes, ou None."""
        labels = [f'{_DETAIL}{name} {i}' for name in sources for i in range(4)]
        start = self._ids.get(labels[0])
        while start is not None:
            if self.names[start:start+len(labels)] == labels:
                return start
            start = next((i for i in range(start+1, len(self.names)) if self.names[i] == labels[0]), None)
        return None

    def _add_pages(self, name):
        sources = self._page_sources(name)
        if not sources or self._run(sources) is not None:
            return
        if len(self.names) + 4*len(sources) > MAX_IDS:
            raise ValueError(f'Atlas sem espaço para as {4*len(sources)} páginas 2K de {name}')
        for source in sources:
            for i in range(4):
                label = f'{_DETAIL}{source} {i}'
                stamp = self.catalog.stamp(label)
                self._ids.setdefault(label, len(self.names))
                self.fresh.add(len(self.names))
                self.names.append(label)
                self.stamps.append(stamp)
        self.fresh.add(self._ids[_PROCEDURAL + name])

    def detail(self, ident):
        """(primeira, quantas) das páginas 2K ou da camada auxiliar que a camada `ident` usa; (0, 0) sem nenhuma."""
        label = self.names[ident]
        if (aux := self._ids.get(_AUXILIARY + label)) is not None:
            return aux, 1
        if label.startswith(_PROCEDURAL):
            name = label.removeprefix(_PROCEDURAL)
        elif label.startswith(_FINISH) and label in self.recipes and not self.recipes[label][1]:
            name = label.removeprefix(_FINISH).split('@')[0]
        else:
            return 0, 0
        sources = self._page_sources(name)
        first = self._run(sources) if sources else None
        return (0, 0) if first is None else (first, 4*len(sources))

    def pages(self):
        """{ID: (primeira página 2K, quantas)} do atlas inteiro."""
        found = {}
        for ident, label in enumerate(self.names):
            if label.startswith((_PROCEDURAL, _FINISH)):
                group = self.detail(ident)
                if group[1] > 1:
                    found[ident] = group
        return found

    def block(self, library=LIBRARY):
        """Bloco TXL1 das camadas novas ou trocadas desde o último bloco, ou b''."""
        entries = {}
        for ident in sorted(self.fresh):
            label = self.names[ident]
            layer = self.catalog.layer(label)
            if layer is None:
                raise ValueError(f'camada sem fonte para refazer: {label}')
            maps = [bake.compress(self.catalog.cache, library, label, attr, getattr(layer, attr))
                    for attr in ('base', 'normal')]
            high = self.catalog.high(label)
            if high:
                maps += [bake.compress(self.catalog.cache, library, f'{label}/{high[0]}', attr,
                                       getattr(high[1], attr)) for attr in ('base', 'normal')]
            entries[ident] = Entry(high[0] if high else 0, self.detail(ident), b''.join(maps))
        if not entries:
            return b''
        block = encode(len(self.names), entries)
        self.fresh.clear()
        return block
