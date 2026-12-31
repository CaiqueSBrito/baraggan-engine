"""Leitura e validação offline de perfis e concessões individuais."""
import json
from math import isfinite
from pathlib import Path

import intelligence_schema
from intelligence_validation import native_id, profile_references, validate_profile, validate_references
from structure import Invalid, key

SOURCE_FORMAT = 3
AUTHORIZATION_FORMAT = 2
# O projeto ainda sem perfis equivale a estes documentos.
_EMPTY = (b'{"formato":3,"individuos":{},"perfis":{}}', b'{"fatos":{},"formato":2,"vozes":{}}')


def _invalid(owner, field, cause):
    raise Invalid(owner, field, cause, 'Corrija a fonte de inteligência',
                  code='invalid_intelligence_source')


def source_files() -> tuple[Path, Path]:
    directory = intelligence_schema.source_directory()
    return directory / 'perfis.json', directory / 'autorizacoes.json'


def read_source(paths: tuple[Path, Path]) -> tuple[bytes, bytes]:
    def read(path, empty):
        try:
            return path.read_bytes()
        except FileNotFoundError:
            return empty

    return read(paths[0], _EMPTY[0]), read(paths[1], _EMPTY[1])


def absent() -> bool:
    return not any(path.exists() for path in source_files())


def _decode(data, filename):
    def pairs(items):
        result = {}
        for name, value in items:
            if name in result:
                raise ValueError(f'chave duplicada: {name}')
            result[name] = value
        return result

    def constant(value):
        raise ValueError(f'constante inválida: {value}')

    try:
        return json.loads(data.decode('utf-8'), object_pairs_hook=pairs, parse_constant=constant)
    except (UnicodeDecodeError, ValueError, RecursionError) as error:
        _invalid(filename, 'json', str(error))


def _document(value, filename, fields, versions):
    if not isinstance(value, dict) or value.keys() != fields:
        _invalid(filename, 'documento', 'objeto ou campos inválidos')
    if type(value['formato']) is not int or value['formato'] not in versions:
        _invalid(filename, 'formato', 'formato de fonte inválido')


def _map(value, owner, field, *, nonempty=False, identifier_validator=key):
    if not isinstance(value, dict) or (nonempty and not value):
        _invalid(owner, field, 'mapa inválido ou vazio')
    for identifier in value:
        identifier_validator(identifier, owner, f'{field}.id')


def _adjustment(adjustment, owner):
    if not isinstance(adjustment, dict) or adjustment.keys() - {'tracos', 'objetivos', 'regras', 'conhecimento'}:
        _invalid(owner, 'ajuste', 'objeto ou campos de ajuste inválidos')
    for field in ('tracos', 'objetivos', 'regras'):
        if field in adjustment:
            _map(adjustment[field], owner, f'ajuste.{field}')
    if 'conhecimento' in adjustment and not isinstance(adjustment['conhecimento'], list):
        _invalid(owner, 'ajuste.conhecimento', 'esperada lista de IDs')


def effective_profile(profile, adjustment):
    result = profile.copy()
    for field, value in adjustment.items():
        if field == 'conhecimento':
            result[field] = value
        else:
            result[field] = profile[field] | value
    return result


def validate_memory(value, effective):
    owner = 'autorizacoes.json'
    _map(value, owner, 'memoria', nonempty=True)
    memory = {}
    for fact, policy in sorted(value.items()):
        field = f'memoria.{fact}'
        if not isinstance(policy, dict) or policy.keys() != {'sujeito', 'validade', 'importancia', 'relatos'}:
            _invalid(owner, field, 'objeto ou campos inválidos')
        subject = native_id(policy['sujeito'], owner, f'{field}.sujeito')
        for name, low, high in (('validade', 0.25, 3600), ('importancia', 0, 1)):
            number = policy[name]
            if type(number) not in (int, float) or not low <= number <= high or not isfinite(number):
                _invalid(owner, f'{field}.{name}', 'número ou faixa inválidos')
        if not any(fact in profile['conhecimento'] and subject in voices
                   for _, profile, voices in effective.values()):
            _invalid(owner, field, 'fato sem candidato a testemunha')
        reports = policy['relatos']
        if not isinstance(reports, list):
            _invalid(owner, f'{field}.relatos', 'esperada lista de pares')
        pairs = set()
        for pair in reports:
            if not isinstance(pair, list) or len(pair) != 2:
                _invalid(owner, f'{field}.relatos', 'par inválido')
            sender = native_id(pair[0], owner, f'{field}.relatos.emissor')
            recipient = native_id(pair[1], owner, f'{field}.relatos.destinatario')
            if sender not in effective or recipient not in effective or sender == recipient or (sender, recipient) in pairs:
                _invalid(owner, f'{field}.relatos', 'par duplicado, reflexivo ou não vinculado')
            pairs.add((sender, recipient))
        memory[fact] = {'sujeito': subject, 'validade': policy['validade'],
                        'importancia': policy['importancia'], 'relatos': [list(pair) for pair in sorted(pairs)]}
    return memory


def validate_migrations(value, effective, memory):
    owner, field = 'autorizacoes.json', 'migracoes'
    if not isinstance(value, dict) or value.keys() != {'individuos', 'fatos', 'perfis'}:
        _invalid(owner, field, 'campos inválidos')
    migrated = {}
    for name, available, identifier in (('individuos', effective, native_id), ('fatos', memory, key)):
        aliases = value[name]
        _map(aliases, owner, f'{field}.{name}', identifier_validator=identifier)
        targets = set()
        for old, new in aliases.items():
            identifier(new, owner, f'{field}.{name}.{old}')
            if old in available or new not in available or new in targets:
                _invalid(owner, f'{field}.{name}.{old}', 'ID anterior ativo, destino inexistente ou repetido')
            targets.add(new)
        migrated[name] = aliases
    if not isinstance(value['perfis'], list):
        _invalid(owner, f'{field}.perfis', 'esperada lista de migrações de perfil')
    profiles = set()
    for pair in value['perfis']:
        at = f'{field}.perfis'
        if not isinstance(pair, list) or len(pair) != 5:
            _invalid(owner, at, 'esperado [indivíduo, perfil anterior, revisão anterior, perfil atual, revisão atual]')
        individual, old, before, new, after = pair
        native_id(individual, owner, at)
        key(old, owner, at)
        key(new, owner, at)
        for revision in (before, after):
            if not isinstance(revision, str) or len(revision) != 64 or any(c not in '0123456789abcdef' for c in revision):
                _invalid(owner, at, 'revisão inválida')
        if (individual not in effective or effective[individual][0] != new or (old, before) == (new, after)
                or (individual, old, before) in profiles):
            _invalid(owner, at, 'migração de perfil incompatível ou repetida')
        profiles.add((individual, old, before))
    migrated['perfis'] = sorted(value['perfis'])
    if not any(migrated.values()):
        _invalid(owner, field, 'mapa vazio')
    return migrated


def validate_bundle(source: tuple[bytes, bytes]) -> tuple[dict, dict, dict | None, dict | None]:
    profiles_doc = _decode(source[0], 'perfis.json')
    grants_doc = _decode(source[1], 'autorizacoes.json')
    _document(profiles_doc, 'perfis.json', {'formato', 'perfis', 'individuos'}, (1, 2, SOURCE_FORMAT))
    grant_fields = {'formato', 'fatos'}
    if isinstance(grants_doc, dict) and grants_doc.get('formato') in (2, 3, 4):
        grant_fields.add('vozes')
        if grants_doc.get('formato') in (3, 4):
            grant_fields.add('memoria')
        if grants_doc.get('formato') == 4:
            grant_fields.add('migracoes')
    _document(grants_doc, 'autorizacoes.json', grant_fields, (1, AUTHORIZATION_FORMAT, 3, 4))
    allow_execution = profiles_doc['formato'] >= 2
    allow_perception = profiles_doc['formato'] >= 3
    subject_validator = native_id if allow_execution else key
    profiles = profiles_doc['perfis']
    individuals = profiles_doc['individuos']
    facts = grants_doc['fatos']
    voices = grants_doc.get('vozes', {})
    _map(profiles, 'perfis.json', 'perfis')
    _map(individuals, 'perfis.json', 'individuos', identifier_validator=subject_validator)
    _map(facts, 'autorizacoes.json', 'fatos', identifier_validator=subject_validator)
    if not isinstance(voices, dict):
        _invalid('autorizacoes.json', 'vozes', 'mapa inválido')
    normalized_voices = {}
    for individual, values in voices.items():
        try:
            subject_validator(individual, 'autorizacoes.json', 'vozes.id')
        except Invalid:
            _invalid('autorizacoes.json', 'vozes.id', 'identificador inválido')
        if individual not in individuals:
            _invalid('autorizacoes.json', f'vozes.{individual}', 'indivíduo não vinculado')
        if not isinstance(values, list):
            _invalid(individual, 'vozes', 'esperada lista de IDs')
        seen = set()
        for index, value in enumerate(values):
            try:
                voice = native_id(value, individual, f'vozes[{index}]')
            except Invalid:
                _invalid(individual, f'vozes[{index}]', 'identificador nativo inválido')
            if voice == individual or voice in seen:
                _invalid(individual, f'vozes[{index}]', 'voz duplicada ou autorreconhecimento')
            seen.add(voice)
        normalized_voices[individual] = sorted(seen)
    authorized = {}
    for individual, values in facts.items():
        if individual not in individuals:
            _invalid('autorizacoes.json', f'fatos.{individual}', 'indivíduo não vinculado')
        if not isinstance(values, list):
            _invalid(individual, 'fatos', 'esperada lista de IDs')
        seen = set()
        for index, value in enumerate(values):
            fact = key(value, individual, f'fatos[{index}]')
            if fact in seen:
                _invalid(individual, 'fatos', f'ID duplicado: {fact}')
            seen.add(fact)
        authorized[individual] = seen
    for identifier in sorted(profiles):
        profile = profiles[identifier]
        validate_profile(profile, owner=identifier, allow_execution=allow_execution, allow_perception=allow_perception)
        references = profile_references(profile)
        references['conhecimento'] = []
        validate_references(references, subject_id=identifier, authorized_facts={})
    effective_individuals = {}
    for individual in sorted(individuals):
        binding = individuals[individual]
        if not isinstance(binding, dict) or binding.keys() != {'perfil', 'ajuste'}:
            _invalid(individual, 'vinculo', 'objeto ou campos de vínculo inválidos')
        profile_id = key(binding['perfil'], individual, 'perfil')
        if profile_id not in profiles:
            _invalid(individual, 'perfil', f'perfil ausente: {profile_id}')
        adjustment = binding['ajuste']
        _adjustment(adjustment, individual)
        effective = effective_profile(profiles[profile_id], adjustment)
        validate_profile(effective, owner=individual, allow_execution=allow_execution, allow_perception=allow_perception)
        validate_references(profile_references(effective), subject_id=individual,
                            authorized_facts=authorized)
        effective_individuals[individual] = (profile_id, effective, normalized_voices.get(individual, []))
    individuals = {individual: binding | {'vozes': normalized_voices.get(individual, [])}
                   for individual, binding in individuals.items()}
    memory = validate_memory(grants_doc['memoria'], effective_individuals) if grants_doc['formato'] >= 3 else None
    migrations = validate_migrations(grants_doc['migracoes'], effective_individuals, memory) if grants_doc['formato'] == 4 else None
    return profiles, individuals, memory, migrations


def validate_source(source: tuple[bytes, bytes]) -> tuple[dict, dict]:
    profiles, individuals, _, _ = validate_bundle(source)
    return profiles, individuals
