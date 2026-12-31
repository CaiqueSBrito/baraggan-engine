"""Pacote VG10 de geometria local para os modelos instanciados pela autoria."""
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass
from functools import lru_cache
import inspect
import struct

import numpy as np

import bake
import library
import project
import stage_store
from stage_store import StageStore
from structure import Invalid


_HEADER = struct.Struct('<4I')
_RECORD = struct.Struct('<2I6f')
_MAX_MATERIALS = 192  # Repetido em studio.hpp (materialLimit); o byte da camada auxiliar vai até 254.
_LAYER, _OCCLUSION, _SKY = 8, 9, 10
LEAF_FAMILY, LEAF_CUTOFF = 10, .39  # Repetidos em surface_families.slang e scene.hpp (leafFamily).


@dataclass(frozen=True)
class _Material:
    digest: str
    base: np.ndarray
    normal: np.ndarray
    aux: np.ndarray | None
    blend: bool
    cutout: bool = False  # O alfa da normal guarda cobertura, não metal.


@dataclass(frozen=True)
class _Model:
    digest: str
    mesh: bake.Mesh
    bounds: tuple[float, ...]
    materials: tuple[_Material, ...]


def _thumbnail(pixels, attr):
    # Uma cor constante sobrevive à média em luz linear sem mudar um único canal.
    rgba = pixels.view('<u4')
    if np.all(rgba == rgba[0, 0, 0]):
        return pixels[::4, ::4].copy()
    return bake.thumbnail(pixels, attr)


def _material(base, normal, aux, blend, cutout=False):
    return _Material(bake.digest(base, normal, aux, blend, cutout), base, normal, aux, blend, cutout)


def _coverage(glb, index):
    """Alfa da cor de um material MASK, com o corte levado a LEAF_CUTOFF; None se nada é recortado."""
    material = {} if index is None else glb.data['materials'][index]
    pbr = material.get('pbrMetallicRoughness', {})
    texture, cutoff = pbr.get('baseColorTexture'), material.get('alphaCutoff', .5)
    if material.get('alphaMode') != 'MASK' or texture is None or cutoff <= 0:
        return None
    alpha = np.asarray(glb.image(texture, 'RGBA'))[..., 3].astype(np.float32) / 255
    alpha = alpha * pbr.get('baseColorFactor', (1, 1, 1, 1))[3]
    if alpha.min() >= cutoff:
        return None
    return np.clip(bake.resize_linear_channel(alpha, bake.LAYER_SIZE) * (LEAF_CUTOFF / cutoff), 0, 1)


def _cut(layer, coverage):
    """Grava a cobertura e dá ao vazio a cor média da folha, para os mips não puxarem o fundo da imagem."""
    solid = coverage >= LEAF_CUTOFF
    if solid.any():
        layer.base[~solid] = np.rint(layer.base[solid].mean(axis=0)).astype(np.uint8)
    layer.normal[..., 3] = bake.unorm8(coverage)


def _build(file, signature):
    glb = bake.Glb(file)
    if tuple(glb.signature) != signature:
        raise ValueError(f'{file}: GLB mudou durante a leitura do modelo')
    # O PBR glTF é o mesmo para aliases do arquivo; os acabamentos do bake estático
    # condicionados ao nome só disparam para os nomes curtos em str, não para Path.
    glb.filename = file

    groups = {}
    count = 0
    for order, (primitive, world) in enumerate(glb.primitives(np.eye(4))):
        groups.setdefault(primitive.get('material'), []).append((order, primitive, world))
        count += 1

    # Processa um atlas em resolução de bake por vez, mantendo a ordem original da malha.
    parts = [None] * count
    for material_index, primitives in groups.items():
        layer = glb.material(material_index)
        coverage = None if layer.blend else _coverage(glb, material_index)
        if coverage is not None:
            _cut(layer, coverage)
        material = None
        for order, primitive, world in primitives:
            mesh, uv = glb.mesh(primitive, world, layer.uv_set)
            if not mesh.indices.size:
                continue
            if material is None:
                base = _thumbnail(layer.base, 'base')
                normal = _thumbnail(layer.normal, 'normal')
                aux = None if layer.aux is None else _thumbnail(layer.aux, 'base')
                material = _material(base, normal, aux, layer.blend, coverage is not None)
            if layer.occlusion is not None:
                mesh.vertices[:, _OCCLUSION] = bake.sample_occlusion(layer.occlusion, uv)
            mesh.vertices[:, _SKY] = 1
            parts[order] = mesh, material

    meshes, materials, slots = [], [], {}
    for part in parts:
        if part is None:
            continue
        mesh, material = part
        slot = slots.setdefault(material.digest, len(materials))
        if slot == len(materials):
            materials.append(material)
        mesh.vertices[:, _LAYER] = slot
        meshes.append(mesh)
    if not meshes:
        raise ValueError(f'{file}: modelo sem triângulos')
    mesh = bake.join_meshes(meshes)
    local_aux = {}
    for slot, material in enumerate(materials):
        if material.aux is not None:
            local_aux[slot] = len(materials) + len(local_aux)
    view = mesh.vertices.view(np.uint8)
    view[:, 58] = 0
    view[:, 59] = 0
    for slot, material in enumerate(materials):
        rows = mesh.vertices[:, _LAYER] == slot
        if material.blend:
            view[rows, 58] = 255
        if material.cutout:
            view[rows, 47] = LEAF_FAMILY
        if slot in local_aux:
            view[rows, 59] = local_aux[slot] + 1
    if tuple(library._signature(file)) != signature:
        raise ValueError(f'{file}: GLB mudou durante a leitura do modelo')
    return mesh, materials


def _store():
    return StageStore(stage_store.project_directory('model-stages'), bake.source(inspect.getmodule(_build), bake))


def _warm(store, file):
    signature = library._signature(file)
    key = store.key('modelo', str(file), signature)
    if store.load(key) is not None:
        return
    mesh, materials = _build(file, signature)
    flags = np.asarray([(m.blend, m.aux is not None, m.cutout) for m in materials], dtype=np.uint8)
    maps = [page for m in materials for page in (m.base, m.normal, m.aux) if page is not None]
    store.save(key, (mesh.vertices, mesh.indices, flags, *maps))


@lru_cache(maxsize=128)
def _prepare(file, signature):
    # O processo de geração e a janela compartilham só a geometria local. Os índices
    # globais dependem dos outros modelos do rascunho e são atribuídos em pack.
    store = _store()
    cached = store.load(store.key('modelo', str(file), signature))
    if cached is None:
        mesh, materials = _build(file, signature)
    else:
        vertices, indices, flags, *maps = cached
        mesh = bake.Mesh(vertices, indices)
        pages = iter(maps)
        materials = [_material(next(pages), next(pages), next(pages) if aux else None, bool(blend), bool(cutout))
                     for blend, aux, cutout in flags]
    positions = mesh.vertices[:, :3]
    bounds = (*positions.min(axis=0), *positions.max(axis=0))
    # As camadas são locais e numeradas pelo primeiro uso. Os mapas e a oclusão
    # amostrada nos vértices fazem parte da identidade; o caminho e o pacote não.
    digest = bake.digest(mesh.vertices, mesh.indices, [material.digest for material in materials])
    return _Model(digest, mesh, bounds, tuple(materials))


def source(directory, imports, resource):
    if resource not in imports:
        # Um caminho nativo absoluto não recebe o prefixo de MODELS.
        return (project.MODELS / resource).resolve()
    file = (directory / imports[resource]['file']).resolve()
    if not file.is_relative_to(directory) or file.suffix != '.glb':
        raise ValueError(f'{resource}: GLB local ausente ou fora da pasta da cena')
    return file


def warm(directory, imports, resources, progress):
    """Prepara os GLBs fora da janela, sem montar uma segunda cópia do pacote do Studio."""
    files = {source(directory, imports, name) for name in resources}
    if not files:
        return
    progress(0, len(files))
    store = _store()
    # Cada conversão mantém um atlas de 1024 e seus planos em ponto flutuante.
    with ThreadPoolExecutor(max_workers=3) as pool:
        jobs = [pool.submit(_warm, store, file) for file in files]
        for done, job in enumerate(as_completed(jobs), 1):
            job.result()
            progress(done, len(files))
    store.trim()


def _resources(path, d, root, *, parallel=False):
    """Emite (recurso, arquivo, modelo) de cada instância de root, na ordem do pacote."""
    prefix = f'{root}/instance/'
    resources = sorted({item['resource'] for name, item in d['instances'].items() if name.startswith(prefix)})
    directory = path.resolve().parent
    if not parallel:
        prepared = {}
        for resource in resources:
            file = source(directory, d['imports'], resource)
            if file not in prepared:
                prepared[file] = _prepare(file, tuple(library._signature(file)))
            yield resource, file, prepared[file]
        return

    sources = [(resource, source(directory, d['imports'], resource)) for resource in resources]
    files = tuple(dict.fromkeys(file for _, file in sources))

    def prepare(file):
        return _prepare(file, tuple(library._signature(file)))

    if len(files) > 1:
        with ThreadPoolExecutor(max_workers=min(3, len(files))) as pool:
            prepared = dict(zip(files, pool.map(prepare, files), strict=True))
    else:
        prepared = dict(zip(files, map(prepare, files), strict=True))
    for resource, file in sources:
        yield resource, file, prepared[file]


def budget(path, d, root, count, *, cards=()):
    """Custo do atlas Studio: camadas de modelo mais uma por textura de solo, sem montar o payload."""
    unique = {}
    for _, _, model in _resources(path, d, root):
        unique.setdefault(model.digest, model)
    materials = {}
    for model in unique.values():
        for material in model.materials:
            materials.setdefault(material.digest, material)
    models = sum(1 + int(material.aux is not None) for material in materials.values())
    models += len(cards)
    total = models + count
    if total > _MAX_MATERIALS:
        raise Invalid('world', 'palette',
                      f'o atlas Studio teria {total} camadas ({models} de modelos e {count} de solo); o limite é {_MAX_MATERIALS}',
                      'Reduza materiais ou modelos')
    return dict(models=models, terrain=count, total=total, limit=_MAX_MATERIALS, main_delta=0,
                terrain_bytes=count*2*256*256*4)


def _tile(pixels, root):
    if pixels.shape != (256, 256, 4) or pixels.dtype != np.uint8:
        raise ValueError(f'{root}: textura de solo deve ser RGBA8 256x256')
    return pixels


def pack(path, d, root, *, terrain_tiles=(), cards=(), parallel=False):
    """Retorna os índices por recurso e o payload; pares de solo entram antes dos modelos."""
    items = list(_resources(path, d, root, parallel=parallel))
    tiles = tuple(terrain_tiles)
    if not items and not tiles:
        return {}, _HEADER.pack(0, 0, 0, 0)
    if len(tiles) > _MAX_MATERIALS:
        raise ValueError(f'{root}: o pacote de modelos excede o limite de {_MAX_MATERIALS} camadas distintas')

    names, models, slots = {}, {}, {}
    records, vertices, indices, colors, normals = [], [], [], [], []
    for base, normal in tiles:
        colors.append(_tile(base, root))
        normals.append(_tile(normal, root))
    vertex_count = index_count = 0
    for resource, _, model in items:
        number = models.get(model.digest)
        if number is not None:
            names[resource] = number
            continue
        number = models[model.digest] = names[resource] = len(records)

        local_count = len(model.materials)
        base_slots = []
        aux_slots_local = {}
        aux_seen = 0
        for material in model.materials:
            entry = slots.get(material.digest)
            if entry is None:
                if len(colors) >= _MAX_MATERIALS:
                    raise ValueError(f'{root}: o pacote de modelos excede o limite de {_MAX_MATERIALS} camadas distintas')
                base_slot = len(colors)
                colors.append(material.base)
                normals.append(material.normal)
                aux_slot = None
                if material.aux is not None:
                    if len(colors) >= _MAX_MATERIALS:
                        raise ValueError(f'{root}: o pacote de modelos excede o limite de {_MAX_MATERIALS} camadas distintas')
                    aux_slot = len(colors)
                    colors.append(material.aux)
                    normals.append(np.zeros_like(material.normal))
                entry = base_slot, aux_slot
                slots[material.digest] = entry
            base_slot, aux_slot = entry
            base_slots.append(base_slot)
            if material.aux is not None:
                aux_seen += 1
                aux_slots_local[local_count + aux_seen] = aux_slot + 1

        points = model.mesh.vertices
        view = points.view(np.uint8)
        remap = np.arange(256, dtype=np.uint8)
        for local_code, global_code in aux_slots_local.items():
            remap[local_code] = global_code
        base_changed = any(bound != local for local, bound in enumerate(base_slots))
        aux_changed = bool(aux_slots_local) and bool(np.any(remap[view[:, 59]] != view[:, 59]))
        if base_changed or aux_changed:
            points = points.copy()
            if base_changed:
                points[:, _LAYER] = np.asarray(base_slots, dtype='<f4')[points[:, _LAYER].astype(np.intp)]
            if aux_changed:
                view = points.view(np.uint8)
                codes = view[:, 59].copy()
                view[:, 59] = remap[codes]
        faces = model.mesh.indices
        if vertex_count:
            faces = np.empty_like(faces)
            np.add(model.mesh.indices, vertex_count, out=faces)
        records.append(_RECORD.pack(index_count, faces.size, *model.bounds))
        vertices.append(points)
        indices.append(faces)
        vertex_count += len(points)
        index_count += faces.size

    if cards:
        from plant_atlas import card
        if len(colors) + len(cards) > _MAX_MATERIALS:
            raise ValueError(f'{root}: atlas de impostores excede {_MAX_MATERIALS} camadas')
        sources = {resource: model for resource, _, model in items}
        for resource in cards:
            mesh, bounds, color, normal = card(sources[resource], len(colors), resource)
            records.append(_RECORD.pack(index_count, mesh.indices.size, *bounds))
            vertices.append(mesh.vertices)
            indices.append(mesh.indices + vertex_count)
            vertex_count += len(mesh.vertices)
            index_count += mesh.indices.size
            colors.append(color)
            normals.append(normal)
    header = _HEADER.pack(len(records), vertex_count, index_count, len(colors))
    return names, b''.join((header, *records, *vertices, *indices, *colors, *normals))
