"""Ensaio cognitivo isolado sobre o mesmo palco usado pela engine."""
from contextlib import contextmanager
import json
import math
import os
from pathlib import Path
import re
import subprocess
import tempfile
from threading import Event, Lock

import animation_controller_prepare
import cast_store
import editor
import host
import intelligence_compiler as compiler
import intelligence_source
import neighborhood
import occurrence
import pack
import progressive_play
import project
import stage
import studio
from structure import Invalid


_LIMIT = 16 * 1024 * 1024
_TIMEOUT = 120
_CODE = re.compile(r'[a-z][a-z0-9_]{0,127}\Z')
_FIX = 'Prepare uma compilação DEV compatível ou veja o cenário'
_FIXES = {'intelligence_trial_start': 'Ponha a câmera sobre um piso livre e ensaie de novo'}


def _invalid(field, cause, *, code='intelligence_trial_failed', fix=_FIX):
    raise Invalid('ensaio', field, cause, fix, code=code)


class TrialControl:
    def __init__(self):
        self._cancelled = Event()
        self._lock = Lock()
        self._process = None

    def check(self):
        if self._cancelled.is_set():
            _invalid('ensaio', 'ensaio cancelado', code='intelligence_trial_cancelled')

    def cancel(self):
        with self._lock:
            self._cancelled.set()
            if self._process is not None and self._process.poll() is None:
                try:
                    self._process.kill()
                except ProcessLookupError:
                    pass

    @contextmanager
    def process(self, *args, **kwargs):
        with self._lock:
            self.check()
            child = subprocess.Popen(*args, **kwargs)
            self._process = child
        try:
            yield child
        finally:
            with self._lock:
                if child.poll() is None:
                    try:
                        child.kill()
                    except ProcessLookupError:
                        pass
                self._process = None
            child.wait()


def _encode(value, field):
    try:
        data = json.dumps(value, ensure_ascii=False, separators=(',', ':'), allow_nan=False).encode('utf-8')
    except (TypeError, ValueError, OverflowError, RecursionError, UnicodeError):
        _invalid(field, 'JSON inválido')
    if len(data) > _LIMIT:
        _invalid(field, 'JSON excede o limite de 16 MiB')
    return data


def _object(value, field):
    if isinstance(value, (str, Path)):
        try:
            path = Path(value)
            path = (project.ROOT / path).resolve()
            if not path.is_relative_to(project.ROOT.resolve()) or path.suffix.lower() != '.json':
                _invalid(field, 'arquivo deve ser JSON dentro do projeto')
            with path.open('rb') as source:
                raw = source.read(_LIMIT + 1)
            if len(raw) > _LIMIT:
                _invalid(field, 'JSON excede o limite de 16 MiB')
            value = json.loads(raw, parse_constant=lambda _: (_ for _ in ()).throw(ValueError()))
        except (OSError, ValueError, UnicodeError, RecursionError):
            _invalid(field, 'não foi possível ler JSON válido dentro do projeto')
    if not isinstance(value, dict):
        _invalid(field, 'esperado objeto JSON')
    _encode(value, field)
    return value


def _versioned(value, field):
    if not isinstance(value, dict) or type(value.get('format')) is not int or value['format'] != 1:
        _invalid(field, 'envelope v1 inválido')


def _individual(value):
    if not isinstance(value, str) or not value.strip():
        _invalid('individual', 'indivíduo ausente ou inválido')


def _finite(value):
    if type(value) not in (int, float):
        return False
    try:
        return math.isfinite(value)
    except OverflowError:
        return False


def _scenario(value):
    if (isinstance(value, str) and value not in ('', '.', '..')
            and '/' not in value and '\\' not in value and not Path(value).suffix):
        value = project.ROOT / 'cenarios' / (value + '.json')
    value = _object(value, 'scenario')
    _versioned(value, 'scenario')
    if {'scene', 'package', 'revision'} & value.keys():
        _invalid('scenario', 'o roteiro não pode escolher cena, pacote ou revisão')
    start = value.get('start')
    if not isinstance(start, dict):
        _invalid('scenario.start', 'início inválido')
    for field in ('eye', 'forward'):
        vector = start.get(field)
        if (not isinstance(vector, list) or len(vector) != 3
                or not all(_finite(item) for item in vector)):
            _invalid('scenario.start.' + field, 'esperados três números finitos')
    if 'hour' in start and not (_finite(start['hour']) and 0 <= start['hour'] < 24):
        _invalid('scenario.start.hour', 'esperado número de 0 até antes de 24')
    ticks, seed = value.get('ticks'), value.get('seed')
    if type(ticks) is not int or not 1 <= ticks <= 3600:
        _invalid('scenario.ticks', 'esperado inteiro de 1 a 3600')
    if type(seed) is not int or not 0 <= seed <= 0xffffffff:
        _invalid('scenario.seed', 'esperado inteiro sem sinal de 32 bits')
    if not isinstance(value.get('inputs'), list):
        _invalid('scenario.inputs', 'esperada lista de comandos')
    return value


def _fresh(doc, revision):
    try:
        if not doc._fresh() or studio.package_revision(editor.read(doc.path)) != revision:
            _invalid('scene', 'a cena mudou durante o ensaio', fix='Reabra a cena e tente novamente')
    except OSError:
        _invalid('scene', 'a cena mudou durante o ensaio', fix='Reabra a cena e tente novamente')


def _dependencies(base, *, default_player):
    def changed():
        _invalid('dependências', 'publicação ausente, inválida ou alterada durante o ensaio',
                 code='intelligence_trial_dependencies_changed',
                 fix='Prepare novamente as dependências e tente outra vez')

    def link(source, target, original=None):
        if source.is_symlink():
            changed()
        before = source.stat()
        if original is not None and not os.path.samestat(original, before):
            changed()
        target.hardlink_to(source)
        if source.is_symlink() or not os.path.samestat(before, source.stat()) or not os.path.samestat(before, target.stat()):
            changed()

    try:
        with editor.publication_lock():
            state = pack._read_state()

            def published(pkg, name):
                source = project.BUILD / name
                has_entry = state is not None and pkg in state['pacotes']
                if source.exists() or source.is_symlink() or has_entry:
                    if source.is_symlink():
                        changed()
                    before = source.stat()
                    if not state or not pack._package_current(state, pkg, pack._compute_digest(pkg)):
                        changed()
                    link(source, base / name, before)
                    return True
                if state is None and ((project.BUILD / pack.STATE_FILE).exists()
                                      or (project.BUILD / pack._JOURNAL_FILE).exists()):
                    changed()
                return False

            published('audio', 'audio.pack')
            if default_player and published('elenco', 'elenco.vig'):
                index = base / 'elenco.vig'
                with index.open('rb') as source:
                    header = source.read(4)
                if not header.startswith(b'{') and header != b'VACT':
                    changed()
                blocks = cast_store.files(index)
                if blocks:
                    source_dir = project.BUILD / 'elenco'
                    if source_dir.is_symlink():
                        changed()
                    directory = source_dir.stat()
                    sizes = state['pacotes']['elenco']['blocks']
                    (base / 'elenco').mkdir()
                    for block in blocks:
                        link(project.BUILD / block, base / block)
                        if type(sizes[block.stem]) is not int or (base / block).stat().st_size != sizes[block.stem]:
                            changed()
                    if source_dir.is_symlink() or not os.path.samestat(directory, source_dir.stat()):
                        changed()

            manifest = project.BUILD / 'animacao.json'
            if manifest.exists() or manifest.is_symlink():
                if manifest.is_symlink():
                    changed()
                linked = base / 'animacao.json'
                linked.hardlink_to(manifest)
                with linked.open('rb') as source:
                    raw = source.read(_LIMIT + 1)
                if len(raw) > _LIMIT:
                    changed()
                document = json.loads(raw, parse_constant=lambda _: (_ for _ in ()).throw(ValueError()))
                binary = animation_controller_prepare.runtime_payload(project.BUILD, document)
                linked_binary = base / binary.name
                linked_binary.hardlink_to(binary)
                if not os.path.samestat(binary.stat(), linked_binary.stat()):
                    changed()
    except Invalid as error:
        if error.detail['code'] == 'intelligence_trial_dependencies_changed':
            raise
        changed()
    except (OSError, ValueError, UnicodeError, RecursionError, KeyError, TypeError):
        changed()


def _phrase(value, private_path):
    """Frase curta da ferramenta nativa, sem quebra de linha nem caminho desta máquina."""
    if (not isinstance(value, str) or not value.strip() or not value.isprintable()
            or any(str(path) in value for path in (private_path, project.ROOT, Path.home()) if path is not None)):
        _invalid('relatório', 'relatório nativo inválido')
    return value


def _reason(response, private_path):
    if 'reason' not in response:
        return 'ensaio nativo recusado'
    reason = _phrase(response['reason'], private_path)
    if len(reason.encode('utf-8')) > 400:
        _invalid('relatório', 'relatório nativo inválido')
    return reason


def _notes(response, private_path):
    notes = response.get('notes', [])
    if not isinstance(notes, list) or len(notes) > 16:
        _invalid('relatório', 'relatório nativo inválido')
    if len({_phrase(note, private_path) for note in notes}) != len(notes):
        _invalid('relatório', 'relatório nativo inválido')


def _call(request, *, private_path=None, control=None):
    control = control or TrialControl()
    control.check()
    encoded = _encode(request, 'request')
    env = os.environ.copy()
    for name in ('OPENAI_API_KEY', 'OPENROUTER_API_KEY', 'VIGILIA_LIVE_PIPE'):
        env.pop(name, None)
    try:
        with tempfile.TemporaryFile() as output, tempfile.TemporaryFile() as errors:
            with control.process([str(editor.BUILD / host.ENGINE_EXE), '--intelligence-tool'],
                                 stdin=subprocess.PIPE, stdout=output, stderr=errors, cwd=project.ROOT,
                                 env=env) as result:
                result.communicate(input=encoded, timeout=_TIMEOUT)
            control.check()
            output.seek(0)
            raw = output.read(_LIMIT + 1)
    except FileNotFoundError:
        control.check()
        _invalid('processo', 'ferramenta nativa indisponível', code='intelligence_trial_unavailable')
    except (OSError, subprocess.TimeoutExpired):
        control.check()
        _invalid('processo', 'falha no ensaio nativo')
    if len(raw) > _LIMIT or (private_path is not None and os.fsencode(private_path) in raw):
        _invalid('relatório', 'relatório nativo inválido')
    try:
        response = json.loads(raw, parse_constant=lambda _: (_ for _ in ()).throw(ValueError()))
    except (ValueError, UnicodeError, RecursionError):
        _invalid('processo', 'resposta nativa inválida')
    if result.returncode:
        if (isinstance(response, dict) and type(response.get('format')) is int and response['format'] == 1
                and response.get('ok') is False and isinstance(response.get('code'), str)
                and _CODE.fullmatch(response['code'])):
            if (request['op'] == 'replay' and result.returncode == 1
                    and response['code'] in {'identity_mismatch', 'replay_divergence', 'trace_incomplete'}
                    and isinstance(response.get('error'), dict) and response['error'].get('code') == response['code']):
                return response
            _invalid('processo', _reason(response, private_path), code=response['code'],
                     fix=_FIXES.get(response['code'], _FIX))
        _invalid('processo', 'falha no ensaio nativo')
    _versioned(response, 'relatório')
    if response.get('ok') is not True:
        _invalid('processo', 'resposta nativa inválida')
    if request['op'] == 'simulate':
        _versioned(response.get('trace'), 'trace')
    if request['op'] in ('simulate', 'bench'):
        _notes(response, private_path)
    return response


def run(op, snapshot, *, scene, scenario, individual=None, trace=None, population=None, warmup_ticks=0,
        payload=None, control=None):
    control = control or TrialControl()
    control.check()
    scenario = _scenario(scenario)
    request = {'format': 1, 'op': op}
    if op == 'bench':
        if type(population) is not int or not 1 <= population <= 1000:
            _invalid('population', 'esperado inteiro de 1 a 1000')
        if type(warmup_ticks) is not int or not 0 <= warmup_ticks <= 120 or warmup_ticks >= scenario['ticks']:
            _invalid('warmup_ticks', 'esperado inteiro de 0 a 120, menor que a duração do roteiro')
        request.update(population=population, warmup_ticks=warmup_ticks)
    else:
        _individual(individual)
        if op == 'replay':
            request['trace'] = _object(trace, 'trace')
            _versioned(request['trace'], 'trace')
    doc = editor.read(scene)
    revision = studio.package_revision(doc)
    _fresh(doc, revision)
    if payload is None:
        payload, bundle = compiler.prepare_snapshot(snapshot)
        if op != 'bench':
            effective = bundle[0]
            if individual not in effective:
                _invalid('individual', 'indivíduo ausente do pacote cognitivo')
            profile = effective[individual][1]
    elif not isinstance(payload, bytes):
        _invalid('pacote', 'conteúdo publicado inválido')
    elif op != 'bench':
        profiles, individuals = intelligence_source.validate_source(snapshot)
        if individual not in individuals:
            _invalid('individual', 'indivíduo ausente do pacote cognitivo')
        binding = individuals[individual]
        profile = intelligence_source.effective_profile(profiles[binding['perfil']], binding['ajuste'])
    control.check()
    if op != 'bench':
        request.update(individual=individual, revision=compiler.behavior_revision(profile))

    data = studio.contents(doc.data)
    studio.validate(doc, data)
    primary = occurrence.primary(doc) if doc.neighborhood else next(iter(editor.district.homes(doc.buildings)), None)
    if not doc.neighborhood and primary is None:
        _invalid('scene', 'planta sem casa jogável')
    plan = None if doc.neighborhood else editor.construction.plan(doc, primary, [])
    progress = lambda _stage, _share: control.check()
    directory = project.BUILD / 'dev'
    directory.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='ensaio-', dir=directory) as temporary:
        base = Path(temporary)
        package, target = base / 'inteligencia.vig', base / 'casa.vig'
        package.write_bytes(payload)
        control.check()
        _dependencies(base, default_player=not any(
            player.get('plays') is True for player in data.get('players', {}).values()))
        control.check()
        if editor.is_world(doc.path) and doc.world and doc.world['enabled']:
            eye = scenario['start']['eye']
            progressive_play.build_local(target, (eye[0], eye[2], 0), progress)
        elif doc.neighborhood:
            neighborhood.build(doc, [], target, editor.BUILD / host.DAYLIGHT,
                               primary=primary, progress=progress, for_editor=False)
        else:
            editor.generate(doc, plan, data, target, progress)
            stage.build(doc.path, target.with_suffix('.studio'), primary)
        control.check()
        _fresh(doc, revision)
        request.update(package=str(package),
                       scenario=dict(scenario, scene={'package': str(target), 'revision': revision}))
        try:
            return _call(request, private_path=base, control=control)
        finally:
            control.check()
            _fresh(doc, revision)


def explain(*, individual, trace, control=None):
    control = control or TrialControl()
    control.check()
    _individual(individual)
    trace = _object(trace, 'trace')
    _versioned(trace, 'trace')
    control.check()
    return _call({'format': 1, 'op': 'explain', 'individual': individual, 'trace': trace}, control=control)
