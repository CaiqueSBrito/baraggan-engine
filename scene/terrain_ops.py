"""Operações de mundo: produzem candidato e prévia de regiões sem gravar nem alterar a fonte.

`propose(doc, operation)` devolve (world, report). O mundo devolvido é uma cópia com só os ramos alterados;
o original nunca é mutado. O relatório é JSON puro, sem bytes. `check(doc, world)` aplica as recusas
que dependem da planta do bairro: spawn sem apoio e corpo dentro de sólido de construção. O material precisa estar no catálogo da cena.
"""
import base64
from functools import partial
from math import atan, ceil, degrees, floor, hypot
from pathlib import Path
from typing import NamedTuple
import numpy as np
import district
import neighborhood
import pcg_ops
import pcg_space
import polygons
import regional_changes
import terrain
import terrain_brush
import terrain_grid
import terrain_heightmap
import terrain_infra
import terrain_profile
import terrain_resize
import terrain_weights
from structure import Invalid, key, number

OWNER = 'world'
BODY_HEIGHT = 1.8  # Altura do corpo do jogador, em metros.
BODY_HALF = .3  # Meia largura do corpo, em metros; usada só no teste de cruzamento com sólidos.
MAX_SPAWN_SLOPE = 45.  # Declive máximo, em graus, do chão que sustenta o spawn e o corpo.


class PaintedSurface(NamedTuple):
    """Amostra com superfície pintada: pesos e atrito interpolados sobre a célula."""
    height: float
    normal: tuple
    slope: float
    material: str
    weights: dict
    dry: float
    wet: float
    step: str


WORLD_SPECS = {
    'create': dict(required=('world',), optional=('confirm_loss',)),
    'resize': dict(required=('grid',), optional=('confirm_loss',)),
    'enable': dict(required=('enabled',), optional=()),
    'spawn': dict(required=('xz',), optional=()),
    'base': dict(required=('base',), optional=('confirm_loss',)),
    'import': dict(required=('spec', 'bytes'), optional=('confirm_loss',)),
    'stroke': dict(required=('layer', 'gesture'), optional=()),
    'paint': dict(required=('layer', 'gesture', 'material'), optional=()),
    'mask-paint': dict(required=('layer', 'gesture', 'value'), optional=()),
    'biome-set': dict(required=('surface',), optional=()),
    'layer-set': dict(required=('layer', 'enabled'), optional=()),
    'finish-add': dict(required=('layer',), optional=()),
    'profile-set': dict(required=('id', 'spec'), optional=()),
    'foundation-set': dict(required=('id', 'spec'), optional=()),
    'water-set': dict(required=('id', 'spec'), optional=()),
    'profile-remove': dict(required=('id',), optional=()),
    'foundation-remove': dict(required=('id',), optional=()),
    'water-remove': dict(required=('id',), optional=()),
    **pcg_ops.SPECS,
}


BRUSHES = ('stroke', 'paint', 'mask-paint')  # Gestos locais: a fonte anterior já foi aceita.


def propose(doc, operation):
    """Candidato e relatório de uma operação de mundo; nada é gravado.

    Pincel e PCG partem de um mundo já aceito e conferem só o que alteram: o pincel, as amostras, os acessos e o
    spawn alcançados por elas; o PCG, o próprio estado, que ele mesmo valida. As demais revalidam o mundo inteiro."""
    if getattr(doc, 'buildings', None) is None:
        raise Invalid(OWNER, 'doc', 'planta isolada não aceita operação de mundo', 'Edite o bairro, não uma planta isolada')
    name, fields = _operation(operation)
    summary, world = None, getattr(doc, 'world', None)
    if name in pcg_ops.SPECS:
        candidate, bounds, regions, warnings, summary = pcg_ops.propose(name, doc, world, fields)
    else:
        candidate, bounds, regions, warnings = _HANDLERS[name](doc, world, fields)
    local = name in BRUSHES or name in pcg_ops.SPECS
    if not local:
        terrain.validate(candidate)
    if bounds is not None:
        heights = terrain.compose(candidate, bounds=bounds, imported=terrain.imported(candidate))
        if not np.isfinite(heights).all():
            raise Invalid(OWNER, 'height', 'altura fora do intervalo float32', 'Use alturas e amplitudes menores')
        # Sete materiais numa região não se publicam: a recusa vem antes de gravar. A inclinação alcança um vizinho.
        terrain_weights.check_regions(candidate, terrain_grid.affected(candidate['grid'], bounds))
    near = None
    if local:
        near = [] if name in pcg_ops.SPECS else regional_changes.world_rects(world, candidate)
    check(doc, candidate, near)
    if name in ('water-set', 'profile-set'):
        # No relatório da operação, o aviso chega igual ao terminal, ao lote e ao Editor 3D.
        water = name == 'water-set'
        ids = {fields['id']}
        warnings = [*warnings, *water_crossings(candidate, neighborhood.Outdoors(doc),
                                                waters=ids if water else None, roads=None if water else ids)]
    grid = candidate['grid']
    buildings = _buildings(doc, _window_rect(grid, bounds)) if bounds is not None else []
    affected = None
    if 'pcg' in candidate and name not in pcg_ops.SPECS:
        spawn_cells = _spawn_region(grid, candidate['spawn']) if name == 'spawn' else []
        affected = _pcg_affected(candidate['pcg'], {*map(tuple, regions), *spawn_cells})
        # O pincel já ajusta os gerados junto com o gesto; só resta rever o que o autor travou.
        warnings = [*warnings, *_pcg_warnings({**affected, 'graphs': {}} if name in BRUSHES else affected)]
    report = {
        'op': name,
        'estimate': terrain_grid.estimate(grid),
        'regions': [list(region) for region in regions],
        'buildings': buildings,
        'warnings': warnings,
        'bounds': list(bounds) if bounds is not None else None,
    }
    if affected is not None:
        report['pcg_affected'] = affected
    if summary is not None:
        report['pcg'] = summary
    # Uma pincelada não muda paleta nem objetos: o orçamento do atlas é o do mundo já aceito.
    if name not in BRUSHES and ('surface' in candidate or 'pcg' in candidate):
        import studio  # Local: o studio importa o bairro e não deve carregar com este módulo.
        atlas = neighborhood.terrain_budget(doc, studio.contents(doc.data), candidate)
        if atlas is not None:
            report['atlas'] = atlas
    return candidate, report


def check(doc, world=None, near=None):
    """Recusa material fora do catálogo da cena, sempre; spawn sem apoio ou dentro de sólido só com mundo ativo.

    `near` são os retângulos, em metros, do terreno alterado desde um mundo já aceito: fora deles nada se recalcula."""
    if world is None:
        world = doc.world
    if world is None:
        return
    import bake  # Local: o preparo importa a cena inteira e não deve carregar com este módulo.
    if world['material'] not in bake.material_catalog():
        raise Invalid(OWNER, 'material', f"material de terreno desconhecido: {world['material']}",
                      'Escolha um ID do catálogo de materiais da cena')
    if not world['enabled']:
        return
    if near is not None:
        if not near:
            return
        x, z = world['spawn']
        margin = BODY_HALF + float(world['grid']['spacing'])
        if not any(a <= x+margin and x-margin <= c and b <= z+margin and z-margin <= d for a, b, c, d in near):
            _access(doc, world, near)
            return
    x, z = world['spawn']
    surface = _sample(world, x, z)
    if surface is None:
        raise Invalid(OWNER, 'spawn', 'spawn sem terreno sob ele', 'Use um ponto dentro da grade')
    # O corpo precisa de apoio nos quatro extremos cardinais, não só no centro.
    for px, pz in ((x, z), (x-BODY_HALF, z), (x+BODY_HALF, z), (x, z-BODY_HALF), (x, z+BODY_HALF)):
        edge = surface if (px, pz) == (x, z) else _sample(world, px, pz)
        if edge is None or edge.slope > MAX_SPAWN_SLOPE:
            raise Invalid(OWNER, 'spawn', 'spawn sem apoio ou com declive acima de 45 graus',
                          'Afaste o ponto inicial da borda e escolha chão com até 45 graus')
    _body(doc, x, z, surface.height)
    _access(doc, world, near)


def _access(doc, world, near):
    if doc.buildings or world.get('infrastructure'):
        import terrain_access  # Local: o acesso lê a planta e não deve carregar com este módulo.
        terrain_access.check(doc, world, near)


def _operation(operation):
    if not isinstance(operation, dict) or 'op' not in operation:
        raise Invalid(OWNER, 'operation', 'operação inválida', 'Use um dict com o campo op')
    name = operation['op']
    if not isinstance(name, str) or name not in WORLD_SPECS:
        raise Invalid(OWNER, 'op', f'operação desconhecida: {name}', 'Use ' + ', '.join(WORLD_SPECS))
    spec = WORLD_SPECS[name]
    for field in spec['required']:
        if field not in operation:
            raise Invalid(OWNER, field, 'campo ausente', f'Informe {field} para a operação {name}')
    allowed = {'op', *spec['required'], *spec['optional']}
    for field in sorted(operation.keys() - allowed):
        raise Invalid(OWNER, field, 'campo não aceito por esta operação', 'Remova o campo ou troque a operação')
    fields = {k: v for k, v in operation.items() if k != 'op'}
    if 'confirm_loss' in fields and type(fields['confirm_loss']) is not bool:
        raise Invalid(OWNER, 'confirm_loss', 'valor não é booleano', 'Use true ou false')
    return name, fields


def _active_world(world):
    if world is None:
        raise Invalid(OWNER, 'world', 'mundo inexistente', 'Crie o mundo antes desta operação')


def _whole(grid):
    nx, nz = terrain_grid.validate_grid(grid)
    return (0, 0, nx, nz), terrain_grid.affected(grid, (0, 0, nx, nz), 0)


def _guard(base, fields):
    """Conversão de mapa importado: com perda de precisão, exige confirmação antes de decodificar."""
    if not isinstance(base, dict) or base.get('kind') != 'import':
        return []
    if 'spec' not in base:
        raise Invalid(OWNER, 'spec', 'campo ausente', 'Informe o spec do mapa de alturas')
    precision = terrain_heightmap.precision(base['spec'])
    if precision <= 0:
        return []
    if fields.get('confirm_loss') is not True:
        raise Invalid(OWNER, 'confirm_loss', f'a conversão perde até {precision:.6f} m de altura',
                      'Informe confirm_loss true para aceitar a perda')
    return [f'conversão perde até {precision:.6f} m de altura']


def _create(doc, world, fields):
    if world is not None:
        raise Invalid(OWNER, 'world', 'mundo já existe', 'Use outra operação para alterar o mundo existente')
    candidate = fields['world']
    if not isinstance(candidate, dict):
        raise Invalid(OWNER, 'world', 'mundo inválido', 'Use um dict completo do mundo')
    warnings = _guard(candidate.get('base'), fields)
    terrain.validate(candidate)
    bounds, regions = _whole(candidate['grid'])
    return candidate, bounds, regions, warnings


def water_crossings(world, outdoors, waters=None, roads=None):
    """Avisos de via sobre rio ou lago, com as cotas no encontro; `waters` e `roads` restringem pelos IDs.

    A via pode cruzar a água, mas o jogo não tem ponte nem vão: o autor precisa saber onde isso acontece."""
    infra = (world or {}).get('infrastructure', {})
    found = []
    imported = None
    for water, spec in sorted(infra.items()):
        if spec['kind'] not in ('river', 'lake') or waters is not None and water not in waters:
            continue
        path = [tuple(point) for point in spec['path']]
        # O leito do rio é a metade da largura; a do lago é o interior, e a margem não molha.
        wet = pcg_space._strip(path, spec['width']/2 if spec['kind'] == 'river' else .01)
        for road in outdoors.streets:
            if roads is not None and road.id not in roads:
                continue
            at = _meeting(road.line.points, outdoors.plan.bands[road.id], spec['kind'], path, wet)
            if at is None:
                continue
            x, z = at
            level = float(terrain_profile.project(x, z, path, spec['levels'])[1])
            bed = level - spec['depth']
            profile = infra.get(road.id)
            if profile is None or profile['kind'] != 'road':
                height, slope = 0., None
            else:
                if imported is None:
                    imported = terrain.imported(world)
                points, heights = terrain_profile.axis(world, profile, imported)
                k = min(range(len(points) - 1), key=lambda k: float(
                    terrain_profile.project(x, z, points[k:k+2], heights[k:k+2])[0]))
                height = float(terrain_profile.project(x, z, points[k:k+2], heights[k:k+2])[1])
                slope = degrees(atan(abs(heights[k+1] - heights[k]) /
                                     hypot(points[k+1][0] - points[k][0], points[k+1][1] - points[k][1])))
            text = (f'{water}: a via {road.id} cruza a água em ({x:.2f}, {z:.2f}) sem ponte nem vão: '
                    f'água {level:.2f} m, leito {bed:.2f} m, via {height:.2f} m')
            if slope is None:
                text += (f'; sem perfil, a via fica na cota 0 e não acompanha a calha; '
                         f'confira ./bar road profile --ids {road.id} --mode auto')
            else:
                text += f', declive ali {slope:.1f}°'
                if height > bed:
                    text += '; o aterro da via interrompe a calha'
            if height <= level:
                text += '; a via fica na água ou abaixo dela'
            found.append(text)
    return found


def _meeting(axis, bands, kind, path, wet):
    """Primeiro ponto em que a via alcança a água: eixo que cruza, eixo dentro do lago ou pista sobre o leito."""
    for i, t, _, _ in terrain_infra.intersections(axis, path):
        (ax, az), (bx, bz) = axis[i], axis[i+1]
        return ax + (bx - ax)*t, az + (bz - az)*t
    if kind == 'lake':
        for x, z in axis:
            if pcg_space._inside(path, x, z):
                return x, z
    for quad in bands:
        for piece in wet:
            if polygons.overlaps(quad, piece):
                return polygons.centroid(polygons.intersect(quad, piece) or quad)
    return None


def import_operation(world, source, spec, confirm_loss=None):
    """Operação `import` a partir do mapa em `source`, igual para o terminal e o Editor 3D.

    Confere grade, perda e tamanho antes de ler o arquivo; a operação leva os bytes em base64."""
    _active_world(world)
    precision = terrain_heightmap.precision(spec)
    nx, nz = terrain_grid.validate_grid(world['grid'])
    if spec['width'] != nx + 1 or spec['height'] != nz + 1:
        raise Invalid(OWNER, 'spec', f'o mapa tem {spec["width"]}x{spec["height"]} amostras; '
                      f'a grade pede {nx + 1}x{nz + 1}', f'Use width {nx + 1} e height {nz + 1}')
    if precision > 0 and confirm_loss is not True:
        raise Invalid(OWNER, 'confirm_loss', f'a importação perde até {precision:.6f} m de altura',
                      'Confirme a perda para continuar')
    path = Path(source)
    expected = spec['width'] * spec['height'] * terrain_heightmap.FORMATS[spec['format']].itemsize
    try:
        size = path.stat().st_size
        raw = path.read_bytes() if size == expected else None
    except OSError as error:
        raise Invalid(OWNER, 'input', f'não foi possível ler o mapa {path}: {error}',
                      'Confira o caminho e a permissão de leitura', code='file_error') from error
    if raw is None:
        raise Invalid(OWNER, 'input', f'o arquivo tem {size} bytes; o spec pede {expected}',
                      'Aponte o mapa que corresponde ao spec')
    operation = dict(op='import', spec=spec, bytes=base64.b64encode(raw).decode('ascii'))
    if confirm_loss is not None:
        operation['confirm_loss'] = confirm_loss
    return operation


def _resize(doc, world, fields):
    """Troca a grade conservando cada amostra, mapa importado e objeto no mesmo ponto do mundo.

    Com confirm_loss, recorta escultura, pintura e máscaras que ficarem fora dela. Spawn, infraestrutura e objetos
    do PCG não são cortados: a validação do candidato recusa. Quando as duas grades têm regiões em comum
    (`terrain_resize.resize`), o relatório e o preparo alcançam só as regiões novas e as de borda."""
    _active_world(world)
    grid, old = fields['grid'], world['grid']
    bounds, regions = _whole(grid)
    if grid == old:
        raise Invalid(OWNER, 'grid', 'a grade já tem essas medidas', 'Altere tamanho, origem, espaçamento ou região')
    pcg = world.get('pcg', {})
    placed = bool(pcg.get('results') or pcg.get('manual'))
    # Amostras são guardadas por índice: só se conservam no mesmo ponto sobre a mesma malha.
    indexed = placed or world['base']['kind'] == 'import' or any(
        layer['delta'] or layer.get('mask') or layer.get('paint') for layer in world['layers'])
    shift = terrain_resize.layout(old, grid)
    if indexed and shift is None:
        field = 'origin' if float(grid['spacing']) == float(old['spacing']) else 'spacing'
        raise Invalid(OWNER, field, 'o mundo já tem conteúdo indexado pela grade',
                      f'Conserve spacing {old["spacing"]} e mova origin em múltiplos dele, ou remova antes o relevo, '
                      'a pintura e os objetos gerados')
    if placed and grid['region'] != old['region']:
        raise Invalid(OWNER, 'region', 'o mundo já tem conteúdo indexado pela grade',
                      f'Conserve region em {old["region"]} ou remova antes os objetos gerados')
    (ox, oz), (width, depth) = old['origin'], old['size']
    (x, z), (new_width, new_depth) = grid['origin'], grid['size']
    lost = x > ox or z > oz or x + new_width < ox + width or z + new_depth < oz + depth
    if lost and fields.get('confirm_loss') is not True:
        raise Invalid(OWNER, 'confirm_loss', 'a nova grade deixa de fora parte do terreno atual',
                      'Informe confirm_loss true para aceitar a perda')
    warnings = ['a nova grade deixa de fora parte do terreno anterior'] if lost else []
    candidate = {**world, 'grid': grid}
    if shift is not None:
        candidate, dropped = terrain_resize.reindex(world, grid)
        if dropped:
            warnings.append('amostras descartadas fora da grade: ' +
                            ', '.join(f'{count} de {name}' for name, count in sorted(dropped.items())))
    step = terrain_resize.resize(old, grid)
    if step is None:
        warnings.append('o terreno será preparado por inteiro; para refazer só as bordas, conserve spacing e region '
                        'e mova origin em múltiplos de region * spacing')
    elif step.fresh:
        region = grid['region']
        nx, nz = terrain_grid.validate_grid(grid)
        regions = sorted(step.fresh)
        bounds = (min(rx for rx, _ in regions)*region, min(rz for _, rz in regions)*region,
                  min((max(rx for rx, _ in regions) + 1)*region, nx),
                  min((max(rz for _, rz in regions) + 1)*region, nz))
    return candidate, bounds, regions, warnings


def _enable(doc, world, fields):
    _active_world(world)
    enabled = fields['enabled']
    if type(enabled) is not bool:
        raise Invalid(OWNER, 'enabled', 'valor não é booleano', 'Use true ou false')
    if enabled == world['enabled']:
        raise Invalid(OWNER, 'enabled', 'mundo já está nesse estado', 'Escolha outro valor ou outra operação')
    bounds, regions = _whole(world['grid'])
    return {**world, 'enabled': enabled}, bounds, regions, []


def _spawn(doc, world, fields):
    _active_world(world)
    xz = fields['xz']
    if not isinstance(xz, (list, tuple)) or len(xz) != 2:
        raise Invalid(OWNER, 'spawn', 'ponto inválido', 'Use [x, z] em metros')
    spawn = [float(number(v, OWNER, 'spawn')) for v in xz]
    if spawn == list(world['spawn']):
        raise Invalid(OWNER, 'spawn', 'spawn já está nesse ponto', 'Escolha outro ponto')
    return {**world, 'spawn': spawn}, None, [], []


def _base(doc, world, fields):
    _active_world(world)
    base = fields['base']
    if not isinstance(base, dict):
        raise Invalid(OWNER, 'base', 'base inválida', "Use um dict com kind 'flat', 'noise' ou 'import'")
    return _replace_base(world, base, fields)


def _import(doc, world, fields):
    _active_world(world)
    base = {'kind': 'import', 'spec': fields['spec'], 'bytes': fields['bytes']}
    return _replace_base(world, base, fields)


def _replace_base(world, base, fields):
    if base == world['base']:
        raise Invalid(OWNER, 'base', 'base já é esta', 'Escolha outra base')
    warnings = _guard(base, fields)
    candidate = {**world, 'base': base}
    terrain.validate(candidate)
    bounds, regions = _whole(world['grid'])
    return candidate, bounds, regions, warnings


def _stroke(doc, world, fields):
    _active_world(world)
    if not world['enabled']:
        raise Invalid(OWNER, 'enabled', 'mundo desligado não aceita pincel', 'Ative o mundo antes')
    layer_id = key(fields['layer'], OWNER, 'layer')
    index, layer = _find_layer(world, layer_id)
    if layer['stage'] != 'sculpt' or not layer['enabled']:
        raise Invalid(OWNER, 'layer', 'camada não é sculpt ativa', 'Use uma camada sculpt habilitada')
    # Captura e pincel leem o solo até a camada corrente, inclusive; as posteriores não entram.
    ground = {**world, 'layers': world['layers'][:index+1]}
    gesture = _resolve_gesture(ground, fields['gesture'])
    grid = world['grid']
    nx, nz = terrain_grid.validate_grid(grid)
    i0, j0, i1, j1 = _stroke_window(gesture, grid, nx, nz)
    heights = terrain.compose(ground, bounds=(i0, j0, i1, j1), imported=terrain.imported(world))
    deltas = terrain_brush.stroke(_local_grid(grid, i0, j0, i1, j1), heights, gesture, _layer_mask(layer, (i0, j0, i1, j1)))
    current = layer['delta']
    merged = dict(current)
    changed = []
    for local, value in deltas.items():
        li, lj = (int(v) for v in local.split(','))
        gi, gj = li + i0, lj + j0
        name = f'{gi},{gj}'
        total = merged.get(name, 0.) + value
        if total == 0.:
            merged.pop(name, None)
        else:
            merged[name] = total
        if total != current.get(name, 0.):
            changed.append((gi, gj))
    if not changed:
        raise Invalid(OWNER, 'gesture', 'gesto sem efeito na camada', 'Aproxime o traçado ou aumente o raio')
    layers = list(world['layers'])
    layers[index] = {**layer, 'delta': dict(sorted(merged.items()))}
    candidate = {**world, 'layers': layers}
    bounds = (min(i for i, _ in changed), min(j for _, j in changed),
              max(i for i, _ in changed), max(j for _, j in changed))
    return candidate, bounds, sorted(regional_changes.cell_regions(grid, changed)), []


def _paint(doc, world, fields):
    _active_world(world)
    if not world['enabled']:
        raise Invalid(OWNER, 'enabled', 'mundo desligado não aceita pintura', 'Ative o mundo antes')
    layer_id = key(fields['layer'], OWNER, 'layer')
    index, layer = _find_layer(world, layer_id)
    if layer['stage'] != 'finish' or not layer['enabled']:
        raise Invalid(OWNER, 'layer', 'camada não é finish ativa', 'Use uma camada finish habilitada')
    if 'surface' not in world:
        raise Invalid(OWNER, 'surface', 'superfície ausente', 'Declare world.surface antes de pintar')
    material = key(fields['material'], OWNER, 'material')
    if material not in {entry['id'] for entry in world['surface']['palette']}:
        raise Invalid(OWNER, 'material', 'material fora da paleta', 'Use o id de uma entrada da paleta')
    gesture = _brush_gesture(fields['gesture'])
    grid = world['grid']
    nx, nz = terrain_grid.validate_grid(grid)
    window = _stroke_window(gesture, grid, nx, nz)
    weights = _brush_weights(grid, window, gesture, _layer_mask(layer, window))
    paint = layer.get('paint', {})
    new_paint = dict(paint)
    changed = []
    for (gi, gj), weight in weights.items():
        name = f'{gi},{gj}'
        previous = paint.get(name, {})
        current = {mat: amount * (1. - weight) for mat, amount in previous.items()}
        current[material] = current.get(material, 0.) + weight
        current = {mat: amount for mat, amount in current.items() if amount != 0.}
        if current == previous:
            continue
        changed.append((gi, gj))
        if current:
            new_paint[name] = dict(sorted(current.items()))
        else:
            new_paint.pop(name, None)
    if not changed:
        raise Invalid(OWNER, 'gesture', 'gesto sem efeito na pintura', 'Aproxime o traçado ou aumente a força')
    layers = list(world['layers'])
    layers[index] = {**layer, 'paint': dict(sorted(new_paint.items()))}
    return _touched(world, layers, changed, grid)


def _mask_paint(doc, world, fields):
    _active_world(world)
    if not world['enabled']:
        raise Invalid(OWNER, 'enabled', 'mundo desligado não aceita proteção', 'Ative o mundo antes')
    layer_id = key(fields['layer'], OWNER, 'layer')
    index, layer = _find_layer(world, layer_id)
    if not layer['enabled']:
        raise Invalid(OWNER, 'layer', 'camada desligada não aceita proteção', 'Ative a camada antes')
    value = float(number(fields['value'], OWNER, 'value'))
    if not 0. <= value <= 1.:
        raise Invalid(OWNER, 'value', 'valor fora de 0 a 1', 'Use um valor de 0 a 1')
    gesture = _brush_gesture(fields['gesture'])
    grid = world['grid']
    nx, nz = terrain_grid.validate_grid(grid)
    window = _stroke_window(gesture, grid, nx, nz)
    weights = _brush_weights(grid, window, gesture, None)
    mask = layer.get('mask', {})
    new_mask = dict(mask)
    changed = []
    for (gi, gj), weight in weights.items():
        name = f'{gi},{gj}'
        previous = mask.get(name, 1.)
        current = previous * (1. - weight) + value * weight
        if current == previous:
            continue
        changed.append((gi, gj))
        if current == 1.:
            new_mask.pop(name, None)
        else:
            new_mask[name] = current
    if not changed:
        raise Invalid(OWNER, 'gesture', 'gesto sem efeito na proteção', 'Aproxime o traçado ou mude o valor')
    new_layer = {k: v for k, v in layer.items() if k != 'mask'}
    if new_mask:
        new_layer['mask'] = dict(sorted(new_mask.items()))
    layers = list(world['layers'])
    layers[index] = new_layer
    return _touched(world, layers, changed, grid)


def _biome_set(doc, world, fields):
    _active_world(world)
    if not world['enabled']:
        raise Invalid(OWNER, 'enabled', 'mundo desligado não aceita bioma', 'Ative o mundo antes')
    surface = fields['surface']
    if not isinstance(surface, dict):
        raise Invalid(OWNER, 'surface', 'superfície inválida', 'Use um dict com palette, base, rules e water')
    if surface == world.get('surface'):
        raise Invalid(OWNER, 'surface', 'superfície já é esta', 'Escolha outra superfície')
    bounds, regions = _whole(world['grid'])
    return {**world, 'surface': surface}, bounds, regions, []


def _layer_set(doc, world, fields):
    _active_world(world)
    layer_id = key(fields['layer'], OWNER, 'layer')
    index, layer = _find_layer(world, layer_id)
    enabled = fields['enabled']
    if type(enabled) is not bool:
        raise Invalid(OWNER, 'enabled', 'valor não é booleano', 'Use true ou false')
    if enabled == layer['enabled']:
        raise Invalid(OWNER, 'enabled', 'camada já está nesse estado', 'Escolha outro valor ou outra operação')
    layers = list(world['layers'])
    layers[index] = {**layer, 'enabled': enabled}
    bounds, regions = _whole(world['grid'])
    return {**world, 'layers': layers}, bounds, regions, []


def _infra(families, remove, doc, world, fields):
    """Perfil, fundação ou água por ID: candidato com a intervenção trocada ou removida, sem mutar o mundo."""
    _active_world(world)
    ident = key(fields['id'], OWNER, 'id')
    infra = world.get('infrastructure', {})
    old = infra.get(ident)
    if old is not None and old['kind'] not in families:
        raise Invalid(OWNER, 'id', 'ID existe com outra família', 'Use um ID da família da operação')
    if remove:
        if old is None:
            raise Invalid(OWNER, 'id', 'intervenção ausente', 'Informe o ID de uma intervenção existente')
        spec = None
    else:
        spec = fields['spec']
        if not isinstance(spec, dict) or spec.get('kind') not in families:
            raise Invalid(OWNER, 'spec', 'família não confere com a operação', 'Use um spec da família da operação')
        if spec == old:
            raise Invalid(OWNER, 'spec', 'operação sem mudança', 'Altere a intervenção ou remova a operação')
    updated = dict(infra)
    if spec is None:
        del updated[ident]
    else:
        updated[ident] = spec
    if updated:
        candidate = {**world, 'infrastructure': updated}
    else:
        candidate = {k: v for k, v in world.items() if k != 'infrastructure'}
    boxes = [terrain_infra.bounds(world['grid'], entry) for entry in (old, spec) if entry is not None]
    bounds = (min(b[0] for b in boxes), min(b[1] for b in boxes), max(b[2] for b in boxes), max(b[3] for b in boxes))
    return candidate, bounds, terrain_grid.affected(world['grid'], bounds, 1), []


def _finish_add(doc, world, fields):
    _active_world(world)
    layer_id = key(fields['layer'], OWNER, 'layer')
    if any(layer['id'] == layer_id for layer in world['layers']):
        raise Invalid(OWNER, 'layer', 'camada já existe', 'Escolha outro id')
    layers = [*world['layers'], {'id': layer_id, 'stage': 'finish', 'enabled': True, 'delta': {}}]
    bounds, regions = _whole(world['grid'])
    return {**world, 'layers': layers}, bounds, regions, []


def _layer_mask(layer, window):
    """Máscara numpy da janela, só quando a camada tem mask; chaves globais 'i,j', amostra ausente vale 1."""
    if 'mask' not in layer:
        return None
    i0, j0, i1, j1 = window
    mask = np.ones((j1 - j0 + 1, i1 - i0 + 1))
    for name, value in layer['mask'].items():
        i, j = (int(v) for v in name.split(','))
        if i0 <= i <= i1 and j0 <= j <= j1:
            mask[j - j0, i - i0] = value
    return mask


def _brush_gesture(gesture):
    """Gesto fechado pincel: path, radius, strength e softness, validados como raise de 1 m."""
    if not isinstance(gesture, dict) or set(gesture) != {'path', 'radius', 'strength', 'softness'}:
        raise Invalid(OWNER, 'gesture', 'campos do gesto não conferem', 'Use exatamente path, radius, strength e softness')
    probe = {**gesture, 'tool': 'raise', 'amount': 1.}
    terrain_brush._check(probe)
    return probe


def _brush_weights(grid, window, gesture, mask):
    """Peso por amostra global: o raise de 1 m sobre terreno zero entrega o peso direto."""
    i0, j0, i1, j1 = window
    zeros = np.zeros((j1 - j0 + 1, i1 - i0 + 1))
    deltas = terrain_brush.stroke(_local_grid(grid, i0, j0, i1, j1), zeros, gesture, mask)
    weights = {}
    for local, value in deltas.items():
        li, lj = (int(v) for v in local.split(','))
        weights[(li + i0, lj + j0)] = value
    return weights


def _touched(world, layers, changed, grid):
    bounds = (min(i for i, _ in changed), min(j for _, j in changed),
              max(i for i, _ in changed), max(j for _, j in changed))
    return {**world, 'layers': layers}, bounds, sorted(regional_changes.cell_regions(grid, changed)), []


def _find_layer(world, layer_id):
    for index, layer in enumerate(world['layers']):
        if layer['id'] == layer_id:
            return index, layer
    raise Invalid(OWNER, 'layer', 'camada não encontrada', 'Informe o id de uma camada existente')


def _resolve_gesture(world, gesture):
    """Valida o gesto antes de qualquer cálculo; um level com capture recebe a altura lida no ponto."""
    if not isinstance(gesture, dict):
        raise Invalid(OWNER, 'gesture', 'gesto inválido', 'Use um dicionário com a ferramenta e seus campos')
    if gesture.get('tool') != 'level' or 'capture' not in gesture:
        terrain_brush._check(gesture)
        return gesture
    if 'height' in gesture:
        raise Invalid(OWNER, 'capture', 'level aceita height ou capture, não os dois', 'Remova um dos campos')
    x, z = (float(number(v, OWNER, 'capture')) for v in _pair(gesture['capture'], 'capture'))
    probe = {k: v for k, v in gesture.items() if k != 'capture'}
    probe['height'] = 0.
    terrain_brush._check(probe)
    surface = _sample(world, x, z)
    if surface is None:
        raise Invalid(OWNER, 'capture', 'ponto sem terreno', 'Use um ponto dentro da grade')
    probe['height'] = surface.height
    return probe


def _pair(value, field):
    if not isinstance(value, (list, tuple)) or len(value) != 2:
        raise Invalid(OWNER, field, 'ponto inválido', 'Use [x, z] em metros')
    return value


def _stroke_window(gesture, grid, nx, nz):
    """Samples globais da janela do traçado: raio mais uma amostra de halo, recortados à grade."""
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    radius = float(gesture['radius'])
    xs = [float(p[0]) for p in gesture['path']]
    zs = [float(p[1]) for p in gesture['path']]
    i0 = max(0, floor((min(xs) - radius - ox) / spacing) - 1)
    i1 = min(nx, ceil((max(xs) + radius - ox) / spacing) + 1)
    j0 = max(0, floor((min(zs) - radius - oz) / spacing) - 1)
    j1 = min(nz, ceil((max(zs) + radius - oz) / spacing) + 1)
    if i1 - i0 < 1 or j1 - j0 < 1:
        raise Invalid(OWNER, 'path', 'gesto fora da grade', 'Use um traçado sobre o terreno')
    return i0, j0, i1, j1


def _local_grid(grid, i0, j0, i1, j1):
    """Grade de uma janela: mesma escala, origem deslocada para a primeira amostra da janela."""
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    return {
        'origin': [ox + i0 * spacing, oz + j0 * spacing],
        'size': [(i1 - i0) * spacing, (j1 - j0) * spacing],
        'spacing': grid['spacing'],
        'region': grid['region'],
    }


def _sample(world, x, z):
    """Superfície em (x, z) sobre a composição da fonte; None fora da grade."""
    grid = world['grid']
    found = terrain_grid.locate(grid, x, z)
    if found is None:
        return None
    ci, cj, u, v = found
    raw = terrain.imported(world)
    heights = terrain.compose(world, bounds=(ci, cj, ci + 1, cj + 1), imported=raw)
    surface = terrain_grid.interpolate(heights, u, v, float(grid['spacing']), world['material'])
    if 'surface' not in world:
        return surface
    corners = terrain_weights.weights(world, (ci, cj, ci + 1, cj + 1), imported=raw).astype(np.float64)
    return _painted(world, surface, corners, u, v)


def _painted(world, surface, corners, u, v):
    """Pesos pintados da célula; `corners` é 2x2 com [j - cj, i - ci, canal]: A=(ci,cj), B=(ci+1,cj), C=(ci,cj+1), D=(ci+1,cj+1)."""
    a, b = corners[0, 0], corners[0, 1]
    c, d = corners[1, 0], corners[1, 1]
    if u + v <= 1:
        vec = (1. - u - v) * a + v * c + u * b
    else:
        vec = (u + v - 1.) * d + (1. - v) * b + (1. - u) * c
    info = terrain_weights.contact(world['surface'], vec)
    return PaintedSurface(surface.height, surface.normal, surface.slope, **info)


def sample(world, x, z):
    """Superfície pública em (x, z); None fora da grade."""
    return _sample(world, x, z)


def sample_many(world, points, *, paint=False):
    """Superfície em cada (x, z) de `points`; None fora da grade. Uma composição por bloco de células; com `paint` e superfície, pesos saem de uma leitura por bloco."""
    grid = world['grid']
    spacing = float(grid['spacing'])
    out, cells = {}, []
    for x, z in points:
        found = terrain_grid.locate(grid, x, z)
        if found is None:
            out[x, z] = None
            continue
        ci, cj, u, v = found
        cells.append(((x, z), u, v, ci, cj))
    if not cells:
        return out
    painted = paint and 'surface' in world
    raw = terrain.imported(world)
    for group in _blocks(cells):
        i0 = min(c[3] for c in group)
        j0 = min(c[4] for c in group)
        window = (i0, j0, max(c[3] for c in group) + 1, max(c[4] for c in group) + 1)
        heights = terrain.compose(world, bounds=window, imported=raw)
        corners = terrain_weights.weights(world, window, imported=raw).astype(np.float64) if painted else None
        for key, u, v, ci, cj in group:
            i, j = ci - i0, cj - j0
            surface = terrain_grid.interpolate(heights[j:j+2, i:i+2], u, v, spacing, world['material'])
            out[key] = _painted(world, surface, corners[j:j+2, i:i+2], u, v) if painted else surface
    return out


def _blocks(cells):
    """Grupos de células; um só quando a janela total tem até 1048576 vértices, senão blocos de 1023 células por lado."""
    i0 = min(c[3] for c in cells)
    j0 = min(c[4] for c in cells)
    i1 = max(c[3] for c in cells) + 1
    j1 = max(c[4] for c in cells) + 1
    if (i1-i0+1)*(j1-j0+1) <= 1048576:
        return [cells]
    groups = {}
    for c in cells:
        groups.setdefault((c[3]//1023, c[4]//1023), []).append(c)
    return list(groups.values())


def _body(doc, x, z, ground):
    """Corpo do jogador em pé sobre o chão: nenhum sólido de construção pode cruzá-lo."""
    if not doc.buildings:
        return
    top = ground + BODY_HEIGHT
    body = polygons.rect(x - BODY_HALF, z - BODY_HALF, x + BODY_HALF, z + BODY_HALF)
    for building in doc.buildings.values():
        for identifier, (_, (y0, y1), _), plant, _ in district._volumes(building):
            if y0 < top and ground < y1 and polygons.overlaps(body, plant):
                raise Invalid(OWNER, 'spawn', f'spawn dentro do sólido {identifier}', 'Afaste o spawn da construção')


def _window_rect(grid, bounds):
    """Retângulo do mundo coberto pelas amostras (i0, j0, i1, j1), com a célula seguinte para não ficar degenerado."""
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    nx, nz = terrain_grid.validate_grid(grid)
    i0, j0, i1, j1 = bounds
    return (ox + i0 * spacing, oz + j0 * spacing,
            ox + min(i1 + 1, nx) * spacing, oz + min(j1 + 1, nz) * spacing)


def _buildings(doc, rect):
    """IDs das construções, ruas e terrenos cuja área toca o retângulo de edição."""
    if not doc.buildings:
        return []
    outdoors = doc.outdoors
    window = polygons.rect(*rect)
    hits = set()
    for identifier, lot in outdoors.lots.items():
        if polygons.overlaps(window, polygons.rect(*lot)):
            hits.add(identifier)
    for identifier, plot in outdoors.plots.items():
        if polygons.overlaps(window, plot):
            hits.add(identifier)
    for identifier, quads in outdoors.plan.bands.items():
        if any(polygons.overlaps(window, quad) for quad in quads):
            hits.add(identifier)
    return sorted(hits)


def _spawn_region(grid, xz):
    """Célula de grade do spawn, como região dona para o relatório do PCG."""
    nx, nz = terrain_grid.validate_grid(grid)
    ox, oz = (float(v) for v in grid['origin'])
    spacing = float(grid['spacing'])
    i = min(max(floor((xz[0] - ox) / spacing), 0), nx - 1)
    j = min(max(floor((xz[1] - oz) / spacing), 0), nz - 1)
    return terrain_grid.affected(grid, (i, j, i, j), 0)


def _pcg_touches(item, touched):
    return tuple(item['region']) in touched or any(tuple(ref) in touched for ref in item['refs'])


def _pcg_affected(pcg, touched):
    """IDs de resultados e manuais cujo dono ou refs tocam as regiões, por grafo; o mundo não muda."""
    graphs, protected, manual = {}, [], []
    for ident, item in sorted(pcg['results'].items()):
        if _pcg_touches(item, touched):
            graphs.setdefault(item['graph'], []).append(ident)
            if ident in pcg['protected']:
                protected.append(ident)
    for ident, item in sorted(pcg['manual'].items()):
        if _pcg_touches(item, touched):
            manual.append(ident)
    return {'graphs': {graph: graphs[graph] for graph in sorted(graphs)}, 'protected': protected, 'manual': manual}


def _pcg_warnings(affected):
    """Avisos curtos: grafos a regenerar e manuais ou protegidos a revisar, com até três IDs de exemplo."""
    out = [f'regenerar grafo {graph}: {len(ids)} resultados' for graph, ids in affected['graphs'].items()]
    for label, ids in (('protegido', affected['protected']), ('manual', affected['manual'])):
        if ids:
            out.append(f'revisar {len(ids)} {label}(s), ex.: {", ".join(ids[:3])}')
    return out


_HANDLERS = {
    'profile-set': partial(_infra, ('road',), False),
    'foundation-set': partial(_infra, ('foundation',), False),
    'water-set': partial(_infra, ('river', 'lake'), False),
    'profile-remove': partial(_infra, ('road',), True),
    'foundation-remove': partial(_infra, ('foundation',), True),
    'water-remove': partial(_infra, ('river', 'lake'), True),
    'create': _create,
    'resize': _resize,
    'enable': _enable,
    'spawn': _spawn,
    'base': _base,
    'import': _import,
    'stroke': _stroke,
    'paint': _paint,
    'mask-paint': _mask_paint,
    'biome-set': _biome_set,
    'layer-set': _layer_set,
    'finish-add': _finish_add,
}
