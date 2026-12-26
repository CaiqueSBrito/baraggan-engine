"""Pacotes prontos que sobrevivem ao editor: reabrir um lugar que não mudou não gera de novo.

Cada um pesa até 1 GB, então só os últimos usados ficam."""
import os
from pathlib import Path
import shutil

import bake
import editing
import project
import unity_finishes

KEEP = 4


def _fingerprint(library):
    """O que muda um pacote sem mudar o documento: código, materiais, modelos e o cálculo da luz."""
    scene = bake.SCENE_DIR
    files = [library, scene / 'scene.json', *unity_finishes.source_files(),
             *(file for file in scene.glob('*.py') if not file.name.startswith('test_'))]
    for folder, _, names in os.walk(project.MODELS):
        files += [Path(folder, name) for name in names]
    return sorted((str(file), status.st_size, status.st_mtime_ns) for file in files for status in [file.stat()])


class Pantry:
    def __init__(self, directory, library):
        self.directory, self.library = directory, library

    def name(self, key):
        """Nome do pacote deste conteúdo. Peça antes de gerar: um arquivo pode mudar durante a geração."""
        return editing.digest([key, _fingerprint(self.library)])

    def find(self, name):
        path = self.directory / name / 'pacote.vig'
        if not path.is_file():
            return None
        os.utime(path.parent)
        return path

    def store(self, name, package):
        """Guarda por vínculo os arquivos de `package` e solta os menos usados."""
        fresh = self.directory / f'.{os.getpid()}-{name}'
        shutil.rmtree(fresh, ignore_errors=True)
        fresh.mkdir(parents=True)
        for suffix in ('.vig', '.edit.json', '.sectors'):
            if (file := package.with_suffix(suffix)).is_file():
                (fresh / f'pacote{suffix}').hardlink_to(file)
        try:
            fresh.rename(self.directory / name)
        except OSError:
            shutil.rmtree(fresh)  # Outra janela guardou o mesmo primeiro.
        kept = sorted((path for path in self.directory.iterdir() if path.name[0] != '.'), key=lambda path: path.stat().st_mtime_ns)
        for path in kept[:-KEEP]:
            shutil.rmtree(path, ignore_errors=True)
