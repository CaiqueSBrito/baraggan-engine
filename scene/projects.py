"""Cadastro, modelos, validação e protocolo de projetos da engine."""
from contextlib import contextmanager
from datetime import datetime, timedelta
import fcntl
import json
import os
from pathlib import Path
import selectors
import shutil
import signal
import socket
import subprocess
import sys
import tempfile

import project
from structure import Invalid

FORMAT = project.FORMAT
ENGINE = Path(__file__).resolve().parents[1]
TEMPLATES = ENGINE / 'templates'
EMPTY_DIRS = ('ocorrencias', 'criaturas', 'modelos', 'vozes')
TEMPLATE_ORDER = ('casa', 'bairro', 'exemplo')
MONTHS = ('jan', 'fev', 'mar', 'abr', 'mai', 'jun', 'jul', 'ago', 'set', 'out', 'nov', 'dez')


def _config_path():
    # Calcula a cada chamada para respeitar mudanças em XDG_CONFIG_HOME.
    xdg = os.environ.get('XDG_CONFIG_HOME')
    base = Path(xdg) if xdg else Path.home() / '.config'
    return base / 'vigilia' / 'projetos.json'


def _default_registry():
    return {
        'formato': FORMAT,
        'preferencias': {'abrir_ultimo': False},
        'projetos': [],
    }


def _now_iso():
    return datetime.now().astimezone().isoformat(timespec='seconds')


@contextmanager
def _lock_registry(config_path):
    config_path.parent.mkdir(parents=True, exist_ok=True)
    lock_path = config_path.parent / 'projetos.lock'
    with lock_path.open('a', encoding='utf-8') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        try:
            yield
        finally:
            fcntl.flock(lock, fcntl.LOCK_UN)


def _write_atomic(config_path, data):
    payload = json.dumps(data, ensure_ascii=False, indent=2) + '\n'
    tmp_path = None
    try:
        with tempfile.NamedTemporaryFile(
            mode='w',
            encoding='utf-8',
            dir=config_path.parent,
            prefix='.projetos-',
            suffix='.tmp',
            delete=False,
        ) as handle:
            tmp_path = Path(handle.name)
            handle.write(payload)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp_path, config_path)
        tmp_path = None
    finally:
        if tmp_path is not None:
            try:
                tmp_path.unlink()
            except OSError:
                pass


def _backup_corrupted(config_path):
    raw = config_path.read_bytes()
    candidate = config_path.with_name('projetos.corrompido.json')
    index = 1
    while True:
        try:
            with candidate.open('xb') as handle:
                handle.write(raw)
                handle.flush()
                os.fsync(handle.fileno())
            return candidate.name
        except FileExistsError:
            candidate = config_path.with_name(f'projetos.corrompido-{index}.json')
            index += 1


def _validate_registry(data):
    if not isinstance(data, dict):
        raise ValueError('cadastro não é um objeto JSON')
    if 'formato' in data and (type(data['formato']) is not int or data['formato'] < 1):
        raise ValueError('formato de cadastro inválido')
    prefs = data.get('preferencias')
    if not isinstance(prefs, dict):
        raise ValueError('preferencias ausente ou inválido')
    items = data.get('projetos')
    if not isinstance(items, list):
        raise ValueError('projetos não é uma lista')
    normalized = []
    for item in items:
        if not isinstance(item, dict) or not isinstance(item.get('pasta'), str) or not item['pasta'].strip():
            raise ValueError('entrada de projeto inválida')
        opened = item.get('ultima_abertura')
        if opened is not None and not isinstance(opened, str):
            opened = None
        normalized.append({
            'pasta': item['pasta'],
            'ultima_abertura': opened,
            'favorito': bool(item.get('favorito', False)),
        })
    return {
        'formato': FORMAT,
        'preferencias': {'abrir_ultimo': bool(prefs.get('abrir_ultimo', False))},
        'projetos': normalized,
    }


def _load_registry_locked(config_path):
    if not config_path.exists():
        return _default_registry(), None
    try:
        text = config_path.read_text(encoding='utf-8')
        data = json.loads(text)
        return _validate_registry(data), None
    except (OSError, UnicodeDecodeError, ValueError):
        backup_name = _backup_corrupted(config_path)
        fresh = _default_registry()
        _write_atomic(config_path, fresh)
        warning = (
            f'Cadastro corrompido; cópia salva em {backup_name} '
            'e a lista recomeçou vazia.'
        )
        return fresh, warning


def describe(pasta):
    """Lê e valida um projeto a partir da sua pasta raiz."""
    state = project.read_manifest(pasta, require_files=True)
    root = state['ROOT']
    scenes = state['SCENES']

    cover_path = root / '.umbra' / 'capa.png'
    capa = str(cover_path) if cover_path.is_file() else None

    casas = 0
    bairros = 0
    if scenes.is_dir():
        for entry in scenes.iterdir():
            if not entry.is_file() or entry.suffix != '.json':
                continue
            try:
                obj = json.loads(entry.read_text(encoding='utf-8'))
            except (OSError, UnicodeDecodeError, ValueError):
                continue
            if not isinstance(obj, dict):
                continue
            if 'buildings' in obj:
                bairros += 1
            elif 'rooms' in obj:
                casas += 1

    occ_dir = root / 'ocorrencias'
    ocorrencias = 0
    if occ_dir.is_dir():
        ocorrencias = sum(
            1 for entry in occ_dir.iterdir()
            if entry.is_file() and entry.suffix == '.json'
        )

    return {
        'formato': state['formato'],
        'nome': state['nome'],
        'descricao': state['descricao'],
        'pasta': str(root),
        'planta': state['planta'],
        'bairro': state['bairro'],
        'capa': capa,
        'casas': casas,
        'bairros': bairros,
        'ocorrencias': ocorrencias,
    }


def seed_default(default_dir=None):
    """Cadastra o projeto de exemplo apenas quando o arquivo de registro ainda não existe."""
    target = (ENGINE.parent / 'projeto') if default_dir is None else Path(default_dir)
    config_path = _config_path()
    with _lock_registry(config_path):
        if config_path.exists():
            return False
        try:
            desc = describe(target)
        except Invalid:
            return False
        data = _default_registry()
        data['projetos'].append({
            'pasta': desc['pasta'],
            'ultima_abertura': None,
            'favorito': False,
        })
        _write_atomic(config_path, data)
        return True


def mark_opened(pasta):
    """Registra a data de última abertura do projeto no cadastro."""
    desc = project.read_manifest(pasta)
    config_path = _config_path()
    with _lock_registry(config_path):
        data, _warning = _load_registry_locked(config_path)
        _upsert_entry_locked(data['projetos'], str(desc['ROOT']), opened=True)
        _write_atomic(config_path, data)


def last_opened():
    """Retorna a pasta do último projeto válido aberto, respeitando a preferência abrir_ultimo."""
    state = list_state()
    if not state['preferencias']['abrir_ultimo']:
        return None
    candidates = [
        item for item in state['projetos']
        if item['estado'] == 'ok' and item.get('ultima_abertura')
    ]
    if not candidates:
        return None
    best = candidates[0]
    for item in candidates[1:]:
        if _newest_opened(best['ultima_abertura'], item['ultima_abertura']) == item['ultima_abertura']:
            best = item
    return best['pasta']


def format_opened(iso_text, now=None):
    """Formata a data da última abertura em texto curto em português."""
    if not iso_text:
        return 'Nunca aberto'
    try:
        dt = datetime.fromisoformat(iso_text)
    except ValueError:
        return str(iso_text)
    if now is None:
        now = datetime.now().astimezone()
    if dt.tzinfo is not None:
        dt = dt.astimezone(now.tzinfo)
    elif now.tzinfo is not None:
        dt = dt.replace(tzinfo=now.tzinfo)
    if dt.date() == now.date():
        return f'hoje, {dt:%H:%M}'
    if dt.date() == now.date() - timedelta(days=1):
        return 'ontem'
    if dt.year == now.year:
        return f'{dt.day} {MONTHS[dt.month - 1]}'
    return f'{dt.day} {MONTHS[dt.month - 1]} {dt.year}'


def list_templates():
    """Lista os modelos disponíveis em engine/templates."""
    if not TEMPLATES.is_dir():
        return []
    dirs = [entry for entry in TEMPLATES.iterdir() if entry.is_dir()]
    dirs.sort(key=lambda p: (0, TEMPLATE_ORDER.index(p.name)) if p.name in TEMPLATE_ORDER else (1, p.name))
    result = []
    for tpl_dir in dirs:
        desc = describe(tpl_dir)
        cover = tpl_dir / 'capa.png'
        capa = str(cover) if cover.is_file() else desc['capa']
        result.append({
            'id': tpl_dir.name,
            'nome': desc['nome'],
            'descricao': desc['descricao'],
            'capa': capa,
        })
    return result


def _find_entry_index(items, target):
    target_text = str(target)
    for idx, item in enumerate(items):
        if item['pasta'] == target_text:
            return idx
    resolved = str(Path(target_text).expanduser().resolve())
    for idx, item in enumerate(items):
        if str(Path(item['pasta']).expanduser().resolve()) == resolved:
            return idx
    return None


def _newest_opened(first, second):
    if not first:
        return second
    if not second:
        return first
    try:
        dt_a = datetime.fromisoformat(first)
        dt_b = datetime.fromisoformat(second)
        return first if dt_a >= dt_b else second
    except ValueError:
        return max(first, second)


def _upsert_entry_locked(items, pasta, *, opened=False):
    resolved = str(Path(pasta).expanduser().resolve())
    idx = _find_entry_index(items, resolved)
    if idx is None:
        items.append({
            'pasta': resolved,
            'ultima_abertura': _now_iso() if opened else None,
            'favorito': False,
        })
    else:
        items[idx]['pasta'] = resolved
        if opened:
            items[idx]['ultima_abertura'] = _now_iso()


def create(name, directory, template='casa', *, register=True, opened=False):
    """Cria um novo projeto de forma atômica a partir de um modelo."""
    if not isinstance(name, str):
        raise Invalid('project', 'nome', 'nome do projeto inválido',
                      'Informe um nome não vazio sem barras')
    clean = name.strip()
    if (not clean or clean in ('.', '..') or '/' in clean or '\\' in clean
            or any(ord(c) < 32 for c in clean)):
        raise Invalid('project', 'nome', 'nome do projeto inválido',
                      'Informe um nome não vazio sem barras')

    if (not isinstance(template, str) or not template or '/' in template or '\\' in template
            or template in ('.', '..')):
        raise Invalid('project', 'modelo', f'modelo desconhecido: {template}',
                      'Escolha um modelo disponível em engine/templates')
    tpl_dir = TEMPLATES / template
    if not tpl_dir.is_dir():
        raise Invalid('project', 'modelo', f'modelo desconhecido: {template}',
                      'Escolha um modelo disponível em engine/templates')
    tpl_desc = describe(tpl_dir)

    if not isinstance(directory, (str, Path)) or not str(directory).strip():
        raise Invalid('project', 'pasta', 'pasta de destino inválida',
                      'Informe uma pasta de destino válida')
    base = Path(directory).expanduser().resolve()
    if base.exists() and not base.is_dir():
        raise Invalid(str(base), 'pasta', 'já existe um arquivo neste caminho',
                      'Escolha uma pasta válida onde o projeto será criado')
    target = base / clean
    if target.exists() and not target.is_dir():
        raise Invalid(str(target), 'pasta', 'já existe um arquivo neste caminho',
                      'Escolha outro nome ou outra pasta de destino')
    if target.is_dir() and any(target.iterdir()):
        raise Invalid(str(target), 'pasta', 'a pasta de destino já contém arquivos',
                      'Escolha outro nome ou uma pasta vazia')

    try:
        base.mkdir(parents=True, exist_ok=True)
        staging = Path(tempfile.mkdtemp(prefix=f'.{clean}.tmp-', dir=base))
    except OSError as error:
        raise Invalid(str(target), 'pasta', f'sem permissão para gravar na pasta: {error}',
                      'Escolha uma pasta com permissão de escrita') from error

    replaced = False
    try:
        for item in tpl_dir.iterdir():
            if item.name == 'capa.png':
                continue
            dest = staging / item.name
            if item.is_dir():
                shutil.copytree(item, dest)
            else:
                shutil.copy2(item, dest)
        for dirname in EMPTY_DIRS:
            (staging / dirname).mkdir(parents=True, exist_ok=True)
        manifest = {
            'formato': FORMAT,
            'nome': clean,
            'descricao': '',
            'planta': tpl_desc['planta'],
        }
        if tpl_desc['bairro'] is not None:
            manifest['bairro'] = tpl_desc['bairro']
        (staging / 'projeto.json').write_text(
            json.dumps(manifest, ensure_ascii=False, indent=2) + '\n',
            encoding='utf-8',
        )
        describe(staging)
        staging.chmod(0o755)  # mkdtemp cria a pasta fechada para os outros usuários.
        os.replace(staging, target)
        replaced = True
    finally:
        if not replaced:
            shutil.rmtree(staging, ignore_errors=True)

    if register:
        config_path = _config_path()
        with _lock_registry(config_path):
            data, _warning = _load_registry_locked(config_path)
            _upsert_entry_locked(data['projetos'], target, opened=opened)
            _write_atomic(config_path, data)

    return describe(target)


def list_state(tela='projetos'):
    """Devolve o estado completo do cadastro, modelos e preferências."""
    config_path = _config_path()
    with _lock_registry(config_path):
        data, warning = _load_registry_locked(config_path)
    items = []
    for entry in data['projetos']:
        raw_path = entry['pasta']
        opened = entry.get('ultima_abertura')
        row = {
            'id': raw_path,
            'pasta': raw_path,
            'favorito': bool(entry.get('favorito', False)),
            'ultima_abertura': opened,
            'ultima_abertura_texto': format_opened(opened),
        }
        try:
            desc = describe(raw_path)
        except Invalid as error:
            resolved = Path(raw_path).expanduser().resolve()
            if error.detail['field'] == 'pasta' and not resolved.exists():
                estado = 'sumido'
                motivo = 'Pasta não encontrada no disco'
            else:
                estado = 'invalido'
                motivo = f"{error.detail['cause']}. {error.detail['fix']}"
            row.update({
                'estado': estado,
                'motivo': motivo,
                'nome': Path(raw_path).name or raw_path,
                'descricao': '',
                'capa': None,
                'casas': 0,
                'bairros': 0,
                'ocorrencias': 0,
            })
        else:
            row.update({
                'estado': 'ok',
                'motivo': None,
                'nome': desc['nome'],
                'descricao': desc['descricao'],
                'pasta': desc['pasta'],
                'capa': desc['capa'],
                'casas': desc['casas'],
                'bairros': desc['bairros'],
                'ocorrencias': desc['ocorrencias'],
            })
        items.append(row)
    return {
        'projetos': items,
        'modelos': list_templates(),
        'preferencias': {'abrir_ultimo': bool(data['preferencias'].get('abrir_ultimo', False))},
        'tela': tela,
        'pasta_padrao': str(Path.home() / 'Projetos'),
        'aviso': warning,
    }


def add_project(pasta):
    """Valida e adiciona uma pasta existente ao cadastro sem duplicar."""
    desc = describe(pasta)
    config_path = _config_path()
    with _lock_registry(config_path):
        data, _warning = _load_registry_locked(config_path)
        _upsert_entry_locked(data['projetos'], desc['pasta'], opened=False)
        _write_atomic(config_path, data)
    return desc


def locate_project(project_id, pasta):
    """Atualiza o caminho de um projeto cadastrado preservando favorito e histórico."""
    desc = describe(pasta)
    config_path = _config_path()
    with _lock_registry(config_path):
        data, _warning = _load_registry_locked(config_path)
        items = data['projetos']
        idx = _find_entry_index(items, project_id)
        if idx is None:
            raise Invalid(str(project_id), 'id', 'projeto não está na lista',
                          'Atualize a lista de projetos')
        entry = items[idx]
        other_idx = _find_entry_index(items, desc['pasta'])
        entry['pasta'] = desc['pasta']
        if other_idx is not None and other_idx != idx:
            other = items[other_idx]
            entry['favorito'] = bool(entry.get('favorito', False) or other.get('favorito', False))
            entry['ultima_abertura'] = _newest_opened(entry.get('ultima_abertura'), other.get('ultima_abertura'))
            items.pop(other_idx)
        _write_atomic(config_path, data)
    return desc


def forget_project(target):
    """Remove um projeto do cadastro sem apagar nenhum arquivo do disco."""
    config_path = _config_path()
    with _lock_registry(config_path):
        data, _warning = _load_registry_locked(config_path)
        idx = _find_entry_index(data['projetos'], target)
        if idx is None:
            raise Invalid(str(target), 'pasta', 'projeto não está na lista',
                          'Confira o caminho do projeto na lista')
        removed = data['projetos'].pop(idx)
        _write_atomic(config_path, data)
    return removed['pasta']


def set_favorite(project_id, value):
    """Marca ou desmarca um projeto como favorito."""
    config_path = _config_path()
    with _lock_registry(config_path):
        data, _warning = _load_registry_locked(config_path)
        idx = _find_entry_index(data['projetos'], project_id)
        if idx is None:
            raise Invalid(str(project_id), 'id', 'projeto não está na lista',
                          'Atualize a lista de projetos')
        data['projetos'][idx]['favorito'] = bool(value)
        _write_atomic(config_path, data)


def set_preference(abrir_ultimo):
    """Atualiza a preferência de abrir automaticamente o último projeto."""
    config_path = _config_path()
    with _lock_registry(config_path):
        data, _warning = _load_registry_locked(config_path)
        data['preferencias']['abrir_ultimo'] = bool(abrir_ultimo)
        _write_atomic(config_path, data)


def open_project(project_id):
    """Revalida o projeto, registra a última abertura e devolve a pasta resolvida."""
    config_path = _config_path()
    with _lock_registry(config_path):
        data, _warning = _load_registry_locked(config_path)
        idx = _find_entry_index(data['projetos'], project_id)
        if idx is None:
            raise Invalid(str(project_id), 'id', 'projeto não está na lista',
                          'Atualize a lista de projetos')
        entry = data['projetos'][idx]
        desc = describe(entry['pasta'])
        entry['pasta'] = desc['pasta']
        entry['ultima_abertura'] = _now_iso()
        _write_atomic(config_path, data)
    return desc['pasta']


def _send_line(channel, payload):
    raw = (json.dumps(payload, ensure_ascii=False) + '\n').encode('utf-8')
    channel.sendall(raw)


def _error_dict(error):
    detail = error.detail
    return {'campo': detail['field'], 'causa': detail['cause'], 'correcao': detail['fix']}


def _cleanup_staging(folder):
    build_dir = Path(folder) / '.umbra'
    if build_dir.is_dir():
        for entry in build_dir.glob('.build-*'):
            if entry.is_dir():
                shutil.rmtree(entry, ignore_errors=True)
            else:
                entry.unlink(missing_ok=True)


def _stop_group(process):
    if process.poll() is not None:
        return
    try:
        os.killpg(process.pid, signal.SIGTERM)
    except ProcessLookupError:
        return
    try:
        process.wait(timeout=2)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        process.wait()


def _extract_prepare_error(last_json, stderr_text):
    if isinstance(last_json, dict) and isinstance(last_json.get('erro'), dict):
        raw = last_json['erro']
        return {
            'campo': 'pacotes',
            'causa': str(raw.get('causa') or 'falha ao preparar pacotes'),
            'correcao': str(raw.get('correcao') or 'Verifique os arquivos do projeto e execute ./engine/run project build.'),
        }
    lines = [line.strip() for line in stderr_text.splitlines() if line.strip()]
    cause = lines[-1] if lines else 'falha ao preparar pacotes'
    return {
        'campo': 'pacotes',
        'causa': cause,
        'correcao': 'Verifique os arquivos do projeto e execute ./engine/run project build.',
    }


def prepare_project(folder, name, channel):
    """Prepara os pacotes do projeto em subprocesso enviando progresso e aceitando cancelamento."""
    env = os.environ.copy()
    env['UMBRA_PROJECT'] = str(folder)
    process = subprocess.Popen(
        [sys.executable, str(ENGINE / 'scene' / 'pack.py'), 'build', '--progress-json'],
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=False,
        start_new_session=True,
    )
    selector = selectors.DefaultSelector()
    out_buf = b''
    err_buf = b''
    chan_buf = b''
    last_json = None
    try:
        os.set_blocking(process.stdout.fileno(), False)
        os.set_blocking(process.stderr.fileno(), False)
        selector.register(process.stdout, selectors.EVENT_READ, 'stdout')
        selector.register(process.stderr, selectors.EVENT_READ, 'stderr')
        selector.register(channel, selectors.EVENT_READ, 'channel')

        open_streams = {'stdout', 'stderr'}
        while open_streams:
            for key, _mask in selector.select(timeout=0.2):
                tag = key.data
                if tag == 'channel':
                    try:
                        chunk = channel.recv(4096)
                    except OSError:
                        chunk = b''
                    if not chunk:
                        _stop_group(process)
                        _cleanup_staging(folder)
                        return 'fechado'
                    chan_buf += chunk
                    while b'\n' in chan_buf:
                        raw_line, chan_buf = chan_buf.split(b'\n', 1)
                        line = raw_line.decode('utf-8', errors='replace').strip()
                        if not line:
                            continue
                        try:
                            req = json.loads(line)
                        except ValueError:
                            continue
                        if isinstance(req, dict) and req.get('op') == 'cancelar':
                            _stop_group(process)
                            _cleanup_staging(folder)
                            return 'cancelado'
                else:
                    chunk = os.read(key.fileobj.fileno(), 4096)
                    if not chunk:
                        selector.unregister(key.fileobj)
                        open_streams.discard(tag)
                        continue
                    if tag == 'stderr':
                        err_buf += chunk
                    else:
                        out_buf += chunk
                        while b'\n' in out_buf:
                            raw_line, out_buf = out_buf.split(b'\n', 1)
                            line = raw_line.decode('utf-8', errors='replace').strip()
                            if not line:
                                continue
                            try:
                                event = json.loads(line)
                            except ValueError:
                                continue
                            if isinstance(event, dict) and 'etapa' in event:
                                _send_line(channel, {
                                    'preparando': {
                                        'nome': name,
                                        'pasta': folder,
                                        'etapa': event['etapa'],
                                        'progresso': event.get('progresso'),
                                    }
                                })
                            elif isinstance(event, dict):
                                last_json = event
        process.wait()
        if out_buf.strip():
            try:
                event = json.loads(out_buf.decode('utf-8', errors='replace').strip())
                if isinstance(event, dict):
                    last_json = event
            except ValueError:
                pass
        if process.returncode != 0:
            _cleanup_staging(folder)
            return {'erro': _extract_prepare_error(last_json, err_buf.decode('utf-8', errors='replace'))}
        return {'ok': True}
    except (BrokenPipeError, ConnectionResetError):
        _stop_group(process)
        _cleanup_staging(folder)
        return 'fechado'
    finally:
        selector.close()
        if process.poll() is None:
            _stop_group(process)
            _cleanup_staging(folder)
        process.stdout.close()
        process.stderr.close()


def _peek_project(project_id):
    config_path = _config_path()
    with _lock_registry(config_path):
        data, _warning = _load_registry_locked(config_path)
        idx = _find_entry_index(data['projetos'], project_id)
        if idx is None:
            raise Invalid(str(project_id), 'id', 'projeto não está na lista',
                          'Atualize a lista de projetos')
        return describe(data['projetos'][idx]['pasta'])


def _state_response(tela, *, erro=None, aberto=None, include_preparing=False):
    state = list_state(tela=tela)
    response = {
        'projetos': state['projetos'],
        'modelos': state['modelos'],
        'preferencias': state['preferencias'],
        'tela': tela,
        'pasta_padrao': state['pasta_padrao'],
        'erro': erro,
        'aberto': aberto,
    }
    if include_preparing:
        response['preparando'] = None
    return response, state


def serve(channel, tela='projetos', prepare=None):
    """Atende pedidos JSON por linha de um cliente do menu de projetos."""
    first = True
    while True:
        chunks = []
        while True:
            chunk = channel.recv(1)
            if not chunk:
                return None
            if chunk == b'\n':
                break
            chunks.append(chunk)
        line = b''.join(chunks).decode('utf-8', errors='replace')
        if not line.strip():
            continue
        erro = None
        aberto = None
        cancelled = False
        try:
            req = json.loads(line)
            if not isinstance(req, dict):
                raise Invalid('protocol', 'op', 'pedido inválido', 'Envie um objeto JSON')
            op = req.get('op')
            if op == 'estado':
                pass
            elif op == 'criar':
                if prepare is not None:
                    desc = create(
                        req.get('nome'),
                        req.get('pasta'),
                        req.get('modelo', 'casa'),
                        register=True,
                        opened=False,
                    )
                    _send_line(channel, {
                        'preparando': {
                            'nome': desc['nome'],
                            'pasta': desc['pasta'],
                            'etapa': 'Verificando pacotes',
                            'progresso': None,
                        }
                    })
                    outcome = prepare(desc['pasta'], desc['nome'], channel)
                    if outcome == 'fechado':
                        return None
                    if outcome == 'cancelado':
                        cancelled = True
                    elif isinstance(outcome, dict) and outcome.get('erro'):
                        erro = outcome['erro']
                    elif outcome is False:
                        erro = {
                            'campo': 'pacotes',
                            'causa': 'falha ao preparar pacotes',
                            'correcao': 'Verifique os arquivos do projeto e execute ./engine/run project build.',
                        }
                    else:
                        mark_opened(desc['pasta'])
                        aberto = desc['pasta']
                else:
                    desc = create(
                        req.get('nome'),
                        req.get('pasta'),
                        req.get('modelo', 'casa'),
                        register=True,
                        opened=True,
                    )
                    aberto = desc['pasta']
            elif op == 'adicionar':
                add_project(req.get('pasta'))
            elif op == 'localizar':
                locate_project(req.get('id'), req.get('pasta'))
            elif op == 'esquecer':
                forget_project(req.get('id') if 'id' in req else req.get('pasta'))
            elif op == 'favorito':
                set_favorite(req.get('id'), req.get('valor', False))
            elif op == 'preferencia':
                set_preference(req.get('abrir_ultimo', False))
            elif op == 'abrir':
                if prepare is not None:
                    desc = _peek_project(req.get('id'))
                    _send_line(channel, {
                        'preparando': {
                            'nome': desc['nome'],
                            'pasta': desc['pasta'],
                            'etapa': 'Verificando pacotes',
                            'progresso': None,
                        }
                    })
                    outcome = prepare(desc['pasta'], desc['nome'], channel)
                    if outcome == 'fechado':
                        return None
                    if outcome == 'cancelado':
                        cancelled = True
                    elif isinstance(outcome, dict) and outcome.get('erro'):
                        erro = outcome['erro']
                    elif outcome is False:
                        erro = {
                            'campo': 'pacotes',
                            'causa': 'falha ao preparar pacotes',
                            'correcao': 'Verifique os arquivos do projeto e execute ./engine/run project build.',
                        }
                    else:
                        mark_opened(desc['pasta'])
                        aberto = desc['pasta']
                else:
                    aberto = open_project(req.get('id'))
            elif op == 'cancelar':
                pass
            else:
                raise Invalid('protocol', 'op', f'operação desconhecida: {op}',
                              'Use estado, criar, adicionar, localizar, esquecer, favorito, preferencia ou abrir')
        except ValueError as error:
            if isinstance(error, Invalid):
                erro = _error_dict(error)
            else:
                erro = {'campo': 'pedido', 'causa': f'JSON inválido: {error}',
                        'correcao': 'Envie uma linha JSON válida'}
        if cancelled:
            response, _state = _state_response(tela, erro=None, aberto=None, include_preparing=True)
            _send_line(channel, response)
            first = False
            continue
        response, state = _state_response(
            tela,
            erro=erro,
            aberto=aberto,
            include_preparing=(prepare is not None and erro is not None),
        )
        if first and erro is None and state['aviso']:
            response['erro'] = {
                'campo': 'cadastro',
                'causa': state['aviso'],
                'correcao': 'Adicione novamente suas pastas com Abrir pasta...',
            }
        first = False
        _send_line(channel, response)
        if aberto is not None:
            return aberto


def choose(tela='projetos', *, prepare=None):
    """Abre o menu gráfico de projetos via socketpair e devolve a pasta escolhida."""
    seed_default()
    binary = ENGINE / 'build' / 'umbra-menu'
    if not binary.is_file():
        raise Invalid('projects', 'umbra-menu', f'menu ausente: {binary}',
                      'Compile a engine com ./engine/run build.')
    parent, child = socket.socketpair()
    process = None
    try:
        process = subprocess.Popen(
            [str(binary), '--fd', str(child.fileno())],
            pass_fds=(child.fileno(),),
        )
        child.close()
        return serve(parent, tela=tela, prepare=prepare)
    except (BrokenPipeError, ConnectionResetError):
        return None  # A janela foi fechada no meio de um pedido.
    finally:
        child.close()
        parent.close()
        if process is not None:
            process.wait()


def _guard(function):
    def handler(args):
        try:
            return function(args)
        except Invalid as error:
            return dict(ok=False, error=str(error), detail=error.detail)
    return handler


def _list_command(_args):
    state = list_state()
    result = dict(
        ok=True,
        projetos=state['projetos'],
        modelos=state['modelos'],
        preferencias=state['preferencias'],
    )
    if state['aviso']:
        result['aviso'] = state['aviso']
    return result


def _new_command(args):
    return dict(ok=True, projeto=create(args.name, args.dir, args.template))


def _add_command(args):
    return dict(ok=True, projeto=add_project(args.dir))


def _forget_command(args):
    return dict(ok=True, removido=forget_project(args.dir))


def _build_command(args):
    import pack

    return pack.build(force=args.force, quiet=getattr(args, 'json', False))


def _export_command(args):
    import export

    return export.export(args.dir, quiet=getattr(args, 'json', False))


def register(commands):
    """Registra os subcomandos de `project` no parser principal."""
    group = commands.add_parser('project', help='Cadastro e criação de projetos da engine', allow_abbrev=False)
    operations = group.add_subparsers(dest='operation', required=True)

    show_cmd = operations.add_parser('show', help='Mostrar os caminhos resolvidos do projeto ativo', allow_abbrev=False)
    show_cmd.set_defaults(handler=_guard(project.show))

    build_cmd = operations.add_parser('build', help='Gerar os pacotes do projeto ativo em .umbra/', allow_abbrev=False)
    build_cmd.add_argument('--force', action='store_true', help='Gerar todos os pacotes novamente')
    build_cmd.set_defaults(handler=_guard(_build_command))

    export_cmd = operations.add_parser('export', help='Gravar o jogo numa pasta que abre sem a engine', allow_abbrev=False)
    export_cmd.add_argument('--dir', help='Pasta que recebe o jogo (padrão: exportado/ no projeto).')
    export_cmd.set_defaults(handler=_guard(_export_command))

    list_cmd = operations.add_parser('list', help='Listar projetos cadastrados e modelos', allow_abbrev=False)
    list_cmd.set_defaults(handler=_guard(_list_command))

    new_cmd = operations.add_parser('new', help='Criar um projeto novo a partir de um modelo', allow_abbrev=False)
    new_cmd.add_argument('--name', required=True, help='Nome do projeto.')
    new_cmd.add_argument('--dir', required=True, help='Pasta onde o diretório do projeto será criado.')
    new_cmd.add_argument('--template', default='casa', help='Modelo em engine/templates (padrão: casa).')
    new_cmd.set_defaults(handler=_guard(_new_command))

    add_cmd = operations.add_parser('add', help='Adicionar um projeto existente ao cadastro', allow_abbrev=False)
    add_cmd.add_argument('dir', help='Pasta do projeto existente.')
    add_cmd.set_defaults(handler=_guard(_add_command))

    forget_cmd = operations.add_parser('forget', help='Remover um projeto do cadastro sem apagar arquivos', allow_abbrev=False)
    forget_cmd.add_argument('dir', help='Pasta do projeto cadastrado.')
    forget_cmd.set_defaults(handler=_guard(_forget_command))
