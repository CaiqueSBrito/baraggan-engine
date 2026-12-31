"""Perfis de retargeting do projeto: corpo, esqueleto da fonte e pares de ossos.

Os perfis moram no catálogo da biblioteca (`animacoes.json`), com o mesmo desfazer. As poses não são
gravadas: saem da fonte, do corpo e do perfil a cada pedido, e reimportar não toca no pareamento.
Operações chamadas por `animation_library.request`.
"""
from pathlib import Path

import numpy as np

import actor_motion
import actors
import animation_library as library
import animation_retarget_rig as rigs
import animation_thumbnail
import cast
import project
from structure import Invalid

_ENGINE = 'engine:'
_MESH_TRIANGLES = 5000


def _roots():
    return ('', project.ROOT), (_ENGINE, project.FREE_CAST.parents[1])


def body_path(ref):
    """Arquivo de um corpo: caminho relativo ao projeto ou `engine:` mais o caminho nos recursos da engine."""
    if isinstance(ref, str) and ref:
        prefix, root = _roots()[ref.startswith(_ENGINE)]
        root = root.resolve()
        path = (root / ref.removeprefix(prefix)).resolve()
        if path.is_relative_to(root) and path.suffix.lower() == '.glb' and path.is_file():
            return path
    raise Invalid('animation', 'body', f'corpo não encontrado: {ref or "(nenhum)"}',
                  'Use um valor listado por ./engine/run animation bodies.')


def _body_rig(ref):
    return rigs.read_rig(actors.SourceGlb(body_path(ref)), f'corpo {ref}')


def _source_rig(source_id):
    glb = actors.SourceGlb(library.source_glb(source_id))
    return glb, rigs.read_rig(glb, f'fonte {source_id}')


def _bodies(action):
    terms = library._plain(action.get('search') or '').split()
    rows = []
    for prefix, root in _roots():
        for path in sorted(root.rglob('*.glb')):
            relative = path.relative_to(root)
            if relative.parts[0] == 'animacoes' or any(part.startswith('.') for part in relative.parts):
                continue
            ref = prefix + relative.as_posix()
            if not all(term in library._plain(ref) for term in terms):
                continue
            try:
                data = actors.SourceGlb(path).data
            except (OSError, ValueError):
                continue
            joints = {joint for skin in data.get('skins', ()) for joint in skin['joints']}
            if joints or action.get('all'):
                rows.append(dict(body=ref, name=path.stem, skinned=bool(joints),
                                 bones=len(joints) or sum(bool(node.get('name')) for node in data.get('nodes', ()))))
    return dict(ok=True, bodies=rows)


def _draft(base, action, *, loaded=None):
    """(perfil pedido, GLB da fonte, esqueleto da fonte, esqueleto do corpo): a base com o que a ação muda."""
    profile = {key: base[key] for key in ('name', 'mode', 'body', 'source', 'pairs', 'translate') if key in base}
    for key in ('name', 'mode', 'body', 'source', 'pairs', 'translate'):
        if action.get(key) is not None:
            profile[key] = action[key]
    if not profile.get('source'):
        raise Invalid('animation', 'source', 'fonte não informada', 'Informe o ID de uma fonte da biblioteca.')
    if loaded is None:
        glb, source = _source_rig(profile['source'])
        body = _body_rig(profile.get('body'))
    else:
        glb, source, body = loaded
    if profile.get('mode') is None:
        profile['mode'] = rigs.OWN if source.diagnosis or body.diagnosis else rigs.HUMANOID
    if profile['mode'] not in rigs.MODES:
        raise Invalid('animation', 'mode', f'modo desconhecido: {profile["mode"]}', f'Use {", ".join(rigs.MODES)}.')
    pairs = profile.get('pairs')
    pairs = rigs.suggest(source, body, profile['mode']) if pairs is None else pairs
    changes = action.get('changes') or {}
    if not isinstance(pairs, dict) or not isinstance(changes, dict):
        raise Invalid('animation', 'pairs', 'pareamento inválido', 'Use um objeto {osso do corpo: osso da fonte}.')
    pairs = dict(pairs) | changes
    profile['pairs'] = {name: other for name, other in pairs.items() if other is not None}
    if not all(isinstance(other, str) for other in profile['pairs'].values()):
        raise Invalid('animation', 'pairs', 'pareamento inválido', 'Cada par aponta para o nome de um osso.')
    translate = profile.get('translate')
    if translate is not None and not (isinstance(translate, list) and all(isinstance(n, str) for n in translate)):
        raise Invalid('animation', 'translate', 'lista inválida', 'Informe os nomes dos ossos do corpo.')
    return profile, glb, source, body


def _check_draft(profile, source, body):
    return rigs.check(source, body, profile['mode'], profile['pairs'], profile.get('translate'))


def _require_valid(entity, problems):
    if problems:
        raise Invalid(entity, 'pairs', '; '.join(item['message'] for item in problems),
                      'Corrija o pareamento. Nada foi gravado.')


def _report(profile, source, body):
    problems = _check_draft(profile, source, body)
    mode, pairs = profile['mode'], profile['pairs']
    return dict(mode=mode, source=profile['source'], body=profile['body'], pairs=pairs, problems=problems,
                ratio=None if problems else rigs.ratio(source, body, mode, pairs),
                translate=rigs.moving(body, mode, pairs, profile.get('translate')),
                body_bones=rigs.describe(body), source_bones=rigs.describe(source))


def _stored(data, profile_id):
    return library._get(data.get('profiles', {}), profile_id, 'profile')


def _suggest(action):
    wanted = {key: action.get(key) for key in ('source', 'body', 'mode')}
    profile, _, source, body = _draft({}, wanted)
    return dict(ok=True, **_report(profile, source, body))


def _check(action):
    data, _ = library.load()
    base = _stored(data, action['id']) if action.get('id') else {}
    profile, _, source, body = _draft(base, action)
    report = _report(profile, source, body)
    result = dict(ok=not report['problems'], **report)
    if report['problems']:
        result['error'] = '; '.join(item['message'] for item in report['problems'])
    return result


def _save(action):
    data, old_raw = library.load()
    profiles = data.get('profiles', {})
    profile_id = action.get('id')
    base = _stored(data, profile_id) if profile_id else {}
    profile, _, source, body = _draft(base, action)
    _require_valid(f'animation/{profile_id or "perfil"}', _check_draft(profile, source, body))
    default = f'{profile["source"]} em {Path(profile["body"]).stem}'
    profile['name'] = library._text(profile.get('name', default), 'animation', 'name') or default
    if not profile_id:
        profile_id = cast._unique_id(library._slug(profile['name'], 'perfil'), set(profiles))
    data['profiles'] = profiles | {profile_id: dict(profile, source_sig=source.signature, body_sig=body.signature)}
    library._commit(old_raw, data)
    return library._library(data, id=profile_id)


def _stale(profile, source, body):
    """Esqueletos que mudaram desde a última validação: o mapa fica, mas só volta a valer depois de salvo."""
    return [rigs.problem('esqueleto', f'o esqueleto {which} mudou desde a última validação; revise e salve o perfil')
            for which, rig, key in (('da fonte', source, 'source_sig'), ('do corpo', body, 'body_sig'))
            if rig.signature != profile[key]]


def _inspect_profile(profile_id, profile):
    """(perfil com situação, relatório ou None quando a fonte ou o corpo sumiram)."""
    try:
        draft, _, source, body = _draft(profile, {})
    except (Invalid, OSError, ValueError) as error:
        problems, report = [rigs.problem('ausente', str(error))], None
    else:
        report = _report(draft, source, body)
        problems = _stale(profile, source, body) + report['problems']
    return dict(profile, id=profile_id, status='revalidar' if problems else 'ok', problems=problems), report


def _list(_action):
    data, _ = library.load()
    return dict(ok=True, profiles=[_inspect_profile(key, profile)[0]
                                   for key, profile in sorted(data.get('profiles', {}).items())])


def _show(action):
    data, _ = library.load()
    profile, report = _inspect_profile(action['id'], _stored(data, action['id']))
    return dict(ok=True, profile=profile, report=report)


def _remove(action):
    data, old_raw = library.load()
    _stored(data, action['id'])
    del data['profiles'][action['id']]
    library._commit(old_raw, data)
    return library._library(data, id=action['id'])


def _mesh(ref, rig, worlds, frame, count):
    """Cantos dos triângulos do corpo deformado num quadro; -1 é o repouso."""
    import species_mesh

    if type(frame) is not int or not -1 <= frame < count:
        raise Invalid('animation', 'mesh_frame', f'quadro {frame} fora da prévia', f'Use de -1 a {count - 1}.')
    if frame < 0:
        worlds = {node: matrix[None] for node, (_, matrix) in rig.loaded.tree.items()}
    model = species_mesh.model(body_path(ref))
    total = sum(len(piece.mesh.faces) for piece in model.pieces)
    corners = []
    for piece in model.pieces:
        limit = max(1, _MESH_TRIANGLES * len(piece.mesh.faces) // total)
        joints = len(piece.movers) if len(piece.movers) > 1 else 0
        reduced = species_mesh.Piece(piece.name, species_mesh._reduce(piece.mesh, limit, joints), None,
                                     piece.movers, piece.binds, piece.bones)
        corners.append(species_mesh._posed(reduced, worlds, max(frame, 0), np.eye(4))[0].reshape(-1, 3))
    return dict(frame=frame, positions=np.concatenate(corners).astype(np.float32).tolist())


def _quats(matrices):
    return actor_motion._matrix_quats(rigs.unit(matrices)).astype(np.float32).tolist()


def _character_target(ident, expected):
    entry = next((row for row in cast.read()['characters'] if row['id'] == ident), None)
    if entry is None:
        raise Invalid('animation', 'character', f'personagem desconhecido: {ident}',
                      'Escolha um personagem do catálogo.')
    if expected is not None and expected != entry['file']:
        raise Invalid('animation', 'expect_file', 'o arquivo do personagem mudou',
                      'Reabra o catálogo e escolha o personagem novamente.')
    path = cast.locate(entry['file']).resolve()
    for prefix, root in _roots():
        root = root.resolve()
        if path.is_relative_to(root):
            return entry, path, prefix + path.relative_to(root).as_posix()
    raise Invalid('animation', 'body', 'corpo fora das raízes permitidas',
                  'Escolha um corpo do projeto ou dos recursos da engine.')


def _character_profile(data, ident, path, source_id, source, body):
    profiles = data.get('profiles', {})
    bound = data.get('bindings', {}).get('models', {}).get(ident, {}).get('profiles', [])
    ordered = sorted(profiles, key=lambda key: (profiles[key]['source'] != source_id, key))
    seen = set()
    for profile_id in (*bound, *ordered):
        if profile_id in seen:
            continue
        seen.add(profile_id)
        saved = profiles.get(profile_id)
        if saved is None or _stale(saved, source, body):
            continue
        try:
            candidate = body_path(saved['body'])
        except Invalid:
            continue
        if candidate != path or _check_draft(saved, source, body):
            continue
        return profile_id
    return None


def _retarget(action):
    """Ensaia um clipe num corpo, com perfil salvo ou rascunho, sem gravar."""
    character = action.get('character')
    if action.get('expect_file') is not None and character is None:
        raise Invalid('animation', 'expect_file', 'arquivo esperado sem personagem',
                      'Informe também o personagem do catálogo.')
    if character is not None:
        for field in ('profile', 'body', 'mode', 'pairs', 'changes', 'translate'):
            if action.get(field) is not None:
                raise Invalid('animation', field, 'personagem não pode ser combinado com perfil ou rascunho',
                              'Escolha somente o personagem para este ensaio.')
    data, _ = library.load()
    clip = library._get(data['clips'], action.get('clip'), 'clip')
    profile_id = action.get('profile')
    if character is not None:
        entry, path, ref = _character_target(character, action.get('expect_file'))
        glb, source = _source_rig(clip['source'])
        body = _body_rig(ref)
        profile_id = _character_profile(data, character, path, clip['source'], source, body)
        saved = _stored(data, profile_id) if profile_id is not None else {}
        profile, glb, source, body = _draft(saved, dict(body=ref, source=clip['source']),
                                            loaded=(glb, source, body))
        _require_valid(f'animation/{profile_id or "perfil"}', _check_draft(profile, source, body))
    elif profile_id:
        saved = _stored(data, profile_id)
        # O clipe pode vir de outra fonte, desde que o esqueleto seja o validado.
        profile, glb, source, body = _draft(saved, dict(source=clip['source']))
        _require_valid(f'animation/{profile_id}', _stale(saved, source, body) + _check_draft(profile, source, body))
    else:
        profile, glb, source, body = _draft({}, dict(action, source=clip['source'], name=None))
        _require_valid('animation/perfil', _check_draft(profile, source, body))
    mode, pairs = profile['mode'], profile['pairs']
    start, stop = library.window(clip)
    duration, times = animation_thumbnail.timeline(clip['start'] + start, clip['start'] + stop, clip['speed'],
                                                   clip['reverse'])
    worlds = rigs.evaluate(source, body, mode, pairs, rigs.moving(body, mode, pairs, profile.get('translate')),
                           glb, clip['source_name'], times)
    bones = np.stack([worlds[node] for node in body.nodes], axis=1)
    if not np.isfinite(bones).all():
        raise Invalid('animation', 'retarget', 'a prévia gerou posições inválidas', 'Confira a escala dos esqueletos.')
    preview = dict(duration=duration, loop=clip['loop'], parents=body.parents, names=body.names,
                   frames=bones[:, :, :3, 3].astype(np.float32).tolist(), rotations=_quats(bones),
                   rest=body.rest[:, :3, 3].astype(np.float32).tolist(), rest_rotations=_quats(body.rest))
    if action.get('mesh_frame') is not None:
        preview['mesh'] = _mesh(profile['body'], body, worlds, action['mesh_frame'], len(times))
    result = dict(ok=True, clip=action['clip'], profile=profile_id, ratio=rigs.ratio(source, body, mode, pairs),
                  preview=preview)
    if character is not None:
        result.update(character=character, character_name=entry.get('name') or character, body=ref)
    return result


OPERATIONS = {
    'bodies': _bodies, 'suggest': _suggest, 'check': _check, 'profile-save': _save, 'profile-list': _list,
    'profile-show': _show, 'profile-remove': _remove, 'retarget': _retarget,
}
