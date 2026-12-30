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
import struct
import time

import numpy as np
import PIL

import bake

FORMAT = 1
LIMIT = 2 << 30     # Bytes em disco. Na memória nada fica retido.
ABANDONED = 3600    # Segundos até uma gravação interrompida ser removida.
CHECK = 32          # SHA-256 no fim do arquivo.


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
        try:
            with path.open('rb') as file:
                data = np.empty(os.fstat(file.fileno()).st_size, dtype=np.uint8)
                read = file.readinto(data)
            os.utime(path)  # A limpeza começa pelos que ninguém usa há mais tempo.
        except (FileNotFoundError, PermissionError):
            return None
        if read != len(data) or read < CHECK + 4 or hashlib.sha256(data[:-CHECK]).digest() != data[-CHECK:].tobytes():
            return None
        end = len(data) - CHECK - 4
        size, = struct.unpack_from('<I', data, end)
        arrays = []
        for dtype, shape, start in json.loads(data[end - size:end].tobytes()):
            stop = start + math.prod(shape) * np.dtype(dtype).itemsize
            arrays.append(data[start:stop].view(dtype).reshape(shape))
        return arrays

    def save(self, key, arrays):
        path, check, table, end = self._path(key), hashlib.sha256(), [], 0
        with bake.staged(path) as file:
            def put(data):
                check.update(data)
                file.write(data)

            for array in arrays:
                array = np.ascontiguousarray(array)
                if array.dtype.names:
                    raise TypeError('matriz com campos precisa ser guardada como bytes')
                table.append((array.dtype.str, array.shape, end))
                put(_raw(array))
                put(bytes(-array.nbytes % 64))  # Cada matriz começa alinhada.
                end += -(-array.nbytes // 64) * 64
            text = bake.encode(table)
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
        for path in list(self.directory.iterdir()):
            try:
                info = path.stat()
            except FileNotFoundError:
                continue
            if path.name.startswith('.'):
                if now - info.st_mtime > ABANDONED:
                    _remove(path)
            elif path.suffix == '.bin':
                entries.append((info.st_mtime_ns, info.st_size, path))
        total = sum(size for _, size, _ in entries)
        if total <= self.limit:
            return
        for _, size, path in sorted(entries):
            if total <= self.limit:
                break
            _remove(path)
            total -= size
