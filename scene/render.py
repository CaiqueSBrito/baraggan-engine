"""Capturas dos passes Vulkan e comparação de pixels PNG."""
from contextlib import contextmanager
from math import dist, isfinite, sqrt
from pathlib import Path
import subprocess
import sys
from host import ENGINE_EXE
from tempfile import TemporaryDirectory


def _point(values, name):
    if not isinstance(values, (list, tuple)) or len(values) != 3:
        raise ValueError(f'{name} requer três coordenadas X Y Z em metros.')
    point = []
    for item in values:
        try:
            number = float(item)
        except (TypeError, ValueError) as exc:
            raise ValueError(f'{name} requer números finitos.') from exc
        if not isfinite(number):
            raise ValueError(f'{name} requer números finitos.')
        point.append(0.0 if number == 0 else number)
    return tuple(point)


def free_camera(eye, look):
    """Valida o par --eye/--look em metros e devolve ((ex, ey, ez), (lx, ly, lz)) ou None."""
    if (eye is None) != (look is None):
        raise ValueError('--eye e --look devem ser informados juntos.')
    if eye is None:
        return None
    origin = _point(eye, '--eye')
    target = _point(look, '--look')
    if dist(origin, target) <= 1e-6:
        raise ValueError('Olho e alvo da câmera não podem coincidir.')
    return origin, target


def camera_label(room=None, eye=None, look=None, *, default='sala'):
    """Resolve a câmera pedida e devolve (rótulo_metadado, (eye, look) ou None)."""
    if room is not None and (eye is not None or look is not None):
        raise ValueError('Use --camera ou --eye/--look, não ambos.')
    pose = free_camera(eye, look)
    if pose is not None:
        origin, target = pose
        fmt = lambda point: ','.join(format(v, '.9g') for v in point)
        return f'eye:{fmt(origin)};look:{fmt(target)}', pose
    return (default if room is None else room), None


BUILD = Path(__file__).resolve().parents[1] / 'build'


def _dev():
    import project

    return project.BUILD / 'dev'
MODES = {name: index for index, name in enumerate((
    'off', 'normals', 'albedo', 'roughness', 'depth', 'shadows', 'indirect', 'reflections',
    'overdraw', 'visibility', 'lod', 'collision', 'structure',
))}
CAMERA = 'vigilia.camera'
PARAMETERS = (CAMERA, 'vigilia.time', 'vigilia.mode')
STRUCTURE_COLORS = {
    'floor': (.33, .84, .92), 'ceiling': (.37, .63, .89), 'stairs': (.66, .94, .27),
    'rail': (.66, .94, .27), 'door': (.89, .62, .26), 'window': (.41, .96, .62),
    'boundary': (.57, .67, .91), 'post': (.57, .67, .91), 'gate': (.57, .67, .91),
}


def _box_lines(box, color, lines):
    intervals = tuple((c - s / 2, c + s / 2) for c, s in zip(box['center'], box['size']))
    corners = [tuple(interval[i >> axis & 1] for axis, interval in enumerate(intervals)) for i in range(8)]
    for i, start in enumerate(corners):
        for bit in (1, 2, 4):
            if not i & bit:
                lines.extend((start + color, corners[i | bit] + color))
    return intervals


@contextmanager
def structure_overlay():
    """Exporta volumes e apoios no referencial do pacote principal."""
    import house
    import project
    from structure import STRUCTURAL

    index_path = project.BUILD / 'casa.edit.json'
    package = project.BUILD / 'casa.vig'
    try:
        index = house.read_json(index_path)
        size = package.stat().st_size
    except FileNotFoundError as exc:
        raise RuntimeError('Pacote estrutural ausente. Execute ./engine/run project build.') from exc
    except ValueError as exc:
        raise ValueError(f'Índice estrutural inválido: {index_path}.') from exc

    if world := project.world_path():
        import editing
        import neighborhood
        import occurrence
        doc = editing.Document(world, neighborhood=True)
        plans, layout = neighborhood.houses(doc, occurrence.primary(doc))
        entities = (entity for plan in plans.values() for entity in plan.building.entities.values())
    else:
        building = house.load(project.PLAN).building
        layout = house.layout(building)
        entities = building.entities.values()
    if not isinstance(index, dict) or index.get('bytes') != size or index.get('layout') != layout:
        raise ValueError('A cena atual não corresponde à casa.vig. Execute ./engine/run project build.')

    lines, centers, supports = [], {}, {}
    for entity in entities:
        if opening := entity.components.get('opening'):
            _box_lines(opening, (1., .88, .31), lines)
        if entity.kind not in STRUCTURAL:
            continue
        if entity.kind == 'wall':
            color = (.98, .48, .22) if entity.components['bearing'] else (.71, .52, .89)
        else:
            color = STRUCTURE_COLORS[entity.kind]
        extents = [_box_lines(box, color, lines) for box in entity.boxes]
        centers[entity.id] = tuple((min(a for a, _ in axis) + max(b for _, b in axis)) / 2
                                   for axis in zip(*extents))
        supports[entity.id] = entity.components.get('supports', ())
    # A fundação é um nó lógico da planta, sem coordenadas para desenhar uma aresta.
    link = (1., .29, .74)
    for name, center in centers.items():
        for support in supports[name]:
            if support in centers and center != centers[support]:
                lines.extend((center + link, centers[support] + link))
    if not lines:
        raise ValueError('A planta vinculada não contém volumes estruturais.')

    dev_dir = _dev()
    dev_dir.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix='estrutura-', dir=dev_dir) as temp:
        path = Path(temp) / 'estrutura.lines'
        with path.open('w', encoding='ascii') as output:
            output.write(f'VIGILIA-LINES-1 {len(lines)}\n')
            for vertex in lines:
                output.write(' '.join(format(v, '.9g') for v in vertex) + '\n')
        yield path


def _image_api():
    try:
        from PIL import Image, ImageChops, PngImagePlugin
    except ImportError as exc:
        raise RuntimeError('Pillow é necessário para ler e gravar as capturas PNG.') from exc
    return Image, ImageChops, PngImagePlugin


def _png(Image, path):
    try:
        with Image.open(path, formats=('PNG',)) as image:
            if image.n_frames != 1:
                raise ValueError(f'Use um PNG de quadro único: {path}.')
            return image.convert('RGBA'), dict(image.info)
    except (OSError, Image.DecompressionBombError) as exc:
        raise ValueError(f'Não foi possível ler o PNG {path}: {exc}') from exc


def _output(path):
    if path.suffix.lower() != '.png':
        raise ValueError('A saída deve ter extensão .png.')
    return path.resolve()


def _save(image, path, metadata=None):
    path.parent.mkdir(parents=True, exist_ok=True)
    image.save(path, format='PNG', pnginfo=metadata)


def _capture(args):
    import pack
    import project

    mode = MODES.get(args.mode)
    if mode is None:
        raise ValueError(f'Modo de render desconhecido: {args.mode}. Use {", ".join(MODES)}.')
    camera, pose = camera_label(args.camera, args.eye, args.look)
    dev_dir = _dev()
    path = _output(args.output or dev_dir / f'{args.mode}.png')
    binary = BUILD / ENGINE_EXE
    if not binary.is_file():
        raise RuntimeError('Executável Vulkan ausente. Execute ./engine/run build.')
    pack.ensure()
    Image, _, PngImagePlugin = _image_api()
    if pose is None:
        camera_args = ['--camera', camera]
    else:
        origin, target = pose
        camera_args = ['--eye', *(format(v, '.9g') for v in origin),
                       '--look', *(format(v, '.9g') for v in target)]
    dev_dir.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix='captura-', dir=dev_dir) as temp:
        capture = Path(temp) / 'debug.png'
        command = [binary, '--packages', str(project.BUILD), '--debug', str(mode), '--capture', capture,
                   '--no-hud', '--time', str(args.time), *camera_args]
        if args.validation:
            command.append('--validation')
        if args.mode == 'structure':
            with structure_overlay() as overlay:
                result = subprocess.run([*command, '--overlay', overlay], capture_output=True, text=True, errors='replace')
        else:
            result = subprocess.run(command, capture_output=True, text=True, errors='replace')
        if result.returncode or not capture.is_file():
            detail = (result.stderr.strip() or result.stdout.strip() or f'código {result.returncode}, sem captura')[-1500:]
            raise RuntimeError(f'Falha na captura Vulkan: {detail}')
        if args.validation:
            # A camada de validação também pode escrever VUIDs em stdout.
            sys.stderr.write(result.stdout)
        if result.stderr:
            sys.stderr.write(result.stderr)
        image, _ = _png(Image, capture)
    metadata = PngImagePlugin.PngInfo()
    for key, value in zip(PARAMETERS, (camera, str(args.time), args.mode)):
        metadata.add_text(key, value)
    _save(image, path, metadata)
    output = dict(ok=True, mode=args.mode, camera=camera, time=args.time, output=str(path),
                  width=image.width, height=image.height)
    if pose is not None:
        output['eye'], output['look'] = list(pose[0]), list(pose[1])
    return output


def _compare(args):
    camera, pose = camera_label(args.camera, args.eye, args.look)
    path = _output(args.output or _dev() / 'diff.png')
    if path in (args.before.resolve(), args.after.resolve()):
        raise ValueError('O mapa de diferenças não pode sobrescrever as imagens de entrada.')
    Image, ImageChops, _ = _image_api()
    before, before_info = _png(Image, args.before)
    after, after_info = _png(Image, args.after)
    if before.size != after.size:
        raise ValueError(f'Dimensões diferentes: antes {before.width} × {before.height}, '
                         f'depois {after.width} × {after.height}.')
    for info in (before_info, after_info):
        if CAMERA in info and info[CAMERA] != camera:
            raise ValueError(f'Câmera registrada {info[CAMERA]!r} difere de {camera!r}.')
    for key in PARAMETERS[1:]:
        if key in before_info and key in after_info and before_info[key] != after_info[key]:
            parameter = 'tempo' if key == 'vigilia.time' else 'modo'
            raise ValueError(f'As capturas registram valores diferentes para {parameter}.')

    difference = ImageChops.difference(before, after)
    red, green, blue, alpha = difference.split()
    heat = ImageChops.lighter(ImageChops.lighter(red, green), ImageChops.lighter(blue, alpha))
    count = before.width * before.height
    changed = count - heat.histogram()[0]
    histogram = difference.histogram()
    sums = [sum((i % 256) ** power * n for i, n in enumerate(histogram)) for power in (1, 2)]
    _save(heat, path)
    output = dict(ok=True, output=str(path), camera=camera,
                  camera_verified=CAMERA in before_info and CAMERA in after_info,
                  width=before.width, height=before.height, pixels=count, changed_pixels=changed,
                  changed_ratio=changed / count, mae=sums[0] / (4 * count * 255),
                  rmse=sqrt(sums[1] / (4 * count)) / 255, max_difference=heat.getextrema()[1] / 255)
    if pose is not None:
        output['eye'], output['look'] = list(pose[0]), list(pose[1])
    return output


def register(subparsers):
    render = subparsers.add_parser('render', help='Inspecionar e comparar imagens Vulkan')
    actions = render.add_subparsers(dest='action', required=True)
    debug = actions.add_parser('debug', help='Capturar um modo de diagnóstico')
    debug.set_defaults(handler=_capture)
    debug.add_argument('mode', metavar='NOME', help=', '.join(MODES))
    debug.add_argument('--time', type=int, default=0, help='Tempo fixo em segundos (0–86400)')
    debug.add_argument('--validation', action='store_true', help='Ativar a validação Vulkan')
    compare = actions.add_parser('compare', help='Medir diferenças e gravar um mapa PNG')
    compare.set_defaults(handler=_compare)
    compare.add_argument('--before', type=Path, required=True)
    compare.add_argument('--after', type=Path, required=True)
    for action in (debug, compare):
        action.add_argument('--output', type=Path, help='PNG de saída (padrão: <projeto>/.umbra/dev/<modo ou diff>.png)')
        action.add_argument('--camera', default=None, help='Cômodo de referência (padrão: sala)')
        action.add_argument('--eye', type=float, nargs=3, metavar=('X', 'Y', 'Z'),
                            help='Posição da câmera em metros')
        action.add_argument('--look', type=float, nargs=3, metavar=('X', 'Y', 'Z'),
                            help='Ponto observado pela câmera em metros')
