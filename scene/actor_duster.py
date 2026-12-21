"""Extrai corpo, casaco e chapéu do conjunto Duster no espaço de repouso do Bane.glb.

Invocado pelo CMake dentro do Blender 5.0.1:
    blender --background --factory-startup --python-exit-code 1 \
        --python engine/scene/actor_duster.py -- <unity_assets_dir> <output_npz>

Não importa Pillow nem usa bpy.ops.import_scene.gltf: o GLB de referência é
lido diretamente em JSON+BIN e as texturas PNG são apenas referenciadas por
caminho para que actors.py reduza para 256x256 e amostre a oclusão.
"""

import json
import os
import re
import struct
import sys
from pathlib import Path

import bpy
import numpy as np


# Rotação própria Blender (Z cima, -Y frente, +X esquerda) -> GLB (Y cima, +Z frente).
# det = +1: preserva a orientação dos triângulos sem espelhamento.
R_B2G = np.array(((1.0, 0.0, 0.0), (0.0, 0.0, 1.0), (0.0, -1.0, 0.0)), dtype=np.float64)
T_B2G = np.eye(4, dtype=np.float64)
T_B2G[:3, :3] = R_B2G

STATURE = 1.757 / 1.602
HEAD_DROP = 0.045
HEAD_SCALE = 1.14
HAT_WIDTH_SCALE = 1.055

# fileIDs de componentes em HeroDuster.prefab (variante de Hero.prefab).
PREFAB_HEAD_SKIN_ID = '6367647448903964053'
PREFAB_BEARD_ID = '1737311669028362943'

# Mapeamento de materiais FBX -> arquivo .mat do projeto Unity.
MATERIAL_FILES = {
    'Bane.II.Duster': 'Characters/Duster/Duster.mat',
    'Bane.II.Harness': 'Characters/Duster/Harness.mat',
    'Bane.II.Scarf': 'Characters/Duster/Scarf.mat',
    'Bane.II.Hat': 'Characters/Duster/Hat.mat',
    'Mat_Skin_Head': 'Characters/Duster/Duster_Pele.mat',
    'Std_Skin_Head': 'Characters/Hero/Materials/Mat_Neck.mat',
    'Std_Skin_Body': 'Characters/Hero/Materials/Mat_Torso.mat',
    'Std_Skin_Arm': 'Characters/Hero/Materials/Mat_Arms.mat',
    'Std_Skin_Leg': 'Characters/Hero/Materials/Mat_Legs.mat',
    'Std_Nails': 'Characters/Hero/Materials/Mat_Nails.mat',
    'Mat_Eyes': 'Characters/HeroHead/Materials/Mat_Eyes.mat',
    'Mat_Hair_Beard': 'Characters/Duster/Duster_Beard.mat',
    'Mat_Hair_Head': 'Characters/Duster/Duster_Hair.mat',
    'Mat_Hair_Eyebrows': 'Characters/HeroHead/Materials/Mat_Hair_Eyebrows.mat',
    'Mat_Eyelashes': 'Characters/HeroHead/Materials/Mat_Eyelashes.mat',
}

# Tipos de peça usados por actors.py para proteção de LOD0 e recorte/sombra.
PART_KINDS = {
    'Bane_Duster': 'opaque_body',
    'HeroHead_Skin': 'protected',
    'Bane_Hat': 'opaque_body',
    'CC_Base_Body': 'opaque_body',
    'HeroHead_Eye_L': 'protected',
    'HeroHead_Eye_R': 'protected',
    'Hero_Beard': 'cutout_hair',
    'Hero_Hair': 'cutout_hair',
    'Hero_Eyebrows': 'cutout_hair',
    'Hero_Eyelashes': 'cutout_lashes',
}

# Peças transparentes (BLEND) ou totalmente cobertas pelo casaco.
EXCLUDED_HERO_PARTS = {
    'Hero_EyeOcclusion': 'camada transparente alpha BLEND (74.5% A < 0.36)',
    'Hero_Tearline': 'camada especular transparente alpha BLEND',
    'Boxers': 'roupa íntima opaca totalmente coberta pelo casaco Duster',
}
EXCLUDED_DUSTER_PARTS = {}

# Canais de morph compatíveis com VACT (talk, blink, wound).
MORPH_CHANNELS = (
    ('jawOpen',),
    ('eyeBlinkLeft', 'eyeBlinkRight'),
    ('browDownLeft', 'browDownRight', 'mouthFrownLeft', 'mouthFrownRight'),
)


def unit_vectors(vectors):
    norms = np.linalg.norm(vectors, axis=-1, keepdims=True)
    if np.any(norms < 1e-8):
        raise ValueError('normal degenerada detectada durante conversão do Duster')
    return vectors / norms


def trs_matrix(translation, rotation_xyzw, scale):
    x, y, z, w = np.asarray(rotation_xyzw, dtype=np.float64)
    n = np.sqrt(x * x + y * y + z * z + w * w)
    if n < 1e-8:
        raise ValueError('quaternion nulo no rig de referência')
    x, y, z, w = x / n, y / n, z / n, w / n
    mat = np.eye(4, dtype=np.float64)
    mat[:3, :3] = np.array((
        (1.0 - 2.0 * (y * y + z * z), 2.0 * (x * y - z * w), 2.0 * (x * z + y * w)),
        (2.0 * (x * y + z * w), 1.0 - 2.0 * (x * x + z * z), 2.0 * (y * z - x * w)),
        (2.0 * (x * z - y * w), 2.0 * (y * z + x * w), 1.0 - 2.0 * (x * x + y * y)),
    ), dtype=np.float64) * np.asarray(scale, dtype=np.float64)
    mat[:3, 3] = translation
    return mat


def load_bane_rig(glb_path):
    """Lê os 66 ossos de repouso do Bane.glb em espaço nativo (Y cima, +Z frente)."""
    with glb_path.open('rb') as handle:
        raw = handle.read()
    magic, version, length = struct.unpack_from('<4sII', raw, 0)
    if magic != b'glTF' or version != 2 or length != len(raw):
        raise ValueError(f'{glb_path}: cabeçalho GLB 2 inválido')
    data = None
    blob = None
    offset = 12
    while offset < len(raw):
        chunk_len, chunk_type = struct.unpack_from('<I4s', raw, offset)
        start = offset + 8
        offset = start + chunk_len
        if chunk_type == b'JSON':
            data = json.loads(raw[start:offset])
        elif chunk_type == b'BIN\x00':
            blob = memoryview(raw)[start:offset]
    if data is None or blob is None:
        raise ValueError(f'{glb_path}: faltam blocos JSON ou BIN')

    nodes = data['nodes']
    skin = data['skins'][0]
    joint_nodes = skin['joints']
    if len(joint_nodes) != 66:
        raise ValueError(f'{glb_path}: esperadas 66 juntas, encontradas {len(joint_nodes)}')

    world_by_node = {}

    def node_local(node):
        if 'matrix' in node:
            return np.asarray(node['matrix'], dtype=np.float64).reshape((4, 4), order='F')
        return trs_matrix(
            node.get('translation', (0.0, 0.0, 0.0)),
            node.get('rotation', (0.0, 0.0, 0.0, 1.0)),
            node.get('scale', (1.0, 1.0, 1.0)),
        )

    def visit(index, parent_world):
        world = parent_world @ node_local(nodes[index])
        world_by_node[index] = world
        for child in nodes[index].get('children', ()):
            visit(child, world)

    for root in data['scenes'][data.get('scene', 0)]['nodes']:
        visit(root, np.eye(4, dtype=np.float64))

    ibm_spec = data['accessors'][skin['inverseBindMatrices']]
    bv = data['bufferViews'][ibm_spec['bufferView']]
    stride = bv.get('byteStride', 64)
    ibm_offset = bv.get('byteOffset', 0) + ibm_spec.get('byteOffset', 0)
    ibms = np.ndarray(
        (ibm_spec['count'], 16),
        dtype='<f4',
        buffer=blob,
        offset=ibm_offset,
        strides=(stride, 4),
    ).astype(np.float64).reshape(-1, 4, 4).transpose(0, 2, 1)

    driver_index = {}
    driver_world = {}
    for idx, node_id in enumerate(joint_nodes):
        name = nodes[node_id]['name']
        if name in driver_index:
            raise ValueError(f'{glb_path}: junta duplicada {name}')
        world = world_by_node[node_id]
        err = np.max(np.abs(world @ ibms[idx] - np.eye(4, dtype=np.float64)))
        if err > 1e-3:
            raise ValueError(f'{glb_path}: inverseBind incompatível em {name} (erro={err:.6f})')
        driver_index[name] = idx
        driver_world[name] = world
    return driver_index, driver_world


def build_guid_map(unity_assets, source_files):
    """Indexa GUID -> Path apenas nas pastas relevantes ao Duster/Hero."""
    guid_map = {}
    folders = (
        unity_assets / 'Characters' / 'Duster',
        unity_assets / 'Characters' / 'Hero',
        unity_assets / 'Characters' / 'HeroHead',
    )
    pattern = re.compile(r'^guid:\s*([0-9a-f]{32})\s*$', re.MULTILINE)
    for folder in folders:
        if not folder.exists():
            continue
        for meta in folder.rglob('*.meta'):
            text = meta.read_text(encoding='utf-8', errors='replace')
            match = pattern.search(text)
            if match:
                asset_path = meta.with_suffix('')
                if asset_path.is_file():
                    guid_map[match.group(1)] = asset_path.resolve()
    return guid_map


def parse_unity_material(mat_path, guid_map, source_files):
    source_files.add(mat_path.resolve())
    meta_path = mat_path.with_suffix(mat_path.suffix + '.meta')
    if meta_path.is_file():
        source_files.add(meta_path.resolve())
    text = mat_path.read_text(encoding='utf-8')

    def tex_path(prop_name):
        pat = rf'- {re.escape(prop_name)}:\s*\n\s+m_Texture:\s*\{{[^}}]*guid:\s*([0-9a-f]{{32}})'
        match = re.search(pat, text)
        if not match:
            return ''
        guid = match.group(1)
        resolved = guid_map.get(guid)
        if resolved is None:
            raise ValueError(f'{mat_path}: GUID não encontrado para {prop_name}: {guid}')
        source_files.add(resolved)
        return str(resolved)

    def scalar(prop_name, default):
        match = re.search(rf'- {re.escape(prop_name)}:\s*([-+0-9.eE]+)', text)
        return float(match.group(1)) if match else float(default)

    def color(prop_name, default):
        pat = rf'- {re.escape(prop_name)}:\s*\{{r:\s*([-+0-9.eE]+),\s*g:\s*([-+0-9.eE]+),\s*b:\s*([-+0-9.eE]+),\s*a:\s*([-+0-9.eE]+)\}}'
        match = re.search(pat, text)
        if not match:
            return np.asarray(default, dtype=np.float32)
        return np.asarray([float(match.group(i)) for i in range(1, 5)], dtype=np.float32)

    cut_enable = scalar('_AlphaCutoffEnable', 0.0) > 0.5
    is_hair_shader = '_AlphaClipThreshold' in text
    if cut_enable:
        if is_hair_shader:
            cutoff = scalar('_AlphaClipThreshold', 0.36)
            shadow_cutoff = scalar('_AlphaThresholdShadow', cutoff)
        else:
            cutoff = scalar('_AlphaCutoff', 0.5)
            # Cílios (Mat_Eyelashes) não projetam sombra cutout sobre os olhos.
            shadow_cutoff = 0.0 if 'eyelash' in mat_path.stem.lower() else cutoff
    else:
        cutoff = 0.0
        shadow_cutoff = 0.0
    smoothness = scalar('_SmoothnessMax', scalar('_Smoothness', 0.5)) if is_hair_shader else scalar('_Smoothness', 0.5)

    return {
        'name': mat_path.stem,
        'albedo_path': tex_path('_BaseColorMap'),
        'normal_path': tex_path('_NormalMap'),
        'mask_path': tex_path('_MaskMap'),
        'base_color': color('_BaseColor', (1.0, 1.0, 1.0, 1.0)),
        'normal_scale': scalar('_NormalScale', 1.0),
        'metallic': scalar('_Metallic', 0.0),
        'smoothness': smoothness,
        'metallic_remap': np.asarray(
            (scalar('_MetallicRemapMin', 0.0), scalar('_MetallicRemapMax', 1.0)),
            dtype=np.float32,
        ),
        'smoothness_remap': np.asarray(
            (scalar('_SmoothnessRemapMin', 0.0), scalar('_SmoothnessRemapMax', 1.0)),
            dtype=np.float32,
        ),
        'cutoff': float(cutoff),
        'shadow_cutoff': float(shadow_cutoff),
    }


def parse_hero_duster_prefab(prefab_path, source_files):
    """Extrai o transform local de Bane_Hat e os blendshapes de repouso do prefab."""
    source_files.add(prefab_path.resolve())
    text = prefab_path.read_text(encoding='utf-8')

    # Bloco Transform de Bane_Hat.
    hat_pos = None
    hat_rot = None
    hat_scale = None
    hat_match = re.search(
        r'm_Name:\s*Bane_Hat.*?m_LocalRotation:\s*\{x:\s*([-+0-9.eE]+),\s*y:\s*([-+0-9.eE]+),\s*z:\s*([-+0-9.eE]+),\s*w:\s*([-+0-9.eE]+)\}\s*\n'
        r'\s*m_LocalPosition:\s*\{x:\s*([-+0-9.eE]+),\s*y:\s*([-+0-9.eE]+),\s*z:\s*([-+0-9.eE]+)\}\s*\n'
        r'\s*m_LocalScale:\s*\{x:\s*([-+0-9.eE]+),\s*y:\s*([-+0-9.eE]+),\s*z:\s*([-+0-9.eE]+)\}',
        text,
        re.DOTALL,
    )
    if not hat_match:
        raise ValueError(f'{prefab_path}: não foi possível ler transform de Bane_Hat')
    vals = [float(hat_match.group(i)) for i in range(1, 11)]
    hat_rot = vals[0:4]
    hat_pos = vals[4:7]
    hat_scale = vals[7:10]

    # Modificações de blendshapes por fileID.
    blendshapes = {}
    mod_pat = re.compile(
        r'- target:\s*\{fileID:\s*(\d+),[^}]+\}\s*\n'
        r'\s*propertyPath:\s*\'m_BlendShapeWeights\.Array\.data\[(\d+)\]\'\s*\n'
        r'\s*value:\s*([-+0-9.eE]+)'
    )
    for match in mod_pat.finditer(text):
        fid = match.group(1)
        idx = int(match.group(2))
        val = float(match.group(3)) / 100.0
        blendshapes.setdefault(fid, {})[idx] = val

    return {
        'hat_pos_unity': hat_pos,
        'hat_rot_unity': hat_rot,
        'hat_scale_unity': hat_scale,
        'blendshapes': blendshapes,
    }


def from_to_rotation(vec_from, vec_to):
    n0 = np.linalg.norm(vec_from)
    n1 = np.linalg.norm(vec_to)
    if n0 < 1e-6 or n1 < 1e-6:
        raise ValueError('vetor degenerado em from_to_rotation')
    u = vec_from / n0
    v = vec_to / n1
    c = float(np.clip(np.dot(u, v), -1.0, 1.0))
    if c > 1.0 - 1e-7:
        return np.eye(3, dtype=np.float64)
    if c < -1.0 + 1e-7:
        ref = np.array((1.0, 0.0, 0.0)) if abs(u[0]) < 0.9 else np.array((0.0, 1.0, 0.0))
        axis = np.cross(u, ref)
        axis /= np.linalg.norm(axis)
        return 2.0 * np.outer(axis, axis) - np.eye(3, dtype=np.float64)
    axis = np.cross(u, v)
    kx, ky, kz = axis
    skew = np.array(((0.0, -kz, ky), (kz, 0.0, -kx), (-ky, kx, 0.0)), dtype=np.float64)
    return np.eye(3, dtype=np.float64) + skew + (skew @ skew) / (1.0 + c)


def solve_venn_duster_pose(armature_obj, driver_index, driver_world):
    """Replica a ordem exata de VennDuster.cs em espaço nativo GLB."""
    w_bind = {}
    parent = {}
    local_mat = {}
    arm_world = np.asarray(armature_obj.matrix_world, dtype=np.float64)

    for bone in armature_obj.data.bones:
        w_bind[bone.name] = T_B2G @ (arm_world @ np.asarray(bone.matrix_local, dtype=np.float64))
        parent[bone.name] = bone.parent.name if bone.parent else None

    for name, world in w_bind.items():
        par = parent[name]
        local_mat[name] = world.copy() if par is None else np.linalg.inv(w_bind[par]) @ world

    def world_of(name):
        if name in driver_world:
            return driver_world[name]
        par = parent[name]
        if par is None:
            return local_mat[name]
        return world_of(par) @ local_mat[name]

    def bind_bone(short_name, driver_name):
        cc_name = 'CC_Base_' + short_name
        w_cur = world_of(cc_name)
        parent[cc_name] = driver_name
        local_mat[cc_name] = np.linalg.inv(driver_world[driver_name]) @ w_cur
        return cc_name

    def align_bone(short_name, driver_name, next_short_name, tip_driver_name):
        cc_name = bind_bone(short_name, driver_name)
        # Posiciona a articulação na origem exata do driver em Bane.glb.
        local_mat[cc_name][:3, 3] = 0.0
        v_from = world_of('CC_Base_' + next_short_name)[:3, 3] - world_of(cc_name)[:3, 3]
        v_to = driver_world[tip_driver_name][:3, 3] - driver_world[driver_name][:3, 3]
        r_align = from_to_rotation(v_from, v_to)
        w_cur = world_of(cc_name)
        w_new = w_cur.copy()
        w_new[:3, :3] = r_align @ w_cur[:3, :3]
        local_mat[cc_name] = np.linalg.inv(driver_world[driver_name]) @ w_new

    # Escala do corpo inteiro a partir dos pés antes de reparentar tronco/cabeça/membros.
    hip_name = bind_bone('Hip', 'Hips')
    w_hip = world_of(hip_name)
    w_hip_new = w_hip.copy()
    w_hip_new[:3, :3] *= STATURE
    w_hip_new[:3, 3] *= STATURE
    local_mat[hip_name] = np.linalg.inv(driver_world['Hips']) @ w_hip_new

    bind_bone('Waist', 'Spine')
    bind_bone('Spine01', 'SpineUpper')
    bind_bone('Spine02', 'Chest')
    bind_bone('NeckTwist01', 'Neck')
    head_name = bind_bone('Head', 'Head')
    w_head = world_of(head_name)
    w_head_new = w_head.copy()
    w_head_new[1, 3] -= HEAD_DROP
    w_head_new[:3, :3] *= HEAD_SCALE
    local_mat[head_name] = np.linalg.inv(driver_world['Head']) @ w_head_new

    # Pareamento L_ -> R e R_ -> L: mantido igual ao VennDuster.cs sob R_B2G.
    fingers = (
        ('Thumb', 'Thumb'),
        ('Index', 'Index'),
        ('Mid', 'Middle'),
        ('Ring', 'Ring'),
        ('Pinky', 'Little'),
    )
    for side, hand in (('L_', 'R'), ('R_', 'L')):
        bind_bone(side + 'Thigh', 'Thigh' + hand)
        bind_bone(side + 'Calf', 'Shin' + hand)
        bind_bone(side + 'Foot', 'Foot' + hand)
        bind_bone(side + 'ToeBase', 'Toe' + hand)
        bind_bone(side + 'Clavicle', 'Clavicle' + hand)
        align_bone(side + 'Upperarm', 'Shoulder' + hand, side + 'Forearm', 'Elbow' + hand)
        align_bone(side + 'Forearm', 'Elbow' + hand, side + 'Hand', 'Wrist' + hand)
        align_bone(side + 'Hand', 'Wrist' + hand, side + 'Mid1', 'Middle0' + hand)
        for finger, digit in fingers:
            align_bone(f'{side}{finger}1', f'{digit}0{hand}', f'{side}{finger}2', f'{digit}1{hand}')
            align_bone(f'{side}{finger}2', f'{digit}1{hand}', f'{side}{finger}3', f'{digit}2{hand}')
            bind_bone(f'{side}{finger}3', f'{digit}2{hand}')

    w_target = {}
    m_delta = {}
    driver_of = {}
    for name in w_bind:
        w_target[name] = world_of(name)
        m_delta[name] = w_target[name] @ np.linalg.inv(w_bind[name])
        cur = name
        while cur is not None and cur not in driver_index:
            cur = parent[cur]
        driver_of[name] = driver_index[cur] if cur is not None else -1

    return w_target, m_delta, driver_of


def quantize_weights(joint_weight_pairs):
    """Retorna (joints[4] u1, weights[4] u1) decrescentes, soma 255, zeros no fim."""
    merged = {}
    for j, w in joint_weight_pairs:
        if w > 0.0:
            merged[j] = merged.get(j, 0.0) + float(w)
    if not merged:
        raise ValueError('vértice sem influência de pele válida')
    items = sorted(merged.items(), key=lambda kv: (-kv[1], kv[0]))[:4]
    total = sum(w for _, w in items)
    if total <= 0.0:
        raise ValueError('soma de pesos de pele nula')
    scaled = [w * (255.0 / total) for _, w in items]
    quant = [int(np.floor(val)) for val in scaled]
    rem = 255 - sum(quant)
    order = sorted(range(len(items)), key=lambda i: (-(scaled[i] - quant[i]), i))
    for i in order[:rem]:
        quant[i] += 1
    out_pairs = [(items[i][0] if quant[i] > 0 else 0, quant[i]) for i in range(len(items))]
    out_pairs.sort(key=lambda pair: (-pair[1], pair[0]))
    while len(out_pairs) < 4:
        out_pairs.append((0, 0))
    return (
        np.asarray([p[0] for p in out_pairs], dtype=np.uint8),
        np.asarray([p[1] for p in out_pairs], dtype=np.uint8),
    )


def evaluate_rest_mesh(obj, blendshape_weights=None):
    """Avalia malha em repouso (sem Armature) aplicando blendshapes de prefab."""
    hidden_mods = []
    for mod in obj.modifiers:
        if mod.type == 'ARMATURE' and mod.show_viewport:
            hidden_mods.append(mod)
            mod.show_viewport = False
    if blendshape_weights and obj.data.shape_keys:
        blocks = obj.data.shape_keys.key_blocks
        if blocks[0].name != 'Basis':
            raise ValueError(f'{obj.name}: primeiro shape key não é Basis ({blocks[0].name})')
        for kb in blocks[1:]:
            kb.value = 0.0
        for unity_idx, weight in blendshape_weights.items():
            bk_idx = unity_idx + 1
            if bk_idx >= len(blocks):
                raise ValueError(f'{obj.name}: blendshape {unity_idx} fora da faixa ({len(blocks) - 1})')
            blocks[bk_idx].value = weight
    depsgraph = bpy.context.evaluated_depsgraph_get()
    eval_obj = obj.evaluated_get(depsgraph)
    eval_mesh = eval_obj.to_mesh()
    eval_mesh.calc_loop_triangles()
    return eval_obj, eval_mesh, hidden_mods


def cleanup_rest_mesh(eval_obj, hidden_mods):
    eval_obj.to_mesh_clear()
    for mod in hidden_mods:
        mod.show_viewport = True


def extract_shape_key_deltas(obj, n_orig):
    """Extrai deltas de posição (n_orig, 3, 3) em espaço local do objeto para talk/blink/wound."""
    deltas = np.zeros((n_orig, 3, 3), dtype=np.float64)
    shape_keys = obj.data.shape_keys
    if not shape_keys:
        return deltas
    blocks = shape_keys.key_blocks
    if not blocks or blocks[0].name != 'Basis':
        return deltas
    basis_co = np.empty(n_orig * 3, dtype=np.float32)
    blocks[0].data.foreach_get('co', basis_co)
    basis_co = basis_co.reshape(n_orig, 3).astype(np.float64)
    by_name = {kb.name: kb for kb in blocks[1:]}
    tmp = np.empty(n_orig * 3, dtype=np.float32)
    for ch, names in enumerate(MORPH_CHANNELS):
        for name in names:
            kb = by_name.get(name)
            if kb is None:
                continue
            kb.data.foreach_get('co', tmp)
            deltas[:, ch] += tmp.reshape(n_orig, 3).astype(np.float64) - basis_co
    return deltas


def extract_skinned_part(obj, m_delta, driver_of, mat_lookup, blendshape_weights=None):
    """Extrai uma malha skinned deformada para o repouso do Bane.glb."""
    eval_obj, mesh, hidden_mods = evaluate_rest_mesh(obj, blendshape_weights)
    try:
        if not mesh.uv_layers:
            raise ValueError(f'{obj.name}: malha sem camada UV')
        uv_layer = mesh.uv_layers[0].data
        obj_world = np.asarray(obj.matrix_world, dtype=np.float64)
        obj_lin = obj_world[:3, :3]
        obj_nrm = np.linalg.inv(obj_lin).T
        vg_names = [vg.name for vg in obj.vertex_groups]
        slot_mats = [slot.material.name if slot.material else '' for slot in obj.material_slots]

        # Calcula LBS e quantização por vértice original antes de expandir por loop.
        n_orig = len(mesh.vertices)
        local_morph = extract_shape_key_deltas(obj, n_orig)
        has_morph = bool(np.any(np.abs(local_morph) > 1e-6))
        pos_out = np.empty((n_orig, 3), dtype=np.float64)
        morph_out = np.zeros((n_orig, 3, 2, 3), dtype=np.float64)
        m_inv_t = np.empty((n_orig, 3, 3), dtype=np.float64)
        j_out = np.empty((n_orig, 4), dtype=np.uint8)
        w_out = np.empty((n_orig, 4), dtype=np.uint8)

        for vi, v in enumerate(mesh.vertices):
            p_b = np.asarray(v.co, dtype=np.float64)
            p_obj = obj_lin @ p_b + obj_world[:3, 3]
            p0 = R_B2G @ p_obj

            raw_groups = []
            w_sum = 0.0
            for g in v.groups:
                if g.weight <= 0.0:
                    continue
                bname = vg_names[g.group]
                if bname not in m_delta:
                    continue
                drv = driver_of[bname]
                if drv < 0:
                    raise ValueError(f'{obj.name}: osso {bname} sem ancestral mapeado no Bane.glb')
                raw_groups.append((bname, drv, float(g.weight)))
                w_sum += float(g.weight)
            if w_sum <= 1e-6:
                raise ValueError(f'{obj.name}: vértice {vi} sem pesos em ossos mapeados')

            m_v = np.zeros((4, 4), dtype=np.float64)
            drv_pairs = []
            for bname, drv, w in raw_groups:
                wn = w / w_sum
                m_v += wn * m_delta[bname]
                drv_pairs.append((drv, wn))

            pos_out[vi] = m_v[:3, :3] @ p0 + m_v[:3, 3]
            if has_morph:
                lin_v = m_v[:3, :3] @ (R_B2G @ obj_lin)
                morph_out[vi, :, 0] = local_morph[vi] @ lin_v.T
            m_inv_t[vi] = np.linalg.inv(m_v[:3, :3]).T
            j_out[vi], w_out[vi] = quantize_weights(drv_pairs)

        # Expande cantos de triângulos preservando costuras de UV e normais.
        tris = mesh.loop_triangles
        n_loops = len(tris) * 3
        positions = np.empty((n_loops, 3), dtype=np.float64)
        normals = np.empty((n_loops, 3), dtype=np.float64)
        uvs = np.empty((n_loops, 2), dtype=np.float64)
        materials = np.empty(n_loops, dtype=np.uint32)
        joints = np.empty((n_loops, 4), dtype=np.uint8)
        weights = np.empty((n_loops, 4), dtype=np.uint8)
        morphs = np.zeros((n_loops, 3, 2, 3), dtype=np.float64)

        cursor = 0
        for tri in tris:
            mat_name = slot_mats[tri.material_index]
            if mat_name not in mat_lookup:
                raise ValueError(f'{obj.name}: material não mapeado: {mat_name!r}')
            mat_idx = mat_lookup[mat_name]
            for li, vi in zip(tri.loops, tri.vertices):
                positions[cursor] = pos_out[vi]
                n_b = np.asarray(mesh.corner_normals[li].vector, dtype=np.float64)
                n0 = R_B2G @ (obj_nrm @ n_b)
                normals[cursor] = m_inv_t[vi] @ n0
                u, v_coord = uv_layer[li].uv
                uvs[cursor, 0] = u
                uvs[cursor, 1] = 1.0 - v_coord
                materials[cursor] = mat_idx
                joints[cursor] = j_out[vi]
                weights[cursor] = w_out[vi]
                if has_morph:
                    morphs[cursor] = morph_out[vi]
                cursor += 1

        normals = unit_vectors(normals)
        return _deduplicate_corners(positions, normals, uvs, materials, joints, weights, morphs)
    finally:
        cleanup_rest_mesh(eval_obj, hidden_mods)


def extract_hat_part(hat_obj, w_head_target, head_driver_idx, prefab_info, mat_lookup):
    """Extrai Bane_Hat posicionado em relação a CC_Base_Head conforme HeroDuster.prefab."""
    mesh = hat_obj.data
    mesh.calc_loop_triangles()
    if not mesh.uv_layers:
        raise ValueError('Bane_Hat: malha sem camada UV')
    uv_layer = mesh.uv_layers[0].data
    slot_mats = [slot.material.name if slot.material else '' for slot in hat_obj.material_slots]
    obj_world = np.asarray(hat_obj.matrix_world, dtype=np.float64)
    obj_lin = obj_world[:3, :3]
    obj_nrm = np.linalg.inv(obj_lin).T

    # Conversão LH (Unity) -> RH (GLB): x -> -x, y -> y, z -> z;
    # quat (qx, qy, qz, qw) -> (qx, -qy, -qz, qw).
    px, py, pz = prefab_info['hat_pos_unity']
    qx, qy, qz, qw = prefab_info['hat_rot_unity']
    sx, sy, sz = prefab_info['hat_scale_unity']
    l_hat = trs_matrix(
        (-px, py, pz),
        (qx, -qy, -qz, qw),
        (sx * HAT_WIDTH_SCALE, sy, sz),
    )
    w_hat = w_head_target @ l_hat
    hat_nrm_mat = np.linalg.inv(w_hat[:3, :3]).T

    tris = mesh.loop_triangles
    n_loops = len(tris) * 3
    positions = np.empty((n_loops, 3), dtype=np.float64)
    normals = np.empty((n_loops, 3), dtype=np.float64)
    uvs = np.empty((n_loops, 2), dtype=np.float64)
    materials = np.empty(n_loops, dtype=np.uint32)
    joints = np.zeros((n_loops, 4), dtype=np.uint8)
    weights = np.zeros((n_loops, 4), dtype=np.uint8)
    joints[:, 0] = head_driver_idx
    weights[:, 0] = 255

    cursor = 0
    for tri in tris:
        mat_name = slot_mats[tri.material_index]
        if mat_name not in mat_lookup:
            raise ValueError(f'Bane_Hat: material não mapeado: {mat_name!r}')
        mat_idx = mat_lookup[mat_name]
        for li, vi in zip(tri.loops, tri.vertices):
            p_b = np.asarray(mesh.vertices[vi].co, dtype=np.float64)
            p_local_glb = R_B2G @ (obj_lin @ p_b + obj_world[:3, 3])
            positions[cursor] = w_hat[:3, :3] @ p_local_glb + w_hat[:3, 3]
            n_b = np.asarray(mesh.corner_normals[li].vector, dtype=np.float64)
            n_local_glb = R_B2G @ (obj_nrm @ n_b)
            normals[cursor] = hat_nrm_mat @ n_local_glb
            u, v_coord = uv_layer[li].uv
            uvs[cursor, 0] = u
            uvs[cursor, 1] = 1.0 - v_coord
            materials[cursor] = mat_idx
            cursor += 1

    normals = unit_vectors(normals)
    return _deduplicate_corners(positions, normals, uvs, materials, joints, weights)


def _deduplicate_corners(positions, normals, uvs, materials, joints, weights, morphs=None):
    """Solda apenas cantos com atributos (e deltas de morph) idênticos após quantização fina."""
    n = len(positions)
    if morphs is None:
        morphs = np.zeros((n, 3, 2, 3), dtype=np.float64)
    key = np.column_stack((
        np.rint(positions * 1e5).astype(np.int64),
        np.rint(normals * 1e3).astype(np.int64),
        np.rint(uvs * 1e5).astype(np.int64),
        materials.astype(np.int64),
        joints.astype(np.int64),
        weights.astype(np.int64),
        np.rint(morphs[:, :, 0].reshape(n, 9) * 1e5).astype(np.int64),
    ))
    _, first, inverse = np.unique(key, axis=0, return_index=True, return_inverse=True)
    order = np.argsort(first)
    remap = np.empty(len(first), dtype=np.uint32)
    remap[order] = np.arange(len(first), dtype=np.uint32)
    keep = first[order]
    indices = remap[inverse].astype(np.uint32)
    assert len(indices) == n and n % 3 == 0
    return {
        'position': np.ascontiguousarray(positions[keep], dtype='<f4'),
        'normal': np.ascontiguousarray(normals[keep], dtype='<f4'),
        'uv': np.ascontiguousarray(uvs[keep], dtype='<f4'),
        'material': np.ascontiguousarray(materials[keep], dtype='<u4'),
        'joint': np.ascontiguousarray(joints[keep], dtype=np.uint8),
        'weight': np.ascontiguousarray(weights[keep], dtype=np.uint8),
        'morph': np.ascontiguousarray(morphs[keep], dtype='<f4'),
        'indices': np.ascontiguousarray(indices, dtype='<u4'),
    }


def record_excluded(obj, reason, excluded_list):
    mesh = obj.data
    mesh.calc_loop_triangles()
    excluded_list.append((obj.name, len(mesh.vertices), len(mesh.loop_triangles), reason))


def main():
    if '--' not in sys.argv:
        raise SystemExit('uso: actor_duster.py -- <unity_assets_dir> <output_npz>')
    args = sys.argv[sys.argv.index('--') + 1:]
    if len(args) != 2:
        raise SystemExit('uso: actor_duster.py -- <unity_assets_dir> <output_npz>')

    unity_assets = Path(args[0]).resolve()
    output_path = Path(args[1]).resolve()
    source_files = set()

    bane_glb = unity_assets / 'Source' / 'Bane.glb'
    duster_fbx = unity_assets / 'Characters' / 'Duster' / 'Duster.fbx'
    hat_fbx = unity_assets / 'Characters' / 'Duster' / 'Hat.fbx'
    hero_fbx = unity_assets / 'Characters' / 'Hero' / 'hero_base.fbx'
    prefab_path = unity_assets / 'Characters' / 'Duster' / 'HeroDuster.prefab'

    for path in (bane_glb, duster_fbx, hat_fbx, hero_fbx, prefab_path):
        source_files.add(path.resolve())
        meta = path.with_suffix(path.suffix + '.meta')
        if meta.is_file():
            source_files.add(meta.resolve())

    driver_index, driver_world = load_bane_rig(bane_glb)
    guid_map = build_guid_map(unity_assets, source_files)
    prefab_info = parse_hero_duster_prefab(prefab_path, source_files)

    # Tabela de materiais usada por todas as peças incluídas.
    mat_specs = []
    mat_lookup = {}
    for fbx_mat, rel_path in MATERIAL_FILES.items():
        mat_file = unity_assets / rel_path
        spec = parse_unity_material(mat_file, guid_map, source_files)
        mat_lookup[fbx_mat] = len(mat_specs)
        mat_specs.append(spec)

    parts = []
    excluded = []

    # 1. Duster.fbx: armadura CC3, Bane_Duster, HeroHead_Skin e Hero_Beard.
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.fbx(filepath=str(duster_fbx))
    arm = bpy.data.objects['CC3_Base_Plus']
    w_target, m_delta, driver_of = solve_venn_duster_pose(arm, driver_index, driver_world)

    head_bs = prefab_info['blendshapes'].get(PREFAB_HEAD_SKIN_ID, {})
    beard_bs = prefab_info['blendshapes'].get(PREFAB_BEARD_ID, {})
    duster_part = extract_skinned_part(bpy.data.objects['Bane_Duster'], m_delta, driver_of, mat_lookup)
    parts.append(('Bane_Duster', duster_part))
    head_part = extract_skinned_part(bpy.data.objects['HeroHead_Skin'], m_delta, driver_of, mat_lookup, head_bs)
    parts.append(('HeroHead_Skin', head_part))
    if 'Hero_Beard' in bpy.data.objects:
        beard_part = extract_skinned_part(bpy.data.objects['Hero_Beard'], m_delta, driver_of, mat_lookup, beard_bs)
        parts.append(('Hero_Beard', beard_part))
    for name, reason in EXCLUDED_DUSTER_PARTS.items():
        if name in bpy.data.objects:
            record_excluded(bpy.data.objects[name], reason, excluded)

    # 2. Hat.fbx: Bane_Hat posicionado em CC_Base_Head.
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.fbx(filepath=str(hat_fbx))
    hat_part = extract_hat_part(
        bpy.data.objects['Bane_Hat'],
        w_target['CC_Base_Head'],
        driver_index['Head'],
        prefab_info,
        mat_lookup,
    )
    parts.append(('Bane_Hat', hat_part))

    # 3. hero_base.fbx: corpo, olhos, cabelo, sobrancelhas e cílios.
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.fbx(filepath=str(hero_fbx))
    for obj_name in ('CC_Base_Body', 'HeroHead_Eye_L', 'HeroHead_Eye_R', 'Hero_Hair', 'Hero_Eyebrows', 'Hero_Eyelashes'):
        part = extract_skinned_part(bpy.data.objects[obj_name], m_delta, driver_of, mat_lookup)
        if obj_name == 'CC_Base_Body':
            # Remove pés/tornozelos/unhas dos pés sob as botas do Duster (atravessavam o fundo das botas).
            tri_idx = part['indices'].reshape(-1, 3)
            keep_tri = np.all(part['position'][tri_idx, 1] >= 0.35, axis=1)
            tri_idx = tri_idx[keep_tri]
            keep_v, inv = np.unique(tri_idx.ravel(), return_inverse=True)
            part = {
                'position': part['position'][keep_v],
                'normal': part['normal'][keep_v],
                'uv': part['uv'][keep_v],
                'material': part['material'][keep_v],
                'joint': part['joint'][keep_v],
                'weight': part['weight'][keep_v],
                'morph': part['morph'][keep_v],
                'indices': inv.astype('<u4'),
            }
        parts.append((obj_name, part))
    for name, reason in EXCLUDED_HERO_PARTS.items():
        if name in bpy.data.objects:
            record_excluded(bpy.data.objects[name], reason, excluded)

    # Validação espacial do chapéu em relação à cabeça.
    h_lo, h_hi = head_part['position'].min(axis=0), head_part['position'].max(axis=0)
    hat_lo, hat_hi = hat_part['position'].min(axis=0), hat_part['position'].max(axis=0)
    cx_head = 0.5 * float(h_lo[0] + h_hi[0])
    cx_hat = 0.5 * float(hat_lo[0] + hat_hi[0])
    if abs(cx_hat - cx_head) >= 0.03:
        raise ValueError(f'Bane_Hat fora do eixo X da cabeça: cx_hat={cx_hat:.4f} cx_head={cx_head:.4f}')
    if not (h_lo[1] < hat_lo[1] < h_hi[1] < hat_hi[1]):
        raise ValueError(
            f'Bane_Hat mal posicionado em Y: head=[{h_lo[1]:.4f},{h_hi[1]:.4f}] hat=[{hat_lo[1]:.4f},{hat_hi[1]:.4f}]'
        )

    # Concatena todas as peças incluídas.
    offset = 0
    all_indices = []
    for _, part in parts:
        all_indices.append(part['indices'] + offset)
        offset += len(part['position'])

    position = np.concatenate([p['position'] for _, p in parts])
    normal = np.concatenate([p['normal'] for _, p in parts])
    uv = np.concatenate([p['uv'] for _, p in parts])
    material = np.concatenate([p['material'] for _, p in parts])
    joint = np.concatenate([p['joint'] for _, p in parts])
    weight = np.concatenate([p['weight'] for _, p in parts])
    morph = np.concatenate([p['morph'] for _, p in parts])
    indices = np.concatenate(all_indices).astype('<u4')

    # Validações obrigatórias antes de gravar.
    if not (np.all(np.isfinite(position)) and np.all(np.isfinite(normal)) and np.all(np.isfinite(uv))):
        raise ValueError('atributos não finitos em duster.npz')
    nrm_sq = np.sum(normal * normal, axis=1)
    if np.any(nrm_sq <= 0.99) or np.any(nrm_sq >= 1.01):
        raise ValueError(f'normais fora do raio unitário: [{nrm_sq.min():.4f}, {nrm_sq.max():.4f}]')
    if np.any(weight.sum(axis=1) != 255):
        raise ValueError('pesos uint8 não somam 255')
    if np.any(weight[:, :-1] < weight[:, 1:]):
        raise ValueError('pesos uint8 fora de ordem decrescente')
    if np.any(joint[weight == 0] != 0):
        raise ValueError('junta não zerada para peso 0')
    if np.any(joint[weight > 0] >= 66):
        raise ValueError('junta >= 66 encontrada em duster.npz')
    if len(indices) % 3 != 0 or indices.max() >= len(position):
        raise ValueError('índices inválidos em duster.npz')

    print('=== duster.npz: peças incluídas ===')
    for name, part in parts:
        lo = part['position'].min(axis=0).round(4)
        hi = part['position'].max(axis=0).round(4)
        print(f'  {name:16s} v={len(part["position"]):6d} tri={len(part["indices"]) // 3:6d} lo={lo} hi={hi}')
    print('=== duster.npz: peças excluídas ===')
    for name, nv, nt, reason in excluded:
        print(f'  {name:18s} v={nv:6d} tri={nt:6d} motivo={reason}')

    output_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = output_path.with_name(output_path.stem + '.tmp.npz')
    np.savez(
        tmp_path,
        format_version=np.asarray(2, dtype='<u4'),
        position=position,
        normal=normal,
        uv=uv,
        material=material,
        joint=joint,
        weight=weight,
        morph=morph,
        indices=indices,
        mat_names=np.asarray([m['name'] for m in mat_specs], dtype='U64'),
        mat_albedo_paths=np.asarray([m['albedo_path'] for m in mat_specs], dtype='U512'),
        mat_normal_paths=np.asarray([m['normal_path'] for m in mat_specs], dtype='U512'),
        mat_mask_paths=np.asarray([m['mask_path'] for m in mat_specs], dtype='U512'),
        mat_base_color=np.asarray([m['base_color'] for m in mat_specs], dtype='<f4'),
        mat_normal_scale=np.asarray([m['normal_scale'] for m in mat_specs], dtype='<f4'),
        mat_metallic=np.asarray([m['metallic'] for m in mat_specs], dtype='<f4'),
        mat_smoothness=np.asarray([m['smoothness'] for m in mat_specs], dtype='<f4'),
        mat_metallic_remap=np.asarray([m['metallic_remap'] for m in mat_specs], dtype='<f4'),
        mat_smoothness_remap=np.asarray([m['smoothness_remap'] for m in mat_specs], dtype='<f4'),
        mat_cutoff=np.asarray([m['cutoff'] for m in mat_specs], dtype='<f4'),
        mat_shadow_cutoff=np.asarray([m['shadow_cutoff'] for m in mat_specs], dtype='<f4'),
        part_names=np.asarray([n for n, _ in parts], dtype='U64'),
        part_kinds=np.asarray([PART_KINDS.get(n, 'opaque_body') for n, _ in parts], dtype='U32'),
        part_verts=np.asarray([len(p['position']) for _, p in parts], dtype='<u4'),
        part_tris=np.asarray([len(p['indices']) // 3 for _, p in parts], dtype='<u4'),
        excluded_names=np.asarray([e[0] for e in excluded], dtype='U64'),
        excluded_verts=np.asarray([e[1] for e in excluded], dtype='<u4'),
        excluded_tris=np.asarray([e[2] for e in excluded], dtype='<u4'),
        excluded_reasons=np.asarray([e[3] for e in excluded], dtype='U128'),
        source_files=np.asarray(sorted(str(p) for p in source_files), dtype='U512'),
    )
    os.replace(tmp_path, output_path)
    print(f'Gravado {output_path}: v={len(position)} tri={len(indices) // 3} mats={len(mat_specs)}')


if __name__ == '__main__':
    main()
