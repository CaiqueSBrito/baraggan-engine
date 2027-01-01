"""Compila as sondas C++ dos testes.

O objeto de cada fonte fica em `engine/build/dev/sondas` e serve a todos os testes. Só é refeito quando muda o comando, a
fonte ou o conteúdo de algum arquivo que ela inclui.
"""
from concurrent.futures import ThreadPoolExecutor
from host import WINDOWS, lock_file
from functools import lru_cache
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile
import time
import unittest

ENGINE = Path(__file__).resolve().parents[1]
BUILD = ENGINE / 'build'
SDK = Path.home() / '.local/share/vigilia-sdk'
_STORE = BUILD / 'dev' / 'sondas'
_WORKERS = 4  # Cada compilação chega perto de 1 GB.
_UNUSED = 14 * 86400  # Segundos sem uso até um objeto ser apagado.


def environment():
    if WINDOWS:
        return os.environ.copy()
    path = f'{SDK}/usr/bin:{SDK}/tool/cmake/data/bin:{os.environ["PATH"]}'
    return os.environ | dict(PATH=path, LD_LIBRARY_PATH=f'{SDK}/usr/lib/x86_64-linux-gnu')


def _split(text):
    return shlex.split(re.sub(r'\\(?![ "])', '/', text) if WINDOWS else text)


def template(target, env):
    """Comando que o ninja usa para `target`, sem as saídas, a fonte e as dependências; pula o teste se não há build."""
    if not (BUILD / 'build.ninja').exists() or not shutil.which('ninja', path=env['PATH']):
        raise unittest.SkipTest('engine/build não existe ou falta o ninja: sem comando de compilação')
    found = subprocess.run(['ninja', '-t', 'commands', target], cwd=BUILD, env=env, capture_output=True, text=True)
    if found.returncode:
        raise unittest.SkipTest(f'a build não descreve {target}: {found.stderr.strip()}')
    command = _split(found.stdout.splitlines()[-1])
    for flag, extra in (('-MT', 1), ('-MF', 1), ('-o', 1), ('-c', 1), ('-MD', 0)):
        if flag in command:
            at = command.index(flag)
            del command[at:at + 1 + extra]
    return command


def compile_all(folder, jobs, env):
    """Compila cada par (comando, fonte) e devolve os objetos, postos em `folder`, na mesma ordem."""
    folder.mkdir(exist_ok=True)

    def one(item):
        number, (command, source) = item
        target = folder / f'{number}-{Path(source).stem}.o'
        _object([*map(str, command)], ENGINE / source, target, env)
        return target
    with ThreadPoolExecutor(_WORKERS) as pool:
        return list(pool.map(one, enumerate(jobs)))


@lru_cache(None)
def _digest(path):
    try:
        return hashlib.blake2b(Path(path).read_bytes(), digest_size=16).hexdigest()
    except OSError:
        return None


def _object(command, source, target, env):
    if tempfile.gettempdir() in ' '.join([*command, str(source)]):  # Fonte que só existe neste teste.
        subprocess.run([*command, '-c', source, '-o', target], cwd=BUILD, env=env, check=True)
        return
    compiler = Path(shutil.which(command[0], path=env['PATH'])).stat()
    key = json.dumps([command, str(source), compiler.st_mtime_ns, compiler.st_size])
    slot = _STORE / hashlib.blake2b(key.encode(), digest_size=16).hexdigest()
    _STORE.mkdir(parents=True, exist_ok=True)
    kept, used = slot.with_suffix('.o'), slot.with_suffix('.json')
    with slot.with_suffix('.lock').open('w') as lock:
        lock_file(lock)  # Dois testes ao mesmo tempo compilam a mesma fonte uma vez só.
        try:
            fresh = kept.exists() and all(_digest(path) == digest for path, digest in json.loads(used.read_text()).items())
        except (OSError, ValueError):
            fresh = False
        if not fresh:
            began = time.time_ns()
            used.unlink(missing_ok=True)
            listing = slot.with_suffix('.d')
            subprocess.run([*command, '-MD', '-MF', listing, '-c', source, '-o', kept], cwd=BUILD, env=env, check=True)
            # No Windows, o caminho também tem `:`.
            names = listing.read_text(encoding='utf-8').split('.o:', 1)[1].replace('\\\n', ' ')
            paths = [str(BUILD / path) for path in _split(names)]
            listing.unlink()
            if all(os.stat(path).st_mtime_ns < began for path in paths):  # Mudou no meio: não se sabe o que entrou.
                used.write_text(json.dumps({path: _digest(path) for path in paths}))
            _discard()
        os.utime(kept)
        shutil.copyfile(kept, target)


def _discard():
    for old in _STORE.glob('*.o'):
        try:
            if time.time() - old.stat().st_mtime > _UNUSED:
                for suffix in ('.json', '.o'):
                    old.with_suffix(suffix).unlink(missing_ok=True)
        except FileNotFoundError:
            pass  # Outro teste apagou primeiro.
