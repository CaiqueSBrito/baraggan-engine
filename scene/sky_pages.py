import inspect
from pathlib import Path

import numpy as np

import project
from valley import HDR_SKY, valley


def painted_village():
    """A vizinhança pintada só vale para uma casa sem mundo em volta."""
    return not project.configured() or project.world_path() is None


def pages(cache, library):
    import bake

    dependency = (bake.PANORAMA_SIZE, bake.source(inspect.getmodule(valley)), bake.file_stamp(HDR_SKY),
                  painted_village())

    def build():
        day, dusk, night, foliage = cache.arrays(
            'panorama', 'vale', dependency, lambda: valley(*bake.PANORAMA_SIZE, village=painted_village()))
        rgba = np.empty((*foliage.shape, 4), dtype=np.uint8)
        rgba[..., 3] = foliage
        for name, image in (('dia', day), ('entardecer', dusk), ('noite', night)):
            rgba[..., :3] = image
            yield bake.compress(cache, library, f'vale: {name}', 'base', rgba)

    return cache.arrays('sky', 'vale', (dependency, bake.encoder_key(), bake.file_stamp(Path(__file__).resolve())), build)
