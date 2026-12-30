"""Leitura e conferência de clipes e esqueletos de GLB, glTF e FBX, sem gravar no projeto."""
from collections import Counter
import hashlib
import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory

import cast
import project
from structure import Invalid

_PATHS = ('translation', 'rotation', 'scale', 'weights')
_ERRORS = (OSError, ValueError, KeyError, IndexError, TypeError, struct.error)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def prepare(source, tmp_dir):
    """(GLB autocontido, avisos). FBX é convertido uma vez por conteúdo e guardado em .umbra."""
    source = Path(source).expanduser()
    cached = None
    if source.suffix.lower() == '.fbx' and source.is_file():
        cached = project.BUILD / 'animacoes' / (digest(source.read_bytes()) + '.glb')
        if cached.is_file():
            return cached, ['Convertido de FBX para GLB usando Blender.']
    try:
        glb, notes = cast._prepare_glb(source, Path(tmp_dir), entity='animation', field='file')
    except Invalid:
        raise
    except _ERRORS as error:
        raise _unreadable(source, error) from error
    if cached is not None:
        cast._write_atomic(cached, glb.read_bytes())
        glb = cached
    return glb, notes


def preserved(source):
    """Bytes que o projeto guarda desta fonte: o FBX original ou o GLB autocontido."""
    source = Path(source).expanduser()
    if source.suffix.lower() == '.fbx':
        return source.read_bytes()
    with TemporaryDirectory(prefix='vigilia-anim-') as tmp:
        return prepare(source, tmp)[0].read_bytes()


def read(source):
    """(relatório, bytes a preservar, extensão) de um arquivo de animação."""
    source = Path(source).expanduser()
    with TemporaryDirectory(prefix='vigilia-anim-') as tmp:
        glb_path, notes = prepare(source, tmp)
        try:
            report = _inspect(glb_path)
        except _ERRORS as error:
            raise _unreadable(source, error) from error
        extension = 'fbx' if source.suffix.lower() == '.fbx' else 'glb'
        raw = (source if extension == 'fbx' else glb_path).read_bytes()
    report['warnings'] = [*notes, *report['warnings']]
    return report, raw, extension


def _unreadable(source, error):
    return Invalid('animation', 'file', f'não foi possível ler {source.name}: {error}',
                   'Exporte de novo em GLB, glTF ou FBX.')


def _parents(nodes):
    parents = {}
    for index, node in enumerate(nodes):
        for child in node.get('children', ()):
            if not 0 <= child < len(nodes) or child in parents:
                raise ValueError('hierarquia de nós inválida')
            parents[child] = index
    for index in parents:
        seen = {index}
        while index in parents:
            index = parents[index]
            if index in seen:
                raise ValueError('hierarquia de nós com ciclo')
            seen.add(index)
    return parents


def _name(nodes, index):
    return (nodes[index].get('name') or '').strip()


def _inspect(path):
    import actors

    glb = actors.SourceGlb(path)
    nodes = glb.data.get('nodes', [])
    parents = _parents(nodes)
    animations = glb.data.get('animations', [])
    warnings, clips, animated = [], [], set()
    names = [(animation.get('name') or '').strip() for animation in animations]
    repeated = Counter(names)

    skins = [(skin.get('name'), list(skin['joints'])) for skin in glb.data.get('skins', ())]
    for name, animation in zip(names, animations):
        clip, targets = _clip(glb, name or '(sem nome)', animation, len(nodes), warnings)
        animated |= targets
        if not name:
            clip['problem'] = 'clipe sem nome'
        elif repeated[name] > 1:
            clip['problem'] = f'há {repeated[name]} clipes com este nome no arquivo'
        clips.append((clip, targets))

    if not skins and animated:
        # Sem pele (só animação ou peças articuladas): os nós animados e seus ascendentes.
        joints = set()
        for index in animated:
            while index is not None and index not in joints:
                joints.add(index)
                index = parents.get(index)
        skins = [(None, sorted(joints))]

    skeletons = []
    for skin_name, joints in skins:
        bones = [dict(name=_name(nodes, index),
                      parent=_name(nodes, parents[index]) if parents.get(index) in joints else None)
                 for index in joints]
        skeleton = dict(name=skin_name or f'Esqueleto {len(skeletons) + 1}', bones=bones)
        if all(other['bones'] != bones for other in skeletons):
            skeletons.append(skeleton)

    known = animated.union(*(joints for _, joints in skins)) if skins else animated
    occurrences = Counter(_name(nodes, index) for index in known)
    result = []
    for clip, targets in clips:
        bones = sorted(_name(nodes, index) for index in targets)
        ambiguous = sorted({name for name in bones if name and occurrences[name] > 1})
        if clip['problem'] is None and '' in bones:
            clip['problem'] = 'anima um osso sem nome'
        elif clip['problem'] is None and ambiguous:
            clip['problem'] = f'há mais de um osso chamado {", ".join(ambiguous)}'
        clip['bones'] = sorted(set(bones))
        result.append(clip)

    signature = sorted((bone['name'], bone['parent'] or '') for skeleton in skeletons for bone in skeleton['bones'])
    return dict(skeletons=skeletons, skeleton_sha=digest(json.dumps(signature).encode()), clips=result,
                warnings=warnings, copyright=str(glb.data.get('asset', {}).get('copyright') or ''))


def _clip(glb, label, animation, node_count, warnings):
    import numpy as np

    clip = dict(name='' if label == '(sem nome)' else label, start=0.0, length=0.0, problem=None)
    targets, starts, stops, methods = set(), [], [], set()
    try:
        samplers = animation['samplers']
        for channel in animation['channels']:
            node = channel['target'].get('node')
            if node is None:
                continue
            path = channel['target']['path']
            if not 0 <= node < node_count or path not in _PATHS or channel['sampler'] < 0:
                raise ValueError('canal aponta para um alvo inválido')
            sampler = samplers[channel['sampler']]
            method = sampler.get('interpolation', 'LINEAR')
            times = glb.accessor(sampler['input'])[:, 0]
            values = glb.accessor(sampler['output'])
            if not len(times) or not np.isfinite(times).all() or (np.diff(times) < 0).any():
                raise ValueError('tempos vazios, não finitos ou fora de ordem')
            keys = len(times) * (3 if method == 'CUBICSPLINE' else 1)
            fits = len(values) % keys == 0 and len(values) >= keys if path == 'weights' else len(values) == keys
            if not fits or not np.isfinite(values).all():
                raise ValueError('valores incompatíveis com os tempos ou não finitos')
            if method not in ('LINEAR', 'STEP'):
                methods.add(str(method))
            targets.add(node)
            starts.append(float(times[0]))
            stops.append(float(times[-1]))
    except _ERRORS as error:
        clip['problem'] = f'dados inválidos: {error}'
        return clip, targets
    if methods:
        warnings.append(f"O clipe '{label}' usa interpolação {', '.join(sorted(methods))}; exporte com LINEAR ou STEP.")
    if starts:
        clip['start'] = round(min(starts), 6)
        clip['length'] = round(max(stops) - min(starts), 6)
    if clip['length'] <= 0:
        clip['problem'] = 'clipe sem duração'
    return clip, targets
