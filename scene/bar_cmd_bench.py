"""Medições isoladas do projeto em uso."""

COMMANDS = {
    'bench startup': 'Medir abertura fria e quente em CPU sem janela: ./bar bench startup [--project PASTA] [--json]',
    'bench streaming': 'Medir leitura e classificação de uma rota em CPU: ./bar bench streaming [--from JSON --to JSON] [--steps N] [--interval-ms N] [--project PASTA] [--json]',
    'bench world': 'Medir leitura das famílias de terreno em CPU: ./bar bench world [--project PASTA] [--json]',
    'bench driving': 'Medir física de direção em CPU: ./bar bench driving [--project PASTA] [--json]',
    'bench animation': 'Medir poses em CPU: ./bar bench animation [--population N] [--frames N] [--warmup N] [--project PASTA] [--json]',
    'bench compare': 'Comparar medições: ./bar bench compare --baseline ARQ --candidate ARQ [--threshold-pct N] [--project PASTA] [--json]',
}
PROJECT_COMMANDS = frozenset(COMMANDS)


def execute(doc, name, params):
    if name == 'bench compare':
        import bench_compare
        return bench_compare.execute(params)
    if name == 'bench animation':
        import hashlib
        import project

        unknown = set(params) - {'population', 'frames', 'warmup'}
        if unknown:
            raise ValueError(f'{name}: opções desconhecidas: {", ".join(sorted(unknown))}')
        args = {}
        for key, default, low, high in (('population', 16, 2, 64), ('frames', 120, 1, 3600),
                                        ('warmup', 30, 0, 3600)):
            value = params.get(key, default)
            if type(value) is not int or not low <= value <= high:
                raise ValueError(f'--{key} deve ser inteiro entre {low} e {high}')
            args[key] = value
        cast = project.BUILD / 'elenco.vig'
        if not cast.is_file():
            raise ValueError(f'elenco preparado ausente: {cast}')
        digest = hashlib.sha256()
        digest.update(b'elenco.vig\0')
        with cast.open('rb') as stream:
            digest.update(hashlib.file_digest(stream, 'sha256').digest())
        digest.update(b'movimento.vig\0')
        try:
            with cast.with_name('movimento.vig').open('rb') as stream:
                motion_digest = hashlib.file_digest(stream, 'sha256').digest()
        except FileNotFoundError:
            digest.update(b'ausente\0')
        else:
            digest.update(b'presente\0')
            digest.update(motion_digest)
        import animation_bench
        result = animation_bench.measure(**args)
        if not result['ok']:
            return result
        return dict(ok=True, schema_version=1, type='animation', mode='cpu_headless',
                    units=dict(duration='ms', memory='MiB'),
                    scenario=dict(id='resident-poses-v1', source_digest=digest.hexdigest(), **args),
                    samples=dict(observed=dict(metrics=dict(runs=result['runs']))),
                    proof=result['proof'], scope='CPU de pose e RSS, sem GPU ou FPS')
    if name == 'bench driving':
        if params:
            raise ValueError(f'{name}: opções desconhecidas: {", ".join(sorted(params))}')
        import driving_bench
        return driving_bench.execute_project()
    if name == 'bench startup':
        if params:
            raise ValueError(f'{name}: opções desconhecidas: {", ".join(sorted(params))}')
        import startup_bench
        return startup_bench.execute_project()
    import world_bench
    return world_bench.execute_project(name.removeprefix('bench '), params)
