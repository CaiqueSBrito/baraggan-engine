"""Autoria de ocorrências pelo editor 3D: listar, gravar, preparar e jogar.

O editor mostra a casa em coordenadas locais; o manifesto de um bairro guarda coordenadas de
mundo. A conversão acontece aqui, e um ponto que o autor não tocou volta com o valor original.
"""
from copy import deepcopy
from pathlib import Path
import subprocess
import sys

import bake
import construction
import editing
import house
import occurrence
from structure import Invalid
import studio


SCENE = Path(__file__).resolve().parent


def template():
    """Ponto de partida de uma ocorrência nova; o editor preenche a abertura com a câmera."""
    return dict(
        formato=1, id='', rotulo='', titulo='',
        contrato=dict(contratante='', cliente='', endereco='', pedido='', valor=300,
                      desconto_dano=occurrence.DEFAULT_DISCOUNT),
        relogio=occurrence.DEFAULT_CLOCK, elenco='',
        abertura=dict(olho=[0, 1.7, 0], frente=[0, 0, 1], cabine=False, degrau=None,
                      aviso=occurrence.DEFAULT_OPENING_NOTICE),
        kit=dict(occurrence.DEFAULT_KIT), deposito=None, disjuntor=None, vigilia=[], vestigios=[])


def deposit():
    return dict(posicao=[0, 0, 0], **occurrence.DEFAULT_DEPOSIT_STATS, aviso=occurrence.DEFAULT_DEPOSIT_NOTICE)


def _points(manifest):
    """Cada ponto do manifesto como (dono, chave), para ler e trocar no lugar."""
    opening = manifest['abertura']
    yield opening, 'olho'
    if opening.get('degrau') is not None:
        yield opening, 'degrau'
    if manifest['deposito'] is not None:
        yield manifest['deposito'], 'posicao'
    if manifest['disjuntor'] is not None:
        yield manifest, 'disjuntor'
    for i in range(len(manifest['vigilia'])):
        yield manifest['vigilia'], i
    for trace in manifest['vestigios']:
        yield trace, 'posicao'


def localize(manifest, offset):
    result = deepcopy(manifest)
    if any(offset):
        for owner, field in _points(result):
            owner[field] = [round(value-shift, 6) for value, shift in zip(owner[field], offset)]
    return result


def globalize(manifest, offset, previous=None):
    result = deepcopy(manifest)
    if not any(offset):
        return result
    # O arredondamento não pode deslocar pontos que o autor não moveu.
    kept = {}
    if previous is not None:
        for (owner, field), (source, key) in zip(_points(localize(previous, offset)), _points(previous)):
            kept[tuple(owner[field])] = source[key]
    for owner, field in _points(result):
        point = owner[field]
        owner[field] = kept.get(tuple(point)) or [round(value+shift, 6) for value, shift in zip(point, offset)]
    return result


def _ordered(value, shape):
    """Devolve as chaves à ordem do formato; o editor não a preserva."""
    if isinstance(shape, dict):
        return {key: _ordered(value[key], shape[key]) for key in shape if key in value}
    if isinstance(shape, list):
        return [_ordered(a, b) for a, b in zip(value, shape)]
    return value


def _token(manifest):
    # `prepare` troca só a revisão da residência; isso não invalida um rascunho aberto.
    return editing.digest({key: value for key, value in manifest.items() if key != 'residencia'})


class Desk:
    """Ocorrências da casa aberta e os processos que as preparam e jogam."""

    def __init__(self, directory):
        self.directory = directory
        self.jobs = {}

    def request(self, doc, neighborhood, casa, action):
        op = action['op']
        if op == 'status':
            return dict(jobs=self._status())
        saved = None
        if op == 'save':
            saved = self._save(doc, neighborhood, casa, action)
        elif op in ('prepare', 'play'):
            self._start(op, doc, neighborhood, casa, action['id'])
        elif op != 'list':
            raise ValueError(f'Operação de ocorrência desconhecida: {op}')
        return dict(self._listing(doc, neighborhood, casa), saved=saved, jobs=self._status())

    def _offset(self, doc, neighborhood, casa):
        if not neighborhood:
            return 0., 0., 0.
        return tuple(float(v) for v in doc.buildings[casa].entities[casa].components['position'])

    def _belongs(self, residence, doc, neighborhood, casa):
        path = residence.get('bairro' if neighborhood else 'planta')
        return path is not None and occurrence._resolve_scene_path(path) == Path(doc.path).resolve() and \
            (not neighborhood or residence['casa'] == casa)

    def _listing(self, doc, neighborhood, casa):
        offset = self._offset(doc, neighborhood, casa)
        items, errors, ids = [], [], []
        for path in sorted(occurrence.OCCURRENCES_DIR.glob('*.json')):
            ids.append(path.stem)
            try:
                raw = house.read_json(path)
                occurrence.validate(raw, expected_id=path.stem)
            except (OSError, ValueError) as error:
                errors.append(dict(id=path.stem, message=f'{path.name}: {error}'))
                continue
            if self._belongs(raw['residencia'], doc, neighborhood, casa):
                stale = self._stale(raw, doc, neighborhood, casa)
                items.append(dict(id=path.stem, manifest=localize(raw, offset), token=_token(raw),
                                  ready=not stale, stale=stale))
        return dict(items=items, errors=errors, ids=ids, template=template(), deposit=deposit())

    def _stale(self, manifest, doc, neighborhood, casa):
        """Por que a ocorrência não pode ser jogada agora; vazio se pode."""
        if neighborhood:
            package = occurrence.PACKAGE_ROOT / manifest['id'] / 'casa.vig'
            current = manifest['residencia']['revisao'] == studio.revision(doc)
        else:
            package = occurrence.VIG_PACKAGE
            current = package.with_suffix('.studio').is_file() and \
                package.with_suffix('.studio').stat().st_mtime >= Path(doc.path).stat().st_mtime
        try:
            index = bake.require_base(package, package.with_suffix('.edit.json'))
        except ValueError:
            return 'Falta preparar a cena desta ocorrência.'
        if not package.with_suffix('.studio').is_file():
            return 'Falta preparar a cena desta ocorrência.'
        if not neighborhood:
            current = current and house.layout(construction.plan(doc, casa, []).building) == index['layout']
        return '' if current else 'A cena mudou depois do preparo.'

    def _save(self, doc, neighborhood, casa, action):
        manifest, token = deepcopy(action['manifest']), action.get('token')
        identifier = occurrence._check_id(manifest.get('id'))
        owner, path = f'occurrence/{identifier}', occurrence._manifest_path(identifier)
        previous = None
        if token is None:
            if path.exists():
                raise Invalid(owner, 'id', f'ocorrência "{identifier}" já existe', 'Escolha outro identificador.')
            if neighborhood:
                occurrence._playable_building(doc, casa, owner)
                residence = dict(bairro=occurrence._relative_to_scene(doc.path), casa=casa,
                                 revisao=studio.revision(doc))
            else:
                if Path(doc.path).resolve() != occurrence.VIG_PLAN.resolve():
                    raise Invalid(owner, 'residencia', 'esta planta não tem pacote de jogo',
                                  'Coloque a casa em um bairro e abra o bairro no editor.')
                residence = dict(planta=occurrence._relative_to_scene(doc.path))
        else:
            previous = house.read_json(path)
            if _token(previous) != token:
                raise Invalid(owner, 'arquivo', 'o manifesto mudou fora do editor',
                              'Descarte as alterações do painel para ver a versão atual.')
            residence = previous['residencia']
        manifest['residencia'] = residence
        # Valide antes de percorrer os pontos: o rascunho pode ter um vetor incompleto.
        occurrence.validate(manifest, expected_id=identifier)
        limits = occurrence._building_bounds(doc, casa, world=False)
        if manifest['disjuntor'] is not None:
            occurrence._require_inside(limits, manifest['disjuntor'], owner, 'disjuntor')
        for i, trace in enumerate(manifest['vestigios']):
            occurrence._require_inside(limits, trace['posicao'], owner, f'vestigios[{i}].posicao')
        if not manifest['abertura']['cabine']:
            occurrence._require_free_start(manifest['abertura']['olho'], (0, 0, 0), owner)
        manifest = globalize(manifest, self._offset(doc, neighborhood, casa), previous)
        occurrence._save_manifest(path, _ordered(manifest, occurrence.validate(manifest, expected_id=identifier)))
        return identifier

    def _start(self, kind, doc, neighborhood, casa, identifier):
        manifest = occurrence.load(identifier)
        owner = f'occurrence/{identifier}'
        if not self._belongs(manifest['residencia'], doc, neighborhood, casa):
            raise Invalid(owner, 'residencia', 'a ocorrência é de outra casa', 'Abra a casa dela no editor.')
        for name, message in (('prepare', 'Há um preparo em andamento.'), ('play', 'A ocorrência já está aberta.')):
            job = self.jobs.get(name)
            if job and job['process'].poll() is None and (kind == name or kind == 'play'):
                raise ValueError(message)
        if kind == 'play':
            stale = self._stale(manifest, doc, neighborhood, casa)
            if stale:
                raise ValueError(f'{stale} Use Preparar.')
            command = [SCENE / 'incident.py', '--ocorrencia', identifier]
        elif neighborhood:
            command = [SCENE / 'works.py', 'occurrence', 'prepare', identifier]
        else:
            command = [SCENE / 'dev.py', 'build', '--affected']
        log = Path(self.directory) / f'{kind}.log'
        with log.open('wb') as output:
            process = subprocess.Popen([sys.executable, *command], stdin=subprocess.DEVNULL, stdout=output,
                                       stderr=subprocess.STDOUT)
        self.jobs[kind] = dict(id=identifier, process=process, log=log)

    def _status(self):
        result = {}
        for kind, job in self.jobs.items():
            code = job['process'].poll()
            row = dict(id=job['id'], running=code is None, failed=bool(code), message='')
            if code:
                lines = job['log'].read_text(errors='replace').strip().splitlines()
                row['message'] = lines[-1] if lines else f'Processo encerrado com código {code}.'
            result[kind] = row
        return result
