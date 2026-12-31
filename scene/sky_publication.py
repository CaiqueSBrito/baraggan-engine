"""Prepara uma cópia do pacote com somente as páginas de céu alteradas."""
import errno
import json
import os
from pathlib import Path
import shutil
import struct
import sys

import bake
import sectors
import sky_pages


_BLOCK = 1024 * 1024
_NAV = struct.Struct('<4s2I')
_SECTION = struct.Struct('<4sI')


def _read(file, size):
    data = file.read(size)
    if len(data) != size:
        raise ValueError('pacote ou anexo truncado')
    return data


def _layout(file, size, index):
    header = bake.HEADER.unpack(_read(file, bake.HEADER.size))
    vertices, indices, opaque, layers, side = header[1:6]
    fov = header[24]
    bodies, batches, gx, gy, gz, resident, doors, _, zones = header[25:34]
    if (header[0] != bake.MAGIC or vertices < 1 or not 0 < opaque <= indices
            or indices % 3 or opaque % 3 or not 1 <= batches <= opaque // 3
            or side != bake.LAYER_SIZE or not 7 <= resident < layers <= bake.MAX_LAYERS
            or not (2 <= gx <= 4096 and 2 <= gy <= 64 and 2 <= gz <= 64)
            or not doors + 4 <= bodies <= bake.MAX_BODIES or zones > 1024
            or not 0 < fov < 180):
        raise ValueError('cabeçalho VG10 inválido')
    if (not isinstance(index, dict) or index.get('bytes') != size
            or not isinstance(index.get('layers'), list) or len(index['layers']) < layers):
        raise ValueError('índice incompatível com o pacote')

    page_bytes = bake.texture_bytes(*bake.PANORAMA_SIZE)
    start = size - 2 * (layers - resident) * bake.LAYER_BYTES - 3 * page_bytes
    mesh = (start - 24 * 4 * gx * gy * gz
            - 2 * (resident * bake.LAYER_BYTES + (layers - resident) * bake.THUMBNAIL_BYTES)
            - vertices * bake.VERTEX_SIZE - indices * 4)
    prefix = bake.HEADER.size + 52 + zones * 68 + bodies * 32 + batches * 40
    if start < min(size, bake.STRUCTURE_HEAD_BYTES) or prefix > mesh:
        raise ValueError('leiaute VG10 inválido')
    file.seek(prefix)

    def section_head(layout):
        if file.tell() + layout.size > mesh:
            raise ValueError('navegação VG10 truncada')
        return layout.unpack(_read(file, layout.size))

    def skip(count):
        if count > mesh - file.tell():
            raise ValueError('navegação VG10 truncada')
        file.seek(count, os.SEEK_CUR)

    magic, slabs, flights = section_head(_NAV)
    if magic != b'NAV1' or slabs > 16384 or flights > 64:
        raise ValueError('seção NAV1 inválida')
    skip(slabs * 24 + flights * 20)
    magic, volumes = section_head(_SECTION)
    if magic != b'VOL1' or not volumes:
        raise ValueError('seção VOL1 inválida')
    skip(volumes * 20)
    magic, count = section_head(_SECTION)
    if magic != b'DOR1' or count != doors:
        raise ValueError('seção DOR1 inválida')
    skip(count)
    if file.tell() != mesh:
        raise ValueError('fim da navegação não coincide com a malha')
    return start, page_bytes


def _attachments(source, file, size):
    file.seek(0)
    digest = bake.structure_digest(size, _read(file, min(size, bake.STRUCTURE_HEAD_BYTES)))
    try:
        with source.with_suffix('.estrutura').open('rb') as attachment:
            structure = json.load(attachment)
    except (json.JSONDecodeError, UnicodeDecodeError) as error:
        raise ValueError('estrutura inválida') from error
    if (not isinstance(structure, dict) or structure.get('magic') != 'EST1'
            or structure.get('version') != 1 or structure.get('package_bytes') != size
            or structure.get('package_digest') != digest):
        raise ValueError('estrutura incompatível com o pacote')

    for suffix, layout in (('.sectors', sectors.HEADER), ('.texhi', bake.HIGH_PAGES_HEADER)):
        try:
            attachment = source.with_suffix(suffix).open('rb')
        except FileNotFoundError:
            continue
        with attachment:
            head = layout.unpack(_read(attachment, layout.size))
        if suffix == '.sectors':
            valid = head[0] == b'SEC2' and head[-1] == size
        else:
            valid = head[0] == b'TXH1' and head[2] == size and head[3] == digest.encode('ascii')
        if not valid:
            raise ValueError(f'{suffix} incompatível com o pacote')


def prepare(source: Path, target: Path, library: Path, index: dict) -> list[int]:
    """Grava somente staging; o chamador decide quando publicar e como limpá-lo."""
    with source.open('rb') as file:
        size = os.fstat(file.fileno()).st_size
        start, page_bytes = _layout(file, size, index)
        _attachments(source, file, size)
        pages = sky_pages.pages(bake.Cache(), library)
        if len(pages) != 3:
            raise ValueError('número inválido de páginas de céu')
        try:
            pages = [memoryview(page).cast('B') for page in pages]
        except (TypeError, ValueError) as error:
            raise ValueError('página de céu inválida') from error
        if any(len(page) != page_bytes for page in pages):
            raise ValueError('tamanho inválido de página de céu')

        buffer = bytearray(min(_BLOCK, page_bytes))
        view = memoryview(buffer)
        changed = []
        for ident, page in enumerate(pages):
            file.seek(start + ident * page_bytes)
            different = False
            for offset in range(0, page_bytes, len(buffer)):
                length = min(len(buffer), page_bytes - offset)
                chunk = view[:length]
                if file.readinto(chunk) != length:
                    raise ValueError('página de céu truncada')
                if chunk != page[offset:offset + length]:
                    different = True
            if different:
                changed.append(ident)
        if not changed:
            return changed

        with target.open('x+b') as out:
            cloned = False
            if sys.platform.startswith('linux'):
                import fcntl
                try:
                    fcntl.ioctl(out.fileno(), 0x40049409, file.fileno())
                    cloned = True
                except OSError as error:
                    if error.errno not in (errno.ENOTTY, errno.EOPNOTSUPP, errno.EXDEV, errno.EINVAL, errno.ENOSYS):
                        raise
            if not cloned:
                file.seek(0)
                shutil.copyfileobj(file, out, _BLOCK)
            if out.seek(0, os.SEEK_END) != size:
                raise ValueError('tamanho inesperado da cópia VG10')
            for ident in changed:
                out.seek(start + ident * page_bytes)
                if out.write(pages[ident]) != page_bytes:
                    raise OSError('escrita incompleta da página de céu')
            out.flush()
            os.fsync(out.fileno())
        return changed
