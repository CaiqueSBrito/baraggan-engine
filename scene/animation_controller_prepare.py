"""Gera o pacote de controladores e quadros locais, sem carregar importadores na partida."""
from contextlib import nullcontext
from hashlib import sha256
import json
import math
from pathlib import Path
import re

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
_UNCHECKED = object()


def runtime_payload(folder, document):
    """Valida integralmente o manifesto antes de confiar em seus deslocamentos."""
    def invalid():
        raise Invalid('animation', 'binary', 'banco de animação inválido ou incompleto',
                      'Prepare novamente o banco de animação.')

    try:
        name = document['binary']
        size = document['payload_bytes']
        poses = document['poses']
        clips = document['clips']
        if (type(document.get('format')) is not int or document['format'] != 1
                or type(document.get('packing')) is not int or document['packing'] != 1
                or not isinstance(name, str) or not re.fullmatch(r'animacao-[0-9a-f]{64}\.bin', name)
                or type(size) is not int or size < 0 or not isinstance(poses, dict)
                or not isinstance(clips, dict)):
            invalid()
        path = Path(folder) / name
        if path.is_symlink() or not path.is_file() or path.stat().st_size != size:
            invalid()
        checksum = sha256()
        with path.open('rb') as source:
            for block in iter(lambda: source.read(1024 * 1024), b''):
                checksum.update(block)
        if checksum.hexdigest() != name[9:-4]:
            invalid()
        at = 0
        for model in sorted(poses):
            pose = poses[model]
            parents, rows = pose['parents'], pose['clips']
            if (not isinstance(model, str) or not isinstance(parents, list) or not parents
                    or not isinstance(rows, dict)
                    or any(type(parent) is not int or parent < -1 or parent >= len(parents)
                           for parent in parents)):
                invalid()
            channels = len(parents) * 7
            for joint in range(len(parents)):
                seen, node = set(), joint
                while node != -1:
                    if node in seen:
                        invalid()
                    seen.add(node)
                    node = parents[node]
            for ident in sorted(rows):
                row = rows[ident]
                count, varying = row['frames'], row['varying']
                if (not isinstance(ident, str) or ident not in clips or type(count) is not int
                        or not 2 <= count <= 0xffffffff
                        or not isinstance(row.get('key'), str)
                        or not re.fullmatch(r'[0-9a-f]{64}', row['key'])
                        or not isinstance(varying, list)
                        or any(type(i) is not int or i < 0 or i >= channels for i in varying)
                        or varying != sorted(set(varying))
                        or type(row['offset']) is not int or row['offset'] != at):
                    invalid()
                at += (channels + (count - 1) * len(varying)) * 4
                for field in ('root_offset', 'contact_offset'):
                    if field in row:
                        if (field == 'contact_offset' and 'root_offset' not in row
                                or type(row[field]) is not int or row[field] != at):
                            invalid()
                        at += count * 2 * 4
        if at != size:
            invalid()
        return path
    except Invalid:
        raise
    except (OSError, ValueError, TypeError, KeyError, IndexError, AttributeError):
        invalid()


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
        for layer in definitions[ident].get('layers', ()):
            poses.add(layer['clip'])
            if 'reference' in layer:
                poses.add(layer['reference']['clip'])
    return sorted(poses)


def _by_model(data):
    models, instances = controller.bindings(data)
    used = {name: {row['controller']} for name, row in models.items() if row.get('controller')}
    for row in instances.values():
        if row['controller']:
            used.setdefault(row['model'], set()).add(row['controller'])
    return used, models


def _models(data, document):
    characters = controller._models()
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
        skeleton = actors.read_skeleton(glb, ident, path)
        if model.get('kind') == 'player':
            # armed_player conserva a ordem da pele, não a travessia da árvore.
            order = [skeleton.remap[node] for node in skeleton.source]
            skeleton.joints = skeleton.source
            skeleton.rest = skeleton.rest[order]
            indices = {node: i for i, node in enumerate(skeleton.joints)}
            skeleton.parents = [indices.get(skeleton.tree[node][0], -1) for node in skeleton.joints]
        yield ident, clips, profiles, rigs.read_rig(glb, ident), skeleton


def _plan(data):
    document = controller.runtime_definition(data)
    if document['controllers'] or _by_model(data)[0]:
        controller._native(document)
    if not _by_model(data)[0]:
        return document, None
    sources, planned, tracks = {}, [], {}
    try:
        for model, clips, profiles, body, skeleton in _models(data, document):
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
                track_id = (source_id, ident)
                if track_id not in tracks:
                    tracks[track_id] = _track_key(glb, clip)
                planned.append((model, ident, clip, glb, source, body, skeleton, profile, tracks[track_id]))
    except Invalid:
        raise
    except (OSError, ValueError, KeyError, IndexError, TypeError) as error:
        raise Invalid(f'animation/{locals().get("model", "modelo")}', 'source',
                      f'GLB inválido para clipe {locals().get("ident", "?")} '
                      f'e fonte {locals().get("source_id", "?")}: {error}',
                      'Corrija ou reimporte o GLB antes de preparar. Nada foi publicado.') from error
    return document, planned


def verify():
    _plan(library.load()[0])
    return dict(ok=True)


def _track_key(glb, clip):
    matches = [item for item in glb.data.get('animations', ())
               if (item.get('name') or '').strip() == clip['source_name']]
    if len(matches) != 1:
        raise ValueError(f'O nome de clipe “{clip["source_name"]}” precisa identificar uma única animação.')
    animation, = matches
    tracks = {}
    for channel in animation['channels']:
        target = channel['target']
        if target['path'] not in ('translation', 'rotation', 'scale') or 'node' not in target:
            continue
        sampler = animation['samplers'][channel['sampler']]
        tracks[target['node'], target['path']] = bake.digest(
            target['node'], target['path'], sampler.get('interpolation', 'LINEAR'),
            glb.accessor(sampler['input']), glb.accessor(sampler['output']))
    return bake.digest(sorted((node, kind, value) for (node, kind), value in tracks.items()))


def _sample_key(clip, source_key, body_key, skin_key, profile, tracks):
    return bake.digest(1, _RATE, source_key, body_key, skin_key,
                       {key: profile.get(key) for key in ('mode', 'pairs', 'translate')},
                       clip['start'], library.window(clip), clip['speed'], clip['reverse'],
                       clip.get('root_motion', False), tracks)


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
    root_index = root_node = None
    feet = None
    if clip.get('root_motion', False):
        roles = {role: body.names.index(name) for name, role in body.roles.items()}
        if not body.diagnosis and all(f'{side}Ankle' in roles for side in ('Left', 'Right')):
            feet = [[roles[role] for role in (f'{side}Ankle', f'{side}Toe') if role in roles]
                    for side in ('Left', 'Right')]
        nodes = {body.nodes[body.names.index(name)] for name in translate}
        roots = []
        for node in nodes:
            parent = body.loaded.tree[node][0]
            while parent != -1 and parent not in nodes:
                parent = body.loaded.tree[parent][0]
            if parent == -1:
                roots.append(node)
        if len(roots) != 1 or roots[0] not in skeleton.joints:
            raise Invalid('animation', 'root_motion', 'o perfil não indica uma única raiz de translação na pele',
                          'Indique no perfil uma única raiz de translação presente na pele.')
        root_node = roots[0]
        root_index = skeleton.joints.index(root_node)
    previous = origin = None
    for first in range(0, count, _FRAME_BLOCK):
        steps = np.arange(first, min(count, first + _FRAME_BLOCK), dtype=np.float64) / (count - 1)
        times = clip['start'] + start + (stop - start) * steps
        worlds = rigs.evaluate(source, body, mode, pairs, translate, glb, clip['source_name'], times)
        values = _local(worlds, skeleton)
        root = contact = None
        if feet is not None:
            clearance = np.stack([
                np.minimum.reduce([worlds[body.nodes[index]][:, 1, 3] - body.rest[index, 1, 3]
                                   for index in foot])
                for foot in feet
            ], axis=1)
            if not np.isfinite(clearance).all():
                raise Invalid('animation', 'poses', 'um clipe produziu alturas de contato inválidas',
                              'Confira o clipe e os esqueletos do perfil.')
            t = np.clip((clearance - .018) / .060, 0., 1.)
            contact = (1. - t * t * (3. - 2. * t)).astype('<f4')
        if root_node is not None:
            neutral = bake.node_transform(body.loaded.nodes[root_node])[:3, 3]
            parent = body.loaded.tree[root_node][0]
            if parent != -1:
                neutral = (worlds[parent][:, :3, :3] @ neutral + worlds[parent][:, :3, 3])
            displacement = worlds[root_node][:, :3, 3] - neutral
            root = displacement[:, (0, 2)].astype('<f4')
            if origin is None:
                origin = root[0].copy()
            root -= origin
            horizontal = np.zeros_like(displacement)
            horizontal[:, (0, 2)] = displacement[:, (0, 2)]
            parent = skeleton.parents[root_index]
            if parent >= 0:
                inverse = np.swapaxes(rigs.unit(worlds[skeleton.joints[parent]]), 1, 2)
                horizontal = (inverse @ horizontal[..., None])[..., 0]
            values[:, root_index, :3] -= horizontal
        # A pose não contém outro avanço horizontal das juntas superiores.
        for index, parent in enumerate(skeleton.parents):
            if parent < 0:
                for axis in (0, 2):
                    values[:, index, axis] = skeleton.rest[index, axis] * skeleton.scale + skeleton.trans[axis]
        rotations = values[..., 3:]
        if previous is not None:
            rotations[0] *= np.where(np.sum(previous * rotations[0], axis=1) < 0, -1., 1.)[:, None]
        rotations[1:] *= np.cumprod(np.where(np.sum(rotations[1:] * rotations[:-1], axis=-1) < 0, -1., 1.), axis=0)[..., None]
        if not np.isfinite(values).all() or (root is not None and not np.isfinite(root).all()):
            raise Invalid('animation', 'poses', 'um clipe produziu posições ou rotações inválidas',
                          'Confira o clipe e os esqueletos do perfil.')
        previous = rotations[-1].copy()
        yield values, root, contact


def _checked_frames(model, ident, clip, source, glb, body, skeleton, profile, count):
    try:
        yield from _frames(clip, source, glb, body, skeleton, profile, count)
    except Invalid:
        raise
    except (OSError, ValueError, KeyError, IndexError, TypeError) as error:
        raise Invalid(f'animation/{model}', 'source',
                      f'GLB inválido para clipe {ident} e fonte {clip["source"]}: {error}',
                      'Corrija ou reimporte o GLB antes de preparar. Nada foi publicado.') from error


def prepare(data, *, _raw=_UNCHECKED):
    current, captured = library.load()
    if current != data or (_raw is not _UNCHECKED and captured != _raw):
        raise Invalid('animation', 'catalog', 'a biblioteca mudou antes do preparo',
                      'Prepare novamente com a biblioteca atual.')
    _raw = captured
    document, planned = _plan(data)
    root = project.BUILD
    manifest = root / 'animacao.json'

    def check_catalog():
        if library.load()[1] != _raw:
            raise Invalid('animation', 'catalog', 'a biblioteca mudou durante o preparo',
                          'Prepare novamente com a biblioteca atual.')

    if planned is None:
        check_catalog()
        changed = manifest.exists()
        manifest.unlink(missing_ok=True)
        return dict(ok=True, manifest=None, frames=None, models=0, clips=0, rebuilt=0, reused=0,
                    changed=changed, raw_pose_bytes=0, pose_bytes=0)

    root.mkdir(parents=True, exist_ok=True)
    old, old_path, old_raw = None, None, None
    try:
        old_raw = manifest.read_bytes()
        old = json.loads(old_raw)
        old_path = runtime_payload(root, old)
    except (OSError, ValueError, Invalid):
        old = None

    rig_keys, skin_keys = {}, {}

    def rig_key(rig):
        identity = id(rig)
        if identity not in rig_keys:
            tree = [(node, parent, bake.digest(world))
                    for node, (parent, world) in sorted(rig.loaded.tree.items())]
            rig_keys[identity] = bake.digest(rig.names, rig.nodes, rig.loaded.nodes, tree, rig.rest)
        return rig_keys[identity]

    entries = []
    for model, ident, clip, glb, source, body, skeleton, profile, tracks in planned:
        try:
            skin_id = id(skeleton)
            if skin_id not in skin_keys:
                skin_keys[skin_id] = bake.digest(skeleton.joints, skeleton.parents, skeleton.rest,
                                                 skeleton.scale, skeleton.trans)
            key = _sample_key(clip, rig_key(source), rig_key(body), skin_keys[skin_id], profile, tracks)
        except Invalid:
            raise
        except (OSError, ValueError, KeyError, IndexError, TypeError) as error:
            raise Invalid(f'animation/{model}', 'source', f'GLB inválido para clipe {ident} '
                          f'e fonte {clip["source"]}: {error}',
                          'Corrija ou reimporte o GLB antes de preparar. Nada foi publicado.') from error
        entries.append((model, ident, clip, glb, source, body, skeleton, profile, key))

    if old is not None:
        prior_pairs = {(model, ident) for model, pose in old['poses'].items() for ident in pose['clips']}
        wanted_pairs = {(model, ident) for model, ident, *_ in entries}
        unchanged = prior_pairs == wanted_pairs and all(
            old['poses'][model]['parents'] == skeleton.parents
            and old['poses'][model]['clips'][ident]['key'] == key
            and old['poses'][model]['clips'][ident]['frames']
                == max(2, math.ceil(document['clips'][ident]['duration'] * _RATE) + 1)
            for model, ident, clip, glb, source, body, skeleton, profile, key in entries)
        if unchanged:
            document.update(packing=1, payload_bytes=old['payload_bytes'], poses=old['poses'], binary=old['binary'])
            encoded = library._encode(document)
            check_catalog()
            changed = encoded != old_raw
            if changed:
                with bake.staged(manifest) as index:
                    index.write(encoded)
                    bake.replace(index, manifest)
            raw_bytes = sum(row['frames'] * len(pose['parents']) * 28
                            for pose in old['poses'].values() for row in pose['clips'].values())
            pose_bytes = sum((len(pose['parents']) * 7 + (row['frames'] - 1) * len(row['varying'])) * 4
                             for pose in old['poses'].values() for row in pose['clips'].values())
            return dict(ok=True, manifest=str(manifest), frames=str(old_path), models=len(old['poses']),
                        clips=len(entries), rebuilt=0, reused=len(entries), changed=changed,
                        raw_pose_bytes=raw_bytes, pose_bytes=pose_bytes)

    poses = {}
    rebuilt = reused = raw_bytes = pose_bytes = 0
    checksum = sha256()
    with bake.staged(root / 'animacao.bin') as binary:
        def write(block):
            checksum.update(block)
            binary.write(block)

        def copy(source, offset, size):
            source.seek(offset)
            while size:
                block = source.read(min(size, 1024 * 1024))
                if not block:
                    raise Invalid('animation', 'binary', 'banco anterior foi alterado durante o preparo',
                                  'Prepare novamente o banco de animação.')
                write(block)
                size -= len(block)

        with old_path.open('rb') if old is not None else nullcontext() as previous:
            for model, ident, clip, glb, source, body, skeleton, profile, key in entries:
                pose = poses.setdefault(model, dict(parents=skeleton.parents, clips={}))
                count = max(2, math.ceil(document['clips'][ident]['duration'] * _RATE) + 1)
                raw_bytes += count * len(skeleton.joints) * 7 * 4
                old_pose = old['poses'].get(model, {}) if old else {}
                prior = old_pose.get('clips', {}).get(ident)
                if (prior and prior['key'] == key and prior['frames'] == count
                        and old_pose['parents'] == skeleton.parents):
                    row = dict(prior, offset=binary.tell())
                    length = (len(skeleton.joints) * 7 + (count - 1) * len(row['varying'])) * 4
                    copy(previous, prior['offset'], length)
                    pose_bytes += length
                    for field in ('root_offset', 'contact_offset'):
                        if field in prior:
                            row[field] = binary.tell()
                            copy(previous, prior[field], count * 8)
                    reused += 1
                else:
                    samples = np.empty((count, len(skeleton.joints), 7), dtype='<f4')
                    roots = np.empty((count, 2), dtype='<f4') if clip.get('root_motion', False) else None
                    contacts, first = None, 0
                    for values, trajectory, contact in _checked_frames(
                            model, ident, clip, source, glb, body, skeleton, profile, count):
                        last = first + len(values)
                        samples[first:last] = values
                        if roots is not None:
                            roots[first:last] = trajectory
                        if contact is not None:
                            if contacts is None:
                                contacts = np.empty((count, 2), dtype='<f4')
                            contacts[first:last] = contact
                        first = last
                    channels = len(skeleton.joints) * 7
                    flat = samples.reshape(count, channels)
                    bits = flat.view('<u4')
                    varying = [i for i in range(channels) if np.any(bits[1:, i] != bits[0, i])]
                    row = dict(key=key, frames=count, offset=binary.tell(), varying=varying)
                    write(memoryview(flat[0]).cast('B'))
                    for i in varying:
                        write(memoryview(np.ascontiguousarray(flat[1:, i])).cast('B'))
                    pose_bytes += (channels + (count - 1) * len(varying)) * 4
                    for field, values in (('root_offset', roots), ('contact_offset', contacts)):
                        if values is not None:
                            row[field] = binary.tell()
                            write(memoryview(values).cast('B'))
                    rebuilt += 1
                pose['clips'][ident] = row

        document.update(packing=1, payload_bytes=binary.tell(), poses=poses,
                        binary=f'animacao-{checksum.hexdigest()}.bin')
        frames = root / document['binary']
        encoded = library._encode(document)
        check_catalog()
        changed = old is None or encoded != old_raw
        if old is None or frames != old_path:
            bake.replace(binary, frames)
        if changed:
            with bake.staged(manifest) as index:
                index.write(encoded)
                bake.replace(index, manifest)
    return dict(ok=True, manifest=str(manifest), frames=str(frames), models=len(poses),
                clips=len(entries), rebuilt=rebuilt, reused=reused, changed=changed,
                raw_pose_bytes=raw_bytes, pose_bytes=pose_bytes)


def ensure():
    data, raw = library.load()
    return prepare(data, _raw=raw)
