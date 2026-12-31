"""Resultados de etapas do preparo, guardados pelo conteúdo do que entrou nelas.

Cada arquivo se chama pelo SHA-256 das entradas e do código. Mudou uma entrada, muda o nome: nada é
invalidado no lugar. Linhas de execução e processos podem dividir a pasta: a gravação é atômica, cada
leitura devolve matrizes só de quem leu, e um arquivo estragado conta como ausente.
"""
import hashlib
import json
import math
import os
from pathlib import Path
import re
import stat
import struct
import time

import numpy as np
import PIL

import artifact_cache
import bake
import project

FORMAT = 1
LIMIT = 2 << 30     # Bytes em disco. Na memória nada fica retido.
ABANDONED = 3600    # Segundos até uma gravação interrompida ser removida.
CHECK = 32          # SHA-256 no fim do arquivo.
PARTS = {'': '.bin'}
_KEY = re.compile(r'[0-9a-f]{64}\Z')
_ENTRY = re.compile(r'([0-9a-f]{64})\.bin\Z')
_TEMP = re.compile(r'\.[0-9a-f]{64}\.bin\.[a-z0-9_]{8}\Z')


def project_directory(scope):
    return project.BUILD / {'model-stages': 'dev/modelos', 'cast-stages': 'dev/elenco/etapas'}[scope]


def _feed(key, value):
    """Soma um valor à chave com tipo e tamanho, para sequências diferentes nunca coincidirem."""
    if isinstance(value, np.generic):
        value = value.item()
    if isinstance(value, np.ndarray):
        key.update(b'a' + bake.encode((value.shape, value.dtype.descr)))
        key.update(_raw(value))
    elif isinstance(value, (bytes, memoryview)):
        key.update(b'b' + struct.pack('<Q', len(value)))
        key.update(value)
    elif isinstance(value, (tuple, list)):
        key.update(b'l' + struct.pack('<Q', len(value)))
        for item in value:
            _feed(key, item)
    elif isinstance(value, Path):  # Vale o que o arquivo contém, e não onde ele está.
        with value.open('rb') as file:
            key.update(b'f' + hashlib.file_digest(file, 'sha256').digest())
    elif value is None or isinstance(value, (bool, int, float, str)):
        text = repr(value).encode('utf-8')
        key.update(b's' + struct.pack('<Q', len(text)) + text)
    else:
        raise TypeError(f'{type(value).__name__} não pode identificar uma etapa')


def _raw(array):
    return np.ascontiguousarray(array).reshape(-1).view(np.uint8)


def _remove(path):
    try:
        path.unlink(missing_ok=True)
    except PermissionError:
        pass  # No Windows, outra linha está lendo o arquivo; ele sai na próxima limpeza.


class _InvalidTable(ValueError):
    def __init__(self, key):
        self.key = key


def _table(file):
    """Lê somente o rodapé e confere os limites de todas as matrizes."""
    file.seek(0, os.SEEK_END)
    length = file.tell()
    if length < CHECK + 4:
        raise ValueError('truncated')
    file.seek(length - CHECK - 4)
    size, = struct.unpack('<I', file.read(4))
    if size > 8 * 1024 * 1024:
        raise ValueError('table too large')
    end = length - CHECK - 4 - size
    if end < 0:
        raise ValueError('truncated')
    file.seek(end)
    raw = file.read(size)
    if len(raw) != size:
        raise ValueError('truncated')
    table = json.loads(raw)
    owner = isinstance(table, dict) and table.get('owner') == 'stage-v1'
    if owner:
        key = table.get('key')
        rows = table.get('arrays')
    elif isinstance(table, list):
        key, rows = None, table
    else:
        raise ValueError('foreign')
    try:
        if owner and (not isinstance(key, str) or not _KEY.fullmatch(key)):
            raise ValueError('invalid key')
        if not isinstance(rows, list):
            raise ValueError('invalid arrays')
        arrays = []
        for row in rows:
            if not isinstance(row, list) or len(row) != 3:
                raise ValueError('invalid array')
            dtype, shape, start = row
            if not isinstance(dtype, str) or not isinstance(shape, list) or any(type(n) is not int or n < 0 for n in shape):
                raise ValueError('invalid shape')
            dtype = np.dtype(dtype)
            if dtype.hasobject or dtype.fields or dtype.itemsize == 0 or type(start) is not int or start < 0:
                raise ValueError('invalid dtype or offset')
            stop = start + math.prod(shape) * dtype.itemsize
            if stop > end:
                raise ValueError('array outside payload')
            arrays.append((dtype, tuple(shape), start, stop))
    except (TypeError, ValueError, OverflowError) as error:
        raise _InvalidTable(key) from error
    return key, arrays, length


def inspect_entry(file, part, filename, expected_key=None, *, verify=False):
    """Inspeciona a estrutura e, quando pedido, a soma dos bytes sem reter o payload."""
    result = dict(state='foreign', reason='unrecognized', owned=False, stored_key=None)
    if part != '' or not _ENTRY.fullmatch(Path(filename).name):
        return result
    try:
        key, arrays, length = _table(file)
    except _InvalidTable as error:
        if isinstance(error.key, str) and _KEY.fullmatch(error.key) and error.key != Path(filename).stem:
            result.update(reason='key_changed', stored_key=error.key)
        else:
            result.update(state='corrupt', reason='structure',
                          owned=error.key == Path(filename).stem, stored_key=error.key)
        return result
    except (ValueError, TypeError, OverflowError, UnicodeError, struct.error):
        return result
    if key is not None and key != Path(filename).stem:
        result.update(reason='key_changed', stored_key=key)
        return result
    result.update(state='valid', reason='structure', owned=key == Path(filename).stem, stored_key=key)
    if verify:
        file.seek(0)
        check = hashlib.sha256()
        remaining = length - CHECK
        while remaining:
            block = file.read(min(remaining, 1024 * 1024))
            if not block:
                result.update(state='corrupt', reason='truncated')
                return result
            check.update(block)
            remaining -= len(block)
        if file.read(CHECK) != check.digest():
            result.update(state='corrupt', reason='checksum')
            return result
    if expected_key is not None:
        if (key if key is not None else Path(filename).stem) != expected_key:
            result.update(state='miss', reason='key_changed')
        elif verify:
            result.update(state='hit', reason='match')
    return result


class StageStore:
    def __init__(self, directory, code, limit=LIMIT):
        self.directory, self.code, self.limit = Path(directory), code, limit
        self.directory.mkdir(parents=True, exist_ok=True)

    def _path(self, key):
        return self.directory / f'{key}.bin'

    def key(self, stage, *inputs):
        key = hashlib.sha256()
        _feed(key, (FORMAT, np.__version__, PIL.__version__, self.code, stage, inputs))
        return key.hexdigest()

    def load(self, key):
        """Matrizes guardadas em `key`, livres para alterar; None se faltam ou não estão inteiras."""
        path = self._path(key)
        with artifact_cache.activity(self.directory):
            try:
                with path.open('rb') as file:
                    stored_key, rows, length = _table(file)
                    if stored_key not in (None, key):
                        return None
                    file.seek(0)
                    data = np.empty(length, dtype=np.uint8)
                    if file.readinto(data) != length:
                        return None
                    view = memoryview(data)
                    if hashlib.sha256(view[:-CHECK]).digest() != view[-CHECK:]:
                        return None
                    arrays = [data[start:stop].view(dtype).reshape(shape) for dtype, shape, start, stop in rows]
                    os.utime(path)
                    return arrays
            except (OSError, ValueError, TypeError, OverflowError, struct.error):
                return None

    def save(self, key, arrays):
        path, check, table, end = self._path(key), hashlib.sha256(), [], 0
        with artifact_cache.activity(self.directory), bake.staged(path) as file:
            def put(data):
                check.update(data)
                file.write(data)

            for array in arrays:
                array = np.ascontiguousarray(array)
                if array.dtype.names:
                    raise TypeError('matriz com campos precisa ser guardada como bytes')
                if array.dtype.hasobject:
                    raise TypeError('matriz com objetos não pode ser guardada')
                table.append((array.dtype.str, array.shape, end))
                put(_raw(array))
                put(bytes(-array.nbytes % 64))  # Cada matriz começa alinhada.
                end += -(-array.nbytes // 64) * 64
            text = bake.encode(dict(owner='stage-v1', key=key, arrays=table))
            put(text + struct.pack('<I', len(text)))
            file.write(check.digest())
            try:
                bake.replace(file, path)
            except PermissionError:
                if not path.is_file():  # No Windows, outra linha já gravou e está lendo este mesmo conteúdo.
                    raise

    def trim(self):
        """Tira os menos usados até caber em `limit` e as gravações que um processo morto deixou."""
        entries, now = [], time.time()
        with artifact_cache.activity(self.directory):
            for path in self.directory.iterdir():
                try:
                    info = path.stat(follow_symlinks=False)
                    if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
                        continue
                    if _TEMP.fullmatch(path.name):
                        if now - info.st_mtime > ABANDONED:
                            _remove(path)
                    elif _ENTRY.fullmatch(path.name):
                        fd = os.open(path, os.O_RDONLY | getattr(os, 'O_NOFOLLOW', 0))
                        with os.fdopen(fd, 'rb') as file:
                            inspection = inspect_entry(file, '', path.name)
                        if inspection['state'] == 'valid':
                            entries.append((info.st_mtime_ns, info.st_size, path,
                                            inspection['stored_key'] is None))
                except OSError:
                    continue
            total = sum(size for _, size, _, _ in entries)
            for _, size, path, legacy in sorted(entries):
                if total <= self.limit:
                    break
                if legacy:
                    try:
                        info = path.stat(follow_symlinks=False)
                        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
                            continue
                        fd = os.open(path, os.O_RDONLY | getattr(os, 'O_NOFOLLOW', 0))
                        with os.fdopen(fd, 'rb') as file:
                            inspection = inspect_entry(file, '', path.name, path.stem, verify=True)
                        if inspection['state'] != 'hit' or inspection['stored_key'] is not None:
                            continue
                    except OSError:
                        continue
                _remove(path)
                total -= size
