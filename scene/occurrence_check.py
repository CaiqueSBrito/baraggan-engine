"""Checagem de ocorrência: confirma se o manifesto pode ser concluído na planta carregada.

A mecânica segue o jogo: caminhada em grade de 0,10 m, degraus de 0,17 m, queda livre,
disco de colisão de 0,25 m, linha de visão contra caixas sólidas e alcance de interação.
O que é próprio de cada elenco (hospedeiro e catálogo de provas) vem de elencos.json do projeto.
"""
from array import array
from collections import deque
from copy import deepcopy
import math
import struct
from types import SimpleNamespace

import numpy as np

import bake
import casts
import construction
import editing
import house
import neighborhood
import occurrence
import occurrence_rules
import studio
import terrain
import terrain_grid
from structure import Invalid


RADIUS = .25           # disco de colisão do jogador
STEP_UP = .17          # maior degrau que o jogador sobe sem pular
HEAD = .12             # folga acima dos olhos antes de contar como teto
RAMP_RISE = 3.0        # desnível de uma rampa: apoio = pés + 3 m * fração do comprimento
CELL = .10             # passo da grade de caminhada
MARGIN = .5            # área de busca além da planta e dos alvos
AREA_MARGIN = 6.       # folga em volta da área de um caso no mundo, para contornar o que a corta
SHRINK = .05           # o segmento de visão termina a este recuo do alvo
EPS = 1e-4
PLAYER_REACH = 1.85    # alcance de interação do jogador na exploração
EYE_RANGE = (1.0, 2.0)

WHEN_KEYS = ('terms', 'requires_photo', 'after_fall', 'opening', 'dead', 'rescued', 'lacks_evidence', 'before_recovered')
BOOL_KEYS = ('requires_photo', 'after_fall', 'rescued', 'before_recovered')
NAV_HEADER = struct.Struct('<4s2I')
NAV_SLAB = struct.Struct('<6f')
NAV_FLIGHT = struct.Struct('<5f')

LIMITACOES = (
    'Aparelhos e falantes não entram na checagem de termos; só títulos e notas de provas e vestígios.',
    'Provas que nenhuma fala concede são tratadas como obteníveis localmente.',
    'O campo opening de when é checado apenas quanto ao tipo; nenhum dado atual o usa.',
    'Alcance e visão partem do centro de cada célula de 0,10 m.',
    'Prova de autoria: não executa o jogo nem confirma que a mecânica está ligada ao executável; consulte ./engine/run inspect wiring.',
    'A posição das provas do catálogo observadas no local não é verificada.',
)


def _issue(entity, field, cause, fix):
    return dict(entity=entity, field=field, cause=cause, fix=fix)


def _cell(x, z):
    return math.floor(x / CELL), math.floor(z / CELL)


def _center(cell):
    return (cell[0] + .5) * CELL, (cell[1] + .5) * CELL


def _cell_range(lo, hi):
    """Índices de células cujo centro cai dentro de [lo, hi]."""
    return range(math.ceil(lo / CELL - .5), math.floor(hi / CELL - .5) + 1)


def _navigation(plan):
    """Lê a malha de navegação gerada pelo bake: lajes (x0,z0,x1,z1,base,topo) e rampas (x0,x1,z0,z1,pés)."""
    data = bytes(bake.navigation(plan))
    magic, nslabs, nflights = NAV_HEADER.unpack_from(data)
    if magic != b'NAV1':
        raise Invalid('navegação', 'formato', 'cabeçalho de navegação desconhecido', 'Regenere a planta com o bake')
    at = NAV_HEADER.size
    slabs = [NAV_SLAB.unpack_from(data, at + i * NAV_SLAB.size) for i in range(nslabs)]
    at += nslabs * NAV_SLAB.size
    flights = [NAV_FLIGHT.unpack_from(data, at + i * NAV_FLIGHT.size) for i in range(nflights)]
    return slabs, flights


def _boxes(plan):
    """Caixas sólidas que bloqueiam o jogador; peças com motion (portas, abríveis) e decorações não bloqueiam."""
    items = [b for b in plan.boxes if b.get('solid') and 'motion' not in b]
    lo = np.array([[c - s / 2 for c, s in zip(b['center'], b['size'])] for b in items], dtype=float).reshape(-1, 3)
    hi = np.array([[c + s / 2 for c, s in zip(b['center'], b['size'])] for b in items], dtype=float).reshape(-1, 3)
    return lo, hi


def _supports(slabs, flights):
    """Alturas de apoio por célula: topos de lajes e pontos de rampas."""
    supports = {}
    for x0, z0, x1, z1, _bottom, top in slabs:
        for i in _cell_range(x0, x1):
            for j in _cell_range(z0, z1):
                supports.setdefault((i, j), set()).add(top)
    for x0, x1, z0, z1, feet in flights:
        length = max(z1 - z0, EPS)
        for i in _cell_range(x0, x1):
            for j in _cell_range(z0, z1):
                rise = RAMP_RISE * ((j + .5) * CELL - z0) / length
                supports.setdefault((i, j), set()).add(feet + rise)
    return supports


def _obstacles(lo, hi):
    """Caixas a menos de RADIUS do centro de cada célula: numa área aberta, quase nenhuma tem alguma."""
    near = {}
    for (x0, bottom, z0), (x1, top, z1) in zip(lo.tolist(), hi.tolist()):
        for i in _cell_range(x0 - RADIUS, x1 + RADIUS):
            cx = (i + .5) * CELL
            dx = max(x0 - cx, 0.0, cx - x1)
            for j in _cell_range(z0 - RADIUS, z1 + RADIUS):
                cz = (j + .5) * CELL
                dz = max(z0 - cz, 0.0, cz - z1)
                if dx * dx + dz * dz < RADIUS * RADIUS:
                    near.setdefault((i, j), []).append((bottom, top))
    return near


def _bounds(slabs, flights, lo, hi, points):
    """Células da busca: planta, caixas e alvos com margem."""
    xs = [x for s in slabs for x in (s[0], s[2])] + [x for f in flights for x in (f[0], f[1])]
    zs = [z for s in slabs for z in (s[1], s[3])] + [z for f in flights for z in (f[2], f[3])]
    xs += lo[:, 0].tolist() + hi[:, 0].tolist() + [p[0] for p in points]
    zs += lo[:, 2].tolist() + hi[:, 2].tolist() + [p[2] for p in points]
    return (math.floor((min(xs) - MARGIN) / CELL), math.floor((min(zs) - MARGIN) / CELL),
            math.ceil((max(xs) + MARGIN) / CELL), math.ceil((max(zs) + MARGIN) / CELL))


def _relief(world, limit):
    """Altura do terreno no centro de cada célula da janela, uma linha por célula em x; 0 m fora da grade."""
    (i0, j0), (i1, j1) = _cell(*limit[:2]), _cell(*limit[2:])
    grid = world['grid']
    nx, nz = terrain_grid.validate_grid(grid)
    spacing = float(grid['spacing'])
    x = ((np.arange(i0, i1 + 1) + .5) * CELL - grid['origin'][0]) / spacing
    z = ((np.arange(j0, j1 + 1) + .5) * CELL - grid['origin'][1]) / spacing
    inside = ((x >= 0) & (x <= nx - 1))[:, None] & ((z >= 0) & (z <= nz - 1))[None, :]
    if not inside.any():
        return [array('d', bytes(8 * len(z))) for _ in x]
    ci = np.clip(np.floor(x), 0, nx - 2).astype(int)
    cj = np.clip(np.floor(z), 0, nz - 2).astype(int)
    window = (int(ci[0]), int(cj[0]), int(ci[-1]) + 1, int(cj[-1]) + 1)
    heights = terrain.compose(world, bounds=window).astype(np.float64)
    u, v = (x - ci)[:, None], (z - cj)[None, :]
    i, j = (ci - window[0])[:, None], (cj - window[1])[None, :]
    a, b, c, d = heights[j, i], heights[j, i + 1], heights[j + 1, i], heights[j + 1, i + 1]
    # Os mesmos dois triângulos de terrain_grid.interpolate.
    level = np.where(u + v <= 1, a + u * (b - a) + v * (c - a), d + (1 - u) * (c - d) + (1 - v) * (b - d))
    return [array('d', row.tobytes()) for row in np.where(inside, level, 0.)]


class Walkspace:
    """Estados (célula, altura do pé) alcançáveis a partir do início, com visão até os alvos."""

    def __init__(self, plan, points, *, limit=None, world=None):
        """`limit` (x0, z0, x1, z1) confina a busca: num mundo inteiro, só a área do caso interessa.
        Com `limit`, `world` dá o relevo do terreno; sem ele, o chão fica em 0 m."""
        slabs, flights = _navigation(plan)
        self.lo, self.hi = _boxes(plan)
        if limit is not None:
            x0, z0, x1, z1 = limit
            near = ((self.hi[:, 0] >= x0 - RADIUS) & (self.lo[:, 0] <= x1 + RADIUS)
                    & (self.hi[:, 2] >= z0 - RADIUS) & (self.lo[:, 2] <= z1 + RADIUS))
            self.lo, self.hi = self.lo[near], self.hi[near]
        self.near = _obstacles(self.lo, self.hi)
        self.supports = _supports(slabs, flights)
        self.bounds = (_bounds(slabs, flights, self.lo, self.hi, points) if limit is None else
                       (*_cell(x0, z0), *_cell(x1, z1)))
        self.relief = _relief(world, limit) if world is not None and limit is not None else None
        self.eye = 0.0
        self.states = []

    def surface(self, cell, y):
        """Maior apoio até y + STEP_UP; o terreno vale em toda célula. None se nenhum apoio serve."""
        ground = (self.relief[cell[0] - self.bounds[0]][cell[1] - self.bounds[1]]
                  if self.relief is not None and self._inside(cell) else 0.0)
        reachable = [level for level in (*self.supports.get(cell, ()), ground) if level <= y + STEP_UP + EPS]
        return max(reachable) if reachable else None

    def explore(self, cell, y, eye):
        """Caminhada em largura. Queda livre: o stepDown do jogo não limita a descida, só escolhe o apoio."""
        self.eye = eye
        level = self.surface(cell, y)
        if level is None:
            return
        seen = {(cell, round(level, 4))}
        queue = deque([(cell, level)])
        while queue:
            here, level = queue.popleft()
            self.states.append((here, level))
            for di in (-1, 0, 1):
                for dj in (-1, 0, 1):
                    nxt = (here[0] + di, here[1] + dj)
                    if (di == 0 and dj == 0) or not self._inside(nxt):
                        continue
                    landing = self.surface(nxt, level)
                    if landing is None or (nxt, round(landing, 4)) in seen:
                        continue
                    seen.add((nxt, round(landing, 4)))
                    if not self._blocked(nxt, landing):
                        queue.append((nxt, landing))

    def reaches(self, target, reach):
        """Alvo a até `reach` de um olho alcançável e visível, sem caixa sólida no caminho."""
        goal = tuple(float(v) for v in target)
        point = np.array(goal)
        for cell, level in self.states:
            cx, cz = _center(cell)
            eye = (cx, level + self.eye, cz)
            if math.dist(eye, goal) <= reach and self._sees(np.array(eye), point):
                return True
        return False

    def _inside(self, cell):
        i0, j0, i1, j1 = self.bounds
        return i0 <= cell[0] <= i1 and j0 <= cell[1] <= j1

    def _blocked(self, cell, level):
        """Disco do jogador colide com caixa sólida na altura do pé."""
        return any(top > level + STEP_UP and bottom < level + self.eye + HEAD
                   for bottom, top in self.near.get(cell, ()))

    def _occluders(self, target):
        """Caixas que podem tapar o alvo, exceto a superfície de apoio do próprio alvo (mesa, prateleira)."""
        tx, ty, tz = target
        on_top = ((np.abs(self.hi[:, 1] - ty) < SHRINK) | (np.abs(self.lo[:, 1] - ty) < SHRINK)) \
            & (self.lo[:, 0] <= tx) & (tx <= self.hi[:, 0]) & (self.lo[:, 2] <= tz) & (tz <= self.hi[:, 2])
        keep = ~on_top
        return self.lo[keep], self.hi[keep]

    def _sees(self, eye, target):
        """Segmento olho → alvo, terminando antes do alvo, atravessa só caixas que não sejam apoio do alvo."""
        d = target - eye
        length = float(np.linalg.norm(d))
        if length <= SHRINK:
            return True
        t_end = 1.0 - SHRINK / length
        lo, hi = self._occluders(target)
        if not len(lo):
            return True
        d = np.where(np.abs(d) < 1e-9, 1e-9, d)
        t1 = (lo - eye) / d
        t2 = (hi - eye) / d
        near = np.minimum(t1, t2).max(axis=1)
        far = np.maximum(t1, t2).min(axis=1)
        return not bool(((near <= far) & (far > EPS) & (near < t_end)).any())


def _catalog(cast):
    """Nomes e textos das provas do elenco."""
    evidence = cast['provas'] if cast else ()
    return dict(names=tuple(row['id'] for row in evidence), titles={row['id']: row['titulo'] for row in evidence},
                notes={row['id']: row['nota'] for row in evidence})


def _terms_match(terms, texts):
    """Termos casam como substring, sensível a maiúsculas, como interviewTermsMatch."""
    return any(term in text for term in terms for text in texts)


def _available(traces, catalog, obtained):
    """Textos que uma fala pode casar: vestígios alcançáveis e provas obteníveis."""
    texts = [text for trace in traces for text in (trace['titulo'], trace['nota'])]
    for name in obtained:
        texts += [catalog['titles'][name], catalog['notes'][name]]
    return texts


def _when_errors(entity, when, *, host, residents, evidence, cameras):
    errors = []
    for key in sorted(set(when) - set(WHEN_KEYS)):
        errors.append(_issue(entity, f'when.{key}', 'chave desconhecida', f'Use somente: {", ".join(WHEN_KEYS)}'))
    terms = when.get('terms')
    if 'terms' in when and (not isinstance(terms, list) or not terms
                            or not all(isinstance(t, str) and t.strip() for t in terms)):
        errors.append(_issue(entity, 'when.terms', 'lista de termos inválida', 'Informe uma lista de textos não vazios'))
    for key in BOOL_KEYS:
        if key in when and not isinstance(when[key], bool):
            errors.append(_issue(entity, f'when.{key}', 'valor não booleano', 'Use true ou false'))
    if 'opening' in when and not (isinstance(when['opening'], str) and when['opening'].strip()):
        errors.append(_issue(entity, 'when.opening', 'texto inválido', 'Informe um texto não vazio'))
    dead = when.get('dead')
    if 'dead' in when and not (isinstance(dead, str) and dead in residents):
        errors.append(_issue(entity, 'when.dead', f'morador desconhecido: {dead}',
                             f'Use um dos moradores: {", ".join(sorted(residents))}'))
    if when.get('after_fall') is True and (host is None or dead == host):
        errors.append(_issue(entity, 'when.after_fall', 'queda exige morador que não seja o hospedeiro',
                             'Remova after_fall ou use dead de outro morador'))
    if when.get('rescued') is True and host is not None and dead == host:
        errors.append(_issue(entity, 'when.rescued', f'resgate exige {host} vivo, mas dead é {host}',
                             'Remova rescued ou troque dead'))
    if when.get('requires_photo') is True and cameras < 1:
        errors.append(_issue(entity, 'when.requires_photo', 'foto exige câmera e o depósito não tem nenhuma',
                             'Configure deposito.cameras com ao menos 1'))
    lacks = when.get('lacks_evidence')
    if 'lacks_evidence' in when and not (isinstance(lacks, str) and lacks in evidence):
        errors.append(_issue(entity, 'when.lacks_evidence', f'prova desconhecida: {lacks}',
                             f'Use uma prova do catálogo: {", ".join(evidence)}'))
    return errors


def _evidence(npcs, traces, catalog, *, host, residents, cameras):
    """Libera falas por ponto fixo: uma fala libera quando seus termos casam com texto obtível."""
    names = catalog['names']
    errors, warnings = [], []
    items, whens, granted = [], [], {}
    for nid, npc in npcs.items():
        for category in npc.get('categories', ()):
            for line in category.get('lines', ()):
                index = len(items)
                entity = f'{nid}/{line["id"]}'
                items.append(dict(npc=nid, entity=entity, grant=line.get('grants')))
                when = line.get('when', {})
                if not isinstance(when, dict):
                    errors.append(_issue(entity, 'when', 'when deve ser um objeto', 'Use {} ou um objeto de condições'))
                    when = {}
                whens.append(when)
                errors.extend(_when_errors(entity, when, host=host, residents=residents, evidence=names, cameras=cameras))
                grant = items[index]['grant']
                if grant is None:
                    continue
                if isinstance(grant, str) and grant in names:
                    granted.setdefault(grant, []).append(index)
                else:
                    errors.append(_issue(entity, 'grants', f'prova desconhecida: {grant}',
                                         f'Use uma prova do catálogo: {", ".join(names)}'))

    obtained = set(names) - set(granted)
    available = _available(traces, catalog, obtained)
    released = set()
    changed = True
    while changed:
        changed = False
        for index, when in enumerate(whens):
            terms = when.get('terms')
            matched = terms is None or (isinstance(terms, list) and _terms_match(terms, available))
            if index in released or not matched:
                continue
            released.add(index)
            changed = True
            grant = items[index]['grant']
            if isinstance(grant, str) and grant in names:
                obtained.add(grant)
                available = _available(traces, catalog, obtained)

    never = {i for i in range(len(items)) if i not in released}
    for index in sorted(never):
        item, terms = items[index], whens[index].get('terms')
        grant = item['grant']
        if isinstance(grant, str) and grant in granted and all(i in never for i in granted[grant]):
            errors.append(_issue(item['entity'], 'when.terms',
                                 f'termos {terms} não casam com texto obtível; esta fala é a única fonte de {grant}',
                                 'Ajuste os termos ou registre um vestígio com o texto'))
        else:
            warnings.append(_issue(item['entity'], 'when.terms', 'fala nunca libera: termos sem texto obtível',
                                   'Ajuste os termos ou remova a fala'))

    for nid, npc in npcs.items():
        own = [i for i, item in enumerate(items) if item['npc'] == nid]
        if own and not any(i in released for i in own):
            errors.append(_issue(nid, 'categories', 'nenhuma fala libera', 'Revise os termos das falas do morador'))
    return len(released), len(items), errors, warnings


def _load(resolved):
    """Documento, planta e ID do prédio da ocorrência; na área, tudo em mundo e nenhum prédio."""
    if resolved['is_legacy']:
        path = resolved['plan_path']
        return editing.Document(path, neighborhood=False), house.load(path), 'A'
    doc = editing.Document(resolved['district_path'], neighborhood=True)
    if resolved['casa'] is None:
        plans = neighborhood.houses(doc, None)[0].values()
        entities = {key: entity for plan in plans for key, entity in plan.building.entities.items()}
        boxes = [box for plan in plans for box in plan.boxes] + neighborhood.volumes(doc)
        return doc, SimpleNamespace(building=SimpleNamespace(entities=entities), boxes=boxes), None
    return doc, construction.plan(doc, resolved['casa'], []), resolved['casa']


def check(identifier, manifest=None):
    """Relatório da ocorrência gravada ou do rascunho em `manifest`."""
    resolved = occurrence.resolve(identifier, manifest)
    occ_id = resolved['id']
    manifest = resolved['manifest']
    owner = f'occurrence/{occ_id}'
    cast = manifest['elenco']
    rule = casts.load()[cast] if cast else None
    catalog = _catalog(rule)
    host = rule['hospedeiro'] if rule else None
    doc, plan, building = _load(resolved)
    if any(resolved['offset']):
        plan = occurrence.shift_plan(deepcopy(plan), resolved['offset'])

    errors, warnings = [], []
    try:
        studio.validate(doc, studio.contents(doc.data))
    except Invalid as error:
        errors.append(dict(error.detail))
    except ValueError as error:
        errors.append(_issue('estúdio', 'studio', str(error), 'Corrija o estúdio da planta'))
    try:
        occurrence._check_rules_place(manifest, doc, owner)
    except Invalid as error:
        errors.append(dict(error.detail))
    if missing := occurrence_rules.notice(manifest, doc):
        warnings.append(_issue(owner, 'regras', 'faltam regras de toda ocorrência', missing))

    npcs = {} if host is None else {
        nid: npc for nid, npc in studio.contents(doc.data).get('npcs', {}).items()
        if nid.split('/')[0] == building
    }
    residents = {nid.rsplit('/', 1)[-1]: nid for nid in npcs}
    if host is not None and building is None:
        errors.append(_issue(owner, 'elenco', f'o elenco "{cast}" só atua na casa da ocorrência: numa área não há '
                             'moradores dele, móveis interativos, abajur nem picape',
                             'Escolha a casa em local.casa ou use uma ocorrência sem elenco'))
    elif host is not None and host not in residents:
        errors.append(_issue(owner, 'elenco', f'hospedeiro {host} ausente do estúdio',
                             f'Inclua o morador {host} no estúdio da casa'))

    opening = manifest['abertura']
    olho = opening['olho']
    start = opening['degrau'] if opening.get('cabine') else olho
    traces = manifest['vestigios']
    deposit = manifest.get('deposito')
    disjuntor = manifest.get('disjuntor')
    vigilia = manifest.get('vigilia') or []
    targets = [t['posicao'] for t in traces] + ([deposit['posicao']] if deposit else []) \
        + ([disjuntor] if disjuntor else []) + vigilia

    limit = None
    if building is None:
        # O jogador anda por todo o terreno; um ponto perdido fora dele não aumenta a busca.
        x0, z0, x1, z1 = neighborhood.ground(doc)
        reach = [(x0, 0, z0), (x1, 0, z1)]
        if resolved['world']:
            # Num mundo, a busca fica na área de interesse ou, sem ela, em volta dos pontos do caso.
            xs, zs = zip(*((point[0], point[2]) for point in (start, olho, *targets)))
            area = manifest['local'].get('area') or (min(xs), min(zs), max(xs), max(zs))
            limit = (min(area[0], *xs) - AREA_MARGIN, min(area[1], *zs) - AREA_MARGIN,
                     max(area[2], *xs) + AREA_MARGIN, max(area[3], *zs) + AREA_MARGIN)
    else:
        reach = [start, olho] + targets
    world = doc.data.get('world')
    walk = Walkspace(plan, reach, limit=limit, world=world if world and world['enabled'] else None)
    cell = _cell(start[0], start[2])
    floor = walk.surface(cell, start[1])
    if floor is None:
        raise Invalid(owner, 'abertura', 'início sem apoio sob o ponto de partida',
                      'Ajuste abertura.degrau ou abertura.olho para um ponto com piso')
    eye = olho[1] - floor
    if not EYE_RANGE[0] <= eye <= EYE_RANGE[1]:
        errors.append(_issue(owner, 'abertura.olho', f'altura dos olhos {eye:.2f} m sobre o piso fora de 1,00 a 2,00 m',
                             'Ajuste abertura.olho para a altura em pé'))
    if walk._blocked(cell, floor):
        errors.append(_issue(owner, 'abertura.olho', 'início dentro de um volume sólido, como um carro ou uma parede',
                             'Comece num ponto livre'))
    walk.explore(cell, start[1], eye)

    reachable = []
    for trace in traces:
        if walk.reaches(trace['posicao'], trace.get('alcance', occurrence.DEFAULT_TRACE_REACH)):
            reachable.append(trace)
        else:
            errors.append(_issue(f"vestigio/{trace['id']}", 'posicao', 'fora de alcance a partir do início',
                                 'Mova o vestígio para ponto acessível ou ajuste alcance'))

    cameras = deposit['cameras'] if deposit else 0
    cartuchos = deposit['cartuchos'] if deposit else 0
    if deposit is not None:
        if not walk.reaches(deposit['posicao'], deposit['alcance']):
            errors.append(_issue('deposito', 'posicao', 'fora de alcance a partir do início',
                                 'Mova o depósito ou ajuste alcance'))
    elif host is not None:
        errors.append(_issue('deposito', 'deposito', 'sem depósito: a espingarda não tem cartuchos',
                             'Configure o depósito com cartuchos'))
    if host is not None and deposit is not None and cartuchos < 1:
        errors.append(_issue('deposito', 'cartuchos', 'sem cartuchos para abater a ameaça', 'Informe cartuchos >= 1'))
    if disjuntor is not None and not walk.reaches(disjuntor, PLAYER_REACH):
        warnings.append(_issue('disjuntor', 'posicao', 'fora de alcance a partir do início',
                               'Mova o disjuntor para ponto acessível'))
    for index, point in enumerate(vigilia):
        if not walk.reaches(point, PLAYER_REACH):
            warnings.append(_issue(f'vigilia[{index}]', 'posicao', 'fora de alcance a partir do início',
                                   'Mova o ponto de vigília para local acessível'))

    liberaveis, falas, evidence_errors, evidence_warnings = _evidence(
        npcs, reachable, catalog, host=host, residents=residents, cameras=cameras)
    errors += evidence_errors
    warnings += evidence_warnings

    dependencias = [f'Vestígios alcançáveis: {len(reachable)}/{len(traces)}',
                    f'Falas liberáveis: {liberaveis}/{falas}']
    if host is None:
        if not traces:
            errors.append(_issue(owner, 'vestigios', 'nenhum vestígio registrado',
                                 'Registre ao menos um vestígio com --vestigio'))
        desfecho = 'Investigação sem elenco: registrar todos os vestígios.'
    else:
        desfecho = f'Abater a ameaça com a espingarda; Sucesso se {host} sobreviver, Falha se {host} morrer.'
        dependencias += [f'Cartuchos disponíveis: {cartuchos}', f'{host} vivo e ameaça abatida ao fim']

    return dict(
        ok=not errors, id=occ_id, desfecho=desfecho, dependencias=dependencias,
        contagens=dict(vestigios=len(traces), alcancaveis=len(reachable), falas=falas,
                       liberaveis=liberaveis, estados=len(walk.states)),
        erros=errors, avisos=warnings, limitacoes=list(LIMITACOES),
    )


def format_report(result):
    state = 'pode ser concluída' if result['ok'] else 'não pode ser concluída'
    lines = [f"Ocorrência {result['id']} {state}.", f"Desfecho: {result['desfecho']}", 'Dependências:']
    lines += [f'  - {item}' for item in result['dependencias']]
    counts = ', '.join(f'{key}={value}' for key, value in result['contagens'].items())
    lines.append(f'Contagens: {counts}')
    for title, items in (('Erros', result['erros']), ('Avisos', result['avisos'])):
        lines.append(f'{title} ({len(items)}):')
        lines += [f"  - {item['entity']} [{item['field']}]: {item['cause']}. Correção: {item['fix']}"
                  for item in items]
    lines.append('Limitações:')
    lines += [f'  - {item}' for item in result['limitacoes']]
    return '\n'.join(lines)
