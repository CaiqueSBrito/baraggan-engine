"""Medições de leitura regional em um projeto descartável, sem renderização."""
import contextlib
import json
import math
import os
from pathlib import Path
import stat
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

import startup_bench


def _route(folder, scenario, params):
    import project
    import terrain_grid

    allowed = {'from', 'to', 'steps', 'interval_ms'}
    unknown = set(params) - allowed
    if unknown:
        raise ValueError(f'bench streaming: opções desconhecidas: {", ".join(sorted(unknown))}')
    if ('from' in params) != ('to' in params):
        raise ValueError('informe --from e --to juntos')
    steps, interval = params.get('steps', 9), params.get('interval_ms', 250)
    for name, value, low, high in (('steps', steps, 2, 256), ('interval-ms', interval, 1, 10000)):
        if type(value) is not int or not low <= value <= high:
            raise ValueError(f'--{name} deve ser inteiro entre {low} e {high}')
    grid = scenario['grid']
    if 'from' in params:
        ends = []
        for name in ('from', 'to'):
            point = params[name]
            if not isinstance(point, list) or len(point) != 3:
                raise ValueError(f'--{name} deve conter [X,Y,Z] finito em metros')
            try:
                valid = all(type(v) in (int, float) and math.isfinite(v) for v in point)
            except OverflowError:
                valid = False
            if not valid:
                raise ValueError(f'--{name} deve conter [X,Y,Z] finito em metros')
            ends.append(point)
    else:
        manifest = project.read_manifest(folder, require_files=True)
        world = json.loads(manifest['WORLD'].read_text(encoding='utf-8'))['world']
        base = world.get('base', {})
        y = base.get('height', 0) + 2 if base.get('kind') == 'flat' else 2
        nx, nz = terrain_grid.validate_grid(grid)
        span = grid['region'] * grid['spacing']
        widths = [min(span, size) for size in grid['size']]
        last = [min(span, (n - ((n - 1) // grid['region']) * grid['region']) * grid['spacing'])
                for n in (nx, nz)]
        x, z = grid['origin']
        ends = [[x + widths[0] / 2, y, z + widths[1] / 2],
                [x + grid['size'][0] - last[0] / 2, y, z + grid['size'][1] - last[1] / 2]]
    limit = math.sqrt(float.fromhex('0x1.fffffep+127')) / 128
    for name, point in zip(('from', 'to'), ends):
        try:
            valid = all(type(v) in (int, float) and math.isfinite(v) for v in point)
            valid = valid and abs(point[1]) <= limit
        except OverflowError:
            valid = False
        if not valid:
            raise ValueError(f'--{name} deve conter [X,Y,Z] finito e Y dentro do limite nativo')
        if terrain_grid.locate(grid, point[0], point[2]) is None:
            raise ValueError(f'--{name} está fora da grade XZ')
    if ends[0] == ends[1]:
        raise ValueError('extremos da rota devem ser distintos')
    route = [[a * (1 - i / (steps - 1)) + b * (i / (steps - 1))
              for a, b in zip(*ends)] for i in range(steps)]
    return route, interval


def execute_project(kind, params):
    if kind not in ('streaming', 'world'):
        raise ValueError(f'benchmark desconhecido: {kind}')
    if kind == 'world' and params:
        raise ValueError(f'bench world: opções desconhecidas: {", ".join(sorted(params))}')
    source = os.environ.get('UMBRA_PROJECT')
    with TemporaryDirectory(prefix='bar-world-bench-') as temporary:
        sandbox = Path(temporary)
        folder = sandbox / 'project'
        if source:
            root = Path(source).expanduser().absolute()
            if root.is_symlink():
                raise ValueError(f'link simbólico em fonte do projeto: {root}')
            if not root.is_dir():
                raise ValueError(f'pasta do projeto não encontrada: {root}')
            startup_bench._copy_source(root, folder)
            identifier = 'project-copy-v1'
        else:
            startup_bench.world_project(folder, extent=128)
            identifier = 'world-stream-v1'
        scenario = startup_bench._scenario(folder, identifier)
        route, interval = _route(folder, scenario, params) if kind == 'streaming' else ([], 0)
        if kind == 'streaming':
            scenario['route'] = dict(points=route, interval_ms=interval)
        config = sandbox / 'config.json'
        config.write_text(json.dumps(dict(mode=kind, route=route, interval_s=interval / 1000)), encoding='utf-8')
        env = os.environ.copy()
        env.update(UMBRA_PROJECT=str(folder), UMBRA_CACHE=str(sandbox / 'cache'),
                   UMBRA_CONFIG_DIR=str(sandbox / 'config'), XDG_CACHE_HOME=str(sandbox / 'xdg-cache'),
                   XDG_CONFIG_HOME=str(sandbox / 'xdg-config'), BARAGGAN_BAKE_CPU='1')
        env.pop('BARAGGAN_PREVIEW_REGION', None)
        try:
            done = subprocess.run([sys.executable, str(Path(__file__).resolve()), '--worker', str(config)],
                                  env=env, capture_output=True, text=True, timeout=1800, check=False)
        except subprocess.TimeoutExpired as error:
            raise ValueError('tempo esgotado no benchmark (1800 s)') from error
        if done.returncode:
            raise ValueError(f'benchmark {kind}: status {done.returncode}: {done.stderr.strip()[-4000:]}')
        try:
            metrics = json.loads(done.stdout)
            rows = metrics['steps' if kind == 'streaming' else 'regions']
            if kind == 'world':
                import terrain_grid
                x, z = terrain_grid.region_key(scenario['grid'], 0, 0)
                for row in rows:
                    row['region'] = [row['chunk'][0] - x, row['chunk'][1] - z]
                fields = ('levels', 'vertices', 'indices', 'file_bytes', 'delta_memory_bytes')
                totals = dict(families=len(rows))
            else:
                fields = ('admitted', 'entered', 'departed', 'file_bytes', 'delta_memory_bytes')
                totals = dict(steps=len(rows))
            totals.update({field: sum(row[field] for row in rows) for field in fields})
            metrics['totals'] = totals
        except (ValueError, TypeError, KeyError, IndexError) as error:
            raise ValueError(f'resposta inválida do benchmark {kind}: {error}') from error
        return dict(ok=True, schema_version=1, type=kind, mode='cpu_headless',
                    units=dict(duration='ms', size='bytes', position='m'), scenario=scenario,
                    samples=dict(observed=dict(metrics=metrics)),
                    scope=('CPU síncrona: leitura dos níveis de terreno agrupados por família; '
                           'não mede FPS, Vulkan, GPU, disco físico ou page cache' if kind == 'world' else
                           'CPU síncrona: classificação e leitura de novas admissões, sem frustum ou simulação de residência/evicção; não mede FPS, Vulkan, GPU, disco físico ou page cache'))


def run(config):
    import host
    import oven
    import pack
    import project
    import world_delta

    oven.limit_workers()
    executable = host.ENGINE / 'build' / host.ENGINE_EXE
    if not executable.is_file() or not os.access(executable, os.X_OK):
        raise ValueError(f'binário nativo ausente ou não executável: {executable}; compile a engine antes de medir')
    pack.build(quiet=True)
    base = (project.BUILD / 'casa.sectors').resolve()
    studio = (project.BUILD / 'casa.studio').resolve()
    package = project.BUILD / 'casa.vig'
    if not stat.S_ISREG(base.stat().st_mode):
        raise ValueError('base SEC2 não é arquivo regular')
    with studio.open('rb') as stream:
        data = json.loads(world_delta.block(stream))
        header = stream.read(4)
        if len(header) != 4:
            raise ValueError('bloco de modelos truncado em casa.studio')
        size, = struct.unpack('<I', header)
        if stream.tell() + size > studio.stat().st_size:
            raise ValueError('bloco de modelos fora de casa.studio')
        stream.seek(size, os.SEEK_CUR)
        regional = data.get('regional', {})
        offset, delta_size = 0, 0
        if 'regional' in data:
            header = stream.read(4)
            if len(header) != 4:
                raise ValueError('bloco regional truncado em casa.studio')
            block_size, = struct.unpack('<I', header)
            offset = stream.tell()
            delta_size = regional.get('sectors', 0)
            if type(delta_size) is not int or not 0 <= delta_size <= block_size or offset + block_size > studio.stat().st_size:
                raise ValueError('tamanho regional inválido em casa.studio')
    native = dict(config, base=str(base), package_bytes=package.stat().st_size, delta=str(studio),
                  delta_offset=offset, delta_size=delta_size, removed=regional.get('removed', []),
                  exterior=data.get('exterior', {}))
    native_config = Path(os.environ['UMBRA_CONFIG_DIR']).parent / 'native.json'
    native_config.write_text(json.dumps(native), encoding='utf-8')
    try:
        done = subprocess.run([str(executable), '--benchmark-sectors', str(native_config)],
                              capture_output=True, text=True, timeout=600, check=False)
    except subprocess.TimeoutExpired as error:
        raise ValueError('tempo esgotado no benchmark nativo (600 s)') from error
    if done.returncode:
        raise ValueError(f'benchmark nativo: status {done.returncode}: {done.stderr.strip()[-4000:]}')
    try:
        result = json.loads(done.stdout)
    except ValueError as error:
        raise ValueError(f'JSON inválido do benchmark nativo: {error}') from error
    result['package_bytes'] = native['package_bytes']
    result['base_sector_bytes'] = base.stat().st_size
    return result


def _worker(config):
    from structure import Invalid
    output = os.dup(sys.stdout.fileno())
    sys.stdout.flush()
    os.dup2(sys.stderr.fileno(), sys.stdout.fileno())
    try:
        with contextlib.redirect_stdout(sys.stderr):
            result = run(json.loads(Path(config).read_text(encoding='utf-8')))
        payload = json.dumps(result, ensure_ascii=False, allow_nan=False)
        with os.fdopen(output, 'w', encoding='utf-8') as stream:
            stream.write(payload)
        return 0
    except (OSError, ValueError, RuntimeError, Invalid, KeyError, TypeError, struct.error) as error:
        print(f'preparo do benchmark: {error}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    if len(sys.argv) != 3 or sys.argv[1] != '--worker':
        raise SystemExit('uso interno: world_bench.py --worker CONFIG')
    raise SystemExit(_worker(sys.argv[2]))
