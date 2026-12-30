"""Gera o pacote de controladores e quadros locais, sem carregar importadores na partida."""
from hashlib import sha256
import math

import numpy as np

import actor_motion
import actors
import animation_controller as controller
import animation_library as library
import animation_retarget as retarget
import animation_retarget_rig as rigs
import bake
import cast
import project
from structure import Invalid

_FRAME_BLOCK = 120
_RATE = 30


def _required(controller_ids, definitions):
    poses, seen = set(), set()
    graph = list(controller_ids)
    while graph:
        ident = graph.pop()
        if ident in seen:
            continue
        seen.add(ident)
        for state in definitions[ident]['states'].values():
            if state['type'] == 'clip':
                poses.add(state['clip'])
            elif state['type'] == 'graph':
                graph.append(state['graph'])
            else:
                poses.update(sample['clip'] for sample in state.get('samples', ()))
    return sorted(poses)


def _by_model(data):
    models, instances = controller.bindings(data)
    used = {name: {row['controller']} for name, row in models.items() if row.get('controller')}
    for row in instances.values():
        if row['controller']:
            used.setdefault(row['model'], set()).add(row['controller'])
    return used, models


def _models(data, document):
    characters = {entry['id']: entry for entry in cast.read()['characters']}
    used, playback = _by_model(data)
    saved = data.get('profiles', {})
    for ident, graph in sorted(used.items()):
        entity = f'animation/{ident}'
        model = characters.get(ident)
        if model is None:
            raise Invalid(entity, 'model', 'o modelo do vínculo não está mais no catálogo do elenco',
                          'Escolha outro modelo antes de preparar a animação.')
        clips = _required(graph, document['controllers'])
        if not clips:
            continue
        path = cast.locate(model['file']).resolve()
        profiles = [(key, library._get(saved, key, 'profile')) for key in playback.get(ident, {}).get('profiles', [])]
        for key, profile in profiles:
            if retarget.body_path(profile['body']) != path:
                raise Invalid(entity, 'profiles', f'o perfil {key} pertence a outro corpo',
                              'Use um perfil com o mesmo GLB cadastrado no elenco.')
        glb = actors.SourceGlb(path)
        yield ident, clips, profiles, rigs.read_rig(glb, ident), actors.read_skeleton(glb, ident, path)


def _local(worlds, skeleton):
    # Referencial dos clipes nativos: metros, quat xyzw e posições relativas aos pais, sem escala animada.
    joints = np.stack([worlds[node] for node in skeleton.joints], axis=1)
    position, rotation = joints[..., :3, 3], rigs.unit(joints)
    local = np.empty(position.shape[:-1] + (7,), dtype='<f4')
    for i, parent in enumerate(skeleton.parents):
        p, r = position[:, i], rotation[:, i]
        if parent >= 0:
            inverse = np.swapaxes(rotation[:, parent], 1, 2)
            p = (inverse @ (p - position[:, parent])[..., None])[..., 0]
            r = inverse @ r
        local[:, i, :3] = p
        local[:, i, 3:] = actor_motion._matrix_quats(r)
    return local


def _frames(clip, source, glb, body, skeleton, profile, count):
    start, stop = library.window(clip)
    if clip['reverse']:
        start, stop = stop, start
    pairs, mode = profile['pairs'], profile['mode']
    translate = rigs.moving(body, mode, pairs, profile.get('translate'))
    previous = None
    for first in range(0, count, _FRAME_BLOCK):
        steps = np.arange(first, min(count, first + _FRAME_BLOCK), dtype=np.float64) / (count - 1)
        times = clip['start'] + start + (stop - start) * steps
        worlds = rigs.evaluate(source, body, mode, pairs, translate, glb, clip['source_name'], times)
        values = _local(worlds, skeleton)
        # Até a física aplicar Root Motion, as pernas usam a pose sem outro avanço horizontal da raiz.
        for index, parent in enumerate(skeleton.parents):
            if parent < 0:
                for axis in (0, 2):
                    values[:, index, axis] = skeleton.rest[index, axis] * skeleton.scale + skeleton.trans[axis]
        rotations = values[..., 3:]
        if previous is not None:
            rotations[0] *= np.where(np.sum(previous * rotations[0], axis=1) < 0, -1., 1.)[:, None]
        rotations[1:] *= np.cumprod(np.where(np.sum(rotations[1:] * rotations[:-1], axis=-1) < 0, -1., 1.), axis=0)[..., None]
        if not np.isfinite(values).all():
            raise Invalid('animation', 'poses', 'um clipe produziu posições ou rotações inválidas',
                          'Confira o clipe e os esqueletos do perfil.')
        previous = rotations[-1].copy()
        yield values


def prepare(data):
    document = controller.runtime_definition(data)
    controller._native(document)
    root = project.BUILD
    root.mkdir(parents=True, exist_ok=True)
    manifest = root / 'animacao.json'
    poses, sources = {}, {}
    checksum = sha256()
    with bake.staged(root / 'animacao.bin') as binary, bake.staged(manifest) as index:
        for model, clips, profiles, body, skeleton in _models(data, document):
            table = {}
            for ident in clips:
                clip = data['clips'][ident]
                source_id = clip['source']
                if source_id not in sources:
                    sources[source_id] = retarget._source_rig(source_id)
                glb, source = sources[source_id]
                found = next(((id_, p) for id_, p in profiles if p['source_sig'] == source.signature), None)
                if found is None:
                    raise Invalid(f'animation/{model}', 'profiles', f'não há perfil compatível para o clipe {ident}',
                                  'Associe um perfil de retargeting da fonte ao modelo. Nada foi publicado.')
                profile_id, profile = found
                retarget._require_valid(f'animation/{profile_id}', retarget._stale(profile, source, body) +
                                        retarget._check_draft(profile, source, body))
                count = max(2, math.ceil(document['clips'][ident]['duration'] * _RATE) + 1)
                table[ident] = dict(frames=count, offset=binary.tell())
                for values in _frames(clip, source, glb, body, skeleton, profile, count):
                    block = memoryview(values).cast('B')
                    checksum.update(block)
                    binary.write(block)
            poses[model] = dict(parents=skeleton.parents, clips=table)
        frames = root / f'animacao-{checksum.hexdigest()}.bin'
        document['poses'] = poses
        document['binary'] = frames.name
        index.write(library._encode(document))
        # Publica a versão completa primeiro. Quem ainda lê o manifesto anterior mantém suas poses.
        if not frames.is_file():
            bake.replace(binary, frames)
        bake.replace(index, manifest)
    return dict(ok=True, manifest=str(manifest), frames=str(frames), models=len(poses),
                clips=sum(len(pose['clips']) for pose in poses.values()))
