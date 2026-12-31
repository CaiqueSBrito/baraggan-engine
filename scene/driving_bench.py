"""Medição síncrona da física de direção nativa, sem renderização."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


def execute_project():
    import host
    import vehicle

    truck = vehicle.load()
    profile = vehicle.profile(truck, [0, 0, 0])
    if not profile:
        raise ValueError('o projeto não declara um veículo com perfil dirigível')
    executable = host.ENGINE / 'build' / host.ENGINE_EXE
    if not executable.is_file() or not os.access(executable, os.X_OK):
        raise ValueError(f'binário nativo ausente ou não executável: {executable}; compile a engine antes de medir')
    encoded = json.dumps(profile, sort_keys=True, separators=(',', ':'),
                         ensure_ascii=False, allow_nan=False).encode('utf-8')
    digest = hashlib.sha256(encoded).hexdigest()
    with TemporaryDirectory(prefix='bar-driving-') as temporary:
        path = Path(temporary) / 'profile.json'
        path.write_bytes(encoded)
        try:
            done = subprocess.run([str(executable), '--benchmark-driving', str(path)],
                                  capture_output=True, text=True, timeout=30, check=False)
        except subprocess.TimeoutExpired as error:
            raise ValueError('tempo esgotado no benchmark de direção (30 s)') from error
        if done.returncode:
            raise ValueError(f'benchmark de direção: status {done.returncode}: {done.stderr.strip()}')
        try:
            result = json.loads(done.stdout)
            routes = result['routes']
            scenario_routes = [dict(id=route['id'], wetness=route['wetness'],
                                    stages=[dict(id=stage['id'], frames=stage['frames'],
                                                 controls=stage['controls'])
                                            for stage in route['stages']]) for route in routes]
            cpu_ms = sum(route['cpu_ms'] for route in routes)
            scenario = dict(id='jolt-driving-v1', source_digest=digest, step_hz=result['step_hz'],
                            physics_hz=result['physics_hz'], warmup_frames=result['warmup_frames'],
                            routes=scenario_routes)
        except (ValueError, TypeError, KeyError) as error:
            raise ValueError(f'resposta inválida do benchmark de direção: {error}') from error
    return dict(ok=True, schema_version=1, type='driving', mode='cpu_headless',
                units=dict(duration='ms', position='m', speed='m/s', rate='Hz'),
                scenario=scenario, samples=dict(observed=dict(metrics=dict(routes=routes, cpu_ms=cpu_ms))),
                scope=('Passo físico fixo de 120 Hz, avançado em quadros de 60 Hz; '
                       'tempo decorrido no caminho síncrono da CPU, sem FPS ou GPU; '
                       'não simula combustível nem falhas.'))
