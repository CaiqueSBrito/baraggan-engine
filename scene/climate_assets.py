"""Localização e validação leve dos panoramas publicados."""
import json
import os
import re
from pathlib import Path

import project

SKY_SIZE = (4096, 2048)
RADIANCE_SIZE = (2048, 1024)
SKY_BYTES = 11184848
RADIANCE_BYTES = 11184812
PAYLOAD_BYTES = SKY_BYTES + RADIANCE_BYTES
_NAME = re.compile(r'[0-9a-f]{64}\.pan\Z')


def published_files(index):
    index = Path(index)
    data = json.loads(index.read_text(encoding='utf-8'))
    if data.get('formato') != 1 or not isinstance(data.get('panoramas'), dict) or not data['panoramas']:
        raise ValueError('índice climático inválido')
    files = [index]
    for entry in data['panoramas'].values():
        name = entry['arquivo']
        if not isinstance(name, str) or not _NAME.fullmatch(name):
            raise ValueError('nome de panorama inválido')
        path = index.parent / name
        if path.is_symlink() or not path.is_file() or path.stat().st_size != PAYLOAD_BYTES:
            raise ValueError('panorama ausente ou tamanho inválido')
        files.append(path)
    return files


def manifest_path():
    catalog = project.climate_path()
    index = project.BUILD / 'clima' / 'panoramas.json'
    if catalog is None or not catalog.is_file() or not index.is_file():
        return None
    try:
        published_files(index)
    except (OSError, ValueError, KeyError, TypeError):
        return None
    return index.resolve()


def runtime_env(base=None, *, publish=True):
    env = dict(os.environ if base is None else base)
    env.pop('BARAGGAN_CLIMATE_MANIFEST', None)
    if publish:
        index = manifest_path()
        if index is not None:
            env['BARAGGAN_CLIMATE_MANIFEST'] = str(index)
    return env
