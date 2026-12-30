"""Rodada reproduzível de verificação, com provas e logs separados por execução."""
from datetime import datetime, timezone
from pathlib import Path
from tempfile import mkdtemp
import json
import math
import shlex
import subprocess

import diagnostics
from host import LAUNCH, WINDOWS
import profiling
import project
import replay


def _invoke(directory, name, arguments, *, executable=diagnostics.RUN):
    prefix = LAUNCH if WINDOWS and executable == diagnostics.RUN else [str(executable)]
    command = [*prefix, *map(str, arguments)]
    stdout = directory / (name + '.stdout.log')
    stderr = directory / (name + '.stderr.log')
    step = dict(name=name, status='failed', code=None, command=command, reproduce=shlex.join(command),
                logs=dict(stdout=str(stdout), stderr=str(stderr)))
    try:
        with stdout.open('w', encoding='utf-8') as out, stderr.open('w', encoding='utf-8') as err:
            done = subprocess.run(command, cwd=diagnostics.ROOT, stdout=out, stderr=err, check=False)
    except OSError as error:
        return step | dict(reason=f'Não foi possível executar a etapa: {error}')
    if done.returncode:
        reason = f'Comando terminou com código {done.returncode}; consulte os logs.'
        if done.returncode < 0:
            reason = f'Comando terminou pelo sinal {-done.returncode}; consulte os logs.'
        return step | dict(code=done.returncode, reason=reason)
    return step | dict(status='passed', code=0)


def _skip(name, reason, status='skipped', **fields):
    return dict(name=name, status=status, code=None, reason=reason, **fields)


def _result(step):
    """A CLI usa stdout no sucesso e pode usar stderr quando ok=false."""
    for stream in ('stdout', 'stderr') if step['code'] == 0 else ('stderr', 'stdout'):
        try:
            text = Path(step['logs'][stream]).read_text(encoding='utf-8', errors='replace')
        except OSError:
            continue
        for value in (text, *reversed(text.splitlines())):
            try:
                data = _load_json(value)
            except ValueError:
                continue
            if isinstance(data, dict):
                return data
    return None


def _invalid_number(value):
    raise ValueError(f'Número JSON não finito: {value}')


def _finite_float(value):
    number = float(value)
    if not math.isfinite(number):
        _invalid_number(value)
    return number


def _load_json(text):
    return json.loads(text, parse_constant=_invalid_number, parse_float=_finite_float)


def _png_dimensions(path):
    try:
        from PIL import Image
    except ImportError as error:
        raise ValueError('Pillow é necessário para validar as provas PNG.') from error
    with path.open('rb') as file:
        try:
            with Image.open(file, formats=('PNG',)) as image:
                if image.n_frames != 1:
                    raise ValueError('A prova PNG deve conter apenas um quadro.')
                size = image.size
                image.verify()
        except (OSError, SyntaxError, Image.DecompressionBombError) as error:
            raise ValueError(f'PNG inválido ou incompleto: {path}: {error}') from error
    return size


def _profile(path):
    return profiling.validate_profile(_load_json(path.read_text(encoding='utf-8')))


def _check_artifact(step, path, read):
    step['artifact'] = str(path)
    if step['status'] != 'passed':
        return None
    try:
        return read(path)
    except (OSError, ValueError, OverflowError) as error:
        step.update(status='failed', reason=f'O comando retornou 0, mas não comprovou um artefato novo e válido: {error}')
        return None


def _reference(path, current):
    if path.samefile(current):
        raise ValueError('A referência e o artefato da rodada são o mesmo arquivo')


def _visual(directory, baseline, current, size):
    name = 'render-compare'
    if size is None:
        return _skip(name, 'A captura normal da rodada não está disponível.')
    if baseline is None:
        return _skip(name, 'Nenhuma referência visual explícita; captura inicial guardada sem paridade.',
                     'initial_baseline', artifact=str(current),
                     use_as_baseline=shlex.join(['--visual-baseline', str(current)]))
    try:
        _reference(baseline, current)
        if _png_dimensions(baseline) != size:
            raise ValueError('As dimensões da referência e da captura não coincidem')
    except FileNotFoundError as error:
        return _skip(name, f'Referência visual informada não existe: {error.filename}', 'missing_baseline', baseline=str(baseline))
    except (OSError, ValueError) as error:
        return _skip(name, f'Referência visual indisponível ou incompatível: {error}', 'incompatible', baseline=str(baseline))
    output = directory / 'visual-diff.png'
    step = _invoke(directory, name, ['render', 'compare', '--before', baseline, '--after', current, '--output', output, '--json'])
    step.update(baseline=str(baseline), current=str(current), visual_parity='não atestada')
    if _check_artifact(step, output, _png_dimensions) is not None:
        metrics = _result(step)
        if metrics is None or metrics.get('ok') is not True:
            step.update(status='failed', reason='O comparador não retornou as métricas JSON solicitadas.')
        else:
            step.update(status='compared', metrics=metrics,
                        reason='Mapa e métricas disponíveis; sem limiar de aceite visual automático.')
    elif step['code'] not in (None, 0) and (detail := _result(step)) and isinstance(detail.get('error'), str):
        step['reason'] = f'O comparador não produziu uma prova visual: {detail["error"]}'
    return step


def _benchmark(directory, baseline, current, profile):
    name = 'benchmark-compare'
    if profile is None:
        return _skip(name, 'O perfil GPU da rodada não está disponível.')
    if baseline is None:
        return _skip(name, 'Nenhuma referência de desempenho explícita; perfil inicial guardado sem teste de regressão.',
                     'initial_baseline', artifact=str(current),
                     use_as_baseline=shlex.join(['--benchmark-baseline', str(current)]))
    try:
        _reference(baseline, current)
        _profile(baseline)
    except FileNotFoundError as error:
        return _skip(name, f'Referência de desempenho informada não existe: {error.filename}', 'missing_baseline', baseline=str(baseline))
    except (OSError, ValueError, OverflowError) as error:
        return _skip(name, f'Referência de desempenho indisponível ou incompatível: {error}', 'incompatible', baseline=str(baseline))
    step = _invoke(directory, name, ['benchmark', 'compare', '--baseline', baseline, '--current', current, '--json'])
    step.update(baseline=str(baseline), current=str(current))
    metrics = _result(step)
    if metrics is None or metrics.get('status') not in ('passed', 'regression', 'incompatible', 'below_goal'):
        if step['status'] == 'passed':
            step.update(status='failed', reason='O comparador de desempenho não retornou um resultado reconhecido.')
        return step
    status = metrics['status']
    if (step['code'] == 0) != (status == 'passed') or metrics.get('ok') is not (status == 'passed'):
        return step | dict(status='failed', metrics=metrics, reason='Código de saída e resultado do comparador divergem.')
    reasons = dict(passed='O comparador confirmou as metas e não sinalizou regressão.',
                   regression='O comparador sinalizou regressão de desempenho.',
                   incompatible='O comparador recusou a referência por incompatibilidade.',
                   below_goal='A medição não atingiu as metas de desempenho.')
    return step | dict(status=status, metrics=metrics, reason=reasons[status])


def _groups(path):
    source = Path(path)
    if path == 'engine/CMakeLists.txt':
        return ('compilation', 'shaders', 'scene_resources')
    resolved = source if source.is_absolute() else (diagnostics.ROOT / source)
    if resolved.resolve().is_relative_to(project.ROOT):
        return ('scene_resources',)
    if path == 'engine/run':
        return ('cli_tests',)
    if source.is_relative_to('engine/tests/native'):
        return ('cli_tests',)
    if not any(source.is_relative_to(folder) for folder in ('engine/scene', 'engine/src', 'engine/shaders')):
        return ('unclassified',)
    if path == 'engine/scene/daylight.slang':
        return ('compilation', 'shaders', 'scene_resources')
    if path == 'engine/scene/daylight.cpp':
        return ('compilation', 'scene_resources')
    if source.suffix in ('.c', '.cc', '.cpp', '.h', '.hh', '.hpp', '.inc', '.rc', '.manifest'):
        return ('compilation',)
    if source.suffix == '.slang':
        return ('shaders',)
    if source.suffix == '.py' and (source.stem.startswith('test_') or source.stem in (
            'dev', 'diagnostics', 'verification', 'authoring', 'editor', 'live', 'profiling', 'render', 'replay')):
        return ('cli_tests',)
    if source.is_relative_to('engine/scene') and source.suffix in ('.py', '.json'):
        return ('scene_resources',)
    return ('unclassified',)


def _impact(affected):
    unknown = dict(known=False, added=None, modified=None, removed=None, groups=None,
                   baseline=dict(path=str(diagnostics.SNAPSHOT), status='não consultada'))
    if not affected:
        return unknown | dict(reason='A seleção completa não depende do inventário anterior.')
    try:
        impact = diagnostics.changes()
    except (OSError, ValueError) as error:
        unknown['baseline']['status'] = 'não verificada'
        return unknown | dict(reason=f'Não foi possível medir o impacto anterior ao build: {error}')
    if not impact['known']:
        return impact | dict(groups=None)
    changes = ('added', 'modified', 'removed')
    groups = {group: {change: [] for change in changes}
              for group in ('compilation', 'shaders', 'scene_resources', 'cli_tests', 'unclassified')}
    for change in changes:
        for path in impact[change]:
            for group in _groups(path):
                groups[group][change].append(path)
    return impact | dict(groups=groups,
                         classification='Por caminho e tipo; entradas compartilhadas podem aparecer em vários grupos.')


def _scenarios(directory):
    step = _invoke(directory, 'scenario', ['test', 'scenario', 'all', '--json'])
    data = _result(step)
    if not data or not data.get('cenarios'):
        step.update(status='failed', reason='Não foi possível obter as provas de exploração.')
        return step
    step['artifact'] = data['relatorio']
    step['cases'] = []
    for item in data['cenarios']:
        name = item['cenario']
        if 'log' in item:
            step['logs'][name] = item['log']
        case = dict(name=name, ok=item['ok'], frames=item.get('quadros'), report=item.get('relatorio'),
                    reproduce=shlex.join([str(diagnostics.RUN), 'test', 'scenario', name]))
        if not item['ok']:
            case['error'] = item.get('erro', 'Prova de exploração falhou.')
        else:
            try:
                case['captures'] = [m['png'] for m in item['marcos']]
                if not case['captures'] or not item['provas'] or not all(p['ok'] for p in item['provas'].values()):
                    raise ValueError('Faltam provas ou há interações divergentes.')
                for path in case['captures']:
                    _png_dimensions(Path(path))
            except (KeyError, ValueError, OSError) as error:
                case.update(ok=False, error=str(error))
        step['cases'].append(case)
    if tuple(case['name'] for case in step['cases']) != replay.SCENARIOS or not all(case['ok'] for case in step['cases']):
        step.update(status='failed', reason='Cenários incompletos ou divergentes; consulte cases.')
    return step


def _round(args, directory):
    impact = _impact(args.affected)
    build_args = ['build', '--affected'] if args.affected else ['build']
    # A classificação orienta o relatório, sem omitir provas por uma relação possivelmente incompleta.
    steps = [build := _invoke(directory, 'build', build_args)]
    steps.append(scene := _invoke(directory, 'validate-project', ['validate', 'project', '--json']))
    data = _result(scene)
    if data and data.get('checks'):
        scene.update(summary=data.get('package'), issues=[c for c in data.get('checks', []) if c['status'] != 'válido'])
        if scene['issues'] or not scene['summary'] or not data.get('ok'):
            scene.update(status='failed', reason='Validação incompleta do projeto ou do pacote.')
    elif scene['status'] == 'passed':
        scene.update(status='failed', reason='A validação não retornou as provas JSON solicitadas.')
    python, *tests = shlex.split(diagnostics.AUTH_TEST_COMMAND)
    steps.append(_invoke(directory, 'authoring-tests', tests, executable=python))
    if build['status'] != 'passed' or scene['status'] != 'passed':
        reason = 'Build da rodada falhou; um binário anterior não é prova.' if build['status'] != 'passed' else 'A validação da cena falhou; não foram geradas provas do runtime.'
        steps.extend(_skip(name, reason) for name in ('scenario', 'render-normals', 'capture', 'render-compare', 'profile-gpu', 'benchmark-compare'))
        return impact, steps

    steps.append(_scenarios(directory))
    normals = directory / 'normals.png'
    steps.append(step := _invoke(directory, 'render-normals', ['render', 'debug', 'normals', '--time', '3', '--output', normals, '--validation']))
    if (size := _check_artifact(step, normals, _png_dimensions)) is not None:
        step['dimensions'] = size
    capture = directory / 'casa.png'
    steps.append(step := _invoke(directory, 'capture', ['render', 'debug', 'off', '--time', '3', '--output', capture]))
    size = _check_artifact(step, capture, _png_dimensions)
    if size is not None:
        step['dimensions'] = size
    steps.append(_visual(directory, args.visual_baseline, capture, size))

    profile_path = directory / 'gpu.json'
    steps.append(step := _invoke(directory, 'profile-gpu', ['profile', 'gpu', '--output', profile_path]))
    profile = _check_artifact(step, profile_path, _profile)
    if profile is not None:
        step['logs']['engine'] = profile['log']
        step['summary'] = {key: profile[key] for key in ('version', *profiling.IDENTITY, 'goals_passed')}
        step['summary']['runs'] = [{k: run[k] for k in ('flashlight', *profiling.THRESHOLDS, 'goals')}
                                   for run in profile['runs']]
        if not profile['goals_passed']:
            step.update(status='below_goal', reason='Perfil novo gravado, mas a medição não atingiu as metas.')
    steps.append(_benchmark(directory, args.benchmark_baseline, profile_path, profile))
    return impact, steps


def _verify(args):
    started = datetime.now(timezone.utc)
    args.visual_baseline = Path(args.visual_baseline).resolve() if args.visual_baseline else None
    args.benchmark_baseline = Path(args.benchmark_baseline).resolve() if args.benchmark_baseline else None
    parent = project.BUILD / 'dev' / 'verify'
    parent.mkdir(parents=True, exist_ok=True)
    directory = Path(mkdtemp(prefix=started.strftime('%Y%m%dT%H%M%SZ-'), dir=parent))
    default_report = directory / 'report.json'
    target = Path(args.report).resolve() if args.report else default_report
    issue = None
    # O destino informado não pode sobrescrever as provas de referência ou o inventário do build.
    if target in (args.visual_baseline, args.benchmark_baseline, diagnostics.SNAPSHOT,
                  diagnostics.STATE / 'last-build.log', diagnostics.STATE / 'last-live.log',
                  project.BUILD / 'dev' / 'last-live.log'):
        issue = f'O relatório não pode sobrescrever uma referência ou registro do desenvolvimento: {target}'
    impact, steps = _round(args, directory)
    for step in steps:
        for stream, path in step.get('logs', {}).items():
            if stream == 'stdout':
                continue  # Os comandos escrevem resultados estruturados em stdout.
            log = diagnostics.scan_log(Path(path))
            if log['count'] or log['status'] != 'lido':
                step.setdefault('diagnostics', []).append(log)
                if step['status'] == 'passed' and (log['errors'] or log['status'] != 'lido'):
                    step.update(status='failed', reason=f'Erros no log {stream}, apesar do código de saída 0.')
    if any(target == Path(path) for step in steps for path in [step.get('artifact', ''), *step.get('logs', {}).values()]):
        issue = f'O relatório não pode sobrescrever artefatos ou logs da rodada: {target}'
    bad = {'failed', 'regression', 'incompatible', 'below_goal', 'missing_baseline'}
    failed = any(step['status'] in bad for step in steps)
    initial = any(step['status'] == 'initial_baseline' for step in steps)
    report = dict(format=1, ok=not failed, status='failed' if failed else 'without_baseline' if initial else 'compared',
                  report=str(target), directory=str(directory), started_at=started.isoformat(),
                  finished_at=datetime.now(timezone.utc).isoformat(), impact=impact, steps=steps,
                  selection=('Build afetado com validação e todas as provas que tiverem pré-requisitos.' if args.affected
                             else 'Seleção completa: build com reconfiguração, validação e todas as provas que tiverem pré-requisitos.'),
                  visual_parity='Não atestada por comparação de pixels ou por captura isolada.',
                  explicit_baselines=dict(visual=str(args.visual_baseline) if args.visual_baseline else None,
                                          benchmark=str(args.benchmark_baseline) if args.benchmark_baseline else None))
    if not issue:
        try:
            diagnostics.write_json(target, report)
        except OSError as error:
            issue = f'Não foi possível gravar no destino do relatório {target}: {error}'
    if issue:
        report.update(ok=False, status='failed', report=str(default_report), report_issue=issue)
        diagnostics.write_json(default_report, report)
    return report


def register(subparsers):
    parser = subparsers.add_parser('verify', help='Executa verificação e registra provas reproduzíveis')
    parser.add_argument('--affected', action='store_true', help='Classifica as mudanças desde o último build e reutiliza o grafo Ninja')
    parser.add_argument('--report', nargs='?', metavar='ARQUIVO', help='Grava o relatório JSON; sem ARQUIVO, usa o diretório único da rodada')
    parser.add_argument('--visual-baseline', metavar='PNG', help='Referência explícita para a captura normal')
    parser.add_argument('--benchmark-baseline', metavar='JSON', help='Perfil anterior para comparar desempenho')
    parser.set_defaults(handler=_verify)
