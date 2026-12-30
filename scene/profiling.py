"""Uma coleta Vulkan para seis consultas. Comparar apenas medições equivalentes."""
from datetime import datetime, timezone
import json
import math
from pathlib import Path
import re
import subprocess
from tempfile import mkdtemp

import diagnostics
from host import ENGINE_EXE
import project

ROUTE = 'sala-day-rain-120warm-10s-off-on-v1'


def _root():
    return project.BUILD / 'dev' / 'profiles'
SECTIONS = {
    'gpu': ('effects_ms', 'timing', 'expensive_models', 'off_camera_shadows'),
    'cpu': ('cpu_ms', 'timing', 'loading_ms', 'pointers_new_main'),
    'memory': ('vma_bytes', 'ram_owned_bytes', 'pointers_new_main', 'models', 'textures'),
    'textures': ('stream', 'textures', 'oversized_candidates'),
    'physics': ('physics',),
    'shaders': ('shader_stages', 'effects_ms', 'loading_ms'),
}
STAGES = dict(sun='shadow.vert.slang', lamp='shadow.vert.slang', beam='shadow.vert.slang',
              probe='room.vert.slang + room.frag.slang (PROBE)', materials='room.vert.slang + room.frag.slang',
              glass='glass.vert.slang + glass.frag.slang', lighting='screen.vert.slang + lighting.frag.slang',
              dust='dust.vert.slang + dust.frag.slang', meter='meter.comp.slang',
              resolve='screen.vert.slang + resolve.frag.slang')
THRESHOLDS = dict(fps=160, low=90, gpu_ms=6.25, vram_mib=1.5e9 / 2**20, rss_mib=1e9 / 2**20)
IDENTITY = ('adapter', 'width', 'height', 'route', 'present_mode')


def _goals(run):
    return {key: run[key] > limit if key in ('fps', 'low') else
            run[key] < limit if key == 'gpu_ms' else run[key] <= limit for key, limit in THRESHOLDS.items()}


def _resources(run, batches, index):
    stream = run['stream']
    resident, slots = stream['resident'], set(stream['pages'])
    full = run['vma_bytes']['textures'] / (resident + stream['capacity'])
    reduced = len(index['layers']) - resident
    small = run['vma_bytes']['thumbnails'] / reduced if reduced else 0
    textures = []
    for layer, name in enumerate(index['layers']):
        high = layer < resident or layer in slots
        textures.append(dict(layer=layer, name=name, side=1024 if high else 256,
                             estimated_bytes=round((full if high else 0) + (small if layer >= resident else 0)),
                             max_box_px=0, visible_batches=0))
    for layer, triangles, visible, shadows, probes, pixels in batches:
        tex = textures[layer]
        if visible:
            tex['max_box_px'] = max(tex['max_box_px'], math.ceil(pixels))
            tex['visible_batches'] += 1
    models = []
    for item in index['objects']:
        start = item['batch']
        parts = batches[start:start+item['count']]
        if len(parts) != item['count']:
            raise ValueError('Índice de modelos não corresponde ao perfil; execute ./engine/run project build.')
        triangles = sum(b[1] for b in parts)
        camera, shadows, probes = (sum(b[1]*b[k] for b in parts) for k in (2, 3, 4))
        models.append(dict(path='A/'+item['path'], triangles=triangles, layers=sorted({b[0] for b in parts}),
                           geometry_bytes=item['vertices']*run['vertex_bytes'] + triangles*12,
                           camera_triangles=camera, shadow_triangles=shadows, probe_triangles=probes,
                           submitted_triangles=camera + shadows + probes))
    models.sort(key=lambda x: -x['submitted_triangles'])
    run.update(models=models, textures=textures, shader_stages=STAGES,
               expensive_models=[m['path'] for m in models[:10] if m['submitted_triangles']],
               off_camera_shadows=[m['path'] for m in models if m['shadow_triangles'] and not m['camera_triangles']],
               oversized_candidates=[t['name'] for t in textures if t['layer'] >= resident and t['side'] == 1024
                                     and 0 < t['max_box_px'] <= 256])


def _collect():
    import pack

    pack.ensure()
    root = _root()
    root.mkdir(exist_ok=True, parents=True)
    directory = Path(mkdtemp(prefix=datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ-'), dir=root))
    raw, log = directory / 'samples.txt', directory / 'engine.log'
    with log.open('wb') as out:
        result = subprocess.run([diagnostics.BUILD / ENGINE_EXE, '--packages', str(project.BUILD),
                                 '--profile', raw, '--no-hud'],
                                stdout=out, stderr=subprocess.STDOUT)
    if result.returncode or not raw.is_file():
        raise RuntimeError(f'Perfil incompleto: {log}: {log.read_text(errors="replace")[-1500:]}')
    index = json.loads((project.BUILD / 'casa.edit.json').read_text())
    runs = []
    with raw.open() as source:
        for line in source:
            if line.startswith('{'):
                runs.append(json.loads(line))
                runs[-1]['batches'] = []
            else:
                *counts, pixels = line.split()
                runs[-1]['batches'].append((*map(int, counts), float(pixels)))
    if [run['flashlight'] for run in runs] != [False, True]:
        raise ValueError(f'Esperadas duas medições de lanterna: {raw}')
    data = {key: runs[0][key] for key in ('version', 'adapter', 'width', 'height', 'present_mode')}
    for run in runs:
        for key, value in data.items():
            if run.pop(key) != value:
                raise ValueError(f'Medições divergentes em {key}: {raw}')
        _resources(run, run.pop('batches'), index)
        run['goals'] = _goals(run)
    data.update(format=1, route=ROUTE, runs=runs, log=str(log), thresholds=THRESHOLDS,
                goals_passed=(data['width'], data['height']) == (1920, 1080) and
                             all(all(run['goals'].values()) for run in runs),
                scope=['Tempos GPU por passagem, incluindo barreiras. Custo por objeto em triângulos enviados, não em ms.',
                       'Sombras fora da câmera e páginas grandes para a caixa projetada são candidatas a revisão, não desperdício comprovado.',
                       'VMA por grupo; rateio por par cor/normal com mipmaps. Geometria por modelo sem texturas compartilhadas.',
                       'RSS do processo; RAM por estruturas próprias e buffers mapeados, não soma de RSS. new/new[] comuns na thread principal do build de desenvolvimento.',
                       'Exploração real em repouso inclui colisões e mira. Áudio mede atualização, não o mixer. Sem destruição ou Jolt.'])
    validate_profile(data)
    path = directory / 'profile.json'
    diagnostics.write_json(path, data)
    return data, path


def validate_profile(data):
    if (not isinstance(data, dict) or type(data.get('format')) is not int or data['format'] != 1 or
            type(data.get('goals_passed')) is not bool or
            not all(isinstance(data.get(k), str) and data[k] for k in ('version', 'adapter', 'route', 'present_mode')) or
            not all(type(data.get(k)) is int and data[k] > 0 for k in ('width', 'height')) or
            not isinstance(data.get('runs'), list) or len(data['runs']) != 2):
        raise ValueError('Perfil inválido: faltam os metadados ou uma medição da lanterna.')
    for mode, run in zip((False, True), data['runs']):
        if (not isinstance(run, dict) or run.get('flashlight') is not mode or not all(
                type(run.get(k)) in (int, float) and 0 < run[k] < math.inf for k in THRESHOLDS)):
            raise ValueError('Métricas ausentes ou inválidas no perfil.')
    return data


def _load(path):
    return validate_profile(json.loads(path.read_text(encoding='utf-8')))


def _profile(args):
    data, path = (_load(args.input), args.input.resolve()) if args.input else _collect()
    if args.output:
        path = args.output.resolve()
        diagnostics.write_json(path, data)
    fields = ('flashlight', *THRESHOLDS, *SECTIONS[args.section])
    return dict(ok=True, profile=str(path), section=args.section, goals_passed=data['goals_passed'],
                runs=[{k: run[k] for k in fields} for run in data['runs']], **{k: data[k] for k in IDENTITY})


def _baseline(value):
    path = Path(value)
    if path.is_file():
        return path.resolve()
    if re.fullmatch(r'\d+(?:\.\d+)+', value):
        for candidate in sorted(_root().glob('*/profile.json'), reverse=True):
            if _load(candidate)['version'] == value:
                return candidate
    raise ValueError(f'Referência ausente: {value}. Use um JSON medido ou uma versão já medida.')


def _compare(args):
    baseline = _baseline(args.baseline)
    if not 0 <= args.tolerance < 100:
        raise ValueError('A tolerância percentual deve estar entre 0 e 100 (exclusivo).')
    before = _load(baseline)
    after, current = (_load(args.current), args.current.resolve()) if args.current else _collect()
    different = [key for key in IDENTITY if before[key] != after[key]]
    if different or current.samefile(baseline):
        return dict(ok=False, status='incompatible', fields=different or ['same_file'])
    if before.get('log') and before['log'] == after.get('log'):
        return dict(ok=False, status='incompatible', fields=['same_collection'])
    comparisons = []
    below = (after['width'], after['height']) != (1920, 1080)
    regression = False
    for old, new in zip(before['runs'], after['runs']):
        change = {key: 100*(new[key]/old[key]-1) for key in THRESHOLDS}
        worse = [key for key, pct in change.items() if (pct if key not in ('fps', 'low') else -pct) > args.tolerance]
        failed = [key for key, passed in _goals(new).items() if not passed]
        below |= bool(failed)
        regression |= bool(worse)
        comparisons.append(dict(flashlight=new['flashlight'], delta_percent=change, regressions=worse, goals_failed=failed))
    status = 'regression' if regression else 'below_goal' if below else 'passed'
    return dict(ok=status == 'passed', status=status, baseline=str(baseline), current=str(current),
                tolerance_percent=args.tolerance, runs=comparisons)


def register(commands):
    profile = commands.add_parser('profile', help='Medir a cena em 1080p nativo, lanterna desligada e ligada')
    profile.add_argument('section', choices=SECTIONS)
    profile.add_argument('--output', type=Path, help='Gravar o perfil completo em JSON')
    profile.add_argument('--input', type=Path, help='Consultar outra seção sem medir novamente')
    profile.set_defaults(handler=_profile)
    group = commands.add_parser('benchmark', help='Detectar regressões entre perfis equivalentes')
    compare = group.add_subparsers(required=True).add_parser('compare')
    compare.add_argument('--baseline', required=True, help='JSON anterior ou versão já medida localmente')
    compare.add_argument('--current', type=Path, help='Usar uma coleta existente em vez de medir novamente')
    compare.add_argument('--tolerance', type=float, default=5., help='Piora percentual tolerada por métrica (padrão: 5)')
    compare.set_defaults(handler=_compare)
