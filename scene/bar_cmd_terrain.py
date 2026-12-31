"""Comandos `terrain` do BAR CLI: relevo por ruído, pincéis de altura, erosão térmica e mapa de alturas.

As mudanças devolvem {steps: [propostas de change]} e nunca gravam a cena; os limites valem os de terrain e
terrain_brush. `terrain export` é a exceção: grava um mapa novo no disco e não muda a cena.
"""
import bar_cmd_space
import terrain
import terrain_brush
import terrain_heightmap
import terrain_grid
import terrain_ops
from structure import Invalid

LAYER = 'escultura'  # Camada sculpt que `world create` prepara.
STRENGTH, SOFTNESS, ITERATIONS = 1, .5, 8
_BRUSH = ('--at X,Z (m) ou --path "X,Z;X,Z" ou [[X,Z],...] (m); --radius m, maior que zero; opcionais: '
          f'--relative REGIÃO|ID|X,Z desloca o traçado; --strength 0 a 1 (padrão {STRENGTH}); '
          f'--softness 0 a 1, parte do raio que esmaece (padrão {SOFTNESS}); --layer ID sculpt (padrão {LAYER})')
_SPEC = ('--spec JSON ou arquivo com width, height, orientation (+z ou -z), format (f32le ou u16le), scale e '
         'range [min, max] em metros')
COMMANDS = {
    'terrain noise': 'Trocar a base do mundo, inclusive mapa importado, por relevo de ruído; conserva as camadas: '
                     '--seed inteiro de 0 a 4294967295; --frequency ciclos por metro, maior que zero; '
                     '--amplitude m, a partir de 0; --height m (padrão: altura da base atual, ou 0 se importada)',
    'terrain raise': f'Elevar o terreno: --amount m, a partir de 0; {_BRUSH}',
    'terrain flatten': 'Nivelar o terreno: --height m (padrão: altura do terreno no primeiro ponto do traçado); '
                       f'{_BRUSH}',
    'terrain valley': f'Abrir um vale ao longo do traçado: --amount m de profundidade, a partir de 0; {_BRUSH}',
    'terrain smooth': f'Suavizar localmente o relevo: {_BRUSH}',
    'terrain ramp': 'Rampa local: --path com exatamente dois pontos distintos; --heights Y0,Y1 ou [Y0,Y1] em metros; '
                    f'{_BRUSH}',
    'terrain noise-brush': 'Ruído local, sem trocar a base: --seed inteiro de 0 a 4294967295; '
                           '--frequency ciclos por metro, maior que zero; --amplitude m, a partir de 0; '
                           f'{_BRUSH}',
    'terrain sample': 'Consultar relevo e material autorados: --at X,Z (m); --relative REGIÃO|ID|X,Z opcional. '
                      'Não altera a cena nem entra em receita',
    'terrain estimate': 'Estimar somente a grade antes de criar o mundo, sem criação, material ou spawn: '
                        f'--size LxP (m); opcionais: {bar_cmd_space._GRID}; '
                        f'padrões: centrado em 0,0, espaçamento {bar_cmd_space.SPACING}, '
                        f'região {bar_cmd_space.GRID_REGION}',
    'terrain erosion': 'Erosão térmica, que escorre o excesso de desnível sem perder volume: --talus m, desnível '
                       'estável entre amostras vizinhas, maior que zero; --iterations inteiro de 1 a '
                       f'{terrain_brush.MAX_ITERATIONS} (padrão {ITERATIONS}); {_BRUSH}',
    'terrain import': f'Trocar a base do mundo por um mapa de alturas: --input ARQUIVO de bytes brutos; {_SPEC}; '
                      'width e height são os da grade mais um; --confirm-loss true quando o formato perde precisão',
    'terrain export': f'Gravar o relevo num mapa novo, com o spec em ARQUIVO.json: --output ARQUIVO (não sobrescreve); '
                      f'{_SPEC}; --confirm-loss true quando o formato perde precisão. Não muda a cena, grava fora dela '
                      'e não entra em receita',
}
_BRUSH_OPTIONS = {'at', 'path', 'relative', 'radius', 'strength', 'softness', 'layer'}
_OPTIONS = {
    'terrain noise': {'seed', 'frequency', 'amplitude', 'height'},
    'terrain raise': _BRUSH_OPTIONS | {'amount'},
    'terrain flatten': _BRUSH_OPTIONS | {'height'},
    'terrain valley': _BRUSH_OPTIONS | {'amount'},
    'terrain smooth': _BRUSH_OPTIONS,
    'terrain ramp': _BRUSH_OPTIONS | {'heights'},
    'terrain noise-brush': _BRUSH_OPTIONS | {'seed', 'frequency', 'amplitude'},
    'terrain sample': {'at', 'relative'},
    'terrain estimate': bar_cmd_space._GRID_OPTIONS,
    'terrain erosion': _BRUSH_OPTIONS | {'talus', 'iterations'},
    'terrain import': {'input', 'spec', 'confirm_loss'},
    'terrain export': {'output', 'spec', 'confirm_loss'},
}


def execute(doc, name, p):
    if name not in COMMANDS:
        raise ValueError(f'comando desconhecido: {name}')
    extra = sorted(p.keys() - _OPTIONS[name] - bar_cmd_space._SHARED)
    if extra:
        raise ValueError(f'{name}: opções desconhecidas: {", ".join("--" + item.replace("_", "-") for item in extra)}')
    if name == 'terrain estimate':
        bar_cmd_space._district(doc)
        grid = bar_cmd_space.creation_grid(p)
        return dict(grid=grid, estimate=terrain_grid.estimate(grid), scope='terrain_grid')
    world = bar_cmd_space._world(doc)
    if name == 'terrain sample':
        x, z = bar_cmd_space.point(doc, p)
        surface = terrain_ops.sample(world, x, z)
        if surface is None:
            raise Invalid('terrain', 'at', 'ponto fora da grade', 'Informe um ponto dentro da grade')
        nx, ny, nz = surface.normal
        weights = surface.weights if isinstance(surface, terrain_ops.PaintedSurface) else {surface.material: 1.0}
        return dict(position=[x, surface.height, z], height=surface.height, slope=surface.slope,
                    normal=surface.normal, gradient=[-nx / ny, -nz / ny],
                    material=surface.material, weights=weights)
    if name == 'terrain export':
        return _export(world, p)
    return dict(steps=[dict(world=_HANDLERS[name](world, doc, p))])


def _spec(p):
    value = _need(p, 'spec')
    if not isinstance(value, str):
        return value
    import change  # Local: a autoria inteira só é necessária para ler o arquivo.
    return change._input(value)


def _confirm(p):
    value = p.get('confirm_loss', False)
    if type(value) is not bool:
        raise ValueError('--confirm-loss deve ser true ou false')
    return value


def _export(world, p):
    if p.get('batch') is True:
        raise ValueError('terrain export grava um arquivo fora da cena e não entra em receita')
    output, spec, confirm = str(_need(p, 'output')), _spec(p), _confirm(p)
    import change
    if p.get('preview'):
        # A mesma conversão da gravação, sem tocar o disco.
        step = terrain_heightmap.precision(spec)
        if step == 0 or confirm:
            terrain_heightmap.encode(terrain.compose(world), spec)
        return dict(output=output, spec=spec, precision=step, saved=False, needs_confirm_loss=step > 0 and not confirm)
    return change.export_terrain(world, spec, output, confirm) | dict(saved=True)


def _import(world, doc, p):
    return terrain_ops.import_operation(world, str(_need(p, 'input')), _spec(p), _confirm(p) or None)


def _need(p, field):
    if field not in p:
        raise ValueError(f'informe --{field}')
    return p[field]


def _path(doc, p):
    """Traçado [[x, z], ...] global de `at` ou `path`, deslocado por `relative`."""
    if ('at' in p) == ('path' in p):
        raise ValueError('informe --at ou --path, um dos dois')
    if 'at' in p:
        return [bar_cmd_space.point(doc, p)]
    points = p['path']
    if isinstance(points, str):
        points = points.split(';')
    if not isinstance(points, list) or not points:
        raise ValueError('--path inválido: use "X,Z;X,Z" ou [[X,Z],...]')
    dx, dz = bar_cmd_space._origin(doc, p)
    return [[x + dx, z + dz] for x, z in (bar_cmd_space._numbers(item, 2, 'path', 'X,Z;X,Z') for item in points)]


def _stroke(doc, p, tool, **fields):
    gesture = dict(tool=tool, path=_path(doc, p), radius=_need(p, 'radius'), strength=p.get('strength', STRENGTH),
                   softness=p.get('softness', SOFTNESS), **fields)
    return dict(op='stroke', layer=bar_cmd_space._text(p.get('layer', LAYER), 'layer'), gesture=gesture)


def _noise(world, doc, p):
    base = dict(kind='noise', version=terrain.NOISE_VERSION, height=p.get('height', world['base'].get('height', 0)),
                **{field: _need(p, field) for field in ('seed', 'frequency', 'amplitude')})
    return dict(op='base', base=base)


def _raise(world, doc, p):
    return _stroke(doc, p, 'raise', amount=_need(p, 'amount'))


def _flatten(world, doc, p):
    if 'height' in p:
        return _stroke(doc, p, 'level', height=p['height'])
    operation = _stroke(doc, p, 'level')
    # Quem lê a altura é a própria operação, na camada do pincel.
    operation['gesture']['capture'] = operation['gesture']['path'][0]
    return operation


def _valley(world, doc, p):
    return _stroke(doc, p, 'lower', amount=_need(p, 'amount'))


def _smooth(world, doc, p):
    return _stroke(doc, p, 'smooth')


def _ramp(world, doc, p):
    heights = bar_cmd_space._numbers(_need(p, 'heights'), 2, 'heights', 'Y0,Y1')
    return _stroke(doc, p, 'ramp', heights=heights)


def _noise_brush(world, doc, p):
    return _stroke(doc, p, 'noise', **{field: _need(p, field) for field in ('seed', 'frequency', 'amplitude')})


def _erosion(world, doc, p):
    return _stroke(doc, p, 'erosion', talus=_need(p, 'talus'), iterations=p.get('iterations', ITERATIONS))


_HANDLERS = {
    'terrain noise': _noise,
    'terrain raise': _raise,
    'terrain flatten': _flatten,
    'terrain valley': _valley,
    'terrain smooth': _smooth,
    'terrain ramp': _ramp,
    'terrain noise-brush': _noise_brush,
    'terrain erosion': _erosion,
    'terrain import': _import,
}
