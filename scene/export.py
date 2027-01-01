"""Exporta o projeto ativo numa pasta que joga sem a engine e sem Python."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

from host import ENGINE_EXE, WINDOWS
import climate_assets
import play
import project
from structure import Invalid

ENGINE = Path(__file__).resolve().parents[1]
BUILD = ENGINE / 'build'
# O índice de edição fica: só o editor e o terminal o leem.
_PACKAGE = ('casa.vig', 'casa.studio', 'casa.estrutura', 'casa.sectors', 'casa.texhi')
# O resto (Vulkan, X11, Wayland, som) vem do sistema de quem joga, junto do driver.
_LIBRARIES = ('libSDL3.so.0', 'libstdc++.so.6', 'libgcc_s.so.1')
_MSYS = Path(sys.base_prefix)
_MARK = Path('dados') / 'jogo.json'
_START = '''#!/bin/sh
here=$(dirname -- "$(readlink -f -- "$0")")
export LD_LIBRARY_PATH="$here/motor/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
if [ -f "$here/motor/modulo.so" ]; then
    set -- --modulo "$here/motor/modulo.so" "$@"
fi
unset BARAGGAN_CLIMATE_MANIFEST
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
    if WINDOWS:
        names = ['SDL3.dll', 'libstdc++-6.dll', 'libgcc_s_seh-1.dll', 'libwinpthread-1.dll']
        if not (BUILD / 'SDL3.dll').is_file():
            names.append('libiconv-2.dll')  # Só a SDL do MSYS2 a usa.
        for name in names:
            source = next((folder / name for folder in (BUILD, _MSYS / 'bin') if (folder / name).is_file()), None)
            if source is None:
                raise Invalid('export', name, 'biblioteca não encontrada', 'Confira a instalação do MSYS2 UCRT64.')
            yield name, source
        return
    listing = subprocess.run(['ldd', BUILD / 'vigilia-engine'], capture_output=True, text=True, check=True).stdout
    found = dict(re.findall(r'^\s*(\S+) => (/\S.*) \(0x', listing, re.M))
    # Num motor ligado estaticamente à libstdc++, ela não aparece na lista e não precisa ir.
    for name in _LIBRARIES:
        if name in found:
            yield name, Path(found[name])
        elif name in listing:
            raise Invalid('export', name, 'biblioteca não encontrada', 'Confira a instalação do SDK com ./engine/run doctor.')


def _motor(target):
    if not (BUILD / ENGINE_EXE).is_file():
        raise Invalid('export', 'motor', 'a engine não está compilada', 'Execute ./engine/run build.')
    for name in (ENGINE_EXE, *(p.name for p in BUILD.glob('*.spv')),
                 *(p.name for p in BUILD.glob('libnvidia-ngx-dlss.so.*'))):
        _copy(BUILD / name, target / 'motor' / name)
    for name, source in _libraries():
        _copy(source, target / 'motor' / ('' if WINDOWS else 'lib') / name)
    if WINDOWS:
        packaged, installed = ENGINE.parent / 'runtime' / 'licencas', _MSYS / 'share' / 'licenses'
        sources = ({'GCC': packaged / 'GCC', 'MinGW-w64': packaged / 'MinGW-w64'} if packaged.is_dir() else
                   {'GCC': installed / 'gcc', 'MinGW-w64': installed / 'libwinpthread', 'libiconv': installed / 'libiconv'})
        for component, source in sources.items():
            shutil.copytree(source, target / 'licencas' / component)
    for name in ('NotoSans-Regular.ttf', 'OFL.txt'):
        _copy(ENGINE / 'assets' / 'Fonts' / name, target / 'assets' / 'Fonts' / name)
    # MIT e zlib pedem que o texto da licença acompanhe cada cópia do programa.
    for source, name in ((ENGINE / 'LICENSE', 'Baraggan.txt'), (ENGINE / 'TERCEIROS.md', 'Terceiros.md'),
                         (BUILD / 'dlss' / 'LICENSE.txt', 'NVIDIA-DLSS.txt'),
                         *((p, p.name) for p in sorted((ENGINE / 'licencas').glob('*.txt')))):
        if source.is_file():
            _copy(source, target / 'licencas' / name)


def _climate(source, target):
    if project.climate_path() is None:
        return
    try:
        files = climate_assets.published_files(source / 'clima' / 'panoramas.json')
        for part in (*files[1:], files[0]):
            _copy(part, target / 'clima' / part.name)
        climate_assets.published_files(target / 'clima' / 'panoramas.json')
    except (OSError, ValueError, TypeError, KeyError) as error:
        raise Invalid('export', 'clima',
                      f'panoramas climáticos publicados indisponíveis ou incompletos: {error}',
                      'Prepare os panoramas do projeto com climate prepare e exporte de novo.') from error


def _published_intelligence() -> bytes | None:
    import intelligence_source

    paths = intelligence_source.source_files()
    try:
        try:
            paths[0].parent.lstat()
        except FileNotFoundError:
            return None

        import editing
        import pack

        with editing.authoring_lock(paths[0].parent):
            present = []
            for path in paths:
                try:
                    path.lstat()
                    present.append(True)
                except FileNotFoundError:
                    present.append(False)
            if not any(present):
                return None
            if not all(present):
                raise FileNotFoundError('fonte de inteligência incompleta')
            snapshot = intelligence_source.read_source(paths)
            publication = pack.intelligence_publication()
            if publication is None or publication['snapshot'] != snapshot:
                raise FileNotFoundError('publicação ausente ou desatualizada')
            return publication['payload']
    except OSError as error:
        raise Invalid('export', 'inteligencia', str(error),
                      'Publique a inteligência aprovada e exporte novamente.',
                      code='intelligence_export_unpublished') from error


def _data(game, source, target, *, animation=None):
    """Copia pacotes e manifestos citados no jogo e reescreve os caminhos para a pasta nova."""
    payload = _published_intelligence()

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
    if payload is not None:
        (target / 'inteligencia.vig').write_bytes(payload)
    import cast_store
    for block in cast_store.files(target / 'elenco.vig'):
        _copy(source / block, target / block)
    # O manifesto procura as fichas em ../criaturas; rascunhos ficam de fora.
    for path in sorted(project.CREATURES.glob('*.json')):
        if json.loads(path.read_text(encoding='utf-8')).get('publicada'):
            _copy(path, target / 'criaturas' / path.name)
    for path in sorted((project.BUILD / 'especies').glob('*.vig')):
        _copy(path, target / 'especies' / path.name)
    if project.world_path() is not None:
        # A partida livre lê a campanha ao lado do pacote principal.
        _copy(project.BUILD / 'campanha.json', target / 'campanha.json')
    if 'creditos' in game:
        _copy(source / game['creditos'], target / 'creditos.txt')
        game['creditos'] = 'creditos.txt'
    if animation is not None:
        import animation_controller_prepare

        snapshot, name = animation
        try:
            if (source / 'animacao.json').read_bytes() != snapshot:
                raise ValueError('o manifesto mudou depois do preparo')
            document = json.loads(snapshot)
            if document['binary'] != name:
                raise ValueError('o binário mudou depois do preparo')
            binary = animation_controller_prepare.runtime_payload(source, document)
            _copy(binary, target / name)
            animation_controller_prepare.runtime_payload(target, document)
            (target / 'animacao.json').write_bytes(snapshot)
        except Invalid:
            raise
        except (OSError, ValueError, TypeError, KeyError) as error:
            raise Invalid('export', 'animation', f'animação preparada indisponível ou alterada: {error}',
                          'Prepare novamente a animação e exporte de novo.') from error
    _climate(source, target)
    play.write_game(target / 'jogo.json', game)


def _prepare(report):
    """Prepara as ocorrências que estão atrasadas em relação à cena.

    No mundo único o pacote já está preparado; uma ocorrência fora da campanha impede a exportação."""
    if project.world_path() is not None:
        import campaign
        _, warnings = campaign.compose()
        if warnings:
            raise Invalid('export', 'ocorrencias', warnings[0], 'Corrija a ocorrência no editor e exporte de novo.')
    else:
        for path in sorted(project.OCCURRENCES.glob('*.json')):
            if play.stale(path):
                report(f'Preparando {path.stem}')
                done = subprocess.run([sys.executable, Path(__file__).with_name('works.py'), 'occurrence', 'prepare', path.stem],
                                      capture_output=True, text=True)
                if done.returncode:
                    lines = (done.stderr or done.stdout).strip().splitlines()
                    raise Invalid(f'occurrence/{path.stem}', 'pacote', lines[-1] if lines else 'o preparo falhou',
                                  'Corrija a ocorrência no editor e exporte de novo.')
    import animation_controller_prepare

    result = animation_controller_prepare.ensure()
    if result['frames'] is None:
        return None
    try:
        return Path(result['manifest']).read_bytes(), Path(result['frames']).name
    except (OSError, TypeError) as error:
        raise Invalid('export', 'animation', f'animação preparada indisponível: {error}',
                      'Prepare novamente a animação e exporte de novo.') from error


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
    animation = _prepare(report)
    target.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=target.parent, prefix='.exportando-') as work:
        report('Copiando os arquivos do jogo')
        fresh = Path(work) / 'novo'
        source = project.BUILD.resolve()
        game, warnings = play.build_game(source / 'jogo.json')
        _motor(fresh)
        if module := project.native_module():
            import native_module
            native_module.verify(module)
            _copy(module, fresh / 'motor' / ('modulo.dll' if WINDOWS else 'modulo.so'))
        _data(game, source, fresh / 'dados', animation=animation)
        for name in ('cover.png', 'logo.png', 'portrait.png', 'devices.png', 'serif.ttf', 'mono.ttf', 'OFL.txt'):
            asset = project.ROOT / 'interface' / name
            if asset.is_file():
                _copy(asset, fresh / 'interface' / name)
        start = fresh / (target.name + '.exe' if WINDOWS else target.name)
        if WINDOWS:
            _copy(BUILD / 'baraggan-game.exe', start)
        else:
            start.write_text(_START, encoding='utf-8')
            start.chmod(0o755)
        if target.exists():
            os.replace(target, Path(work) / 'anterior')
        os.replace(fresh, target)
    size = sum(p.stat().st_size for p in target.rglob('*') if p.is_file())
    return dict(ok=True, pasta=str(target), abrir=str(target / start.name),
                ocorrencias=len(game['ocorrencias']), bytes=size, avisos=warnings)
