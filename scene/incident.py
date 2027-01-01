"""Lança uma ocorrência diretamente no motor nativo."""
import argparse
import os
from pathlib import Path
import sys
import subprocess
from tempfile import TemporaryDirectory
from host import WINDOWS, ENGINE_EXE

import casts
import editing
import house
import live
import neighborhood
import project
import occurrence
from occurrence_editing import manifest_lock, package_problem, token
import occurrence_rules
import pack
import species_schema
import studio

SCENE = Path(__file__).resolve().parent
BUILD = SCENE.parent / 'build'
SHARED_PACKAGES = ('audio.pack', 'elenco.vig', 'movimento.vig')


def require_species(manifest, directory=None, packages=None):
    """Recusa espécie sem publicação, alterada depois dela ou sem o modelo que o jogo carrega."""
    directory = project.CREATURES if directory is None else Path(directory)
    packages = project.BUILD / 'especies' if packages is None else Path(packages)
    placed = dict.fromkeys(creature['especie'] for creature in manifest.get('criaturas', ()))
    # O elenco traz espécies que não estão em `criaturas`; o modelo delas vem no elenco do projeto.
    cast = manifest['elenco']
    required = []
    for ident in dict.fromkeys((*placed, *(casts.load()[cast]['especies'] if cast else ()))):
        path = directory / f'{ident}.json'
        if not path.is_file():
            raise ValueError(f'A espécie "{ident}" não existe em {path.parent}.')
        value = species_schema.validate(house.read_json(path))
        publish = 'Use “Publicar espécie” na aba Criaturas da Biblioteca'
        if not value['publicada']:
            raise ValueError(f'A espécie "{ident}" ainda não foi publicada. {publish}.')
        if value['publicada'] != species_schema.digest(value):
            raise ValueError(f'A espécie "{ident}" mudou depois de publicada. {publish} antes de jogar.')
        required.append(path)
        if ident in placed:
            model = packages / f'{ident}.vig'
            if not model.is_file():
                raise ValueError(f'O modelo da espécie "{ident}" não está em {packages}. {publish} de novo.')
            required.append(model)
    return required


def _context(resolved):
    """Documento e revisão do local salvo, com as recusas de autoria do preparo."""
    legacy = resolved['is_legacy']
    path = resolved['plan_path'] if legacy else resolved['district_path']
    if legacy and path != project.PLAN.resolve():
        raise ValueError('Esta planta não tem pacote de jogo. Coloque a casa em um bairro e escolha o bairro.')
    doc = editing.Document(path, neighborhood=not legacy)
    manifest = resolved['manifest']
    owner = f'occurrence/{resolved["id"]}'
    if resolved['world']:
        occurrence.check_place(manifest, doc, owner)
        return doc, studio.package_revision(doc)
    occurrence._check_player_place(manifest, doc, owner)
    occurrence._check_rules_place(manifest, doc, owner)
    casa = resolved['casa']
    offset = (0., 0., 0.) if legacy else occurrence._site(doc, casa, owner)[1]
    if (legacy or casa is not None) and not manifest['abertura']['cabine']:
        occurrence._require_free_start(manifest['abertura']['olho'], offset, owner)
    return doc, studio.package_revision(doc)


def _layout(resolved, doc):
    if resolved['is_legacy']:
        return house.layout(house.load(doc.path).building)
    return neighborhood.houses(doc, occurrence.primary(doc) if resolved['world'] else resolved['casa'])[1]


def _package_problem(resolved, layout):
    return package_problem(resolved['package'], resolved['index'], resolved['studio'], resolved['structure'], layout)


def _artifacts(resolved):
    package = resolved['package']
    return (package, resolved['studio'], resolved['structure'], package.with_suffix('.report.json'),
            package.with_suffix('.sectors'), package.with_suffix('.texhi'), resolved['index'])


def _signature(path):
    stat = path.stat()
    return [stat.st_dev, stat.st_ino, stat.st_size, stat.st_mtime_ns]


def _identity(resolved, revision, prerequisites, staged=None):
    artifacts = _artifacts(resolved)
    optional = artifacts[3:-1]
    signatures = {}
    for target in (*artifacts, *prerequisites):
        path = staged / target.name if staged is not None and target in artifacts else target
        signatures[str(target)] = None if target in optional and not path.is_file() else _signature(path)
    return dict(phase='ready', id=resolved['id'], token=token(resolved['manifest']), revision=revision,
                artifacts=signatures)


def _check_package(resolved, revision, layout):
    problem = _package_problem(resolved, layout)
    if resolved['world']:
        # O pacote é o do mundo inteiro: vale o estado dele, não a revisão gravada em cada caso.
        if not pack.world_current():
            problem = 'O mundo mudou depois do preparo.'
    elif not resolved['is_legacy'] and resolved['manifest']['local']['revisao'] != revision:
        problem = 'O bairro mudou depois do preparo.'
    if problem:
        raise ValueError(problem)


def _install(resolved, staged, raw, revision):
    # Os arquivos gerados e as cópias de segurança ficam no mesmo volume. O índice entra por último.
    paths = _artifacts(resolved)
    backup = staged / 'anterior'
    backup.mkdir()
    resolved['package_dir'].mkdir(parents=True, exist_ok=True)
    for path in paths:
        if path.is_file():
            os.link(path, backup / path.name)
    changed = []
    try:
        for path in paths:
            built = staged / path.name
            if built.is_file():
                os.replace(built, path)
            elif path.is_file():
                os.replace(path, staged / f'anterior-{path.name}')
            else:
                continue
            changed.append(path)
        if raw['local']['revisao'] != revision:
            raw['local']['revisao'] = revision
            occurrence._save_manifest(resolved['manifest_path'], raw)
    except OSError:
        for path in reversed(changed):
            previous = backup / path.name
            if previous.is_file():
                os.replace(previous, path)
            else:
                os.replace(path, staged / path.name)
        raise


def _current(resolved, expected, revision):
    path = resolved['manifest_path']
    raw = house.read_json(path)
    manifest = occurrence.validate(raw, expected_id=resolved['id'])
    if token(manifest) != expected:
        raise ValueError('A ocorrência mudou durante o preparo. Jogue novamente para usar a versão salva.')
    pinned = not resolved['is_legacy'] and not resolved['world']
    if pinned and manifest['local']['revisao'] not in (resolved['manifest']['local']['revisao'], revision):
        raise ValueError('A revisão preparada da ocorrência mudou. Jogue novamente.')
    current = dict(resolved, manifest=manifest)
    _, latest = _context(current)
    if latest != revision:
        raise ValueError('A cena mudou durante o preparo. Jogue novamente para usar a versão salva.')
    return current, raw


def prepare_play(resolved, expected=None, preparing=lambda: None):
    from animation_controller_prepare import ensure

    manifest = resolved['manifest']
    authored = token(manifest)
    if expected is not None and expected != authored:
        raise ValueError('A ocorrência mudou fora do editor. Reabra a ocorrência antes de jogar.')
    species = require_species(manifest)
    doc, revision = _context(resolved)
    legacy, world = resolved['is_legacy'], resolved['world']
    shared = [project.BUILD / name for name in SHARED_PACKAGES]
    if legacy or world or not all(path.is_file() for path in shared) or (
            (project.BUILD / pack.STATE_FILE).is_file() and pack.cast_pending()):
        pack.ensure(progress=lambda _stage, _share: preparing())

    layout = _layout(resolved, doc)
    if not legacy and not world and (manifest['local']['revisao'] != revision or _package_problem(resolved, layout)):
        waiting = occurrence_rules.notice(manifest, doc)
        if waiting:
            raise ValueError(waiting)
        library = occurrence.LIBRARY
        if not library.is_file():
            raise ValueError(f'Biblioteca ausente: {library}. Compile a engine antes de preparar ocorrências.')

        animation = ensure()
        prerequisites = _prerequisites(resolved, species, animation=animation)
        preparing()
        parent = resolved['package_dir'].parent
        parent.mkdir(parents=True, exist_ok=True)
        with TemporaryDirectory(prefix='.jogar-', dir=parent) as directory:
            staged = Path(directory)
            neighborhood.build(doc, [], staged / resolved['package'].name, library, primary=resolved['casa'])
            paths = dict(resolved, **{key: staged / resolved[key].name
                                     for key in ('package', 'index', 'studio', 'structure')})
            if problem := _package_problem(paths, layout):
                raise ValueError(problem)
            with manifest_lock(resolved['manifest_path']):
                current, raw = _current(resolved, authored, revision)
                ready = _identity(current, revision, prerequisites, staged)
                _install(current, staged, raw, revision)
                return ready

    with manifest_lock(resolved['manifest_path']):
        current, _ = _current(resolved, authored, revision)
        _check_package(current, revision, layout)
        animation = ensure()
        prerequisites = _prerequisites(current, species, animation=animation)
        return _identity(current, revision, prerequisites)


def _prerequisites(resolved, species, *, animation=None):
    import json
    import animation_controller_prepare
    import animation_library
    from structure import Invalid

    names = (*SHARED_PACKAGES, 'campanha.json') if resolved['world'] else SHARED_PACKAGES
    paths = [project.BUILD / name for name in names] + species
    if animation is not None:
        if animation['manifest'] is not None and animation['frames'] is not None:
            paths.extend((animation_library.catalog_path(), Path(animation['manifest']), Path(animation['frames'])))
    elif animation_controller_prepare._by_model(animation_library.load()[0])[0]:
        manifest = project.BUILD / 'animacao.json'
        try:
            document = json.loads(manifest.read_bytes())
        except (OSError, ValueError, UnicodeDecodeError) as error:
            raise Invalid('animation', 'manifest', 'manifesto de animação ausente ou inválido',
                          'Prepare ou jogue novamente para atualizar o banco de animação.') from error
        frames = animation_controller_prepare.runtime_payload(project.BUILD, document)
        paths.extend((animation_library.catalog_path(), manifest, frames))
    return paths


def validate_play(resolved, prepared):
    prerequisites = _prerequisites(resolved, require_species(resolved['manifest']))
    doc, revision = _context(resolved)
    if (prepared.get('phase') != 'ready' or prepared.get('id') != resolved['id'] or
            prepared.get('token') != token(resolved['manifest']) or prepared.get('revision') != revision):
        raise ValueError('A ocorrência ou a cena mudou depois da verificação. Jogue novamente.')
    _check_package(resolved, revision, _layout(resolved, doc))
    if _identity(resolved, revision, prerequisites) != prepared:
        raise ValueError('O pacote mudou depois da verificação. Jogue novamente.')
    return doc


def _command(resolved, args):
    import native_module
    command = [
        str(BUILD / ENGINE_EXE), *native_module.arguments(), '--packages', str(project.BUILD),
        '--ocorrencia', str(resolved['manifest_path']),
    ]
    if not resolved['is_legacy']:
        command.extend(('--package', str(resolved['package'])))
    if resolved['world'] and args.prepared_only:
        # O ensaio lançado pelo editor também isola preferências e saves antigos.
        command.extend(('--dados', str(project.BUILD / 'campanha-teste')))
    command.extend(('--weather', args.weather))
    if args.dlss:
        command.extend(('--dlss', args.dlss))
    if args.raios:
        command.append('--raios')
    env = os.environ.copy()
    if args.validation:
        command.append('--validation')
    if args.headless:
        command.append('--headless')
    if args.resgate:
        directory = args.resgate.resolve()
        directory.mkdir(parents=True)
        env['XDG_DATA_HOME'] = str(directory / 'dados')
        command.extend(('--resgate', str(directory)))
        if args.sim_fps:
            command.extend(('--sim-fps', str(args.sim_fps)))
    # No Windows, a SDL ignora XDG_DATA_HOME.
    if WINDOWS and env.get('XDG_DATA_HOME') and '--dados' not in command:
        command.extend(('--dados', env['XDG_DATA_HOME']))
    if args.live_fd is not None:
        os.set_inheritable(args.live_fd, True)
        command.extend(('--live-fd', str(args.live_fd)))
    return command, env


def main():
    parser = argparse.ArgumentParser(prog='./engine/run case', description=__doc__, allow_abbrev=False)
    parser.add_argument('--ocorrencia', help='ID da ocorrência (padrão: ocorrencia_inicial do projeto)')
    parser.add_argument('--validation', action='store_true')
    parser.add_argument('--weather', choices=('dry', 'rain', 'storm'), default='rain')
    parser.add_argument('--dlss', choices=live.UPSCALE, help='Reconstrução DLSS desta partida')
    parser.add_argument('--raios', action='store_true', help='Reflexos por raios nesta partida')
    parser.add_argument('--sim-fps', type=int, choices=(30, 60, 144), help='Passos por segundo no resgate')
    parser.add_argument('--resgate', type=Path, help='Executar resgate automático em diretório novo, com save isolado')
    parser.add_argument('--headless', action='store_true', help='Rodar o resgate sem tela nem servidor gráfico')
    parser.add_argument('--live-fd', type=int, help=argparse.SUPPRESS)
    internal = parser.add_mutually_exclusive_group()
    internal.add_argument('--prepare-only', type=Path, help=argparse.SUPPRESS)
    internal.add_argument('--prepared-only', type=Path, help=argparse.SUPPRESS)
    parser.add_argument('--expected-token', help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.sim_fps and not args.resgate:
        parser.error('--sim-fps requer --resgate')
    if args.headless and not args.resgate and args.live_fd is None:
        parser.error('--headless requer --resgate')
    try:
        if args.ocorrencia is None:
            args.ocorrencia = project.initial_occurrence()
            if args.ocorrencia is None:
                parser.error('Informe --ocorrencia ID ou defina ocorrencia_inicial em projeto.json.')
        resolved = occurrence.resolve(args.ocorrencia)
        preparing = False

        def progress():
            nonlocal preparing
            if args.prepare_only and not preparing:
                occurrence._save_manifest(args.prepare_only, dict(phase='preparing'))
                preparing = True

        if args.prepared_only:
            prepared = house.read_json(args.prepared_only)
        else:
            prepared = prepare_play(resolved, args.expected_token, progress)
            if args.prepare_only:
                occurrence._save_manifest(args.prepare_only, prepared)
                return
        if (resolved['is_legacy'] or resolved['world']) and pack.stale():
            raise ValueError('Os pacotes do projeto mudaram depois da verificação. Jogue novamente.')
        # Uma gravação cooperante não troca o manifesto nem instala outro pacote entre a conferência e o exec.
        with manifest_lock(resolved['manifest_path']):
            resolved = occurrence.resolve(args.ocorrencia)
            doc = validate_play(resolved, prepared)
            command, env = _command(resolved, args)
            if missing := occurrence_rules.notice(resolved['manifest'], doc):
                print(missing, file=sys.stderr)
            if not WINDOWS:
                os.execvpe(command[0], command, env)
                return
        return subprocess.call(command, env=env)
    except (OSError, ValueError) as error:
        sys.exit(f'Ocorrência: {error}')


if __name__ == '__main__':
    sys.exit(main())
