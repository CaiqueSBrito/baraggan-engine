"""Arquivos e processos locais da instalação da Baraggan."""
import os
from pathlib import Path
import sys

WINDOWS = os.name == 'nt'
ENGINE_EXE = 'vigilia-engine.exe' if WINDOWS else 'vigilia-engine'
MENU_EXE = 'umbra-menu.exe' if WINDOWS else 'umbra-menu'
DAYLIGHT = 'daylight.dll' if WINDOWS else 'libdaylight.so'
ENGINE = Path(__file__).resolve().parents[1]
RUN = ENGINE / ('run.cmd' if WINDOWS else 'run')
# Não passar argumentos de projetos por cmd.exe nos subprocessos.
LAUNCH = [sys.executable, '-X', 'utf8', str(ENGINE / 'scene' / 'launch.py')] if WINDOWS else [str(RUN)]

if WINDOWS:
    import ctypes as ct
    from ctypes import wintypes as wt
    import msvcrt

    class Overlapped(ct.Structure):
        _fields_ = [('internal', ct.c_size_t), ('high', ct.c_size_t), ('offset', ct.c_uint64), ('event', wt.HANDLE)]

    _kernel = ct.WinDLL('kernel32', use_last_error=True)
    _kernel.LockFileEx.argtypes = (wt.HANDLE, wt.DWORD, wt.DWORD, wt.DWORD, wt.DWORD, ct.POINTER(Overlapped))
    _kernel.UnlockFileEx.argtypes = (wt.HANDLE, wt.DWORD, wt.DWORD, wt.DWORD, ct.POINTER(Overlapped))
else:
    import fcntl


def ram():
    status = (ct.c_ulonglong * 8)()
    status[0] = ct.sizeof(status)
    _kernel.GlobalMemoryStatusEx(ct.byref(status))
    return status[2], status[1]


def memory():
    """Bytes disponíveis e pico do processo de preparo, sem exigir psutil na distribuição."""
    if WINDOWS:
        counters = (ct.c_size_t * 10)()
        counters[0] = ct.sizeof(counters)
        ct.windll.psapi.GetProcessMemoryInfo(ct.c_void_p(-1), ct.byref(counters), ct.sizeof(counters))
        return ram()[0], counters[1]
    import resource
    with open('/proc/meminfo') as stream:
        available = next(int(line.split()[1]) for line in stream if line.startswith('MemAvailable:'))
    return available * 1024, resource.getrusage(resource.RUSAGE_SELF).ru_maxrss * 1024


def lock_file(file):
    if WINDOWS:
        fd = file if isinstance(file, int) else file.fileno()
        # Handles síncronos: espera até obter a trava, mesmo em arquivo vazio.
        if not _kernel.LockFileEx(msvcrt.get_osfhandle(fd), 2, 0, 1, 0, ct.byref(Overlapped())):
            raise ct.WinError(ct.get_last_error())
    else:
        fcntl.flock(file, fcntl.LOCK_EX)


def try_lock_file(file):
    """Para descartar preparos interrompidos sem esperar por outra publicação."""
    if WINDOWS:
        if _kernel.LockFileEx(msvcrt.get_osfhandle(file.fileno()), 3, 0, 1, 0, ct.byref(Overlapped())):
            return True
        if ct.get_last_error() == 33:  # ERROR_LOCK_VIOLATION
            return False
        raise ct.WinError(ct.get_last_error())
    try:
        fcntl.flock(file, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        return False
    return True


def unlock_file(file):
    if WINDOWS:
        fd = file if isinstance(file, int) else file.fileno()
        if not _kernel.UnlockFileEx(msvcrt.get_osfhandle(fd), 0, 1, 0, ct.byref(Overlapped())):
            raise ct.WinError(ct.get_last_error())
    else:
        fcntl.flock(file, fcntl.LOCK_UN)


def directory_lock_fd(folder):
    if WINDOWS:
        return os.open(folder / '.baraggan.lock', os.O_CREAT | os.O_RDWR, 0o600)
    return os.open(folder, os.O_DIRECTORY)
