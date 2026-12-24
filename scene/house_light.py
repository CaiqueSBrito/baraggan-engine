"""Resolve a luz de uma casa jogável do bairro em um processo próprio.

O pacote base guarda a luz compartilhada e a Fase A das casas; cada casa é
então resolvida aqui, em sequência, lendo o sidecar do bake e remendando
apenas os bytes de luz do VIG9 já publicado."""
import json
import mmap
import sys
from pathlib import Path
from types import SimpleNamespace

import numpy as np

import bake


def main():
    library, sidecar, key, output = (Path(argument) for argument in sys.argv[1:5])
    facts = json.loads((sidecar / 'houses.json').read_text())
    mesh = np.load(sidecar / 'mesh.npy', mmap_mode='r+')
    solid = SimpleNamespace(vertices=mesh[:facts['vertices']])
    order = np.load(sidecar / f'{key}.order.npy', mmap_mode='r')
    write = np.load(sidecar / f'{key}.write.npy', mmap_mode='r')
    cells = np.load(sidecar / f'{key}.cells.npy', mmap_mode='r')
    inputs = np.load(sidecar / 'inputs.npz')
    grid = np.array(facts['grid'], dtype='<u4')
    field = bake.solve_light(library, SimpleNamespace(vertices=mesh), facts['yard'], order,
                             np.load(sidecar / 'shadow.npy', mmap_mode='r'), inputs['panes'], inputs['lighting'],
                             np.array(facts['lamps'], dtype='<f4'), facts['posts'],
                             np.load(sidecar / 'reflectance.npy', mmap_mode='r'), grid,
                             [tuple(volume) for volume in facts['volumes']], write, cells, 0)
    with open(output, 'r+b') as package:
        with mmap.mmap(package.fileno(), 0, access=mmap.ACCESS_WRITE) as data:
            bake.patch_light(data, facts['prefix'], facts['volume_offset'], solid, field,
                             write[:facts['vertices']], cells)
    print(f'{key}: {len(order)} vértices, {int(write.sum())} remendados')


if __name__ == '__main__':
    main()
