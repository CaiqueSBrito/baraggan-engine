"""Comandos `world` e `region` do BAR CLI e leitura comum de coordenadas, dimensões e regiões.

Metros em XZ globais. `studio.spatial` guarda metadados de autoria; só `hidden` chega ao pacote, como o que fica fora
do desenho (ver `concealed`).
As consultas devolvem dicts; as mudanças devolvem {steps: [propostas de change]} e nunca gravam.
"""
from collections import Counter
import json

import terrain
import terrain_grid
from structure import Invalid, key, number, vector

OWNER = 'spatial'
FIELDS = ('regions', 'tags', 'hidden', 'constraints', 'protected')
CONSTRAINT_FIELDS = ('rect', 'slope_max', 'clearance', 'forbidden')
SLOPE_MAX = 90
# Camadas que têm malha e podem sair do desenho; luz não tem. De gameplay, só o corpo dos NPCs.
HIDEABLE = ('terrain', 'buildings', 'roads', 'water', 'vegetation', 'objects', 'gameplay')
TABLE_ONLY = frozenset(('vegetation', 'gameplay'))  # Saem pela tabela do Studio, sem refazer o pacote assado.
# Grade e solo iniciais, os mesmos do formulário de mundo do editor.
SPACING, GRID_REGION, MATERIAL = 1, 32, 'grounds_earth'
_GRID = '--origin X,Z (m); --spacing metros entre amostras; --grid-region células por lado de cada região da grade'
_RECT = '--rect X0,Z0,X1,Z1 (m), ou --at X,Z (canto mínimo) com --size LxP (m); --relative REGIÃO|ID|X,Z desloca os dois'
COMMANDS = {
    'world create': 'Criar mundo plano com camadas escultura e acabamento: --size LxP (m, múltiplo do espaçamento); '
                    f'opcionais: {_GRID}; --material ID; --spawn X,Z (m, dentro da grade); --height m; --id NOME. '
                    f'Padrões: centrado em 0,0, espaçamento {SPACING}, região {GRID_REGION}, material {MATERIAL}, '
                    'spawn no centro, altura 0',
    'world resize': f'Mudar a grade do mundo; informe ao menos um: --size LxP (m); {_GRID}. O resto se conserva, '
                    'inclusive a origem. Deixar terreno de fora exige --confirm-loss true, que recorta escultura, '
                    'pintura e máscaras de fora; spawn, infraestrutura e objetos de fora continuam impedindo. Com o mesmo '
                    'espaçamento e região e a origem movida em múltiplos de região × espaçamento, só as regiões novas '
                    'e as de borda são refeitas',
    'world spawn': 'Mudar o ponto inicial: --at X,Z (m); opcional --relative REGIÃO|ID|X,Z',
    'world enable': 'Ligar ou desligar o terreno: --enabled true|false (obrigatório)',
    'world open': 'Resumir o mundo principal do projeto ou a cena indicada por --district ARQUIVO; não troca o mundo',
    'world info': 'Detalhar grade, camadas, contagens, custos estimados, atlas e alertas do mundo',
    'world summary': 'Resumir o mundo: contagens, custos estimados e alertas',
    'region create': f'Nomear uma região retangular: --name NOME; {_RECT}. Com mundo, deve caber na grade',
    'region list': 'Listar regiões nomeadas com retângulo [xmin,zmin,xmax,zmax] e tamanho, em metros',
    'region remove': 'Remover só o nome da região, sem apagar o que está nela: --name NOME',
}
_GRID_OPTIONS = {'size', 'origin', 'spacing', 'grid_region'}
_OPTIONS = {
    'world create': _GRID_OPTIONS | {'material', 'spawn', 'height', 'id'},
    'world resize': _GRID_OPTIONS | {'confirm_loss'},
    'world spawn': {'at', 'relative'},
    'world enable': {'enabled'},
    'region create': {'name', 'rect', 'at', 'size', 'relative'},
    'region remove': {'name'},
}
# Opções da transação, tratadas por bar_cli e bar_tx.
_SHARED = {'revision', 'preview', 'batch', 'agent'}


def execute(doc, name, p):
    if name not in COMMANDS:
        raise ValueError(f'comando desconhecido: {name}')
    extra = sorted(p.keys() - _OPTIONS.get(name, set()) - _SHARED)
    if extra:
        raise ValueError(f'{name}: opções desconhecidas: {", ".join("--" + item.replace("_", "-") for item in extra)}')
    return _HANDLERS[name](doc, p)


# Metadados

def spatial(doc):
    """Metadados espaciais da cena; mapa vazio quando ela não tem nenhum. Não altere o retorno."""
    return doc.data.get('studio', {}).get('spatial', {})


def concealed(studio_data):
    """Camadas ocultas que o preparo deixa fora do desenho; colisão e jogo não mudam."""
    flags = studio_data.get(OWNER, {}).get('hidden', {})
    return frozenset(layer for layer in HIDEABLE if flags.get(layer))


def validate(data):
    """Confere `studio.spatial` inteiro sem alterá-lo. IDs não precisam existir: a cena pode mudar depois."""
    _fields(data, FIELDS, OWNER)
    for name, value in _map(data, 'regions').items():
        _bounds(value, f'regions.{key(name, OWNER, "regions")}')
    for ident, tags in _map(data, 'tags').items():
        _ident(ident, 'tags')
        if not isinstance(tags, list) or any(not isinstance(tag, str) or not tag or tag != tag.strip() for tag in tags):
            raise Invalid(OWNER, f'tags.{ident}', 'lista de tags inválida',
                          'Use uma lista de textos não vazios, sem espaços nas pontas')
        if len(set(tags)) != len(tags):
            raise Invalid(OWNER, f'tags.{ident}', 'tag repetida', 'Informe cada tag uma vez')
    for section in ('hidden', 'protected'):
        for ident, flag in _map(data, section).items():
            _ident(ident, section)
            _flag(flag, f'{section}.{ident}')
    for name, rule in _map(data, 'constraints').items():
        _constraint(f'constraints.{key(name, OWNER, "constraints")}', rule)


def _constraint(field, rule):
    _fields(rule, CONSTRAINT_FIELDS, field)
    if 'rect' not in rule or len(rule) == 1:
        raise Invalid(OWNER, field, 'restrição incompleta', 'Informe rect e ao menos um de slope_max, clearance ou forbidden')
    _bounds(rule['rect'], f'{field}.rect')
    if 'slope_max' in rule and not 0 <= number(rule['slope_max'], OWNER, f'{field}.slope_max') <= SLOPE_MAX:
        raise Invalid(OWNER, f'{field}.slope_max', 'declive fora do intervalo', f'Use de 0 a {SLOPE_MAX} graus')
    if 'clearance' in rule and number(rule['clearance'], OWNER, f'{field}.clearance') < 0:
        raise Invalid(OWNER, f'{field}.clearance', 'afastamento negativo', 'Use zero ou mais metros')
    if 'forbidden' in rule:
        _flag(rule['forbidden'], f'{field}.forbidden')


def _fields(value, allowed, field):
    if not isinstance(value, dict):
        raise Invalid(OWNER, field, 'objeto inválido', f'Use um mapa com {", ".join(allowed)}')
    unknown = sorted(str(name) for name in value if name not in allowed)
    if unknown:
        raise Invalid(OWNER, field, f'campos desconhecidos: {", ".join(unknown)}', f'Use apenas {", ".join(allowed)}')


def _map(data, section):
    value = data.get(section, {})
    if not isinstance(value, dict):
        raise Invalid(OWNER, section, 'mapa inválido', 'Use um objeto por nome ou ID')
    return value


def _ident(value, field):
    # Ao contrário de `key`, aceita barras: os IDs da cena são caminhos como A/room/sala.
    if not isinstance(value, str) or not value or value != value.strip():
        raise Invalid(OWNER, field, 'ID inválido', 'Use um texto não vazio, sem espaços nas pontas')


def _flag(value, field):
    if type(value) is not bool:
        raise Invalid(OWNER, field, 'valor não é booleano', 'Use true ou false')


def _bounds(value, field):
    x0, z0, x1, z1 = vector(value, OWNER, field, 4)
    if x0 >= x1 or z0 >= z1:
        raise Invalid(OWNER, field, 'retângulo vazio ou invertido', 'Use [xmin, zmin, xmax, zmax] em metros')
    return [x0, z0, x1, z1]


# Leitura de opções

def rect(doc, p):
    """Retângulo [xmin, zmin, xmax, zmax] global de `region` ou `rect`; sem os dois, a grade do mundo."""
    if 'region' in p and 'rect' in p:
        raise ValueError('informe --region ou --rect, não os dois')
    if 'region' in p:
        name = _text(p['region'], 'region')
        found = spatial(doc).get('regions', {}).get(name)
        if found is None:
            raise ValueError(f'região não encontrada: {name}; consulte ./bar region list')
        return list(found)
    if 'rect' in p:
        x0, z0, x1, z1 = _numbers(p['rect'], 4, 'rect', 'X0,Z0,X1,Z1')
        dx, dz = _origin(doc, p)
        return _bounds([x0 + dx, z0 + dz, x1 + dx, z1 + dz], 'rect')
    if doc.world is None:
        raise ValueError('informe --region ou --rect: a cena não tem mundo para limitar a consulta')
    return _extent(doc.world['grid'])


def point(doc, p):
    """Ponto [x, z] global de `at`, somado à referência de `relative` quando houver."""
    if 'at' not in p:
        raise ValueError('informe --at X,Z')
    x, z = _numbers(p['at'], 2, 'at', 'X,Z')
    dx, dz = _origin(doc, p)
    return [x + dx, z + dz]


def size(p):
    """Dimensões [largura em X, profundidade em Z] positivas de `size`, escrito LxP ou [L, P]."""
    if 'size' not in p:
        raise ValueError('informe --size LxP')
    value = p['size']
    if isinstance(value, str):
        value = value.lower().replace('x', ',')
    width, depth = _numbers(value, 2, 'size', 'LxP')
    if width <= 0 or depth <= 0:
        raise ValueError('--size deve ter largura e profundidade maiores que zero')
    return [width, depth]


def _origin(doc, p):
    """Referência XZ de `relative`: canto mínimo da região, posição do ID ou o próprio par, nesta ordem."""
    if 'relative' not in p:
        return 0, 0
    value = p['relative']
    if not isinstance(value, (list, tuple)):
        name = _text(value, 'relative')
        region = spatial(doc).get('regions', {}).get(name)
        if region is not None:
            return region[0], region[1]
        import bar_cmd_query  # Local: a consulta usa este módulo para ler regiões e pontos.
        for item in bar_cmd_query.objects(doc):
            if item['id'] == name:
                return item['position'][0], item['position'][2]
        if ',' not in name:
            raise ValueError(f'referência não encontrada: {name}; use uma região, um ID da cena ou X,Z')
    return _numbers(value, 2, 'relative', 'X,Z')


def _numbers(value, count, field, form):
    option = '--' + field.replace('_', '-')
    if isinstance(value, str):
        try:
            value = json.loads(f'[{value}]')
        except ValueError:
            raise ValueError(f'{option} inválido: use {form}') from None
    return vector(value, OWNER, option, count)


def _text(value, field):
    # O terminal lê nomes só com dígitos como número.
    if type(value) is int:
        value = str(value)
    if not isinstance(value, str) or not value:
        raise ValueError(f'--{field} deve ser um texto não vazio')
    return value


def _extent(grid):
    (x, z), (width, depth) = grid['origin'], grid['size']
    return [x, z, x + width, z + depth]


def _inside(inner, outer):
    return inner[0] >= outer[0] and inner[1] >= outer[1] and inner[2] <= outer[2] and inner[3] <= outer[3]


# Mundo

def _district(doc):
    if not doc.neighborhood:
        raise ValueError('planta isolada não tem mundo; use --district com um arquivo de bairro')


def _world(doc):
    _district(doc)
    if doc.world is None:
        raise ValueError('a cena não tem mundo; use ./bar world create --size LxP')
    return doc.world


def creation_grid(p):
    """Normaliza a grade inicial sem criar nem validar um mundo."""
    width, depth = size(p)
    x, z = _numbers(p.get('origin', [-width / 2, -depth / 2]), 2, 'origin', 'X,Z')
    return dict(origin=[x, z], size=[width, depth], spacing=p.get('spacing', SPACING),
                region=p.get('grid_region', GRID_REGION))


def _create(doc, p):
    _district(doc)
    grid = creation_grid(p)
    x, z = grid['origin']
    width, depth = grid['size']
    spawn = _numbers(p.get('spawn', [x + width / 2, z + depth / 2]), 2, 'spawn', 'X,Z')
    layers = [dict(id=ident, stage=stage, enabled=True, delta={})
              for ident, stage in (('escultura', 'sculpt'), ('acabamento', 'finish'))]
    world = dict(format=terrain.FORMAT, id=_text(p.get('id', 'mundo'), 'id'), enabled=True, grid=grid,
                 material=_text(p.get('material', MATERIAL), 'material'), spawn=list(spawn),
                 base=dict(kind='flat', height=p.get('height', 0)), layers=layers)
    return dict(steps=[dict(world=dict(op='create', world=world))])


def _resize(doc, p):
    old = _world(doc)['grid']
    if not p.keys() & _GRID_OPTIONS:
        raise ValueError('informe --size, --origin, --spacing ou --grid-region')
    grid = dict(old)
    if 'size' in p:
        grid['size'] = size(p)
    if 'origin' in p:
        grid['origin'] = list(_numbers(p['origin'], 2, 'origin', 'X,Z'))
    if 'spacing' in p:
        grid['spacing'] = p['spacing']
    if 'grid_region' in p:
        grid['region'] = p['grid_region']
    terrain_grid.validate_grid(grid)
    if grid == old:
        raise ValueError('a grade já tem essas medidas')
    confirm = p.get('confirm_loss', False)
    if type(confirm) is not bool:
        raise ValueError('--confirm-loss deve ser true ou false')
    if not confirm and not _inside(_extent(old), _extent(grid)):
        raise ValueError(f'a nova grade {_extent(grid)} deixa de fora parte da atual {_extent(old)}; '
                         'use --confirm-loss true para aceitar a perda')
    operation = dict(op='resize', grid=grid)
    if confirm:
        operation['confirm_loss'] = True
    return dict(steps=[dict(world=operation)])


def _spawn(doc, p):
    _world(doc)
    spawn = point(doc, p)
    return dict(spawn=spawn, steps=[dict(world=dict(op='spawn', xz=spawn))])


def _enable(doc, p):
    _world(doc)
    if 'enabled' not in p:
        raise ValueError('informe --enabled true ou false')
    enabled = p['enabled']
    return dict(enabled=enabled, steps=[dict(world=dict(op='enable', enabled=enabled))])


def _open(doc, p):
    # Cada comando recebe a cena por argumento; não há cena ativa guardada entre chamadas.
    return _summary(doc, p) | dict(arguments=['--district', str(doc.path)])


def _summary(doc, p):
    _district(doc)
    import studio  # Local: o studio valida os metadados por este módulo.
    world = doc.world
    result = dict(source=str(doc.path), revision=studio.revision(doc), exists=world is not None, counts=_counts(doc))
    if world is not None:
        grid = world['grid']
        result.update(id=world['id'], enabled=world['enabled'], rect=_extent(grid), size=list(grid['size']),
                      cost=dict(terrain_grid.estimate(grid), estimated=True))
    return result | dict(warnings=_warnings(doc))


def _info(doc, p):
    world = _world(doc)
    result = _summary(doc, p)
    base = {name: value for name, value in world['base'].items() if name != 'bytes'}
    layers = [dict(id=layer['id'], stage=layer['stage'], enabled=layer['enabled'], edited=len(layer['delta']),
                   painted=len(layer.get('paint', {})), masked=len(layer.get('mask', {}))) for layer in world['layers']]
    result.update(grid=world['grid'], material=world['material'], spawn=world['spawn'], base=base, layers=layers,
                  palette=[entry['id'] for entry in world.get('surface', {}).get('palette', ())])
    import neighborhood
    import studio
    import terrain_ops
    warnings = result['warnings']
    try:
        terrain_ops.check(doc)
    except ValueError as error:
        warnings.append(str(error))
    try:
        data = studio.contents(doc.data)
        result['atlas'] = (neighborhood.terrain_budget(doc, data, world) if 'surface' in world or 'pcg' in world
                           else neighborhood.terrain_capacity(doc, data))
    except ValueError as error:
        result['atlas'] = None
        warnings.append(str(error))
    return result


def _counts(doc):
    world, data = doc.world or {}, spatial(doc)
    kinds = Counter(building.entities[root].components['classification'] for root, building in doc.buildings.items())
    pcg = world.get('pcg', {})
    return dict(
        buildings=dict(sorted(kinds.items())),
        layers=len(world.get('layers', ())),
        infrastructure=dict(sorted(Counter(item['kind'] for item in world.get('infrastructure', {}).values()).items())),
        pcg={name: len(pcg.get(name, ())) for name in ('graphs', 'results', 'manual', 'protected')},
        spatial={name: len(data.get(name, ())) for name in FIELDS},
    )


def _warnings(doc):
    world = doc.world
    if world is None:
        return ['a cena não tem mundo; use ./bar world create --size LxP']
    result = []
    if not world['enabled']:
        result.append('mundo desligado: o relevo não aparece no jogo nem aceita pincel')
    result += [f'camada desligada: {layer["id"]}' for layer in world['layers'] if not layer['enabled']]
    limits = _extent(world['grid'])
    result += [f'região fora da grade: {name}' for name, value in spatial(doc).get('regions', {}).items()
               if not _inside(value, limits)]
    return result


# Regiões

def _region_create(doc, p):
    name = key(_text(p.get('name'), 'name'), OWNER, 'name')
    if name in spatial(doc).get('regions', {}):
        raise ValueError(f'região já existe: {name}; escolha outro nome ou remova-a antes')
    if 'rect' in p:
        if 'at' in p or 'size' in p:
            raise ValueError('informe --rect, ou --at com --size, não os dois')
        area = rect(doc, p)
    else:
        x, z = point(doc, p)
        width, depth = size(p)
        area = _bounds([x, z, x + width, z + depth], 'rect')
    if doc.world is not None and not _inside(area, limits := _extent(doc.world['grid'])):
        raise ValueError(f'região {area} fora da grade {limits}; ajuste o retângulo ou use ./bar world resize')
    return dict(region=dict(name=name, rect=area), steps=[_region_patch(name, area)])


def _region_list(doc, p):
    return dict(regions=[dict(name=name, rect=[x0, z0, x1, z1], size=[x1 - x0, z1 - z0])
                         for name, (x0, z0, x1, z1) in sorted(spatial(doc).get('regions', {}).items())])


def _region_remove(doc, p):
    name = _text(p.get('name'), 'name')
    if name not in spatial(doc).get('regions', {}):
        raise ValueError(f'região não encontrada: {name}; consulte ./bar region list')
    return dict(steps=[_region_patch(name, None)])


def _region_patch(name, value):
    return dict(studio=dict(spatial=dict(regions={name: value})))


_HANDLERS = {
    'world create': _create,
    'world resize': _resize,
    'world spawn': _spawn,
    'world enable': _enable,
    'world open': _open,
    'world info': _info,
    'world summary': _summary,
    'region create': _region_create,
    'region list': _region_list,
    'region remove': _region_remove,
}
