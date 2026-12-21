"""Capturas dos passes Vulkan e comparação de pixels PNG."""
from contextlib import contextmanager
from math import sqrt
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


BUILD = Path(__file__).resolve().parents[1] / 'build'
DEV = BUILD / 'dev'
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
    """Exporta os volumes e apoios espaciais da planta vinculada a casa.vig."""
    import house
    from structure import STRUCTURAL

    index_path = BUILD / 'casa.edit.json'
    package = BUILD / 'casa.vig'
    try:
        index = house.read_json(index_path)
        size = package.stat().st_size
    except FileNotFoundError as exc:
        raise RuntimeError('Pacote estrutural ausente. Execute ./engine/run build.') from exc
    except ValueError as exc:
        raise ValueError(f'Índice estrutural inválido: {index_path}.') from exc
    building = house.load(Path(__file__).with_name('plan.json')).building
    if not isinstance(index, dict) or index.get('bytes') != size or index.get('layout') != house.layout(building):
        raise ValueError('A planta atual não corresponde à casa.vig. Execute ./engine/run build.')

    lines, centers = [], {}
    for entity in building.entities.values():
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
    # A fundação é um nó lógico da planta, sem coordenadas para desenhar uma aresta.
    link = (1., .29, .74)
    for name, center in centers.items():
        for support in building.entities[name].components.get('supports', ()):
            if support in centers and center != centers[support]:
                lines.extend((center + link, centers[support] + link))
    if not lines:
        raise ValueError('A planta vinculada não contém volumes estruturais.')

    DEV.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix='estrutura-', dir=DEV) as temp:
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
    mode = MODES.get(args.mode)
    if mode is None:
        raise ValueError(f'Modo de render desconhecido: {args.mode}. Use {", ".join(MODES)}.')
    path = _output(args.output or DEV / f'{args.mode}.png')
    binary = BUILD / 'vigilia-engine'
    if not binary.is_file():
        raise RuntimeError('Executável Vulkan ausente. Execute ./engine/run build.')
    Image, _, PngImagePlugin = _image_api()
    DEV.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix='captura-', dir=DEV) as temp:
        capture = Path(temp) / 'debug.png'
        command = [binary, '--debug', str(mode), '--capture', capture, '--no-hud', '--time', str(args.time),
                   '--camera', args.camera]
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
    for key, value in zip(PARAMETERS, (args.camera, str(args.time), args.mode)):
        metadata.add_text(key, value)
    _save(image, path, metadata)
    return dict(ok=True, mode=args.mode, camera=args.camera, time=args.time, output=str(path),
                width=image.width, height=image.height)


def _compare(args):
    path = _output(args.output or DEV / 'diff.png')
    if path in (args.before.resolve(), args.after.resolve()):
        raise ValueError('O mapa de diferenças não pode sobrescrever as imagens de entrada.')
    Image, ImageChops, _ = _image_api()
    before, before_info = _png(Image, args.before)
    after, after_info = _png(Image, args.after)
    if before.size != after.size:
        raise ValueError(f'Dimensões diferentes: antes {before.width} × {before.height}, '
                         f'depois {after.width} × {after.height}.')
    for info in (before_info, after_info):
        if CAMERA in info and info[CAMERA] != args.camera:
            raise ValueError(f'Câmera registrada {info[CAMERA]!r} difere de {args.camera!r}.')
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
    return dict(ok=True, output=str(path), camera=args.camera,
                camera_verified=CAMERA in before_info and CAMERA in after_info,
                width=before.width, height=before.height, pixels=count, changed_pixels=changed,
                changed_ratio=changed / count, mae=sums[0] / (4 * count * 255),
                rmse=sqrt(sums[1] / (4 * count)) / 255, max_difference=heat.getextrema()[1] / 255)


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
        action.add_argument('--output', type=Path, help='PNG de saída (padrão: engine/build/dev/<modo ou diff>.png)')
        action.add_argument('--camera', default='sala', help='Cômodo de referência (padrão: sala)')
