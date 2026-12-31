"""Preparo individual e publicação atômica de panoramas climáticos."""
import argparse
import ctypes
from functools import lru_cache
import hashlib
import json
import math
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import struct
import subprocess
import tempfile
import zipfile

import climate_assets as assets
import host
import project


def _encode(value):
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(',', ':'), allow_nan=False).encode('utf-8')


def _digest(value):
    return hashlib.sha256(_encode(value)).hexdigest()


def _file_hash(path):
    digest = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(block)
    return digest.hexdigest()


def _atomic(path, write):
    path.parent.mkdir(parents=True, exist_ok=True)
    name = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix='.' + path.name + '.', delete=False) as stream:
            name = stream.name
            write(stream)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(name, path)
    finally:
        if name is not None:
            Path(name).unlink(missing_ok=True)


def _json_write(path, value):
    _atomic(path, lambda stream: stream.write(_encode(value)))


def _basename(value):
    return (isinstance(value, str) and value not in ('', '.', '..') and
            '/' not in value and '\\' not in value and '\x00' not in value and Path(value).name == value)


def _catalog(path):
    data = json.loads(path.read_text(encoding='utf-8'))
    if data.get('formato') != 1 or not isinstance(data.get('matrizes'), dict) or not isinstance(data.get('panoramas'), dict) or not data['panoramas'] or not isinstance(data.get('selecao'), list):
        raise ValueError('catálogo climático inválido')
    matrices = data['matrizes']
    if any(not _basename(matrices.get(key)) for key in ('imagem', 'radiante', 'profundidade')):
        raise ValueError('nomes de matrizes inválidos')
    normalized = {}
    for identifier, item in data['panoramas'].items():
        if not _basename(identifier) or not isinstance(item, dict) or not _basename(item.get('arquivo')) or not item['arquivo'].lower().endswith('.zip'):
            raise ValueError('identificador ou arquivo climático inválido')
        entry = dict(item)
        for key, default in (('yaw', 0), ('horizonte', 0), ('ganho', 1), ('luminanciaAlvo', 1.0)):
            value = entry.get(key, default)
            if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
                raise ValueError(f'{identifier}: {key} inválido')
            entry[key] = value
        if entry['ganho'] <= 0 or not 0 < entry['luminanciaAlvo'] <= 16 or not -90 <= entry['horizonte'] < 90:
            raise ValueError(f'{identifier}: calibragem inválida')
        marks = entry.get('suprimir', [])
        if not isinstance(marks, list):
            raise ValueError(f'{identifier}: supressão inválida')
        for mark in marks:
            if (not isinstance(mark, list) or len(mark) != 3
                    or any(isinstance(v, bool) or not isinstance(v, (int, float))
                           or not math.isfinite(v) for v in mark)
                    or not -90 <= mark[1] <= 90 or not 0 < mark[2] <= 20):
                raise ValueError(f'{identifier}: região de supressão inválida')
        entry['suprimir'] = marks
        normalized[identifier] = entry
    for rule in data['selecao']:
        if not isinstance(rule, dict) or rule.get('para') not in normalized:
            raise ValueError('seleção climática inválida')
    return matrices, normalized, data['selecao']


def _members(archive, matrices):
    found = []
    for key in ('imagem', 'radiante'):
        matches = [item for item in archive.infolist() if not item.is_dir() and PurePosixPath(item.filename).name == matrices[key]]
        if len(matches) != 1:
            raise ValueError(f'matriz {matrices[key]} ausente ou ambígua')
        found.append(matches[0])
    return found


def _fingerprint(path, matrices):
    stat = path.stat()
    with zipfile.ZipFile(path) as archive:
        members = _members(archive, matrices)
        return {'tamanho': stat.st_size, 'mtime_ns': stat.st_mtime_ns, 'crc': [member.CRC for member in members]}


def _member_bytes(archive, members, digest):
    result = []
    for member in members:
        chunks = []
        digest.update(struct.pack('<Q', member.file_size))
        with archive.open(member) as stream:
            for block in iter(lambda: stream.read(1024 * 1024), b''):
                digest.update(block)
                chunks.append(block)
        result.append(b''.join(chunks))
    return result


def _exr_header(data):
    if len(data) < 9 or data[:4] != b'\x76\x2f\x31\x01':
        raise ValueError('EXR inválido')
    pos = 8
    attrs = {}
    def cstring(offset):
        end = data.index(b'\0', offset)
        return data[offset:end], end + 1
    try:
        while data[pos] != 0:
            name, pos = cstring(pos)
            kind, pos = cstring(pos)
            size = struct.unpack_from('<I', data, pos)[0]
            pos += 4
            value = data[pos:pos + size]
            if len(value) != size:
                raise ValueError('cabeçalho EXR truncado')
            attrs[name] = (kind, value)
            pos += size
        kind, window = attrs[b'dataWindow']
        if kind != b'box2i' or len(window) != 16:
            raise ValueError('dataWindow EXR inválida')
        x0, y0, x1, y1 = struct.unpack('<4i', window)
        kind, channels = attrs[b'channels']
        if kind != b'chlist':
            raise ValueError('canais EXR inválidos')
        names = {}
        pos = 0
        while channels[pos] != 0:
            end = channels.index(b'\0', pos)
            name = channels[pos:end]
            pos = end + 1
            pixel, _, xs, ys = struct.unpack_from('<i4sii', channels, pos)
            pos += 16
            names[name] = (pixel, xs, ys)
        if (x1 - x0 + 1, y1 - y0 + 1) != assets.RADIANCE_SIZE or names != {b'R': (2, 1, 1), b'G': (2, 1, 1), b'B': (2, 1, 1)}:
            raise ValueError('EXR deve ser RGB float 2048×1024')
    except (IndexError, KeyError, ValueError, struct.error) as error:
        raise ValueError('cabeçalho EXR inválido') from error


def rgb9e5(rgb):
    import numpy as np
    rgb = np.clip(rgb, 0, 65408)
    maximum = rgb.max(axis=-1)
    exponent = np.clip(np.floor(np.log2(np.maximum(maximum, 2.0 ** -16))) + 16, 0, 31).astype(np.int32)
    scale = np.exp2(exponent - 24)
    exponent = np.minimum(exponent + (np.rint(maximum / scale) >= 512), 31)
    scale = np.exp2(exponent - 24)
    mantissa = np.minimum(np.rint(rgb / scale[..., None]), 511).astype(np.uint32)
    return (mantissa[..., 0] | (mantissa[..., 1] << 9) | (mantissa[..., 2] << 18) | (exponent.astype(np.uint32) << 27)).astype('<u4')


def read_radiance(data):
    import numpy as np
    _exr_header(data)
    command = ['ffmpeg', '-nostdin', '-v', 'error', '-threads', '2', '-f', 'exr_pipe', '-frame_size', str(len(data)), '-i', 'pipe:0', '-frames:v', '1', '-pix_fmt', 'gbrpf32le', '-f', 'rawvideo', 'pipe:1']
    result = subprocess.run(command, input=data, check=False, capture_output=True)
    if result.returncode != 0:
        raise ValueError(f'EXR não decodificado: {result.stderr.decode(errors="replace").strip()}')
    raw = result.stdout
    width, height = assets.RADIANCE_SIZE
    if len(raw) != 3 * width * height * 4:
        raise ValueError('tamanho EXR decodificado inválido')
    planes = np.frombuffer(raw, dtype='<f4').reshape(3, height, width)
    rgb = np.stack((planes[2], planes[0], planes[1]), axis=-1)
    if not np.isfinite(rgb).all():
        raise ValueError('EXR contém valores não finitos')
    np.clip(rgb, 0, 65408, out=rgb)
    return rgb


def alignment(ldr, hdr):
    import numpy as np
    srgb = np.asarray(ldr, dtype=np.float64) / 255
    linear = np.where(srgb <= .04045, srgb / 12.92, ((srgb + .055) / 1.055) ** 2.4)
    luminance = np.array([.2126, .7152, .0722])
    a = np.log2(np.maximum(linear @ luminance, 1e-5))
    b = np.log2(np.maximum(np.asarray(hdr, dtype=np.float64) @ luminance, 1e-5))
    if a.shape != (128, 256) or b.shape != a.shape:
        raise ValueError('malha de alinhamento inválida')
    a -= a.mean(axis=1, keepdims=True)
    b -= b.mean(axis=1, keepdims=True)
    norm = np.linalg.norm(a) * np.linalg.norm(b)
    if not np.isfinite(norm) or norm == 0:
        raise ValueError('alinhamento indeterminado: imagens sem contraste')
    corr = np.fft.irfft(np.sum(np.fft.rfft(a, axis=1) * np.conj(np.fft.rfft(b, axis=1)), axis=0), n=256) / norm
    best_x = int(np.argmax(corr))
    signed_x = best_x if best_x <= 128 else best_x - 256
    scores_y = []
    for shift in range(-2, 3):
        aa = a[max(0, shift):min(128, 128 + shift)]
        bb = b[max(0, -shift):min(128, 128 - shift)]
        denominator = np.linalg.norm(aa) * np.linalg.norm(bb)
        scores_y.append(float(np.sum(aa * bb) / denominator) if denominator else 0.0)
    best_y = int(np.argmax(scores_y)) - 2
    score = float(corr[0])
    gain_x = float(corr[best_x] - score)
    gain_y = scores_y[best_y + 2] - scores_y[2]
    result = {'correlacao': score, 'correlacao_x': float(corr[best_x]),
              'deslocamento_x_graus': float(signed_x * 360 / 256), 'ganho_x': gain_x,
              'correlacao_y': scores_y[best_y + 2], 'deslocamento_y_linhas': float(best_y),
              'ganho_y': float(gain_y)}
    if score < .50 or (abs(signed_x) > 2 and gain_x > .10) or (abs(best_y) > 1 and gain_y > .10):
        raise ValueError(f'panoramas desalinhados: {result}')
    return result


def suppress(rgb, marks):
    import numpy as np
    height, width = rgb.shape[:2]
    for azimuth, elevation, radius in marks:
        center_x = ((azimuth / 360 + .5) % 1) * width - .5
        center_y = (.5 - elevation / 180) * height - .5
        cosine = max(abs(math.cos(math.radians(elevation))), .15)
        rx = 1.5 * radius * width / (360 * cosine)
        ry = 1.5 * radius * height / 180
        xs = np.arange(math.floor(center_x - rx), math.ceil(center_x + rx) + 1)
        xs = np.unique(xs % width)
        ys = np.arange(max(0, math.floor(center_y - ry)), min(height, math.ceil(center_y + ry) + 1))
        dx = ((xs - center_x + width / 2) % width - width / 2) * (360 / width) * cosine
        dy = (ys - center_y) * (180 / height)
        distance = np.hypot(dy[:, None], dx[None, :])
        inside = distance < radius
        if not inside.any():
            continue
        ring = (distance >= 1.15 * radius) & (distance <= 1.5 * radius)
        if not ring.any():
            raise ValueError('região de supressão pequena demais para o anel')
        region = rgb[np.ix_(ys, xs)]
        replacement = np.median(region[ring, :3], axis=0)
        t = np.clip((distance[inside] / radius - .70) / .30, 0, 1)
        blend = (t * t * (3 - 2 * t))[:, None]
        region[inside, :3] = replacement * (1 - blend) + region[inside, :3] * blend
        rgb[np.ix_(ys, xs)] = region
    return rgb


def sky_radiance(rgb, horizon):
    import numpy as np
    height = rgb.shape[0]
    elevation = 90 - (np.arange(height) + .5) * 180 / height
    sky = elevation > horizon
    if not sky.any():
        raise ValueError('horizonte sem linha celeste')
    scene_elevation = 4 + (elevation - horizon) * (90 - 4) / (90 - horizon)
    radians = np.deg2rad(scene_elevation)
    weights = np.maximum(np.sin(radians), 0) * np.cos(radians) * sky
    if not weights.any():
        raise ValueError('horizonte sem hemisfério superior')
    diffuse = (rgb.mean(axis=1) * weights[:, None]).sum(axis=0) / weights.sum()
    first_ground = int(np.count_nonzero(sky))
    if first_ground < height:
        fade = np.linspace(1, 0, height - first_ground + 1, dtype=np.float32)[1:]
        rgb[first_ground:] = rgb[first_ground - 1][None, :, :] * fade[:, None, None]
    return rgb, diffuse.tolist()


def radiance_analysis(rgb, horizon):
    import numpy as np
    height, width = rgb.shape[:2]
    sky_rows = 90 - (np.arange(height) + .5) * 180 / height > horizon
    luminance = rgb @ np.array([.2126, .7152, .0722])
    def metrics(values):
        return {name: float(value) for name, value in zip(
            ('p50', 'p90', 'p99_9', 'maximo'),
            (*np.percentile(values, (50, 90, 99.9)), np.max(values)))}
    sky = luminance[sky_rows]
    if not sky.size:
        raise ValueError('horizonte sem linha celeste')
    quadrants = []
    midpoint = max(1, sky.shape[0] // 2)
    for rows in (sky[:midpoint], sky[midpoint:] if midpoint < sky.shape[0] else sky[:midpoint]):
        for columns in (slice(0, width // 2), slice(width // 2, width)):
            quadrants.append(metrics(rows[:, columns]))
    return {'global': metrics(sky), 'quadrantes': quadrants}


def photometry(pixels, rgb, horizon):
    import numpy as np

    def sky_sample(image):
        height = image.shape[0]
        rows = np.arange(0, height, 8)
        rows = rows[90 - (rows + .5) * 180 / height > horizon]
        if not rows.size:
            raise ValueError('horizonte sem amostra celeste')
        return image[rows, ::8, :3]

    hdr = sky_sample(rgb)
    display = sky_sample(pixels).astype(np.float64) / 255
    display = np.where(display <= .04045, display / 12.92, ((display + .055) / 1.055) ** 2.4)
    result = {'p90Hdr': float(np.percentile(hdr @ np.array([.2126, .7152, .0722]), 90)),
              'p90Display': float(np.percentile(display, 90))}
    if any(not math.isfinite(value) or value <= 0 for value in result.values()):
        raise ValueError('matriz sem luminância positiva')
    return result


def calibration(item, analysis):
    photo = analysis['fotometria']
    hdr, display = photo['p90Hdr'], photo['p90Display']
    if any(isinstance(value, bool) or not isinstance(value, (int, float))
           or not math.isfinite(value) or value <= 0 for value in (hdr, display)):
        raise ValueError('fotometria sem luminância positiva')
    radiant = item['luminanciaAlvo'] * item['ganho'] / hdr
    visible = radiant * hdr / display
    if not all(math.isfinite(value) and value > 0 for value in (radiant, visible)):
        raise ValueError('ganho fotométrico inválido')
    return radiant, visible


@lru_cache(maxsize=1)
def _ffmpeg_version():
    return subprocess.run(['ffmpeg', '-version'], check=True, capture_output=True,
                          text=True).stdout.splitlines()[0]


def _mip(rgb):
    import numpy as np
    height, width = rgb.shape[:2]
    if height > 1:
        rgb = (rgb[0::2] + rgb[1::2]) * .5
    if width > 1:
        rgb = (rgb[:, 0::2] + rgb[:, 1::2]) * .5
    rgb = (np.roll(rgb, 1, axis=1) + 2 * rgb + np.roll(rgb, -1, axis=1)) * .25
    above = np.concatenate((rgb[:1], rgb[:-1]), axis=0)
    below = np.concatenate((rgb[1:], rgb[-1:]), axis=0)
    return (above + 2 * rgb + below) * .25


def _convert(stream, png, exr, item, library):
    import io
    import numpy as np
    from PIL import Image
    with Image.open(io.BytesIO(png)) as image:
        if image.size != (8192, 4096) or image.mode != 'RGB' or image.format != 'PNG':
            raise ValueError('PNG deve ser RGB 8192×4096')
        sample = np.asarray(image.resize((256, 128), Image.Resampling.BOX))
        pixels = np.array(image.resize(assets.SKY_SIZE, Image.Resampling.LANCZOS).convert('RGBA'))
    rgb = read_radiance(exr)
    sample_hdr = rgb.reshape(128, 8, 256, 8, 3).mean(axis=(1, 3))
    comparison = alignment(sample, sample_hdr)
    analysis = {'alinhamento': comparison, 'radiancia': radiance_analysis(rgb, item['horizonte'])}
    marks = item['suprimir']
    suppress(pixels, marks)
    suppress(rgb, marks)
    analysis['fotometria'] = photometry(pixels, rgb, item['horizonte'])
    blocks = np.empty(assets.SKY_BYTES, dtype=np.uint8)
    os.environ['OMP_NUM_THREADS'] = '2'
    encoder = ctypes.CDLL(str(library.resolve())).compress_texture
    encoder.argtypes = (ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p)
    encoder.restype = None
    encoder(pixels.ctypes.data, *assets.SKY_SIZE, 1, blocks.ctypes.data)
    stream.write(memoryview(blocks))
    del pixels, blocks
    rgb, diffuse = sky_radiance(rgb, item['horizonte'])
    while True:
        packed = rgb9e5(rgb)
        stream.write(memoryview(packed).cast('B'))
        if rgb.shape[:2] == (1, 1):
            break
        rgb = _mip(rgb)
    if stream.tell() != assets.PAYLOAD_BYTES:
        raise ValueError('tamanho de panorama inválido')
    return {'difusa': diffuse, 'analise': analysis}


def _metadata(path):
    try:
        data = json.loads(path.read_text(encoding='utf-8'))
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def _valid_metadata(row, item, current=True):
    diffuse = row.get('difusa')
    analysis = row.get('analise')
    def finite_tree(value):
        if isinstance(value, dict):
            return bool(value) and all(finite_tree(v) for v in value.values())
        if isinstance(value, list):
            return bool(value) and all(finite_tree(v) for v in value)
        return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value)
    photo = analysis.get('fotometria') if isinstance(analysis, dict) else None
    return (isinstance(analysis, dict) and set(analysis) == {'alinhamento', 'radiancia', 'fotometria'}
            and finite_tree(analysis)
            and isinstance(photo, dict) and all(
                isinstance(photo.get(key), (int, float)) and not isinstance(photo.get(key), bool)
                and math.isfinite(photo[key]) and photo[key] > 0 for key in ('p90Hdr', 'p90Display'))
            and all(isinstance(row.get(key), (int, float)) and not isinstance(row.get(key), bool)
                    and math.isfinite(row[key]) and row[key] > 0 for key in ('ganho', 'ganhoCeu'))
            and (not current or all(key not in row or row[key] == item[key] for key in ('yaw', 'horizonte')))
            and isinstance(diffuse, list) and len(diffuse) == 3
            and all(isinstance(value, (int, float)) and not isinstance(value, bool)
                    and math.isfinite(value) and value >= 0 for value in diffuse)
            and isinstance(row.get('sha256'), str)
            and re.fullmatch(r'[0-9a-f]{64}', row['sha256']) is not None)


def prepare(sources, identifier):
    catalog_path = project.climate_path()
    if catalog_path is None:
        raise ValueError('projeto sem catálogo climático')
    matrices, entries, selection = _catalog(catalog_path)
    if identifier not in entries:
        raise ValueError('panorama desconhecido')
    folder = project.BUILD / 'clima'
    folder.mkdir(parents=True, exist_ok=True)
    library = host.ENGINE / 'build' / host.DAYLIGHT
    catalog_signature = _digest({'matrizes': matrices, 'panoramas': entries, 'selecao': selection})
    with (folder / '.prepare.lock').open('a+b') as lock:
        host.lock_file(lock)
        try:
            item = entries[identifier]
            zip_path = Path(sources) / item['arquivo']
            with zipfile.ZipFile(zip_path) as archive:
                members = _members(archive, matrices)
                stat = zip_path.stat()
                fingerprint = {'tamanho': stat.st_size, 'mtime_ns': stat.st_mtime_ns, 'crc': [m.CRC for m in members]}
                digest = hashlib.sha256()
                for part in (Path(__file__), host.ENGINE / 'scene' / 'blocks.cpp'):
                    with part.open('rb') as file:
                        for block in iter(lambda: file.read(1024 * 1024), b''):
                            digest.update(block)
                digest.update(_encode(_ffmpeg_version()))
                digest.update(_encode({key: item[key] for key in ('horizonte', 'suprimir')}))
                png, exr = _member_bytes(archive, members, digest)
            signature = digest.hexdigest()
            destination = folder / (signature + '.pan')
            metadata_path = folder / 'meta' / (identifier + '.json')
            old = _metadata(metadata_path)
            reuse = (_valid_metadata(old, item, current=False) and old.get('assinatura_id') == signature and old.get('arquivo') == destination.name and destination.is_file() and not destination.is_symlink() and destination.stat().st_size == assets.PAYLOAD_BYTES and old.get('sha256') == _file_hash(destination))
            if reuse:
                converted = {'difusa': old['difusa'], 'analise': old['analise']}
                blob_hash = old['sha256']
            else:
                if shutil.disk_usage(folder).free < 512 * 1024 * 1024:
                    raise OSError('espaço insuficiente para conversão climática')
                result = []
                def write_blob(stream):
                    result.append(_convert(stream, png, exr, item, library))
                _atomic(destination, write_blob)
                converted = result[0]
                blob_hash = _file_hash(destination)
            gain, sky_gain = calibration(item, converted['analise'])
            meta = {'catalogo': catalog_signature, 'assinatura_id': signature, 'fingerprint': fingerprint, 'sha256': blob_hash, 'arquivo': destination.name, 'yaw': item['yaw'], 'horizonte': item['horizonte'], 'ganho': gain, 'ganhoCeu': sky_gain, **converted}
            _json_write(metadata_path, meta)
            all_meta = {name: _metadata(folder / 'meta' / (name + '.json')) for name in entries}
            valid = True
            for name, row in all_meta.items():
                filename = row.get('arquivo')
                if row.get('catalogo') != catalog_signature or not _valid_metadata(row, entries[name]) or not isinstance(filename, str) or not re.fullmatch(r'[0-9a-f]{64}\.pan', filename) or row.get('assinatura_id') != filename[:-4] or not (folder / filename).is_file() or (folder / filename).is_symlink() or (folder / filename).stat().st_size != assets.PAYLOAD_BYTES:
                    valid = False
                    break
                try:
                    current = _fingerprint(Path(sources) / entries[name]['arquivo'], matrices)
                except (OSError, ValueError, zipfile.BadZipFile):
                    valid = False
                    break
                if row.get('fingerprint') != current:
                    valid = False
                    break
            index = folder / 'panoramas.json'
            published_signature = None
            if valid:
                published_signature = _digest({'catalogo': catalog_signature, 'ids': {name: row['assinatura_id'] for name, row in all_meta.items()}})
                published = {'formato': 1, 'assinatura': published_signature, 'panoramas': {name: {key: row[key] for key in ('arquivo', 'yaw', 'horizonte', 'ganho', 'ganhoCeu', 'difusa')} for name, row in all_meta.items()}, 'selecao': selection}
                _json_write(index, published)
            return {'id': identifier, 'reuso': reuse, 'bytes': assets.PAYLOAD_BYTES, 'publicado': valid, 'assinatura': published_signature, 'indice': str(index.resolve()) if valid else None, 'ganho': gain, 'ganhoCeu': sky_gain, **converted}
        finally:
            host.unlock_file(lock)


def _handler(args):
    return prepare(args.sources, args.id)


def _arguments(parser):
    parser.add_argument('--sources', type=Path, required=True)
    parser.add_argument('id')
    parser.set_defaults(handler=_handler)


def register(commands):
    climate = commands.add_parser('climate', help='Operações de clima')
    subcommands = climate.add_subparsers(dest='climate_command', required=True)
    _arguments(subcommands.add_parser('prepare', help='Preparar panorama climático'))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    _arguments(parser)
    args = parser.parse_args()
    print(json.dumps(args.handler(args), ensure_ascii=False, allow_nan=False))


if __name__ == '__main__':
    main()
