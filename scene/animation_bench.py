"""Medição isolada de poses; o registro 10C chamará measure()."""
import argparse
import json
from pathlib import Path
import shlex
import subprocess
from tempfile import TemporaryDirectory
from unittest import SkipTest

import probes
import project


def _validate(population, frames=1, warmup=0):
    if not isinstance(population, int) or not 2 <= population <= 64:
        raise ValueError('population deve estar entre 2 e 64')
    if not isinstance(frames, int) or frames < 1 or not isinstance(warmup, int) or warmup < 0:
        raise ValueError('frames deve ser positivo e warmup não negativo')


def _build(folder):
    cast = project.BUILD / 'elenco.vig'
    if not cast.is_file():
        raise RuntimeError(f'elenco preparado ausente: {cast}')
    env = probes.environment()
    result = subprocess.run(['ninja', '-t', 'commands', 'vigilia-engine'], cwd=probes.BUILD,
                            env=env, text=True, capture_output=True, check=True)
    words = shlex.split(result.stdout.splitlines()[-1])
    link = words[words.index('&&') + 1:]
    link = link[:link.index('&&')] if '&&' in link else link
    mains = [word for word in link if word.endswith('/main.cpp.o')]
    actors = [word for word in link if word.endswith('/actors.cpp.o')]
    if len(mains) != 1 or len(actors) != 1:
        raise RuntimeError('build nativa não contém objetos main e actors identificáveis; faça build explícita')
    main, actor = (probes.BUILD / mains[0], probes.BUILD / actors[0])
    sources = [probes.ENGINE / 'src/actors/actors.cpp', probes.ENGINE / 'src/actors/actors.hpp']
    if not main.is_file() or not actor.is_file() or any(actor.stat().st_mtime_ns < p.stat().st_mtime_ns for p in sources):
        raise RuntimeError('objetos da engine ausentes ou Actors desatualizado; faça build explícita da engine')
    try:
        command = probes.template(mains[0], env)
    except SkipTest as error:
        raise RuntimeError(f'build nativa ausente: {error}') from error
    obj = folder / 'animation_bench_probe.o'
    exe = folder / 'animation_bench_probe'
    source = probes.ENGINE / 'tests/native/animation_bench_probe.cpp'
    subprocess.run([*command, '-iquote', str(probes.ENGINE / 'src'), '-c', str(source), '-o', str(obj)],
                   cwd=probes.BUILD, env=env, text=True, capture_output=True, check=True)
    link[link.index(mains[0])] = str(obj)
    link[link.index('-o') + 1] = str(exe)
    subprocess.run(link, cwd=probes.BUILD, env=env, text=True, capture_output=True, check=True)
    return exe, cast, env


def _run(exe, cast, folder, env, *args):
    folder.mkdir()
    result = subprocess.run([str(exe), str(cast), str(folder), *map(str, args)], env=env,
                            text=True, capture_output=True, timeout=45)
    if result.returncode:
        raise RuntimeError(f'sonda {args}: {result.stderr.strip()}')
    data = json.loads(result.stdout)
    if not data.get('ok'):
        raise RuntimeError(f'sonda {args}: {data}')
    return data


def _error(error):
    if isinstance(error, subprocess.CalledProcessError):
        return (error.stderr or str(error)).strip()
    return str(error)


def verify(*, population=8):
    try:
        _validate(population)
        with TemporaryDirectory(dir=project.BUILD, prefix='animation-bench-') as directory:
            root = Path(directory)
            exe, cast, env = _build(root)
            return _run(exe, cast, root / 'verify', env, 'verify', population)
    except (ValueError, OSError, RuntimeError, subprocess.SubprocessError, json.JSONDecodeError, IndexError) as error:
        return {'ok': False, 'error': _error(error)}


def measure(*, population=16, frames=120, warmup=30):
    try:
        _validate(population, frames, warmup)
        with TemporaryDirectory(dir=project.BUILD, prefix='animation-bench-') as directory:
            root = Path(directory)
            exe, cast, env = _build(root)
            proof = _run(exe, cast, root / 'verify', env, 'verify', population)
            runs = []
            for distance in ('near', 'far', 'hidden'):
                for reduce in (False, True):
                    pair = []
                    for parallel in (False, True):
                        row = _run(exe, cast, root / f'{distance}-{int(reduce)}-{int(parallel)}', env,
                                   distance, int(reduce), int(parallel), population, frames, warmup)
                        pair.append(row)
                        runs.append(row)
                    for key in ('population', 'controlled', 'uncontrolled', 'markers', 'ends', 'bodies',
                                'evaluations', 'ik_evaluations'):
                        if pair[0][key] != pair[1][key]:
                            raise RuntimeError(f'{distance} reduce={reduce}: {key} diverge entre serial e paralelo')
            for row in runs[1:]:
                for key in ('population', 'controlled', 'uncontrolled', 'markers', 'ends', 'bodies'):
                    if row[key] != runs[0][key]:
                        raise RuntimeError(f'contagem {key} diverge entre cenários')
            return dict(ok=True, population=population, frames=frames, warmup=warmup, runs=runs, proof=proof)
    except (ValueError, OSError, RuntimeError, subprocess.SubprocessError, json.JSONDecodeError, IndexError, KeyError) as error:
        return dict(ok=False, population=population, frames=frames, warmup=warmup, error=_error(error))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--verify', action='store_true')
    parser.add_argument('--population', type=int)
    parser.add_argument('--frames', type=int, default=120)
    parser.add_argument('--warmup', type=int, default=30)
    args = parser.parse_args()
    result = (verify(population=args.population if args.population is not None else 8) if args.verify else
              measure(population=args.population if args.population is not None else 16,
                      frames=args.frames, warmup=args.warmup))
    print(json.dumps(result, ensure_ascii=False))
    return 0 if result['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
