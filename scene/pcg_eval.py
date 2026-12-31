"""Avaliador do grafo PCG: grafo validado vira instâncias com IDs estáveis e relatório de recusas.

`generate(doc, world, graphs, g)` valida os grafos, avalia só os ancestrais da saída de `g`, uma vez por chamada de
grafo, e devolve (itens por ID em ordem lexicográfica, relatório JSON). Nada é gravado nem as entradas são mutadas.
Caminhos de recursos não são resolvidos aqui: o recurso é entregue como está no grafo."""
from hashlib import blake2s
from itertools import islice
from json import dumps
from math import hypot, isfinite, radians, tan
from typing import NamedTuple

import pcg_points
import pcg_schema
import polygons
from pcg_space import Space, meet, reach, square, strip
from structure import Invalid

OWNER = 'pcg'
MAX_EVALS = 1024
MAX_CANDIDATES = pcg_points.LIMIT
SAMPLES = 64  # Posições guardadas no relatório, em ordem de ID.
NODE_SAMPLES = 32  # Posições de saída e recusas guardadas por nó.


class _Frame(NamedTuple):
    """Chamada de um grafo: nó corrente, semente, cadeia de subgrafos e nó da raiz que a originou."""
    graph: str
    node: str
    kind: str
    seed: int
    chain: tuple
    top: object
    depth: int

    @property
    def g(self):
        return f'{self.graph}@' + '/'.join(self.chain)

    @property
    def prefix(self):
        return '/'.join(self.chain)+'/' if self.chain else ''

    @property
    def final(self):
        return self.top or self.node


class _Run:
    def __init__(self, doc, world, graphs, root, window=None):
        self.doc, self.world, self.graphs, self.root = doc, world, graphs, root
        self.window = window
        self.orders = pcg_schema.validate_graphs(world, graphs)
        self.sources = {name: _sources(graph) for name, graph in graphs.items()}
        self.evals = 0
        self.candidates = 0
        self.stats = {}
        self.upstream = {}
        pcg = world.get('pcg') or {}
        self.stored = pcg.get('results', {})
        self.protected = set(pcg.get('protected', []))
        self.excluded = set(pcg.get('excluded', []))
        # Obstáculos: resultados não excluídos de outros grafos.
        self.kept = [item for ident, item in sorted(self.stored.items())
                     if ident not in self.excluded and item['graph'] != root]
        self.paint = self._paints()
        self._space = None
        self._held = None
        self._samples = {}

    def space(self):
        if self._space is None:
            self._space = Space(self.doc, self.world, self.kept)
        return self._space

    def held(self):
        """Protegidos da raiz. Ficam fora do espaço comum, para o candidato que os originou não colidir consigo;
        só barram, na saída, outros objetos."""
        if self._held is None:
            space = self.space()
            self._held = polygons.Masks(space.shape(item) for ident, item in sorted(self.stored.items())
                                        if ident in self.protected and item['graph'] == self.root)
        return self._held

    def prefetch(self, points):
        """Lê a superfície de cada (x, z) ainda ausente do cache, em uma passada de terrain_ops.sample_many."""
        import terrain_ops  # Local: terrain_ops importa pcg_ops, que importa este módulo.
        missing = list({(p['position'][0], p['position'][2]) for p in points} - self._samples.keys())
        if missing:
            self._samples.update(terrain_ops.sample_many(self.world, missing, paint=self.paint))

    def surface(self, x, z):
        return self._samples[(x, z)]

    def _upstream(self, name):
        """Nós de `name` que alimentam a saída, por busca a partir de output."""
        if name not in self.upstream:
            seen, stack = set(), [self.graphs[name]['output']]
            while stack:
                node_id = stack.pop()
                if node_id not in seen:
                    seen.add(node_id)
                    stack.extend(self.sources[name].get(node_id, {}).values())
            self.upstream[name] = seen
        return self.upstream[name]

    def _paints(self):
        """Há nó de material alcançado pela saída da raiz, seguindo subgrafos?"""
        stack, seen = [(self.root, self.graphs[self.root]['output'])], set()
        while stack:
            name, node_id = stack.pop()
            if (name, node_id) in seen:
                continue
            seen.add((name, node_id))
            node = self.graphs[name]['nodes'][node_id]
            if node['kind'] == 'material':
                return True
            if node['kind'] == 'subgraph':
                child = node['args']['graph']
                stack.append((child, self.graphs[child]['output']))
            stack.extend((name, src) for src in self.sources[name].get(node_id, {}).values())
        return False

    def count(self, added, f):
        self.candidates += added
        if self.candidates > MAX_CANDIDATES:
            raise Invalid(f.graph, f.node, f'candidatos acima de {MAX_CANDIDATES}',
                          'Aumente o espaçamento, reduza as áreas ou as tentativas')

    def reject(self, f, reason, position):
        stat = self._stat(f)
        stat['rejects'][reason] = stat['rejects'].get(reason, 0)+1
        if len(stat['refused']) < NODE_SAMPLES:
            stat['refused'].append({'position': list(position), 'reason': reason})

    def _stat(self, f):
        return self.stats.setdefault(f'{f.graph}/{f.node}',
                                     {'out': 0, 'rejects': {}, 'positions': [], 'refused': []})

    def run(self, name, params, seed, chain, top, depth):
        if depth > pcg_schema.MAX_DEPTH:
            raise Invalid(name, 'depth', f'subgrafos aninhados acima de {pcg_schema.MAX_DEPTH}',
                          'Reduza o aninhamento')
        graph = self.graphs[name]
        values = {}
        live = self._upstream(name)
        for n in self.orders[name]:
            if n not in live:
                continue
            self.evals += 1
            if self.evals > MAX_EVALS:
                raise Invalid(name, n, f'avaliações acima de {MAX_EVALS}', 'Reduza nós ou chamadas de subgrafos')
            node = graph['nodes'][n]
            frame = _Frame(name, n, node['kind'], seed, chain, top, depth)
            args = pcg_schema.resolve(node['args'], params)
            inputs = {pin: values[src] for pin, src in self.sources[name].get(n, {}).items()}
            try:
                values[n] = _EVAL[node['kind']](self, frame, args, inputs)
            except Invalid as e:
                d = e.detail
                raise Invalid(d['entity'], d['field'],
                              f"{d['cause']} (grafo {name}, nó {n}, seed {seed})", d['fix'], code=d['code']) from e
            out = values[n]
            kind_out = pcg_schema.CATALOG[node['kind']]['output']
            if kind_out in ('points', 'objects', 'models'):
                items = out.values() if isinstance(out, dict) else out
                stat = self._stat(frame)
                stat['out'] += len(items)
                if kind_out != 'models':
                    room = NODE_SAMPLES - len(stat['positions'])
                    if room > 0:
                        stat['positions'].extend(list(p['position']) for p in islice(items, room))
        return values[graph['output']]


def generate(doc, world, graphs, g, window=None):
    """Itens de `g` por ID e relatório JSON da avaliação; erros são Invalid(grafo, nó, razão, correção).

    `window` (x0, z0, x1, z1) limita a distribuição por área; caminhos e seleções saem inteiros."""
    if g not in graphs:
        raise Invalid(OWNER, 'graph', f'grafo {g} inexistente', 'Escolha um grafo do mundo')
    run = _Run(doc, world, graphs, g, window)
    seed = graphs[g]['seed']
    objects = run.run(g, graphs[g]['params'], seed, (), None, 0)
    items = {}
    for obj in objects:
        ident = pcg_schema.identifier(world['id'], g, obj['node'], obj['slot'])
        if ident in items:
            raise Invalid(OWNER, 'results', f'ID duplicado: {ident}', 'Use slots distintos ou remova a duplicidade')
        items[ident] = {'graph': g, 'node': obj['node'], 'resource': obj['resource'],
                        'position': list(obj['position']), 'yaw': obj['yaw'], 'scale': obj['scale'], 'radius': obj['radius'],
                        'solid': obj['solid'], 'normal': list(obj['normal']),
                        'region': list(obj['region']), 'refs': [list(ref) for ref in obj['refs']], **_trunk(obj)}
    ordered = dict(sorted(items.items()))
    regions = sorted({tuple(item['region']) for item in ordered.values()})
    report = {
        'graph': g,
        'seed': seed,
        'version': pcg_schema.FORMAT,
        'accepted': len(ordered),
        'regions': [list(region) for region in regions],
        'positions': [{'id': ident, 'position': item['position']} for ident, item in list(ordered.items())[:SAMPLES]],
        'nodes': {name: {'in': stat['out']+sum(stat['rejects'].values()), 'out': stat['out'],
                         'rejects': dict(sorted(stat['rejects'].items())),
                         'positions': stat['positions'], 'refused': stat['refused']}
                  for name, stat in sorted(run.stats.items())},
    }
    return ordered, report


def _sources(graph):
    out = {}
    for src, dst, pin in graph['links']:
        out.setdefault(dst, {})[pin] = src
    return out


def _child_seed(parent, child):
    digest = blake2s(dumps([parent, child], separators=(',', ':')).encode(), digest_size=4).digest()
    return int.from_bytes(digest, 'little')


def _filter(run, f, points, fn):
    out = []
    for p in points:
        q, why = fn(p)
        if why is None:
            out.append(q)
        else:
            run.reject(f, why, p['position'])
    return out


def _seg_dist(x, z, a, b):
    ax, az = a
    bx, bz = b
    dx, dz = bx-ax, bz-az
    length2 = dx*dx+dz*dz
    t = 0. if length2 == 0 else min(1., max(0., ((x-ax)*dx+(z-az)*dz)/length2))
    return hypot(ax+dx*t-x, az+dz*t-z)


def _area(run, f, args, inputs):
    return list(args['rect'])


def _path(run, f, args, inputs):
    return [(float(x), float(z)) for x, z in args['path']]


def _mask(run, f, args, inputs):
    return {'rect': list(args['rect']), 'density': args['density']}


def _surface(run, f, args, inputs):
    return 'surface'


def _selection(run, f, args, inputs):
    out = []
    for ident in args['ids']:
        building = run.doc.buildings.get(ident)
        if building is None:
            raise Invalid(f.graph, f.node, f'construção {ident} inexistente', 'Remova o ID ou use uma construção existente')
        x_, y, z = building.entities[ident].components['position']
        out.append(pcg_points.point(ident, x_, z, y))
    run.count(len(out), f)
    return out


def _resources(run, f, args, inputs):
    return [{name: m[name] for name in ('resource', 'weight', 'radius', 'trunk') if name in m} for m in args['models']]


def _distribute(run, f, args, inputs):
    if run.window is not None and 'area' in inputs:
        # Grade e espalhamento partem da origem global: o recorte sorteia os mesmos pontos do todo.
        x0, z0, x1, z1 = inputs['area']
        a, b, c, d = run.window
        area = [max(x0, a), max(z0, b), min(x1, c), min(z1, d)]
        if area[0] >= area[2] or area[1] >= area[3]:
            return []
        inputs = {**inputs, 'area': area}
    points = pcg_points.distribute(f.kind, args, inputs, f.seed, f.g, f.node)
    run.count(len(points), f)
    return points


def _density(run, f, args, inputs):
    x0, z0, x1, z1 = inputs['mask']['rect']
    density = inputs['mask']['density']
    # Quem entra com densidade menor reserva espaço primeiro. Assim, aumentar
    # a densidade só acrescenta candidatos ao fim da fila de colisões.
    ranked = []
    for p in inputs['points']:
        x, z = p['position'][0], p['position'][2]
        if not (x0 <= x < x1 and z0 <= z < z1):
            run.reject(f, 'fora da máscara', p['position'])
            continue
        rank = pcg_points.rand(f.seed, f.g, f.node, p['slot'], 'density')
        if rank < density:
            ranked.append((rank, p))
        else:
            run.reject(f, 'densidade', p['position'])
    ranked.sort(key=lambda pair: pair[0])
    return [point for _, point in ranked]


def _noise(kind):
    def evaluate(run, f, args, inputs):
        def fn(p):
            x, z = p['position'][0], p['position'][2]
            value = pcg_points.noise(kind, x, z, args['frequency'], f.seed, f.g, f.node)
            if not args['min'] <= value <= args['max']:
                return None, 'ruído fora do intervalo'
            return p, None
        return _filter(run, f, inputs['points'], fn)
    return evaluate


def _range_surface(value):
    def evaluate(run, f, args, inputs):
        run.prefetch(inputs['points'])
        def fn(p):
            sample = run.surface(p['position'][0], p['position'][2])
            if sample is None:
                return None, 'fora do terreno'
            v = value(sample)
            if not args['min'] <= v <= args['max']:
                return None, 'fora do intervalo'
            return p, None
        return _filter(run, f, inputs['points'], fn)
    return evaluate


def _material(run, f, args, inputs):
    ids = set(args['ids'])
    run.prefetch(inputs['points'])

    def fn(p):
        sample = run.surface(p['position'][0], p['position'][2])
        if sample is None:
            return None, 'fora do terreno'
        if sample.material not in ids:
            return None, 'material'
        return p, None
    return _filter(run, f, inputs['points'], fn)


def _distance(run, f, args, inputs):
    segments = list(zip(inputs['path'], inputs['path'][1:]))

    def fn(p):
        x, z = p['position'][0], p['position'][2]
        d = min(_seg_dist(x, z, a, b) for a, b in segments)
        if not args['min'] <= d <= args['max']:
            return None, 'distância'
        return p, None
    return _filter(run, f, inputs['points'], fn)


def _collision(run, f, args, inputs):
    space = run.space()

    def fn(p):
        if 'module' in p:
            # O raio é a meia largura reservada; o que passa da peça folga também as pontas.
            length, turn = p['module']
            margin = max(0., args['radius']-p['radius']*p['scale'])
            free = space.fits(strip(p['position'], p['yaw']-turn, length*p['scale']+2*margin, args['radius']))
        else:
            free = space.clear(p, args['radius'])
        if not free:
            return None, 'colide'
        return p, None
    return _filter(run, f, inputs['points'], fn)


def _exclude(run, f, args, inputs):
    x0, z0, x1, z1 = inputs['area']

    def fn(p):
        x, z = p['position'][0], p['position'][2]
        if x0 <= x < x1 and z0 <= z < z1:
            return None, 'excluído'
        return p, None
    return _filter(run, f, inputs['points'], fn)


def _on_surface(align):
    def evaluate(run, f, args, inputs):
        run.prefetch(inputs['points'])

        def fn(p):
            x, z = p['position'][0], p['position'][2]
            sample = run.surface(x, z)
            if sample is None:
                return None, 'fora do terreno'
            q = dict(p)
            q['position'] = [x, sample.height, z]
            if align:
                q['normal'] = list(sample.normal)
            return q, None
        return _filter(run, f, inputs['points'], fn)
    return evaluate


def _scale(run, f, args, inputs):
    def fn(p):
        q = dict(p)
        q['scale'] = args['min']+(args['max']-args['min'])*pcg_points.rand(f.seed, f.g, f.node, p['slot'], 'scale')
        return q, None
    return _filter(run, f, inputs['points'], fn)


def _yaw(run, f, args, inputs):
    def fn(p):
        q = dict(p)
        q['yaw'] = args['min']+(args['max']-args['min'])*pcg_points.rand(f.seed, f.g, f.node, p['slot'], 'yaw')
        return q, None
    return _filter(run, f, inputs['points'], fn)


def _choose(run, f, args, inputs):
    models = inputs['models']
    total = sum(m['weight'] for m in models)

    def fn(p):
        target = pcg_points.rand(f.seed, f.g, f.node, p['slot'], 'choose')*total
        acc, chosen = 0., models[-1]
        for m in models:
            acc += m['weight']
            if target < acc:
                chosen = m
                break
        q = dict(p)
        q['resource'], q['radius'] = chosen['resource'], chosen['radius']
        q.update(_trunk(chosen))
        return q, None
    return _filter(run, f, inputs['points'], fn)


def _modules(run, f, args, inputs):
    points, gaps = pcg_points.modules(inputs['path'], args['length'], args['turn'], f.g, f.node)
    run.count(len(points), f)
    for gap in gaps:
        (ax, az), (bx, bz) = gap['from'], gap['to']
        run.reject(f, 'vão sem módulo inteiro', [(ax+bx)/2, 0., (az+bz)/2])
    return points


def _crosses_own(poly, ends, own, within):
    """A faixa cruza um módulo da mesma cadeia que não é vizinho dela? Vizinhos se encontram numa ponta."""
    return any(polygons.overlaps(poly, other) and not meet(ends, own[1][id(other)], within)
               for other in own[0].near(poly))


def _trunk(source):
    return {'trunk': source['trunk']} if 'trunk' in source else {}


def _instances(run, f, args, inputs):
    space = run.space()
    held = run.held()
    out = []
    # Módulos de uma cadeia se encostam: só ocupam o espaço comum depois de todos colocados.
    chain, ends_of = polygons.Masks(), {}
    pending = []
    if args['solid']:
        run.prefetch([p for p in inputs['points'] if 'trunk' in p])
    for p in inputs['points']:
        if 'resource' not in p:
            raise Invalid(f.graph, f.node, 'ponto sem recurso', 'Ligue um nó choose ou resources antes')
        if p['scale'] <= 0:
            run.reject(f, 'escala não positiva', p['position'])
            continue
        radius = p['radius']*p['scale']
        if not isfinite(radius) or radius > pcg_schema.MAX_RADIUS:
            raise Invalid(f.graph, f.node, 'raio efetivo inválido', 'Use raio efetivo entre 0 e 1000 m')
        slot = f.prefix+(f.node+'/' if f.chain else '')+p['slot']
        ident = pcg_schema.identifier(run.world['id'], run.root, f.final, slot)
        if ident in run.excluded:
            run.reject(f, 'excluído', p['position'])
            continue
        if ident in run.protected and ident in run.stored:
            kept = run.stored[ident]
            out.append({'slot': slot, 'node': f.final, 'resource': kept['resource'],
                        'position': list(kept['position']), 'yaw': kept['yaw'], 'scale': kept['scale'],
                        'radius': kept['radius'], 'solid': kept['solid'], 'normal': list(kept['normal']),
                        'region': list(kept['region']), 'refs': [list(ref) for ref in kept['refs']], **_trunk(kept)})
            continue
        if 'module' in p:
            length, turn = p['module']
            length *= p['scale']
            poly = strip(p['position'], p['yaw']-turn, length, radius)
        else:
            poly = square(p['position'], radius)
        if not space.fits(poly) or any(polygons.overlaps(poly, other) for other in held.near(poly)):
            run.reject(f, 'colide', p['position'])
            continue
        if 'module' in p:
            ends = p['ends']
            if _crosses_own(poly, ends, (chain, ends_of), reach(radius)):
                run.reject(f, 'cruza a própria cadeia', p['position'])
                continue
            chain.add(poly)
            ends_of[id(poly)] = ends
            pending.append(poly)
            owner, refs = space.regions(p, max(radius, length/2))
        else:
            space.masks.add(poly)
            owner, refs = space.regions(p, radius)
        x, y, z = p['position']
        trunk = _trunk(p) if args['solid'] else {}
        if trunk and p['normal'] == [0., 1., 0.] and (ground := run.surface(x, z)) is not None:
            # Em pé na ladeira, o lado de baixo do tronco é que encosta no chão.
            y -= trunk['trunk']*p['scale']*tan(radians(ground.slope))
        out.append({'slot': slot, 'node': f.final, 'resource': p['resource'],
                    'position': [x, y, z], 'yaw': p['yaw'], 'scale': p['scale'], 'radius': p['radius'],
                    'solid': args['solid'], 'normal': list(p['normal']),
                    'region': list(owner), 'refs': [list(ref) for ref in refs], **trunk})
    for poly in pending:
        space.masks.add(poly)
    return out


def _subgraph(run, f, args, inputs):
    child = args['graph']
    params = {**run.graphs[child]['params'], **args['params']}
    # A semente do chamado entra na do ponto de chamada; a semente 0 reproduz o sorteio só pelo chamador.
    seed = _child_seed(f.seed, child) ^ run.graphs[child]['seed']
    return run.run(child, params, seed, f.chain+(f.node,), f.final, f.depth+1)


def _merge(run, f, args, inputs):
    seen, out = set(), []
    for obj in inputs['a']+inputs['b']:
        ident = (obj['node'], obj['slot'])
        if ident in seen:
            raise Invalid(f.graph, f.node, f'ID duplicado: {obj["slot"]}', 'Use slots distintos na mistura')
        seen.add(ident)
        out.append(obj)
    return out


_EVAL = {
    'region': _area,
    'volume': _area,
    'path': _path,
    'spline': _path,
    'mask': _mask,
    'surface': _surface,
    'selection': _selection,
    'resources': _resources,
    'grid': _distribute,
    'scatter': _distribute,
    'along': _distribute,
    'modules': _modules,
    'density': _density,
    'perlin': _noise('perlin'),
    'simplex': _noise('simplex'),
    'worley': _noise('worley'),
    'altitude': _range_surface(lambda s: s.height),
    'slope': _range_surface(lambda s: s.slope),
    'material': _material,
    'distance': _distance,
    'collision': _collision,
    'exclude': _exclude,
    'project': _on_surface(False),
    'align': _on_surface(True),
    'scale': _scale,
    'yaw': _yaw,
    'choose': _choose,
    'instances': _instances,
    'set': _instances,
    'editable': _instances,
    'subgraph': _subgraph,
    'merge': _merge,
}
