"""Inventário e remoção pontual de artefatos sob a trava do produtor."""
import errno
import hashlib
import json
import os
from contextlib import contextmanager
from pathlib import Path
import re
import stat

import host
from structure import Invalid


def _invalid(code, cause):
    return Invalid('cache', 'artefato', cause, 'Confira o cache e solicite uma nova prévia.', code=code)


@contextmanager
def activity(directory):
    directory = Path(directory)
    directory.mkdir(parents=True, exist_ok=True)
    if host.WINDOWS:
        yield
        return
    import fcntl
    fd = host.directory_lock_fd(directory)
    try:
        fcntl.flock(fd, fcntl.LOCK_SH)
        yield
    finally:
        os.close(fd)


def _supported():
    if host.WINDOWS or not all(hasattr(os, name) for name in ('O_NOFOLLOW', 'O_DIRECTORY', 'O_NONBLOCK')):
        raise _invalid('unsupported_cache_platform', 'plataforma sem abertura segura')
    if (os.open not in os.supports_dir_fd or os.stat not in os.supports_dir_fd
            or os.unlink not in os.supports_dir_fd or os.stat not in os.supports_follow_symlinks):
        raise _invalid('unsupported_cache_platform', 'plataforma sem operações por diretório')


def _open_dir(name, parent=None):
    try:
        return os.open(name, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=parent)
    except FileNotFoundError:
        raise
    except OSError as error:
        if error.errno in (errno.ELOOP, errno.ENOTDIR):
            raise _invalid('unsafe_cache_path', 'diretório inseguro') from error
        raise


@contextmanager
def _cache(root, directory):
    _supported()
    root, directory = Path(root), Path(directory)
    if not root.is_absolute() or not directory.is_absolute():
        raise _invalid('unsafe_cache_path', 'caminho não absoluto')
    root_name, cache_name = os.path.abspath(root), os.path.abspath(directory)
    try:
        relative = Path(cache_name).relative_to(root_name)
    except ValueError as error:
        raise _invalid('unsafe_cache_path', 'cache fora do projeto') from error
    if not relative.parts:
        raise _invalid('unsafe_cache_path', 'cache coincide com o projeto')
    fds = []
    try:
        try:
            fd = _open_dir('/')
            fds.append(fd)
            for name in Path(root_name).parts[1:]:
                fd = _open_dir(name, fd)
                fds.append(fd)
        except FileNotFoundError as error:
            raise _invalid('unsafe_cache_path', 'projeto inexistente') from error
        root_fd = fd
        root_stat = os.fstat(fd)
        for name in relative.parts:
            fd = _open_dir(name, fd)
            fds.append(fd)
        yield fd, root_name, cache_name, root_stat, root_fd, fds
    finally:
        for fd in reversed(fds):
            os.close(fd)


def _parts(parts, entry):
    if not isinstance(entry, str):
        raise _invalid('unsafe_cache_path', 'identificador inválido')
    path = entry.split('/')
    if len(path) == 1:
        part, name = '', path[0]
    elif len(path) == 2:
        part, name = path
    else:
        raise _invalid('unsafe_cache_path', 'identificador inválido')
    suffix = parts.get(part)
    if suffix is None or not re.fullmatch(r'[0-9a-fA-F]{64}' + re.escape(suffix), name):
        raise _invalid('unsafe_cache_path', 'identificador inválido')
    return part, name


def _open_part(fd, part):
    return _open_dir(part, fd) if part else os.dup(fd)


def _open_file(fd, name):
    try:
        result = os.open(name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=fd)
    except FileNotFoundError:
        raise
    except OSError as error:
        if error.errno == errno.ELOOP:
            raise _invalid('unsafe_cache_path', 'entrada simbólica') from error
        raise
    if not stat.S_ISREG(os.fstat(result).st_mode):
        os.close(result)
        raise _invalid('unsafe_cache_path', 'entrada não regular')
    return result


def _identity(info):
    return [info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns, info.st_nlink]


def _token(root_name, cache_name, root_stat, cache_stat, entry, info, state):
    value = [root_name, cache_name, _identity(root_stat), _identity(cache_stat), entry, _identity(info), state]
    return hashlib.sha256(json.dumps(value, ensure_ascii=False, separators=(',', ':')).encode()).hexdigest()


def _record(fd, part, name, entry, inspect, expected_key=None):
    with os.fdopen(_open_file(fd, name), 'rb') as file:
        info = os.fstat(file.fileno())
        result = dict(id=entry, bytes=info.st_size)
        result.update(inspect(file, part, name, expected_key))
        return result, info


def inventory(root, directory, parts, inspect):
    entries = []
    try:
        with _cache(root, directory) as (fd, _, _, __, ___, ____):
            for part, suffix in parts.items():
                try:
                    sub = _open_part(fd, part)
                except FileNotFoundError:
                    continue
                try:
                    for name in os.listdir(sub):
                        if not re.fullmatch(r'[0-9a-fA-F]{64}' + re.escape(suffix), name):
                            continue
                        entry = f'{part}/{name}' if part else name
                        try:
                            record, _ = _record(sub, part, name, entry, inspect)
                        except (FileNotFoundError, Invalid):
                            continue
                        if record['state'] != 'foreign' and (record['state'] != 'corrupt' or record['owned']):
                            entries.append(record)
                finally:
                    os.close(sub)
    except FileNotFoundError:
        pass
    entries.sort(key=lambda item: item['id'])
    return dict(entries=entries, bytes=sum(item['bytes'] for item in entries), count=len(entries))


@contextmanager
def _build_lock(root_fd):
    import fcntl
    try:
        directory = _open_dir('.umbra', root_fd)
    except FileNotFoundError:
        yield
        return
    try:
        try:
            lock = os.open('.build.lock', os.O_RDWR | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=directory)
        except FileNotFoundError:
            yield
            return
        except OSError as error:
            if error.errno == errno.ELOOP:
                raise _invalid('unsafe_cache_path', 'trava de preparo simbólica') from error
            raise
        try:
            if not stat.S_ISREG(os.fstat(lock).st_mode):
                raise _invalid('unsafe_cache_path', 'trava de preparo não regular')
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError as error:
                raise _invalid('cache_busy', 'preparo em andamento') from error
            yield
        finally:
            os.close(lock)
    finally:
        os.close(directory)


def selection(root, directory, parts, inspect, entry, *, expected_key=None, confirm=None, clean=False):
    part, name = _parts(parts, entry)
    try:
        with _cache(root, directory) as (fd, root_name, cache_name, root_stat, root_fd, ancestors):
            if clean and confirm is not None:
                import fcntl
                try:
                    fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                except BlockingIOError as error:
                    raise _invalid('cache_busy', 'cache em uso') from error
            sub = _open_part(fd, part)
            try:
                with os.fdopen(_open_file(sub, name), 'rb') as file:
                    info = os.fstat(file.fileno())
                    result = dict(id=entry, bytes=info.st_size)
                    result.update(inspect(file, part, name, expected_key))
                    if not clean:
                        return result
                    if not result.get('owned') or info.st_nlink != 1:
                        raise _invalid('unsafe_cache_path', 'entrada não pertence exclusivamente ao cache')
                    token = _token(root_name, cache_name, root_stat, os.fstat(fd), entry, info, result['state'])
                    result.update(token=token, preview=True, removed=False)
                    if confirm is not None:
                        if confirm != token:
                            raise _invalid('stale_selection', 'prévia desatualizada')
                        with _build_lock(root_fd):
                            with _cache(root_name, cache_name) as (current_fd, _, _, _, _root_fd, current_ancestors):
                                current_sub = _open_part(current_fd, part)
                                try:
                                    pairs = [(os.fstat(old), os.fstat(new))
                                             for old, new in zip(ancestors, current_ancestors)]
                                    pairs.append((os.fstat(sub), os.fstat(current_sub)))
                                    for old, new in pairs:
                                        if (old.st_dev, old.st_ino) != (new.st_dev, new.st_ino):
                                            raise _invalid('unsafe_cache_path', 'ancestral do cache substituído')
                                    try:
                                        current = os.stat(name, dir_fd=current_sub, follow_symlinks=False)
                                    except FileNotFoundError as error:
                                        raise _invalid('stale_selection', 'entrada substituída') from error
                                    if _identity(current) != _identity(info):
                                        raise _invalid('stale_selection', 'entrada substituída')
                                    os.unlink(name, dir_fd=current_sub)
                                finally:
                                    os.close(current_sub)
                        result.update(preview=False, removed=True)
                    return result
            finally:
                os.close(sub)
    except FileNotFoundError as error:
        if clean:
            raise _invalid('stale_selection', 'entrada inexistente') from error
        return dict(id=entry, bytes=0, state='missing', reason='missing', owned=False)
