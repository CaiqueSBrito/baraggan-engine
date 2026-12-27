"""Exporta o projeto ativo numa pasta que joga sem a engine e sem Python."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

import play
import project
from structure import Invalid

ENGINE = Path(__file__).resolve().parents[1]
BUILD = ENGINE / 'build'
# O índice de edição fica: só o editor e o terminal o leem.
_PACKAGE = ('casa.vig', 'casa.studio', 'casa.estrutura', 'casa.sectors')
# O resto (Vulkan, X11, Wayland, som) vem do sistema de quem joga, junto do driver.
_LIBRARIES = ('libSDL3.so.0', 'libstdc++.so.6', 'libgcc_s.so.1')
_MARK = Path('dados') / 'jogo.json'
_START = '''#!/bin/sh
here=$(dirname -- "$(readlink -f -- "$0")")
export LD_LIBRARY_PATH="$here/motor/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
exec "$here/motor/vigilia-engine" --jogo "$here/dados/jogo.json" "$@"
'''


def folder_name(name):
    """Nome de pasta válido em qualquer sistema."""
    return re.sub(r'[\x00-\x1f/\\:*?"<>|]', '-', name).strip(' .') or 'jogo'


def destination(folder=None):
    return Path(folder or project.ROOT / 'exportado').expanduser().resolve() / folder_name(project.name())


def _copy(source, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy(source, target)


def _libraries():
    listing = subprocess.run(['ldd', BUILD / 'vigilia-engine'], capture_output=True, text=True, check=True).stdout
    found = dict(re.findall(r'^\s*(\S+) => (/\S.*) \(0x', listing, re.M))
    # Num motor ligado estaticamente à libstdc++, ela não aparece na lista e não precisa ir.
    for name in _LIBRARIES:
        if name in found:
            yield name, Path(found[name])
        elif name in listing:
            raise Invalid('export', name, 'biblioteca não encontrada', 'Confira a instalação do SDK com ./engine/run doctor.')


def _motor(target):
    if not (BUILD / 'vigilia-engine').is_file():
        raise Invalid('export', 'motor', 'a engine não está compilada', 'Execute ./engine/run build.')
    for name in ('vigilia-engine', *(p.name for p in BUILD.glob('*.spv')),
                 *(p.name for p in BUILD.glob('libnvidia-ngx-dlss.so.*'))):
        _copy(BUILD / name, target / 'motor' / name)
    for name, source in _libraries():
        _copy(source, target / 'motor' / 'lib' / name)
    for name in ('NotoSans-Regular.ttf', 'OFL.txt'):
        _copy(ENGINE / 'assets' / 'Fonts' / name, target / 'assets' / 'Fonts' / name)
    # MIT e zlib pedem que o texto da licença acompanhe cada cópia do programa.
    for source, name in ((ENGINE / 'LICENSE', 'Baraggan.txt'), (ENGINE / 'TERCEIROS.md', 'Terceiros.md'),
                         (BUILD / 'dlss' / 'LICENSE.txt', 'NVIDIA-DLSS.txt'),
                         *((p, p.name) for p in sorted((ENGINE / 'licencas').glob('*.txt')))):
        if source.is_file():
            _copy(source, target / 'licencas' / name)


def _credits():
    parts = (project.BUILD / 'audio_credits.txt', project.BUILD / 'elenco_creditos.txt',
             ENGINE / 'assets' / 'Motion' / 'Creditos-Movimento.txt')
    return '\n\n'.join(part.read_text(encoding='utf-8').strip() for part in parts if part.is_file()) + '\n'


def _data(game, source, target):
    """Copia pacotes e manifestos citados no jogo e reescreve os caminhos para a pasta nova."""
    def package(relative, folder):
        origin = (source / relative).resolve()
        if folder != target or not (target / 'casa.vig').is_file():
            for name in _PACKAGE:
                if (part := origin.with_name(name)).is_file():
                    _copy(part, folder / name)
        return (folder / 'casa.vig').relative_to(target).as_posix()

    main = (source / game['fundo']['pacote']).resolve()
    game['fundo']['pacote'] = package(game['fundo']['pacote'], target)
    for row in game['ocorrencias']:
        shared = (source / row['pacote']).resolve() == main
        row['pacote'] = package(row['pacote'], target if shared else target / 'ocorrencias' / row['id'])
        manifest = f'manifestos/{row["id"]}.json'
        _copy((source / row['manifesto']).resolve(), target / manifest)
        row['manifesto'] = manifest
    for name in ('audio.pack', 'elenco.vig', 'movimento.vig'):
        _copy(project.BUILD / name, target / name)
    # O manifesto procura as fichas em ../criaturas; rascunhos ficam de fora.
    for path in sorted(project.CREATURES.glob('*.json')):
        if json.loads(path.read_text(encoding='utf-8')).get('publicada'):
            _copy(path, target / 'criaturas' / path.name)
    for path in sorted((project.BUILD / 'especies').glob('*.vig')):
        _copy(path, target / 'especies' / path.name)
    (target / 'creditos.txt').write_text(_credits(), encoding='utf-8')
    game['creditos'] = 'creditos.txt'
    play.write_game(target / 'jogo.json', game)


def _prepare(report):
    """Prepara as ocorrências que estão atrasadas em relação à cena."""
    for path in sorted(project.OCCURRENCES.glob('*.json')):
        if play.stale(path):
            report(f'Preparando {path.stem}')
            done = subprocess.run([sys.executable, Path(__file__).with_name('works.py'), 'occurrence', 'prepare', path.stem],
                                  capture_output=True, text=True)
            if done.returncode:
                lines = (done.stderr or done.stdout).strip().splitlines()
                raise Invalid(f'occurrence/{path.stem}', 'pacote', lines[-1] if lines else 'o preparo falhou',
                              'Corrija a ocorrência no editor e exporte de novo.')


def export(folder=None, *, quiet=False):
    """Grava o jogo em `folder`/NOME; uma exportação anterior ali é trocada inteira."""
    import pack

    def report(text):
        if not quiet:
            print(text, file=sys.stderr, flush=True)

    target = destination(folder)
    if target.exists() and not (target / _MARK).is_file():
        raise Invalid('export', 'dir', f'{target} já existe e não é um jogo exportado', 'Escolha outra pasta.')
    pack.ensure(quiet=quiet)
    _prepare(report)
    target.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=target.parent, prefix='.exportando-') as work:
        report('Copiando os arquivos do jogo')
        fresh = Path(work) / 'novo'
        source = project.BUILD.resolve()
        game, warnings = play.build_game(source / 'jogo.json')
        _motor(fresh)
        _data(game, source, fresh / 'dados')
        start = fresh / target.name
        start.write_text(_START, encoding='utf-8')
        start.chmod(0o755)
        if target.exists():
            os.replace(target, Path(work) / 'anterior')
        os.replace(fresh, target)
    size = sum(p.stat().st_size for p in target.rglob('*') if p.is_file())
    return dict(ok=True, pasta=str(target), abrir=str(target / target.name),
                ocorrencias=len(game['ocorrencias']), bytes=size, avisos=warnings)
