"""Pacote VG10 de geometria local para os modelos instanciados pela autoria."""
from dataclasses import dataclass
from functools import lru_cache
import struct

import numpy as np

import bake
import library
import project


_HEADER = struct.Struct('<4I')
_RECORD = struct.Struct('<2I6f')
_MAX_MATERIALS = 128
_LAYER, _OCCLUSION, _SKY = 8, 9, 10


@dataclass(frozen=True)
class _Material:
    digest: str
    base: np.ndarray
    normal: np.ndarray
    aux: np.ndarray | None
    blend: bool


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
                aux = None if layer.aux is None else bake.thumbnail(layer.aux, 'base')
                material = _Material(bake.digest(base, normal, aux, layer.blend),
                                     base, normal, aux, layer.blend)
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
        if slot in local_aux:
            view[rows, 59] = local_aux[slot] + 1
    positions = mesh.vertices[:, :3]
    bounds = (*positions.min(axis=0), *positions.max(axis=0))
    if tuple(library._signature(file)) != signature:
        raise ValueError(f'{file}: GLB mudou durante a leitura do modelo')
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
        file = source(directory, d['imports'], resource)
        if file in files:
            names[resource] = files[file]
            continue
        model = _prepare(file, tuple(library._signature(file)))
        number = models.setdefault(model.digest, len(records))
        names[resource] = files[file] = number
        if number != len(records):
            continue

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

    header = _HEADER.pack(len(records), vertex_count, index_count, len(colors))
    return names, b''.join((header, *records, *vertices, *indices, *colors, *normals))
