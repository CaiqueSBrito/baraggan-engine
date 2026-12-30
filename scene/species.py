"""Prateleira de espécies: lista, abre, cria, confere, grava e publica fichas em `criaturas/<id>.json`."""
import hashlib
import json
import os
from pathlib import Path
import re
import unicodedata

import bake
import guide
import project
import species_analysis
import species_mesh
import species_schema as schema

SCENE = Path(__file__).resolve().parent
MAX_ID = 32


def packages_dir():
    return project.BUILD / 'especies'


def slug(name):
    """Identificador a partir do nome: minúsculas sem acento, com hífen entre palavras."""
    text = unicodedata.normalize('NFKD', name).encode('ascii', 'ignore').decode('ascii').lower()
    return '-'.join(re.findall(r'[a-z0-9]+', text))[:MAX_ID].rstrip('-')


def _replace(path, raw):
    """Troca o arquivo por inteiro ou não o altera."""
    path.parent.mkdir(parents=True, exist_ok=True)
    with bake.staged(path) as file:
        file.write(raw)
        if hasattr(os, 'fchmod') and path.exists():
            os.fchmod(file.fileno(), path.stat().st_mode & 0o777)
        bake.replace(file, path)


class Shelf:
    """Pedidos do editor. `creatures` guarda as fichas; `scenes` resolve os recursos e `imports/`; `work` recebe as prévias."""

    def __init__(self, creatures, scenes, work, packages=None):
        self.creatures, self.scenes = Path(creatures), Path(scenes)
        self.work = Path(work)
        self.packages = packages_dir() if packages is None else Path(packages)

    def request(self, action):
        op = action['op']
        if op == 'list':
            return self.list()
        if op == 'open':
            value, token = self.read(action['id'])
            return dict(especie=value, token=token, analise=self.analyse(value))
        if op == 'new':
            return self.new(action['nome'])
        if op == 'check':
            return dict(analise=self.analyse(schema.validate(action['especie'])))
        if op == 'save':
            return self.save(schema.validate(action['especie']), action['token'])
        if op == 'import':
            return self.bring(schema.validate(action['especie']), action['alvo'], Path(action['arquivo']))
        if op == 'mesh':
            return self.mesh(action)
        if op == 'publish':
            return self.publish(action['id'], action['token'])
        raise ValueError(f'Operação de espécie desconhecida: {op}')

    def path(self, ident):
        if not schema.ID_RE.fullmatch(ident):
            raise ValueError(f'Identificador de espécie inválido: {ident!r}')
        return self.creatures / f'{ident}.json'

    def read(self, ident):
        path = self.path(ident)
        if not path.is_file():
            raise ValueError(f'A espécie {ident} não existe.')
        raw = path.read_bytes()
        try:
            data = json.loads(raw)
        except json.JSONDecodeError as error:
            raise ValueError(f'{path.name} não é um JSON válido: erro na linha {error.lineno}') from error
        value = schema.validate(data)
        if value['id'] != ident:
            raise ValueError(f'/id: {value["id"]!r} não confere com o arquivo {path.name}')
        return value, hashlib.sha256(raw).hexdigest()

    def write(self, value):
        raw = (json.dumps(value, indent=2, ensure_ascii=False, allow_nan=False) + '\n').encode('utf-8')
        _replace(self.path(value['id']), raw)
        return hashlib.sha256(raw).hexdigest()

    def analyse(self, value):
        return species_analysis.analyse(value, self.scenes)

    def list(self):
        items, errors = [], []
        for path in sorted(self.creatures.glob('*.json')):
            try:
                value, _ = self.read(path.stem)
            except (OSError, ValueError) as error:
                cause, fix = guide.explain(error)
                errors.append(dict(id=path.stem, message=cause, fix=fix))
                continue
            state = 'rascunho' if not value['publicada'] else \
                'publicada' if value['publicada'] == schema.digest(value) else 'alterada'
            items.append(dict(id=value['id'], nome=value['nome'], classe=value['base']['classe'],
                              inteligencia=value['base']['inteligencia'], estado=state))
        return dict(itens=items, erros=errors)

    def new(self, name):
        base = ident = slug(name)
        if not ident:
            raise ValueError('O nome precisa ter letras ou números.')
        number = 2
        while self.path(ident).exists():
            suffix = f'-{number}'
            ident = base[:MAX_ID - len(suffix)].rstrip('-') + suffix
            number += 1
        value = schema.SPECIES.default() | dict(formato=schema.FORMAT, id=ident, nome=name.strip())
        return dict(especie=value, token=None, analise=self.analyse(value))

    def save(self, value, token):
        disk, current = self.read(value['id']) if self.path(value['id']).exists() else (None, None)
        if token != current:
            raise ValueError('A espécie mudou no disco desde a abertura. Reabra antes de salvar.')
        # Só `publish` marca a publicação; a janela pode ter uma cópia anterior a ela.
        value['publicada'] = disk['publicada'] if disk else ''
        return dict(salva=value['id'], token=self.write(value), analise=self.analyse(value))

    def bring(self, value, target, file):
        """Copia um GLB para `imports/<sha256>.glb` e aponta o modelo ou as animações para ele."""
        if target not in ('modelo', 'animacoes'):
            raise ValueError(f'Alvo de importação desconhecido: {target!r}')
        try:
            useful = species_mesh.mesh_names(file) if target == 'modelo' else species_mesh.clips(file)
            if target == 'modelo' and useful:
                species_mesh.model(file)
        except species_mesh.UNREADABLE as error:
            raise ValueError(f'{file.name}: não foi possível ler o GLB: {error}') from error
        if not useful:
            raise ValueError(f'{file.name}: ' + ('o modelo não tem malha com nome.' if target == 'modelo'
                                                 else 'o arquivo não tem animação com nome.'))
        raw = file.read_bytes()
        resource = f'imports/{hashlib.sha256(raw).hexdigest()}.glb'
        if not (self.scenes / resource).is_file():
            _replace(self.scenes / resource, raw)
        if target == 'modelo':
            value['corpo']['modelo']['recurso'] = resource
        else:
            value['movimento']['animacoes'] = resource
        return dict(especie=value, analise=self.analyse(value))

    def mesh(self, action):
        if not action['recurso']:
            raise ValueError('Importe um modelo na etapa 2.')
        model = self.scenes / action['recurso']
        animations = self.scenes / action['animacoes'] if action['animacoes'] else model
        return species_mesh.build(model, animations, self.work, z_up=action['eixo_z_para_cima'],
                                  scale=action['escala'], clip=action['clipe'])

    def publish(self, ident, opened):
        value, token = self.read(ident)
        if token != opened:
            raise ValueError('A espécie mudou no disco desde a abertura. Reabra antes de publicar.')
        blockers = species_analysis.blockers(self.analyse(value))
        if blockers:
            raise ValueError('Não é possível publicar. ' + ' '.join(blockers))
        import actors
        self.packages.mkdir(parents=True, exist_ok=True)
        actors.pack_species(value, self.packages / f'{ident}.vig', scenes=self.scenes)
        if self.read(ident)[1] != token:
            raise ValueError('A espécie mudou no disco durante a publicação. Publique de novo.')
        value['publicada'] = schema.digest(value)
        return dict(publicada=ident, token=self.write(value), analise=self.analyse(value))
