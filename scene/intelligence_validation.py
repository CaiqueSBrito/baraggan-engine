"""Validação de referências e conhecimento inicial por indivíduo."""
from math import isfinite
import re
from typing import AbstractSet, Mapping

import blueprint
import intelligence_schema
from structure import Invalid, key

_FIELDS = frozenset(('formato', 'acoes', 'condicoes', 'efeitos', 'conhecimento'))
_CLOCK = re.compile(r'(?:[01][0-9]|2[0-3]):[0-5][0-9]')
_CATEGORIES = ('acoes', 'condicoes', 'efeitos')


def _invalid(owner, field, cause):
    raise Invalid(owner, field, cause, 'Corrija a fonte de inteligência',
                  code='invalid_intelligence_source')


def native_id(value, owner, field='id') -> str:
    if not isinstance(value, str) or '\\' in value or any(ord(c) < 32 or ord(c) == 127 for c in value):
        _invalid(owner, field, 'identificador nativo inválido')
    try:
        value.encode('utf-8')
    except UnicodeEncodeError:
        _invalid(owner, field, 'identificador nativo não é UTF-8')
    for segment in value.split('/'):
        key(segment, owner, field)
        if segment in ('.', '..'):
            _invalid(owner, field, 'segmento de identificador inválido')
    return value


def _object(value, owner, field, fields=None):
    if not isinstance(value, dict) or (fields is not None and value.keys() != fields):
        _invalid(owner, field, 'objeto ou campos inválidos')


def _ids(value, owner, field):
    if not isinstance(value, list):
        _invalid(owner, field, 'esperada lista de IDs')
    seen = set()
    for index, item in enumerate(value):
        identifier = key(item, owner, f'{field}[{index}]')
        if identifier in seen:
            _invalid(owner, field, f'ID duplicado: {identifier}')
        seen.add(identifier)


def _bounded(value, owner, field, low, high, *, integer=False):
    types = (int,) if integer else (int, float)
    if type(value) not in types or not low <= value <= high or not isfinite(value):
        _invalid(owner, field, 'número ou faixa inválidos')


def clock_minutes(value, owner, field) -> int:
    """Minutos desde a meia-noite de um horário "HH:MM"."""
    if not isinstance(value, str) or not _CLOCK.fullmatch(value):
        _invalid(owner, field, 'horário inválido; use HH:MM')
    return int(value[:2]) * 60 + int(value[3:])


def validate_profile(profile: object, *, owner: str, allow_execution=True, allow_perception=True) -> None:
    _object(profile, owner, 'perfil', {'tracos', 'objetivos', 'regras', 'conhecimento'})
    for field in ('tracos', 'objetivos', 'regras'):
        _object(profile[field], owner, field)
        for identifier in profile[field]:
            key(identifier, owner, f'{field}.id')
    for identifier, value in profile['tracos'].items():
        _bounded(value, owner, f'tracos.{identifier}', -1, 1)
    for identifier, value in profile['objetivos'].items():
        _bounded(value, owner, f'objetivos.{identifier}', -32768, 32767, integer=True)
    _ids(profile['conhecimento'], owner, 'conhecimento')
    for identifier, rule in profile['regras'].items():
        field = f'regras.{identifier}'
        required = {'acao', 'objetivo', 'prioridade', 'condicoes', 'efeitos', 'fatores'}
        _object(rule, owner, field)
        if rule.keys() != required and not (allow_execution and rule.keys() == required | {'execucao'}):
            _invalid(owner, field, 'objeto ou campos inválidos')
        key(rule['acao'], owner, f'{field}.acao')
        objective = key(rule['objetivo'], owner, f'{field}.objetivo')
        if objective not in profile['objetivos']:
            _invalid(owner, f'{field}.objetivo', f'objetivo local ausente: {objective}')
        _bounded(rule['prioridade'], owner, f'{field}.prioridade', -32768, 32767, integer=True)
        for category in ('condicoes', 'efeitos'):
            _ids(rule[category], owner, f'{field}.{category}')
        if 'execucao' in rule:
            execution = rule['execucao']
            _object(execution, owner, f'{field}.execucao')
            timing = {'horario', 'permanencia'} if allow_perception else set()
            if execution.keys() - timing != {'alvo', 'ritmo', 'expressao'}:
                _invalid(owner, f'{field}.execucao', 'objeto ou campos inválidos')
            if ('horario' in execution) != (allow_perception and 'relogio.entre' in rule['condicoes']):
                _invalid(owner, f'{field}.execucao.horario', 'horário e condição relogio.entre andam juntos')
            if 'horario' in execution:
                _object(execution['horario'], owner, f'{field}.execucao.horario', {'de', 'ate'})
                for end in ('de', 'ate'):
                    clock_minutes(execution['horario'][end], owner, f'{field}.execucao.horario.{end}')
            if 'permanencia' in execution:
                if rule['acao'] != 'npc.andar':
                    _invalid(owner, f'{field}.execucao.permanencia', 'só npc.andar admite permanência')
                _bounded(execution['permanencia'], owner, f'{field}.execucao.permanencia', 0.25, 720)
            if rule['acao'] == 'npc.andar':
                target = execution['alvo']
                target_field = f'{field}.execucao.alvo'
                if isinstance(target, dict):
                    if not allow_perception or target.keys() != {'percepcao', 'validade'} or target['percepcao'] != 'pedido_ajuda':
                        _invalid(owner, target_field, 'destino perceptivo inválido')
                    _bounded(target['validade'], owner, target_field, 0.25, 30)
                else:
                    native_id(target, owner, target_field)
                _bounded(execution['ritmo'], owner, f'{field}.execucao.ritmo', 0.25, 3)
            elif rule['acao'] == 'npc.falar':
                key(execution['alvo'], owner, f'{field}.execucao.alvo')
                if execution['ritmo'] is not None:
                    _invalid(owner, f'{field}.execucao.ritmo', 'fala não admite ritmo')
            else:
                _invalid(owner, f'{field}.acao', 'ação não admite execução')
            expression = execution['expressao']
            if expression is None:
                if rule['efeitos'] != []:
                    _invalid(owner, f'{field}.efeitos', 'execução sem expressão não admite efeitos')
            elif expression not in blueprint.moods() or rule['efeitos'] != ['npc.expressao']:
                _invalid(owner, f'{field}.execucao.expressao', 'expressão ou efeito incompatível')
        _object(rule['fatores'], owner, f'{field}.fatores')
        for trait, factor in rule['fatores'].items():
            key(trait, owner, f'{field}.fatores.id')
            if trait not in profile['tracos']:
                _invalid(owner, f'{field}.fatores.{trait}', f'traço local ausente: {trait}')
            _object(factor, owner, f'{field}.fatores.{trait}', {'peso', 'curva'})
            _bounded(factor['peso'], owner, f'{field}.fatores.{trait}.peso', -1, 1)
            if factor['curva'] not in ('linear', 'quadratica'):
                _invalid(owner, f'{field}.fatores.{trait}.curva', 'curva inválida')


def profile_references(profile: dict) -> dict:
    references = {'formato': intelligence_schema.FORMAT, 'acoes': [], 'condicoes': [],
                  'efeitos': [], 'conhecimento': list(profile['conhecimento'])}
    for rule in profile['regras'].values():
        references['acoes'].append(rule['acao'])
        references['condicoes'].extend(rule['condicoes'])
        references['efeitos'].extend(rule['efeitos'])
    return references


def validate_references(references: object, *, subject_id: str,
                        authorized_facts: Mapping[str, AbstractSet[str]]) -> None:
    native_id(subject_id, subject_id, 'id')
    if not isinstance(references, dict) or references.keys() != _FIELDS:
        raise Invalid(subject_id, 'referencias', 'objeto ou campos de referências inválidos',
                      'Informe somente formato, acoes, condicoes, efeitos e conhecimento',
                      code='invalid_intelligence_references')
    version = references['formato']
    if type(version) is not int or version != intelligence_schema.FORMAT:
        raise Invalid(subject_id, 'referencias', 'formato de referências inválido',
                      f'Use formato {intelligence_schema.FORMAT}', code='invalid_intelligence_format')
    for field in (*_CATEGORIES, 'conhecimento'):
        if not isinstance(references[field], list):
            raise Invalid(subject_id, field, 'lista de referências inválida', 'Use uma lista de IDs',
                          code='invalid_intelligence_references')
    capabilities = intelligence_schema.catalog()
    for category in _CATEGORIES:
        for index, value in enumerate(references[category]):
            field = f'{category}[{index}]'
            identifier = key(value, subject_id, field)
            capability = capabilities.get(identifier)
            if capability is None:
                raise Invalid(subject_id, field, f'capacidade {identifier} indisponível',
                              'Remova o ID ou escolha uma capacidade do catálogo cognitivo', code='capability_unavailable')
            if capability.category != category:
                raise Invalid(subject_id, field, f'capacidade {identifier} pertence a {capability.category}',
                              'Mova o ID para a categoria correta', code='capability_wrong_category')
    allowed = authorized_facts.get(subject_id, ())
    for index, value in enumerate(references['conhecimento']):
        field = f'conhecimento[{index}]'
        identifier = key(value, subject_id, field)
        if identifier not in allowed:
            raise Invalid(subject_id, field, f'fato {identifier} não autorizado',
                          'Remova o fato ou peça autorização ao autor', code='knowledge_unauthorized')
