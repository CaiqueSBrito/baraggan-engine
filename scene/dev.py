"""Ponto de entrada das ferramentas de desenvolvimento de VIGÍLIA."""
import argparse
import fcntl
import json
import os
from pathlib import Path
import subprocess
import sys

import bench
import cast_cli
import change
import diagnostics
import import_unity
import live
import play
import profiling
import project
import projects
import render
import replay
import route
import species_cli
from structure import Invalid
import verification

ENGINE = Path(__file__).resolve().parents[1]
BUILD = ENGINE / 'build'
DEV = BUILD / 'dev'


def compile_resources(args):
    DEV.mkdir(parents=True, exist_ok=True)
    with (DEV / 'build.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        return compile_locked(args)


def compile_locked(args):
    log = DEV / 'last-build.log'
    if args.command == 'reload':
        live.request('status')
        if args.resource in ('materials', 'textures', 'models'):
            import pack

            packages = pack.build(quiet=args.json)
            return dict(
                ok=True,
                target=args.resource,
                packages=packages,
                live=live.request('reload', resource=args.resource) or 'sem sessão aberta',
            )
        targets = ['shaders']
    elif args.command == 'rebuild':
        targets = ['daylight']
    else:
        targets = ['vigilia-engine', 'umbra-menu', 'daylight']
    commands = []
    cache = BUILD / 'CMakeCache.txt'
    lines = cache.read_text().splitlines() if cache.is_file() else []
    configured = (BUILD / 'build.ninja').is_file() and 'VIGILIA_DEVELOPMENT:BOOL=ON' in lines
    if not configured or (args.command == 'build' and not args.affected):
        commands.append(['cmake', '-S', ENGINE, '-B', BUILD, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
                         '-DVIGILIA_DEVELOPMENT=ON'])
    commands.append(['cmake', '--build', BUILD, '--parallel', '1', '--target', *targets])
    if args.command == 'rebuild':
        commands.append([sys.executable, ENGINE / 'scene/bake.py', BUILD / 'libdaylight.so',
                         project.BUILD / 'casa.vig', '--room', args.room])
    result = dict(ok=True, target=targets[0] if len(targets) == 1 else targets, log=str(log))
    with log.open('w', encoding='utf-8') as out:
        for command in commands:
            with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  text=True, errors='replace') as process:
                for line in process.stdout:
                    out.write(line)
                    if not args.json:
                        print(line, end='', file=sys.stderr, flush=True)
                    if line.startswith('{'):
                        try:
                            result['preparation'] = json.loads(line)
                        except ValueError:
                            pass
            if process.returncode:
                out.flush()
                return dict(ok=False, error=log.read_text()[-3000:], log=str(log))
    if args.command == 'build':
        if not getattr(args, 'engine_only', False):
            has_project = bool(os.environ.get('UMBRA_PROJECT')) or (ENGINE.parent / 'projeto' / 'projeto.json').is_file()
            if has_project:
                import pack

                result['packages'] = pack.build(quiet=args.json)
        diagnostics.snapshot()
    else:
        result['live'] = live.request('reload', resource=args.resource, optional=args.command == 'rebuild') \
            or 'sem sessão aberta'
    return result


def main():
    parser = argparse.ArgumentParser(prog='./engine/run', description='UmbraCore Engine 1.0.0 · desenvolvimento',
        epilog='Também: ./engine/run [opções do jogo] | editor | projects | scene | blueprint. Use --json após o subcomando.')
    parser.add_argument('--json', action='store_true', help='Saída compacta para automação')
    commands = parser.add_subparsers(dest='command', required=True)
    build = commands.add_parser('build', help='Configurar e compilar o executável de desenvolvimento')
    build.add_argument('--affected', action='store_true', help='Reaproveitar o grafo de dependências do Ninja')
    build.add_argument('--engine-only', action='store_true', help='Compilar apenas a engine, sem gerar pacotes do projeto')
    build.set_defaults(handler=compile_resources)
    reload = commands.add_parser('reload', help='Recompilar e publicar na janela live aberta')
    reload.add_argument('resource', choices=('shaders', 'materials', 'textures', 'models'))
    reload.set_defaults(handler=compile_resources)
    rebuild = commands.add_parser('rebuild', help='Recalcular luz e publicar só no ambiente selecionado')
    rebuild.add_argument('resource', choices=('lighting',))
    rebuild.add_argument('--room', required=True)
    rebuild.set_defaults(handler=compile_resources)
    for module in (bench, cast_cli, change, diagnostics, live, play, projects, replay, render, profiling, verification, import_unity, species_cli):
        module.register(commands)
    route.register(commands)
    args = parser.parse_args([arg for arg in sys.argv[1:] if arg != '--json'])
    args.json = '--json' in sys.argv[1:]
    try:
        result = args.handler(args)
    except Invalid as error:
        result = dict(ok=False, error=str(error), detail=error.detail)
    except (OSError, ValueError, RuntimeError, KeyError, subprocess.SubprocessError) as error:
        result = dict(ok=False, error=str(error))
    success = result.get('ok', True)
    print(json.dumps(result, ensure_ascii=False, allow_nan=False, indent=None if args.json else 2,
                     separators=(',', ':') if args.json else None), file=sys.stdout if success else sys.stderr)
    return 0 if success else 1


if __name__ == '__main__':
    sys.exit(main())
