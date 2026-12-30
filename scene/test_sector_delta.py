"""Troca e volta de famílias do exterior e de recortes da grade, sem dispositivo Vulkan."""
from pathlib import Path
import subprocess
import tempfile
from types import SimpleNamespace
import unittest

import numpy as np

import probes
import sectors


def family(x, z, mark):
    vertices = np.zeros((3, 15), dtype='<f4')
    vertices[:, 0] = mark, mark+1, mark
    vertices[2, 2] = 1
    mesh = SimpleNamespace(vertices=vertices, indices=np.arange(3, dtype='<u4'))
    return sectors.terrain_family((x, z), [mesh])


def house(x, z, mark):
    """Uma casa em bloco próprio: parede, folha no slot 1, tecido ao vento e pano de janela."""
    parts = []
    for number, (flags, slot) in enumerate(((1, 0), (0, 1), (0, 123), (128, 0))):
        chunk = family(x, z, mark+number)[0]
        mesh = chunk.parts[0][1]
        mesh.vertices.view(np.uint8)[:, 55] = slot
        parts.append((flags, mesh))
    return [sectors.Chunk((x, z), sectors.BASE, parts, sectors.HOUSE)]


def save(path, chunks, size=0):
    with open(path, 'wb') as out:
        sectors.write(out, chunks, size)


class SectorDelta(unittest.TestCase):
    def test_replace_and_revert(self):
        env = probes.environment()
        command = probes.template('CMakeFiles/vigilia-engine.dir/src/app/main.cpp.o', env)
        command += ['-O1', '-UNDEBUG', '-ffunction-sections', '-fdata-sections']
        with tempfile.TemporaryDirectory() as folder:
            folder = Path(folder)
            save(folder / 'base.sectors', family(0, 0, 1.) + family(-1, 0, 2.), 7)
            save(folder / 'delta.sectors', family(-1, 0, 5.) + family(2, 3, 3.))
            save(folder / 'undo.sectors', family(-1, 0, 2.))
            save(folder / 'houses.sectors', family(0, 0, 1.) + house(0, 0, 10.), 7)
            save(folder / 'house.sectors', house(0, 0, 20.))
            target = folder / 'probe'
            objects = probes.compile_all(folder, [
                (command, 'src/world/sectors.cpp'),
                (command + ['-fno-access-control'], 'tests/native/sector_delta_probe.cpp')], env)
            subprocess.run([command[0], '-pthread', '-Wl,--gc-sections', *objects,
                            probes.BUILD / 'libvenn_support.a', probes.SDK / 'usr/lib/x86_64-linux-gnu/libvulkan.so',
                            '-o', target], env=env, check=True)
            subprocess.run([target, folder], env=env, check=True, timeout=10)


if __name__ == '__main__':
    unittest.main()
