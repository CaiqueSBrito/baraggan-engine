"""Entrada do pacote Windows e lançamento do motor no Linux, sem interpretador de comandos."""
import os
from pathlib import Path
import runpy
import subprocess
import sys

from host import ENGINE, ENGINE_EXE, WINDOWS


def main(args):
    if args and (args[0] == '--project' or args[0].startswith('--project=')):
        first = args.pop(0)
        folder = args.pop(0) if first == '--project' and args else first.partition('=')[2]
        if not folder:
            sys.exit('Informe --project PASTA antes do subcomando.')
        os.environ['UMBRA_PROJECT'] = str(Path(folder).resolve())
    if WINDOWS:
        os.environ.setdefault('UMBRA_CACHE', str(Path(os.environ['LOCALAPPDATA']) / 'Baraggan' / 'Cache'))
    command = args[0] if args else ''
    modules = {'editor': 'editor', 'projects': 'editor', 'works': 'works', 'blueprint': 'blueprint',
               'scene': 'authoring', 'case': 'incident', 'help': 'tutorials', 'bar': 'bar_cli'}
    if command in modules or (command and not command.startswith('--')) or command in ('--help', '--version'):
        module = modules.get(command, 'dev')
        if command in modules:
            args.pop(0)
        if command == 'projects':
            args.insert(0, '--projects')
        sys.argv = [str(ENGINE / 'scene' / (module + '.py')), *args]
        if module == 'editor':
            # O processo de preparo usa spawn e precisa importar editor.generate pelo nome.
            import editor
            return editor.main()
        runpy.run_module(module, run_name='__main__')
        return 0
    explicit = any(arg in ('--packages', '--jogo') or arg.startswith('--packages=') for arg in args)
    if not any(arg == '--packages' or arg.startswith('--packages=') for arg in args):
        import native_module
        import project
        if '--jogo' not in args:
            import pack
            pack.ensure()
            from animation_controller_prepare import ensure
            ensure()
            args[:0] = ['--packages', str(project.BUILD)]
        if project.world_path() is not None and '--modulo' not in args:
            args[:0] = native_module.arguments()
    from climate_assets import runtime_env
    env = runtime_env(publish=not explicit)
    executable = ENGINE / 'build' / ENGINE_EXE
    if not WINDOWS:
        os.execve(executable, [executable, *args], env)
    return subprocess.call([executable, *args], env=env)


if __name__ == '__main__':
    try:
        sys.exit(main(sys.argv[1:]))
    except (OSError, ValueError, RuntimeError) as error:
        sys.exit(str(error))
