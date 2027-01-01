"""Fila de geração com processos de verdade: pedido repetido, urgente, desistência e morte do processo."""
import os
from pathlib import Path
import signal
from tempfile import TemporaryDirectory
import time
import unittest

import oven


KILL = getattr(signal, 'SIGKILL', signal.SIGTERM)  # O Windows não tem SIGKILL.


def write(path, seconds, progress):
    with open(path, 'a') as log:
        log.write('começou\n')
    progress('Assando', .25)
    time.sleep(seconds)
    with open(path, 'a') as log:
        log.write('terminou\n')


def die(_path, _seconds, _progress):
    os.kill(os.getpid(), KILL)


def fail(_path, _seconds, _progress):
    raise ValueError('sem parede')


class OvenTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

        def make(job):
            work, seconds = job.arguments
            oven.apart(job, work, (self.root / job.key, seconds))
            return job.key
        self.oven = oven.Oven(make)
        self.addCleanup(self.oven.close)

    def lines(self, name):
        path = self.root / name
        return path.read_text().split() if path.exists() else []

    def until(self, condition):
        limit = time.monotonic() + 20
        while not condition():
            self.assertLess(time.monotonic(), limit, 'a fila não andou')
            time.sleep(.01)

    def test_same_content_is_made_once_and_reports_progress(self):
        first = self.oven.order('casa', (write, 1), 'vista')
        self.assertIs(self.oven.order('casa', (write, 1), 'abertura'), first)
        self.until(lambda: first.stage == 'Assando')
        self.assertEqual(first.share, .25)
        self.oven.release(first, 'vista')  # O outro dono ainda espera.
        self.assertTrue(first.finished.wait(20))
        self.assertEqual((first.result, first.error), ('casa', None))
        self.assertEqual(self.lines('casa'), ['começou', 'terminou'])

    def test_urgent_order_goes_first_and_the_other_starts_over(self):
        slow = self.oven.order('luz', (write, 2), 'vista')
        self.until(lambda: self.lines('luz'))
        urgent = self.oven.order('bairro', (write, 0), 'abertura', urgent=True)
        self.assertTrue(urgent.finished.wait(20))
        self.assertFalse(slow.done())
        self.assertTrue(slow.finished.wait(20))
        self.assertIsNone(slow.error)
        self.assertEqual(self.lines('luz'), ['começou', 'começou', 'terminou'])

    def test_abandoned_order_stops(self):
        job = self.oven.order('bairro', (write, 60), 'abertura')
        self.until(lambda: self.lines('bairro'))
        process = job.process
        self.oven.release(job, 'abertura')
        self.until(lambda: job.process is None)
        self.assertEqual(process.exitcode, -KILL)
        after = self.oven.order('casa', (write, 0), 'vista')
        self.assertTrue(after.finished.wait(20))
        self.assertEqual(after.result, 'casa')

    def test_killed_or_failed_work_tells_why(self):
        for work, message in ((die, 'falta de memória'), (fail, 'sem parede')):
            with self.subTest(message):
                job = self.oven.order(message, (work, 0), 'vista')
                self.assertTrue(job.finished.wait(20))
                self.assertIn(message, str(job.error))


if __name__ == '__main__':
    unittest.main()
