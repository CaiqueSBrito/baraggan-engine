"""Comandos `protect`, `tag`, `layer`, `constraint` e `prefab` do BAR CLI.

As mudanças devolvem {steps: [propostas de change]} com os IDs já resolvidos e nunca gravam.
Cada cópia posta por `prefab place` leva a tag reservada `prefab/<definição>/<peça>/<cópia>`: é ela que liga
a cópia à definição de origem. `prefab update` grava uma definição nova (`nome@2`, `nome@3`...) e conserva a
anterior, que serve de base para separar o ajuste local do valor herdado.
"""
from copy import deepcopy
from math import isclose
from typing import NamedTuple

import authoring
import bar_cmd_query
import bar_cmd_space
import studio
import terrain_ops

LINK = 'prefab'
TOLERANCE = 1e-6  # Diferença numérica, em metros, graus ou fator, que não conta como ajuste local.
_IDS = '--ids ID,ID ou lista JSON; sem --ids, usa a seleção do agente'
COMMANDS = {
    'protect selected': f'Proteger objetos contra regeneração e atualização de prefab: {_IDS}',
    'unprotect selected': f'Retirar a proteção: {_IDS}',
    'tag add': f'Acrescentar tags: --tag TEXTO ou lista JSON; {_IDS}. O prefixo {LINK}/ é reservado',
    'tag remove': f'Retirar tags: --tag TEXTO ou lista JSON; {_IDS}',
    'layer hide': 'Tirar uma camada do desenho (editor e jogo preparado) e das seleções, sem apagar os elementos nem '
                  f'desligar colisão: --layer {"|".join(bar_cmd_space.HIDEABLE)}. terrain é o chão desenhado (as camadas de '
                  'relevo se ligam com layer enable); gameplay tira o corpo dos NPCs; luzes não têm malha',
    'layer show': 'Voltar a desenhar e selecionar uma camada oculta: --layer NOME',
    'layer add': 'Criar uma camada de acabamento habilitada: --layer ID',
    'layer enable': 'Ligar ou desligar uma camada de terreno, com efeito no relevo: --layer ID; '
                    '--enabled true|false (padrão true)',
    'constraint set': 'Criar ou ajustar uma restrição de área: --name NOME; --region NOME ou --rect X0,Z0,X1,Z1 (m, '
                      'obrigatório ao criar; --relative desloca o retângulo) e ao menos um de '
                      f'--slope-max 0 a {bar_cmd_space.SLOPE_MAX} (graus), --clearance a partir de 0 (m), '
                      '--forbidden true|false. Só muda os campos informados',
    'constraint remove': 'Remover uma restrição: --name NOME',
    'prefab create': f'Guardar modelos de uma mesma casa como prefab: --name NOME, sem / nem @; {_IDS}. '
                     'O primeiro ID é a origem',
    'prefab place': 'Pôr uma cópia ligada ao prefab: --name NOME; --house CASA; --at X,Z (m globais) e, opcional, '
                    '--relative REGIÃO|ID|X,Z; --height Y (m globais; padrão: altura do terreno no ponto)',
    'prefab update': f'Redefinir o prefab pelos modelos indicados e atualizar as cópias de prefab place: --name NOME; '
                     f'{_IDS}. Conserva ajustes locais e cópias com peça protegida',
}
_OPTIONS = {
    'protect selected': {'ids'},
    'unprotect selected': {'ids'},
    'tag add': {'ids', 'tag'},
    'tag remove': {'ids', 'tag'},
    'layer hide': {'layer'},
    'layer show': {'layer'},
    'layer enable': {'layer', 'enabled'},
    'layer add': {'layer'},
    'constraint set': {'name', 'region', 'rect', 'relative', 'slope_max', 'clearance', 'forbidden'},
    'constraint remove': {'name'},
    'prefab create': {'name', 'ids'},
    'prefab place': {'name', 'house', 'at', 'relative', 'height'},
    'prefab update': {'name', 'ids'},
}


class Link(NamedTuple):
    """Ligação de uma peça posta no mundo com a definição de prefab que a gerou."""
    definition: str
    part: str
    copy: int


def execute(doc, name, p):
    if name not in COMMANDS:
        raise ValueError(f'comando desconhecido: {name}')
    extra = sorted(p.keys() - _OPTIONS[name] - bar_cmd_space._SHARED)
    if extra:
        raise ValueError(f'{name}: opções desconhecidas: {", ".join("--" + item.replace("_", "-") for item in extra)}')
    return _HANDLERS[name](doc, p)


def _text(p, field):
    if field not in p:
        raise ValueError(f'informe --{field}')
    return bar_cmd_space._text(p[field], field)


def _texts(value, field):
    """Lista de textos sem repetição, na ordem dada; o terminal lê nomes só com dígitos como número."""
    if isinstance(value, str):
        value = [item.strip() for item in value.split(',')]
    elif type(value) is int:
        value = [value]
    if not isinstance(value, list) or not value:
        raise ValueError(f'--{field} deve ser um texto ou uma lista não vazia')
    return list(dict.fromkeys(bar_cmd_space._text(item, field) for item in value))


def _targets(doc, p):
    if 'ids' in p:
        return _texts(p['ids'], 'ids')
    # A seleção corrente fica fora do mundo e da revisão: não serve a uma receita nem a um pedido conferido.
    if p.get('batch'):
        raise ValueError('num lote, informe --ids: a seleção corrente não faz parte da receita')
    if p.get('revision') is not None and not p.get('preview'):
        raise ValueError('com --revision, informe --ids ou aplique a proposta da prévia com ./bar apply --proposal')
    ids = list(dict.fromkeys(bar_cmd_query.selected(doc, p)))
    if not ids:
        raise ValueError('seleção vazia: use ./bar select ou informe --ids')
    return ids


def _known(doc, ids, recorded=()):
    """Recusa IDs fora da cena. `recorded` traz os que já têm metadado e podem ser limpos mesmo sem o objeto."""
    missing = set(ids) - set(recorded)
    if missing:
        missing -= {item['id'] for item in bar_cmd_query.objects(doc)}
    if missing:
        raise ValueError(f'objetos não encontrados: {", ".join(sorted(missing))}')


def _spatial(section, patch):
    return dict(studio=dict(spatial={section: patch}))


# Proteção

def _protect(doc, p):
    ids = _targets(doc, p)
    _known(doc, ids)
    return _protection(doc, ids, True)


def _unprotect(doc, p):
    ids = _targets(doc, p)
    _known(doc, ids, bar_cmd_space.spatial(doc).get('protected', {}))
    return _protection(doc, ids, False)


def _protection(doc, ids, enabled):
    pcg = (doc.world or {}).get('pcg') or {}
    results, locked = pcg.get('results', {}), set(pcg.get('protected', ()))
    recorded = bar_cmd_space.spatial(doc).get('protected', {})
    steps, patch, changed = [], {}, []
    for ident in ids:
        generated = ident in results and (ident in locked) != enabled
        if generated:
            steps.append(dict(world=dict(op='protect', id=ident, enabled=enabled)))
        # O resultado gerado é protegido só no PCG; o mapa espacial guarda os demais objetos.
        manual = ident not in results and recorded.get(ident) is not True if enabled else ident in recorded
        if manual:
            patch[ident] = True if enabled else None
        if generated or manual:
            changed.append(ident)
    if patch:
        steps.append(_spatial('protected', patch))
    if not steps:
        raise ValueError('os objetos já estão protegidos' if enabled else 'os objetos não estão protegidos')
    return dict(steps=steps, ids=ids, changed=changed)


# Tags e camadas

def _tags(p):
    if 'tag' not in p:
        raise ValueError('informe --tag')
    tags = _texts(p['tag'], 'tag')
    if any(tag.startswith(f'{LINK}/') for tag in tags):
        raise ValueError(f'o prefixo {LINK}/ é reservado às cópias de prefab')
    return tags


def _tag_add(doc, p):
    tags, ids = _tags(p), _targets(doc, p)
    _known(doc, ids)
    current = bar_cmd_space.spatial(doc).get('tags', {})
    patch = {}
    for ident in ids:
        owned = current.get(ident, [])
        if added := [tag for tag in tags if tag not in owned]:
            patch[ident] = [*owned, *added]
    if not patch:
        raise ValueError('os objetos já têm essas tags')
    return dict(steps=[_spatial('tags', patch)], ids=ids, changed=list(patch))


def _tag_remove(doc, p):
    tags, ids = _tags(p), _targets(doc, p)
    current = bar_cmd_space.spatial(doc).get('tags', {})
    _known(doc, ids, current)
    patch = {}
    for ident in ids:
        owned = current.get(ident, [])
        kept = [tag for tag in owned if tag not in tags]
        if kept != owned:
            patch[ident] = kept or None
    if not patch:
        raise ValueError('nenhum dos objetos tem essas tags')
    return dict(steps=[_spatial('tags', patch)], ids=ids, changed=list(patch))


def _layer_hide(doc, p):
    layer = _text(p, 'layer')
    if bar_cmd_space.spatial(doc).get('hidden', {}).get(layer):
        raise ValueError(f'camada já oculta: {layer}')
    if layer == 'lights':
        raise ValueError('a camada lights não pode ser ocultada: luz não tem malha, e apagá-la mudaria a iluminação e '
                         'o jogo; as luminárias são das camadas buildings e objects')
    if layer != 'terrain':  # O chão não é um elemento da cena: existe em todo bairro.
        layers = {item['layer'] for item in bar_cmd_query.objects(doc)}
        if layer not in layers:
            raise ValueError(f'camada sem objetos: {layer}; camadas da cena: {", ".join(sorted(layers)) or "nenhuma"}')
    if layer == 'gameplay' and not any(npc.get('model') for npc in studio.contents(doc.data).get('npcs', {}).values()):
        raise ValueError('a camada gameplay desta cena não tem corpo de NPC: sons, marcadores e regras não têm malha')
    return dict(steps=[_spatial('hidden', {layer: True})], layer=layer, hidden=True)


def _layer_show(doc, p):
    layer = _text(p, 'layer')
    if not bar_cmd_space.spatial(doc).get('hidden', {}).get(layer):
        raise ValueError(f'camada não está oculta: {layer}')
    return dict(steps=[_spatial('hidden', {layer: None})], layer=layer, hidden=False)


def _layer_enable(doc, p):
    layer, enabled = _text(p, 'layer'), p.get('enabled', True)
    return dict(steps=[dict(world=dict(op='layer-set', layer=layer, enabled=enabled))], layer=layer, enabled=enabled)


def _layer_add(doc, p):
    layer = _text(p, 'layer')
    return dict(layer=layer, steps=[dict(world=dict(op='finish-add', layer=layer))])


# Restrições

def _constraint_set(doc, p):
    name = _text(p, 'name')
    current = bar_cmd_space.spatial(doc).get('constraints', {}).get(name)
    patch = {field: p[field] for field in ('slope_max', 'clearance', 'forbidden') if field in p}
    if 'region' in p or 'rect' in p:
        patch['rect'] = bar_cmd_space.rect(doc, p)
    elif 'relative' in p:
        raise ValueError('--relative só vale com --rect')
    elif current is None:
        # Sem área, a leitura comum devolveria a grade inteira: uma restrição assim precisa ser explícita.
        raise ValueError('informe --region ou --rect para criar a restrição')
    if not patch:
        raise ValueError('informe ao menos um campo da restrição')
    return dict(steps=[_spatial('constraints', {name: patch})], name=name)


def _constraint_remove(doc, p):
    name = _text(p, 'name')
    if name not in bar_cmd_space.spatial(doc).get('constraints', {}):
        raise ValueError(f'restrição não encontrada: {name}')
    return dict(steps=[_spatial('constraints', {name: None})], name=name)


# Prefabs

def _versioned(definition):
    """Nome público e versão de uma definição: `cerca` é a primeira e `cerca@3`, a terceira."""
    stem, mark, number = definition.rpartition('@')
    return (stem, int(number)) if mark and number.isdecimal() else (definition, 1)


def _latest(data, name):
    found = [definition for definition in data['prefabs'] if _versioned(definition)[0] == name]
    if not found:
        raise ValueError(f'prefab não encontrado: {name}')
    return max(found, key=lambda definition: _versioned(definition)[1])


def _link(tags):
    for tag in tags:
        fields = tag.split('/')
        if len(fields) == 4 and fields[0] == LINK and fields[3].isdecimal():
            return Link(fields[1], fields[2], int(fields[3]))
    return None


def _relinked(tags, link=None):
    """Tags do autor mais a ligação dada; None quando não sobra nenhuma."""
    kept = [tag for tag in tags if not tag.startswith(f'{LINK}/')]
    if link is not None:
        kept.append(f'{LINK}/{link.definition}/{link.part}/{link.copy}')
    return kept or None


def _prefab_create(doc, p):
    name, ids = _text(p, 'name'), _targets(doc, p)
    if '@' in name:
        raise ValueError('o nome do prefab não pode ter @, reservado às versões')
    house = authoring._house_of(doc, ids[0])
    return dict(steps=[dict(content=[dict(op='prefab', house=house, name=name, selection=ids)])], prefab=name, ids=ids)


def _prefab_place(doc, p):
    name, house = _text(p, 'name'), _text(p, 'house')
    if house not in doc.buildings:
        raise ValueError(f'casa não encontrada: {house}')
    data = deepcopy(studio.contents(doc.data))
    definition = _latest(data, name)
    x, z = bar_cmd_space.point(doc, p)
    height = p.get('height')
    if height is None:
        height = _ground(doc, x, z)
    elif type(height) not in (int, float):
        raise ValueError('--height deve ser um número em metros')
    # As peças guardam a posição em relação à casa dona.
    base = doc.buildings[house].entities[house].components['position']
    position = [x - base[0], height - base[1], z - base[2]]
    action = dict(op='instantiate', name=definition, position=position)
    # O rascunho antecipa os IDs para a ligação entrar na mesma proposta.
    created = studio.arrange(doc, data, house, action)
    links = [_link(tags) for tags in data.get('spatial', {}).get('tags', {}).values()]
    number = 1 + max((link.copy for link in links if link), default=0)
    tags = {owner: _relinked([], Link(definition, part, number))
            for part, owner in zip(data['prefabs'][definition]['parts'], created)}
    return dict(steps=[dict(content=[dict(action, house=house)]) | _spatial('tags', tags)],
                prefab=name, definition=definition, ids=created, position=[x, height, z])


def _ground(doc, x, z):
    if doc.world is None or not doc.world['enabled']:
        return 0.
    surface = terrain_ops.sample(doc.world, x, z)
    if surface is None:
        raise ValueError('ponto fora do terreno: informe --height ou outro --at')
    return surface.height


def _same(a, b):
    if type(a) in (int, float) and type(b) in (int, float):
        return isclose(a, b, rel_tol=0, abs_tol=TOLERANCE)
    if isinstance(a, dict) and isinstance(b, dict):
        return a.keys() == b.keys() and all(_same(value, b[key]) for key, value in a.items())
    if isinstance(a, (list, tuple)) and isinstance(b, (list, tuple)):
        return len(a) == len(b) and all(map(_same, a, b))
    return type(a) is type(b) and a == b


def _merge(base, mine, new, path=''):
    """Remendo que leva `mine` ao valor novo onde o autor não mexeu, e os campos em que o ajuste local ficou."""
    patch, kept = {}, []
    for field in sorted(base.keys() | new.keys()):
        old, local, target = base.get(field), mine.get(field), new.get(field)
        if _same(old, target) or _same(local, target):
            continue
        if isinstance(old, dict) and isinstance(local, dict) and isinstance(target, dict):
            inner, held = _merge(old, local, target, f'{path}{field}.')
            if inner:
                patch[field] = inner
            kept += held
        elif _same(local, old):
            patch[field] = deepcopy(target)
        else:
            kept.append(path + field)
    return patch, kept


def _sum(a, b):
    return [x + y for x, y in zip(a, b)]


def _offset(pairs):
    """Deslocamento comum à maioria dos pares de posição; no empate vale o primeiro, que é a origem do prefab."""
    gaps = [[a - b for a, b in zip(first, second)] for first, second in pairs]
    return max(gaps, key=lambda gap: sum(_same(gap, other) for other in gaps), default=[0., 0., 0.])


def _match(sources, links, definition, old, new):
    """Peça nova -> peça antiga: pela ligação do modelo de origem ou, sem ela, por número e recurso iguais."""
    match = {}
    for part, owner in sources.items():
        link = links.get(owner)
        if link and link.definition == definition and link.part in old['parts'] and link.part not in match.values():
            match[part] = link.part
    for part, item in new['parts'].items():
        known = old['parts'].get(part)
        if part not in match and known and part not in match.values() and known['resource'] == item['resource']:
            match[part] = part
    return match


def _names(owners):
    """Nomes locais de prefab -> IDs da cópia, com as luzes montadas nas peças."""
    names = {f'local/{part}': owner for part, owner in owners.items()}
    return names | {f'{local}/light': f'{owner}/light' for local, owner in names.items()}


def _bound(prefab, part, names):
    """Vínculo da peça com os alvos da cópia; alvo ausente vira None. Devolve None se a peça não tem vínculo."""
    binding = prefab['bindings'].get(f'local/{part}')
    if binding is None:
        return None
    return binding | dict(refs={key: names.get(target) for key, target in binding['refs'].items()})


class _Update:
    """Remendos acumulados sobre as cópias enquanto `prefab update` percorre os grupos."""

    def __init__(self, data, definition, new):
        self.data, self.definition, self.new = data, definition, new
        self.tags = data.get('spatial', {}).get('tags', {})
        self.instances = data['instances']
        self.taken = set(self.instances)
        self.patches = dict(instances={}, devices={}, acoustics={})
        self.retagged, self.bindings = {}, {}
        self.removed, self.created, self.kept, self.conflicts = [], [], [], []

    def link(self, owner, part, number):
        self.retagged[owner] = _relinked(self.tags.get(owner, []), Link(self.definition, part, number))

    def copy(self, number, members, old, match):
        """Atualiza uma cópia; `members` liga peça antiga a ID e omite as peças que o autor apagou."""
        parts, fresh = old['parts'], self.new['parts']
        placed = _offset([(self.instances[owner]['position'], parts[part]['position'])
                          for part, owner in members.items()])
        # A origem da definição nova pode ser outra peça; o ajuste mantém as peças iguais no mesmo lugar.
        shift = _offset([(parts[before]['position'], fresh[part]['position'])
                         for part, before in sorted(match.items(), key=lambda pair: int(pair[1]))])
        root = next(iter(members.values())).partition('/')[0]
        owners = {}
        for part, item in fresh.items():
            target = item | dict(position=_sum(_sum(item['position'], shift), placed))
            before = match.get(part)
            if before is None:
                owner, _ = studio._next_instance_id(root, self.taken)
                self.taken.add(owner)
                self.created.append(owner)
                self.patches['instances'][owner] = deepcopy(target)
            elif before in members:
                owner = members[before]
                base = parts[before] | dict(position=_sum(parts[before]['position'], placed))
                self.fields(owner, base, target)
            else:
                continue
            owners[part] = owner
            for section in ('devices', 'acoustics'):
                self.value(section, owner, old.get(section, {}).get(before), self.new.get(section, {}).get(part))
            self.link(owner, part, number)
        names, renamed = _names(members), _names(owners)
        for part, owner in owners.items():
            self.binding(owner, _bound(old, match.get(part), names), _bound(self.new, part, renamed))
        for part, owner in members.items():
            if part not in match.values():
                self.drop(owner, part, old, placed, names)

    def fields(self, owner, base, target):
        patch, kept = _merge(base, self.instances[owner], target)
        if patch.get('light', self) is None and studio._override(self.data, f'{owner}/light'):
            # A luz recebeu ajuste no editor: apagá-la descartaria o trabalho do autor.
            del patch['light']
            kept.append('light')
        if patch:
            self.patches['instances'][owner] = patch
        if kept:
            self.kept.append(dict(id=owner, fields=kept))

    def value(self, section, owner, old, target):
        local = self.data.get(section, {}).get(owner)
        if old == target or local == target:
            return
        if local == old:
            self.patches[section][owner] = target
        else:
            self.kept.append(dict(id=owner, fields=[section]))

    def binding(self, owner, old, target):
        local = self.data['bindings'].get(owner)
        if _same(old, target) or _same(local, target):
            return
        if not _same(local, old):
            self.kept.append(dict(id=owner, fields=['binding']))
        elif target is None:
            self.conflicts.append(dict(id=owner, cause='a definição nova não tem blueprint; retire o vínculo no editor'))
        elif None in target['refs'].values():
            self.conflicts.append(dict(id=owner, cause='o blueprint novo usa uma peça ausente nesta cópia'))
        else:
            self.bindings[owner] = deepcopy(target)

    def drop(self, owner, part, old, placed, names):
        """Apaga a peça que saiu da definição só se o autor não a alterou; alterada, vira objeto solto."""
        base = old['parts'][part] | dict(position=_sum(old['parts'][part]['position'], placed))
        intact = (_same(self.instances[owner], base)
                  and all(self.data.get(section, {}).get(owner) == old.get(section, {}).get(part)
                          for section in ('devices', 'acoustics'))
                  and _same(self.data['bindings'].get(owner), _bound(old, part, names))
                  and not studio._override(self.data, f'{owner}/light'))
        if intact:
            self.removed.append(owner)
            self.retagged[owner] = None
        else:
            self.retagged[owner] = _relinked(self.tags[owner])
            self.kept.append(dict(id=owner, fields=['removed']))


def _prefab_update(doc, p):
    name, ids = _text(p, 'name'), _targets(doc, p)
    data = studio.contents(doc.data)
    latest = _latest(data, name)
    items = studio.entities(doc, data)
    for owner in ids:
        if items.get(owner, {}).get('kind') != 'asset':
            raise ValueError(f'modelo não encontrado para prefab: {owner}')
    house = authoring._house_of(doc, ids[0])
    definition = f'{name}@{_versioned(latest)[1] + 1}'
    action = dict(op='prefab', name=definition, selection=ids)
    draft = deepcopy(data)
    studio.arrange(doc, draft, house, action)
    new = draft['prefabs'][definition]
    content = [dict(action, house=house)]
    if _same(new, data['prefabs'][latest]):
        # Definição igual: só leva à versão atual as cópias que ficaram para trás.
        definition, content = latest, []
    state = _Update(data, definition, new)
    sources = dict(zip(new['parts'], ids))
    links = {owner: link for owner, tags in state.tags.items() if owner in data['instances'] and (link := _link(tags))}
    origin = _origin(ids, links, name)
    groups = {}
    for owner, link in links.items():
        old = data['prefabs'].get(link.definition)
        if (old is None or link.part not in old['parts'] or _versioned(link.definition)[0] != name
                or link.definition == definition or owner in ids and link.copy != origin):
            continue
        groups.setdefault((link.copy, link.definition), {})[link.part] = owner
    protected = bar_cmd_space.spatial(doc).get('protected', {})
    skipped, updated = [], 0
    for (number, version), found in sorted(groups.items()):
        old = data['prefabs'][version]
        members = {part: found[part] for part in sorted(found, key=int)}
        if number == origin:
            # A cópia de origem já é a definição nova: só troca a ligação, e o que ficou de fora vira objeto solto.
            for owner in members.values():
                if owner not in ids:
                    state.retagged[owner] = _relinked(state.tags[owner])
                    state.kept.append(dict(id=owner, fields=['removed']))
            for part, owner in sources.items():
                if owner in data['instances']:
                    state.link(owner, part, number)
        elif held := [owner for owner in members.values() if protected.get(owner)]:
            skipped.append(dict(ids=list(members.values()), protected=held))
            continue
        else:
            state.copy(number, members, old, _match(sources, links, version, old, new))
        updated += 1
    return dict(steps=_update_steps(state, content), prefab=name, definition=definition, ids=ids, copies=updated,
                added=state.created, removed=state.removed, kept=state.kept, skipped=skipped, conflicts=state.conflicts)


def _origin(ids, links, name):
    """Número da cópia de onde vem a seleção; None quando ela não parte de uma cópia deste prefab."""
    return next((links[owner].copy for owner in ids
                 if owner in links and _versioned(links[owner].definition)[0] == name), None)


def _update_steps(state, content):
    """Primeiro a definição e os remendos; depois as remoções, quando nenhum vínculo atualizado usa mais as peças."""
    sections = {section: patch for section, patch in state.patches.items() if patch}
    tags = {owner: value for owner, value in state.retagged.items() if owner not in state.removed}
    if tags:
        sections['spatial'] = dict(tags=tags)
    first = {}
    if content:
        first['content'] = content
    if sections:
        first['studio'] = sections
    if state.bindings:
        first['blueprint'] = dict(bindings=state.bindings)
    steps = [first] if first else []
    if state.removed:
        steps.append(dict(content=[dict(op='remove', id=owner) for owner in state.removed])
                     | _spatial('tags', {owner: None for owner in state.removed}))
    if not steps:
        raise ValueError('o prefab e suas cópias já estão atualizados')
    return steps


_HANDLERS = {
    'protect selected': _protect,
    'unprotect selected': _unprotect,
    'tag add': _tag_add,
    'tag remove': _tag_remove,
    'layer hide': _layer_hide,
    'layer show': _layer_show,
    'layer enable': _layer_enable,
    'layer add': _layer_add,
    'constraint set': _constraint_set,
    'constraint remove': _constraint_remove,
    'prefab create': _prefab_create,
    'prefab place': _prefab_place,
    'prefab update': _prefab_update,
}
