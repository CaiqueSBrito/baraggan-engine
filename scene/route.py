"""Percurso automático de uma ocorrência, repetido e conferido contra as metas de desempenho."""
from pathlib import Path
import re
from statistics import median
import subprocess
from tempfile import mkdtemp

import diagnostics
from host import LAUNCH
import project

WIDTH, HEIGHT = 1920, 1080


def _root():
    return project.BUILD / 'dev' / 'routes'
NUMBER = r'(\d+(?:\.\d+)?)'
ROUTE = re.compile('Percurso: ' + r' \| '.join((
    r'(\d+) quadros', NUMBER + ' FPS', '1% low ' + NUMBER + ' FPS', 'p50 ' + NUMBER + ' ms',
    'p95 ' + NUMBER + ' ms', 'p99 ' + NUMBER + ' ms', 'máximo ' + NUMBER + ' ms',
    r'acima de 16,67 ms: (\d+)', r'capturas excluídas: (\d+)', 'VMA pico ' + NUMBER + ' MiB',
    'RAM RSS ' + NUMBER + ' MiB')))
FIELDS = ('frames', 'fps', 'low', 'p50', 'p95', 'p99', 'worst', 'late', 'captures', 'vram', 'rss')
RUPTURE = re.compile('Quadro da ruptura até a apresentação: ' + NUMBER + ' ms')
SLOW = re.compile(r'Quadro lento: (\d+) \| etapa (.+?) \| ' + NUMBER + ' ms')
DISPLAY = re.compile(r'\| (\d+)x(\d+) \|')
LABELS = dict(frames='Quadros', fps='FPS médio', low='1% low (FPS)', p50='p50 (ms)', p95='p95 (ms)',
              p99='p99 (ms)', worst='Máximo (ms)', late='Acima de 16,67 ms', rupture='Ruptura (ms)',
              vram='VMA pico (MiB)', rss='RAM (MiB)')
# Metas da seção 1 de VIGILIA_Engine.md: piso para taxas, teto para tempos e memória.
FLOORS = dict(fps=60., low=50.)
CEILINGS = dict(p99=20., rupture=16.67, vram=4500.)


def parse(log):
    """Lê uma rodada; linhas desconhecidas são ignoradas. Sem ruptura no percurso, `rupture` é None."""
    found = ROUTE.findall(log)
    if len(found) != 1:
        raise ValueError(f'Esperava uma linha "Percurso:" no log; encontrei {len(found)}.')
    if not (size := DISPLAY.search(log)) or tuple(map(int, size.groups())) != (WIDTH, HEIGHT):
        raise ValueError(f'O percurso não rodou em {WIDTH}x{HEIGHT}.')
    run = {key: float(value) for key, value in zip(FIELDS, found[0])}
    run['rupture'] = max(map(float, RUPTURE.findall(log)), default=None)
    run['slow'] = [dict(frame=int(frame), stage=stage, ms=float(ms)) for frame, stage, ms in SLOW.findall(log)]
    return run


def missed(run, floors, ceilings):
    """Metas que a rodada não atingiu; a de ruptura não se aplica a percurso sem ruptura."""
    return ([key for key, goal in floors.items() if run[key] < goal] +
            [key for key, goal in ceilings.items() if run[key] is not None and run[key] > goal])


def table(runs, floors, ceilings):
    lines = [f'{"":<20}{"mínimo":>10}{"mediana":>10}{"máximo":>10}   meta']
    for key, label in LABELS.items():
        values = [run[key] for run in runs if run[key] is not None]
        if not values:
            lines.append(f'{label:<20}{"não se aplica":>30}')
            continue
        goal = f'>= {floors[key]:g}' if key in floors else f'<= {ceilings[key]:g}' if key in ceilings else ''
        if goal:
            goal += '  FALHOU' if any(key in missed(run, floors, ceilings) for run in runs) else '  ok'
        lines.append(f'{label:<20}{min(values):>10.2f}{median(values):>10.2f}{max(values):>10.2f}   {goal}'.rstrip())
    return '\n'.join(lines)


def _route(args):
    import occurrence
    if args.runs < 1:
        raise ValueError('O número de rodadas deve ser positivo.')
    if args.ocorrencia not in {item['id'] for item in occurrence.list_occurrences()}:
        raise ValueError(f'Ocorrência desconhecida: {args.ocorrencia}')
    floors = {key: getattr(args, key) for key in FLOORS}
    ceilings = {key: getattr(args, key) for key in CEILINGS}
    root = _root()
    root.mkdir(parents=True, exist_ok=True)
    directory = Path(mkdtemp(prefix=args.ocorrencia + '-', dir=root))
    runs, failures, goals = [], [], []
    for index in range(1, args.runs + 1):
        log = directory / f'{index}.log'
        with log.open('w', encoding='utf-8') as out:
            code = subprocess.run([*LAUNCH, 'case', '--ocorrencia', args.ocorrencia,
                                   '--sim-fps', str(args.sim_fps), '--resgate', directory / str(index)],
                                  cwd=diagnostics.ROOT, stdout=out, stderr=subprocess.STDOUT, check=False).returncode
        text = log.read_text(encoding='utf-8', errors='replace')
        try:
            if code:
                raise ValueError(f'O percurso terminou com código {code}: ' + (text.strip().splitlines() or ['sem saída'])[-1])
            run = parse(text)
        except ValueError as error:
            failures.append(dict(run=index, error=str(error), log=str(log)))
            continue
        runs.append(run)
        if keys := missed(run, floors, ceilings):
            goals.append(dict(run=index, missed=keys))
    if runs and not args.json:
        print(f'{args.ocorrencia}: {len(runs)} de {args.runs} rodadas concluídas\n{table(runs, floors, ceilings)}', flush=True)
    return dict(ok=not failures and not goals, occurrence=args.ocorrencia, sim_fps=args.sim_fps, directory=str(directory),
                failures=failures, goals_failed=goals, runs=runs)


def register(commands):
    parser = commands.add_parser('route', help='Repetir o percurso automático de uma ocorrência e conferir as metas')
    parser.add_argument('ocorrencia', help='ID da ocorrência (ex.: caso-01)')
    parser.add_argument('--runs', type=int, default=3, help='Número de rodadas (padrão: 3)')
    parser.add_argument('--sim-fps', type=int, choices=(30, 60, 144), default=60,
                        help='Passos de simulação por segundo, não a meta de desempenho (padrão: 60)')
    for key, goal in FLOORS.items():
        parser.add_argument('--' + key, type=float, default=goal, help=f'Mínimo de {LABELS[key].replace("%", "%%")} (padrão: {goal:g})')
    for key, goal in CEILINGS.items():
        parser.add_argument('--' + key, type=float, default=goal, help=f'Máximo de {LABELS[key]} (padrão: {goal:g})')
    parser.set_defaults(handler=_route)
