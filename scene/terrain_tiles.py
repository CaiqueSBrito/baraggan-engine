"""Tiles PBR da paleta de superfície: texturas resolvidas, conferidas e convertidas em RGBA 256² para o banco do Studio.

Cada entrada de `world.surface.palette` vira um par (albedo, normal). O albedo leva a cor em RGB e a
rugosidade linear em A; o normal leva o vetor tangente em RGB e a escala do terreno em A. Os mapas
do escaneamento não são alturas físicas.
"""
from collections import OrderedDict
from io import BytesIO
from math import log10
import hashlib

import numpy as np
from PIL import Image

import project
import scans
import terrain_surface
from structure import Invalid


OWNER = 'world'
SIZE = 256
CHANNELS = tuple(scans._EXT)  # cor, normal, rugosidade, oclusao
_CACHE_LIMIT = len(CHANNELS) * terrain_surface.MAX_PALETTE  # O catálogo inteiro sem releitura.
# Caminho resolvido -> (stamp, digest, array). Só guarda o que passou na validação.
_CACHE = OrderedDict()


def signature(world):
    """Tupla hashable com (source, file, meters, opengl, digests dos quatro mapas) por entrada da paleta."""
    return tuple(_key(entry) for entry in _palette(world))


def tiles(world):
    """Tupla de pares (albedo, normal) RGBA uint8 256², na ordem da paleta."""
    return tuple(_pair(_maps(entry), entry['meters'], entry['opengl']) for entry in _palette(world))


def _palette(world):
    if world is None or 'surface' not in world:
        return ()
    return world['surface']['palette']


def _root(source):
    return scans.ROOT if source == 'engine' else project.ROOT / 'superficies'


def _key(entry):
    maps = _maps(entry)
    return (entry['source'], entry['file'], entry['meters'], entry['opengl'],
            tuple(maps[name][0] for name in CHANNELS))


def _maps(entry):
    """Carrega e valida os quatro mapas de uma entrada; devolve {canal: (digest, array)}."""
    root = _root(entry['source']).resolve()
    maps = {}
    for name, ext in scans._EXT.items():
        path = (root / f"{entry['file']}_{name}.{ext}").resolve()
        if not path.is_relative_to(root):
            raise Invalid(OWNER, _field(entry, name), 'arquivo escapa da pasta de superfícies', 'Use um arquivo dentro de superficies/')
        maps[name] = _load(path, name, entry)
    return maps


def _load(path, name, entry):
    field = _field(entry, name)
    try:
        stat = path.stat()
    except OSError:
        raise Invalid(OWNER, field, f'mapa ausente: {path.name}', 'Coloque o arquivo na pasta de superfícies')
    stamp = (stat.st_size, stat.st_ctime_ns, stat.st_mtime_ns)
    hit = _CACHE.get(path)
    if hit is not None and hit[0] == stamp:
        _CACHE.move_to_end(path)
        return hit[1], hit[2]
    try:
        data = path.read_bytes()
    except OSError:
        raise Invalid(OWNER, field, f'mapa ilegível: {path.name}', 'Verifique as permissões do arquivo')
    # Digest e decodificação saem dos mesmos bytes, sem janela entre ler e validar.
    digest = hashlib.sha256(data).hexdigest()
    try:
        with Image.open(BytesIO(data)) as raw:
            image = raw.convert(scans._MODE[name])
    except (OSError, SyntaxError, ValueError, Image.DecompressionBombError):
        raise Invalid(OWNER, field, f'mapa truncado ou inválido: {path.name}', 'Reexporte o arquivo completo')
    if image.width != image.height:
        raise Invalid(OWNER, field, 'mapa não é quadrado', 'Use um mapa de proporção 1:1')
    if image.size != (SIZE, SIZE):
        image = image.resize((SIZE, SIZE), Image.Resampling.BOX)
    array = np.array(image, dtype=np.uint8)
    array.setflags(write=False)
    _CACHE[path] = (stamp, digest, array)
    _CACHE.move_to_end(path)
    while len(_CACHE) > _CACHE_LIMIT:
        _CACHE.popitem(last=False)
    return digest, array


def _pair(maps, meters, opengl):
    """Monta (albedo, normal) RGBA uint8 a partir dos mapas já reduzidos."""
    # Oclusão escurece a cor em luz linear; o resultado volta para sRGB.
    ao = maps['oclusao'][1].astype(np.float32)[..., None] / 255
    lin = _srgb_to_linear(maps['cor'][1].astype(np.float32) / 255)
    albedo = np.empty((SIZE, SIZE, 4), dtype=np.uint8)
    albedo[..., :3] = np.rint(_linear_to_srgb(lin * (.35 + .65 * ao)) * 255)
    albedo[..., 3] = maps['rugosidade'][1]

    # Normal reduzido: renormaliza, inverte G só para convenção OpenGL.
    normal_vec = maps['normal'][1].astype(np.float32) / 255 * 2 - 1
    if opengl:
        normal_vec[..., 1] *= -1
    normal_vec /= np.maximum(np.linalg.norm(normal_vec, axis=-1, keepdims=True), 1e-6)
    normal = np.empty((SIZE, SIZE, 4), dtype=np.uint8)
    normal[..., :3] = np.rint((normal_vec * .5 + .5) * 255)
    # meters 0.1..100 mapeia log10 para 0..255; validado antes em terrain_surface.
    normal[..., 3] = int(round(255 * log10(meters * 10) / 3))
    return albedo, normal


def _srgb_to_linear(values):
    return np.where(values <= .04045, values / 12.92, ((values + .055) / 1.055) ** 2.4)


def _linear_to_srgb(values):
    values = np.clip(values, 0, 1)
    return np.where(values <= .0031308, values * 12.92, 1.055 * values ** (1 / 2.4) - .055)


def _field(entry, name):
    return f"surface.palette.{entry['id']}.{name}"
