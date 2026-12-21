"""Prepara o pacote de áudio, as falas e os créditos da ocorrência a partir dos manifestos."""
import argparse
from array import array
import ctypes as C
import hashlib
import json
import math
import os
from pathlib import Path
import struct
import sys
from tempfile import NamedTemporaryFile


MAGIC = b'VAUDIO01'
STREAM_HEADER = struct.Struct('<8sII')
CLIP_HEADER = struct.Struct('<BBHIIHHI')
LOOP_NAME = struct.Struct('<H')
LOOP_MIX = struct.Struct('<ffff')

SFM_READ = 0x10
SFM_WRITE = 0x20
SFC_SET_CLIPPING = 0x10C0
SF_FORMAT_WAV = 0x010000
SF_FORMAT_IMA_ADPCM = 0x0012


class SoundFileInfo(C.Structure):
    # Layout de SF_INFO em sndfile.h.
    _fields_ = [('frames', C.c_int64), ('samplerate', C.c_int), ('channels', C.c_int),
                ('format', C.c_int), ('sections', C.c_int), ('seekable', C.c_int)]


class Codec:
    def __init__(self):
        self.lib = C.CDLL('libsndfile.so.1')
        self.lib.sf_open.argtypes = [C.c_char_p, C.c_int, C.POINTER(SoundFileInfo)]
        self.lib.sf_open.restype = C.c_void_p
        self.lib.sf_readf_short.argtypes = [C.c_void_p, C.POINTER(C.c_short), C.c_int64]
        self.lib.sf_readf_short.restype = C.c_int64
        self.lib.sf_writef_short.argtypes = [C.c_void_p, C.POINTER(C.c_short), C.c_int64]
        self.lib.sf_writef_short.restype = C.c_int64
        self.lib.sf_command.argtypes = [C.c_void_p, C.c_int, C.c_void_p, C.c_int]
        self.lib.sf_command.restype = C.c_int
        self.lib.sf_error.argtypes = [C.c_void_p]
        self.lib.sf_error.restype = C.c_int
        self.lib.sf_strerror.argtypes = [C.c_void_p]
        self.lib.sf_strerror.restype = C.c_char_p
        self.lib.sf_close.argtypes = [C.c_void_p]
        self.lib.sf_close.restype = C.c_int

    def error(self, clip, handle, action='decodificar'):
        detail = self.lib.sf_strerror(handle).decode('utf-8', errors='replace')
        return ValueError(f'{clip}: falha ao {action} áudio: {detail}')

    def decode(self, clip, label=None):
        label = label or str(clip)
        info = SoundFileInfo()
        handle = self.lib.sf_open(os.fsencode(clip), SFM_READ, C.byref(info))
        if not handle:
            raise self.error(label, None)
        try:
            if info.channels not in (1, 2):
                raise ValueError(f'{label}: formato de áudio inválido ({info.channels} canais)')
            if not 0 < info.samplerate <= 384000:
                raise ValueError(f'{label}: taxa de amostragem fora do suportado ({info.samplerate} Hz)')
            # SFC_SET_CLIPPING: satura a conversão para i16 sem deixar o sinal transbordar.
            self.lib.sf_command(handle, SFC_SET_CLIPPING, None, 1)
            block_frames = 8192
            block = (C.c_short * (block_frames * info.channels))()
            raw = memoryview(block).cast('B')
            pcm = array('h')
            while True:
                frames = self.lib.sf_readf_short(handle, block, block_frames)
                if frames < 0 or self.lib.sf_error(handle):
                    raise self.error(label, handle)
                if not frames:
                    break
                if info.channels == 1:
                    pcm.frombytes(raw[:frames * 2])
                else:
                    pcm.extend((block[i] + block[i + 1]) // 2 for i in range(0, frames * 2, 2))
            if not pcm or (info.seekable and len(pcm) < info.frames):
                raise ValueError(f'{label}: áudio vazio ou incompleto')
            return info.samplerate, pcm
        finally:
            self.lib.sf_close(handle)

    def encode_ima(self, pcm, sample_rate, label):
        if not pcm:
            raise ValueError(f'{label}: áudio vazio')
        temporary = NamedTemporaryFile(mode='wb', suffix='.wav', delete=False)
        path = Path(temporary.name)
        temporary.close()
        handle = None
        try:
            info = SoundFileInfo(samplerate=sample_rate, channels=1,
                                 format=SF_FORMAT_WAV | SF_FORMAT_IMA_ADPCM)
            handle = self.lib.sf_open(os.fsencode(path), SFM_WRITE, C.byref(info))
            if not handle:
                raise self.error(label, None, 'codificar')
            buffer = (C.c_short * len(pcm)).from_buffer(pcm)
            written = 0
            while written < len(pcm):
                count = min(65536, len(pcm) - written)
                pointer = C.cast(C.addressof(buffer) + written * 2, C.POINTER(C.c_short))
                result = self.lib.sf_writef_short(handle, pointer, count)
                if result <= 0 or self.lib.sf_error(handle):
                    raise self.error(label, handle, 'codificar')
                written += result
            if self.lib.sf_close(handle):
                handle = None
                raise ValueError(f'{label}: falha ao fechar a codificação IMA ADPCM')
            handle = None
            block_align, data = read_ima_wav(path, sample_rate, len(pcm), label)
            return block_align, data
        finally:
            if handle:
                self.lib.sf_close(handle)
            path.unlink(missing_ok=True)


def read_ima_wav(path, sample_rate, sample_count, label):
    raw = path.read_bytes()
    if len(raw) < 12 or raw[:4] != b'RIFF' or raw[8:12] != b'WAVE':
        raise ValueError(f'{label}: saída IMA ADPCM inválida')
    block_align = None
    data = None
    position = 12
    while position + 8 <= len(raw):
        chunk = raw[position:position + 4]
        size = struct.unpack_from('<I', raw, position + 4)[0]
        start = position + 8
        if start + size > len(raw):
            raise ValueError(f'{label}: bloco {chunk!r} truncado no WAV temporário')
        if chunk == b'fmt ':
            if size < 16:
                raise ValueError(f'{label}: cabeçalho fmt inválido no WAV temporário')
            tag, channels, rate, _, block_align, bits = struct.unpack_from('<HHIIHH', raw, start)
            if tag != 0x11 or channels != 1 or rate != sample_rate or bits != 4 or block_align <= 4:
                raise ValueError(f'{label}: WAV temporário não é IMA ADPCM mono 4 bits')
            if size >= 20:
                extra_size, samples_per_block = struct.unpack_from('<HH', raw, start + 16)
                if extra_size >= 2 and samples_per_block != (block_align - 4) * 2 + 1:
                    raise ValueError(f'{label}: amostras por bloco inconsistentes no WAV temporário')
        elif chunk == b'data':
            data = raw[start:start + size]
        position = start + size + (size & 1)
    if block_align is None or data is None:
        raise ValueError(f'{label}: WAV temporário sem fmt ou data')
    samples_per_block = (block_align - 4) * 2 + 1
    expected = ((sample_count + samples_per_block - 1) // samples_per_block) * block_align
    if len(data) != expected:
        raise ValueError(f'{label}: data IMA ADPCM com {len(data)} bytes, esperado {expected}')
    for offset in range(0, len(data), block_align):
        _, index, reserved = struct.unpack_from('<hBB', data, offset)
        if index > 88:
            raise ValueError(f'{label}: índice de passo {index} inválido no bloco IMA ADPCM')
        if reserved != 0:
            raise ValueError(f'{label}: byte reservado não zero no bloco IMA ADPCM')
    return block_align, data


def quote_cpp(text):
    escaped = []
    for character in text:
        code = ord(character)
        if character == '\\':
            escaped.append('\\\\')
        elif character == '"':
            escaped.append('\\"')
        elif character == '\n':
            escaped.append('\\n')
        elif character == '\r':
            escaped.append('\\r')
        elif character == '\t':
            escaped.append('\\t')
        elif code < 0x20 or code == 0x7F:
            escaped.append(f'\\{code:03o}')
        else:
            escaped.append(character)
    return '"' + ''.join(escaped) + '"'


def load_catalog(catalog):
    try:
        return json.loads(catalog.read_text(encoding='utf-8'))
    except OSError as error:
        raise ValueError(f'falta o catálogo de entrevistas {catalog}: {error}') from error


def estimate_duration(text):
    return max(1.8, len(text) / 14.0)


def line_label(text, title=None, max_chars=48):
    if isinstance(title, str) and title.strip():
        return title
    collapsed = ' '.join(text.replace('\r', ' ').replace('\n', ' ').split())
    if len(collapsed) > max_chars:
        return collapsed[:max_chars] + '...'
    return collapsed


def _collect_npc_lines(npcs):
    if not isinstance(npcs, dict):
        raise ValueError('studio.npcs deve ser um objeto')
    entries = []
    natural_index = 0

    def add_line(npc_id, speaker_name, voice_actor, section, line):
        nonlocal natural_index
        if not isinstance(line, dict):
            raise ValueError(f'{npc_id}: fala inválida')
        text_value = line.get('text')
        if not isinstance(text_value, str) or not text_value.strip() or '\x00' in text_value:
            raise ValueError(f'{npc_id}: fala sem texto válido')
        title = line.get('title')
        if title is not None and (not isinstance(title, str) or '\x00' in title):
            raise ValueError(f'{npc_id}: título de fala inválido')
        if section is not None and (not isinstance(section, str) or not section.strip() or '\x00' in section):
            raise ValueError(f'{npc_id}: categoria de fala inválida')
        legacy_order = line.get('legacy_order')
        if legacy_order is not None and (type(legacy_order) is not int or legacy_order < 0):
            raise ValueError(f'{npc_id}: legacy_order inválido')
        cpp_id = line.get('id')
        if cpp_id is not None and not isinstance(cpp_id, str):
            raise ValueError(f'{npc_id}: identificador de fala inválido')
        entries.append((
            legacy_order,
            natural_index,
            {
                'npc_id': npc_id,
                'name': cpp_id,
                'actor': speaker_name,
                'actor_index': voice_actor,
                'text_str': text_value,
                'text': text_value.encode('utf-8'),
                'section': section,
                'title': title if (isinstance(title, str) and title != '') else None,
            },
        ))
        natural_index += 1

    for npc_id, npc in npcs.items():
        if not isinstance(npc, dict):
            raise ValueError(f'{npc_id}: dados de NPC inválidos')
        speaker_name = npc.get('name')
        if not isinstance(speaker_name, str) or not speaker_name.strip() or '\x00' in speaker_name:
            raise ValueError(f'{npc_id}: nome de NPC inválido')
        voice_actor = npc.get('voice_actor')
        if voice_actor is not None and (type(voice_actor) is not int or voice_actor < 0):
            raise ValueError(f'{npc_id}: voice_actor inválido')
        categories = npc.get('categories')
        if not isinstance(categories, list):
            raise ValueError(f'{npc_id}: lista de categorias inválida')
        for category in categories:
            if not isinstance(category, dict):
                raise ValueError(f'{npc_id}: categoria inválida')
            section = category.get('name')
            lines = category.get('lines')
            if not isinstance(lines, list):
                raise ValueError(f'{npc_id}/{section}: lista de falas inválida')
            for line in lines:
                add_line(npc_id, speaker_name, voice_actor, section, line)
        uncategorized = npc.get('uncategorized', [])
        if not isinstance(uncategorized, list):
            raise ValueError(f'{npc_id}: lista uncategorized inválida')
        for line in uncategorized:
            add_line(npc_id, speaker_name, voice_actor, None, line)

    ordered = [item for _, _, item in sorted(entries, key=lambda e: (e[0] is None, e[0] or 0, e[1]))]
    return ordered


def recordings(catalog, dubbing, engine_dir):
    data = load_catalog(catalog)
    if not isinstance(data, dict):
        raise ValueError(f'{catalog}: catálogo de falas deve ser um objeto')
    studio = data.get('studio')
    if not isinstance(studio, dict) or 'npcs' not in studio:
        raise ValueError(f'{catalog}: bloco studio.npcs ausente')
    raw_lines = _collect_npc_lines(studio['npcs'])
    matches = []
    for line in raw_lines:
        label = line['name'] or line_label(line['text_str'], line['title'])
        text = line['text']
        if len(text) > 0xFFFF:
            raise ValueError(f'{label}: legenda longa demais para o pacote')
        digest = hashlib.sha256(text).hexdigest()
        stem = f'fala_{line["actor"]}_{digest}'
        clip = dubbing / f'{stem}.mp3'
        ogg = engine_dir / 'voices' / f'{stem}.ogg'
        if clip.is_file():
            source = clip
            fallback = False
            has_audio = True
        elif ogg.is_file():
            source = ogg
            fallback = True
            has_audio = True
        else:
            source = None
            fallback = False
            has_audio = False
            cat = line['section'] if line['section'] is not None else 'sem categoria'
            print(f'Aviso: fala sem gravação ({line["npc_id"]} · {cat} · "{label}") — esperado {stem}.mp3 ou {stem}.ogg',
                  file=sys.stderr)
        if has_audio and line['actor_index'] is None:
            cat = line['section'] if line['section'] is not None else 'sem categoria'
            print(f'Aviso: fala com áudio ignorada por falta de voice_actor ({line["npc_id"]} · {cat} · "{label}")',
                  file=sys.stderr)
            has_audio = False
        matches.append({
            **line,
            'clip': source,
            'fallback': fallback,
            'has_audio': has_audio,
            'seconds': estimate_duration(line['text_str']),
        })
    return matches


def load_sounds(sounds_path, root):
    try:
        manifest = json.loads(sounds_path.read_text(encoding='utf-8'))
    except OSError as error:
        raise ValueError(f'falta o manifesto sonoro {sounds_path}: {error}') from error
    if not isinstance(manifest, dict):
        raise ValueError(f'{sounds_path}: manifesto sonoro deve ser um objeto')
    licenses = manifest.get('licenses')
    raw_effects = manifest.get('effects')
    raw_loops = manifest.get('loops')
    if not isinstance(licenses, dict) or not all(isinstance(k, str) and isinstance(v, str)
                                                 for k, v in licenses.items()):
        raise ValueError(f'{sounds_path}: licenses inválido')
    if not isinstance(raw_effects, list) or not isinstance(raw_loops, list):
        raise ValueError(f'{sounds_path}: effects/loops inválidos')

    effects = []
    names = set()
    for item in raw_effects:
        if not isinstance(item, dict):
            raise ValueError(f'{sounds_path}: efeito inválido')
        name = item.get('name')
        source = item.get('source')
        loop = item.get('loop')
        license_key = item.get('license')
        if (not isinstance(name, str) or not name or not name.isascii()
                or len(name.encode('ascii')) > 0xFFFF):
            raise ValueError(f'{sounds_path}: nome de efeito inválido: {name!r}')
        if name in names:
            raise ValueError(f'{sounds_path}: efeito repetido: {name}')
        names.add(name)
        if not isinstance(source, str) or not source:
            raise ValueError(f'{name}: source inválido no manifesto')
        clip = root / source
        if not clip.is_file():
            raise ValueError(f'{name}: falta a fonte {clip}')
        if not isinstance(loop, bool):
            raise ValueError(f'{name}: loop deve ser booleano')
        if license_key not in licenses:
            raise ValueError(f'{name}: licença desconhecida {license_key!r}')
        trim = item.get('trim_ms')
        if trim is not None:
            if (not isinstance(trim, list) or len(trim) != 2
                    or any(not isinstance(v, int) or isinstance(v, bool) or v < 0 for v in trim)):
                raise ValueError(f'{name}: trim_ms inválido')
        effects.append({
            'name': name,
            'source_path': source,
            'clip': clip,
            'trim_ms': trim,
            'loop': loop,
            'license': license_key,
        })

    room_path = root / 'unity/Source/room.json'
    try:
        room = json.loads(room_path.read_text(encoding='utf-8'))
    except OSError as error:
        raise ValueError(f'falta a sala de origem para os laços {room_path}: {error}') from error
    nodes = room.get('nodes')
    if not isinstance(nodes, list):
        raise ValueError(f'{room_path}: nodes invalid')

    loops = []
    for item in raw_loops:
        if not isinstance(item, dict):
            raise ValueError(f'{sounds_path}: laço inválido')
        clip = item.get('clip')
        node_name = item.get('node')
        volume = item.get('volume')
        if not isinstance(clip, str) or not clip.isascii() or clip not in names:
            raise ValueError(f'{sounds_path}: laço com clipe desconhecido {clip!r}')
        if not isinstance(node_name, str) or not node_name:
            raise ValueError(f'{sounds_path}: laço sem nó: {clip}')
        if (not isinstance(volume, (int, float)) or isinstance(volume, bool)
                or not math.isfinite(volume) or volume < 0):
            raise ValueError(f'{sounds_path}: volume inválido (deve ser >= 0) no laço {clip}')
        node = next((entry for entry in nodes if entry.get('id') == node_name), None)
        if node is None:
            matches = [entry for entry in nodes if entry.get('clue') == node_name]
            if len(matches) != 1:
                raise ValueError(f'{clip}: nó {node_name!r} ausente ou ambíguo em {room_path}')
            node = matches[0]
        position = node.get('position')
        if not isinstance(position, dict) or not all(
                isinstance(position.get(axis), (int, float)) and not isinstance(position.get(axis), bool)
                and math.isfinite(position.get(axis)) for axis in ('x', 'y', 'z')):
            raise ValueError(f'{clip}: posição inválida no nó {node_name!r}')
        loops.append({
            'clip': clip,
            'node': node_name,
            'position': (float(position['x']), float(position['y']), float(position['z'])),
            'volume': float(volume),
        })
    return licenses, effects, loops


def trim_pcm(label, pcm, sample_rate, trim_ms):
    if trim_ms is None:
        return pcm
    start_ms, end_ms = trim_ms
    first = start_ms * sample_rate // 1000
    last = len(pcm) if end_ms == 0 else end_ms * sample_rate // 1000
    frames = last - first
    if frames <= 0 or first + frames > len(pcm):
        raise ValueError(f'{label}: recorte fora do clipe ({start_ms}..{end_ms} ms, '
                         f'{len(pcm)} amostras a {sample_rate} Hz)')
    return pcm[first:first + frames]


def dialogue_include(constants, topics):
    text = ''.join(constants)
    text += 'inline constexpr Topic topics[]{\n'
    for section, title, key in topics:
        text += f'    {{{quote_cpp(section)}, {quote_cpp(title)}, &{key}}},\n'
    text += '};\n'
    return text


def audio_credits(licenses, effects, loops, ogg_used):
    lines = [
        'Créditos de áudio do VIGÍLIA',
        '============================',
        '',
        f'Efeitos e músicas ({len(effects)})',
        '-------------------',
    ]
    for effect in effects:
        lines.append(f'- {effect["name"]}')
        lines.append(f'  origem: {effect["source_path"]}')
        lines.append(f'  licença [{effect["license"]}]: {licenses[effect["license"]]}')
    lines.append('')
    lines.append('Laços de ambiente')
    lines.append('-----------------')
    if loops:
        for loop in loops:
            x, y, z = loop['position']
            lines.append(f'- {loop["clip"]} no nó "{loop["node"]}" '
                         f'(posição {x:.3f}, {y:.3f}, {z:.3f}; volume {loop["volume"]:.3f})')
    else:
        lines.append('- nenhum')
    lines.append('')
    lines.append('Falas')
    lines.append('-----')
    lines.append('- Lia: voz A, dublagem em PT-BR da ElevenLabs (VIGILIA_Design.md §482).')
    lines.append('- Mara: rodada 2, voz 3, dublagem em PT-BR da ElevenLabs (VIGILIA_Design.md §482).')
    lines.append('- Daren: rodada 4, voz B, dublagem em PT-BR da ElevenLabs (VIGILIA_Design.md §482).')
    lines.append('- Nilo: preset infantil Morena do Narakeet, plano gratuito — protótipo pessoal; '
                 'substituir por dublagem autorizada antes de lançamento comercial (VIGILIA_Design.md §484).')
    lines.append('')
    lines.append('Carências de licença')
    lines.append('--------------------')
    lines.append('- engine/voices/*.ogg: origem não documentada — marcar como carência e regularizar')
    lines.append('  autoria/licença antes de distribuição.')
    if ogg_used:
        lines.append('- Arquivos .ogg usados no pacote: ' + ', '.join(sorted(ogg_used)) + '.')
    return '\n'.join(lines) + '\n'


def write_temporary_text(destination, content):
    destination.parent.mkdir(parents=True, exist_ok=True)
    temporary = NamedTemporaryFile(mode='w', encoding='utf-8', newline='\n',
                                   dir=destination.parent, prefix=f'.{destination.name}.', delete=False)
    try:
        with temporary as handle:
            handle.write(content)
        return Path(temporary.name)
    except Exception:
        Path(temporary.name).unlink(missing_ok=True)
        raise


def build_pack(catalog, dubbing, output, *, sounds_path=None, root=None):
    catalog = catalog.resolve()
    engine_dir = (root / 'engine') if root is not None else catalog.parents[1]
    root = root.resolve() if root is not None else catalog.parents[2]
    sounds_path = sounds_path.resolve() if sounds_path is not None else catalog.with_name('sounds.json')
    interviews = recordings(catalog, dubbing, engine_dir)
    licenses, effects, loops = load_sounds(sounds_path, root)
    voiced = [line for line in interviews if line['has_audio'] and line['actor_index'] is not None]

    codec = Codec()
    constants = []
    topics = []
    ogg_used = set()
    output.parent.mkdir(parents=True, exist_ok=True)
    pack_temp = NamedTemporaryFile(mode='wb', dir=output.parent, prefix=f'.{output.name}.', delete=False)
    pack_path = Path(pack_temp.name)
    dialogue_path = None
    credits_path = None
    try:
        with pack_temp as pack:
            pack.write(STREAM_HEADER.pack(MAGIC, len(effects) + len(voiced), len(loops)))
            for effect in effects:
                label = f'efeito {effect["name"]}'
                sample_rate, pcm = codec.decode(effect['clip'], label)
                pcm = trim_pcm(label, pcm, sample_rate, effect['trim_ms'])
                block_align, data = codec.encode_ima(pcm, sample_rate, label)
                name = effect['name'].encode('ascii')
                pack.write(CLIP_HEADER.pack(
                    0, 255, len(name), sample_rate, len(pcm), block_align,
                    1 if effect['loop'] else 0, len(data)))
                pack.write(name)
                pack.write(data)
            for line in interviews:
                seconds = line['seconds']
                text = line['text']
                if line['has_audio'] and line['actor_index'] is not None:
                    label = f'fala {line["name"] or line_label(line["text_str"], line["title"])}'
                    sample_rate, pcm = codec.decode(line['clip'], label)
                    if not pcm:
                        raise ValueError(f'{label}: gravação vazia')
                    block_align, data = codec.encode_ima(pcm, sample_rate, label)
                    pack.write(CLIP_HEADER.pack(
                        1, line['actor_index'], len(text), sample_rate, len(pcm), block_align, 0, len(data)))
                    pack.write(text)
                    pack.write(data)
                    seconds = len(pcm) / sample_rate
                    if line['fallback']:
                        ogg_used.add(line['clip'].name)
                cpp_id = line['name']
                if (cpp_id and cpp_id.isascii() and cpp_id.isidentifier()
                        and line['actor_index'] is not None):
                    constants.append(
                        f'constexpr Line {cpp_id}{{{line["actor"]}, '
                        f'{quote_cpp(text.decode("utf-8"))}, {seconds:.7f}f}};\n')
                    if line['section'] is not None:
                        topic_title = line['title'] if line['title'] is not None else line_label(line['text_str'])
                        topics.append((line['section'], topic_title, cpp_id))
            for loop in loops:
                name = loop['clip'].encode('ascii')
                pack.write(LOOP_NAME.pack(len(name)))
                pack.write(name)
                x, y, z = loop['position']
                pack.write(LOOP_MIX.pack(x, y, z, loop['volume']))
        credits = audio_credits(licenses, effects, loops, ogg_used)
        dialogue_path = write_temporary_text(output.with_name('dialogue.inc'),
                                             dialogue_include(constants, topics))
        credits_path = write_temporary_text(output.with_name('audio_credits.txt'), credits)
        os.replace(dialogue_path, output.with_name('dialogue.inc'))
        dialogue_path = None
        os.replace(credits_path, output.with_name('audio_credits.txt'))
        credits_path = None
        os.replace(pack_path, output)
        pack_path = None
    finally:
        if pack_path is not None:
            pack_path.unlink(missing_ok=True)
        if dialogue_path is not None:
            dialogue_path.unlink(missing_ok=True)
        if credits_path is not None:
            credits_path.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('catalog', type=Path, help='planta ou catálogo de falas com studio.npcs')
    parser.add_argument('dubbing', type=Path, help='diretório dos MP3 de origem')
    parser.add_argument('output', type=Path, help='caminho de audio.pack')
    parser.add_argument('--sounds', type=Path, default=None, help='caminho opcional para sounds.json')
    parser.add_argument('--root', type=Path, default=None, help='raiz opcional do repositório')
    args = parser.parse_args()
    try:
        build_pack(args.catalog, args.dubbing, args.output, sounds_path=args.sounds, root=args.root)
    except (OSError, ValueError, struct.error) as error:
        parser.exit(1, f'{parser.prog}: {error}\n')


if __name__ == '__main__':
    main()
