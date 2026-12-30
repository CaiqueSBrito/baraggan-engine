"""Esqueletos, pareamento e poses do retargeting. Nada aqui grava: perfis ficam em `animation_retarget`.

Ossos são identificados pelo nome; a ordem dos nós no arquivo não importa. A mesma avaliação serve à prévia
e a quem for compilar clipes para a execução.
"""
from dataclasses import dataclass
import hashlib
import json

import numpy as np

import actor_motion
import actors
import animation_source
import animation_thumbnail
from bake import node_transform, transform
from structure import Invalid

HUMANOID = 'humanoide'
OWN = 'proprio'
MODES = (HUMANOID, OWN)
_LIMBS = dict(Hip='perna', Knee='perna', Ankle='perna', Toe='perna',
              Collar='braco', Shoulder='braco', Elbow='braco', Wrist='braco')
_REQUIRED = dict(Hips='o quadril', Head='a cabeça')
for _side, _which in (('Left', ('esquerdo', 'esquerda')), ('Right', ('direito', 'direita'))):
    _REQUIRED |= {f'{_side}Hip': f'a coxa {_which[1]}', f'{_side}Knee': f'a canela {_which[1]}',
                  f'{_side}Ankle': f'o pé {_which[0]}', f'{_side}Shoulder': f'o braço {_which[0]}',
                  f'{_side}Elbow': f'o antebraço {_which[0]}', f'{_side}Wrist': f'a mão {_which[1]}'}


@dataclass
class Rig:
    names: list              # ossos, pais antes dos filhos
    parents: list            # índice em `names` do osso acima, ou -1
    nodes: list              # nó glTF de cada osso
    rest: np.ndarray         # (ossos, 4, 4) de mundo, em repouso
    loaded: object           # todos os nós com o repouso de mundo (animation_thumbnail._skeleton)
    signature: str           # nomes e hierarquia
    roles: dict              # osso → junta humanoide; vazio se não for humanoide
    corrections: np.ndarray  # (ossos, 3, 3) do repouso à pose em T
    limbs: list              # (lado, membro) de cada osso humanoide
    scale_problems: list
    diagnosis: list          # (código, causa) do que impede tratar como humanoide

    def index(self):
        return {name: i for i, name in enumerate(self.names)}

    def ancestors(self, name):
        """Ossos acima de `name`, do pai à raiz."""
        bone = self.parents[self.names.index(name)]
        while bone != -1:
            yield self.names[bone]
            bone = self.parents[bone]


def problem(code, message, bone='', source=''):
    return dict(code=code, bone=bone, source=source, message=message)


def unit(matrices):
    """Rotações puras de matrizes com escala uniforme."""
    linear = matrices[..., :3, :3]
    return linear / np.linalg.norm(linear, axis=-2, keepdims=True)


def read_rig(glb, label):
    """Esqueleto de um GLB: as juntas das peles ou, sem pele, todos os nós com nome."""
    nodes = glb.data.get('nodes', [])
    animation_source._parents(nodes)
    names = [(node.get('name') or '').strip() for node in nodes]
    skinned = {joint for skin in glb.data.get('skins', ()) for joint in skin['joints']}
    chosen = skinned or {i for i, name in enumerate(names) if name}
    loaded = animation_thumbnail._skeleton(glb.data, set(range(len(nodes))))
    order = [node for node in loaded.tree if node in chosen and names[node]]
    repeated = sorted({names[node] for node in order if sum(names[other] == names[node] for other in order) > 1})
    if repeated:
        raise Invalid('animation', 'skeleton', f'{label}: há mais de um osso chamado {", ".join(repeated)}',
                      'Renomeie os ossos no arquivo.')
    if not order:
        raise Invalid('animation', 'skeleton', f'{label}: não há ossos com nome',
                      'Use um arquivo com esqueleto ou peças nomeadas.')
    index = {node: i for i, node in enumerate(order)}
    parents = []
    for node in order:
        above = loaded.tree[node][0]
        while above != -1 and above not in index:
            above = loaded.tree[above][0]
        parents.append(index.get(above, -1))
    bones = [names[node] for node in order]
    rest = np.stack([loaded.tree[node][1] for node in order])

    scale_problems = []
    for name, matrix in zip(bones, rest):
        sizes = np.linalg.norm(matrix[:3, :3], axis=0)
        if sizes.min() < 1e-8 or sizes.max() > sizes.min() * 1.001 or np.linalg.det(matrix[:3, :3]) < 0:
            scale_problems.append(problem('escala', f'{label}: o osso {name} tem escala espelhada, nula ou '
                                          'não uniforme', name))
    signature = sorted((name, bones[parent] if parent >= 0 else '') for name, parent in zip(bones, parents))
    rig = Rig(bones, parents, order, rest, loaded, hashlib.sha256(json.dumps(signature).encode()).hexdigest(),
              {}, np.tile(np.eye(3), (len(bones), 1, 1)), [('', '')] * len(bones), scale_problems, [])
    if not scale_problems:
        _classify(rig, label)
    return rig


def _classify(rig, label):
    """Juntas humanoides, correção até a pose em T e membro de cada osso, pela mesma leitura do elenco."""
    turns = unit(rig.rest)
    bind = np.tile(np.eye(4), (len(rig.names), 1, 1))
    bind[:, :3, :3], bind[:, :3, 3] = turns, rig.rest[:, :3, 3]
    report = actors.diagnose_skeleton(rig.names, rig.parents, np.linalg.inv(bind))
    if not report['valid']:
        rig.diagnosis = [('esqueleto', f'{label}: {cause}') for cause in report['problems']]
        return
    upright = {}
    for junction, (bone, quat) in zip(actor_motion.JOINTS, report['skeleton'][2], strict=True):
        if bone != actors.UNMAPPED:
            rig.roles[rig.names[bone]] = junction
            upright[bone] = transform((0, 0, 0), np.asarray(quat, dtype=np.float64), (1, 1, 1))[:3, :3]
    for i, (name, parent) in enumerate(zip(rig.names, rig.parents)):
        if i in upright:
            rig.corrections[i] = upright[i] @ turns[i].T
        elif parent >= 0:
            rig.corrections[i] = rig.corrections[parent]
        role = rig.roles.get(name)
        if role:
            side = 'L' if role.startswith('Left') else 'R' if role.startswith('Right') else ''
            rig.limbs[i] = side, _LIMBS.get(role.removeprefix('Left').removeprefix('Right'), 'tronco')
        elif parent >= 0:
            rig.limbs[i] = rig.limbs[parent]

    at = {role: rig.rest[rig.names.index(name), :3, 3] for name, role in rig.roles.items()}
    if at['Head'][1] <= at['Hips'][1]:
        rig.diagnosis.append(('eixos', f'{label}: o esqueleto não está de pé com Y para cima'))
    feet = [at[f'{side}Toe'] - at[f'{side}Ankle'] for side in ('Left', 'Right') if f'{side}Toe' in at]
    if feet and all(foot[2] < 0 for foot in feet):
        rig.diagnosis.append(('eixos', f'{label}: o esqueleto olha para -Z; a frente esperada é +Z'))


def suggest(source, body, mode):
    """{osso do corpo: osso da fonte}: pelas juntas humanoides e, no resto, pelo mesmo nome."""
    def key(name):
        return ''.join(char for char in name.rsplit(':', 1)[-1].casefold() if char.isalnum())

    pairs = {}
    if mode == HUMANOID:
        by_role = {role: name for name, role in source.roles.items()}
        pairs = {name: by_role[role] for name, role in body.roles.items() if role in by_role}
    named = {key(name): name for name in source.names}
    at_source, at_body = source.index(), body.index()
    for name in body.names:
        other = named.get(key(name))
        if name in pairs or other is None or other in pairs.values():
            continue
        if mode == HUMANOID and (name in body.roles or other in source.roles
                                 or body.limbs[at_body[name]] != source.limbs[at_source[other]]):
            continue
        pairs[name] = other
        if _crossed(source, body, pairs):
            del pairs[name]
    return pairs


def _crossed(source, body, pairs):
    """Pares que contrariam a hierarquia: (osso, osso pareado acima dele no corpo)."""
    present = set(source.names)
    paired = {name: other for name, other in pairs.items() if name in body.names and other in present}
    found = []
    for name, other in paired.items():
        above = next((bone for bone in body.ancestors(name) if bone in paired), None)
        if above is not None and paired[above] != other and paired[above] not in source.ancestors(other):
            found.append((name, above))
    return found


def check(source, body, mode, pairs, translate):
    """Tudo o que impede usar o pareamento."""
    problems = [*source.scale_problems, *body.scale_problems]
    if mode == HUMANOID:
        problems += [problem(code, cause) for code, cause in (*source.diagnosis, *body.diagnosis)]
    if not pairs:
        problems.append(problem('vazio', 'nenhum osso pareado'))
    at_source, at_body = source.index(), body.index()
    for name, other in pairs.items():
        if name not in at_body:
            problems.append(problem('ausente', f'o corpo não tem o osso {name}', name, other))
        elif other not in at_source:
            problems.append(problem('ausente', f'a fonte não tem o osso {other}', name, other))
    for name, above in _crossed(source, body, pairs):
        problems.append(problem('hierarquia', f'{name} fica abaixo de {above} no corpo, mas {pairs[name]} não fica '
                                f'abaixo de {pairs[above]} na fonte', name, pairs[name]))
    if mode == HUMANOID and not (source.diagnosis or body.diagnosis):
        for name, other in pairs.items():
            if name not in at_body or other not in at_source:
                continue
            (side, limb), (other_side, other_limb) = body.limbs[at_body[name]], source.limbs[at_source[other]]
            if side and other_side and side != other_side:
                problems.append(problem('lado', f'lado invertido: {name} recebe {other}', name, other))
            elif limb and other_limb and limb != other_limb:
                problems.append(problem('membro', f'{name} ({limb}) recebe {other} ({other_limb})', name, other))
        for name, role in body.roles.items():
            if role in _REQUIRED and name not in pairs:
                problems.append(problem('obrigatorio', f'falta o par de {_REQUIRED[role]} ({name})', name))
    for name in translate or ():
        if name not in pairs:
            problems.append(problem('ausente', f'o deslocamento pede {name}, que não está pareado', name))
    return problems


def moving(body, mode, pairs, translate):
    """Ossos do corpo que recebem o deslocamento; os demais mantêm o comprimento de repouso."""
    if translate is not None:
        return list(translate)
    if mode == HUMANOID:
        return [name for name, role in body.roles.items() if role == 'Hips' and name in pairs]
    tops = [name for name in body.names if name in pairs and not any(a in pairs for a in body.ancestors(name))]
    return tops if len(tops) == 1 else []


def ratio(source, body, mode, pairs):
    """Escala do deslocamento: altura do quadril (humanoide) ou tamanho da parte pareada."""
    def height(rig):
        rows = {role: rig.rest[rig.names.index(name), 1, 3] for name, role in rig.roles.items()}
        return rows['Hips'] - min(rows.values())

    def extent(rig, names):
        points = rig.rest[[rig.names.index(name) for name in names], :3, 3]
        return np.linalg.norm(np.ptp(points, axis=0))

    if mode == HUMANOID:
        return float(height(body) / height(source))
    given, wanted = extent(source, pairs.values()), extent(body, pairs.keys())
    return float(wanted / given) if given > 1e-6 and wanted > 1e-6 else 1.0


def evaluate(source, body, mode, pairs, translate, glb, clip, times):
    """Matrizes de mundo de cada nó do corpo, por instante da fonte: {nó: (instantes, 4, 4)}.

    Cada osso pareado repete, em coordenadas de mundo, o giro da fonte desde o repouso dela (em pose de T
    nos humanoides); os demais acompanham o pai. Só os ossos de `translate` saem do comprimento de repouso.
    """
    loaded, moved = animation_thumbnail.sample(glb, clip, times, source.nodes)
    frames = len(times)
    moved = {node: np.broadcast_to(matrices, (frames, 4, 4)) for node, matrices in moved.items()}
    at_source, at_body = source.index(), body.index()
    paired = {body.nodes[at_body[name]]: at_source[other] for name, other in pairs.items()}
    shifted = {body.nodes[at_body[name]]: any(a in translate for a in body.ancestors(name)) for name in translate}
    factor = ratio(source, body, mode, pairs)
    result = {}
    for node, (parent, _) in body.loaded.tree.items():
        local = node_transform(body.loaded.nodes[node])
        world = np.broadcast_to(local if parent == -1 else result[parent] @ local, (frames, 4, 4)).copy()
        if node in paired:
            bone = paired[node]
            target = body.nodes.index(node)
            given, wanted = unit(source.rest[bone]), unit(body.rest[target])
            if mode == HUMANOID:
                given, wanted = source.corrections[bone] @ given, body.corrections[target] @ wanted
            sizes = np.linalg.norm(world[:, :3, :3], axis=1)
            world[:, :3, :3] = (unit(moved[source.nodes[bone]]) @ given.T @ wanted) * sizes[:, None, :]
            if node in shifted:
                point = source.rest[bone, :, 3]
                above = source.loaded.tree[source.nodes[bone]][0]
                # Abaixo de outro osso deslocado, só conta o que este andou em relação ao próprio pai.
                if shifted[node] and above != -1:
                    point = moved[above] @ np.linalg.inv(source.loaded.tree[above][1]) @ point
                world[:, :3, 3] += (moved[source.nodes[bone]][:, :3, 3] - point[..., :3]) * factor
        result[node] = world
    return result


def describe(rig):
    return [dict(name=name, parent=rig.names[parent] if parent >= 0 else None, side=side, group=limb)
            for name, parent, (side, limb) in zip(rig.names, rig.parents, rig.limbs)]
