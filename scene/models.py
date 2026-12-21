"""Pacote VIG8 de geometria local para os modelos instanciados pela autoria."""
from dataclasses import dataclass
from functools import lru_cache
import struct

import numpy as np

import bake
import library


_HEADER = struct.Struct('<4I')
_RECORD = struct.Struct('<2I6f')
_MAX_MATERIALS = 128
_LAYER, _OCCLUSION, _SKY = 8, 9, 10


@dataclass(frozen=True)
class _Material:
    digest: str
    base: np.ndarray
    normal: np.ndarray


@dataclass(frozen=True)
class _Model:
    digest: str
    mesh: bake.Mesh
    bounds: tuple[float, ...]
    materials: tuple[_Material, ...]


@lru_cache(maxsize=128)
def _prepare(file, signature):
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
        material = None
        for order, primitive, world in primitives:
            mesh, uv = glb.mesh(primitive, world, layer.uv_set)
            if not mesh.indices.size:
                continue
            if material is None:
                base = bake.thumbnail(layer.base, 'base')
                normal = bake.thumbnail(layer.normal, 'normal')
                material = _Material(bake.digest(base, normal), base, normal)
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
    positions = mesh.vertices[:, :3]
    bounds = (*positions.min(axis=0), *positions.max(axis=0))
    if tuple(library._signature(file)) != signature:
        raise ValueError(f'{file}: GLB mudou durante a leitura do modelo')
    # As camadas são locais e numeradas pelo primeiro uso. Os mapas e a oclusão
    # amostrada nos vértices fazem parte da identidade; o caminho e o pacote não.
    digest = bake.digest(mesh.vertices, mesh.indices, [material.digest for material in materials])
    return _Model(digest, mesh, bounds, tuple(materials))


def _source(directory, imports, resource):
    if resource not in imports:
        # Um caminho nativo absoluto não recebe o prefixo de ASSET_DIR.
        return (bake.ASSET_DIR / resource).resolve()
    file = (directory / imports[resource]['file']).resolve()
    if not file.is_relative_to(directory) or file.suffix != '.glb':
        raise ValueError(f'{resource}: GLB local ausente ou fora da pasta da cena')
    return file


def pack(path, d, root):
    """Retorna os índices por recurso e o payload dos modelos usados na casa root."""
    prefix = f'{root}/instance/'
    resources = sorted({item['resource'] for name, item in d['instances'].items() if name.startswith(prefix)})
    if not resources:
        return {}, _HEADER.pack(0, 0, 0, 0)

    directory = path.resolve().parent
    names, files, models, slots = {}, {}, {}, {}
    records, vertices, indices, colors, normals = [], [], [], [], []
    vertex_count = index_count = 0
    for resource in resources:
        file = _source(directory, d['imports'], resource)
        if file in files:
            names[resource] = files[file]
            continue
        model = _prepare(file, tuple(library._signature(file)))
        number = models.setdefault(model.digest, len(records))
        names[resource] = files[file] = number
        if number != len(records):
            continue

        layers = []
        for material in model.materials:
            slot = slots.get(material.digest)
            if slot is None:
                slot = len(slots)
                if slot == _MAX_MATERIALS:
                    raise ValueError(f'{root}: o pacote de modelos excede o limite de {_MAX_MATERIALS} materiais distintos')
                slots[material.digest] = slot
                colors.append(material.base)
                normals.append(material.normal)
            layers.append(slot)

        points = model.mesh.vertices
        if any(local != slot for local, slot in enumerate(layers)):
            points = points.copy()
            points[:, _LAYER] = np.asarray(layers, dtype='<f4')[points[:, _LAYER].astype(np.intp)]
        faces = model.mesh.indices
        if vertex_count:
            faces = np.empty_like(faces)
            np.add(model.mesh.indices, vertex_count, out=faces)
        records.append(_RECORD.pack(index_count, faces.size, *model.bounds))
        vertices.append(points)
        indices.append(faces)
        vertex_count += len(points)
        index_count += faces.size

    header = _HEADER.pack(len(records), vertex_count, index_count, len(slots))
    return names, b''.join((header, *records, *vertices, *indices, *colors, *normals))
