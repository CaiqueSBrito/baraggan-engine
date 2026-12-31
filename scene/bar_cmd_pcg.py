"""Comandos `pcg` e `scatter` do BAR CLI: grafos de geração, seus resultados, dispersão com exclusões e cercas.

As consultas devolvem dicts; as mudanças devolvem {steps: [propostas de change]} com as operações de pcg_ops.SPECS
e nunca gravam. `scatter` monta um grafo comum, que o editor abre: os nomes dos nós são fixos porque o ID de cada
objeto e os sorteios saem deles. Exclusões e limites novos, portanto, não trocam o ID dos objetos que ficam.
"""
from collections import Counter
from copy import deepcopy
from itertools import pairwise
from math import hypot, inf

import bar_cmd_hydro
import bar_cmd_organize
import bar_cmd_query as query
import bar_cmd_space as space
import change
import editing
import models
import pcg_ops
import pcg_points
import pcg_schema
import studio
import terrain_ops
from structure import Invalid, number

OWNER = 'pcg'
AVOIDED = ('buildings', 'roads', 'water')  # Ocupação que pcg_space.Space sempre recusa.
COLUMN, ROW = 240, 200  # Distância entre os cartões do grafo na tela do editor.
# Um modelo de pé não acompanha a encosta; pedras sim. Escala e yaw são faixas de sorteio.
SCATTER = {
    'scatter forest': dict(spacing=6., density=.5, attempts=4, slope_max=35., scale=[.8, 1.2], yaw=[0., 360.],
                           align=False, solid=False),
    'scatter rocks': dict(spacing=8., density=.3, attempts=4, slope_max=50., scale=[.6, 1.4], yaw=[0., 360.],
                          align=True, solid=True),
    'scatter objects': dict(spacing=4., density=.5, attempts=4, slope_max=25., scale=[1., 1.], yaw=[0., 360.],
                            align=False, solid=False),
    'scatter along': dict(spacing=5., slope_max=float(space.SLOPE_MAX), scale=[1., 1.], yaw=[0., 0.],
                          align=False, solid=False),
}


def _defaults(name):
    d = SCATTER[name]
    random = f', density {d["density"]:g}, attempts {d["attempts"]}' if 'density' in d else ''
    pairs = ', '.join(f'{field} {d[field][0]:g},{d[field][1]:g}' for field in ('scale', 'yaw'))
    flags = ', '.join(f'{field} {str(d[field]).lower()}' for field in ('align', 'solid'))
    return f'Padrões: spacing {d["spacing"]:g}{random}, slope-max {d["slope_max"]:g}, {pairs}, {flags}'


_AREA = '--region NOME ou --rect X0,Z0,X1,Z1 (m, --relative REGIÃO|ID|X,Z desloca), recortados à grade; sem eles, a grade'
_COMMON = (
    '--id GRAFO (ASCII sem espaços; repetir o ID refaz o grafo); --models A.glb,B.glb ou lista JSON de caminhos e de '
    '{"resource", "weight" > 0, "radius" m, "impostor" m, "trunk" m que barra a passagem}; opcionais: --seed 0 a 4294967295 (padrão 0); '
    '--radius m reservado por modelo sem raio próprio (padrão: metade da maior largura do GLB); --spacing m mínimo; '
    f'--scale MIN,MAX ({editing.MIN_SCALE:g} a {editing.MAX_SCALE:g}); --yaw MIN,MAX (graus); --slope-max 0 a '
    f'{space.SLOPE_MAX} (graus); --clearance m até obstáculos; --align true inclina com o solo; --solid true; '
    '--exclude roads,buildings,water,REGIÃO ou lista JSON que também aceita [X0,Z0,X1,Z1] (m globais). Ruas, '
    'construções, água, acessos, objetos manuais, protegidos e de outros grafos são sempre evitados. Restrições '
    'forbidden viram exclusões; slope_max e clearance das que tocam a área valem para o grafo inteiro')
_RANDOM = (f'--density 0 a 1; --attempts 1 a {pcg_schema.MAX_ATTEMPTS} por célula; '
           f'até {pcg_points.LIMIT} candidatos por grafo')
_IDS = '--ids ID,ID ou lista JSON; sem --ids, usa a seleção do agente'
COMMANDS = {
    'pcg list': 'Listar grafos com semente, chamadas e quantidade de objetos, mais os totais do mundo',
    'pcg show': 'Detalhar um grafo e os IDs de seus objetos, ou um objeto: --id GRAFO ou ID',
    'pcg graph': 'Criar ou trocar um grafo inteiro: --id GRAFO; --graph JSON ou ARQUIVO com '
                 f'{", ".join(pcg_schema._GRAPH_FIELDS)}. Ou ajustar um nó: --id GRAFO; --node NÓ; --args JSON, só com os '
                 f'argumentos que mudam. Até {pcg_schema.MAX_NODES} nós, profundidade {pcg_schema.MAX_DEPTH}. '
                 f'Tipos: {", ".join(pcg_schema.CATALOG)}; pinos e argumentos em change catalog --section world',
    'pcg seed': 'Trocar a semente e gerar de novo: --id GRAFO; --seed inteiro de 0 a 4294967295. A semente de um '
                'subgrafo muda o que os chamadores geram por ele; protegidos ficam onde estão',
    'pcg regenerate': 'Gerar de novo um grafo e os que o chamam, sem tocar nos demais: --id GRAFO. Conserva manuais, '
                      'protegidos (mesmo que o grafo já não os sorteie) e exclusões; recusa se nada mudar',
    'pcg bake': f'Converter objetos gerados em manuais, sem que voltem a ser gerados: --id GRAFO (todos) ou {_IDS}. '
                'Conserva a proteção',
    'pcg exclude': f'Retirar objetos gerados ou manuais e impedir que voltem: {_IDS}. Recusa os protegidos',
    'pcg remove': 'Remover um grafo e seus objetos gerados: --id GRAFO. Conserva os manuais; recusa se outro grafo o '
                  'chamar ou se houver objeto protegido',
    'pcg object': 'Ajustar um objeto manual: --id ID; ao menos um de --at X,Z (m globais, com --relative REGIÃO|ID|X,Z), '
                  '--height Y (m; sem ele, --at conserva a altura sobre o solo), --yaw graus, --scale '
                  f'{editing.MIN_SCALE:g} a {editing.MAX_SCALE:g}, --normal X,Y,Z, --solid true|false, --resource GLB',
    'pcg dependencies': 'Mostrar o que um grafo chama, os que dependem dele direta ou indiretamente, os recursos, as '
                        'regiões [rx,rz] a recalcular e os grafos que as compartilham: --id GRAFO',
    **{name: f'{text}: {_AREA}; {_RANDOM}; {_COMMON}. {_defaults(name)}'
       for name, text in (('scatter forest', 'Distribuir vegetação (pincel: --path [[X,Z],...] e --brush-radius m '
                           'em vez da área; --density controla a fração dos pontos que ficam)'),
                          ('scatter rocks', 'Distribuir pedras'),
                          ('scatter objects', 'Distribuir objetos'))},
    'scatter along': 'Distribuir a intervalos iguais num traçado: --path [[X,Z],...] (m, ao menos 2 pontos, dentro da '
                     f'grade; --relative desloca); --spline true ou 2 a {bar_cmd_hydro.SEGMENTS_MAX} trechos por vão '
                     f'curva o traçado; até {pcg_points.LIMIT} pontos; {_COMMON}. {_defaults("scatter along")}',
    'scatter fence': 'Montar cerca, muro ou guarda-corpo com peças inteiras encostadas ao longo de um traçado, cada uma '
                     'na direção do seu vão: --id GRAFO; --path [[X,Z],...] (m; --relative desloca); --model GLB da '
                     'peça, com o comprimento no X local; --length m da peça. Opcionais: --width m de espessura (padrão: '
                     'menor largura do GLB); --turn graus (90 para peça com o comprimento no Z); --spline true ou 2 a '
                     f'{bar_cmd_hydro.SEGMENTS_MAX}; --exclude como em scatter; --slope-max; --clearance m até obstáculos; '
                     f'--solid false (padrão true). Restrições valem como em scatter. Cantos acima de {pcg_points.CORNER:g} graus são conservados; a sobra menor que uma peça '
                     'vira vão (devolvido em gaps). Cada peça apoia no solo pelo centro, sem inclinar (degraus); peça '
                     'sobre rua, construção, água ou outro objeto é recusada e aparece na prévia',
}
_STYLE = {'id', 'models', 'seed', 'radius', 'spacing', 'scale', 'yaw', 'slope_max', 'clearance', 'align', 'solid',
          'exclude', 'relative'}
_FILL = _STYLE | {'region', 'rect', 'density', 'attempts'}
_OPTIONS = {
    'pcg list': set(),
    'pcg show': {'id'},
    'pcg graph': {'id', 'graph', 'node', 'args'},
    'pcg seed': {'id', 'seed'},
    'pcg regenerate': {'id'},
    'pcg bake': {'id', 'ids'},
    'pcg exclude': {'ids'},
    'pcg remove': {'id'},
    'pcg object': {'id', 'at', 'relative', 'height', 'yaw', 'scale', 'normal', 'solid', 'resource'},
    'pcg dependencies': {'id'},
    'scatter forest': _FILL | {'path', 'brush_radius'},
    'scatter rocks': _FILL,
    'scatter objects': _FILL,
    'scatter along': _STYLE | {'path', 'spline'},
    'scatter fence': {'id', 'path', 'relative', 'spline', 'model', 'length', 'width', 'turn', 'slope_max', 'clearance',
                      'exclude', 'solid'},
}


def execute(doc, name, p):
    if name not in COMMANDS:
        raise ValueError(f'comando desconhecido: {name}')
    extra = sorted(p.keys() - _OPTIONS[name] - space._SHARED)
    if extra:
        raise ValueError(f'{name}: opções desconhecidas: {", ".join("--" + item.replace("_", "-") for item in extra)}')
    world = space._world(doc)
    if name in SCATTER:
        return _scatter(doc, world, p, name)
    if name == 'scatter fence':
        return _fence(doc, world, p)
    return _HANDLERS[name](doc, world, pcg_ops._state(world), p)


def _need(p, field):
    if field not in p:
        raise ValueError(f'informe --{field}')
    return p[field]


def _id(p):
    return space._text(_need(p, 'id'), 'id')


def _known(state, name):
    if name not in state['graphs']:
        raise ValueError(f'grafo não encontrado: {name}; consulte ./bar pcg list')
    return state['graphs'][name]


def _steps(*operations):
    return [dict(world=operation) for operation in operations]


# Consultas

def _calls(graph):
    return sorted(pcg_ops._called({'': graph}))


def _callers(state, name):
    return sorted(other for other, graph in state['graphs'].items() if name in _calls(graph))


def _list(doc, world, state, p):
    results, protected = state['results'], set(state['protected'])
    objects = Counter(item['graph'] for item in results.values())
    locked = Counter(results[ident]['graph'] for ident in protected)
    manual = Counter(item['graph'] for item in state['manual'].values())
    graphs = [dict(id=name, seed=graph['seed'], runtime=graph['runtime'], nodes=len(graph['nodes']),
                   objects=objects[name], protected=locked[name], manual=manual[name], calls=_calls(graph))
              for name, graph in sorted(state['graphs'].items())]
    return dict(graphs=graphs, counts={field: len(state[field])
                                       for field in ('graphs', 'results', 'protected', 'manual', 'excluded')})


def _show(doc, world, state, p):
    ident = _id(p)
    if ident in state['graphs']:
        # Os grafos aceitam qualquer chave; os objetos trazem o grafo de origem.
        return dict(id=ident, graph=state['graphs'][ident], called_by=_callers(state, ident),
                    objects=[key for key, item in state['results'].items() if item['graph'] == ident],
                    protected=[key for key in state['protected'] if state['results'][key]['graph'] == ident],
                    manual=[key for key, item in state['manual'].items() if item['graph'] == ident],
                    excluded=[key for key in state['excluded'] if key not in state['manual']
                              and pcg_schema._parts(key, world['id'])[0] == ident])
    if ident in state['manual']:
        return dict(id=ident, state='manual', object=state['manual'][ident])
    if ident in state['results']:
        return dict(id=ident, state='protected' if ident in state['protected'] else 'generated',
                    object=state['results'][ident])
    if ident in state['excluded']:
        return dict(id=ident, state='excluded')
    raise ValueError(f'grafo ou objeto não encontrado: {ident}; consulte ./bar pcg list')


def _dependencies(doc, world, state, p):
    name = _id(p)
    _known(state, name)
    graphs = state['graphs']
    uses, pending = set(), _calls(graphs[name])
    while pending:
        target = pending.pop()
        if target not in uses:
            uses.add(target)
            pending += _calls(graphs[target])
    closure = pcg_ops._dependents(graphs, {name})
    items = [item for item in state['results'].values() if item['graph'] in closure]
    regions = pcg_ops._regions(items)
    touched = set(regions)
    # A ocupação é comum: numa mesma região, o que um grafo gera limita o lugar dos outros.
    shared = {item['graph'] for item in state['results'].values() if item['graph'] not in closure
              and not touched.isdisjoint(map(tuple, (item['region'], *item['refs'])))}
    resources = {model['resource'] for graph in (graphs[key] for key in {name, *uses})
                 for node in graph['nodes'].values() if node['kind'] == 'resources'
                 for model in pcg_schema.resolve(node['args'], graph['params'])['models']}
    return dict(id=name, calls=_calls(graphs[name]), uses=sorted(uses), called_by=_callers(state, name),
                dependents=[key for key in closure if key != name], objects=len(items),
                protected=[key for key in state['protected'] if state['results'][key]['graph'] in closure],
                resources=sorted(resources), regions=[list(region) for region in regions], shares_regions=sorted(shared))


# Grafos e objetos

def _graph(doc, world, state, p):
    name = _id(p)
    if ('graph' in p) == ('node' in p) or ('node' in p) != ('args' in p):
        raise ValueError('informe --graph, ou --node com --args')
    if 'graph' in p:
        graph = change._input(p['graph']) if isinstance(p['graph'], str) else p['graph']
    else:
        graph, node, args = deepcopy(_known(state, name)), space._text(p['node'], 'node'), p['args']
        if node not in graph['nodes']:
            raise ValueError(f'nó não encontrado em {name}: {node}; consulte ./bar pcg show --id {name}')
        if not isinstance(args, dict):
            raise ValueError('--args deve ser um objeto JSON')
        graph['nodes'][node]['args'].update(args)
    return dict(steps=_steps(dict(op='graph-set', id=name, graph=graph)))


def _seed(doc, world, state, p):
    name = _id(p)
    graph = dict(_known(state, name), seed=_need(p, 'seed'))
    return dict(steps=_steps(dict(op='graph-set', id=name, graph=graph)))


def _regenerate(doc, world, state, p):
    name = _id(p)
    _known(state, name)
    return dict(steps=_steps(dict(op='regenerate', id=name)))


def _bake(doc, world, state, p):
    if 'id' in p:
        if 'ids' in p:
            raise ValueError('informe --id ou --ids, não os dois')
        name = _id(p)
        _known(state, name)
        ids = [ident for ident, item in state['results'].items() if item['graph'] == name]
        if not ids:
            raise ValueError(f'o grafo {name} não tem objetos gerados')
    else:
        ids = bar_cmd_organize._targets(doc, p)
    steps = _steps(dict(op='bake', ids=ids))
    # O PCG só protege o que gera; no objeto manual a proteção passa ao mapa espacial.
    locked = {ident: True for ident in ids if ident in state['protected']}
    if locked:
        steps.append(bar_cmd_organize._spatial('protected', locked))
    return dict(steps=steps, ids=ids)


def _exclude(doc, world, state, p):
    ids = bar_cmd_organize._targets(doc, p)
    guarded = {*state['protected'], *(key for key, flag in space.spatial(doc).get('protected', {}).items() if flag)}
    if locked := [ident for ident in ids if ident in guarded]:
        raise ValueError(f'objetos protegidos: {", ".join(locked)}; use ./bar unprotect selected antes de excluir')
    return dict(steps=_steps(*(dict(op='exclude', id=ident) for ident in ids)), ids=ids)


def _remove(doc, world, state, p):
    name = _id(p)
    _known(state, name)
    if callers := _callers(state, name):
        raise ValueError(f'o grafo {name} é chamado por {", ".join(callers)}; altere-os antes de removê-lo')
    return dict(steps=_steps(dict(op='graph-remove', id=name)))


def _object(doc, world, state, p):
    ident = _id(p)
    if ident not in state['manual']:
        if ident in state['results']:
            raise ValueError(f'objeto ainda gerado: {ident}; converta-o com ./bar pcg bake antes de ajustar')
        raise ValueError(f'objeto manual não encontrado: {ident}')
    item = {field: p[field] for field in ('yaw', 'scale', 'solid') if field in p}
    if 'resource' in p:
        item['resource'] = space._text(p['resource'], 'resource')
    if 'normal' in p:
        item['normal'] = list(space._numbers(p['normal'], 3, 'normal', 'X,Y,Z'))
    x, y, z = state['manual'][ident]['position']
    if 'at' in p:
        old, (x, z) = (x, z), space.point(doc, p)
        if 'height' not in p:
            ground = terrain_ops.sample_many(world, [old, (x, z)])
            if ground[x, z] is None:
                raise ValueError('--at fica fora da grade do terreno')
            y += ground[x, z].height - ground[old].height
    elif 'relative' in p:
        raise ValueError('--relative exige --at')
    if 'at' in p or 'height' in p:
        item['position'] = [x, number(p.get('height', y), OWNER, '--height'), z]
    if not item:
        raise ValueError('informe ao menos um campo do objeto')
    return dict(steps=_steps(dict(op='object-set', id=ident, item=item)))


# Dispersão

def _scatter(doc, world, p, name):
    defaults = SCATTER[name]
    ident, seed = _id(p), p.get('seed', 0)
    extent = space._extent(world['grid'])
    points = dict(spacing=query._number(p, 'spacing', defaults['spacing'], .01, inf, 'metros'))
    brush = None
    if name == 'scatter along':
        path = bar_cmd_hydro.spline(bar_cmd_hydro._path(doc, p, 2), bar_cmd_hydro._segments(p.get('spline', False)))
        boxes = [[min(ax, bx), min(az, bz), max(ax, bx), max(az, bz)] for (ax, az), (bx, bz) in pairwise(path)]
        source, place = ('path', 'spline', dict(path=path)), dict(path=path)
    else:
        density = query._number(p, 'density', defaults['density'], 0, 1, '(fração)')
        if 'path' in p or 'brush_radius' in p:
            if 'rect' in p or 'region' in p:
                raise ValueError('o pincel usa --path e --brush-radius em vez de --rect ou --region')
            path = bar_cmd_hydro._path(doc, p, 1)
            radius = bar_cmd_hydro._measure(p, 'brush_radius')
            xs, zs = zip(*path)
            area = query._clip([min(xs)-radius, min(zs)-radius, max(xs)+radius, max(zs)+radius], extent)
            # Um clique é um segmento de comprimento zero. A máscara desbasta a distribuição
            # pronta: mudar a densidade nunca desloca nem sorteia de novo as plantas que ficam.
            brush = (path if len(path) > 1 else path*2, radius, density)
        else:
            if 'relative' in p and 'rect' not in p:
                raise ValueError('--relative exige --rect')
            area = query._clip(space.rect(doc, p), extent)
        points.update(attempts=p.get('attempts', defaults['attempts']), density=1. if brush else density)
        boxes, source, place = [area], ('area', 'region', dict(rect=area)), dict(area=area)
    scale = _range(p, 'scale', defaults['scale'])
    if not editing.MIN_SCALE <= scale[0] <= scale[1] <= editing.MAX_SCALE:
        raise ValueError(f'--scale deve ir de MIN a MAX, entre {editing.MIN_SCALE:g} e {editing.MAX_SCALE:g}')
    chosen = _models(doc, p)
    body = max(model['radius'] for model in chosen)*scale[1]
    zones, names, slope, clearance = _limits(doc, p, defaults, boxes, body)
    zones = [query._clip(zone, extent) for zone in zones if _reaches(zone, boxes)]
    align = p.get('align', defaults['align'])
    if type(align) is not bool:
        raise ValueError('--align deve ser true ou false')
    yaw = _range(p, 'yaw', defaults['yaw'])
    vary = [('collision', 'collision', dict(radius=body+clearance if clearance else 0.), None),
            ('scale', 'scale', dict(min=scale[0], max=scale[1]), None),
            ('yaw', 'yaw', dict(min=yaw[0], max=yaw[1]), None)]
    spread = ('points', 'along' if source[1] == 'spline' else 'scatter', points)
    graph = _build(source, spread, zones, align, slope, vary, chosen, p.get('solid', defaults['solid']), seed, brush=brush)
    return dict(steps=_steps(dict(op='graph-set', id=ident, graph=graph)), graph=ident, seed=seed, **place,
                replaces=ident in pcg_ops._state(world)['graphs'], avoids=list(AVOIDED), excluded=zones,
                constraints=names, slope_max=slope, clearance=clearance)


def _fence(doc, world, p):
    ident = _id(p)
    path = bar_cmd_hydro.spline(bar_cmd_hydro._path(doc, p, 2), bar_cmd_hydro._segments(p.get('spline', False)))
    boxes = [[min(ax, bx), min(az, bz), max(ax, bx), max(az, bz)] for (ax, az), (bx, bz) in pairwise(path)]
    for field in ('model', 'length'):
        _need(p, field)
    resource = space._text(p['model'], 'model').strip()
    length = query._number(p, 'length', None, .05, pcg_schema.MAX_RADIUS, 'metros')
    width = query._number(p, 'width', None, 0, pcg_schema.MAX_RADIUS, 'metros')
    if width is None:
        _, half = _shape(doc, studio.contents(doc.data)['imports'], resource)
        width = float(2*min(half[0], half[2]))
    turn = query._number(p, 'turn', 0., -360, 360, 'graus')
    zones, names, slope, clearance = _limits(doc, p, dict(slope_max=float(space.SLOPE_MAX)), boxes, length/2)
    extent = space._extent(world['grid'])
    zones = [query._clip(zone, extent) for zone in zones if _reaches(zone, boxes)]
    pieces, gaps = pcg_points.modules(path, length, turn, ident, 'pieces')
    if not pieces:
        raise ValueError(f'o traçado não tem um trecho de {length:g} m para uma peça')
    chosen = [dict(resource=resource, weight=1, radius=width/2)]
    checks = [('collision', 'collision', dict(radius=width/2+clearance), None)] if clearance else []
    graph = _build(('path', 'path', dict(path=path)), ('pieces', 'modules', dict(length=length, turn=turn)), zones,
                   False, slope, [], chosen, p.get('solid', True), 0, checks)
    return dict(steps=_steps(dict(op='graph-set', id=ident, graph=graph)), graph=ident, path=path,
                pieces=len(pieces), length=length, width=width, gaps=gaps[:pcg_ops.SAMPLE], gap_count=len(gaps),
                replaces=ident in pcg_ops._state(world)['graphs'], avoids=list(AVOIDED), excluded=zones,
                constraints=names, slope_max=slope, clearance=clearance)


def _range(p, field, default):
    """Faixa [mínimo, máximo] de sorteio; um número só fixa o valor."""
    value = p.get(field, default)
    if type(value) in (int, float):
        value = [value, value]
    return list(space._numbers(value, 2, field, 'MIN,MAX'))


def _models(doc, p):
    value = _need(p, 'models')
    if isinstance(value, str):
        value = value.split(',')
    if not isinstance(value, list) or not value:
        raise ValueError('--models deve ser um caminho ou uma lista não vazia')
    common = query._number(p, 'radius', None, 0, pcg_schema.MAX_RADIUS, 'metros')
    imports, out = studio.contents(doc.data)['imports'], []
    for item in value:
        model = dict(item) if isinstance(item, dict) else dict(resource=item)
        model['resource'] = space._text(model.get('resource'), 'models').strip()
        model.setdefault('weight', 1)
        if 'radius' not in model:
            model['radius'] = _footprint(doc, imports, model['resource']) if common is None else common
        number(model['radius'], OWNER, 'models')
        out.append(model)
    return out


def _shape(doc, imports, resource):
    """Centro e metades do volume do GLB, em metros."""
    try:
        file = models.source(doc.path.parent, imports, resource)
        return editing._shape(str(file), file.stat().st_mtime_ns)
    except (ImportError, OSError, ValueError, KeyError) as error:
        raise Invalid(OWNER, 'models', f'{resource}: {error}', 'Confira o GLB ou informe a medida') from error


def _footprint(doc, imports, resource):
    """Metade da maior largura do GLB, em metros, mais o desvio do centro em relação à origem."""
    center, half = _shape(doc, imports, resource)
    return float(hypot(center[0], center[2]) + max(half[0], half[2]))


def _reaches(area, boxes):
    return any(query._crosses(area, box) for box in boxes)


def _limits(doc, p, defaults, boxes, body):
    """Exclusões do pedido e das restrições da cena, com o declive e o afastamento mais exigentes."""
    # O corpo inteiro fica fora da área excluída, não só o centro.
    zones = [query._grown(zone, body) for zone in _excluded(doc, p)]
    slope = query._number(p, 'slope_max', defaults['slope_max'], 0, space.SLOPE_MAX, 'graus')
    clearance = query._number(p, 'clearance', 0., 0, pcg_schema.MAX_RADIUS, 'metros')
    names = []
    for name, rule in sorted(space.spatial(doc).get('constraints', {}).items()):
        margin = rule.get('clearance', 0)
        if rule.get('forbidden'):
            zone = query._grown(rule['rect'], body+margin)
            if not _reaches(zone, boxes):
                continue
            zones.append(zone)
        elif _reaches(rule['rect'], boxes):
            slope, clearance = min(slope, rule.get('slope_max', slope)), max(clearance, margin)
        else:
            continue
        names.append(name)
    return zones, names, slope, clearance


def _excluded(doc, p):
    """Retângulos globais de --exclude; ruas, construções e água já são recusadas pela ocupação do PCG."""
    value = p.get('exclude', [])
    if isinstance(value, str):
        value = value.split(',')
    if not isinstance(value, list):
        raise ValueError('--exclude deve ser uma lista de nomes ou de retângulos [X0,Z0,X1,Z1]')
    out = []
    for item in value:
        if isinstance(item, list):
            out.append(space.rect(doc, dict(rect=item)))
        elif (name := space._text(item, 'exclude').strip()) not in AVOIDED:
            out.append(space.rect(doc, dict(region=name)))
    return out


def _build(source, spread, zones, align, slope, vary, chosen, solid, seed, checks=(), *, brush=None):
    """Grafo em cadeia: distribuição, exclusões, solo, declive, variações de `vary`, modelo, `checks` e saída."""
    nodes, links = {}, []

    def add(name, kind, column, row=0, **args):
        nodes[name] = dict(kind=kind, x=column*COLUMN, y=row*ROW, args={**pcg_schema.CATALOG[kind]['defaults'], **args})

    name, kind, args = source
    add(name, kind, 0, **args)
    origin, spread_kind, spread_args = spread
    add(origin, spread_kind, 1, **spread_args)
    links.append([name, origin, name])  # O pino tem o nome da fonte: area ou path.
    ground = ('surface', 'surface')
    chain = []
    if brush:
        path, radius, density = brush
        add('stroke', 'path', 2, 1, path=path)
        add('mask', 'mask', 3, 1, rect=args['rect'], density=density)
        chain.extend([('edge', 'distance', dict(max=radius), ('stroke', 'path')),
                      ('density', 'density', {}, ('mask', 'mask'))])
    first = 2 + len(chain)
    chain.extend((f'exclude-{i}', 'exclude', {}, (f'zone-{i}', 'area')) for i in range(len(zones)))
    chain.append(('project', 'project', {}, ground))
    if align:
        chain.append(('align', 'align', {}, ground))
    chain += [('slope', 'slope', dict(min=0., max=slope), ground), *vary,
              ('choose', 'choose', {}, ('models', 'models')), *checks,
              ('emit', 'instances', dict(solid=solid), None)]
    spare = pcg_schema.MAX_DEPTH - 2 - len(chain)
    if spare < 0:
        raise ValueError(f'{len(zones)} exclusões tocam a área; o grafo aceita até {len(zones)+spare}. '
                         'Junte retângulos ou divida a área')
    for i, zone in enumerate(zones):
        add(f'zone-{i}', 'region', first+i, 1, rect=zone)
    add('surface', 'surface', first+len(zones), 1)
    add('models', 'resources', len(chain)-len(checks), 1, models=chosen)
    previous = origin
    for column, (name, kind, args, side) in enumerate(chain, 2):
        add(name, kind, column, **args)
        links.append([previous, name, 'points'])
        if side:
            links.append([side[0], name, side[1]])
        previous = name
    return dict(format=pcg_schema.FORMAT, seed=seed, runtime=False, params={}, nodes=nodes, links=links, output=previous)


_HANDLERS = {
    'pcg list': _list,
    'pcg show': _show,
    'pcg graph': _graph,
    'pcg seed': _seed,
    'pcg regenerate': _regenerate,
    'pcg bake': _bake,
    'pcg exclude': _exclude,
    'pcg remove': _remove,
    'pcg object': _object,
    'pcg dependencies': _dependencies,
}
