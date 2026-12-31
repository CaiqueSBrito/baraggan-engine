"""Comparação de envelopes completos de benchmarks nativos."""
import json
import math
from pathlib import Path
import re


class Incompatible(ValueError):
    pass


def _fail(field, message):
    raise Incompatible(f'{field}: {message}')


def _object(value, field):
    if not isinstance(value, dict):
        _fail(field, 'esperado objeto')
    return value


def _get(obj, key, field):
    if key not in obj:
        _fail(f'{field}.{key}', 'campo ausente')
    return obj[key]


def _number(value, field, *, integer=False, minimum=0):
    if type(value) not in (int, float) or (integer and type(value) is not int):
        _fail(field, 'esperado número' + (' inteiro' if integer else ''))
    try:
        valid = math.isfinite(value) and (minimum is None or value >= minimum)
    except OverflowError:
        valid = False
    if not valid:
        _fail(field, 'número fora do intervalo ou não finito')
    return value


def _text(value, field):
    if not isinstance(value, str) or not value:
        _fail(field, 'esperado texto não vazio')
    return value


def _list(value, field, length=None):
    if not isinstance(value, list) or (length is not None and len(value) != length):
        _fail(field, 'lista inválida')
    return value


def _vector(value, field, length, *, integer=False, minimum=None):
    return [_number(v, f'{field}[{i}]', integer=integer, minimum=minimum)
            for i, v in enumerate(_list(value, field, length))]


def _same(a, b):
    if type(a) in (int, float) and type(b) in (int, float):
        return a == b
    if type(a) is not type(b):
        return False
    if isinstance(a, dict):
        return a.keys() == b.keys() and all(_same(a[k], b[k]) for k in a)
    if isinstance(a, list):
        return len(a) == len(b) and all(_same(x, y) for x, y in zip(a, b))
    return a == b


def _scenario(data, kind, field):
    s = _object(_get(data, 'scenario', field), field + '.scenario')
    f = field + '.scenario'
    _text(_get(s, 'id', f), f + '.id')
    digest = _get(s, 'source_digest', f)
    if not isinstance(digest, str) or not re.fullmatch(r'[0-9a-fA-F]{64}', digest):
        _fail(f + '.source_digest', 'SHA256 inválido')
    if kind in ('startup', 'world', 'streaming'):
        _number(_get(s, 'regions', f), f + '.regions', integer=True, minimum=1)
        g = _object(_get(s, 'grid', f), f + '.grid')
        _vector(_get(g, 'origin', f + '.grid'), f + '.grid.origin', 2)
        _vector(_get(g, 'size', f + '.grid'), f + '.grid.size', 2, minimum=0)
        _number(_get(g, 'spacing', f + '.grid'), f + '.grid.spacing', minimum=0)
        _number(_get(g, 'region', f + '.grid'), f + '.grid.region', integer=True, minimum=1)
        if any(v <= 0 for v in g['size']) or g['spacing'] <= 0:
            _fail(f + '.grid', 'dimensões e espaçamento devem ser positivos')
    if kind == 'streaming':
        route = _object(_get(s, 'route', f), f + '.route')
        points = _list(_get(route, 'points', f + '.route'), f + '.route.points')
        if not 2 <= len(points) <= 256:
            _fail(f + '.route.points', 'quantidade fora do intervalo')
        for i, point in enumerate(points):
            _vector(point, f'{f}.route.points[{i}]', 3)
        if _same(points[0], points[-1]):
            _fail(f + '.route.points', 'extremos devem ser distintos')
        interval = _number(_get(route, 'interval_ms', f + '.route'), f + '.route.interval_ms', integer=True, minimum=1)
        if interval > 10000:
            _fail(f + '.route.interval_ms', 'fora do intervalo')
    if kind == 'animation':
        for key, lo, hi in (('population', 2, 64), ('frames', 1, 3600), ('warmup', 0, 3600)):
            value = _number(_get(s, key, f), f + '.' + key, integer=True, minimum=lo)
            if value > hi:
                _fail(f + '.' + key, 'fora do intervalo')
    if kind == 'driving':
        for key in ('step_hz', 'physics_hz'):
            _number(_get(s, key, f), f + '.' + key, integer=True, minimum=1)
        _number(_get(s, 'warmup_frames', f), f + '.warmup_frames', integer=True)
        routes = _list(_get(s, 'routes', f), f + '.routes')
        if not routes:
            _fail(f + '.routes', 'rotas vazias')
        ids = set()
        for i, route in enumerate(routes):
            p = f'{f}.routes[{i}]'
            route = _object(route, p)
            rid = _text(_get(route, 'id', p), p + '.id')
            if rid in ids:
                _fail(p + '.id', 'rota duplicada')
            ids.add(rid)
            if _number(_get(route, 'wetness', p), p + '.wetness') > 1:
                _fail(p + '.wetness', 'fora do intervalo')
            stages = _list(_get(route, 'stages', p), p + '.stages')
            if not stages:
                _fail(p + '.stages', 'estágios vazios')
            stage_ids = set()
            for j, stage in enumerate(stages):
                q = f'{p}.stages[{j}]'
                stage = _object(stage, q)
                sid = _text(_get(stage, 'id', q), q + '.id')
                if sid in stage_ids:
                    _fail(q + '.id', 'estágio duplicado')
                stage_ids.add(sid)
                _number(_get(stage, 'frames', q), q + '.frames', integer=True, minimum=1)
                controls = _object(_get(stage, 'controls', q), q + '.controls')
                for key in ('throttle', 'brake', 'steer'):
                    minimum = -1 if key == 'steer' else 0
                    if _number(_get(controls, key, q + '.controls'), q + '.controls.' + key, minimum=minimum) > 1:
                        _fail(q + '.controls.' + key, 'fora do intervalo')
                if type(_get(controls, 'handbrake', q + '.controls')) is not bool:
                    _fail(q + '.controls.handbrake', 'esperado booleano')
                direction = _number(_get(controls, 'direction', q + '.controls'),
                                    q + '.controls.direction', integer=True, minimum=None)
                if direction not in (-1, 1):
                    _fail(q + '.controls.direction', 'fora do intervalo')
                _number(_get(controls, 'gear', q + '.controls'), q + '.controls.gear', integer=True, minimum=1)
        s = dict(s, routes=sorted(routes, key=lambda route: route['id']))
    return s


def _extract(data, side):
    data = _object(data, side)
    if 'pages' in data:
        _fail(side + '.pages', 'amostra paginada')
    if 'ok' in data and data['ok'] is not True:
        _fail(side + '.ok', 'medição sem sucesso')
    if type(data.get('schema_version')) is not int or data['schema_version'] != 1:
        _fail(side + '.schema_version', 'versão incompatível')
    kind = data.get('type')
    units = {'startup': {'duration': 'ms', 'size': 'bytes'},
             'world': {'duration': 'ms', 'size': 'bytes', 'position': 'm'},
             'streaming': {'duration': 'ms', 'size': 'bytes', 'position': 'm'},
             'driving': {'duration': 'ms', 'position': 'm', 'speed': 'm/s', 'rate': 'Hz'},
             'animation': {'duration': 'ms', 'memory': 'MiB'}}
    if not isinstance(kind, str) or kind not in units:
        _fail(side + '.type', 'família desconhecida')
    if data.get('mode') != 'cpu_headless' or not _same(data.get('units'), units[kind]):
        _fail(side + '.mode/units', 'modo ou unidades incompatíveis')
    scenario = _scenario(data, kind, side)
    samples = _object(_get(data, 'samples', side), side + '.samples')
    metrics = {}
    identity = {}

    def add(row, prefix, budgets, observed=(), integers=()):
        row = _object(row, side + '.' + prefix)
        for key in (*budgets, *observed):
            path = prefix + '.' + key
            value = _number(_get(row, key, side + '.' + prefix), side + '.' + path,
                            integer=key in integers)
            metrics[path] = (value, key in budgets)

    def ident(path, value):
        identity[path] = value

    if kind == 'startup':
        for sample in ('cold', 'warm'):
            row = _object(_get(samples, sample, side + '.samples'), side + '.samples.' + sample)
            m = _object(_get(row, 'metrics', side + '.samples.' + sample), side + '.' + sample + '.metrics')
            add(m, sample, ('verify_ms', 'support_ms', 'first_usable_ms', 'full_scene_ms', 'after_first_ms',
                            'first_package_bytes', 'full_package_bytes'),
                integers=('first_package_bytes', 'full_package_bytes'))
            for key in ('first_grid', 'full_grid'):
                grid = _object(_get(m, key, side + '.' + sample), side + '.' + sample + '.' + key)
                for dim in ('nx', 'nz'):
                    ident(sample + '.' + key + '.' + dim,
                          _number(_get(grid, dim, side + '.' + sample + '.' + key),
                                  side + '.' + sample + '.' + key + '.' + dim, integer=True, minimum=1))
            for key in ('first_partial', 'world_current_before', 'publication_before', 'world_current_after',
                        'publication_after', 'package_is_publication'):
                value = _get(m, key, side + '.' + sample)
                if type(value) is not bool:
                    _fail(side + '.' + sample + '.' + key, 'esperado booleano')
                ident(sample + '.' + key, value)
        return kind, scenario, identity, metrics

    observed = _object(_get(samples, 'observed', side + '.samples'), side + '.samples.observed')
    m = _object(_get(observed, 'metrics', side + '.samples.observed'), side + '.samples.observed.metrics')
    if kind in ('world', 'streaming'):
        add(m, 'observed', ('index_ms', 'package_bytes', 'base_sector_bytes'),
            integers=('package_bytes', 'base_sector_bytes'))
        totals = _object(_get(m, 'totals', side + '.observed'), side + '.observed.totals')
        counts = (('families', 'levels', 'vertices', 'indices') if kind == 'world' else
                  ('steps', 'admitted', 'entered', 'departed'))
        add(totals, 'totals', ('file_bytes', 'delta_memory_bytes'), counts,
            integers=(*counts, 'file_bytes', 'delta_memory_bytes'))
        name = 'regions' if kind == 'world' else 'steps'
        rows = _list(_get(m, name, side + '.observed'), side + '.observed.' + name)
        if (kind == 'streaming' and len(rows) != len(scenario['route']['points'])) or totals[counts[0]] != len(rows):
            _fail(side + '.observed.' + name, 'quantidade de linhas divergente')
        seen = set()
        sums = {key: 0 for key in (*counts[1:], 'file_bytes', 'delta_memory_bytes')}
        for i, row in enumerate(rows):
            p = f'{side}.observed.{name}[{i}]'
            row = _object(row, p)
            if kind == 'world':
                region = _vector(_get(row, 'region', p), p + '.region', 2, integer=True, minimum=0)
                chunk = _vector(_get(row, 'chunk', p), p + '.chunk', 3, integer=True, minimum=None)
                if chunk[2] != 1:
                    _fail(p + '.chunk', 'domínio de família inválido')
                key = tuple(region)
                ident('region.' + str(key) + '.chunk', chunk)
                budget = ('read_ms', 'file_bytes', 'delta_memory_bytes')
                diagnostic = ('levels', 'vertices', 'indices')
            else:
                timestamp = _number(_get(row, 't_ms', p), p + '.t_ms')
                eye = _vector(_get(row, 'eye', p), p + '.eye', 3)
                interval = scenario['route']['interval_ms']
                step = round(timestamp / interval)
                if not 0 <= step < len(scenario['route']['points']):
                    _fail(p + '.t_ms', 'passo fora da rota')
                key = step * interval
                if not math.isclose(timestamp, key, rel_tol=1e-6, abs_tol=1e-5) or any(
                        not math.isclose(a, b, rel_tol=1e-6, abs_tol=1e-5)
                        for a, b in zip(eye, scenario['route']['points'][step])):
                    _fail(p, 'passo não corresponde à rota')
                if key in seen:
                    _fail(p + '.t_ms', 'passo duplicado')
                seen.add(key)
                budget = ('rank_ms', 'read_ms', 'file_bytes', 'delta_memory_bytes')
                diagnostic = ('admitted', 'entered', 'departed')
            if kind == 'world':
                if key in seen:
                    _fail(p, 'identidade duplicada')
                seen.add(key)
            add(row, name + '.' + str(key), budget, diagnostic,
                integers=('file_bytes', 'delta_memory_bytes', *diagnostic))
            for field in sums:
                sums[field] += row[field]
        for key, value in sums.items():
            if totals[key] != value:
                _fail(side + '.totals.' + key, 'total divergente')
    elif kind == 'driving':
        add(m, 'observed', ('cpu_ms',))
        rows = _list(_get(m, 'routes', side + '.observed'), side + '.observed.routes')
        expected = {r['id']: r for r in scenario['routes']}
        seen = set()
        for i, row in enumerate(rows):
            p = f'{side}.observed.routes[{i}]'
            row = _object(row, p)
            rid = _text(_get(row, 'id', p), p + '.id')
            if rid in seen or rid not in expected:
                _fail(p + '.id', 'rota duplicada ou desconhecida')
            seen.add(rid)
            target = expected[rid]
            if not _same(_get(row, 'wetness', p), target['wetness']):
                _fail(p + '.wetness', 'diverge do cenário')
            stages = _list(_get(row, 'stages', p), p + '.stages', len(target['stages']))
            for j, (stage, wanted) in enumerate(zip(stages, target['stages'])):
                q = f'{p}.stages[{j}]'
                stage = _object(stage, q)
                for key in ('id', 'frames', 'controls'):
                    if not _same(_get(stage, key, q), wanted[key]):
                        _fail(q + '.' + key, 'diverge do cenário')
                position = _vector(_get(stage, 'position', q), q + '.position', 3)
                for axis, value in enumerate(position):
                    metrics[f'routes.{rid}.stages.{wanted["id"]}.position.{axis}'] = (value, False)
                add(stage, f'routes.{rid}.stages.{wanted["id"]}', (), ('speed_mps', 'contacts'),
                    integers=('contacts',))
                if stage['contacts'] > 4:
                    _fail(q + '.contacts', 'fora do intervalo')
            add(row, 'routes.' + rid, ('cpu_ms',),
                ('peak_speed_mps', 'distance_m', 'impact_mps', 'final_speed_mps'))
        if seen != set(expected):
            _fail(side + '.observed.routes', 'rotas ausentes')
        if not math.isclose(m['cpu_ms'], sum(row['cpu_ms'] for row in rows), rel_tol=1e-9, abs_tol=1e-9):
            _fail(side + '.observed.cpu_ms', 'total divergente')
    else:
        rows = _list(_get(m, 'runs', side + '.observed'), side + '.observed.runs', 12)
        seen = set()
        for i, row in enumerate(rows):
            p = f'{side}.observed.runs[{i}]'
            row = _object(row, p)
            distance = _get(row, 'distance', p)
            reduce = _get(row, 'reduce', p)
            parallel = _get(row, 'parallel', p)
            if distance not in ('near', 'far', 'hidden') or type(reduce) is not bool or type(parallel) is not bool:
                _fail(p, 'chave de execução inválida')
            key = (distance, reduce, parallel)
            if key in seen:
                _fail(p, 'execução duplicada')
            seen.add(key)
            if row.get('ok') is not True or type(row.get('population')) is not int or row['population'] != scenario['population']:
                _fail(p, 'execução falhou ou população divergente')
            budget = ('cpu_ms', 'cpu_total_ms', 'p50_ms', 'p95_ms', 'p99_ms', 'max_ms', 'rss_mib',
                      'evaluations', 'ik_evaluations')
            diagnostic = ('controlled', 'uncontrolled', 'reused', 'bodies', 'workers_max', 'markers', 'ends')
            add(row, f'runs.{distance}.{int(reduce)}.{int(parallel)}', budget, diagnostic,
                integers=('evaluations', 'ik_evaluations', *diagnostic))
    return kind, scenario, identity, metrics


def _finite_float(value):
    result = float(value)
    if not math.isfinite(result):
        raise ValueError('número JSON não finito')
    return result


def _reject_constant(value):
    raise ValueError(f'constante JSON não finita: {value}')


def execute(params):
    unknown = set(params) - {'baseline', 'candidate', 'threshold_pct'}
    if unknown:
        raise ValueError(f'bench compare: opções desconhecidas: {", ".join(sorted(unknown))}')
    threshold = params.get('threshold_pct', 10)
    try:
        _number(threshold, 'threshold_pct')
    except Incompatible as error:
        raise ValueError(str(error)) from error
    results = []
    try:
        for side in ('baseline', 'candidate'):
            path = params.get(side)
            if not isinstance(path, (str, Path)) or not str(path):
                _fail(side, 'caminho obrigatório')
            try:
                with Path(path).open(encoding='utf-8') as stream:
                    data = json.load(stream, parse_float=_finite_float, parse_constant=_reject_constant)
            except (OSError, ValueError, UnicodeError) as error:
                _fail(side, f'leitura JSON: {error}')
            results.append(_extract(data, side))
        left, right = results
        if left[0] != right[0]:
            _fail('candidate.type', 'família diferente da baseline')
        if not _same(left[1], right[1]):
            _fail('candidate.scenario', 'configuração diferente da baseline')
        if not _same(left[2], right[2]):
            _fail('candidate', 'identidade das linhas diferente da baseline')
        if left[3].keys() != right[3].keys():
            _fail('candidate', 'métricas diferentes da baseline')
        comparisons = []
        regressions = 0
        for name in sorted(left[3]):
            base, budget = left[3][name]
            candidate, _ = right[3][name]
            delta = candidate - base
            try:
                pct = (delta / base * 100 if base else (0 if delta == 0 else None))
                if not math.isfinite(delta) or (pct is not None and not math.isfinite(pct)):
                    _fail('candidate.' + name, 'variação não representável')
            except OverflowError:
                _fail('candidate.' + name, 'variação não representável')
            regression = budget and delta > 0 and (base == 0 or pct > threshold)
            regressions += regression
            comparisons.append(dict(metric=name, baseline=base, candidate=candidate, delta=delta,
                                    delta_pct=pct, status='regression' if regression else
                                    ('comparable' if budget else 'observed')))
        return dict(ok=not regressions, code='regression' if regressions else 'comparable', type='compare',
                    benchmark=left[0], threshold_pct=threshold, comparisons=comparisons, regressions=regressions)
    except Incompatible as error:
        return dict(ok=False, code='incompatible_samples', error=str(error))
