"""Geração de pacotes fora do processo da janela: uma por vez, com andamento, sem repetir pedido e cancelável.

O bairro com várias casas pede alguns gigabytes. Em processo próprio, a memória volta ao sistema no fim, a janela
não trava e um pedido que perdeu o sentido morre na hora."""
from multiprocessing import get_context
import os
import threading

import guide
import host


def limit_workers():
    """Só no filho de preparo, antes de carregar a biblioteca de luz. Reserve 4 GiB e um núcleo para a janela."""
    available, _ = host.memory()
    cpus = len(os.sched_getaffinity(0)) if hasattr(os, 'sched_getaffinity') else os.cpu_count() or 1
    workers = max(1, min(cpus - 1, (available >> 30) - 4))
    for name in ('OMP_NUM_THREADS', 'OPENBLAS_NUM_THREADS', 'MKL_NUM_THREADS'):
        current = os.environ.get(name, '').split(',')[0].strip()
        if not current.isdecimal() or not 0 < int(current) <= workers:
            os.environ[name] = str(workers)


def _work(channel, make, arguments):
    if hasattr(os, 'nice'):
        os.nice(5)  # A janela vem primeiro.
    try:
        limit_workers()
        make(*arguments, lambda stage, share: channel.send((stage, share)))
        channel.send(None)
    except BaseException as error:
        channel.send(list(guide.explain(error)))


def apart(job, make, arguments):
    """Roda `make(*arguments, andamento)` em outro processo e repassa o andamento a `job`."""
    context = get_context('spawn')
    ours, theirs = context.Pipe(duplex=False)
    process = context.Process(target=_work, args=(theirs, make, arguments), daemon=True)
    with ours:
        with theirs:
            process.start()
        job.process = process
        if job.halted:
            process.kill()
        try:
            while isinstance(message := ours.recv(), tuple):
                job.stage, job.share = message
        except EOFError:
            message = ['A geração foi interrompida; costuma ser falta de memória.', 'Feche outros programas pesados e repita.']
        finally:
            job.process = None
            process.join()
    if message is not None:
        raise guide.Refused(*message)


class Job:
    def __init__(self, key, arguments):
        self.key, self.arguments = key, arguments
        self.owners = set()
        self.stage, self.share = 'Na fila', 0.
        self.result = self.error = self.process = None
        self.halted = False
        self.finished = threading.Event()

    def done(self):
        return self.finished.is_set()

    def halt(self):
        self.halted = True
        if process := self.process:
            process.kill()


class Oven:
    """Fila de geração. `make(job)` devolve o resultado; o mesmo conteúdo pedido por dois donos é feito uma vez."""

    def __init__(self, make):
        self.make = make
        self.guard = threading.Condition()
        self.jobs = []
        self.running = None
        self.closed = False
        self.thread = threading.Thread(target=self._serve, name='geracao', daemon=True)
        self.thread.start()

    def order(self, key, arguments, owner, urgent=False):
        """Pede um pacote. O urgente passa à frente, e o que estava em curso recomeça depois dele."""
        with self.guard:
            job = next((job for job in self.jobs if job.key == key), None)
            if job is None:
                job = Job(key, arguments)
                self.jobs.append(job)
            job.owners.add(owner)
            if urgent and self.running is not job:
                self.jobs.remove(job)
                self.jobs.insert(0, job)
                if self.running:
                    self.running.halt()
            self.guard.notify_all()
        return job

    def release(self, job, owner):
        """`owner` não espera mais; sem nenhum dono, a geração para."""
        with self.guard:
            job.owners.discard(owner)
            if job.owners or job.done():
                return
            self.jobs.remove(job)
            job.halt()
            job.error = ValueError('Cancelado.')
            job.finished.set()

    def close(self):
        with self.guard:
            self.closed = True
            if self.running:
                self.running.halt()
            self.guard.notify_all()
        self.thread.join()

    def _serve(self):
        while True:
            with self.guard:
                self.guard.wait_for(lambda: self.closed or self.jobs)
                if self.closed:
                    return
                job = self.running = self.jobs[0]
                job.halted = False
            result = error = None
            try:
                result = self.make(job)
            except BaseException as raised:
                error = raised
            with self.guard:
                self.running = None
                if job not in self.jobs:
                    continue
                if error and job.halted:
                    job.stage, job.share = 'Na fila', 0.  # Interrompido por um urgente: volta à fila.
                    continue
                self.jobs.remove(job)
                job.result, job.error = result, error
                job.finished.set()
