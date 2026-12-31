"""Abertura real do editor em um processo e projeto descartáveis, sem renderizador."""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

SCENE = Path(__file__).resolve().parent
HOUSE = SCENE.parent / 'templates' / 'casa'
SOURCE_DIRS = ('cenas', 'ocorrencias', 'criaturas', 'modelos', 'vozes', 'elenco', 'sons', 'clima', 'superficies')
SOURCE_FILES = ('projeto.json', 'elencos.json', 'interviews.json', 'conjuntos.json')


def world_project(folder, *, extent=192, separation=40):
    """Cria, sem tocar no modelo, um mundo de várias regiões para medir a abertura."""
    shutil.copytree(HOUSE, folder, ignore=shutil.ignore_patterns('.umbra'))
    descriptor = json.loads((folder / 'projeto.json').read_text(encoding='utf-8'))
    (folder / 'projeto.json').write_text(json.dumps(dict(descriptor, mundo='mundo.json')), encoding='utf-8')
    buildings = [dict(id=key, classification='playable', position=[x, 0, 0], plan='plan.json')
                 for key, x in (('A', 0), ('B', separation))]
    world = dict(format=1, id='mundo', enabled=True, material='grounds_earth', spawn=[-40, -40],
                 grid=dict(origin=[-extent / 2, -extent / 2], size=[extent, extent], spacing=1, region=32),
                 base=dict(kind='flat', height=0),
                 layers=[dict(id=key, stage=stage, enabled=True, delta={})
                         for key, stage in (('escultura', 'sculpt'), ('acabamento', 'finish'))])
    (folder / 'cenas' / 'mundo.json').write_text(
        json.dumps(dict(format=1, buildings=buildings, world=world)), encoding='utf-8')


def _copy_source(source, target):
    """Copia somente fontes conhecidas, recusando links e ignorando subprojetos."""
    def copy_entry(src, dst):
        if src.is_symlink():
            raise ValueError(f'link simbólico em fonte do projeto: {src}')
        if src.is_dir():
            if src != source and (src / 'projeto.json').exists():
                return
            dst.mkdir()
            for child in sorted(src.iterdir()):
                if child.name not in {'.umbra', '.git', '__pycache__', 'saves', 'save', 'cache'}:
                    copy_entry(child, dst / child.name)
        elif src.is_file():
            shutil.copy2(src, dst)
        else:
            raise ValueError(f'nó não regular em fonte do projeto: {src}')
    target.mkdir()
    for name in (*SOURCE_FILES, *SOURCE_DIRS):
        item = source / name
        try:
            item.lstat()
        except FileNotFoundError:
            continue
        copy_entry(item, target / name)


def _scenario(folder, identifier):
    import project
    import terrain_grid

    manifest = project.read_manifest(folder, require_files=True)
    path = manifest['WORLD']
    if path is None:
        raise ValueError('o projeto precisa de um mundo habilitado')
    try:
        world = json.loads(path.read_text(encoding='utf-8'))['world']
        grid = world['grid']
        if not world.get('enabled'):
            raise ValueError('mundo ou grade inválida')
        nx, nz = terrain_grid.validate_grid(grid)
        region = grid['region']
        regions = ((nx + region - 1) // region) * ((nz + region - 1) // region)
        if regions < 2:
            raise ValueError('o mundo precisa de pelo menos duas regiões')
    except (KeyError, TypeError, json.JSONDecodeError) as error:
        raise ValueError(f'mundo ou grade inválida: {error}') from error
    digest = hashlib.sha256()
    for file in sorted(p for p in folder.rglob('*') if p.is_file()):
        relative = file.relative_to(folder).as_posix().encode('utf-8')
        digest.update(len(relative).to_bytes(8, 'big'))
        digest.update(relative)
        digest.update(file.stat().st_size.to_bytes(8, 'big'))
        with file.open('rb') as stream:
            for chunk in iter(lambda: stream.read(1024 * 1024), b''):
                digest.update(chunk)
    return dict(id=identifier, source_digest=digest.hexdigest(), regions=regions, grid=grid)


def execute_project():
    """Copia as fontes e executa o produtor fora do processo e ambiente da CLI."""
    source = os.environ.get('UMBRA_PROJECT')
    with TemporaryDirectory(prefix='bar-startup-') as temporary:
        sandbox = Path(temporary)
        folder = sandbox / 'project'
        if source:
            root = Path(source).expanduser().absolute()
            if root.is_symlink():
                raise ValueError(f'link simbólico em fonte do projeto: {root}')
            if not root.is_dir():
                raise ValueError(f'pasta do projeto não encontrada: {root}')
            _copy_source(root, folder)
            identifier = 'project-copy-v1'
        else:
            world_project(folder)
            identifier = 'two-regions-v1'
        scenario = _scenario(folder, identifier)
        env = os.environ.copy()
        env.update(UMBRA_PROJECT=str(folder), UMBRA_CACHE=str(sandbox / 'cache'),
                   UMBRA_CONFIG_DIR=str(sandbox / 'config'), XDG_CACHE_HOME=str(sandbox / 'xdg-cache'),
                   XDG_CONFIG_HOME=str(sandbox / 'xdg-config'), BARAGGAN_BAKE_CPU='1')
        env.pop('BARAGGAN_PREVIEW_REGION', None)
        samples = {}
        for mode in ('cold', 'warm'):
            try:
                done = subprocess.run([sys.executable, str(Path(__file__).resolve()), '--worker', mode],
                                      env=env, capture_output=True, text=True, timeout=1800, check=False)
            except subprocess.TimeoutExpired as error:
                raise ValueError(f'tempo esgotado na medição {mode} (1800 s)') from error
            if done.returncode:
                detail = done.stderr.strip()[-4000:] or f'status {done.returncode}'
                raise ValueError(f'medição {mode}: {detail}')
            samples[mode] = json.loads(done.stdout)
        return dict(schema_version=1, type='startup', mode='cpu_headless',
                    units=dict(duration='ms', size='bytes'), samples=samples, scenario=scenario,
                    scope='CPU nativa, sem janela, GPU, renderização, medição de FPS ou controle dos caches do sistema operacional')


def run(mode):
    """Mede uma abertura com o protocolo do editor, em processo próprio."""
    if mode == 'cold' and (Path(os.environ['UMBRA_PROJECT'], '.umbra').exists()
                           or Path(os.environ['UMBRA_CACHE']).exists()):
        raise ValueError('sandbox frio já contém publicação ou cache de preparo')
    import editor
    import oven
    import pack
    import project
    import terrain_grid

    oven.limit_workers()
    published = project.BUILD / 'casa.vig'

    def delivered(session):
        view = session.view
        grid = view.delivered_height_grid
        if not isinstance(grid, dict) or not grid.get('nx') or not grid.get('nz'):
            raise ValueError('a vista não forneceu grade de alturas utilizável')
        try:
            info = view.package.path.stat()
        except OSError as error:
            raise ValueError('a vista não forneceu pacote utilizável no disco') from error
        if not stat.S_ISREG(info.st_mode) or info.st_size <= 0:
            raise ValueError('a vista não forneceu pacote utilizável no disco')
        return grid, view.package.partial, info.st_size

    def sample():
        started = time.perf_counter_ns()
        needed = pack.stale()
        verified = time.perf_counter_ns()
        current = 'casa' not in needed
        exists = published.is_file() and published.stat().st_size > 0
        if mode == 'cold' and (current or exists):
            raise ValueError('base fria já está pronta')
        if mode == 'warm' and (not current or not exists):
            raise ValueError('publicação completa ausente antes da abertura quente')
        support_started = time.perf_counter_ns()
        if needed:
            pack.build(quiet=True)
        place = editor.starting_place()
        with TemporaryDirectory(prefix='.sessao-', dir=project.BUILD) as directory:
            with editor.Session(Path(directory)) as session:
                if not needed:
                    pack.refresh_campaign(session.desk.world_document())
                support = time.perf_counter_ns()
                if session.enter(place, wait=True) is None:
                    raise ValueError('a sessão não forneceu uma vista')
                first, first_partial, first_bytes = delivered(session)
                first_at = time.perf_counter_ns()
                nx, nz = terrain_grid.validate_grid(session.view.document.world['grid'])
                if first_partial or [first['nx'], first['nz']] != [nx, nz]:
                    raise ValueError('a cena completa não forneceu a grade integral')
                full_published = published.is_file() and published.stat().st_size > 0
                full_current = pack.world_current()
                same_publication = full_published and session.view.package.path.samefile(published)
                ms = lambda ns: ns / 1_000_000
                return dict(metrics=dict(verify_ms=ms(verified-started), support_ms=ms(support-support_started),
                                         first_usable_ms=ms(first_at-started),
                                         full_scene_ms=ms(first_at-started), after_first_ms=0.,
                                         first_package_bytes=first_bytes, full_package_bytes=first_bytes,
                                         first_grid=dict(nx=first['nx'], nz=first['nz']),
                                         full_grid=dict(nx=nx, nz=nz),
                                         first_partial=first_partial, world_current_before=current,
                                         publication_before=bool(exists), world_current_after=full_current,
                                         publication_after=full_published, package_is_publication=same_publication))

    return sample()


def _worker(mode):
    from structure import Invalid

    # Filhos de preparo herdam o descritor: toda sua saída vai para stderr, não para o JSON.
    output = os.dup(sys.stdout.fileno())
    sys.stdout.flush()
    os.dup2(sys.stderr.fileno(), sys.stdout.fileno())
    try:
        with contextlib.redirect_stdout(sys.stderr):
            result = run(mode)
        with os.fdopen(output, 'w', encoding='utf-8') as stream:
            json.dump(result, stream, ensure_ascii=False)
        return 0
    except (OSError, ValueError, RuntimeError, Invalid) as error:
        os.close(output)
        print(str(error), file=sys.stderr)
        return 1


if __name__ == '__main__':
    if len(sys.argv) != 3 or sys.argv[1] != '--worker' or sys.argv[2] not in ('cold', 'warm'):
        raise SystemExit('uso interno: startup_bench.py --worker cold|warm')
    raise SystemExit(_worker(sys.argv[2]))
