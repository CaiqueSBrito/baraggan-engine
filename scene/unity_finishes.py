"""Fontes Unity anexadas ao atlas do VG10, depois das camadas nativas.

Contrato do runtime (engine/src/world/finishes.cpp): camadas nativas editáveis ficam
em 6..79 e as fontes Unity começam sempre em 80, com o prefixo exato "Unity: ".
Cada Layer resultante usa o layout nativo:

* base RGBA: RGB = albedo sRGB; A = roughness (255 - smoothness);
* normal RGBA: RG = normal XY codificado (fonte Unity, sem inversão); B = AO;
  A = metalness. occlusion permanece None porque o shader lê detail.b.

Os crops de paredes e reboco foram derivados dos atlas reais de
engine/assets/Source; as variantes guardam cor e rugosidade dos materiais da Casa.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

SOURCE_DIR = Path(__file__).resolve().parents[1] / 'assets' / 'Source'

# Geometria e edição nativas ocupam 6..79; fontes Unity e páginas de detalhe usam o restante.
# Igual a atlasLayerLimit em scene.hpp e a pages[] em light.slang.
NATIVE_LAYER_LIMIT = 80
ATLAS_LAYER_LIMIT = 2048
LAYER_SIZE = 1024
UNITY_PREFIX = 'Unity: '
DEFAULT_ROUGHNESS = 0.79  # Lit sem roughness informado: smoothness .21


@dataclass(frozen=True)
class Variant:
    label: str
    tint: str = 'ffffffff'
    roughness: float | None = None
    crop: tuple[float, float] | None = None


@dataclass(frozen=True)
class Group:
    key: str
    variants: tuple[Variant, ...]


# Ordem determinística; nomes finais recebem o prefixo "Unity: ".
GROUPS: tuple[Group, ...] = (
    Group('paredes', (
        Variant('paredes interno', crop=(0.26, 0.4375)),
        Variant('paredes externo', crop=(0.76, 0.9375)),
    )),
    Group('reboco', (
        Variant('reboco teto', crop=(0.0, 0.5)),
        Variant('reboco parede', crop=(0.5, 1.0)),
    )),
    Group('plaster', (
        Variant('plaster branco'),
        Variant('plaster marfim', tint='f5efdbff', roughness=0.93),
        Variant('plaster salvia', tint='9caaa3ff', roughness=0.94),
        Variant('plaster areia', tint='aaa18fff', roughness=0.91),
    )),
    Group('verniz', (
        Variant('verniz'),
    )),
    Group('wood', (
        Variant('wood carvalho', tint='947b61ff'),
        Variant('wood cinza claro', tint='bdbabeff'),
        Variant('wood verde agua', tint='89aaa1ff'),
        Variant('wood pinho claro', tint='aa9883ff'),
        Variant('wood taupe', tint='958376ff'),
        Variant('wood escuro', tint='40342dff', roughness=0.8),
        Variant('wood nogueira', tint='635547ff'),
    )),
    Group('ladrilho', (
        Variant('ladrilho claro', tint='b9b3a1ff', roughness=0.83),
        Variant('ladrilho cinza', tint='aaa79cff', roughness=0.82),
    )),
    Group('granilite', (
        Variant('granilite', tint='8a8170ff', roughness=0.55),
    )),
    Group('esmalte', (
        Variant('esmalte claro', tint='cecabdff', roughness=0.34),
        Variant('esmalte creme', tint='d6cdb4ff', roughness=0.46),
    )),
    Group('linho', (
        Variant('linho cru', tint='a89c85ff', roughness=0.96),
        Variant('linho azulado', tint='697e80ff', roughness=0.94),
    )),
    Group('calcamento', (
        Variant('calcamento seco', tint='938d82ff', roughness=0.94),
        Variant('calcamento umido', tint='938d82ff', roughness=0.26),
    )),
    Group('terra', (
        Variant('terra umida', tint='39342dff', roughness=0.34),
        Variant('terra seca', tint='39342dff', roughness=1.0),
    )),
)


def catalog_names() -> tuple[str, ...]:
    """Nomes exatos das fontes Unity na ordem em que são anexadas."""
    return tuple(UNITY_PREFIX + variant.label for group in GROUPS for variant in group.variants)


def editable_targets(layers) -> dict[str, int]:
    """Mapa nome -> índice dos alvos editáveis nativos (6..79), como no runtime."""
    return {
        name: index
        for index, name in enumerate(layers[:NATIVE_LAYER_LIMIT])
        if index >= 6 and isinstance(name, str) and not name.startswith(UNITY_PREFIX)
    }


def texture_sources(layers) -> dict[str, int]:
    """Mapa nome -> índice das fontes aceitas em texture, espelhando sourceName."""
    result = {}
    for index, name in enumerate(layers[:ATLAS_LAYER_LIMIT]):
        if index < 6 or not isinstance(name, str):
            continue
        unity = name.startswith(UNITY_PREFIX)
        if (index >= NATIVE_LAYER_LIMIT) == unity:
            result[name] = index
    return result


def _srgb_to_linear(values):
    import numpy as np
    return np.where(values <= 0.04045, values / 12.92, ((values + 0.055) / 1.055) ** 2.4)


def _linear_to_srgb(values):
    import numpy as np
    values = np.clip(values, 0.0, 1.0)
    return np.where(values <= 0.0031308, values * 12.92, 1.055 * values ** (1.0 / 2.4) - 0.055)


def _tint_lut(color: str):
    """Tabela por canal: albedo sRGB * tint (em luz linear) -> sRGB."""
    import numpy as np
    value = color.strip().lower()
    if value in ('', 'ffffff', 'ffffffff'):
        return None
    if len(value) == 6:
        value += 'ff'
    if len(value) != 8:
        raise ValueError(f'cor de tint inválida: {color!r}')
    try:
        tint = np.array([int(value[i:i + 2], 16) for i in (0, 2, 4)], dtype=np.float32) / 255.0
    except ValueError as error:
        raise ValueError(f'cor de tint inválida: {color!r}') from error
    linear_tint = _srgb_to_linear(tint)
    source = _srgb_to_linear(np.arange(256, dtype=np.float32) / 255.0)
    lut = np.empty((3, 256), dtype=np.uint8)
    for channel in range(3):
        tinted = _linear_to_srgb(source * linear_tint[channel])
        lut[channel] = np.rint(np.clip(tinted, 0.0, 1.0) * 255.0).astype(np.uint8)
    return lut


def _load_rgb(path: Path):
    from PIL import Image
    with Image.open(path) as image:
        return image.convert('RGB')


def _load_rgba(path: Path):
    from PIL import Image
    with Image.open(path) as image:
        return image.convert('RGBA')


def _crop_rows(image, crop: tuple[float, float] | None):
    if crop is None:
        return image
    start, end = crop
    top = int(round(start * image.height))
    bottom = int(round(end * image.height))
    if not (0 <= top < bottom <= image.height):
        raise ValueError(f'recorte vertical inválido: {crop}')
    return image.crop((0, top, image.width, bottom))


def _resize_image(image, mode: str):
    import numpy as np
    from PIL import Image
    if image.size != (LAYER_SIZE, LAYER_SIZE):
        image = image.resize((LAYER_SIZE, LAYER_SIZE), Image.Resampling.LANCZOS)
    return np.array(image.convert(mode), dtype=np.uint8)


def _base_rgba(rgb: np.ndarray, tint: str, alpha) -> np.ndarray:
    import numpy as np
    out = np.empty((LAYER_SIZE, LAYER_SIZE, 4), dtype=np.uint8)
    lut = _tint_lut(tint)
    if lut is None:
        out[..., :3] = rgb
    else:
        for channel in range(3):
            out[..., channel] = lut[channel][rgb[..., channel]]
    out[..., 3] = alpha
    return out


def _normal_rgba(rg: np.ndarray, ao: np.ndarray | None, metal: np.ndarray | None) -> np.ndarray:
    import numpy as np
    out = np.empty((LAYER_SIZE, LAYER_SIZE, 4), dtype=np.uint8)
    out[..., 0] = rg[..., 0]
    out[..., 1] = rg[..., 1]
    out[..., 2] = ao if ao is not None else 255
    out[..., 3] = metal if metal is not None else 0
    return out


def _mask_roughness(smoothness: np.ndarray, remap: float) -> np.ndarray:
    import numpy as np
    smooth = smoothness.astype(np.float32) / 255.0
    return np.rint(np.clip(1.0 - smooth * remap, 0.0, 1.0) * 255.0).astype(np.uint8)


def source_files() -> list[Path]:
    """Texturas de que `build_layers` depende."""
    files = [SOURCE_DIR / f'{group.key}_{part}.png' for group in GROUPS for part in ('base', 'normal', 'mask')]
    return [file for file in files if file.is_file()]


def build_layers() -> list[tuple[np.ndarray, np.ndarray]]:
    """Gera (base RGBA, normal RGBA) das fontes Unity, na ordem de `catalog_names`."""
    import numpy as np
    result = []
    for group in GROUPS:
        base_path = SOURCE_DIR / f'{group.key}_base.png'
        normal_path = SOURCE_DIR / f'{group.key}_normal.png'
        mask_path = SOURCE_DIR / f'{group.key}_mask.png'
        if not base_path.is_file() or not normal_path.is_file():
            raise FileNotFoundError(
                f'fontes Unity ausentes para {group.key}: {base_path.name}/{normal_path.name}'
            )
        base_image = _load_rgb(base_path)
        normal_image = _load_rgb(normal_path)
        masked = mask_path.is_file()
        mask_image = _load_rgba(mask_path) if masked else None
        cached = {}
        for variant in group.variants:
            if variant.crop not in cached:
                base_rgb = _resize_image(_crop_rows(base_image, variant.crop), 'RGB')
                normal_rg = _resize_image(_crop_rows(normal_image, variant.crop), 'RGB')
                if masked:
                    mask_crop = _crop_rows(mask_image, variant.crop)
                    # VennRoom.Lit: R=metal, G=AO, A=smoothness; B é detalhe.
                    metal = _resize_image(mask_crop.getchannel('R'), 'L')
                    ao = _resize_image(mask_crop.getchannel('G'), 'L')
                    smooth = _resize_image(mask_crop.getchannel('A'), 'L')
                    normal = _normal_rgba(normal_rg, ao, metal)
                else:
                    smooth = None
                    normal = _normal_rgba(normal_rg, None, None)
                cached[variant.crop] = (base_rgb, normal, smooth)
            base_rgb, normal, smooth = cached[variant.crop]
            if masked:
                # Lit usa _SmoothnessRemapMax .46 quando o calcamento tem
                # roughness > .5; os demais masks usam smoothness direto.
                remap = 1.0
                if group.key == 'calcamento':
                    remap = 0.46 if (variant.roughness or 0.0) > 0.5 else 1.0
                alpha = _mask_roughness(smooth, remap)
            else:
                roughness = DEFAULT_ROUGHNESS if variant.roughness is None else variant.roughness
                alpha = int(np.rint(np.clip(roughness, 0.0, 1.0) * 255.0))
            result.append((_base_rgba(base_rgb, variant.tint, alpha), normal))
    return result


def neutral():
    import numpy as np
    maps = []
    for color in ((128, 128, 128, 204), (128, 128, 255, 0)):
        pixels = np.empty((LAYER_SIZE, LAYER_SIZE, 4), dtype=np.uint8)
        pixels[:] = color
        pixels.flags.writeable = False
        maps.append(pixels)
    return maps


def append_layers(layers, layer_names, factory, build, reserve) -> int:
    """Anexa as fontes Unity ao atlas nativo e devolve quantas foram anexadas.

    `factory` é o construtor Layer de bake.py (evita import circular), e `build`
    entrega o que `build_layers` geraria, de um cache por exemplo. As
    camadas nativas ficam em 0..79; se houver lacunas em 6..79, entram camadas
    neutras de reserva para que a primeira fonte Unity continue em 80.
    """
    if len(layers) != len(layer_names):
        raise ValueError('camadas e rótulos nativos divergentes')
    if len(layers) > NATIVE_LAYER_LIMIT:
        raise ValueError(f'mais de {NATIVE_LAYER_LIMIT} camadas nativas no atlas')
    names = catalog_names()
    if NATIVE_LAYER_LIMIT + len(names) > ATLAS_LAYER_LIMIT:
        raise ValueError(f'catálogo Unity excede o atlas de {ATLAS_LAYER_LIMIT} camadas')
    built = build()
    if len(built) != len(names):
        raise ValueError('catálogo Unity divergente ao montar as camadas')
    if NATIVE_LAYER_LIMIT + len(built) > ATLAS_LAYER_LIMIT:
        raise ValueError(f'mais de {ATLAS_LAYER_LIMIT} camadas no atlas')
    if len(layers) < NATIVE_LAYER_LIMIT:
        padding = reserve()
        for index in range(len(layers), NATIVE_LAYER_LIMIT):
            layers.append(padding)
            layer_names.append(f'reserva nativa {index}')
    for name, (base, normal) in zip(names, built):
        layers.append(factory(base, normal))
        layer_names.append(name)
    return len(built)
