"""Compilação e leitura independentes de perfis cognitivos aprovados."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import signal
import sys
import tempfile

import intelligence_schema as schema
import intelligence_source as source
from intelligence_validation import clock_minutes, native_id, profile_references, validate_profile, validate_references
from host import lock_file, unlock_file
from structure import Invalid, key

PACKAGE_FORMAT = 3


def _encode(value):
    return json.dumps(value, sort_keys=True, ensure_ascii=False, separators=(',', ':'), allow_nan=False).encode('utf-8')


def _invalid(cause):
    raise Invalid('inteligencia.vig', 'pacote', str(cause), 'Recompile o pacote de inteligência',
                  code='invalid_intelligence_package')


def _changed():
    raise Invalid('inteligencia', 'fonte', 'fonte alterada desde a leitura',
                  'Compile novamente a fonte atual', code='intelligence_source_changed')


def _bundle(snapshot):
    profiles, individuals, memory, migrations = source.validate_bundle(snapshot)
    effective = {subject: (binding['perfil'], source.effective_profile(profiles[binding['perfil']], binding['ajuste']),
                           binding['vozes'])
                 for subject, binding in individuals.items()}
    return effective, memory, migrations


def _effective(snapshot):
    return _bundle(snapshot)[0]


def _behavior(profile):
    data = _encode({name: value for name, value in profile.items() if name != 'conhecimento'})
    return data, hashlib.sha256(data).hexdigest()


def behavior_revision(profile):
    return _behavior(profile)[1]


def _tables(effective, memory=None, migrations=None):
    ids, indices, profiles, individuals, shared = [], {}, [], [], {}
    approved_revisions = {}
    if migrations is not None:
        for subject, _, _, _, approved in migrations['perfis']:
            approved_revisions.setdefault(subject, set()).add(approved)

    def intern(identifier):
        if identifier not in indices:
            indices[identifier] = len(ids)
            ids.append(identifier)
        return indices[identifier]

    for subject in sorted(effective):
        profile_id, profile, voices = effective[subject]
        behavior_bytes, revision = _behavior(profile)
        if subject in approved_revisions and approved_revisions[subject] != {revision}:
            source._invalid(subject, 'migracoes.perfis', 'migração não aprovada para a revisão atual')
        identity = (profile_id, behavior_bytes)
        if identity not in shared:
            profile_index = len(profiles)
            shared[identity] = profile_index
            profile_key = intern(profile_id)
            traits = [[intern(name), value] for name, value in sorted(profile['tracos'].items())]
            objectives = [[intern(name), value] for name, value in sorted(profile['objetivos'].items())]
            trait_rows = {name: index for index, name in enumerate(sorted(profile['tracos']))}
            objective_rows = {name: index for index, name in enumerate(sorted(profile['objetivos']))}
            rules, conditions, effects, factors = [], [], [], []
            for name, rule in sorted(profile['regras'].items()):
                rule_id, action_id = intern(name), intern(rule['acao'])
                condition_start, effect_start, factor_start = len(conditions), len(effects), len(factors)
                conditions.extend(intern(item) for item in rule['condicoes'])
                effects.extend(intern(item) for item in rule['efeitos'])
                factors.extend([trait_rows[trait], factor['peso'], 0 if factor['curva'] == 'linear' else 1]
                               for trait, factor in sorted(rule['fatores'].items()))
                execution = rule.get('execucao')
                arguments = None
                if execution is not None:
                    target = execution['alvo']
                    encoded_target = [0, target['validade']] if isinstance(target, dict) else intern(target)
                    arguments = [encoded_target, execution['ritmo'],
                                 None if execution['expressao'] is None else intern(execution['expressao'])]
                    window, stay = execution.get('horario'), execution.get('permanencia')
                    if window is not None or stay is not None:
                        arguments += [None if window is None else
                                      [clock_minutes(window[end], subject, end) for end in ('de', 'ate')], stay]
                rules.append([rule_id, action_id, objective_rows[rule['objetivo']], rule['prioridade'],
                              condition_start, len(rule['condicoes']), effect_start, len(rule['efeitos']),
                              factor_start, len(rule['fatores']), arguments])
            profiles.append([profile_key, revision, traits, objectives, rules, conditions, effects, factors])
        individuals.append([intern(subject), shared[identity], [intern(fact) for fact in profile['conhecimento']],
                            [intern(voice) for voice in voices]])
    document = {'formato': PACKAGE_FORMAT, 'ids': ids, 'perfis': profiles, 'individuos': individuals}
    if memory is not None:
        document['formato'] = 4
        document['memoria'] = [
            [intern(fact), intern(policy['sujeito']), policy['validade'], policy['importancia'],
             [[intern(sender), intern(recipient)] for sender, recipient in policy['relatos']]]
            for fact, policy in sorted(memory.items())]
    if migrations is not None:
        document['formato'] = 5
        document['migracoes'] = migrations
    return document


def read_package(path=None, *, include_memory=False):
    data = Path(path if path is not None else schema.package_path()).read_bytes()
    try:
        document = json.loads(data.decode('utf-8'))
        if not isinstance(document, dict):
            raise ValueError('campos inválidos')
        version = document.get('formato')
        if type(version) is not int or version not in (PACKAGE_FORMAT, 4, 5):
            raise ValueError('versão inválida')
        fields = {'formato', 'ids', 'perfis', 'individuos'}
        if version >= 4:
            fields.add('memoria')
        if version == 5:
            fields.add('migracoes')
        if set(document) != fields:
            raise ValueError('campos inválidos')
        ids, rows, subjects = document['ids'], document['perfis'], document['individuos']
        if not all(isinstance(value, list) for value in (ids, rows, subjects)):
            raise ValueError('tabelas inválidas')
        for identifier in ids:
            native_id(identifier, 'inteligencia.vig', 'ids')

        def row(value, size):
            if not isinstance(value, list) or len(value) != size:
                raise ValueError('linha inválida')
            return value

        def index(value, length):
            if type(value) is not int or value < 0 or value >= length:
                raise ValueError('índice inválido')
            return value

        def ident(value):
            return ids[index(value, len(ids))]

        def span(values, start, count):
            if not isinstance(values, list) or type(start) is not int or type(count) is not int:
                raise ValueError('intervalo inválido')
            if start < 0 or count < 0 or start > len(values) or count > len(values) - start:
                raise ValueError('intervalo fora da tabela')
            return values[start:start + count]

        decoded = []
        for record in rows:
            profile_id, revision, traits, objectives, rules, conditions, effects, factors = row(record, 8)
            profile_id = key(ident(profile_id), 'inteligencia.vig', 'perfil')
            if not isinstance(revision, str) or not all(isinstance(v, list) for v in (traits, objectives, rules, conditions, effects, factors)):
                raise ValueError('perfil inválido')
            trait_pairs = [(ident(item[0]), item[1]) for item in (row(v, 2) for v in traits)]
            objective_pairs = [(ident(item[0]), item[1]) for item in (row(v, 2) for v in objectives)]
            profile = {'tracos': dict(trait_pairs), 'objetivos': dict(objective_pairs), 'regras': {}, 'conhecimento': []}
            for record in rules:
                rule_id, action, objective, priority, cs, cn, es, en, fs, fn, arguments = row(record, 11)
                rule_factors = {}
                for factor in span(factors, fs, fn):
                    trait, weight, curve = row(factor, 3)
                    if type(curve) is not int or curve not in (0, 1):
                        raise ValueError('curva inválida')
                    rule_factors[trait_pairs[index(trait, len(trait_pairs))][0]] = {
                        'peso': weight, 'curva': ('linear', 'quadratica')[curve]}
                rule = {
                    'acao': ident(action), 'objetivo': objective_pairs[index(objective, len(objective_pairs))][0],
                    'prioridade': priority, 'condicoes': [ident(v) for v in span(conditions, cs, cn)],
                    'efeitos': [ident(v) for v in span(effects, es, en)], 'fatores': rule_factors}
                if arguments is not None:
                    if not isinstance(arguments, list) or len(arguments) not in (3, 5):
                        raise ValueError('argumentos inválidos')
                    target, rhythm, expression = arguments[:3]
                    window, stay = arguments[3:] or (None, None)
                    if isinstance(target, list):
                        kind, validity = row(target, 2)
                        if type(kind) is not int or kind != 0:
                            raise ValueError('tipo de destino perceptivo inválido')
                        target = {'percepcao': 'pedido_ajuda', 'validade': validity}
                    else:
                        target = ident(target)
                    rule['execucao'] = {'alvo': target, 'ritmo': rhythm,
                                        'expressao': None if expression is None else ident(expression)}
                    if window is not None:
                        hours = [divmod(index(minute, 24 * 60), 60) for minute in row(window, 2)]
                        rule['execucao']['horario'] = {end: f'{hour:02}:{minute:02}'
                                                       for end, (hour, minute) in zip(('de', 'ate'), hours)}
                    if stay is not None:
                        rule['execucao']['permanencia'] = stay
                profile['regras'][ident(rule_id)] = rule
            validate_profile(profile, owner=profile_id)
            validate_references(profile_references(profile), subject_id=profile_id, authorized_facts={})
            decoded.append((profile_id, profile))
        effective = {}
        for record in subjects:
            subject, profile_index, facts, voices = row(record, 4)
            subject = ident(subject)
            if not isinstance(facts, list) or not isinstance(voices, list) or subject in effective:
                raise ValueError('indivíduo inválido ou duplicado')
            voices = [native_id(ident(voice), 'inteligencia.vig', 'vozes') for voice in voices]
            if voices != sorted(set(voices)) or subject in voices:
                raise ValueError('vozes inválidas ou duplicadas')
            profile_id, profile = decoded[index(profile_index, len(decoded))]
            profile = profile | {'conhecimento': [ident(fact) for fact in facts]}
            validate_profile(profile, owner=subject)
            effective[subject] = (profile_id, profile, voices)
        memory = None
        if version >= 4:
            records = document['memoria']
            if not isinstance(records, list):
                raise ValueError('tabela de memória inválida')
            memory = {}
            for record in records:
                fact, subject, validity, importance, reports = row(record, 5)
                fact = ident(fact)
                if fact in memory or not isinstance(reports, list):
                    raise ValueError('memória inválida ou duplicada')
                memory[fact] = {'sujeito': ident(subject), 'validade': validity, 'importancia': importance,
                                'relatos': [[ident(sender), ident(recipient)]
                                            for sender, recipient in (row(pair, 2) for pair in reports)]}
            memory = source.validate_memory(memory, effective)
        migrations = source.validate_migrations(document['migracoes'], effective, memory) if version == 5 else None
        if _encode(_tables(effective, memory, migrations)) != data:
            raise ValueError('pacote não canônico ou inconsistente')
        return (effective, memory, migrations) if include_memory else effective
    except (Invalid, ValueError, TypeError, KeyError, IndexError, UnicodeError, RecursionError, OverflowError) as error:
        _invalid(error)


def prepare_snapshot(snapshot):
    bundle = _bundle(snapshot)
    return _encode(_tables(*bundle)), bundle


def compile_project() -> dict:
    paths = source.source_files()
    snapshot = source.read_source(paths)
    payload, (effective, memory, migrations) = prepare_snapshot(snapshot)
    target = schema.package_path()
    target.parent.mkdir(parents=True, exist_ok=True)
    with (target.parent / '.inteligencia.lock').open('a+b') as lock:
        lock_file(lock)
        staging = None
        try:
            try:
                previous = target.read_bytes()
            except FileNotFoundError:
                previous = None
            if previous == payload:
                if source.read_source(paths) != snapshot:
                    _changed()
                return {'status': 'reused', 'arquivo': str(target), 'individuos': len(effective), 'bytes': len(payload)}
            with tempfile.NamedTemporaryFile(dir=target.parent, prefix='.inteligencia-', suffix='.tmp', delete=False) as temporary:
                staging = Path(temporary.name)
                temporary.write(payload)
                temporary.flush()
                os.fsync(temporary.fileno())
            if read_package(staging, include_memory=True) != (effective, memory, migrations):
                _invalid('conteúdo não corresponde à fonte aprovada')
            if source.read_source(paths) != snapshot:
                _changed()
            os.replace(staging, target)
            return {'status': 'published', 'arquivo': str(target), 'individuos': len(effective), 'bytes': len(payload)}
        finally:
            if staging is not None:
                staging.unlink(missing_ok=True)
            unlock_file(lock)


def check_project() -> dict:
    paths = source.source_files()
    snapshot = source.read_source(paths)
    effective, memory, migrations = _bundle(snapshot)
    target = schema.package_path()
    if source.absent() and not target.exists():
        return {'status': 'absent', 'arquivo': str(target), 'individuos': 0, 'bytes': 0}
    if (read_package(target, include_memory=True) != (effective, memory, migrations)
            or source.read_source(paths) != snapshot):
        _changed()
    return {'status': 'valid', 'arquivo': str(target), 'individuos': len(effective), 'bytes': target.stat().st_size}


def _sigterm(_signal, _frame):
    raise KeyboardInterrupt


def main(argv=None):
    parser = argparse.ArgumentParser(description='Compila ou confere a inteligência offline')
    parser.add_argument('command', choices=('bake', 'check'))
    args = parser.parse_args(argv)
    signal.signal(signal.SIGTERM, _sigterm)
    try:
        if args.command == 'bake':
            result = compile_project()
        else:
            result = check_project()
        print(json.dumps(result, ensure_ascii=False))
        return 0
    except KeyboardInterrupt:
        return 130
    except Invalid as error:
        print(json.dumps(error.detail, ensure_ascii=False), file=sys.stderr)
        return 1
    except OSError as error:
        print(str(error), file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
