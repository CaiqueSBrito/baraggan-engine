"""Autoria de ocorrências pelo editor 3D: listar, gravar, verificar, preparar e jogar.

Vale para todas as ocorrências, estejam ou não no lugar aberto. Os pontos são sempre de mundo.
"""
from contextlib import contextmanager, ExitStack
from copy import deepcopy
from functools import cached_property
from itertools import count
import json
import os
from pathlib import Path
import re
import subprocess
import sys

import casts
import construction
import district
import editing
import export
import guide
import house
from host import directory_lock_fd, lock_file
import occurrence
import occurrence_rules
import project
from structure import Invalid
import studio


SCENE = Path(__file__).resolve().parent


def template(taken):
    """Ponto de partida de uma ocorrência nova; o editor preenche o local e a abertura."""
    # Continua a numeração que o projeto já usa.
    numbered = map(re.compile(r'(.{1,28})-\d{3}').fullmatch, reversed(taken))
    prefix = next((match[1] for match in numbered if match), 'ocorrencia')
    identifier = next(name for name in (f'{prefix}-{number:03d}' for number in count(1)) if name not in taken)
    return dict(
        formato=1, id=identifier, rotulo='OCORRÊNCIA '+identifier.upper(), titulo='',
        contrato=dict(contratante='', cliente='', endereco='', pedido='', valor=300,
                      desconto_dano=occurrence.DEFAULT_DISCOUNT),
        relogio=occurrence.DEFAULT_CLOCK, elenco='',
        abertura=dict(olho=[0, 1.7, 0], frente=[0, 0, 1], cabine=False, degrau=None,
                      aviso=occurrence.DEFAULT_OPENING_NOTICE),
        kit=dict(occurrence.DEFAULT_KIT), deposito=None, disjuntor=None, vigilia=[], vestigios=[])


def deposit():
    return dict(posicao=[0, 0, 0], **occurrence.DEFAULT_DEPOSIT_STATS, aviso=occurrence.DEFAULT_DEPOSIT_NOTICE)


def _ordered(value, shape):
    """Devolve as chaves à ordem do formato; o editor não a preserva."""
    if isinstance(shape, dict):
        return {key: _ordered(value[key], shape[key]) for key in shape if key in value}
    if isinstance(shape, list):
        return [_ordered(a, b) for a, b in zip(value, shape)]
    return value


def token(manifest):
    # `prepare` troca a revisão e regrava os números já normalizados; isso não invalida um rascunho aberto.
    opening = manifest['abertura']
    return editing.digest(dict(
        manifest, abertura=dict(opening, frente=[round(v, 9) for v in opening['frente']]),
        local={k: v for k, v in manifest['local'].items() if k != 'revisao'}))


@contextmanager
def manifest_lock(path):
    # O arquivo muda de inode ao gravar; a trava fica no diretório dos manifestos.
    path.parent.mkdir(parents=True, exist_ok=True)
    fd = directory_lock_fd(path.parent)
    try:
        lock_file(fd)
        yield
    finally:
        os.close(fd)


def package_problem(package, index_path, tables, structure, layout):
    import bake
    try:
        index = bake.require_base(package, index_path)
    except ValueError:
        return 'Falta preparar a cena desta ocorrência.'
    for path in (tables, structure):
        if not path.is_file():
            return f'Falta preparar a cena desta ocorrência ({path.name}).'
    if index.get('layout') != layout:
        return 'A cena mudou depois do preparo.'
    return ''


def _target(field):
    """Campo de uma recusa como caminho JSON no manifesto; vazio quando ela é do arquivo inteiro."""
    path = re.sub(r'\[(\d+)\]', r'.\1', field).removeprefix('manifesto.')
    return '' if path in ('arquivo', 'raiz', 'manifesto') else '/' + path.replace('.', '/')



def _notices(manifest, doc):
    """Avisos de posição e a falta de regras, como o editor os mostra."""
    missing, fix = guide.split(occurrence_rules.notice(manifest, doc))
    return [*occurrence.position_notices(manifest, doc),
            *([dict(level='notice', target='/regras', text=missing, fix=fix)] if missing else [])]


def _problem(detail, level='error', target=None, subject=''):
    text = f'{detail["cause"].rstrip(".")}.'
    text = f'{subject}: {text}' if subject else text[:1].upper() + text[1:]
    return dict(level=level, target=_target(detail['field']) if target is None else target, text=text,
                fix=f'{detail["fix"].rstrip(".")}.')


def _reported(issue, manifest, level):
    """Item do relatório de verificação apontado para o ponto do manifesto ou para a peça da cena."""
    entity, field = issue['entity'], issue['field']
    kind, _, name = entity.partition('/')
    if kind == 'occurrence':
        return _problem(issue, level)
    if kind == 'vestigio':
        index = next(i for i, trace in enumerate(manifest['vestigios']) if trace['id'] == name)
        return _problem(issue, level, f'/vestigios/{index}/{field}')
    if entity == 'deposito':
        return _problem(issue, level, '/deposito' if field == entity else f'/deposito/{field}')
    if entity == 'disjuntor' or entity.startswith('vigilia['):
        return _problem(issue, level, _target(entity))
    if name.startswith('npc/'):
        # Uma fala não é um objeto da cena: o aviso leva ao morador dela.
        resident = '/'.join(entity.split('/')[:3])
        return _problem(issue, level, resident, entity.removeprefix(resident).strip('/'))
    placed = name and not entity.startswith('/')  # Um caminho absoluto é um arquivo, não uma peça.
    return _problem(issue, level, entity if placed else '', '' if placed else entity)


def _stamp(path):
    try:
        status = path.stat()
    except FileNotFoundError:
        return path, None
    return path, status.st_mtime_ns, status.st_size


class _Scene:
    """Planta ou bairro como está no disco, relido só quando ele, uma planta usada ou o elenco muda."""

    def __init__(self, path):
        self.path = path
        self.stamps = [_stamp(path), _stamp(SCENE / 'scene.json'), _stamp(project.CAST)]
        neighborhood = path == project.world_path()
        if not neighborhood:
            data = house.read_json(path)
            neighborhood = isinstance(data, dict) and 'buildings' in data
        self.doc = editing.Document(path, neighborhood)
        self.houses = district.homes(self.doc.buildings)
        self.layouts = {}

    def current(self):
        return self.doc._fresh() and all(_stamp(stamp[0]) == stamp for stamp in self.stamps)

    @cached_property
    def revision(self):
        return studio.package_revision(self.doc)

    def layout(self, primary):
        if primary not in self.layouts:
            if self.doc.neighborhood:
                import neighborhood
                self.layouts[primary] = neighborhood.houses(self.doc, primary)[1]
            else:
                self.layouts[primary] = house.layout(construction.plan(self.doc, self.houses[0], []).building)
        return self.layouts[primary]


def _reason(line):
    """O erro de uma resposta `--json`; qualquer outra linha vale como está."""
    try:
        return str(json.loads(line)['error'])
    except (ValueError, KeyError, TypeError):
        return line


class Desk:
    """Todas as ocorrências e os processos que as verificam, preparam e jogam."""

    def __init__(self, directory):
        self.directory = Path(directory)
        self.jobs, self.scenes, self.files = {}, {}, {}
        self.problems = []
        self.tickets = count(1)
        self.renewed = False  # A última gravação pôs regras na cena.

    def request(self, action):
        op = action['op']
        saved = None
        if op == 'save':
            saved = self._save(action)
        elif op == 'check':
            self._check(action['manifest'])
        elif op == 'prepare':
            self._start(action['id'])
        elif op == 'play':
            self._play(action)
            return dict(jobs=self._status())
        elif op == 'export':
            self._export()
        elif op == 'campaign':
            self._campaign(action)
        elif op not in ('list', 'status'):
            raise ValueError(f'Operação de ocorrência desconhecida: {op}')
        if op == 'status':
            return dict(jobs=self._status())
        return dict(self._listing(), saved=saved, jobs=self._status(), problems=self.problems,
                    cena=op == 'save' and saved is not None and self.renewed)

    def prepared(self, document):
        """Pacote pronto de uma ocorrência sem casa neste bairro como ele está no disco.

        No mundo, o pacote principal tem casa primária e não serve à vista de área."""
        if project.world_path() is not None:
            return None
        for _, manifest in self._manifests()[0]:
            place = manifest['local']
            if 'bairro' in place and place['casa'] is None and self._path(place) == document.path \
                    and place['revisao'] == studio.package_revision(document) and not self.stale(manifest):
                return self._package(manifest)
        return None

    @staticmethod
    def _path(place):
        return occurrence._resolve_scene_path(place['planta'] if 'planta' in place else place['bairro'])

    @staticmethod
    def _package(manifest):
        return occurrence.main_package() if 'planta' in manifest['local'] or project.world_path() is not None else \
            occurrence.package_root() / manifest['id'] / 'casa.vig'

    def _scene(self, path):
        scene = self.scenes.get(path)
        if scene is None or not scene.current():
            scene = self.scenes[path] = _Scene(path)
        return scene

    def world_document(self):
        """Fonte do mundo em disco, comum à campanha, à abertura e à lista de ocorrências."""
        return self._scene(project.world_path()).doc

    def _manifests(self):
        """Manifestos válidos, como estão no arquivo e normalizados, erros dos outros e todos os identificadores."""
        manifests, errors, ids = [], [], []
        for path in sorted(project.OCCURRENCES.glob('*.json')):
            ids.append(path.stem)
            try:
                raw = house.read_json(path)
                manifests.append((raw, occurrence.validate(raw, expected_id=path.stem)))
            except (OSError, ValueError) as error:
                cause, fix = guide.explain(error)
                errors.append(dict(id=path.stem, message=f'{path.name}: {cause}', fix=fix))
        return manifests, errors, ids

    def _listing(self):
        manifests, errors, ids = self._manifests()
        items = []
        # A existência do local é individual; a publicação do mundo é uma só nesta consulta.
        checked = {}
        for raw, manifest in manifests:
            stale = self.stale(manifest, checked)
            items.append(dict(id=manifest['id'], manifest=raw, token=token(manifest), ready=not stale, stale=stale))
        labels = [dict(id='', label='Sem elenco'),
                  *(dict(id=ident, label=cast['rotulo']) for ident, cast in casts.load().items())]
        return dict(items=items, errors=errors, ids=ids, template=template(ids), deposit=deposit(), casts=labels,
                    places=self._places())

    def _places(self):
        """Bairros e plantas da pasta da cena; num projeto com mundo, só ele."""
        files = {}
        world = project.world_path()
        for path in sorted(project.SCENES.glob('*.json')) if world is None else (world,):
            known = self.files.get(path)
            stamp = _stamp(path)
            scene = self.scenes.get(path)
            if scene and scene.current():
                files[path] = stamp, dict(source=path.name, neighborhood=scene.doc.neighborhood, houses=scene.houses)
            else:
                files[path] = known if known and known[0] == stamp else (stamp, self._place(path))
        self.files = files
        return [place for _, place in files.values() if place]

    @staticmethod
    def _place(path):
        try:
            data = house.read_json(path)
        except (OSError, ValueError):
            return None
        if not isinstance(data, dict):
            return None
        if isinstance(rows := data.get('buildings'), list):
            houses = [row['id'] for row in rows if isinstance(row, dict) and row.get('classification') == 'playable'
                      and isinstance(row.get('id'), str)]
        elif isinstance(data.get('rooms'), dict):
            houses = ['A']
        else:
            return None
        return dict(source=path.name, neighborhood='buildings' in data, houses=houses)

    def _site(self, manifest, owner):
        """Cena do local de um manifesto; recusa um local que não existe ou não tem pacote de jogo."""
        place = manifest['local']
        occurrence.check_world(place, owner)
        field = 'planta' if 'planta' in place else 'bairro'
        path = self._path(place)
        if field == 'planta' and path != project.PLAN.resolve():
            raise Invalid(owner, 'local.planta', 'esta planta não tem pacote de jogo',
                          'Coloque a casa em um bairro e escolha o bairro.')
        if not path.is_file():
            raise Invalid(owner, f'local.{field}', f'o arquivo "{place[field]}" não existe', 'Escolha outro local.')
        try:
            scene = self._scene(path)
        except (OSError, ValueError, KeyError, TypeError, AttributeError) as error:
            raise Invalid(owner, f'local.{field}', f'a cena "{place[field]}" tem um erro ({error})',
                          'Corrija a cena ou escolha outro local.') from error
        if scene.doc.neighborhood != (field == 'bairro'):
            raise Invalid(owner, f'local.{field}', f'"{place[field]}" não é ' + ('um bairro' if field == 'bairro' else 'uma planta'),
                          'Escolha outro local.')
        if place.get('casa') is not None and place['casa'] not in scene.houses:
            raise Invalid(owner, 'local.casa', f'a casa "{place["casa"]}" não está no bairro',
                          'Escolha outra casa ou nenhuma.')
        for index, house_id in enumerate(place.get('casas', ())):
            if house_id not in scene.houses:
                raise Invalid(owner, f'local.casas[{index}]', f'a casa "{house_id}" não está no bairro',
                              'Escolha casas jogáveis do bairro.')
        return scene

    def stale(self, manifest, checked=None):
        """Por que o pacote precisa de preparo; vazio se parece atual."""
        try:
            scene = self._site(manifest, '')
        except Invalid as error:
            problem = _problem(error.detail)
            return f'{problem["text"]} {problem["fix"]}'
        if checked is not None and project.world_path() is not None:
            if scene not in checked:
                checked[scene] = self._package_status(manifest, scene)
            return checked[scene]
        return self._package_status(manifest, scene)

    def _package_status(self, manifest, scene):
        package = self._package(manifest)
        tables = package.with_suffix('.studio')
        place = manifest['local']
        world = project.world_path() is not None
        if not package.is_file():
            return 'Falta preparar a cena desta ocorrência.'
        if world:
            import pack
            if not pack.world_current():
                return 'A cena mudou depois do preparo.'
        elif 'bairro' in place and place['revisao'] != scene.revision:
            return 'A cena mudou depois do preparo.'
        primary = occurrence.primary(scene.doc) if world else place.get('casa')
        problem = package_problem(package, package.with_suffix('.edit.json'), tables,
                                  package.with_suffix('.estrutura'), scene.layout(primary))
        if problem or 'bairro' in place:
            return problem
        cast_stamp = _stamp(project.CAST)
        current = _stamp(tables)[1] >= max(_stamp(scene.path)[1], cast_stamp[1] or 0)
        return '' if current else 'A cena mudou depois do preparo.'

    def update(self, identifier, manifest, expected):
        """Atualiza uma ocorrência existente exigindo o token lido; propaga Invalid com todos os campos."""
        occ_id = occurrence._check_id(identifier)
        owner = f'occurrence/{occ_id}'
        if not isinstance(manifest, dict):
            raise Invalid(owner, 'manifesto', 'manifesto inválido', 'Informe um objeto JSON.')
        if 'id' not in manifest:
            raise Invalid(owner, 'id', 'campo obrigatório ausente', f'Inclua "id": "{occ_id}" no manifesto.')
        if manifest['id'] != occ_id:
            raise Invalid(owner, 'id', f'id "{manifest["id"]}" diferente de "{occ_id}"',
                          f'Ajuste "id" para "{occ_id}".')
        if not isinstance(expected, str) or not expected:
            raise Invalid(owner, 'token', 'token ausente',
                          'Consulte o token com ./engine/run works occurrence show.')
        valid, scene = self._accept(deepcopy(manifest), expected)
        return dict(id=valid['id'], token=token(valid), manifesto=valid, avisos=_notices(valid, scene.doc))

    def _save(self, action):
        """Grava o rascunho e devolve o id dele, ou None com o motivo da recusa em `problems`."""
        try:
            manifest, scene = self._accept(deepcopy(action['manifest']), action.get('token'))
        except Invalid as error:
            self.problems = [_problem(error.detail)]
            return None
        self.problems = _notices(manifest, scene.doc)
        return manifest['id']

    def _accept(self, manifest, expected, preview=False, *, expected_scene=None):
        """Valida e grava um manifesto. Com `preview`, confere tudo, token incluído, e não grava nada:
        o que volta é o manifesto como seria gravado, com as regras que entrariam na casa."""
        identifier = occurrence._check_id(manifest.get('id'))
        owner, path = f'occurrence/{identifier}', occurrence._manifest_path(identifier)
        place = manifest.get('local')
        if isinstance(place, dict) and 'bairro' in place:
            place['revisao'] = ''
        valid = occurrence.validate(manifest, expected_id=identifier)
        with ExitStack() as locks:
            if expected_scene is not None:
                locks.enter_context(manifest_lock(path))
                if path.parent.resolve() != expected_scene[0].parent.resolve():
                    locks.enter_context(manifest_lock(expected_scene[0]))
            scene = self._site(valid, owner)
            if expected_scene is not None and (scene.doc.path.resolve() != expected_scene[0].resolve()
                                                or studio.revision(scene.doc) != expected_scene[1]):
                raise Invalid(owner, 'revision', 'mundo diferente ou modificado desde a prévia',
                              'Gere outra prévia.', code='stale_revision')
            if project.world_path() is not None:
                occurrence.check_place(valid, scene.doc, owner)
            else:
                occurrence._check_rules_place(valid, scene.doc, owner)
                casa = 'A' if 'planta' in place else place['casa']
                if casa is not None and not valid['abertura']['cabine']:
                    offset = scene.doc.buildings[casa].entities[casa].components['position'] \
                        if scene.doc.neighborhood else (0, 0, 0)
                    occurrence._require_free_start(valid['abertura']['olho'], offset, owner)
            self.renewed = False
            if expected_scene is None:
                locks.enter_context(manifest_lock(path))
            if expected is None:
                if path.exists():
                    raise Invalid(owner, 'id', f'ocorrência "{identifier}" já existe', 'Escolha outro identificador.')
                data, rules, created = occurrence_rules.complete(valid, scene.doc)
                if rules:
                    manifest['regras'] = rules
                    valid = occurrence.validate(manifest, expected_id=identifier)
                if preview:
                    return valid, scene
                if created:
                    occurrence_rules.publish(scene.doc, data)
                    scene, self.renewed = self._site(valid, owner), True
            else:
                if not path.is_file():
                    raise Invalid(owner, 'arquivo', 'o manifesto foi apagado fora do editor',
                                  'Descarte as alterações do painel e crie a ocorrência de novo.', code='stale_revision')
                stored = occurrence.load_file(path, expected_id=identifier)
                if token(stored) != expected:
                    raise Invalid(owner, 'arquivo', 'o manifesto mudou fora do editor',
                                  'Descarte as alterações do painel para ver a versão atual.', code='stale_revision')
                previous = stored['local']
                if 'bairro' in place and all(place.get(field) == previous.get(field, '') for field in ('bairro', 'casa')) \
                        and place.get('casas') == previous.get('casas'):
                    place['revisao'] = valid['local']['revisao'] = previous['revisao']
            if not preview:
                if valid['abertura']['cabine'] and 'estacionamento' in valid['abertura']:
                    for key in ('olho', 'degrau'):
                        manifest['abertura'][key] = valid['abertura'][key]
                occurrence._save_manifest(path, _ordered(manifest, valid))
        return valid, scene

    def _running(self, kind):
        job = self.jobs.get(kind)
        return bool(job) and job['process'] is not None and job['process'].poll() is None

    def _launch(self, kind, identifier, command, report=None, **job):
        log = self.directory / f'{kind}.log'
        with log.open('wb') as output:
            process = subprocess.Popen([sys.executable, *command], stdin=subprocess.DEVNULL,
                                       stdout=report or output, stderr=output)
        self.jobs[kind] = dict(job, id=identifier, process=process, log=log)

    def _start(self, identifier):
        self._require_idle()
        manifest = occurrence.load(identifier)
        scene = self._site(manifest, f'occurrence/{identifier}')
        if scene.doc.neighborhood:
            command = [SCENE / 'works.py', 'occurrence', 'prepare', identifier]
        else:
            # O preparo da planta monta o projeto sem ler a ocorrência; no bairro, `occurrence.prepare` confere.
            occurrence._check_rules_place(manifest, scene.doc, f'occurrence/{identifier}')
            command = [SCENE / 'dev.py', 'project', 'build', '--json']
        self._launch('prepare', identifier, command)

    def _campaign(self, action):
        """Abre a campanha de teste isolada: continua a gravada ou joga o mundo, de um ponto se pedido."""
        self._require_idle()
        if self._running('campaign'):
            raise ValueError('A campanha de teste já está aberta.')
        if action.get('modo') == 'continuar':
            options = ['--continuar-campanha']
        else:
            options = ['--campanha']
            if 'inicio' in action:
                options += ['--inicio', *map(str, action['inicio'])]
        self._launch('campaign', project.name(), [SCENE / 'editor.py', *options],
                     done='Campanha de teste encerrada.')

    def _require_idle(self):
        if self._running('prepare') or self._running('export'):
            raise ValueError('Há um preparo ou uma exportação em andamento.')
        job = self.jobs.get('play')
        if job and (job['phase'] in ('checking', 'preparing', 'ready') or
                    (job['phase'] == 'cancelled' and self._running('play'))):
            raise ValueError('Há uma verificação ou um preparo para jogar em andamento.')

    def _play(self, action):
        phase = action['phase']
        job = self.jobs.get('play')
        if phase == 'start':
            identifier = occurrence._check_id(action['id'])
            expected = action['token']
            if not isinstance(expected, str) or not expected:
                raise ValueError('Salve a cena e a ocorrência antes de jogar. O preparo é automático.')
            if job and job['id'] == identifier and job['token'] == expected and \
                    job['phase'] in ('checking', 'preparing', 'ready'):
                return
            self._require_idle()
            if self._running('play'):
                raise ValueError('A ocorrência já está aberta ou sendo aberta.')
            ticket = next(self.tickets)
            result = self.directory / 'jogar.json'
            result.unlink(missing_ok=True)
            intent = dict(ticket=ticket, token=expected, path=result, phase='checking',
                          title=action.get('title', identifier))
            command = [SCENE / 'incident.py', '--ocorrencia', identifier, '--prepare-only', result,
                       '--expected-token', expected]
        else:
            if not job or action['ticket'] != job['ticket']:
                raise ValueError('O pedido de abertura não está mais ativo.')
            if phase == 'cancel' and job['phase'] in ('checking', 'preparing', 'ready', 'failed', 'cancelled'):
                if job['phase'] != 'failed':
                    job['phase'] = 'cancelled'
                return
            if phase != 'launch' or job['phase'] != 'ready':
                raise ValueError('O pedido de abertura não está pronto ou já foi usado.')
            identifier = job['id']
            intent = dict(ticket=job['ticket'], token=job['token'], path=job['path'], phase='playing', title=job['title'])
            command = [SCENE / 'incident.py', '--ocorrencia', identifier, '--prepared-only', job['path']]

        try:
            self._launch('play', identifier, command, **intent)
        except OSError as error:
            self.jobs['play'] = dict(intent, id=identifier, process=None, phase='failed',
                                     message=f'Não foi possível iniciar a operação: {error}.')

    def _export(self):
        self._require_idle()
        self._launch('export', project.name(), [SCENE / 'dev.py', 'project', 'export', '--json'],
                     done=f'Pronto em {export.destination()}.')

    def _check(self, draft):
        """Começa a verificação do rascunho; o que já impede de começar é o próprio resultado."""
        if self._running('check'):
            raise ValueError('Há uma verificação em andamento.')
        identifier = draft.get('id')
        try:
            manifest = occurrence.validate(draft, expected_id=occurrence._check_id(identifier))
            notices = occurrence.position_notices(manifest, self._site(manifest, f'occurrence/{identifier}').doc)
        except Invalid as error:
            self.problems = [_problem(error.detail)]
            self.jobs['check'] = dict(id=str(identifier or ''), process=None, problems=self.problems)
            return
        source, report = self.directory / 'verificar.json', self.directory / 'verificar.relatorio.json'
        source.write_text(json.dumps(manifest, ensure_ascii=False, allow_nan=False), encoding='utf-8')
        with report.open('wb') as output:
            self._launch('check', identifier, [SCENE / 'works.py', 'occurrence', 'check', identifier,
                                               '--manifesto', source, '--json'],
                         report=output, manifest=manifest, notices=notices, path=report)

    @staticmethod
    def _findings(job):
        """Problemas de uma verificação terminada; None se ela quebrou antes de concluir."""
        manifest = job['manifest']
        try:
            report = json.loads(job['path'].read_text(encoding='utf-8'))
        except ValueError:
            try:
                detail = json.loads(job['log'].read_text(encoding='utf-8', errors='replace').strip().splitlines()[-1])['error']
            except (ValueError, IndexError, KeyError, TypeError):
                return None
            # `works` assina os erros internos dele; os outros são recusas do manifesto ou da cena.
            return None if detail['entity'] == 'works' else [_reported(detail, manifest, 'error'), *job['notices']]
        return [*(_reported(issue, manifest, 'error') for issue in report['erros']),
                *(_reported(issue, manifest, 'notice') for issue in report['avisos']), *job['notices']]

    @staticmethod
    def _failure(job, code):
        lines = job['log'].read_text(errors='replace').strip().splitlines()
        return _reason(lines[-1]) if lines else f'Processo encerrado com código {code}.'

    def _play_status(self, job, code):
        phase = job['phase']
        if phase in ('checking', 'preparing'):
            report = house.read_json(job['path']) if job['path'].is_file() else {}
            if code is None:
                if report.get('phase') == 'preparing':
                    job['phase'] = 'preparing'
            elif code:
                job.update(phase='failed', message=self._failure(job, code))
            elif report.get('phase') == 'ready' and report.get('token') == job['token'] and \
                    report.get('id') == job['id'] and report.get('revision'):
                job['phase'] = 'ready'
            else:
                job.update(phase='failed', message='O preparo terminou sem confirmar a ocorrência e a revisão.')
        elif phase == 'playing' and code:
            job.update(phase='failed', message=self._failure(job, code))

        phase = job['phase']
        message = job.get('message', {
            'checking': 'Conferindo a ocorrência e a cena salva.',
            'preparing': 'Gerando os pacotes de teste.',
            'ready': 'Preparo pronto. Aguardando autorização para abrir.',
            'playing': 'Abrindo em outra janela.' if code is None else 'Jogo encerrado.',
            'cancelled': 'Abertura cancelada. O preparo ainda pode terminar.' if code is None else 'Abertura cancelada.',
        }.get(phase, ''))
        return dict(id=job['id'], title=job['title'], ticket=job['ticket'], state=phase, running=code is None,
                    failed=phase == 'failed', message=message)

    def _status(self):
        result = {}
        for kind, job in self.jobs.items():
            code = 0 if job['process'] is None else job['process'].poll()
            if kind == 'play':
                result[kind] = self._play_status(job, code)
                continue
            if kind == 'check' and code is not None and 'problems' not in job:
                job['problems'] = self._findings(job)
                self.problems = job['problems'] or []
            failed = job['problems'] is None if 'problems' in job else bool(code)
            row = dict(id=job['id'], running=code is None, failed=failed,
                       message=job.get('done', '') if code is not None else '')
            if failed:
                row['message'] = self._failure(job, code)
            if job.get('problems') is not None:
                row['problems'] = job['problems']
            result[kind] = row
        return result
