"""Transportes locais e propriedade dos processos usados pela autoria."""
import hashlib
import os
import signal
import socket
import subprocess
import sys
import time

from host import WINDOWS

LIVE_PIPE_ENV = 'VIGILIA_LIVE_PIPE'


def finish_window(process, timeout=5):
    """Dá à janela tempo de sair pelo canal, sem depender indefinidamente dela."""
    try:
        return process.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        process.terminate()
    try:
        return process.wait(timeout=2)
    except subprocess.TimeoutExpired:
        process.kill()
        return process.wait(timeout=2)


def launch_channel(command, option, *, env=None):
    """Lança a janela; env é o ambiente inteiro do processo, ou None para herdar."""
    parent, child = socket.socketpair()
    process = None
    try:
        with child:
            if WINDOWS:
                process = subprocess.Popen([*command, option, 'bootstrap'], stdin=subprocess.PIPE, bufsize=0, env=env)
                with process.stdin as bootstrap:
                    _write_all(bootstrap, child.share(process.pid))
            else:
                fd = child.fileno()
                process = subprocess.Popen([*command, option, str(fd)], pass_fds=(fd,), env=env)
        return parent, process
    except BaseException:
        parent.close()
        if process is not None:
            finish_window(process, timeout=0)
        raise


def _write_all(pipe, data):
    pending = memoryview(data)
    while pending:
        written = pipe.write(pending)
        if not written:
            raise BrokenPipeError('Bootstrap do processo incompleto')
        pending = pending[written:]


# O auxiliar não executa o comando enquanto não estiver no Job; stdin do comando
# fica válido, inclusive para a passagem de --live-fd pelo lançador de ocorrências.
_JOB_BOOTSTRAP = '''\
import sys
if sys.stdin.buffer.read(1) != b"\\x01":
    sys.exit("Admissão do processo no Job interrompida")
import os
import subprocess
with subprocess.Popen(sys.argv[1:], stdin=subprocess.DEVNULL) as child:
    for stream in (sys.stdout, sys.stderr):
        if stream is not None:
            os.close(stream.fileno())
    sys.stdout = sys.__stdout__ = sys.stderr = sys.__stderr__ = None
    sys.exit(child.wait())
'''


def launch_tree(command, **options):
    if not WINDOWS:
        return subprocess.Popen(command, start_new_session=True, **options)
    job = _Job()
    process = None
    admitted = False
    try:
        process = subprocess.Popen([sys.executable, '-I', '-S', '-c', _JOB_BOOTSTRAP, *command],
                                   stdin=subprocess.PIPE, **options)
        with process.stdin as bootstrap:
            job.assign(process.pid)
            admitted = True
            _write_all(bootstrap, b'\x01')
        process._ipc_job = job
        return process
    except BaseException:
        if admitted:
            _close_job(process, job)
        else:
            job.close()
            if process is not None:
                finish_window(process, timeout=0)
        raise


def detach_tree(process):
    if WINDOWS:
        process._ipc_job.detach()


def _signal_group(pid, sig):
    try:
        os.killpg(pid, sig)
    except ProcessLookupError:
        return False
    return True


def _group_alive(pid):
    # Um descendente zumbi pode continuar no grupo até seu novo pai recolhê-lo,
    # mas não pode mais escrever no staging.
    with os.scandir('/proc') as entries:
        for entry in entries:
            if not entry.name.isdecimal():
                continue
            try:
                with open(f'{entry.path}/stat', 'rb') as stream:
                    fields = stream.read().rsplit(b')', 1)[1].split(None, 4)
            except (FileNotFoundError, ProcessLookupError, PermissionError):
                continue
            if int(fields[2]) == pid and fields[0] not in (b'Z', b'X'):
                return True
    return False


def close_tree(process, grace=3):
    """Termina os descendentes antes de devolver o controle a quem limpa o staging."""
    if WINDOWS:
        _close_job(process, process._ipc_job)
        return
    if _signal_group(process.pid, signal.SIGTERM):
        deadline = time.monotonic() + grace
        while True:
            process.poll()
            if not _group_alive(process.pid) or time.monotonic() >= deadline:
                _signal_group(process.pid, signal.SIGKILL)
                while _group_alive(process.pid):
                    time.sleep(0.02)
                break
            time.sleep(0.02)
    process.wait()


def _close_job(process, job):
    try:
        job.stop()
    finally:
        job.close()
        process.wait()


class EndpointAbsent(FileNotFoundError):
    pass


def exchange(address, packet, timeout, *, process=None):
    if WINDOWS:
        return _pipe_exchange(live_pipe_name(address), packet, time.monotonic() + timeout,
                              process._ipc_job if process is not None else None)
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
        client.settimeout(timeout)
        try:
            client.connect(os.fspath(address))
        except (FileNotFoundError, ConnectionRefusedError) as error:
            raise EndpointAbsent(str(address)) from error
        client.sendall(packet)
        data, _, flags, _ = client.recvmsg(131072)
        if flags & socket.MSG_TRUNC:
            raise ValueError('Resposta do canal de desenvolvimento excede 128 KiB')
        return data


def live_pipe_name(address):
    logical = os.path.normcase(os.path.realpath(address))
    key = hashlib.sha256(_current_sid() + b'\0' + os.fsencode(logical)).hexdigest()
    return rf'\\.\pipe\vigilia-live-{key}'


def user_key():
    return hashlib.sha256(_current_sid()).hexdigest()[:16] if WINDOWS else str(os.getuid())


if WINDOWS:
    import ctypes as c
    from ctypes import wintypes as w
    from functools import cache
    from weakref import finalize

    from host import Overlapped

    _kernel = c.WinDLL('kernel32', use_last_error=True)
    _security = c.WinDLL('advapi32', use_last_error=True)
    _INVALID_HANDLE = c.c_void_p(-1).value
    _IO_INCOMPLETE = 996
    _IO_PENDING = 997
    _MORE_DATA = 234
    _PIPE_BUSY = 231
    _PIPE_CLOSED = (109, 232, 233)
    _KILL_ON_JOB_CLOSE = 0x2000

    def _api(dll, name, result, *arguments):
        function = getattr(dll, name)
        function.restype = result
        function.argtypes = arguments
        return function

    class _JobBasicLimits(c.Structure):
        _fields_ = [('process_time', c.c_int64), ('job_time', c.c_int64), ('flags', w.DWORD),
                    ('min_working_set', c.c_size_t), ('max_working_set', c.c_size_t),
                    ('active_process_limit', w.DWORD), ('affinity', c.c_size_t),
                    ('priority', w.DWORD), ('scheduling', w.DWORD)]

    class _JobLimits(c.Structure):
        _fields_ = [('basic', _JobBasicLimits), ('io', c.c_uint64 * 6),
                    ('process_memory', c.c_size_t), ('job_memory', c.c_size_t),
                    ('peak_process_memory', c.c_size_t), ('peak_job_memory', c.c_size_t)]

    class _JobAccounting(c.Structure):
        _fields_ = [('times', c.c_int64 * 4), ('faults', w.DWORD), ('processes', w.DWORD),
                    ('active', w.DWORD), ('terminated', w.DWORD)]

    class _SidAndAttributes(c.Structure):
        _fields_ = [('sid', w.LPVOID), ('attributes', w.DWORD)]

    _dword_ref = c.POINTER(w.DWORD)
    _handle_ref = c.POINTER(w.HANDLE)
    _ptr_ref = c.POINTER(w.LPVOID)
    _overlapped_ref = c.POINTER(Overlapped)
    _close_handle = _api(_kernel, 'CloseHandle', w.BOOL, w.HANDLE)
    _create_job = _api(_kernel, 'CreateJobObjectW', w.HANDLE, w.LPVOID, w.LPCWSTR)
    _set_job = _api(_kernel, 'SetInformationJobObject', w.BOOL, w.HANDLE, c.c_int, w.LPVOID, w.DWORD)
    _query_job = _api(_kernel, 'QueryInformationJobObject', w.BOOL, w.HANDLE, c.c_int, w.LPVOID, w.DWORD, _dword_ref)
    _assign_job = _api(_kernel, 'AssignProcessToJobObject', w.BOOL, w.HANDLE, w.HANDLE)
    _in_job = _api(_kernel, 'IsProcessInJob', w.BOOL, w.HANDLE, w.HANDLE, c.POINTER(w.BOOL))
    _terminate_job = _api(_kernel, 'TerminateJobObject', w.BOOL, w.HANDLE, w.UINT)
    _open_process = _api(_kernel, 'OpenProcess', w.HANDLE, w.DWORD, w.BOOL, w.DWORD)
    _get_process = _api(_kernel, 'GetCurrentProcess', w.HANDLE)
    _open_token = _api(_security, 'OpenProcessToken', w.BOOL, w.HANDLE, w.DWORD, _handle_ref)
    _token_info = _api(_security, 'GetTokenInformation', w.BOOL, w.HANDLE, c.c_int, w.LPVOID, w.DWORD, _dword_ref)
    _sid_length = _api(_security, 'GetLengthSid', w.DWORD, w.LPVOID)
    _security_info = _api(_security, 'GetSecurityInfo', w.DWORD, w.HANDLE, c.c_int, w.DWORD,
                          _ptr_ref, _ptr_ref, _ptr_ref, _ptr_ref, _ptr_ref)
    _local_free = _api(_kernel, 'LocalFree', w.HANDLE, w.HANDLE)
    _create_file = _api(_kernel, 'CreateFileW', w.HANDLE, w.LPCWSTR, w.DWORD, w.DWORD, w.LPVOID,
                        w.DWORD, w.DWORD, w.HANDLE)
    _server_pid = _api(_kernel, 'GetNamedPipeServerProcessId', w.BOOL, w.HANDLE, _dword_ref)
    _pipe_mode = _api(_kernel, 'SetNamedPipeHandleState', w.BOOL, w.HANDLE, _dword_ref, _dword_ref, _dword_ref)
    _create_event = _api(_kernel, 'CreateEventW', w.HANDLE, w.LPVOID, w.BOOL, w.BOOL, w.LPCWSTR)
    _wait_event = _api(_kernel, 'WaitForSingleObject', w.DWORD, w.HANDLE, w.DWORD)
    _read_file = _api(_kernel, 'ReadFile', w.BOOL, w.HANDLE, w.LPVOID, w.DWORD, _dword_ref, _overlapped_ref)
    _write_file = _api(_kernel, 'WriteFile', w.BOOL, w.HANDLE, w.LPVOID, w.DWORD, _dword_ref, _overlapped_ref)
    _overlapped_result = _api(_kernel, 'GetOverlappedResult', w.BOOL, w.HANDLE, _overlapped_ref, _dword_ref, w.BOOL)
    _cancel_io = _api(_kernel, 'CancelIoEx', w.BOOL, w.HANDLE, _overlapped_ref)

    def _win_error(message, code=None):
        if code is None:
            code = c.get_last_error()
        return OSError(None, message, None, code)

    class _Job:
        def __init__(self):
            self.handle = _create_job(None, None)
            if not self.handle:
                raise _win_error('Falha ao criar o Job do processo')
            self.close = finalize(self, _close_handle, self.handle)
            try:
                self._limits(_KILL_ON_JOB_CLOSE)
            except OSError:
                self.close()
                raise

        def _limits(self, flag):
            limits = _JobLimits()
            limits.basic.flags = flag
            if not _set_job(self.handle, 9, c.byref(limits), c.sizeof(limits)):
                raise _win_error('Falha ao configurar o Job do processo')

        def assign(self, pid):
            # PROCESS_SET_QUOTA | PROCESS_TERMINATE
            child = _open_process(0x0101, False, pid)
            if not child:
                raise _win_error('Falha ao abrir o processo para admissão no Job')
            try:
                if not _assign_job(self.handle, child):
                    raise _win_error('Falha ao admitir o processo no Job')
            finally:
                _close_handle(child)

        def stop(self):
            if not _terminate_job(self.handle, 1):
                raise _win_error('Falha ao terminar o Job do processo')
            stats = _JobAccounting()
            while True:
                if not _query_job(self.handle, 1, c.byref(stats), c.sizeof(stats), None):
                    raise _win_error('Falha ao consultar os processos do Job')
                if not stats.active:
                    return
                time.sleep(0.02)

        def detach(self):
            self._limits(0)
            self.close()

    def _sid_bytes(sid):
        return c.string_at(sid, _sid_length(sid))

    def _process_sid(process):
        token = w.HANDLE()
        if not _open_token(process, 0x0008, c.byref(token)):
            raise _win_error('Falha ao abrir o token do canal de desenvolvimento')
        try:
            size = w.DWORD()
            _token_info(token, 1, None, 0, c.byref(size))  # TokenUser
            if not size.value:
                raise _win_error('Falha ao consultar o tamanho do SID do canal')
            user = c.create_string_buffer(size.value)
            if not _token_info(token, 1, user, len(user), c.byref(size)):
                raise _win_error('Falha ao consultar o SID do canal')
            return _sid_bytes(_SidAndAttributes.from_buffer(user).sid)
        finally:
            _close_handle(token)

    @cache
    def _current_sid():
        return _process_sid(_get_process())

    def _verify_server(pipe, job):
        owner, descriptor = w.LPVOID(), w.LPVOID()
        # SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION: verifica o próprio endpoint,
        # além do token do PID, para não confiar apenas em um PID reciclado.
        error = _security_info(pipe, 6, 1, c.byref(owner), None, None, None, c.byref(descriptor))
        if error:
            raise _win_error('Falha ao consultar o dono do canal de desenvolvimento', error)
        try:
            if _sid_bytes(owner) != _current_sid():
                raise PermissionError('Dono do canal de desenvolvimento não corresponde ao usuário atual')
        finally:
            _local_free(descriptor)
        pid = w.DWORD()
        if not _server_pid(pipe, c.byref(pid)):
            raise _win_error('Falha ao identificar o servidor de desenvolvimento')
        server = _open_process(0x1000, False, pid.value)  # PROCESS_QUERY_LIMITED_INFORMATION
        if not server:
            raise _win_error('Falha ao abrir o servidor de desenvolvimento')
        try:
            if _process_sid(server) != _current_sid():
                raise PermissionError('SID do servidor de desenvolvimento não corresponde ao usuário atual')
            if job is not None:
                member = w.BOOL()
                if not _in_job(server, job.handle, c.byref(member)):
                    raise _win_error('Falha ao consultar o Job do servidor de desenvolvimento')
                if not member.value:
                    raise RuntimeError('O canal de desenvolvimento já pertence a outra sessão')
        finally:
            _close_handle(server)

    def _pipe_io(pipe, operation, buffer, size, deadline):
        event = _create_event(None, True, False, None)
        if not event:
            raise _win_error('Falha ao criar o evento do canal de desenvolvimento')
        state = Overlapped(event=event)
        result = w.DWORD()
        try:
            started = operation(pipe, buffer, size, None, c.byref(state))
            completed = started and _overlapped_result(pipe, c.byref(state), c.byref(result), False)
            if completed:
                return result.value
            error = c.get_last_error()
            if error in (_IO_PENDING, _IO_INCOMPLETE):
                pending = True
                try:
                    remaining = max(0, min(int((deadline - time.monotonic()) * 1000), 0xfffffffe))
                    wait = _wait_event(event, remaining)
                    if wait == 258:  # WAIT_TIMEOUT
                        raise TimeoutError('Tempo esgotado no canal de desenvolvimento')
                    if wait != 0:
                        raise _win_error('Falha ao aguardar o canal de desenvolvimento')
                    completed = _overlapped_result(pipe, c.byref(state), c.byref(result), False)
                    error = 0 if completed else c.get_last_error()
                    pending = error == _IO_INCOMPLETE
                    if completed:
                        return result.value
                finally:
                    if pending:
                        _cancel_io(pipe, c.byref(state))
                        _overlapped_result(pipe, c.byref(state), c.byref(result), True)
            if operation is _read_file:
                if error in _PIPE_CLOSED:
                    return 0
                if error == _MORE_DATA:
                    raise ValueError('Resposta do canal de desenvolvimento excede 128 KiB')
            raise _win_error('Transferência falhou no canal de desenvolvimento', error)
        finally:
            _close_handle(event)

    def _pipe_exchange(name, packet, deadline, job):
        while True:
            # GENERIC_READ | GENERIC_WRITE; OVERLAPPED e nível de identificação, sem impersonação.
            pipe = _create_file(name, 0xc0000000, 0, None, 3, 0x40110000, None)
            if pipe != _INVALID_HANDLE:
                break
            error = c.get_last_error()
            if error in (2, 3):
                raise EndpointAbsent(name)
            if error != _PIPE_BUSY:
                raise _win_error('Falha ao abrir o canal de desenvolvimento', error)
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError('Canal de desenvolvimento ocupado')
            time.sleep(min(0.05, remaining))
        try:
            _verify_server(pipe, job)
            mode = w.DWORD(2)  # PIPE_READMODE_MESSAGE
            if not _pipe_mode(pipe, c.byref(mode), None, None):
                raise _win_error('Falha ao selecionar o modo mensagem do canal')
            if _pipe_io(pipe, _write_file, packet, len(packet), deadline) != len(packet):
                raise OSError('Pedido incompleto no canal de desenvolvimento')
            buffer = c.create_string_buffer(131072)
            length = _pipe_io(pipe, _read_file, buffer, len(buffer), deadline)
            if not length:
                return b''
            if _pipe_io(pipe, _write_file, b'\x06', 1, deadline) != 1:
                raise OSError('Confirmação incompleta no canal de desenvolvimento')
            return buffer[:length]
        finally:
            _close_handle(pipe)