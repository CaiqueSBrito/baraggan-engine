"""Amostra o movimento do elenco a partir dos .anim exportados pelo Unity.

Os clipes dos residentes são lidos dos .anim em unity/Assets/Generated. Os
clipes do Bane usam motion.bin como pose base e sobrepõem as curvas específicas
exportadas pelo Unity. As poses devolvidas estão em coordenadas nativas do GLB
(Y para cima, +Z para frente), na ordem de juntas do rig.
"""

from pathlib import Path
import math
import struct

import numpy as np


RESIDENT_CLIPS = (
    'idle', 'walk', 'Carried', 'Clean', 'Die', 'Drink', 'Eat', 'Fall', 'Fear',
    'Lie', 'Limp', 'Pain', 'Shock', 'Sit', 'Sleep', 'Stand', 'Talk', 'Turn', 'Wake',
)
BANE_CLIPS = (
    'idle', 'walk', 'run', 'quiet', 'retreat', 'left', 'right', 'raise', 'recoil',
    'pump', 'reload1', 'reload2', 'reload3', 'reload4', 'strike', 'Bane_Carry',
)
_RESIDENTS = ('Mara', 'Daren', 'Lia', 'Nilo')
_BIN_CLIPS = BANE_CLIPS[:-1]
# Para onde o corpo vai em cada andar do Bane, no plano (x, z) nativo; a esquerda dele é +X.
_BANE_GAITS = {
    'walk': (0.0, 1.0), 'run': (0.0, 1.0), 'quiet': (0.0, 1.0), 'retreat': (0.0, -1.0),
    'left': (1.0, 0.0), 'right': (-1.0, 0.0),
}
_BIN_FPS = 30
_OUTPUT_RATE = 60.0

_RUNTIME_SECTIONS = {
    'm_RotationCurves': ('rotation', 4),
    'm_PositionCurves': ('position', 3),
    'm_ScaleCurves': ('scale', 3),
}
_UNSUPPORTED_EMPTY = (
    'm_CompressedRotationCurves', 'm_EulerCurves', 'm_FloatCurves', 'm_PPtrCurves',
)
_AXIS = {'x': 0, 'y': 1, 'z': 2, 'w': 3}


class _Curve:
    __slots__ = ('times', 'values', 'in_slope', 'out_slope')

    def __init__(self, times, values, in_slope, out_slope):
        self.times = times
        self.values = values
        self.in_slope = in_slope
        self.out_slope = out_slope


class _Animation:
    __slots__ = ('start', 'stop', 'rate', 'loop', 'rotation', 'position', 'scale')

    def __init__(self, start, stop, rate, loop, rotation, position, scale):
        self.start = start
        self.stop = stop
        self.rate = rate
        self.loop = loop
        self.rotation = rotation
        self.position = position
        self.scale = scale

    @property
    def duration(self):
        return self.stop - self.start


class _BinClip:
    __slots__ = ('label', 'names', 'poses', 'duration')

    def __init__(self, label, names, poses, duration):
        self.label = label
        self.names = names
        self.poses = poses
        self.duration = duration


def _parse_number(text, where, field, allow_infinite=False):
    try:
        value = float(text)
    except ValueError:
        raise ValueError(f'{where}: {field} inválido: {text!r}') from None
    if math.isnan(value) or (not allow_infinite and not math.isfinite(value)):
        raise ValueError(f'{where}: {field} não finito')
    return value


def _parse_int(text, where, field):
    try:
        return int(text.strip())
    except ValueError:
        raise ValueError(f'{where}: {field} inválido: {text!r}') from None


def _parse_components(text, dims, where, allow_infinite=False):
    value = text.strip()
    if len(value) < 2 or value[0] != '{' or value[-1] != '}':
        raise ValueError(f'{where}: componentes inválidos: {text!r}')
    fields = value[1:-1].split(',')
    if len(fields) != dims:
        raise ValueError(f'{where}: quantidade de componentes inválida: {text!r}')
    out = np.empty(dims, dtype=np.float64)
    seen = 0
    for field in fields:
        if ':' not in field:
            raise ValueError(f'{where}: componente inválido: {text!r}')
        key, raw = field.split(':', 1)
        axis = _AXIS.get(key.strip())
        if axis is None or axis >= dims or seen & (1 << axis):
            raise ValueError(f'{where}: componente inválido: {text!r}')
        seen |= 1 << axis
        out[axis] = _parse_number(raw.strip(), where, 'componente', allow_infinite)
    if seen != (1 << dims) - 1:
        raise ValueError(f'{where}: componentes incompletos: {text!r}')
    return out


def _resolve_bone_path(text, names, parents, joint_index, where):
    path = text.strip()
    if not path:
        raise ValueError(f'{where}: caminho de osso vazio')
    parts = path.split('/')
    if any(not part for part in parts):
        raise ValueError(f'{where}: caminho de osso inválido: {path}')
    leaf = parts[-1]
    if leaf not in joint_index:
        raise ValueError(f'{where}: caminho de osso desconhecido: {path}')
    joint = joint_index[leaf]
    position = len(parts) - 2
    parent = parents[joint]
    while parent != -1:
        if position < 0 or parts[position] != names[parent]:
            raise ValueError(f'{where}: hierarquia de osso inválida: {path}')
        position -= 1
        parent = parents[parent]
    # Um prefixo opcional é o nome do ator/raiz do prefab, ex.: Mara_Rig/....
    if position > 0:
        raise ValueError(f'{where}: prefixo de hierarquia inválido: {path}')
    return joint


def _continuous_keys(values, in_slope, out_slope):
    if len(values) > 1:
        dots = np.einsum('ij,ij->i', values[1:], values[:-1])
        if np.any(dots < 0.0):
            signs = np.concatenate(([1.0], np.cumprod(np.where(dots < 0.0, -1.0, 1.0))))
            values = values * signs[:, None]
            in_slope = in_slope * signs[:, None]
            out_slope = out_slope * signs[:, None]
    return values, in_slope, out_slope


def _finish_curve(current, path_value, channel, dims, names, parents, joint_index, path):
    keys = current['keys']
    where = f'{path}:{current["line"]}'
    if not keys:
        raise ValueError(f'{where}: curva sem chaves')
    count = len(keys)
    times = np.empty(count, dtype=np.float64)
    values = np.empty((count, dims), dtype=np.float64)
    in_slope = np.empty((count, dims), dtype=np.float64)
    out_slope = np.empty((count, dims), dtype=np.float64)
    for i, key in enumerate(keys):
        if key['time'] is None or key['value'] is None or key['inSlope'] is None or key['outSlope'] is None:
            raise ValueError(f'{where}: chave incompleta')
        times[i] = key['time']
        values[i] = key['value']
        in_slope[i] = key['inSlope']
        out_slope[i] = key['outSlope']
    if count > 1 and np.any(np.diff(times) <= 0.0):
        raise ValueError(f'{where}: tempos não crescentes em {path_value}')
    if not np.all(np.isfinite(values)):
        raise ValueError(f'{where}: valor não finito em {path_value}')
    # O Unity grava tangentes infinitas nas curvas constantes. Elas não têm
    # efeito sobre a pose; normalizamos para zero para manter o Hermite finito.
    if not np.all(np.isfinite(in_slope)) or not np.all(np.isfinite(out_slope)):
        if np.any(np.isnan(in_slope)) or np.any(np.isnan(out_slope)):
            raise ValueError(f'{where}: tangente não finita em {path_value}')
        if not np.allclose(values, values[0], rtol=0.0, atol=1e-6):
            raise ValueError(f'{where}: tangente não finita em curva não constante: {path_value}')
        in_slope = np.where(np.isfinite(in_slope), in_slope, 0.0)
        out_slope = np.where(np.isfinite(out_slope), out_slope, 0.0)
    if channel == 'scale':
        if not np.allclose(values, 1.0, rtol=0.0, atol=1e-4):
            raise ValueError(f'{where}: curva de escala não unitária em {path_value}')
    if channel == 'rotation':
        if np.any(np.linalg.norm(values, axis=1) < 1e-8):
            raise ValueError(f'{where}: quaternion nulo em {path_value}')
        values, in_slope, out_slope = _continuous_keys(values, in_slope, out_slope)
    joint = _resolve_bone_path(path_value, names, parents, joint_index, where)
    store = current['store']
    if joint in store:
        raise ValueError(f'{where}: curva duplicada para {path_value}')
    store[joint] = _Curve(times, values, in_slope, out_slope)


def _parse_animation(path, names, parents, joint_index):
    path = Path(path)
    channels = {'rotation': {}, 'position': {}, 'scale': {}}
    meta = {'rate': None, 'start': None, 'stop': None, 'loop': None}
    section = None
    dims = 0
    current = None
    key = None
    in_settings = False

    with path.open('r', encoding='utf-8') as handle:
        for lineno, raw in enumerate(handle, 1):
            line = raw.rstrip('\r\n')
            if not line.strip():
                continue
            where = f'{path}:{lineno}'

            # Chaves de primeiro nível do YAML têm exatamente dois espaços.
            if line.startswith('  ') and not line.startswith('   '):
                if current is not None:
                    raise ValueError(f'{where}: curva sem path')
                body = line[2:]
                if body.startswith('- '):
                    if section is None:
                        raise ValueError(f'{where}: item de lista fora de seção de curvas')
                    item = body[2:].strip()
                    if not item or ':' not in item:
                        raise ValueError(f'{where}: item de curva inválido')
                    field, value = item.split(':', 1)
                    if field.strip() != 'curve' or value.strip() != '':
                        raise ValueError(f'{where}: item de curva inesperado: {item}')
                    current = {'line': lineno, 'keys': [], 'store': channels[section]}
                    key = None
                    continue
                if ':' not in body:
                    raise ValueError(f'{where}: chave YAML inválida')
                field, rest = body.split(':', 1)
                value = rest.strip()
                if field == 'm_EditorCurves':
                    section = None
                    current = None
                    key = None
                    in_settings = False
                    break
                if field in _RUNTIME_SECTIONS:
                    if value == '[]':
                        section = None
                        in_settings = False
                        continue
                    if value != '':
                        raise ValueError(f'{where}: seção {field} com valor inesperado')
                    section, dims = _RUNTIME_SECTIONS[field]
                    current = None
                    key = None
                    in_settings = False
                    continue
                if field in _UNSUPPORTED_EMPTY:
                    if value != '[]':
                        raise ValueError(f'{path}: canal não suportado contém dados: {field}')
                    section = None
                    in_settings = False
                    continue
                if field.endswith('Curves'):
                    raise ValueError(f'{path}: canal de animação não suportado: {field}')
                if field == 'm_AnimationClipSettings':
                    if value != '':
                        raise ValueError(f'{where}: configurações de clipe inválidas')
                    section = None
                    in_settings = True
                    continue
                if field == 'm_SampleRate':
                    if meta['rate'] is not None:
                        raise ValueError(f'{where}: m_SampleRate duplicado')
                    meta['rate'] = _parse_number(value, where, 'm_SampleRate')
                    section = None
                    in_settings = False
                    continue
                section = None
                in_settings = False
                continue

            stripped = line.strip()
            if section is not None:
                if line.startswith('    path:'):
                    if current is None or key is None:
                        raise ValueError(f'{where}: path sem curva ou sem chave')
                    path_value = line[len('    path:'):].strip()
                    _finish_curve(current, path_value, section, dims, names, parents, joint_index, path)
                    current = None
                    key = None
                    continue
                if line.startswith('      - '):
                    if current is None:
                        raise ValueError(f'{where}: chave fora de curva')
                    key = {
                        'time': None, 'value': None, 'inSlope': None, 'outSlope': None,
                        'tangentMode': None, 'weightedMode': 0,
                    }
                    current['keys'].append(key)
                    item = line[8:].strip()
                    if item:
                        if ':' not in item:
                            raise ValueError(f'{where}: chave de curva inválida')
                        field, value = item.split(':', 1)
                        if field.strip() != 'serializedVersion':
                            raise ValueError(f'{where}: campo de chave inesperado: {field.strip()}')
                        _parse_int(value, where, 'serializedVersion')
                    continue
                if key is None:
                    if stripped.startswith(('m_Curve:', 'm_PreInfinity:', 'm_PostInfinity:',
                                            'm_RotationOrder:', 'serializedVersion:')):
                        continue
                    raise ValueError(f'{where}: conteúdo inesperado na curva: {stripped[:48]}')
                if stripped.startswith('time:'):
                    if key['time'] is not None:
                        raise ValueError(f'{where}: time duplicado')
                    key['time'] = _parse_number(stripped[5:], where, 'time')
                elif stripped.startswith('value:'):
                    if key['value'] is not None:
                        raise ValueError(f'{where}: value duplicado')
                    key['value'] = _parse_components(stripped[6:], dims, where)
                elif stripped.startswith('inSlope:'):
                    if key['inSlope'] is not None:
                        raise ValueError(f'{where}: inSlope duplicado')
                    key['inSlope'] = _parse_components(stripped[8:], dims, where, allow_infinite=True)
                elif stripped.startswith('outSlope:'):
                    if key['outSlope'] is not None:
                        raise ValueError(f'{where}: outSlope duplicado')
                    key['outSlope'] = _parse_components(stripped[9:], dims, where, allow_infinite=True)
                elif stripped.startswith('tangentMode:'):
                    key['tangentMode'] = _parse_int(stripped[len('tangentMode:'):], where, 'tangentMode')
                elif stripped.startswith('weightedMode:'):
                    weighted = _parse_int(stripped[len('weightedMode:'):], where, 'weightedMode')
                    if weighted != 0:
                        raise ValueError(f'{where}: tangentes ponderadas não suportadas')
                    key['weightedMode'] = weighted
                elif stripped.startswith(('inWeight:', 'outWeight:', 'm_Curve:', 'm_PreInfinity:',
                                          'm_PostInfinity:', 'm_RotationOrder:', 'serializedVersion:')):
                    continue
                else:
                    raise ValueError(f'{where}: campo inesperado na chave: {stripped[:48]}')
                continue

            if in_settings:
                if stripped.startswith('m_StartTime:'):
                    if meta['start'] is not None:
                        raise ValueError(f'{where}: m_StartTime duplicado')
                    meta['start'] = _parse_number(stripped[len('m_StartTime:'):], where, 'm_StartTime')
                elif stripped.startswith('m_StopTime:'):
                    if meta['stop'] is not None:
                        raise ValueError(f'{where}: m_StopTime duplicado')
                    meta['stop'] = _parse_number(stripped[len('m_StopTime:'):], where, 'm_StopTime')
                elif stripped.startswith('m_LoopTime:'):
                    if meta['loop'] is not None:
                        raise ValueError(f'{where}: m_LoopTime duplicado')
                    loop = _parse_int(stripped[len('m_LoopTime:'):], where, 'm_LoopTime')
                    if loop not in (0, 1):
                        raise ValueError(f'{where}: m_LoopTime inválido')
                    meta['loop'] = bool(loop)

    if current is not None:
        raise ValueError(f'{path}: curva sem path no fim do arquivo')
    if meta['rate'] is None or meta['start'] is None or meta['stop'] is None or meta['loop'] is None:
        raise ValueError(f'{path}: metadados de animação incompletos')
    if meta['rate'] <= 0.0:
        raise ValueError(f'{path}: m_SampleRate inválido')
    start, stop = meta['start'], meta['stop']
    if stop <= start:
        raise ValueError(f'{path}: duração de animação inválida')
    duration = stop - start
    tolerance = 1e-4 * max(1.0, duration)
    for store in channels.values():
        for curve in store.values():
            if np.any(curve.times < start - tolerance) or np.any(curve.times > stop + tolerance):
                raise ValueError(f'{path}: chave fora da duração do clipe')
    return _Animation(start, stop, meta['rate'], meta['loop'],
                      channels['rotation'], channels['position'], channels['scale'])


def _sample_curve(curve, times):
    t = curve.times
    v = curve.values
    in_slope = curve.in_slope
    out_slope = curve.out_slope
    count = len(t)
    if count == 1:
        return np.broadcast_to(v[0], (len(times), v.shape[1])).copy()
    index = np.searchsorted(t, times, side='right') - 1
    np.clip(index, 0, count - 2, out=index)
    t0 = t[index]
    h = t[index + 1] - t0
    delta = np.clip(times - t0, 0.0, h)
    u = delta / h
    u2 = u * u
    u3 = u2 * u
    h00 = 2.0 * u3 - 3.0 * u2 + 1.0
    h10 = u3 - 2.0 * u2 + u
    h01 = -2.0 * u3 + 3.0 * u2
    h11 = u3 - u2
    return (h00[:, None] * v[index] +
            h10[:, None] * (h[:, None] * out_slope[index]) +
            h01[:, None] * v[index + 1] +
            h11[:, None] * (h[:, None] * in_slope[index + 1]))


def _prepare_rig(joint_names, parents, rest):
    names = [str(name) for name in joint_names]
    n = len(names)
    if n < 1 or n > 255:
        raise ValueError('rig com quantidade de juntas inválida')
    if len(set(names)) != n:
        raise ValueError('nomes de juntas duplicados')
    joint_index = {name: i for i, name in enumerate(names)}

    try:
        raw_parents = np.asarray(parents)
    except (TypeError, ValueError):
        raise ValueError('parents inválido') from None
    if raw_parents.shape != (n,):
        raise ValueError('parents com tamanho incompatível com joint_names')
    if raw_parents.dtype.kind not in 'iu':
        try:
            converted = raw_parents.astype(np.int64)
        except (TypeError, ValueError):
            raise ValueError('parents inválido') from None
        try:
            if not np.all(raw_parents == converted):
                raise ValueError('parents inválido')
        except TypeError:
            raise ValueError('parents inválido') from None
        raw_parents = converted
    parent_list = [int(p) for p in raw_parents]
    for j, p in enumerate(parent_list):
        if p != -1 and (p < 0 or p >= n):
            raise ValueError(f'parent inválido para a junta {j}')
        if p == j:
            raise ValueError(f'junta {j} é pai de si mesma')
    state = [0] * n
    for start in range(n):
        p = start
        trail = []
        while p != -1 and state[p] == 0:
            state[p] = 1
            trail.append(p)
            p = parent_list[p]
        if p != -1 and state[p] == 1:
            raise ValueError('ciclo na hierarquia de juntas')
        for item in trail:
            state[item] = 2

    try:
        rest_array = np.asarray(rest, dtype=np.float64)
    except (TypeError, ValueError):
        raise ValueError('rest inválido') from None
    if rest_array.shape != (n, 7):
        raise ValueError('rest com formato incompatível')
    if not np.all(np.isfinite(rest_array)):
        raise ValueError('rest não finito')
    norms = np.linalg.norm(rest_array[:, 3:7], axis=1)
    if np.any(norms < 1e-8):
        raise ValueError('quaternion rest nulo')
    rest_array = rest_array.copy()
    rest_array[:, 3:7] /= norms[:, None]
    return names, parent_list, rest_array, joint_index


def _require_bane_pump(parents, joint_index):
    if 'PumpSlide' not in joint_index:
        raise ValueError('rig Bane sem a junta PumpSlide')
    if 'Gun' not in joint_index:
        raise ValueError('rig Bane sem a junta Gun')
    if parents[joint_index['PumpSlide']] != joint_index['Gun']:
        raise ValueError('PumpSlide deve ser filho de Gun')


def _load_motion_bin(motion_bin):
    path = Path(motion_bin)
    clips = {}
    with path.open('rb') as handle:
        header = handle.read(4)
        if len(header) != 4:
            raise ValueError(f'{path}: cabeçalho truncado')
        fps = struct.unpack('<I', header)[0]
        if fps != _BIN_FPS:
            raise ValueError(f'{path}: taxa de quadros inesperada: {fps}')
        while True:
            marker = handle.read(4)
            if not marker:
                break
            if len(marker) != 4:
                raise ValueError(f'{path}: rótulo truncado')
            length = struct.unpack('<I', marker)[0]
            if length == 0 or length > 256:
                raise ValueError(f'{path}: rótulo de clipe inválido')
            raw_label = handle.read(length)
            if len(raw_label) != length:
                raise ValueError(f'{path}: rótulo de clipe truncado')
            try:
                label = raw_label.decode('utf-8')
            except UnicodeDecodeError:
                raise ValueError(f'{path}: rótulo de clipe inválido') from None
            if label in clips:
                raise ValueError(f'{path}: clipe duplicado: {label}')
            counts = handle.read(8)
            if len(counts) != 8:
                raise ValueError(f'{path}: contagens truncadas em {label}')
            frames, joints = struct.unpack('<II', counts)
            if frames < 2 or frames > 100000 or joints < 1 or joints > 255:
                raise ValueError(f'{path}: contagens inválidas em {label}')
            names = []
            for _ in range(joints):
                size_bytes = handle.read(4)
                if len(size_bytes) != 4:
                    raise ValueError(f'{path}: nome de junta truncado em {label}')
                size = struct.unpack('<I', size_bytes)[0]
                if size == 0 or size > 1024:
                    raise ValueError(f'{path}: nome de junta inválido em {label}')
                raw_name = handle.read(size)
                if len(raw_name) != size:
                    raise ValueError(f'{path}: nome de junta truncado em {label}')
                try:
                    name = raw_name.decode('utf-8')
                except UnicodeDecodeError:
                    raise ValueError(f'{path}: nome de junta inválido em {label}') from None
                if name in names:
                    raise ValueError(f'{path}: junta duplicada em {label}: {name}')
                names.append(name)
            count = frames * joints * 7
            payload = handle.read(count * 4)
            if len(payload) != count * 4:
                raise ValueError(f'{path}: quadros truncados em {label}')
            array = np.frombuffer(payload, dtype='<f4', count=count).reshape(frames, joints, 7).astype(np.float64)
            if not np.all(np.isfinite(array)):
                raise ValueError(f'{path}: valor não finito em {label}')
            norms = np.linalg.norm(array[:, :, 3:7], axis=2)
            if np.any(norms < 1e-8) or np.any(np.abs(norms - 1.0) > 1e-2):
                raise ValueError(f'{path}: quaternion inválido em {label}')
            # O exportador Godot->Unity espelha X na origem e o quat (x,-y,-z,w).
            array[:, :, 0] *= -1.0
            array[:, :, 4] *= -1.0
            array[:, :, 5] *= -1.0
            quats = array[:, :, 3:7]
            quats /= norms[:, :, None]
            dots = np.sum(quats[1:] * quats[:-1], axis=2)
            if np.any(dots < 0.0):
                toggles = np.where(dots < 0.0, -1.0, 1.0)
                signs = np.concatenate((np.ones((1, joints)), np.cumprod(toggles, axis=0)), axis=0)
                quats *= signs[:, :, None]
            duration = (frames - 1) / float(fps)
            clips[label] = _BinClip(label, names, array, duration)

    expected = set(_BIN_CLIPS)
    missing = sorted(expected - set(clips))
    extra = sorted(set(clips) - expected)
    if missing:
        raise ValueError(f'{path}: clipes ausentes no motion.bin: {missing}')
    if extra:
        raise ValueError(f'{path}: clipes inesperados no motion.bin: {extra}')
    return fps, clips


def _bin_baseline(bin_clip, relative_times, duration, joint_index, where):
    limit = max(1e-4, 1e-4 * duration)
    if abs(bin_clip.duration - duration) > limit:
        raise ValueError(f'{where}: duração do bin diverge do .anim')
    poses = bin_clip.poses
    frames, joints, _ = poses.shape
    times = np.linspace(0.0, bin_clip.duration, frames)
    x = np.clip(relative_times, 0.0, bin_clip.duration)
    index = np.searchsorted(times, x, side='right') - 1
    np.clip(index, 0, frames - 2, out=index)
    t0 = times[index]
    h = times[index + 1] - t0
    alpha = ((x - t0) / h)[:, None, None]

    perm = []
    for name in bin_clip.names:
        if name not in joint_index:
            raise ValueError(f'{where}: junta do bin ausente no rig: {name}')
        perm.append(joint_index[name])
    perm = np.asarray(perm, dtype=np.int64)

    p0 = poses[index, :, :3]
    p1 = poses[index + 1, :, :3]
    positions = p0 + (p1 - p0) * alpha
    q0 = poses[index, :, 3:7]
    q1 = poses[index + 1, :, 3:7]
    dots = np.sum(q0 * q1, axis=2, keepdims=True)
    q1 = np.where(dots < 0.0, -q1, q1)
    quats = q0 + (q1 - q0) * alpha
    norms = np.linalg.norm(quats, axis=2, keepdims=True)
    if np.any(norms < 1e-8):
        raise ValueError(f'{where}: quaternion nulo no baseline do bin')
    quats /= norms
    return perm, positions, quats


def _base_frames(rest, count):
    return np.broadcast_to(rest, (count, rest.shape[0], 7)).copy()


def _apply_animation(frames, animation, timeline, where):
    for joint, curve in animation.position.items():
        values = _sample_curve(curve, timeline)
        values[:, 0] *= -1.0
        frames[:, joint, :3] = values
    for joint, curve in animation.rotation.items():
        values = _sample_curve(curve, timeline)
        values[:, 1] *= -1.0
        values[:, 2] *= -1.0
        frames[:, joint, 3:7] = values
    for curve in animation.scale.values():
        values = _sample_curve(curve, timeline)
        if not np.all(np.isfinite(values)) or not np.allclose(values, 1.0, rtol=0.0, atol=1e-4):
            raise ValueError(f'{where}: curva de escala não unitária')


def _quat_product(a, b):
    """Produto de quaternions (x, y, z, w)."""
    v, w = a[..., :3], a[..., 3:]
    u, t = b[..., :3], b[..., 3:]
    return np.concatenate((w * u + t * v + np.cross(v, u), w * t - np.sum(v * u, axis=-1, keepdims=True)), axis=-1)


def _undo_half_turns(frames, parents, limit=math.radians(60.0)):
    """Desfaz a meia-volta que a exportação dá a um osso em torno do próprio eixo.

    O antebraço vira 180 graus de um quadro para o outro e a mão desconta o giro: a
    pose é a mesma, mas os quadros interpolados no meio da virada ficam sem sentido.
    """
    def angle(a, b):
        return 2.0 * np.arccos(np.clip(np.abs(np.sum(a * b, axis=-1)), 0.0, 1.0))
    quats = frames[:, :, 3:7]
    for j in np.flatnonzero((angle(quats[1:], quats[:-1]) > limit).any(axis=0)):
        children = [k for k, parent in enumerate(parents) if parent == j]
        if not children:
            continue
        reach = max((frames[0, k, :3] for k in children), key=np.linalg.norm)
        axis = reach / np.linalg.norm(reach)
        half = np.append(axis, 0.0)
        turned = _quat_product(quats[:, j], np.broadcast_to(half, quats[:, j].shape))
        moved = [j, *children]
        last = 0
        for f in range(1, len(frames)):
            good = quats[last, j]
            if angle(quats[f, j], good) > limit:
                if angle(turned[f], good) > limit:
                    continue  # No meio da virada; refeito quando ela terminar.
                quats[f, j] = turned[f]
                for k in children:
                    quats[f, k] = _quat_product(half, quats[f, k])
                    frames[f, k, :3] = 2.0 * axis * np.dot(axis, frames[f, k, :3]) - frames[f, k, :3]
            for g in range(last + 1, f):
                t = (g - last) / (f - last)
                a, b = frames[last, moved], frames[f, moved].copy()
                b[:, 3:7] *= np.where(np.sum(a[:, 3:7] * b[:, 3:7], axis=1) < 0.0, -1.0, 1.0)[:, None]
                frames[g, moved] = a + (b - a) * t
                quats[g, moved] /= np.linalg.norm(quats[g, moved], axis=1, keepdims=True)
            last = f


def _drop_stray_head(frames, head=4):
    """Troca pela primeira pose do gesto a pose alheia que alguns clipes trazem no começo.

    A junta salta nos primeiros quadros e em seguida fica parada; um gesto rápido continua.
    """
    def angle(a, b):
        return 2.0 * np.arccos(np.clip(np.abs(np.sum(a * b, axis=-1)), 0.0, 1.0))
    if len(frames) < 2 * head + 1:
        return
    quats = frames[:, :, 3:7]
    still = angle(quats[head + 1:2 * head + 1], quats[head:2 * head]).max(axis=0) < math.radians(2.0)
    stray = still & (angle(quats[0], quats[head]) > math.radians(30.0))
    frames[:head, stray] = frames[head, stray]


def _finish_frames(frames, parents, where):
    if not np.all(np.isfinite(frames)):
        raise ValueError(f'{where}: quadro não finito')
    joints = frames.shape[1]
    quats = frames[:, :, 3:7]
    norms = np.linalg.norm(quats, axis=2)
    if np.any(norms < 1e-8):
        raise ValueError(f'{where}: quaternion nulo')
    quats /= norms[:, :, None]
    _drop_stray_head(frames)
    _undo_half_turns(frames, parents)
    if len(frames) > 1:
        dots = np.sum(quats[1:] * quats[:-1], axis=2)
        toggles = np.where(dots < 0.0, -1.0, 1.0)
        signs = np.concatenate((np.ones((1, joints)), np.cumprod(toggles, axis=0)), axis=0)
        quats *= signs[:, :, None]
    frames[:, :, 3:7] = quats
    return np.ascontiguousarray(frames, dtype='<f4')


def _smoothstep(low, high, values):
    t = np.clip((values - low) / (high - low), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def _parent_order(parents):
    n = len(parents)
    order = []
    done = [False] * n
    while len(order) < n:
        progressed = False
        for j in range(n):
            if not done[j] and (parents[j] == -1 or done[parents[j]]):
                order.append(j)
                done[j] = True
                progressed = True
        if not progressed:
            raise ValueError('ciclo na hierarquia de juntas')
    return order


def _world_matrices(frames, parents):
    count, joints, _ = frames.shape
    data = frames.astype(np.float64, copy=False)
    q = data[:, :, 3:7]
    x, y, z, w = q[:, :, 0], q[:, :, 1], q[:, :, 2], q[:, :, 3]
    local = np.zeros((count, joints, 4, 4), dtype=np.float64)
    local[:, :, 0, 0] = 1.0 - 2.0 * (y * y + z * z)
    local[:, :, 0, 1] = 2.0 * (x * y - z * w)
    local[:, :, 0, 2] = 2.0 * (x * z + y * w)
    local[:, :, 1, 0] = 2.0 * (x * y + z * w)
    local[:, :, 1, 1] = 1.0 - 2.0 * (x * x + z * z)
    local[:, :, 1, 2] = 2.0 * (y * z - x * w)
    local[:, :, 2, 0] = 2.0 * (x * z - y * w)
    local[:, :, 2, 1] = 2.0 * (y * z + x * w)
    local[:, :, 2, 2] = 1.0 - 2.0 * (x * x + y * y)
    local[:, :, :3, 3] = data[:, :, :3]
    local[:, :, 3, 3] = 1.0
    world = np.empty_like(local)
    for j in _parent_order(parents):
        parent = parents[j]
        if parent == -1:
            world[:, j] = local[:, j]
        else:
            world[:, j] = world[:, parent] @ local[:, j]
    return world


def _matrix_quats(matrices):
    """Quaternions (x, y, z, w) de rotações 3x3, pelo maior componente de cada uma."""
    m = matrices
    trace = m[..., 0, 0] + m[..., 1, 1] + m[..., 2, 2]
    squares = np.stack((1 + 2 * m[..., 0, 0] - trace, 1 + 2 * m[..., 1, 1] - trace,
                        1 + 2 * m[..., 2, 2] - trace, 1 + trace), axis=-1)
    xy, xz, yz = m[..., 0, 1] + m[..., 1, 0], m[..., 0, 2] + m[..., 2, 0], m[..., 1, 2] + m[..., 2, 1]
    xw, yw, zw = m[..., 2, 1] - m[..., 1, 2], m[..., 0, 2] - m[..., 2, 0], m[..., 1, 0] - m[..., 0, 1]
    rows = np.stack((np.stack((squares[..., 0], xy, xz, xw), axis=-1),
                     np.stack((xy, squares[..., 1], yz, yw), axis=-1),
                     np.stack((xz, yz, squares[..., 2], zw), axis=-1),
                     np.stack((xw, yw, zw, squares[..., 3]), axis=-1)), axis=-2)
    best = np.argmax(squares, axis=-1)[..., None, None]
    quats = np.take_along_axis(rows, best, axis=-2)[..., 0, :]
    return quats / np.linalg.norm(quats, axis=-1, keepdims=True)


def _mirror_legs(frames, source, parents, names, rest):
    """Refaz as pernas de um passo lateral pelo espelho do outro, meio ciclo adiante."""
    side = {'L': 'R', 'R': 'L'}
    legs = [j for j, name in enumerate(names) if name[:-1] in ('Thigh', 'Shin', 'Foot', 'Toe') and name[-1] in side]
    mate = {j: names.index(names[j][:-1] + side[names[j][-1]]) for j in legs}
    count = len(frames) - 1
    other = _world_matrices(source, parents)[(np.arange(count + 1) + count // 2) % count]
    bind = _world_matrices(np.asarray(rest)[None], parents)[0]
    flip = np.diag((-1.0, 1.0, 1.0))
    world = _world_matrices(frames, parents)[:, :, :3, :3]
    for j in _parent_order(parents):
        if j not in mate:
            continue
        delta = other[:, mate[j], :3, :3] @ bind[mate[j], :3, :3].T
        world[:, j] = flip @ delta @ flip @ bind[j, :3, :3]
        frames[:, j, 3:7] = _matrix_quats(np.swapaxes(world[:, parents[j]], 1, 2) @ world[:, j])
    return frames


def _level_stance(frames, parents, legs, contact, ankle):
    """Devolve ao quadril a inclinação perdida na exportação.

    Num andar plano o pé de apoio corre na horizontal. Se ele desce uma rampa em
    relação ao quadril, o corpo todo está girado por esse ângulo.
    """
    root = parents.index(-1)
    feet = _world_matrices(frames, parents)[..., :3, 3][:, [leg[2] for leg in legs]]
    step = np.diff(feet, axis=0)
    weight = contact[:-1]
    angle = math.atan2(np.sum(-step[:, :, 1] * weight), np.sum(-step[:, :, 2] * weight))
    turn = np.array(((1.0, 0.0, 0.0), (0.0, math.cos(angle), -math.sin(angle)),
                     (0.0, math.sin(angle), math.cos(angle))))
    world = _world_matrices(frames, parents)[:, root, :3, :3]
    frames[:, root, 3:7] = _matrix_quats(turn @ world)
    feet = _world_matrices(frames, parents)[:, [leg[2] for leg in legs], 1, 3]
    frames[:, root, 1] += ankle - np.sum(feet * contact) / np.sum(contact)
    return frames


def _contact_and_stride(frames, parents, legs, duration, where, forward=(0.0, 1.0)):
    try:
        leg_array = np.asarray(legs)
    except (TypeError, ValueError):
        raise ValueError(f'{where}: pernas inválidas') from None
    if leg_array.shape != (2, 3):
        raise ValueError(f'{where}: pernas devem ter formato 2x3')
    try:
        leg_index = leg_array.astype(np.int64)
    except (TypeError, ValueError):
        raise ValueError(f'{where}: pernas inválidas') from None
    if not np.all(leg_array == leg_index):
        raise ValueError(f'{where}: pernas inválidas')
    joints = frames.shape[1]
    if np.any(leg_index < 0) or np.any(leg_index >= joints):
        raise ValueError(f'{where}: junta de perna fora do rig')
    world = _world_matrices(frames, parents)
    contact = np.empty((len(frames), 2), dtype='<f4')
    travel = 0.0
    support = 0.0
    for side in range(2):
        foot = int(leg_index[side, 2])
        z = world[:-1, foot, 0, 3] * forward[0] + world[:-1, foot, 2, 3] * forward[1]
        if len(z) < 2:
            raise ValueError(f'{where}: clipe curto para contato')
        backward = (np.roll(z, 1) - np.roll(z, -1)) * (len(z) / (2.0 * duration))
        weight = _smoothstep(-0.04, 0.19, backward)
        contact[:-1, side] = weight
        travel += float(np.dot(np.maximum(backward, 0.0), weight))
        support += float(np.sum(weight))
        contact[-1, side] = contact[0, side]
    if not support > 1e-6:
        raise ValueError(f'{where}: passada sem apoio')
    stride = duration * travel / support
    if not (0.1 < stride < 4.0):
        raise ValueError(f'{where}: passada fora da faixa: {stride}')
    return float(stride), _ease_contact(contact)


def _ease_contact(contact, share=0.12):
    """Prepara a pisada e solta o pé aos poucos, sem encurtar o tempo de apoio."""
    cycle = contact[:-1]
    reach = max(1, round(len(cycle) * share))
    eased = cycle.copy()
    for offset in range(1, reach):
        weight = _smoothstep(0.0, 1.0, 1.0 - offset / reach)
        for side in (offset, -offset):
            eased = np.maximum(eased, np.roll(cycle, side, axis=0) * weight)
    return np.concatenate((eased, eased[:1])).astype('<f4')


def clips(name, generated_dir, motion_bin, joint_names, parents, rest, legs):
    """Amostra os clipes de um residente ou do Bane em coordenadas nativas."""
    if name not in _RESIDENTS and name != 'Bane':
        raise ValueError(f'ator desconhecido: {name}')
    directory = Path(generated_dir)
    names, parent_list, rest_array, joint_index = _prepare_rig(joint_names, parents, rest)
    n = len(names)
    result = []

    if name == 'Bane':
        _require_bane_pump(parent_list, joint_index)
        _, bin_clips = _load_motion_bin(motion_bin)
        for clip_name in BANE_CLIPS:
            filename = 'Bane_Carry.anim' if clip_name == 'Bane_Carry' else f'{clip_name}.anim'
            # Os clipes base do Bane são gravados sem prefixo; Carry usa Bane_Carry.anim.
            anim_path = directory / filename
            animation = _parse_animation(anim_path, names, parent_list, joint_index)
            duration = animation.duration
            rate = max(_OUTPUT_RATE, animation.rate)
            count = max(2, int(round(duration * rate)) + 1)
            timeline = np.linspace(animation.start, animation.stop, count)
            frames = _base_frames(rest_array, count)
            if clip_name in _BIN_CLIPS:
                perm, positions, quats = _bin_baseline(
                    bin_clips[clip_name], timeline - animation.start, duration, joint_index, str(anim_path))
                frames[:, perm, :3] = positions
                frames[:, perm, 3:7] = quats
            _apply_animation(frames, animation, timeline, str(anim_path))
            stride, contact = 0.0, None
            if forward := _BANE_GAITS.get(clip_name):
                if clip_name == 'right':
                    frames = _mirror_legs(frames, result[BANE_CLIPS.index('left')][2], parent_list, names, rest_array)
                if clip_name == 'quiet':
                    _, contact = _contact_and_stride(frames, parent_list, legs, duration, str(anim_path))
                    idle = _world_matrices(result[0][2], parent_list)[:, [leg[2] for leg in legs], 1, 3]
                    frames = _level_stance(frames, parent_list, legs, contact, float(idle.mean()))
                stride, contact = _contact_and_stride(
                    frames, parent_list, legs, duration, str(anim_path), forward)
            frames = _finish_frames(frames, parent_list, str(anim_path))
            result.append((float(duration), stride, frames, contact, bool(animation.loop)))
        return result

    for clip_name in RESIDENT_CLIPS:
        anim_path = directory / f'{name}_{clip_name}.anim'
        animation = _parse_animation(anim_path, names, parent_list, joint_index)
        duration = animation.duration
        rate = max(_OUTPUT_RATE, animation.rate)
        count = max(2, int(round(duration * rate)) + 1)
        timeline = np.linspace(animation.start, animation.stop, count)
        frames = _base_frames(rest_array, count)
        _apply_animation(frames, animation, timeline, str(anim_path))
        frames = _finish_frames(frames, parent_list, str(anim_path))
        stride = 0.0
        contact = None
        if clip_name == 'walk':
            stride, contact = _contact_and_stride(frames, parent_list, legs, duration, str(anim_path))
        result.append((float(duration), float(stride), frames, contact, bool(animation.loop)))
    return result
