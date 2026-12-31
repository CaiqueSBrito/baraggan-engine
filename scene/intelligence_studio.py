"""Consulta e comparação offline de fontes cognitivas validadas."""
from copy import deepcopy
import json
from math import copysign
import os
from pathlib import Path
from uuid import UUID, uuid4

import bar_tx
import blueprint
import editing
import house
import intelligence_baker as baker
import intelligence_compiler as compiler
import intelligence_document
import intelligence_jobs
import intelligence_schema
import intelligence_trial
import pack
import project
import studio
import intelligence_source as source
from intelligence_validation import profile_references
from structure import Invalid, key


_MISSING = object()


def _equal(left, right):
    if type(left) is not type(right):
        return False
    if isinstance(left, dict):
        return left.keys() == right.keys() and all(_equal(value, right[key]) for key, value in left.items())
    if isinstance(left, (list, tuple)):
        return len(left) == len(right) and all(_equal(a, b) for a, b in zip(left, right))
    if isinstance(left, float) and left == right == 0:
        return copysign(1, left) == copysign(1, right)
    return left == right


def _diff(left, right, path, result):
    if left is _MISSING and isinstance(right, dict) and right:
        left = {}
    elif right is _MISSING and isinstance(left, dict) and left:
        right = {}
    if isinstance(left, dict) and isinstance(right, dict):
        for key in sorted(left.keys() | right.keys()):
            _diff(left.get(key, _MISSING), right.get(key, _MISSING), path + [key], result)
    elif not _equal(left, right):
        result.append({'field': path, 'before': None if left is _MISSING else left,
                       'after': None if right is _MISSING else right})


def catalog():
    return [{'id': identifier, 'category': item.category, 'owner': item.owner, 'limit': item.limit}
            for identifier, item in sorted(intelligence_schema.catalog().items())]


class Library:
    def __init__(self, snapshot: tuple[bytes, bytes] | None = None):
        self._snapshot = source.read_source(source.source_files()) if snapshot is None else snapshot
        self._profiles, self._individuals, self._memory, self._migrations = source.validate_bundle(self._snapshot)

    def list_profiles(self):
        return [{'id': profile, 'individuals': sorted(individual for individual, binding in self._individuals.items()
                                                      if binding['perfil'] == profile),
                 'rules': len(self._profiles[profile]['regras']), 'incomplete': self.incomplete(profile)}
                for profile in sorted(self._profiles)]

    def incomplete(self, profile):
        """Regras da base sem execução: o motor nunca as elege."""
        return sorted(name for name, rule in self._profiles[profile]['regras'].items() if 'execucao' not in rule)

    def show_profile(self, profile: str, *, individual: str | None = None):
        if profile not in self._profiles:
            raise Invalid(profile, 'profile', 'perfil não encontrado', 'Escolha um perfil existente',
                          code='intelligence_profile_not_found')
        members = sorted(identifier for identifier, binding in self._individuals.items() if binding['perfil'] == profile)
        result = {'id': profile, 'base': self._profiles[profile], 'individuals': members}
        if individual is not None:
            if individual not in members:
                raise Invalid(individual, 'individual', 'indivíduo não vinculado ao perfil',
                              'Escolha um indivíduo vinculado ao perfil', code='intelligence_individual_not_bound')
            binding = self._individuals[individual]
            result.update(individual=individual, adjustment=binding['ajuste'],
                          effective=source.effective_profile(self._profiles[profile], binding['ajuste']),
                          voices=binding['vozes'])
        return deepcopy(result)

    def references(self, profile: str, *, individual: str | None = None):
        shown = self.show_profile(profile, individual=individual)
        data = shown['effective'] if individual is not None else shown['base']
        refs = profile_references(data)
        for field in ('acoes', 'condicoes', 'efeitos', 'conhecimento'):
            refs[field] = sorted(set(refs[field]))
        rules = []
        for identifier, rule in sorted(data['regras'].items()):
            if 'execucao' not in rule:
                continue
            target = rule['execucao']['alvo']
            kind = 'perception' if isinstance(target, dict) else ('place' if rule['acao'] == 'npc.andar' else 'line')
            rules.append({'rule': identifier, 'kind': kind, 'id': target['percepcao'] if kind == 'perception' else target})
        refs['rules'] = rules
        return refs

    def missing_links(self, profile: str, *, individual: str | None = None, places, lines):
        return [link for link in self.references(profile, individual=individual)['rules']
                if (link['kind'] == 'place' and link['id'] not in places)
                or (link['kind'] == 'line' and link['id'] not in lines)]

    def _effective(self, individual):
        if individual not in self._individuals:
            return _MISSING
        binding = self._individuals[individual]
        return (binding['perfil'], source.effective_profile(self._profiles[binding['perfil']], binding['ajuste']),
                binding['vozes'])

    def compare(self, candidate: 'Library'):
        diff = []
        for name, before, after in sorted(zip(('perfis.json', 'autorizacoes.json'), self._snapshot, candidate._snapshot)):
            if before != after:
                _diff(json.loads(before), json.loads(after), [name], diff)
        profiles = [identifier for identifier in sorted(self._profiles.keys() | candidate._profiles.keys())
                    if not _equal(self._profiles.get(identifier, _MISSING), candidate._profiles.get(identifier, _MISSING))]
        individuals = []
        rules = []
        for individual in sorted(self._individuals.keys() | candidate._individuals.keys()):
            before, after = self._effective(individual), candidate._effective(individual)
            if _equal(before, after):
                continue
            individuals.append(individual)
            old_profile = {} if before is _MISSING else before[1]
            new_profile = {} if after is _MISSING else after[1]
            old_rules, new_rules = old_profile.get('regras', {}), new_profile.get('regras', {})
            for identifier in sorted(old_rules.keys() | new_rules.keys()):
                old_rule, new_rule = old_rules.get(identifier, _MISSING), new_rules.get(identifier, _MISSING)
                changed = not _equal(old_rule, new_rule)
                if not changed:
                    objective = old_rule['objetivo']
                    changed = not _equal(old_profile['objetivos'][objective], new_profile['objetivos'][objective])
                    changed |= any(not _equal(old_profile['tracos'][trait], new_profile['tracos'][trait])
                                   for trait in old_rule['fatores'])
                    target = old_rule.get('execucao', {}).get('alvo')
                    if isinstance(target, dict) and target['percepcao'] == 'pedido_ajuda':
                        changed |= not _equal(before[2], after[2])
                if changed:
                    rules.append({'individual': individual, 'rule': identifier})
        regenerate = bool(individuals) or not _equal(self._memory, candidate._memory) or not _equal(self._migrations, candidate._migrations)
        return {'diff': diff, 'affected': {'profiles': profiles, 'individuals': individuals, 'rules': rules},
                'regenerate': ['inteligencia'] if regenerate else []}


def _invalid(field, cause='argumentos inválidos'):
    raise Invalid('inteligencia', field, cause, 'Revise a solicitação', code='invalid_intelligence_request')


def _stale():
    raise Invalid('inteligencia', 'revision', 'revisão mudou', 'Gere a prévia novamente', code='stale_revision')


def _canonical(value):
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(',', ':'), allow_nan=False).encode('utf-8')


def _invalid_receipt():
    raise Invalid('inteligencia', 'receipt', 'recibo de proposta inválido',
                  'Gere a proposta novamente', code='invalid_intelligence_proposal_receipt')


def _receipt_id(proposal):
    value = proposal.get('receipt')
    if not isinstance(value, str):
        _invalid_receipt()
    try:
        parsed = UUID(value)
    except ValueError:
        _invalid_receipt()
    if parsed.hex != value or parsed.version != 4:
        _invalid_receipt()
    return value


def _scene_stamps(path, data):
    try:
        return editing._stamps(path, data)
    except (OSError, TypeError):
        return None  # `editing.Document` explica a cena inválida.


class Studio:
    """Serviço interno de autoria e publicação explícita."""

    def __init__(self, *, author=None, scene=None, lots=None):
        if scene is not None and not isinstance(scene, Path):
            _invalid('scene')
        self.author = author
        self.scene = scene
        self.document = intelligence_document.Document()
        self.protection_path = project.BUILD / '.vigilia-history' / 'inteligencia' / 'protecao.json'
        self._lots = lots
        self._generation = None
        self._loaded_scene = None  # (caminho, documento, conteúdo, entidades), só para leitura.

    def _lot_service(self):
        if self._lots is None:
            self._lots = intelligence_jobs.Lots()
        return self._lots

    def close(self):
        if self._lots is not None:
            self._lots.close()

    def wait(self):
        return self._job(self._lot_service().wait())

    def _protections(self):
        try:
            data = json.loads(self.protection_path.read_bytes())
        except FileNotFoundError:
            return []
        except (ValueError, UnicodeError):
            _invalid('protected', 'proteções inválidas')
        if not isinstance(data, dict) or set(data) != {'version', 'selections'} or data['version'] != 1:
            _invalid('protected', 'proteções inválidas')
        selections = data['selections']
        if not isinstance(selections, list):
            _invalid('protected', 'proteções inválidas')
        seen = set()
        for entry in selections:
            if (not isinstance(entry, dict) or set(entry) != {'profile', 'individual', 'fields'}
                    or not isinstance(entry['profile'], str) or not entry['profile']
                    or (entry['individual'] is not None and
                        (not isinstance(entry['individual'], str) or not entry['individual']))):
                _invalid('protected', 'proteções inválidas')
            identity = (entry['profile'], entry['individual'])
            if identity in seen:
                _invalid('protected', 'proteções duplicadas')
            seen.add(identity)
            baker.selectors(entry['fields'], name='protected')
        return sorted(selections, key=lambda item: (item['profile'], item['individual'] or ''))

    def _scene(self):
        path = self.scene if self.scene is not None else (project.world_path() or project.PLAN)
        path = Path(path).resolve()
        loaded = self._loaded_scene
        if loaded is None or loaded[0] != path or not loaded[1]._fresh():
            self._loaded_scene = None
            data = house.read_json(path)
            if not isinstance(data, dict) or not ({'buildings', 'rooms'} & data.keys()):
                _invalid('scene', 'cena inválida')
            before = _scene_stamps(path, data)
            doc = editing.Document(path, 'buildings' in data)
            contents = studio.contents(doc.data)
            loaded = path, doc, contents, studio.validate(doc, contents)
            # Uma planta trocada durante a leitura teria a identidade nova com o conteúdo antigo.
            if before is not None and before == doc._loaded[1]:
                self._loaded_scene = loaded
        _, doc, contents, entities = loaded
        identity = os.path.relpath(path, Path(project.PLAN).resolve().parent)
        return contents, entities, _canonical([identity, studio.revision(doc)])

    def _context(self, snapshot=None):
        snapshot = self.document.read() if snapshot is None else snapshot
        library = Library(snapshot)
        protections = self._protections()
        contents, entities, scene_id = self._scene()
        revision = baker.revision((*snapshot, _canonical(protections), scene_id))
        return snapshot, library, protections, contents, entities, revision

    def _scope_subject(self, individual, contents, entities):
        npcs = contents.get('npcs', {})
        if entities.get(individual, {}).get('kind') != 'npc':
            return {'places': set(), 'lines': set(), 'individuals': set()}
        root = individual.partition('/')[0]
        places = {identifier for identifier, entity in entities.items()
                  if identifier.partition('/')[0] == root and entity.get('kind') in blueprint._LUGAR_KINDS}
        npc = npcs.get(individual, {})
        lines = {line['id'] for category in npc.get('categories', []) for line in category['lines'] if 'id' in line}
        lines.update(line['id'] for line in npc.get('uncategorized', []) if 'id' in line)
        return {'places': places, 'lines': lines, 'individuals': {individual}}

    def _shown(self, library, profile, individual):
        if not isinstance(profile, str) or profile not in library._profiles:
            _invalid('profile', 'perfil não encontrado')
        if individual is not None and (not isinstance(individual, str) or
                                       individual not in library._individuals or
                                       library._individuals[individual]['perfil'] != profile):
            _invalid('individual', 'indivíduo não vinculado ao perfil')
        return library.show_profile(profile, individual=individual)

    def _scope(self, library, profile, individual, contents, entities):
        shown = self._shown(library, profile, individual)
        members = [individual] if individual is not None else shown['individuals']
        scopes = [self._scope_subject(member, contents, entities) for member in members]
        places = set.intersection(*(scope['places'] for scope in scopes)) if scopes else set()
        lines = set.intersection(*(scope['lines'] for scope in scopes)) if scopes else set()
        return {'places': places, 'lines': lines,
                'individuals': {identifier for identifier, entity in entities.items() if entity.get('kind') == 'npc'}}

    def _selected(self, protections, profile, individual):
        fields = []
        for entry in protections:
            if entry['profile'] == profile and (entry['individual'] is None or entry['individual'] == individual):
                fields.extend(tuple(field) for field in entry['fields'])
        result = []
        for field in sorted(set(fields), key=lambda value: (len(value), value)):
            if not any(field[:len(parent)] == parent for parent in result):
                result.append(field)
        return [list(field) for field in sorted(result)]

    def _links(self, before, after, contents, entities):
        for individual in before._individuals.keys() | after._individuals.keys():
            old = before._individuals.get(individual)
            new = after._individuals.get(individual)
            if new is None:
                continue
            scope = self._scope_subject(individual, contents, entities)
            previous = set()
            if old is not None:
                previous = {(entry['rule'], entry['kind'], entry['id'])
                            for entry in before.missing_links(old['perfil'], individual=individual,
                                                              places=scope['places'], lines=scope['lines'])}
            missing = {(entry['rule'], entry['kind'], entry['id'])
                       for entry in after.missing_links(new['perfil'], individual=individual,
                                                        places=scope['places'], lines=scope['lines'])}
            if old is None or old['perfil'] != new['perfil']:
                previous = set()
                if not scope['individuals']:
                    _invalid('individual', 'indivíduo ausente da cena')
            if missing - previous:
                _invalid('references', 'vínculo fora do escopo da cena')

    def _compose(self, kind, profile, individual, changes, context):
        snapshot, before, protections, contents, entities, _ = context
        if kind in ('edit', 'generated'):
            if individual is not None and (not isinstance(individual, str) or not individual):
                _invalid('individual')
            self._shown(before, profile, individual)
            expected = {'field', 'value', 'origin'} if kind == 'generated' else {'field', 'value'}
            if not isinstance(changes, list) or any(not isinstance(item, dict) or set(item) != expected
                                                     for item in changes):
                _invalid('changes')
            fields = baker.selectors([item['field'] for item in changes], name='changes')
            if kind == 'edit':
                return baker.compose(snapshot, profile=profile, individual=individual, draft=changes,
                                     protected=fields)
            if any(item['origin'] not in ('draft', 'generated') for item in changes):
                _invalid('changes')
            draft = [{'field': item['field'], 'value': item['value']} for item in changes if item['origin'] == 'draft']
            edits = [{'field': item['field'], 'value': item['value']} for item in changes if item['origin'] == 'generated']
            protected = self._merge_protection(self._selected(protections, profile, individual),
                                               [item['field'] for item in draft])
            return baker.compose(snapshot, profile=profile, individual=individual, draft=draft, edits=edits,
                                 protected=protected)
        if kind != 'bind' or changes:
            _invalid('proposal')
        individuals = [individual] if isinstance(individual, str) else individual
        if (not isinstance(individuals, list) or not individuals or
                any(not isinstance(item, str) or not item for item in individuals) or
                len(set(individuals)) != len(individuals) or individuals != sorted(individuals)):
            _invalid('individual')
        if profile is not None and (not isinstance(profile, str) or profile not in before._profiles):
            _invalid('profile', 'perfil não encontrado')
        if any(not self._scope_subject(item, contents, entities)['individuals'] for item in individuals):
            _invalid('individual', 'indivíduo ausente da cena')
        data = json.loads(snapshot[0])
        for item in individuals:
            if profile is None:
                data['individuos'].pop(item, None)
            elif item in data['individuos']:
                data['individuos'][item]['perfil'] = profile
            else:
                data['individuos'][item] = {'perfil': profile, 'ajuste': {}}
        return baker.encode_source(data)

    @staticmethod
    def _merge_protection(existing, draft):
        paths = baker.selectors(existing, name='protected') + baker.selectors(draft, name='draft')
        result = []
        for path in sorted(set(paths), key=lambda value: (len(value), value)):
            if not any(path[:len(parent)] == parent for parent in result):
                result.append(path)
        return result

    def _candidate(self, proposal, context):
        revision = context[-1]
        if isinstance(proposal, dict) and proposal.get('kind') == 'generated':
            receipt = _receipt_id(proposal)
        else:
            receipt = None
        keys = {'format', 'kind', 'revision', 'after', 'profile', 'individual', 'changes'}
        if receipt is not None:
            keys.add('receipt')
        if (not isinstance(proposal, dict) or set(proposal) != keys or
                type(proposal['format']) is not int or proposal['format'] != 1 or
                proposal['kind'] not in ('edit', 'bind', 'generated') or not isinstance(proposal['revision'], str) or
                not isinstance(proposal['after'], str)):
            _invalid('proposal')
        if proposal['revision'] != revision:
            _stale()
        if not isinstance(proposal['changes'], list):
            if receipt is not None:
                _invalid_receipt()
            _invalid('proposal')
        if receipt is not None:
            try:
                raw = (self.protection_path.parent / 'propostas' / (receipt + '.json')).read_bytes()
                saved = json.loads(raw)
                if (not isinstance(saved, dict) or
                        set(saved) != {'version', 'project', 'revision', 'profile', 'individual', 'changes'} or
                        type(saved['version']) is not int or saved['version'] != 1 or
                        saved['project'] != editing.digest(str(project.ROOT.resolve())) or
                        saved['revision'] != revision or saved['profile'] != proposal['profile'] or
                        saved['individual'] != proposal['individual'] or
                        not isinstance(saved['changes'], list) or not saved['changes'] or
                        not proposal['changes'] or raw != _canonical(saved)):
                    _invalid_receipt()
                authorized = {_canonical(item) for item in saved['changes']}
                if any(not isinstance(item, dict) or set(item) != {'field', 'value', 'origin'}
                       for item in saved['changes'] + proposal['changes']):
                    _invalid_receipt()
                requested = [_canonical(item) for item in proposal['changes']]
                if len(set(requested)) != len(requested) or not set(requested) <= authorized:
                    _invalid_receipt()
            except (OSError, ValueError, TypeError, OverflowError, RecursionError):
                _invalid_receipt()
        return self._evaluate(proposal, context)

    def _evaluate(self, proposal, context):
        snapshot, before, _, contents, entities, _ = context
        candidate = self._compose(proposal['kind'], proposal['profile'], proposal['individual'],
                                  proposal['changes'], context)
        if baker.revision((candidate, snapshot[1])) != proposal['after']:
            _invalid('proposal', 'resultado da proposta divergente')
        after = Library((candidate, snapshot[1]))
        self._links(before, after, contents, entities)
        comparison = before.compare(after)
        if comparison['diff']:
            self.document.preview(snapshot, candidate)
        return candidate, comparison

    def _preview(self, kind, profile, individual, changes, context, receipt=None):
        snapshot, _, _, _, _, revision = context
        candidate = self._compose(kind, profile, individual, changes, context)
        proposal = {'format': 1, 'kind': kind, 'revision': revision,
                    'after': baker.revision((candidate, snapshot[1])), 'profile': profile,
                    'individual': individual, 'changes': deepcopy(changes)}
        if receipt is not None:
            proposal['receipt'] = receipt
        _, comparison = self._candidate(proposal, context)
        return {'ok': True, 'proposal': proposal, 'revision': revision, **comparison}

    def _job(self, status):
        status = deepcopy(status)
        result = status['job'].get('result')
        if result is None or 'proposal' not in result:
            return {'ok': True, **status}
        generation = self._generation
        if generation is None:
            _invalid('job', 'lote sem plano')
        try:
            context = self._context()
        except Exception:
            result.pop('proposal')
            result.update(ok=False, code='source_changed')
            status['job']['state'] = 'failed'
            return {'ok': True, **status}
        if context[-1] != generation['revision']:
            result.pop('proposal')
            result.update(ok=False, code='source_changed')
            status['job']['state'] = 'failed'
            return {'ok': True, **status}
        original = result['proposal']
        if (original['revision'] != baker.revision(context[0]) or
                original['profile'] != generation['profile'] or
                original['individual'] != generation['individual'] or
                original['draft'] != generation['draft']):
            _invalid('job', 'proposta divergente do plano')
        changes = [dict(item, origin='draft') for item in original['draft']]
        changes.extend(dict(item, origin='generated') for item in original['edits'])
        if set(tuple(item['field']) for item in original['edits']) != generation['fields']:
            _invalid('job', 'seleção divergente do plano')
        proposal = {'format': 1, 'kind': 'generated', 'revision': generation['revision'],
                    'after': original['after'], 'profile': generation['profile'],
                    'individual': generation['individual'], 'changes': changes}
        _, comparison = self._evaluate(proposal, context)
        if 'receipt' not in generation:
            with editing.authoring_lock(self.document.path.parent):
                try:
                    current = self._context()
                except Exception:
                    current = None
                if current is None or current[-1] != generation['revision']:
                    result.pop('proposal')
                    result.update(ok=False, code='source_changed')
                    status['job']['state'] = 'failed'
                    return {'ok': True, **status}
                _, comparison = self._evaluate(proposal, current)
                receipt = uuid4().hex
                folder = self.protection_path.parent / 'propostas'
                folder.mkdir(parents=True, exist_ok=True)
                record = {'version': 1, 'project': editing.digest(str(project.ROOT.resolve())),
                          'revision': generation['revision'], 'profile': generation['profile'],
                          'individual': generation['individual'], 'changes': changes}
                editing._replace(folder / (receipt + '.json'), _canonical(record))
                generation['receipt'] = receipt
        proposal['receipt'] = generation['receipt']
        result['proposal'] = proposal
        result.update(comparison)
        return {'ok': True, **status}

    def _plan_options(self, action, context):
        """Confere o pedido de geração e monta as opções comuns ao plano e à estimativa."""
        _, library, protections, contents, entities, revision = context
        profile, individual = action['profile'], action.get('individual')
        self._shown(library, profile, individual)
        if 'revision' in action and action['revision'] != revision:
            _stale()
        fields = baker.selectors(action['fields'], name='fields', allow_empty=False)
        draft = action.get('draft', [])
        if not isinstance(draft, list) or any(not isinstance(item, dict) or set(item) != {'field', 'value'}
                                              for item in draft):
            _invalid('draft')
        draft_fields = baker.selectors([item['field'] for item in draft], name='draft')
        protected = self._merge_protection(self._selected(protections, profile, individual), draft_fields)
        allowed = action['allowed']
        if not isinstance(allowed, dict):
            _invalid('allowed')
        scope = self._scope(library, profile, individual, contents, entities)
        targets = allowed.get('alvos', [])
        if not isinstance(targets, list) or any(not isinstance(target, str) for target in targets):
            _invalid('allowed.alvos')
        if not set(targets) <= scope['places'] | scope['lines'] | {'pedido_ajuda'}:
            _invalid('allowed.alvos', 'destino fora do escopo da cena')
        options = {key: action[key] for key in ('profile', 'description', 'max_cost_microusd', 'route',
                                                  'allowed', 'max_attempts', 'max_output_tokens') if key in action}
        options.update(individual=individual, fields=fields, protected=protected,
                       draft={tuple(item['field']): item['value'] for item in draft})
        return options

    def _estimate(self, action, context):
        plan = self._lot_service().estimate(self._plan_options(action, context))
        if plan.revision != baker.revision(context[0]):
            _stale()
        return {'ok': True, 'estimate': {'attempt': plan.reservation, 'maximum': plan.reservation * plan.max_attempts,
                                         'max_attempts': plan.max_attempts, 'model': plan.model}}

    def _plan(self, action, context):
        snapshot, revision = context[0], context[-1]
        options = self._plan_options(action, context)

        def guard():
            try:
                return None if self._context()[-1] == revision else 'source_changed'
            except Exception:
                return 'source_changed'

        lots = self._lot_service()
        plan = lots.plan(options, guard)
        if plan['source_revision'] != baker.revision(snapshot) or guard() is not None:
            lots.cancel()
            _stale()
        self._generation = {'revision': revision, 'profile': options['profile'], 'individual': options['individual'],
                            'draft': sorted(deepcopy(action.get('draft', [])), key=lambda item: item['field']),
                            'fields': set(options['fields'])}
        return {'ok': True, 'plan': plan}

    def _manage(self, op, action, context):
        """Cria, duplica, renomeia ou exclui um perfil, com desfazer pelo histórico da fonte."""
        snapshot, library, protections, contents, _, revision = context
        if action.get('revision', revision) != revision:
            _stale()
        profile = action['profile']
        name = None if op == 'delete' else key(profile if op == 'create' else action['name'], 'inteligencia', 'name')
        data = json.loads(snapshot[0])
        profiles, bindings = data['perfis'], data['individuos']
        if op != 'create' and (not isinstance(profile, str) or profile not in profiles):
            raise Invalid('inteligencia', 'profile', 'perfil não encontrado', 'Escolha um perfil existente',
                          code='intelligence_profile_not_found')
        if name in profiles:
            raise Invalid('inteligencia', 'name', f'já existe o perfil {name}', 'Escolha outro nome',
                          code='intelligence_profile_exists')
        if op == 'create':
            profiles[name] = {'tracos': {}, 'objetivos': {}, 'regras': {}, 'conhecimento': []}
        elif op == 'duplicate':
            profiles[name] = deepcopy(profiles[profile])
        elif op == 'rename':
            profiles[name] = profiles.pop(profile)
            for binding in bindings.values():
                if binding['perfil'] == profile:
                    binding['perfil'] = name
        else:
            users = sorted(individual for individual, binding in bindings.items() if binding['perfil'] == profile)
            if users:
                npcs = contents.get('npcs', {})
                named = ', '.join(f'{npcs[user]["name"]} ({user})' if user in npcs else user for user in users)
                raise Invalid('inteligencia', 'profile', f'o perfil {profile} está em uso por {named}',
                              'Desvincule antes de excluir', code='intelligence_profile_bound')
            del profiles[profile]
        candidate = baker.encode_source(data)
        comparison = library.compare(Library((candidate, snapshot[1])))

        def guard(current):
            if self._context(current)[-1] != revision:
                _stale()

        doc = intelligence_document.Document(guard=guard)
        history = bar_tx.commit_candidate(doc, base=snapshot, state=candidate, changes=comparison['diff'],
                                          author=self.author)
        if name is not None:
            # O nome antigo fica: desfazer a troca reencontra as proteções dele.
            kept = [entry for entry in protections if entry['profile'] != name]
            if op != 'create':
                kept += [entry | {'profile': name} for entry in protections if entry['profile'] == profile
                         and (op == 'rename' or entry['individual'] is None)]
            kept.sort(key=lambda entry: (entry['profile'], entry['individual'] or ''))
            if kept != protections:
                with editing.authoring_lock(self.document.path.parent):
                    editing._replace(self.protection_path, _canonical({'version': 1, 'selections': kept}))
        return {'ok': True, 'profile': name, 'revision': self._context()[-1], **comparison, 'history': history}

    @staticmethod
    def _public_receipt(receipt):
        return {key: value for key, value in receipt.items() if key not in ('snapshot', 'payload')}

    def request(self, action, *, trial_control=None):
        if not isinstance(action, dict) or not isinstance(action.get('op'), str):
            _invalid('op')
        op = action['op']
        specs = {
            'list': (set(), set()), 'catalog': (set(), set()), 'check': (set(), set()), 'routes': (set(), set()),
            'history': (set(), set()), 'show': ({'profile'}, {'individual'}),
            'create': ({'profile'}, {'revision'}), 'delete': ({'profile'}, {'revision'}),
            'duplicate': ({'profile', 'name'}, {'revision'}), 'rename': ({'profile', 'name'}, {'revision'}),
            'edit': ({'profile', 'changes'}, {'individual', 'revision'}),
            'bind': ({'profile', 'revision'}, {'individual', 'individuals'}),
            'protect': ({'profile', 'field', 'enabled', 'revision'}, {'individual'}),
            'compare': (set(), {'proposal', 'source'}), 'validate': (set(), {'proposal'}),
            'apply': ({'proposal'}, set()), 'undo': (set(), {'revision'}), 'redo': (set(), {'revision'}),
            'select': ({'proposal', 'fields'}, set()),
            'plan': ({'profile', 'description', 'max_cost_microusd', 'route', 'fields', 'allowed'},
                     {'individual', 'draft', 'revision', 'max_attempts', 'max_output_tokens'}),
            'estimate': ({'profile', 'description', 'route', 'fields', 'allowed'},
                         {'individual', 'draft', 'revision', 'max_attempts', 'max_output_tokens'}),
            'generate': ({'token'}, set()), 'poll': (set(), set()), 'cancel': (set(), set()),
            'bake': (set(), {'revision', 'incremental'}),
            'simulate': ({'individual', 'scenario'}, {'source', 'proposal'}),
            'replay': ({'individual', 'scenario', 'trace'}, {'source', 'proposal'}),
            'bench': ({'scenario', 'population'}, {'warmup_ticks', 'source', 'proposal'}),
            'explain': ({'individual', 'trace'}, set()),
        }
        if op not in specs:
            _invalid('op', 'operação desconhecida')
        required, optional = specs[op]
        fields = set(action) - {'op'}
        missing, extra = required - fields, fields - required - optional
        if missing or extra:
            causes = [f'faltam: {", ".join(sorted(missing))}'] if missing else []
            if extra:
                causes.append(f'não valem em {op}: {", ".join(sorted(extra))}')
            _invalid('action', '; '.join(causes))
        try:
            return self._request(op, action, trial_control=trial_control)
        except Invalid:
            raise
        except (TypeError, KeyError, ValueError, OverflowError, RecursionError):
            _invalid('action')

    def _request(self, op, action, *, trial_control=None):
        proposal = action.get('proposal')
        if isinstance(proposal, dict) and proposal.get('kind') == 'generated':
            _receipt_id(proposal)
        if trial_control is not None:
            trial_control.check()
        if op == 'catalog':
            return {'ok': True, 'capabilities': catalog()}
        if op == 'routes':
            return {'ok': True, 'routes': self._lot_service().routes()}
        if op == 'history':
            return {'ok': True, 'history': self.document.history()}
        if op == 'check':
            return {'ok': True, **compiler.check_project()}
        if op == 'generate':
            return self._job(self._lot_service().generate(action['token']))
        if op == 'poll':
            return self._job(self._lot_service().poll())
        if op == 'cancel':
            return self._job(self._lot_service().cancel())
        if op == 'explain':
            report = intelligence_trial.explain(individual=action['individual'], trace=action['trace'],
                                                control=trial_control)
            return {'ok': True, 'report': report}
        if op in ('simulate', 'replay', 'bench'):
            trial_source = action.get('source', 'approved')
            if trial_source not in ('approved', 'candidate', 'published'):
                _invalid('source')
            if ('proposal' in action) != (trial_source == 'candidate'):
                _invalid('proposal')
            scene = self.scene if self.scene is not None else (project.world_path() or project.PLAN)
            payload = None
            if trial_source == 'published':
                publication = pack.intelligence_publication()
                if not publication or publication.get('snapshot') is None or publication.get('payload') is None:
                    raise Invalid('inteligencia', 'publication', 'inteligência não publicada',
                                  'Publique a inteligência aprovada', code='intelligence_not_published')
                snapshot, payload = publication['snapshot'], publication['payload']
                context = None
            else:
                context = self._context()
                snapshot = context[0]
                if trial_source == 'candidate':
                    candidate, _ = self._candidate(action['proposal'], context)
                    snapshot = (candidate, snapshot[1])
            if trial_control is not None:
                trial_control.check()
            report = intelligence_trial.run(
                op, snapshot, scene=scene, scenario=action['scenario'], individual=action.get('individual'),
                trace=action.get('trace'), population=action.get('population'), warmup_ticks=action.get('warmup_ticks', 0),
                payload=payload, control=trial_control)
            if context is not None and self._context()[-1] != context[-1]:
                _stale()
            if trial_control is not None:
                trial_control.check()
            return {'ok': True, 'report': report}
        context = self._context()
        snapshot, library, protections, contents, entities, revision = context
        if op == 'list':
            return {'ok': True, 'profiles': library.list_profiles(), 'revision': revision,
                    'individuals': sorted(identifier for identifier, entity in entities.items()
                                          if entity.get('kind') == 'npc')}
        if op in ('create', 'duplicate', 'rename', 'delete'):
            return self._manage(op, action, context)
        if op == 'show':
            profile, individual = action['profile'], action.get('individual')
            shown = self._shown(library, profile, individual)
            scope = self._scope(library, profile, individual, contents, entities)
            return {'ok': True, **shown, 'references': library.references(profile, individual=individual),
                    'protected': self._selected(protections, profile, individual),
                    'scope': {name: sorted(values) for name, values in scope.items()},
                    'revision': revision, 'source_revision': baker.revision(snapshot),
                    'publication': {'available': True}}
        if op == 'plan':
            return self._plan(action, context)
        if op == 'estimate':
            return self._estimate(action, context)
        if op == 'bake':
            if 'revision' in action and action['revision'] != revision:
                _stale()
            if 'incremental' in action and action['incremental'] is not True:
                _invalid('incremental')
            if source.absent():
                raise Invalid('inteligencia', 'publication', 'nenhum perfil para publicar', 'Crie um perfil antes',
                              code='intelligence_source_absent')
            receipt = pack.publish_intelligence(expected=snapshot)
            return {'ok': True, 'revision': revision, 'publication': self._public_receipt(receipt),
                    'incomplete': {profile: rules for profile in sorted(library._profiles)
                                   if (rules := library.incomplete(profile))}}
        if op == 'select':
            proposal = action['proposal']
            self._candidate(proposal, context)
            if proposal['kind'] == 'bind':
                _invalid('fields', 'vínculo indivisível')
            selected = baker.selectors(action['fields'], name='fields', allow_empty=False)
            changes = proposal['changes']
            by_field = {tuple(item['field']): item for item in changes}
            if not set(selected) <= by_field.keys():
                _invalid('fields', 'seleção fora da proposta')
            return self._preview(proposal['kind'], proposal['profile'], proposal['individual'],
                                 [by_field[field] for field in selected], context, receipt=proposal.get('receipt'))
        if op == 'compare':
            comparison_source = action.get('source')
            if comparison_source not in (None, 'published'):
                _invalid('source')
            if comparison_source == 'published':
                publication = pack.intelligence_publication()
                if not publication or publication.get('snapshot') is None:
                    raise Invalid('inteligencia', 'publication', 'inteligência não publicada',
                                  'Publique a inteligência aprovada', code='intelligence_not_published')
                target = library
                proposal = action.get('proposal')
                if proposal is not None:
                    candidate, _ = self._candidate(proposal, context)
                    target = Library((candidate, snapshot[1]))
                comparison = Library(publication['snapshot']).compare(target)
                receipt = self._public_receipt(publication)
                receipt.pop('arquivo', None)
                result = {'ok': True, 'revision': revision, 'published': comparison, 'publication': receipt}
                if proposal is not None:
                    result.update(proposal=deepcopy(proposal), **library.compare(target))
                return result
            if 'proposal' not in action:
                _invalid('proposal')
        if op == 'protect':
            profile, individual = action['profile'], action.get('individual')
            self._shown(library, profile, individual)
            if type(action['enabled']) is not bool:
                _invalid('enabled')
            field = baker.selectors([action['field']], name='field', allow_empty=False)[0]
            if action['revision'] != revision:
                _stale()
            with editing.authoring_lock(self.document.path.parent):
                current = self._context()
                if current[-1] != revision:
                    _stale()
                selections = current[2]
                original = deepcopy(selections)
                entry = next((item for item in selections if item['profile'] == profile
                              and item['individual'] == individual), None)
                fields = [] if entry is None else list(entry['fields'])
                path = list(field)
                if action['enabled'] and path not in fields:
                    baker.selectors(fields + [path], name='protected')
                    fields.append(path)
                elif not action['enabled'] and path in fields:
                    fields.remove(path)
                if entry is not None:
                    selections.remove(entry)
                if fields:
                    selections.append({'profile': profile, 'individual': individual, 'fields': sorted(fields)})
                selections.sort(key=lambda item: (item['profile'], item['individual'] or ''))
                if selections != original:
                    self.protection_path.parent.mkdir(parents=True, exist_ok=True)
                    editing._replace(self.protection_path, _canonical({'version': 1, 'selections': selections}))
                revision = self._context(current[0])[-1]
            return {'ok': True, 'revision': revision, 'protected': self._selected(selections, profile, individual)}
        if op in ('edit', 'bind'):
            if 'revision' in action and action['revision'] != revision:
                _stale()
            individual = action.get('individual')
            if op == 'bind':
                if ('individual' in action) == ('individuals' in action):
                    _invalid('individual')
                if 'individuals' in action:
                    individuals = action['individuals']
                    if (not isinstance(individuals, list) or not individuals or
                            any(not isinstance(item, str) or not item for item in individuals) or
                            len(set(individuals)) != len(individuals)):
                        _invalid('individuals')
                    individual = sorted(individuals)
            return self._preview(op, action['profile'], individual, action.get('changes', []), context)
        if op == 'validate' and 'proposal' not in action:
            compiler.prepare_snapshot(snapshot)
            return {'ok': True, 'revision': revision}
        if op in ('compare', 'validate', 'apply'):
            proposal = action['proposal']
            candidate, comparison = self._candidate(proposal, context)
            result = {'ok': True, 'proposal': deepcopy(proposal), 'revision': revision, **comparison}
            if op != 'apply':
                return result
            if not comparison['diff']:
                return {**result, 'history': self.document.history()}
            def guard(current):
                fresh = self._context(current)
                if fresh[-1] != revision:
                    _stale()
                self._links(fresh[1], Library((candidate, current[1])), fresh[3], fresh[4])
            doc = intelligence_document.Document(guard=guard)
            history = bar_tx.commit_candidate(doc, base=snapshot, state=candidate,
                                               changes=comparison['diff'], author=self.author)
            return {**result, 'history': history, 'receipt': {'after': proposal['after']}}
        if action.get('revision', revision) != revision:
            _stale()
        def guard(current):
            fresh = self._context(current)
            if fresh[-1] != revision:
                _stale()
            stacks = editing.read_stacks(self.document.history_path,
                                         lambda: intelligence_document._hash(current[0]))
            if stacks[op]:
                candidate = stacks[op][-1]['text'].encode('utf-8')
                self._links(fresh[1], Library((candidate, current[1])), fresh[3], fresh[4])
        doc = intelligence_document.Document(guard=guard)
        history = doc.publish(op, author=self.author, batch={'base': snapshot})
        return {'ok': True, 'history': history}
