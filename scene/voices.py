"""Prepara o áudio e a duração das legendas da ocorrência a partir do mesmo catálogo."""
import argparse
from array import array
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import struct
import sys
from tempfile import NamedTemporaryFile


ACTORS = {'Mara': 0, 'Daren': 1, 'Lia': 2, 'Nilo': 3}
HEADER = struct.Struct('<8sI')
RECORD = struct.Struct('<4I')


class SoundFileInfo(C.Structure):
    # Layout de SF_INFO em sndfile.h.
    _fields_ = [('frames', C.c_int64), ('samplerate', C.c_int), ('channels', C.c_int),
                ('format', C.c_int), ('sections', C.c_int), ('seekable', C.c_int)]


class Decoder:
    def __init__(self):
        self.lib = C.CDLL('libsndfile.so.1')
        self.lib.sf_open.argtypes = [C.c_char_p, C.c_int, C.POINTER(SoundFileInfo)]
        self.lib.sf_open.restype = C.c_void_p
        self.lib.sf_readf_short.argtypes = [C.c_void_p, C.POINTER(C.c_short), C.c_int64]
        self.lib.sf_readf_short.restype = C.c_int64
        self.lib.sf_command.argtypes = [C.c_void_p, C.c_int, C.c_void_p, C.c_int]
        self.lib.sf_command.restype = C.c_int
        self.lib.sf_error.argtypes = [C.c_void_p]
        self.lib.sf_error.restype = C.c_int
        self.lib.sf_strerror.argtypes = [C.c_void_p]
        self.lib.sf_strerror.restype = C.c_char_p
        self.lib.sf_close.argtypes = [C.c_void_p]
        self.lib.sf_close.restype = C.c_int

    def error(self, clip, handle):
        detail = self.lib.sf_strerror(handle).decode('utf-8', errors='replace')
        return ValueError(f'{clip}: falha ao decodificar áudio: {detail}')

    def decode(self, clip):
        info = SoundFileInfo()
        handle = self.lib.sf_open(os.fsencode(clip), 0x10, C.byref(info))  # SFM_READ
        if not handle:
            raise self.error(clip, None)
        try:
            if info.channels not in (1, 2) or info.samplerate <= 0:
                raise ValueError(f'{clip}: formato de áudio inválido')
            # SFC_SET_CLIPPING: satura a conversão para i16 sem deixar o sinal transbordar.
            self.lib.sf_command(handle, 0x10C0, None, 1)
            block_frames = 8192
            block = (C.c_short * (block_frames * info.channels))()
            raw = memoryview(block).cast('B')
            pcm = array('h')
            while True:
                frames = self.lib.sf_readf_short(handle, block, block_frames)
                if frames < 0 or self.lib.sf_error(handle):
                    raise self.error(clip, handle)
                if not frames:
                    break
                if info.channels == 1:
                    pcm.frombytes(raw[:frames * 2])
                else:
                    pcm.extend((block[i] + block[i + 1]) // 2 for i in range(0, frames * 2, 2))
            if not pcm or (info.seekable and len(pcm) < info.frames):
                raise ValueError(f'{clip}: áudio vazio ou incompleto')
            if sys.byteorder != 'little':
                pcm.byteswap()
            return info.samplerate, pcm
        finally:
            self.lib.sf_close(handle)


def recordings(catalog, directory):
    lines = json.loads(catalog.read_text(encoding='utf-8'))
    matches = []
    for name, line in lines.items():
        actor = line['who']
        if not name.isascii() or not name.isidentifier() or actor not in ACTORS:
            raise ValueError(f'Fala inválida: {name} ({actor})')
        # VennRoom.cs aplica SHA256 ao UTF-8 original, sem normalizar o texto.
        text = line['text'].encode('utf-8')
        digest = hashlib.sha256(text).hexdigest()
        stem = f'fala_{actor}_{digest}'
        clip = directory / f'{stem}.mp3'
        if not clip.is_file():
            clip = catalog.parents[1] / 'voices' / f'{stem}.ogg'
        if not clip.is_file():
            raise ValueError(f'{name}: falta o clipe {stem}')
        matches.append((name, actor, text, clip))
    return matches


def write_pack(destination, matches):
    decoder = Decoder()
    constants = []
    destination.parent.mkdir(parents=True, exist_ok=True)
    temporary = NamedTemporaryFile(mode='wb', dir=destination.parent, prefix=f'.{destination.name}.', delete=False)
    try:
        with temporary as pack:
            pack.write(HEADER.pack(b'VVOICE01', len(matches)))
            for name, actor, text, clip in matches:
                sample_rate, pcm = decoder.decode(clip)
                caption = json.dumps(text.decode('utf-8'), ensure_ascii=False)
                seconds = len(pcm) / sample_rate
                constants.append(f'constexpr Line {name}{{{actor}, {caption}, {seconds:.7f}f}};\n')
                pack.write(RECORD.pack(ACTORS[actor], len(text), len(pcm), sample_rate))
                pack.write(text)
                pack.write(pcm)
        destination.with_name('dialogue.inc').write_text(''.join(constants), encoding='utf-8')
        os.replace(temporary.name, destination)
    finally:
        Path(temporary.name).unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('catalog', type=Path, help='catálogo de entrevistas do caso')
    parser.add_argument('dubbing', type=Path, help='diretório dos MP3 de origem')
    parser.add_argument('output', type=Path, help='caminho de voices.pack')
    args = parser.parse_args()
    try:
        write_pack(args.output, recordings(args.catalog, args.dubbing))
    except (OSError, ValueError, struct.error) as error:
        parser.exit(1, f'{parser.prog}: {error}\n')


if __name__ == '__main__':
    main()
