"""Operações do PCG sobre world.pcg: grafos, regeneração com diferenças, proteção, exclusão e conversão para manual.

Cada operação devolve o candidato do mundo e o relatório; nada é gravado aqui. Os IDs são estáveis: a regeneração
recria só o que pertence aos grafos alterados e a seus dependentes, e exclusões guardam tombstones para não voltar.
Protegidos não se movem nem somem, mesmo que o grafo deixe de sorteá-los. `reconcile` ajusta só os objetos
atingidos quando outra edição muda a ocupação ou o relevo.
"""
import copy
from math import isfinite

import pcg_schema
import pcg_space
import polygons
from structure import Invalid

OWNER = 'pcg'
_RAISED = 1e-3  # Mudança de altura do solo, em metros, que reassenta um objeto.
_GROUND = ('altitude', 'slope', 'material')  # Filtros do grafo que dependem só do solo sob o ponto.
SAMPLE = 64  # Quantidade máxima de IDs por categoria no relatório.
_REGROW_MARGIN = 16.  # Folga, em metros, da avaliação em volta do solo alterado, para a disputa de espaço na borda.
_OBJECT_FIELDS = ('resource', 'position', 'yaw', 'scale', 'solid', 'normal')

SPECS = {
    'graph-set': dict(required=('id', 'graph'), optional=()),
    'graph-remove': dict(required=('id',), optional=()),
    'regenerate': dict(required=('id',), optional=()),
    'protect': dict(required=('id', 'enabled'), optional=()),
    'exclude': dict(required=('id',), optional=()),
    'bake': dict(required=('ids',), optional=()),
    'object-set': dict(required=('id', 'item'), optional=()),
}


def _id(fields, key):
    """Identificador textual do campo; rejeita o resto antes de indexar o estado."""
    value = fields[key]
    if not isinstance(value, str):
        raise Invalid(OWNER, key, 'ID inválido', 'Use um texto')
    return value


def _finite(value):
    return type(value) in (int, float) and isfinite(value)


def _called(graphs):
    """Nomes de grafos chamados por algum subgrafo, em qualquer nó de `graphs`."""
    return {node['args'].get('graph') for graph in graphs.values() for node in graph['nodes'].values()
            if node['kind'] == 'subgraph'}


def propose(name, doc, world, fields):
    """Candidato, regiões tocadas e resumo de uma operação PCG; o mundo de entrada não muda."""
    if world is None:
        raise Invalid(OWNER, 'world', 'mundo inexistente', 'Crie o mundo antes de operar o PCG')
    old = _state(world)
    state = copy.deepcopy(old)
    targets, dropped = _HANDLERS[name](doc, world, state, fields)
    pcg_schema.validate_graphs(world, state['graphs'])
    called_before, called_after = _called(old['graphs']), _called(state['graphs'])
    # Grafo que passou a ser chamado, ou deixou de ser, muda de papel: volta a ser raiz só se deixou de ser chamado.
    targets = {*targets, *(g for g in called_before ^ called_after if g in state['graphs'])}
    closure = _dependents(state['graphs'], targets)
    order = [graph for graph in closure if graph not in called_after]
    stale = set(closure) | dropped
    kept = {ident: item for ident, item in state['results'].items() if item['graph'] not in stale}
    # Protegido em grafo afetado fica como está: ocupa o lugar na geração, sorteado ou não pelo grafo novo.
    held = {i: state['results'][i] for i in state['protected'] if i in state['results'] and state['results'][i]['graph'] in stale}
    lost = sorted(i for i, item in held.items() if not _has_origin(state['graphs'], item))
    if lost:
        raise Invalid(OWNER, 'protected', f'protegido perderia origem: {lost[0]}',
                      'Desproteja antes de remover o grafo ou o nó que o gerou')
    generated, reports = _generate(doc, world, state, {**kept, **held}, order)
    state['results'] = dict(sorted({**kept, **generated, **held}.items()))
    state['protected'] = sorted(i for i in state['protected'] if i in state['results'])
    if state == old:
        raise Invalid(OWNER, 'op', 'operação não altera o pcg', 'Escolha outro valor ou outra operação')
    if not state['graphs'] and not state['manual'] and not state['excluded']:
        candidate = {k: v for k, v in world.items() if k != 'pcg'}
    else:
        candidate = {**world, 'pcg': state}
    pcg_schema.validate(candidate)
    added, removed, changed, kept_count = _diff(old['results'], state['results'])
    # A ocupação também vem dos manuais: conversão e exclusão mudam regiões mesmo sem mudar resultados.
    old_view, new_view = {**old['results'], **old['manual']}, {**state['results'], **state['manual']}
    view_added, view_removed, view_changed, _ = _diff(old_view, new_view)
    regions = _regions([old['results'][i] for i in removed + changed]
                       + [state['results'][i] for i in added + changed]
                       + [old_view[i] for i in view_removed + view_changed]
                       + [new_view[i] for i in view_added + view_changed])
    summary = {
        'op': name,
        'graphs': {graph: len(state['graphs'][graph]['nodes']) for graph in order},
        'reports': reports,
        'counts': {'added': len(added), 'removed': len(removed), 'changed': len(changed), 'kept': kept_count},
        'ids': {'added': added[:SAMPLE], 'removed': removed[:SAMPLE], 'changed': changed[:SAMPLE]},
    }
    return candidate, None, regions, [], summary


def _state(world):
    """Estado do PCG do mundo; ausente, começa vazio no formato inicial do contrato."""
    pcg = world.get('pcg')
    if pcg is None:
        return {'format': pcg_schema.FORMAT, 'graphs': {}, 'results': {}, 'protected': [], 'excluded': [], 'manual': {}}
    return pcg


def _graph_set(doc, world, state, fields):
    name, graph = _id(fields, 'id'), fields['graph']
    if not isinstance(graph, dict):
        raise Invalid(OWNER, 'graph', 'grafo inválido', 'Use um dict do grafo')
    state['graphs'][name] = graph
    return {name}, set()


def _graph_remove(doc, world, state, fields):
    name = _id(fields, 'id')
    if name not in state['graphs']:
        raise Invalid(OWNER, 'id', f'grafo inexistente: {name}', 'Escolha um grafo existente')
    del state['graphs'][name]
    return set(), {name}


def _regenerate(doc, world, state, fields):
    name = _id(fields, 'id')
    if name not in state['graphs']:
        raise Invalid(OWNER, 'id', f'grafo inexistente: {name}', 'Escolha um grafo existente')
    return {name}, set()


def _protect(doc, world, state, fields):
    ident, enabled = _id(fields, 'id'), fields['enabled']
    if type(enabled) is not bool:
        raise Invalid(OWNER, 'enabled', 'valor não é booleano', 'Use true ou false')
    if ident not in state['results']:
        raise Invalid(OWNER, 'id', f'protect sem resultado: {ident}', 'Escolha um ID de resultado')
    protected = set(state['protected'])
    if enabled == (ident in protected):
        raise Invalid(OWNER, 'enabled', 'proteção já está nesse estado', 'Escolha outro valor')
    if enabled:
        protected.add(ident)
    else:
        protected.discard(ident)
    state['protected'] = sorted(protected)
    return set(), set()


def _exclude(doc, world, state, fields):
    ident = _id(fields, 'id')
    if ident in state['results']:
        if ident in state['protected']:
            raise Invalid(OWNER, 'protected', f'protegido não pode ser excluído: {ident}', 'Desproteja antes de excluir')
        del state['results'][ident]
    elif ident in state['manual']:
        del state['manual'][ident]
    else:
        raise Invalid(OWNER, 'id', f'exclude sem item: {ident}', 'Escolha um ID de resultado ou manual')
    state['excluded'] = sorted({*state['excluded'], ident})
    return set(), set()


def _bake(doc, world, state, fields):
    ids = fields['ids']
    if not isinstance(ids, list) or not ids or not all(isinstance(i, str) for i in ids):
        raise Invalid(OWNER, 'ids', 'lista de IDs inválida', 'Use uma lista de textos não vazia')
    ids = sorted(set(ids))
    if len(ids) != len(fields['ids']):
        raise Invalid(OWNER, 'ids', 'IDs repetidos', 'Remova os IDs repetidos')
    for ident in ids:
        if ident not in state['results']:
            raise Invalid(OWNER, 'ids', f'bake sem resultado: {ident}', 'Escolha IDs de resultado')
        state['manual'][ident] = state['results'].pop(ident)
    state['manual'] = dict(sorted(state['manual'].items()))
    state['excluded'] = sorted({*state['excluded'], *ids})
    state['protected'] = [i for i in state['protected'] if i not in ids]
    return set(), set()


def _object_set(doc, world, state, fields):
    ident, patch = _id(fields, 'id'), fields['item']
    if ident not in state['manual']:
        raise Invalid(OWNER, 'id', f'object-set só edita manual: {ident}', 'Escolha um ID manual')
    if not isinstance(patch, dict) or not set(patch) <= set(_OBJECT_FIELDS):
        raise Invalid(OWNER, 'item', 'campo de objeto não aceito', 'Use ' + ', '.join(_OBJECT_FIELDS))
    item = {**state['manual'][ident], **patch}
    if not isinstance(item['position'], list) or len(item['position']) != 3 or not all(_finite(v) for v in item['position']):
        raise Invalid(OWNER, 'position', 'posição inválida', 'Use [x, y, z] finitos em metros')
    if not _finite(item['scale']) or item['scale'] <= 0:
        raise Invalid(OWNER, 'scale', 'escala inválida', 'Use um número finito maior que zero')
    grid = world['grid']
    x, _, z = item['position']
    ox, oz = (float(v) for v in grid['origin'])
    width, depth = (float(v) for v in grid['size'])
    if not (ox <= x <= ox + width and oz <= z <= oz + depth):
        raise Invalid(OWNER, 'position', 'posição fora da grade', 'Mova o objeto para dentro do terreno')
    radius = float(item.get('radius', 0.)) * float(item['scale'])
    # O próprio manual não bloqueia a si mesmo: o espaço é montado sem ele.
    others = {k: v for k, v in state['manual'].items() if k != ident}
    space = pcg_space.Space(doc, {**world, 'pcg': {**state, 'manual': others}})
    if not space.fits(space.shape(item)):
        raise Invalid(OWNER, 'position', 'sem espaço livre no raio do objeto', 'Mova o objeto para longe de obstáculos ou reduza a escala')
    item['region'], item['refs'] = space.regions(item, radius)
    state['manual'][ident] = item
    return set(), set()


_HANDLERS = {
    'graph-set': _graph_set,
    'graph-remove': _graph_remove,
    'regenerate': _regenerate,
    'protect': _protect,
    'exclude': _exclude,
    'bake': _bake,
    'object-set': _object_set,
}


def _dependents(graphs, targets):
    """Grafos alterados e os que os chamam, direta ou indiretamente, em ordem estável."""
    closure = set(targets)
    grown = True
    while grown:
        grown = False
        for name, graph in graphs.items():
            if name in closure:
                continue
            calls = {node['args'].get('graph') for node in graph['nodes'].values() if node['kind'] == 'subgraph'}
            if calls & closure:
                closure.add(name)
                grown = True
    return sorted(closure & graphs.keys())


def _generate(doc, world, state, kept, order):
    """Gera os grafos alterados em ordem; cada geração entra na ocupação do próximo. IDs excluídos não voltam."""
    import pcg_eval  # Local: o gerador lê o terreno por terrain_ops, que importa este módulo.
    excluded = set(state['excluded'])
    results = dict(kept)
    generated, reports = {}, {}
    for graph in order:
        staged = {**world, 'pcg': {**state, 'results': results}}
        items, reports[graph] = pcg_eval.generate(doc, staged, state['graphs'], graph)
        fresh = {ident: item for ident, item in items.items() if ident not in excluded}
        generated.update(fresh)
        results.update(fresh)
    return generated, reports


def _ground_rules(graphs, name, node):
    """(filtros de solo que o item de (grafo, nó) atravessou, se ele é alinhado ao solo).

    Segue subgrafos com os parâmetros da chamada. Um subgrafo que junta duas saídas não diz por onde o item veio:
    nesse caso não há filtro a conferir e só regenerar decide."""
    rules, aligned, seen = [], False, set()
    stack = [(name, node, graphs[name]['params'])]
    while stack:
        name, ident, params = stack.pop()
        if (name, ident) in seen:
            continue
        seen.add((name, ident))
        current = graphs[name]['nodes'][ident]
        kind = current['kind']
        if kind == 'merge':
            return [], False
        aligned = aligned or kind == 'align'
        if kind in _GROUND:
            rules.append((kind, pcg_schema.resolve(current['args'], params)))
        elif kind == 'subgraph':
            call = pcg_schema.resolve(current['args'], params)
            child = graphs[call['graph']]
            stack.append((call['graph'], child['output'], {**child['params'], **call['params']}))
        stack.extend((name, src, params) for src, dst, _ in graphs[name]['links'] if dst == ident)
    return rules, aligned


def _passes(rules, sample):
    for kind, args in rules:
        if kind == 'material':
            if sample.material not in args['ids']:
                return False
        elif not args['min'] <= (sample.height if kind == 'altitude' else sample.slope) <= args['max']:
            return False
    return True


def _has_origin(graphs, item):
    """O grafo e o nó que geraram o item ainda existem e produzem objetos?"""
    node = graphs.get(item['graph'], {}).get('nodes', {}).get(item['node'])
    return node is not None and pcg_schema.CATALOG[node['kind']]['output'] == 'objects'


def reconcile(before, after, near=None):
    """Objetos do PCG atingidos por uma mudança de geometria: (mundo ajustado, impacto) ou None.

    Só o que a edição passou a cobrir, liberar, levantar ou repintar é tocado. Gerado sob ocupação nova sai sem
    exclusão; manual ou protegido sob rua, lote ou água nova recusa a edição, e sólido sob corpo
    colocado também. Solo alterado reassenta os gerados, retira os que deixaram de passar nos filtros de altitude,
    declive e material do próprio grafo e apenas informa manuais e protegidos.

    `near`, retângulos em metros, diz que só o terreno dentro deles mudou: a ocupação é a mesma, só os objetos
    ali se conferem contra o solo e os demais ficam como estão. Ali também nascem os pontos que o solo novo passou
    a admitir, com o ID que a geração inteira lhes daria."""
    old, world = before.data.get('world'), after.data.get('world')
    if not old or not world:
        return None
    pcg = world.get('pcg')
    if not pcg or not (pcg['results'] or pcg['manual'] or pcg['graphs']):
        return None
    if near is None and _geometry(before) == _geometry(after) or near is not None and not near:
        return None  # Uma operação só do PCG cai aqui: ela mesma valida a ocupação.
    excluded, protected = set(pcg['excluded']), set(pcg['protected'])
    locked = {*protected, *pcg['manual'],
              *(ident for ident, flag in before.data.get('studio', {}).get('spatial', {}).get('protected', {}).items()
                if flag)}
    items = {**{i: item for i, item in pcg['results'].items() if i not in excluded}, **pcg['manual']}
    if near is not None:
        items = {i: item for i, item in items.items() if _within(item, near)}

    def covered(masks, poly):
        return any(polygons.overlaps(poly, p) for p in masks.near(poly))

    removed, blocked, under = [], [], []
    freed = []
    if near is None:
        was = pcg_space.Space(before, {**old, 'pcg': None})
        space = pcg_space.Space(after, {**world, 'pcg': {'graphs': pcg['graphs']}})
        ground = polygons.Masks(_added(was.fixed, space.fixed))
        bodies = polygons.Masks(_added(was.bodies, space.bodies))
        lakes = [ring for ring in space.lakes if ring not in was.lakes]
        previous = polygons.Masks([*was.fixed, *was.bodies])
        freed = [polygons.box(poly) for poly in (*_added(space.fixed, was.fixed), *_added(space.bodies, was.bodies),
                                                *(ring for ring in was.lakes if ring not in space.lakes))]
    for ident, item in items.items() if near is None else ():
        poly = space.shape(item)
        floor_ = covered(ground, poly) or any(pcg_space.in_lake(ring, poly) for ring in lakes)
        if not floor_ and not covered(bodies, poly):
            continue
        if covered(previous, poly) or any(pcg_space.in_lake(ring, poly) for ring in was.lakes):
            continue  # Já estava coberto antes desta edição.
        if ident not in locked:
            removed.append(ident)
        elif floor_ or item['solid']:
            blocked.append(ident)
        else:
            under.append(ident)
    if blocked:
        blocked.sort()
        raise Invalid(OWNER, 'occupancy',
                      f'a mudança cobriria {len(blocked)} objeto(s) manual(is) ou protegido(s): '
                      + ', '.join(blocked[:3]),
                      'Mova ou exclua o manual (pcg object, pcg exclude), desproteja o gerado (unprotect selected) '
                      'ou desvie a mudança')
    moved, off, unfit, outside = {}, [], [], []
    if any(old.get(key) != world.get(key) for key in ('base', 'layers', 'infrastructure', 'surface', 'material')):
        import terrain_ops  # Local: terrain_ops importa este módulo.
        cleared = set(removed)
        left = {ident: item for ident, item in items.items() if ident not in cleared}
        rules = {key: _ground_rules(pcg['graphs'], *key) for key in {(i['graph'], i['node']) for i in left.values()}
                 if key[0] in pcg['graphs'] and key[1] in pcg['graphs'][key[0]]['nodes']}
        paint = any(kind == 'material' for filters, _ in rules.values() for kind, _ in filters)
        points = [(item['position'][0], item['position'][2]) for item in left.values()]
        grounds = [terrain_ops.sample_many(state, points, paint=paint) for state in (old, world)]
        for (ident, item), at in zip(left.items(), points):
            was_ground, ground_now = grounds[0][at], grounds[1][at]
            if was_ground is None or ground_now is None:
                continue
            # O manual saiu do gerador: os filtros do grafo não o alcançam.
            filters, aligned = rules.get((item['graph'], item['node']), ([], False)) \
                if ident in pcg['results'] else ([], False)
            if _passes(filters, was_ground) and not _passes(filters, ground_now):
                if ident not in locked:
                    unfit.append(ident)
                    continue
                outside.append(ident)
            rise = ground_now.height-was_ground.height
            patch = {}
            if abs(rise) > _RAISED:
                if ident in locked:
                    off.append(ident)
                else:
                    x, y, z = item['position']
                    patch['position'] = [x, y+rise, z]
            if aligned and ident not in locked and list(ground_now.normal) != list(was_ground.normal):
                patch['normal'] = list(ground_now.normal)
            if patch:
                moved[ident] = {**item, **patch}
    gone = {*removed, *unfit}
    if gone or moved:
        world = {**world, 'pcg': {**pcg, 'results': {i: moved.get(i, item) for i, item in pcg['results'].items()
                                                     if i not in gone}}}
    if near is None:
        import regional_changes
        soil = regional_changes.world_rects(old, world)
    else:
        soil = near
    added, stale = {}, []
    if soil is not None and (soil or freed) and world['enabled']:
        added, stale = _grown(before, after, old, world, soil, freed, was if freed else None)
    if not (removed or unfit or moved or off or outside or under or added or stale):
        return None
    if added:
        current = world['pcg']
        used = {item['resource'] for group in (pcg['results'], pcg['manual']) for item in group.values()}
        world = {**world, 'pcg': {**current, 'results': dict(sorted({**current['results'], **added}.items()))}}
        items = {**items, **added}
        # Só um modelo que o mundo ainda não usava muda o atlas.
        if any(item['resource'] not in used for item in added.values()):
            import neighborhood
            import studio
            neighborhood.terrain_budget(after, studio.contents(after.data), world)
    if near is None and (gone or moved or added):
        pcg_schema.validate(world)
    graphs = {}
    for ident in [*gone, *moved, *added]:
        graphs[items[ident]['graph']] = graphs.get(items[ident]['graph'], 0)+1
    warnings = []
    for label, ids in (('da área agora ocupada', removed), ('que deixaram de atender o solo do grafo', unfit)):
        if ids:
            warnings.append(f'{len(ids)} objeto(s) gerado(s) retirado(s) {label}; grafos '
                            f'{", ".join(sorted({items[i]["graph"] for i in ids}))}')
    if moved:
        warnings.append(f'{len(moved)} objeto(s) gerado(s) reassentado(s) no solo novo')
    if added:
        warnings.append(f'{len(added)} objeto(s) gerado(s) no solo que passou a atender os grafos')
    warnings.extend(stale)
    for label, ids in (('manual(is) ou protegido(s) conservaram a altura sobre relevo alterado', off),
                       ('protegido(s) conservados fora dos filtros de solo do grafo', outside),
                       ('manual(is) ou protegido(s) sem corpo ficaram sob um objeto colocado', under)):
        if ids:
            warnings.append(f'{len(ids)} {label}, ex.: {", ".join(sorted(ids)[:3])}')
    groups = dict(removed=removed, unfit=unfit, reseated=moved, added=added, off_ground=off, off_rules=outside,
                  under_body=under)
    impact = {
        'counts': {name: len(ids) for name, ids in groups.items()},
        'ids': {name: sorted(ids)[:SAMPLE] for name, ids in groups.items()},
        'graphs': dict(sorted(graphs.items())),
        'regions': [list(region) for region in
                    _regions([items[i] for i in {*removed, *unfit, *moved, *added, *off, *outside, *under}])],
        'warnings': warnings,
    }
    return world, impact


def _within(item, near):
    x, _, z = item['position']
    return any(a <= x <= c and b <= z <= d for a, b, c, d in near)


def _regrows(graphs, root, window, released):
    """Em espaço liberado, mesmo um grafo sem filtros do solo pode admitir pontos novos."""
    ground, reaches = released, False
    stack, seen = [(root, graphs[root]['output'], graphs[root]['params'])], set()
    x0, z0, x1, z1 = window
    while stack and not (ground and reaches):
        name, ident, params = stack.pop()
        if (name, ident) in seen:
            continue
        seen.add((name, ident))
        node = graphs[name]['nodes'][ident]
        kind = node['kind']
        ground = ground or kind in _GROUND
        if kind in ('region', 'volume', 'path', 'spline', 'selection', 'subgraph'):
            args = pcg_schema.resolve(node['args'], params)
            if kind == 'selection':
                reaches = True
            elif kind == 'subgraph':
                child = graphs[args['graph']]
                stack.append((args['graph'], child['output'], {**child['params'], **args['params']}))
            elif kind in ('region', 'volume'):
                a, b, c, d = args['rect']
                reaches = reaches or a < x1 and x0 < c and b < z1 and z0 < d
            else:
                xs, zs = [p[0] for p in args['path']], [p[1] for p in args['path']]
                reaches = reaches or min(xs) <= x1 and x0 <= max(xs) and min(zs) <= z1 and z0 <= max(zs)
        stack.extend((name, src, params) for src, dst, _ in graphs[name]['links'] if dst == ident)
    return ground and reaches


def _grown(before, after, old, world, near, freed, previous):
    """(itens por ID que o solo passou a admitir em `near`, avisos de grafos que não puderam ser reavaliados).

    O formato não guarda as regiões geradas: a área é a que o próprio grafo declara, avaliada inteira em toda
    geração, e só perto do solo alterado. Entra o que a avaliação aceita no solo novo e recusava no anterior."""
    pcg = world['pcg']
    graphs = pcg['graphs']
    bounds = [*near, *freed]
    window = (min(r[0] for r in bounds)-_REGROW_MARGIN, min(r[1] for r in bounds)-_REGROW_MARGIN,
              max(r[2] for r in bounds)+_REGROW_MARGIN, max(r[3] for r in bounds)+_REGROW_MARGIN)
    called = _called(graphs)
    roots = [name for name in sorted(graphs) if name not in called and _regrows(graphs, name, window, bool(freed))]
    added, warnings = {}, []
    if not roots:
        return added, warnings
    import pcg_eval  # Local: o gerador lê o terreno por terrain_ops, que importa este módulo.
    taken, joints, modules = polygons.Masks(), {}, {}

    def occupy(item):
        poly, joint = pcg_space.occupancy(graphs, item, modules)
        taken.add(poly)
        joints[id(poly)] = joint

    for item in [*pcg['results'].values(), *pcg['manual'].values()]:
        occupy(item)
    for name in roots:
        try:
            staged = {**world, 'pcg': {**pcg, 'results': {**pcg['results'], **added}}}
            found, _ = pcg_eval.generate(after, staged, graphs, name, window)
            # O centro pode ficar fora da via que bloqueava a borda do objeto.
            fresh = {ident: item for ident, item in found.items()
                     if ident not in pcg['results'] and (_within(item, near) or
                         previous is not None and not previous.fits(pcg_space.occupancy(graphs, item, modules)[0]))}
            if not fresh:
                continue
            was, _ = pcg_eval.generate(before, old, graphs, name, window)
        except Invalid as error:
            warnings.append(f'grafo {name} não foi reavaliado no solo novo: {error.detail["cause"]}')
            continue
        for ident, item in fresh.items():
            if ident in was:
                continue
            poly, joint = pcg_space.occupancy(graphs, item, modules)
            if any(polygons.overlaps(poly, other)
                   and not (joint and joints[id(other)] and pcg_space.joined(joint, joints[id(other)]))
                   for other in taken.near(poly)):
                continue
            added[ident] = item
            occupy(item)
    return added, warnings


def _geometry(doc):
    """Tudo o que pode mudar ocupação ou altura do solo, fora o próprio PCG."""
    studio = doc.data.get('studio', {})
    return ({key: value for key, value in doc.data.items() if key not in ('studio', 'world')},
            {key: value for key, value in doc.data['world'].items() if key != 'pcg'},
            studio.get('instances'), studio.get('npcs'), studio.get('imports'))


def _added(old, new):
    """Polígonos de `new` que não estavam em `old`."""
    seen = {tuple(map(tuple, poly)) for poly in old}
    return [poly for poly in new if tuple(map(tuple, poly)) not in seen]


def _diff(old, new):
    """IDs adicionados, removidos, alterados e quantidade mantida, todos ordenados."""
    added = sorted(new.keys() - old.keys())
    removed = sorted(old.keys() - new.keys())
    both = sorted(old.keys() & new.keys())
    changed = [ident for ident in both if old[ident] != new[ident]]
    return added, removed, changed, len(both) - len(changed)


def _regions(items):
    """União ordenada de donos e refs dos itens informados."""
    out = set()
    for item in items:
        out.add(tuple(item['region']))
        out.update(tuple(ref) for ref in item['refs'])
    return sorted(out)
