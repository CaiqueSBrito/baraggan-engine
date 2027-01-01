"""Ponto de entrada das ferramentas de desenvolvimento da Baraggan Engine."""
import argparse
from host import DAYLIGHT, WINDOWS, lock_file, ram
import json
import os
from pathlib import Path
import subprocess
import sys

import cast_cli
import diagnostics
import import_unity
import live
import native_module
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
import vehicle_authoring

ENGINE = Path(__file__).resolve().parents[1]
BUILD = ENGINE / 'build'
DEV = BUILD / 'dev'


def compilers(meminfo=Path('/proc/meminfo')):
    """Compiladores ao mesmo tempo: até 1,2 GiB para cada um, com um quarto da RAM de reserva e metade dos núcleos livre."""
    try:
        if WINDOWS:
            free, total = (size / 2**30 for size in ram())
        else:
            fields = dict(line.split(':', 1) for line in meminfo.read_text().splitlines())
            free, total = (int(fields[name].split()[0]) / 2**20 for name in ('MemAvailable', 'MemTotal'))
    except (OSError, KeyError):
        return 1  # Sem a leitura do Linux, não arrisca a memória.
    return max(1, min((os.cpu_count() or 2) // 2, int((free - total / 4) / 1.2)))


def compile_resources(args):
    DEV.mkdir(parents=True, exist_ok=True)
    with (DEV / 'build.lock').open('a') as lock:
        lock_file(lock)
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
    with_module = getattr(args, 'module', False)
    source = ''
    has_project = bool(os.environ.get('UMBRA_PROJECT')) or (ENGINE.parent / 'projeto' / 'projeto.json').is_file()
    trusted = args.command == 'build' and has_project and native_module.trusted_source()
    if with_module and not project.native_module():
        raise ValueError('Defina modulo em projeto.json antes de usar build --module.')
    if with_module or trusted:
        source = project.ROOT / 'nativo'
        targets.append('modulo')
    cached_module = any(line.startswith('BARAGGAN_MODULO:') and line.partition('=')[2] for line in lines)
    if not configured or source or cached_module or (args.command == 'build' and not args.affected):
        commands.append(['cmake', '-S', ENGINE, '-B', BUILD, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
                         '-DVIGILIA_DEVELOPMENT=ON', f'-DBARAGGAN_MODULO={source}'])
    commands.append(['cmake', '--build', BUILD, '--parallel', str(compilers()), '--target', *targets])
    if args.command == 'rebuild':
        commands.append([sys.executable, ENGINE / 'scene/bake.py', BUILD / DAYLIGHT,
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
        if source:
            result.update(native_module.approve(args))
            if with_module:
                native_module.trust_source()
        if not getattr(args, 'engine_only', False) and has_project:
            import pack

            result['packages'] = pack.build(quiet=args.json)
        diagnostics.snapshot()
    else:
        result['live'] = live.request('reload', resource=args.resource, optional=args.command == 'rebuild') \
            or 'sem sessão aberta'
    return result


def main():
    parser = argparse.ArgumentParser(prog='./engine/run', description='Baraggan Engine · Pré-alpha',
        epilog='Também: ./engine/run [opções do jogo] | editor | projects | scene | blueprint. Use --json após o subcomando.')
    parser.add_argument('--json', action='store_true', help='Saída compacta para automação')
    if '--version' in sys.argv:
        print('Baraggan Engine', diagnostics._version(diagnostics.MANIFEST.read_text(encoding='utf-8')))
        return 0
    commands = parser.add_subparsers(dest='command', required=True)
    build = commands.add_parser('build', help='Configurar e compilar o executável de desenvolvimento')
    build.add_argument('--affected', action='store_true', help='Reaproveitar o grafo de dependências do Ninja')
    modes = build.add_mutually_exclusive_group()
    modes.add_argument('--engine-only', action='store_true', help='Compilar apenas a engine, sem gerar pacotes do projeto')
    modes.add_argument('--module', action='store_true', help='Compilar e autorizar também o código nativo do projeto confiável')
    trust = commands.add_parser('module-trust', help='Autorizar o binário nativo atual de um projeto confiável')
    trust.set_defaults(handler=native_module.approve)
    build.set_defaults(handler=compile_resources)
    reload = commands.add_parser('reload', help='Recompilar e publicar na janela live aberta')
    reload.add_argument('resource', choices=('shaders', 'materials', 'textures', 'models'))
    reload.set_defaults(handler=compile_resources)
    rebuild = commands.add_parser('rebuild', help='Recalcular luz e publicar só no ambiente selecionado')
    rebuild.add_argument('resource', choices=('lighting',))
    rebuild.add_argument('--room', required=True)
    rebuild.set_defaults(handler=compile_resources)
    if not WINDOWS:
        import bench
        bench.register(commands)
    import animation_cli
    import change
    import climate_prepare
    for module in (animation_cli, cast_cli, change, climate_prepare, diagnostics, live, play, projects, replay, render, profiling, verification,
                   import_unity, species_cli, vehicle_authoring):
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
