"""Lotes de inteligência confirmados e mantidos somente em memória."""
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import threading

import intelligence_baker as baker
import intelligence_providers as providers
from structure import Invalid


def _invalid(code, field, cause):
    raise Invalid('intelligence_jobs', field, cause, 'Revise o lote de inteligência', code=code)


def _object(pairs):
    result = {}
    for name, value in pairs:
        if name in result:
            raise ValueError('campo duplicado')
        result[name] = value
    return result


def load_tariff(route):
    xdg = os.environ.get('XDG_CONFIG_HOME')
    base = Path(xdg) if xdg else Path.home() / '.config'
    path = base / 'baraggan' / 'inteligencia-tarifas.json'
    try:
        with path.open(encoding='utf-8') as stream:
            data = json.load(stream, object_pairs_hook=_object)
        if (not isinstance(data, dict) or set(data) != {'formato', 'rotas'} or
                type(data['formato']) is not int or data['formato'] != 1 or
                not isinstance(data['rotas'], dict) or
                set(data['rotas']) - set(providers.ROUTES) or route not in data['rotas']):
            raise ValueError('formato inválido')
        fields = {'revision', 'input_per_million', 'output_per_million', 'expires_at'}
        if any(not isinstance(entry, dict) or set(entry) != fields for entry in data['rotas'].values()):
            raise ValueError('campos inválidos')
        tariffs = {}
        for name, entry in data['rotas'].items():
            tariff = baker.Tariff(route=name, **entry)
            baker._tariff(tariff, name)
            tariffs[name] = tariff
        return tariffs[route]
    except (OSError, UnicodeError, ValueError, TypeError, Invalid):
        _invalid('tariff_invalid', 'tariff', 'tarifa operacional ausente, inválida ou vencida')


class Lots:
    def __init__(self, *, tariff=load_tariff, transport=None):
        self._tariff = tariff
        self._transport = transport
        self._lock = threading.Lock()
        self._executor = None
        self._pending = None
        self._future = None
        self._cancel = None
        self._result = None
        self._closed = False

    def routes(self):
        """Rotas aprovadas e o que falta em cada uma; da chave, só a presença."""
        def accepted(route):
            try:
                self._tariff(route)
            except Invalid:
                return False
            return True

        return [{'id': name, 'model': route.model, 'variable': route.credential,
                 'key': bool(os.environ.get(route.credential)), 'tariff': accepted(name)}
                for name, route in sorted(providers.ROUTES.items(), key=lambda item: item[0] != 'openrouter')]

    def estimate(self, options):
        """Plano só para consulta: não substitui o pendente nem pode ser confirmado."""
        # O teto não entra na reserva; `prepare` só exige que seja positivo.
        return baker.prepare(**options, max_cost_microusd=1, tariff=self._tariff(options.get('route')))

    def plan(self, options, guard):
        with self._lock:
            if self._closed:
                _invalid('closed', 'job', 'serviço encerrado')
            if self._future is not None and not self._future.done():
                _invalid('job_running', 'job', 'lote em andamento')
            self._pending = None
            if not isinstance(options, dict) or 'tariff' in options or not callable(guard):
                _invalid('invalid_plan', 'options', 'opções ou guarda inválidas')
            tariff = self._tariff(options.get('route'))
            plan = baker.prepare(**options, tariff=tariff)
            self._pending = (plan, guard)
            route = providers.ROUTES[plan.route]
            return {'token': plan.confirmation, 'route': plan.route, 'model': plan.model,
                    'destination': {'host': route.host, 'path': route.path},
                    'ceiling': plan.ceiling, 'reservation': plan.reservation,
                    'max_reserved': min(plan.ceiling // plan.reservation, plan.max_attempts) * plan.reservation,
                    'max_attempts': plan.max_attempts, 'selectors': plan.selectors,
                    'protected': plan.protected, 'catalog': dict(plan.catalog),
                    'dependents': plan.dependents, 'source_revision': plan.revision,
                    'tariff_revision': tariff.revision, 'tariff_expires_at': tariff.expires_at}

    def generate(self, token):
        with self._lock:
            if self._closed:
                _invalid('closed', 'job', 'serviço encerrado')
            if self._future is not None and not self._future.done():
                _invalid('job_running', 'job', 'lote em andamento')
            if self._pending is None or token != self._pending[0].confirmation:
                _invalid('confirmation_invalid', 'token', 'confirmação inválida')
            plan, guard = self._pending
            self._pending = None
            self._future = None
            self._result = None
            self._cancel = threading.Event()
            try:
                code = guard()
            except Exception:
                self._result = {'ok': False, 'code': 'job_failed'}
                return self._status_locked()
            if code is not None:
                self._result = {'ok': False, 'code': 'source_changed'}
                return self._status_locked()
            if self._executor is None:
                self._executor = ThreadPoolExecutor(max_workers=1, thread_name_prefix='intelligence')
            event = self._cancel

            def stop():
                if event.is_set():
                    return 'cancelled'
                return 'source_changed' if guard() is not None else None

            self._future = self._executor.submit(baker.generate, plan, confirmation=token,
                                                 transport=self._transport, stop=stop)
            return self._status_locked()

    def _status_locked(self):
        if self._future is not None:
            if not self._future.done():
                return {'job': {'state': 'running'}}
            try:
                self._result = self._future.result()
            except Exception:
                self._result = {'ok': False, 'code': 'job_failed'}
            self._future = None
            if self._cancel.is_set() and self._result.get('code') != 'cancelled':
                self._result = {key: value for key, value in self._result.items() if key != 'proposal'}
                self._result.update(ok=False, code='cancelled')
        if self._result is None:
            return {'job': {'state': 'cancelled'}}
        code = self._result.get('code')
        state = 'cancelled' if code == 'cancelled' else 'completed' if self._result.get('ok') else 'failed'
        return {'job': {'state': state, 'result': self._result}}

    def poll(self):
        with self._lock:
            return self._status_locked()

    def wait(self):
        with self._lock:
            future = self._future
        if future is not None:
            try:
                future.result()
            except Exception:
                pass
        return self.poll()

    def cancel(self):
        with self._lock:
            self._pending = None
            if self._future is not None and not self._future.done():
                self._cancel.set()
            elif self._future is None and self._result is None:
                self._result = {'ok': False, 'code': 'cancelled'}
            return self._status_locked()

    def close(self):
        with self._lock:
            self._closed = True
            self._pending = None
            if self._future is not None and not self._future.done():
                self._cancel.set()
            executor = self._executor
            self._executor = None
        if executor is not None:
            executor.shutdown(wait=True)
