"""Comandos `district` e `building` do BAR CLI: bairros, quadras, lotes, construções, interiores e acessos.

Metros em XZ globais; dentro de uma casa, metros locais à origem dela. As mudanças devolvem
{steps: [propostas de change]} e nunca gravam. Antes de propor, cada comando monta o bairro candidato e confere
restrições de área, água, itens protegidos e o caminho do portão e dos cômodos.
"""
from copy import deepcopy

import authoring
import bar_cmd_organize as organize
import bar_cmd_query as query
import bar_cmd_space as space
import change
import construction
import district
import grounds
import neighborhood
import partitions
import pcg_space
import polygons
import scenery
import streets
import studio
import terrain_access
import terrain_infra
import terrain_ops
import works
from architecture import _WINDOW_WIDTH

LOTS_MAX = 32  # Casas por comando: cada uma é uma operação, e o bairro inteiro é validado a cada operação.
BLOCK_MAX = 8  # Colunas e fileiras de uma quadra, o limite de district.
GAP, GAP_MAX = 1, 50
SETBACK = .01  # Folga mínima, em metros, entre lote e calçada: absorve o arredondamento ao milímetro.
DOOR_WIDTH = 1.15
SWITCH_CLEARANCE = .24
EYE = 1.65
PASSAGE = .3, .5  # Meia largura e avanço, em metros, da passagem livre em cada porta ou arco.
HEADROOM = 2.  # Peça com a base acima disto não fecha a passagem.
LOT = grounds._LOT_RIGHT-grounds._LOT_LEFT, grounds._BACK-grounds._STREET
_START = grounds._GATE, grounds._STREET+.8  # Logo depois do portão, no referencial da casa.
_POINT = '--at X,Z (m); --relative REGIÃO|ID|X,Z desloca o ponto'
_FOUNDATION = '--foundation true nivela o terreno do lote na cota da casa (exige mundo)'
_OPENING = (f'--opening {"|".join(partitions._GAPS)}; --center m no eixo da parede (padrão: o vão atual ou o meio); '
            f'--width m (padrão: a atual, ou {DOOR_WIDTH}; janela {_WINDOW_WIDTH}); --reverse true|false')
COMMANDS = {
    'district create': 'Criar um bairro com quadras separadas por ruas e cada casa de frente para uma delas: '
                       '--at X,Z (canto mínimo, m); --relative REGIÃO|ID|X,Z; --blocks CxF (quadras em X e fileiras em '
                       f'Z); --lots casas por quadra; até {LOTS_MAX} casas no total. Opcionais: --width m da pista '
                       f'({streets.RANGES["width"][0]} a {streets.RANGES["width"][1]}, padrão {streets.WIDTH:g}); '
                       f'--gap m entre lotes (0 a {GAP_MAX}, padrão {GAP}); --template CASA jogável a copiar (padrão: '
                       f'casa vazia); --name NOME da região criada; {_FOUNDATION}',
    'district block': 'Criar uma quadra cercada por ruas, com IDs a partir do prefixo: --prefix NOME; --at X,Z (centro, '
                      'm); --relative REGIÃO|ID|X,Z; --spacing LxP (m, 6 a 500 entre casas); --columns e --rows (1 a '
                      f'{BLOCK_MAX}); --seed 0 a 4294967295; opcionais: --width m da rua (2 a 20, padrão '
                      f'{streets.WIDTH:g}); --template CASA jogável a copiar. Há rua entre as fileiras e cada portão '
                      f'dá numa: --spacing mínimo {LOT[0]:g}x{LOT[1]:g} m mais a largura da rua e as calçadas',
    'district lot': f'Criar um lote jogável com a casa vazia: {_POINT}, a origem da casa; {_FOUNDATION}. O lote ocupa '
                    f'{LOT[0]:g}x{LOT[1]:g} m, de X{grounds._LOT_LEFT:+g} a X{grounds._LOT_RIGHT:+g} e de '
                    f'Z{grounds._STREET:+g} (frente) a Z{grounds._BACK:+g}',
    'district move': f'Mover casa, construção ou rua: --id ID; {_POINT}; --size LxP com --height m redimensiona a '
                     'construção de cenário. Fundação e perfil de rua acompanham',
    'district remove': 'Remover casa, construção ou rua com o conteúdo, as tags e a intervenção de terreno: --id ID',
    'building place': f'Implantar uma construção: {_POINT}. Cópia de casa jogável: --template CASA; {_FOUNDATION}. '
                      'Volume de cenário: --size LxP e --height m; --kind ' + '|'.join(scenery.KINDS) +
                      ' (padrão casa); --color ' + '|'.join(scenery.COLORS) + '; --turn 0 a 3 quartos de volta; '
                      f'--angle -45 a 45 graus; --lamp true|false; --canopy {scenery.CANOPY[0]} a {scenery.CANOPY[1]}',
    'building fill': f'Preencher posições ou lotes, até {LOTS_MAX}. Copiar uma casa: --template CASA; --positions '
                     f'"X,Z;X,Z" ou [[X,Z],...] (m, origem de cada casa); --relative REGIÃO|ID|X,Z; {_FOUNDATION}. '
                     'Mobiliar casas: --lots ID,ID, ou --region NOME ou --rect X0,Z0,X1,Z1; --position X,Y,Z (m, '
                     'local à casa) e um de --prefab NOME, --model ID ou --object NOME; com --object, '
                     '--yaw graus (padrão 0) e --category npc|' + '|'.join(studio.DEVICE_KINDS),
    'building interior': 'Consultar a planta: --house CASA. Editar: --op OPERAÇÃO com os campos dela, em metros locais, '
                         'ou --actions [{"op": ...},...] conferidas juntas. Operações: ' +
                         '; '.join(f'{op} ({", ".join(fields)})' for op, fields in works.OPERATIONS.items()) +
                         '. rect é X0,Z0,X1,Z1; a e b são X,Z; o ID pode omitir a casa. Recusa isolar um cômodo',
    'building access': 'Conferir portão, rua, portas e cômodos alcançados a pé: --house CASA; sem --house, os portões de '
                       f'todas. Abrir ou fechar um vão: --house CASA; --wall ID; {_OPENING}. Recusa isolar um cômodo',
}
_AT = {'at', 'relative'}
_LOOK = tuple(name for name in district._SCENERY if name != 'kind')
_FIELDS = {field for fields in works.OPERATIONS.values() for field in fields}
_GAP_FIELDS = {'opening', 'center', 'width', 'reverse'}
_OPTIONS = {
    'district create': _AT | {'blocks', 'lots', 'width', 'gap', 'template', 'name', 'foundation'},
    'district block': _AT | {'prefix', 'spacing', 'columns', 'rows', 'seed', 'width', 'template'},
    'district lot': _AT | {'foundation'},
    'district move': _AT | {'id', 'size', 'height'},
    'district remove': {'id'},
    'building place': _AT | {'template', 'foundation', 'size', 'height', 'kind', *_LOOK},
    'building fill': {'template', 'positions', 'relative', 'foundation', 'lots', 'region', 'rect', 'position', 'prefab',
                      'model', 'object', 'yaw', 'category'},
    'building interior': {'house', 'op', 'actions'} | _FIELDS,
    'building access': {'house', 'wall'} | _GAP_FIELDS,
}


def execute(doc, name, p):
    if name not in COMMANDS:
        raise ValueError(f'comando desconhecido: {name}')
    _only(name, p, _OPTIONS[name])
    return _HANDLERS[name](doc, p)


# Leitura de opções

def _only(name, p, allowed):
    if extra := sorted(p.keys() - allowed - space._SHARED):
        raise ValueError(f'{name}: opções não aceitas aqui: '
                         f'{", ".join("--" + item.replace("_", "-") for item in extra)}')


def _need(p, field):
    if field not in p:
        raise ValueError(f'informe --{field}')
    return p[field]


def _text(p, field):
    return space._text(_need(p, field), field)


def _pair(p, field, form):
    value = _need(p, field)
    if isinstance(value, str):
        value = value.lower().replace('x', ',')
    return list(space._numbers(value, 2, field, form))


def _integer(value, field, low, high):
    if type(value) is not int or not low <= value <= high:
        raise ValueError(f'--{field} deve ser um inteiro de {low} a {high}')
    return value


def _flag(p, field):
    value = p.get(field, False)
    if type(value) is not bool:
        raise ValueError(f'--{field} deve ser true ou false')
    return value


def _template(doc, p):
    """Casa jogável a copiar, ou None quando a opção falta."""
    if 'template' not in p:
        return None
    name = _text(p, 'template')
    works._building(doc, name)
    return name


def _home(template, position):
    if template is None:
        return dict(op='house', position=position)
    return dict(op='duplicate', id=template, position=position)


def _volume(p):
    """Medidas [x, y, z] de um volume, de --size LxP e --height."""
    width, depth = space.size(p)
    return [width, _need(p, 'height'), depth]


def _positions(doc, p):
    value = _need(p, 'positions')
    if isinstance(value, str):
        value = value.split(';')
    if not isinstance(value, list) or not 1 <= len(value) <= LOTS_MAX:
        raise ValueError(f'--positions deve ter de 1 a {LOTS_MAX} pontos "X,Z;X,Z" ou [[X,Z],...]')
    dx, dz = space._origin(doc, p)
    return [[x+dx, z+dz] for x, z in (space._numbers(item, 2, 'positions', 'X,Z;X,Z') for item in value)]


# Proteção e barreiras

def _protected(doc):
    return [ident for ident, flag in space.spatial(doc).get('protected', {}).items() if flag]


def _hold(ident, held):
    if held:
        raise ValueError(f'{ident}: protegido em {", ".join(sorted(held))}; '
                         'retire a proteção com ./bar unprotect selected --ids ID')


def _release(doc, ident, *, inside=False):
    """Recusa mudar o que está protegido; com `inside`, também o que contém algo protegido."""
    _hold(ident, [mark for mark in _protected(doc) if district._owned(ident, mark) or
                  inside and district._owned(mark, ident)])


def _draft(doc, actions):
    """Bairro candidato depois das operações e os IDs criados, na ordem delas."""
    space._district(doc)
    rows, content, created = doc.data['buildings'], studio.contents(doc.data), []
    for action in actions:
        known = {row['id'] for row in rows}
        rows, content = district.edit(rows, content, action, folder=doc.path.parent)
        created += [row['id'] for row in rows if row['id'] not in known]
    return doc._candidate(dict(doc.data, buildings=rows)), created


def _shape(outdoors, ident):
    fields = outdoors.fields[ident]
    if ident in outdoors.plots:
        return query._shape(ident, fields['classification'], fields['position'], [outdoors.plots[ident]], 'buildings')
    return query._shape(ident, 'street', fields['position'], outdoors.plan.bands[ident], 'roads')


def _check_site(doc, outdoors, changed):
    """Recusa lugar proibido, fora da grade, na água ou sobre item protegido; devolve os gerados a refazer."""
    world = doc.world or {}
    shapes = [_shape(outdoors, ident) for ident in changed]
    water = [query._water(ident, spec) for ident, spec in world.get('infrastructure', {}).items()
             if spec['kind'] in ('river', 'lake')]
    extent = space._extent(world['grid']) if world.get('enabled') else None
    for shape in shapes:
        ident = shape.row['id']
        if extent and not space._inside(query._grown(shape.row['rect'], -1e-3), extent):
            raise ValueError(f'{ident}: {shape.row["rect"]} sai da grade do mundo {extent}')
        if shape.row['kind'] != 'street':
            for other in water:
                if query._overlap(shape, other):
                    raise ValueError(f'{ident}: construção sobre a água ou a margem de {other.row["id"]}')
    rules = space.spatial(doc).get('constraints', {})
    if rules:
        standing = [_shape(outdoors, ident) for ident in outdoors.fields if ident not in changed]
        for shape in shapes:
            _check_rules(doc, shape, rules, standing+water)
    return _covered(doc, world, shapes)


def _check_rules(doc, shape, rules, others):
    ident = shape.row['id']
    for name, rule in sorted(rules.items()):
        margin = rule.get('clearance', 0)
        forbidden = rule.get('forbidden')
        zone = query._grown(rule['rect'], margin) if forbidden else rule['rect']
        if not query._touches(shape, zone):
            continue
        if forbidden:
            raise ValueError(f'{ident}: área proibida pela restrição {name}')
        if margin:
            for other in others:
                if (query._crosses(query._grown(shape.row['rect'], margin), other.row['rect']) and
                        query._distance(shape, other) < margin-1e-6):
                    raise ValueError(f'{ident}: a menos de {margin:g} m de {other.row["id"]}, contra a restrição {name}')
        if 'slope_max' in rule and doc.world is not None:
            _check_slope(doc.world, shape, name, rule['slope_max'])


def _check_slope(world, shape, name, limit):
    extent = space._extent(world['grid'])
    if not query._crosses(shape.row['rect'], extent):
        return
    relief = query._Relief(world, query._clip(shape.row['rect'], extent))
    for box in map(polygons.box, shape.polys):
        if query._crosses(box, extent) and not relief.allows(box, limit):
            raise ValueError(f'{shape.row["id"]}: declive acima de {limit:g} graus, contra a restrição {name}')


def _covered(doc, world, shapes):
    """IDs gerados que ficariam sob as construções; os manuais e os protegidos impedem a mudança."""
    pcg = world.get('pcg') or {}
    locked = {*pcg.get('manual', {}), *pcg.get('protected', ()), *_protected(doc)}
    found = []
    for ident, item in query._generated(world).items():
        x, _, z = item['position']
        h = max(item['radius']*item['scale'], pcg_space._MIN_RADIUS)
        area = x-h, z-h, x+h, z+h
        for shape in shapes:
            if query._crosses(area, shape.row['rect']) and any(
                    polygons.overlaps(polygons.rect(*area), poly) for poly in shape.polys):
                if ident in locked:
                    raise ValueError(f'{shape.row["id"]}: lugar ocupado por {ident}, manual ou protegido')
                found.append(ident)
                break
    return found


def _gates(outdoors):
    """Por casa jogável: ponto do portão, rua que ele alcança e construções no caminho até ela."""
    result = {}
    for ident, (x0, z0, x1, z1) in zip(outdoors.lots, outdoors.gates):
        x = (x0+x1)/2
        line = [(x, z1), (x, z0)]
        hits = [(t, road.id) for road in outdoors.streets
                for _, t, _, _ in terrain_infra.intersections(line, road.line.points)]
        # Sem rua, vale o mesmo trecho livre que o terreno exige do portão.
        reach, street = min(hits, default=(terrain_access.REACH/(z1-z0), None))
        half = terrain_ops.BODY_HALF
        path = polygons.rect(x-half, z1-reach*(z1-z0), x+half, z1)
        result[ident] = dict(id=ident, gate=[x, z1], street=street,
                             blocked=[other for other, plot in outdoors.plots.items()
                                      if other != ident and polygons.overlaps(path, plot)])
    return result


def _propose(doc, actions, *, moved=(), foundation=False):
    """Candidato conferido das operações e o relato comum: IDs, portões sem rua e itens gerados a refazer."""
    draft, created = _draft(doc, actions)
    changed = {*moved, *created}
    outdoors = neighborhood.Outdoors(draft)
    if foundation:
        space._world(doc)
    covered = _check_site(doc, outdoors, sorted(changed))
    gates = _gates(outdoors)
    for ident, row in gates.items():
        if row['blocked'] and (ident in changed or not changed.isdisjoint(row['blocked'])):
            raise ValueError(f'{ident}: portão bloqueado por {", ".join(row["blocked"])}; afaste as construções')
    streets_changed = changed & outdoors.plan.by_id.keys()
    report = dict(ids=created or list(moved), generated=covered,
                  warnings=terrain_ops.water_crossings(doc.world, outdoors, roads=streets_changed),
                  without_street=[ident for ident, row in gates.items() if ident in changed and row['street'] is None])
    return draft, report


def _create(doc, actions, foundation, **report):
    """Propostas de criação; com fundação, cada casa vai na mesma proposta que nivela o lote dela."""
    draft, checked = _propose(doc, actions, foundation=foundation)
    if not foundation:
        return dict(steps=[dict(district=dict(actions=actions))]) | checked | report
    specs = terrain_access.defaults(draft)
    roads = [action for action in actions if action['op'] == 'street']
    homes = [action for action in actions if action['op'] != 'street']
    steps = [dict(district=dict(actions=roads))] if roads else []
    # As ruas vêm antes das casas nas ações, e portanto nos IDs criados.
    for action, ident in zip(homes, checked['ids'][len(roads):]):
        steps.append(dict(district=dict(actions=[action]), world=dict(op='foundation-set', id=ident, spec=specs[ident])))
    return dict(steps=steps) | checked | report


# Bairro

def _district_create(doc, p):
    columns, rows = (_integer(value, 'blocks', 1, LOTS_MAX) for value in _pair(p, 'blocks', 'CxF'))
    lots = _integer(_need(p, 'lots'), 'lots', 1, LOTS_MAX)
    if columns*rows*lots > LOTS_MAX:
        raise ValueError(f'{columns*rows*lots} casas passam do limite de {LOTS_MAX} por comando; crie o bairro em partes')
    width = query._number(p, 'width', streets.WIDTH, *streets.RANGES['width'], 'metros')
    gap = max(query._number(p, 'gap', GAP, 0, GAP_MAX, 'metros'), SETBACK)
    template = _template(doc, p)
    x0, z0 = space.point(doc, p)
    reach = width/2+streets.SIDEWALK
    # Passo entre eixos de rua. A casa não gira: cada fileira de lotes olha para a rua ao norte dela.
    dx, dz = lots*(LOT[0]+gap)+gap+2*reach, LOT[1]+gap+SETBACK+2*reach
    xs = [x0+reach+i*dx for i in range(columns+1)]
    zs = [z0+reach+j*dz for j in range(rows+1)]
    paths = [[[xs[0], z], [xs[-1], z]] for z in zs]+[[[x, zs[0]], [x, zs[-1]]] for x in xs]
    actions = [dict(op='street', path=path, width=width) for path in paths]
    actions += [_home(template, [x+reach+gap+i*(LOT[0]+gap)-grounds._LOT_LEFT, z+reach+SETBACK-grounds._STREET])
                for z in zs[:-1] for x in xs[:-1] for i in range(lots)]
    area = [x0, z0, xs[-1]+reach, zs[-1]+reach]
    name = _text(p, 'name') if 'name' in p else None
    if name in space.spatial(doc).get('regions', {}):
        raise ValueError(f'a região {name} já existe; escolha outro --name')
    result = _create(doc, actions, _flag(p, 'foundation'), rect=area)
    if name is not None:
        result['steps'][0]['studio'] = dict(spatial=dict(regions={name: area}))
        result['region'] = name
    return result


def _district_block(doc, p):
    action = dict(op='block', prefix=_text(p, 'prefix'), position=space.point(doc, p),
                  spacing=_pair(p, 'spacing', 'LxP'), columns=_need(p, 'columns'), rows=_need(p, 'rows'),
                  seed=_need(p, 'seed'), width=p.get('width', streets.WIDTH))
    template = _template(doc, p)
    if template is not None:
        action['template'] = template
    return _create(doc, [action], False)


def _district_lot(doc, p):
    return _create(doc, [_home(None, space.point(doc, p))], _flag(p, 'foundation'))


def _known(doc, p):
    space._district(doc)
    ident = _text(p, 'id')
    if ident not in doc.buildings:
        raise ValueError(f'lote não encontrado: {ident}; consulte ./bar select buildings')
    return ident


def _stranded(doc, draft):
    """Casas que perderam a rua diante do portão entre dois estados."""
    before, after = (_gates(neighborhood.Outdoors(state)) for state in (doc, draft))
    return [ident for ident, row in after.items() if row['street'] is None and before[ident]['street'] is not None]


def _profile(doc, ident):
    """Perfil da rua. A fundação do lote segue sozinha em `editing`, na janela e no terminal."""
    spec = (doc.world or {}).get('infrastructure', {}).get(ident)
    return spec if spec is not None and spec['kind'] == 'road' else None


def _district_move(doc, p):
    ident = _known(doc, p)
    _release(doc, ident)
    action = dict(op='place', id=ident, position=space.point(doc, p))
    if 'size' in p or 'height' in p:
        if doc.buildings[ident].entities[ident].components['classification'] != 'scenery':
            raise ValueError('--size e --height só valem para construção de cenário')
        action['size'] = _volume(p)
    draft, report = _propose(doc, [action], moved=[ident])
    step = dict(district=dict(actions=[action]))
    old = _profile(doc, ident)
    if old is not None:
        # O traçado mudou: o perfil acompanha na mesma proposta e conserva modo, cotas e margem.
        fresh = terrain_access.defaults(draft)[ident]
        spec = old | {field: fresh[field] for field in ('path', 'width')}
        if spec != old:
            step['world'] = dict(op='profile-set', id=ident, spec=spec)
    return dict(steps=[step], lost_street=_stranded(doc, draft)) | report


def _district_remove(doc, p):
    ident = _known(doc, p)
    _release(doc, ident, inside=True)
    action = dict(op='remove', id=ident)
    draft, _ = _draft(doc, [action])
    step = dict(district=dict(actions=[action]))
    if _profile(doc, ident) is not None:
        step['world'] = dict(op='profile-remove', id=ident)
    # O ID volta a ficar livre: uma tag esquecida passaria para o próximo lote.
    tags = [name for name in space.spatial(doc).get('tags', {}) if district._owned(name, ident)]
    if tags:
        step['studio'] = dict(spatial=dict(tags=dict.fromkeys(tags)))
    return dict(steps=[step], ids=[ident], lost_street=_stranded(doc, draft))


# Construções

def _building_place(doc, p):
    template = _template(doc, p)
    if template is not None:
        _only('building place com --template', p, _AT | {'template', 'foundation'})
        return _create(doc, [_home(template, space.point(doc, p))], _flag(p, 'foundation'))
    if 'size' not in p:
        raise ValueError('informe --template CASA, ou --size LxP com --height; para uma casa vazia use ./bar district lot')
    _only('building place de cenário', p, _OPTIONS['building place'] - {'foundation'})
    space._district(doc)
    actions = [dict(op='create', position=space.point(doc, p), size=_volume(p), kind=p.get('kind', 'casa'))]
    look = {field: p[field] for field in _LOOK if field in p}
    if look:
        actions.append(dict(op='fields', id=district._free_id({row['id'] for row in doc.data['buildings']}), fields=look))
    return _create(doc, actions, False)


def _building_fill(doc, p):
    space._district(doc)
    template = _template(doc, p)
    if template is not None:
        _only('building fill com --template', p, {'template', 'positions', 'relative', 'foundation'})
        return _create(doc, [_home(template, at) for at in _positions(doc, p)], _flag(p, 'foundation'))
    sources = [field for field in ('prefab', 'model', 'object') if field in p]
    if len(sources) != 1:
        raise ValueError('informe um de --template, --prefab, --model ou --object')
    source = sources[0]
    allowed = {source, 'lots', 'region', 'rect', 'relative', 'position'}
    _only(f'building fill com --{source}', p, allowed | {'yaw', 'category'} if source == 'object' else allowed)
    lots, name = _lots(doc, p), _text(p, source)
    position = [float(value) for value in space._numbers(_need(p, 'position'), 3, 'position', 'X,Y,Z')]
    x, _, z = position
    if not (grounds._LOT_LEFT <= x <= grounds._LOT_RIGHT and grounds._STREET <= z <= grounds._BACK):
        raise ValueError(f'--position fica fora do lote: X de {grounds._LOT_LEFT:g} a {grounds._LOT_RIGHT:g} e '
                         f'Z de {grounds._STREET:g} a {grounds._BACK:g}')
    # O rascunho antecipa os IDs, para conferir as portas e ligar cada cópia ao prefab.
    data = deepcopy(studio.contents(doc.data))
    content, tags, created = [], {}, []
    if source == 'prefab':
        name = organize._latest(data, name)
        links = [organize._link(items) for items in data.get('spatial', {}).get('tags', {}).values()]
        copy = max((link.copy for link in links if link), default=0)
    for lot in lots:
        if source == 'object':
            item = dict(op='add', house=lot, name=name, position=position, yaw=p.get('yaw', 0))
            if 'category' in p:
                item['category'] = p['category']
            created += authoring._add(doc, data, {field: value for field, value in item.items() if field != 'op'})
        else:
            item = dict(op='instantiate' if source == 'prefab' else 'place', name=name, position=position, house=lot)
            owners = studio.arrange(doc, data, lot, {field: value for field, value in item.items() if field != 'house'})
            created += owners
            if source == 'prefab':
                copy += 1
                tags |= {owner: organize._relinked([], organize.Link(name, part, copy))
                         for part, owner in zip(data['prefabs'][name]['parts'], owners)}
        content.append(item)
    _check_passages(doc, data, created)
    step = dict(content=content)
    if tags:
        step['studio'] = dict(spatial=dict(tags=tags))
    return dict(steps=[step], ids=created, lots=lots)


def _lots(doc, p):
    """Casas jogáveis de --lots ou com a origem dentro da área, sem as protegidas."""
    if 'lots' in p:
        if p.keys() & {'region', 'rect', 'relative'}:
            raise ValueError('informe --lots ou uma área, não os dois')
        lots = organize._texts(p['lots'], 'lots')
        for lot in lots:
            works._building(doc, lot)
    else:
        if 'region' not in p and 'rect' not in p:
            raise ValueError('informe --lots, --region ou --rect')
        x0, z0, x1, z1 = space.rect(doc, p)
        lots = []
        for lot in district.homes(doc.buildings):
            x, _, z = doc.buildings[lot].entities[lot].components['position']
            if x0 <= x <= x1 and z0 <= z <= z1:
                lots.append(lot)
        if not lots:
            raise ValueError('nenhuma casa jogável tem a origem nessa área')
    if len(lots) > LOTS_MAX:
        raise ValueError(f'{len(lots)} casas passam do limite de {LOTS_MAX} por comando')
    for lot in lots:
        _release(doc, lot)
    return lots


def _check_passages(doc, data, created):
    """Recusa peça sólida no meio de uma porta ou de um arco."""
    items = studio.entities(doc, data)
    for ident in created:
        item = items[ident]
        if item['kind'] != 'asset' or not item['solid']:
            continue
        building = doc.buildings[ident.partition('/')[0]]
        base = building.entities[building.id].components['position']
        poly, (low, high) = query._model(doc, data, ident, item, neighborhood._point(item['position'], base))
        for entity in building.entities.values():
            if entity.kind not in ('door', 'arch'):
                continue
            opening = entity.components['opening']
            x, y, z = neighborhood._point(opening['center'], base)
            width, height, depth = opening['size']
            ground = y-height/2
            if low >= ground+HEADROOM or high <= ground+terrain_access.STEP_UP:
                continue
            u, v = PASSAGE if width > depth else PASSAGE[::-1]
            if polygons.overlaps(poly, polygons.rect(x-u, z-v, x+u, z+v)):
                raise ValueError(f'{ident}: a peça fecha a passagem {entity.id}; mude --position')


# Interior e acessos

def _building_interior(doc, p):
    house = _text(p, 'house')
    building = works._building(doc, house)
    if 'op' not in p and 'actions' not in p:
        _only('consulta de building interior', p, {'house'})
        sheet = construction.sheet(construction.plan(doc, house, []))
        return dict(house=house, **{name: rows for name, rows in sheet.items() if name != 'damage'})
    if 'op' in p:
        if 'actions' in p:
            raise ValueError('informe --op ou --actions, não os dois')
        actions = [{field: value for field, value in p.items() if field == 'op' or field in _FIELDS}]
    else:
        actions = p['actions']
        if not isinstance(actions, list) or not actions:
            raise ValueError('--actions deve ser uma lista não vazia de operações')
    return _rebuild(doc, house, [_operation(building, raw) for raw in actions])


def _operation(building, raw):
    """Operação completa de construção: ID com a casa, pontos em lista e o valor atual no lugar do que falta."""
    fields = works.OPERATIONS.get(raw['op']) if isinstance(raw, dict) and isinstance(raw.get('op'), str) else None
    if fields is None:
        raise ValueError(f'operação de interior desconhecida: use {", ".join(works.OPERATIONS)}')
    _only(f'building interior {raw["op"]}', raw, {'op', *fields})
    action = dict(raw)
    for field in ('id', 'name'):
        if field in action:
            action[field] = space._text(action[field], field)
    for field, count, form in (('a', 2, 'X,Z'), ('b', 2, 'X,Z'), ('rect', 4, 'X0,Z0,X1,Z1')):
        if field in action:
            action[field] = list(space._numbers(action[field], count, field, form))
    if 'id' in action and not district._owned(action['id'], building.id):
        action['id'] = f'{building.id}/{action["id"]}'
    current = _current(building, action)
    result = {'op': action['op']} | {field: action.get(field, current.get(field)) for field in fields
                                     if field in action or field in current}
    # Sem a peça não há de onde completar o que falta; a parede criada nesta chamada vem com tudo informado.
    if (action['op'] in ('opening', 'properties') and 'id' in action and not current and
            any(field not in result for field in fields)):
        raise ValueError(f'{action["id"]}: parede inexistente em {building.id}; '
                         f'consulte ./bar building interior --house {building.id}')
    return result


def _current(building, action):
    """Valores que a operação pode omitir: os da peça indicada ou os de uma divisória comum."""
    op = action['op']
    if op == 'wall':
        thickness, height = partitions.dimensions({}, building.id)
        return dict(core='wood', bearing=False, thickness=thickness, height=height)
    if op == 'switch':
        return dict(clearance=SWITCH_CLEARANCE)
    entity = building.entities.get(action.get('id'))
    if entity is None:
        return {}
    c = entity.components
    if op == 'slab' and entity.kind == 'room':
        return {field: c[field] for field in construction.SLABS}
    if entity.kind not in ('wall', 'passage'):
        return {}
    if op == 'properties':
        return dict(core=c['damage']['core'], **{field: c[field] for field in ('bearing', 'thickness', 'height')})
    if op == 'opening':
        kept = action.get('opening') == c['gapKind'] and c['gapKind'] in partitions._PARTIAL
        width = c['gapWidth'] if kept else _WINDOW_WIDTH if action.get('opening') == 'window' else DOOR_WIDTH
        return dict(center=c['gapCenter'], width=width, reverse=c['reverse'])
    return {}


def _rebuild(doc, house, actions):
    """Proposta de planta que não mexe no protegido nem isola um cômodo antes alcançado."""
    _release(doc, house)
    for action in actions:
        if 'id' in action:
            _release(doc, action['id'], inside=action['op'] == 'remove')
    before = studio.contents(doc.data)
    data = deepcopy(before)
    layout, moved = change._layout(doc, dict(house=house, actions=actions), data)
    # A parede esticada leva os móveis encostados nela.
    _hold(house, [mark for mark in _protected(doc) if district._owned(mark, house) and (mark in moved or any(
        before.get(section, {}).get(mark) != data.get(section, {}).get(mark)
        for section in ('instances', 'objects', 'lights', 'sounds', 'npcs')))])
    old, _ = _walk(construction.plan(doc, house, []))
    reached, missed = _walk(construction.plan(change._candidate(doc, layout), house, []))
    if lost := sorted(old.intersection(missed)):
        raise ValueError(f'{house}: a mudança deixa sem acesso a pé {", ".join(lost)}; abra outra passagem '
                         'na mesma chamada, com --actions')
    return dict(steps=[dict(construction=dict(house=house, actions=actions))], house=house,
                reachable=sorted(reached), unreachable=missed)


def _walk(plan):
    """IDs dos cômodos alcançados a pé desde o portão e dos que ficaram de fora, com a mecânica do jogo."""
    import occurrence_check  # Local: a caminhada carrega o preparo da cena, que as demais operações dispensam.
    x, z = _START
    walk = occurrence_check.Walkspace(plan, [(x, 0., z)])
    walk.explore(occurrence_check._cell(x, z), 0., EYE)
    pending = {}
    for entity in plan.building.entities.values():
        if entity.kind == 'room':
            x0, z0, x1, z1 = entity.components['rect']
            # Longe das bordas, para o vão da porta não contar como cômodo.
            u, v = min(.3, (x1-x0)/4), min(.3, (z1-z0)/4)
            pending[entity.id] = x0+u, z0+v, x1-u, z1-v, 3*entity.components['floor']
    reached = set()
    for cell, level in walk.states:
        x, z = occurrence_check._center(cell)
        for ident, (x0, z0, x1, z1, floor) in pending.items():
            if x0 <= x <= x1 and z0 <= z <= z1 and abs(level-floor) <= .3:
                reached.add(ident)
                del pending[ident]
                break
        if not pending:
            break
    return reached, sorted(pending)


def _building_access(doc, p):
    if 'house' not in p:
        _only('building access sem --house', p, set())
        space._district(doc)
        return dict(gates=list(_gates(neighborhood.Outdoors(doc)).values()))
    house = _text(p, 'house')
    building = works._building(doc, house)
    if 'wall' in p:
        action = {field: p[field] for field in _GAP_FIELDS if field in p}
        action.setdefault('opening', 'door')
        return _rebuild(doc, house, [_operation(building, dict(action, op='opening', id=_text(p, 'wall')))])
    _only('building access sem --wall', p, {'house'})
    reached, missed = _walk(construction.plan(doc, house, []))
    doors = [entity.id for entity in building.entities.values() if entity.kind in ('wall', 'passage') and
             entity.components['exterior'] and entity.components['gapKind'] in ('door', 'arch', 'open')]
    result = dict(house=house, exterior=doors, reachable=sorted(reached), unreachable=missed)
    if doc.neighborhood:
        result |= _gates(neighborhood.Outdoors(doc))[house]
    return result


_HANDLERS = {
    'district create': _district_create,
    'district block': _district_block,
    'district lot': _district_lot,
    'district move': _district_move,
    'district remove': _district_remove,
    'building place': _building_place,
    'building fill': _building_fill,
    'building interior': _building_interior,
    'building access': _building_access,
}
