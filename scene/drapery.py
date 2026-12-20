import math

import numpy as np
from PIL import Image, ImageDraw

from architecture import panes


# Coordenadas locais: largura, altura absoluta e afastamento para dentro da sala.
_ROD_Y, _ROD_Z = 2.66, .151
_GATHER = (2.621 - 1.645) / 1.384
_SUPPORTS = np.linspace(.035, .965, 6)
_SILHOUETTE_V = (2.621 - np.array((2.621, 2.30, 1.90, 1.645, 1.43, 1.237))) / 1.384
_SILHOUETTE_X = np.array(((.700, 1.265), (.715, 1.235), (.845, 1.175),
                          (.995, 1.155), (.915, 1.190), (.795, 1.245)))
_COLUMNS, _ROWS = 76, 54


def _unit(vectors):
    return vectors / np.linalg.norm(vectors, axis=-1, keepdims=True)


def _faces(rows, columns, flip=False):
    start = (np.arange(rows - 1, dtype=np.uint32)[:, None] * columns
             + np.arange(columns - 1, dtype=np.uint32)).ravel()
    faces = np.column_stack((start, start + 1, start + columns + 1,
                             start, start + columns + 1, start + columns)).reshape(-1, 3)
    return faces[:, ::-1] if flip else faces


def _emit(make_mesh, window, layer, points, normal, uv, ao, faces):
    x, z, turn = window
    world = points.reshape(-1, 3).copy()
    normal = normal.reshape(-1, 3)
    if turn:
        world = world[:, (2, 1, 0)]
        world[:, 2] *= -1
        normal = normal[:, (2, 1, 0)]
        normal[:, 2] *= -1
    world[:, 0] += x
    world[:, 2] += z
    return make_mesh(world, normal, uv.reshape(-1, 2), layer, ao, faces)


def _sweep(path, radius, reference, segments, *, closed=False, cloth=False):
    # A seção acompanha a tangente; a emenda UV repete vértices, não triângulos.
    if closed:
        tangent = _unit(np.roll(path, -1, axis=0) - np.roll(path, 1, axis=0))
        path = np.concatenate((path, path[:1]))
        tangent = np.concatenate((tangent, tangent[:1]))
    else:
        tangent = _unit(np.gradient(path, axis=0))
    across = _unit(np.cross(tangent, reference))
    along = np.cross(across, tangent)
    angle = np.linspace(0, math.tau, segments + 1)
    cosine, sine = np.cos(angle), np.sin(angle)
    cosine[-1], sine[-1] = 1, 0
    normal = along[:, None, :] * cosine[None, :, None] + across[:, None, :] * sine[None, :, None]
    points = path[:, None, :] + np.asarray(radius)[..., None, None] * normal
    u, v = np.meshgrid(np.linspace(0, 1, segments + 1), np.linspace(0, 1, len(path)))
    uv = np.stack((u, v), axis=-1)
    if cloth:
        uv *= (.016, .88)
        uv += (.006, .06)
    return points, normal, uv, _faces(*u.shape)


def _turned(profile, axis, origin, segments=16, *, caps=(False, False)):
    # Disco/varão torneado com anéis de raios não nulos e tampas em leque.
    axial, radius = np.asarray(profile).T
    center = np.asarray(origin) + axial[:, None] * axis
    basis = np.array((0., 1., 0.))
    angle = np.linspace(0, math.tau, segments + 1)
    radial = np.cos(angle)[:, None] * basis + np.sin(angle)[:, None] * np.cross(axis, basis)
    radial[-1] = radial[0]
    points = center[:, None, :] + radius[:, None, None] * radial
    normal = _unit(np.gradient(axial)[:, None, None] * radial
                   - np.gradient(radius)[:, None, None] * axis)
    u, v = np.meshgrid(np.linspace(0, 1, segments + 1), axial)
    uv = np.stack((v, u * (math.tau * radius[:, None])), axis=-1).reshape(-1, 2)
    faces = [_faces(*u.shape)]
    points = [points.reshape(-1, 3)]
    normal = [normal.reshape(-1, 3)]
    uv = [uv]
    for row, cap in zip((0, len(axial) - 1), caps):
        if not cap:
            continue
        first = sum(map(len, points))
        rim = center[row] + radius[row] * radial[:-1]
        points.append(np.vstack((center[row], rim)))
        normal.append(np.broadcast_to(-axis if row == 0 else axis, (segments + 1, 3)))
        uv.append(np.vstack((np.zeros(2), radius[row] * np.column_stack((np.cos(angle[:-1]), np.sin(angle[:-1]))))))
        spokes = np.arange(segments, dtype=np.uint32)
        fan = first + np.column_stack((np.zeros_like(spokes), 1 + spokes, 1 + (spokes + 1) % segments))
        faces.append(fan[:, ::-1] if row == 0 else fan)
    return np.concatenate(points), np.concatenate(normal), np.concatenate(uv), np.concatenate(faces)


def _ease(t):
    return t * t * (3 - 2 * t)


def _silhouette(v):
    # Hermite monotônica em cada trecho: as bordas não ultrapassam os controles.
    steps = np.diff(_SILHOUETTE_V)
    slopes = np.diff(_SILHOUETTE_X, axis=0) / steps[:, None]
    a, b = slopes[:-1], slopes[1:]
    same_sign = a * b > 0
    mid = np.divide(2 * a * b, a + b, out=np.zeros_like(a), where=same_sign)
    tangent = np.vstack((slopes[0], mid, slopes[-1]))
    i = np.clip(np.searchsorted(_SILHOUETTE_V, v, side='right') - 1, 0, len(steps) - 1)
    t = ((v - _SILHOUETTE_V[i]) / steps[i])[..., None]
    m = _ease(t)
    return ((1 - m) * _SILHOUETTE_X[i] + m * _SILHOUETTE_X[i + 1]
            + steps[i][..., None] * t * (1 - t)
            * ((1 - t) * tangent[i] - t * tangent[i + 1]))


def _panel(u, v, side):
    upper = _ease(np.clip(v / _GATHER, 0, 1))
    lower = _ease(np.clip((v - _GATHER) / (1 - _GATHER), 0, 1))
    phase = math.tau * (len(_SUPPORTS) - 1) * (u - _SUPPORTS[0]) / (_SUPPORTS[-1] - _SUPPORTS[0])
    twist = phase + (.84 + side * .27) * np.sin(math.pi * v) * (u - .28)
    inner, outer = np.moveaxis(_silhouette(v), -1, 0)
    x = side * (outer + (inner - outer) * u + .004 * np.sin(phase + .7) * v * u)
    y = (2.621 - 1.384 * v + .007 * np.cos(phase) * (1 - v) ** 14
         + v ** 6 * (.010 * np.cos(twist + .8) + .005 * np.sin(math.tau * u)))
    amplitude = .033 - .019 * upper + .026 * lower
    z = (_ROD_Z + .008 * np.sin(math.pi * v) + amplitude * np.sin(twist)
         + .004 * np.sin(2 * twist + .5 * side) * v + .0015 * np.sin(math.tau * u) * v)
    return np.stack((x, y, z), axis=-1)


def _curtain(window, side, emit):
    def cloth(part, ao=.96):
        points, normal, uv, faces = part
        return emit(window, 'linen', points, normal, uv, ao, faces)

    u, v = np.meshgrid(np.linspace(0, 1, _COLUMNS + 1), np.linspace(0, 1, _ROWS + 1))
    points = _panel(u, v, side)
    dv, du = np.gradient(points, axis=(0, 1), edge_order=2)
    normal = side * _unit(np.cross(du, dv))
    ao = (.94 + .045 * np.clip((points[..., 2] - _ROD_Z) / .05, -1, 1)).ravel()
    yield emit(window, 'linen', points, normal, np.stack((u, v), axis=-1), ao,
               _faces(*u.shape, flip=side < 0))

    # Vivo inferior e bainha da borda exposta são volumes distintos do pano.
    yield cloth(_sweep(points[-1], .0032, (0, 0, 1), 7, cloth=True))
    yield cloth(_sweep(points[:, -1], .0025, (0, 0, 1), 7, cloth=True))

    # Uma faixa de linho envolvendo o franzido, sem laço decorativo.
    center = _panel(np.array(.5), np.array(_GATHER), side)
    center[2] = _ROD_Z + .008 * math.sin(math.pi * _GATHER)
    u, v = np.meshgrid(np.linspace(0, 1, 37), np.linspace(0, 1, 5))
    cosine, sine = np.cos(math.tau * u), np.sin(math.tau * u)
    cosine[:, -1], sine[:, -1] = 1, 0
    roll = 1 + .035 * np.sin(math.pi * v)
    band = center + np.stack((side * .102 * cosine * roll,
                              .030 * (.5 - v) + .006 * cosine - .003 * sine,
                              .031 * sine * roll), axis=-1)
    dv, du = np.gradient(band, axis=(0, 1), edge_order=2)
    normal = side * _unit(np.cross(du, dv))
    yield cloth((band, normal, np.stack((.006 + .017 * v, .05 + .9 * u), axis=-1),
                 _faces(*u.shape, flip=side < 0)), .92)

    theta = np.linspace(0, math.tau, 24, endpoint=False)
    ring_shape = .024 * np.column_stack((np.zeros_like(theta), np.cos(theta), np.sin(theta)))
    u, v = np.meshgrid(np.linspace(0, 1, 13), np.linspace(0, 1, 2))
    cosine, sine = np.cos(math.tau * u), np.sin(math.tau * u)
    cosine[:, -1], sine[:, -1] = 1, 0
    tab = np.stack((.011 * (v - .5), .007 * cosine, .005 * sine), axis=-1)
    tab_normal = _unit(np.stack((np.zeros_like(u), cosine / .007, sine / .005), axis=-1))
    tab_uv = np.stack((.007 + .011 * v, .06 + .20 * u), axis=-1)
    for support in _SUPPORTS:
        x = _panel(np.asarray(support), np.array(0.), side)[0]
        yield cloth((tab + (x, 2.623, _ROD_Z), tab_normal, tab_uv, _faces(*u.shape)), .94)
        ring = ring_shape + (x, _ROD_Y - .011, _ROD_Z)
        points, normal, uv, faces = _sweep(ring, .0023, (1, 0, 0), 8, closed=True)
        yield emit(window, 'brass', points, normal, uv, .95, faces)


def meshes(make_mesh, layers):
    """Emite um par de cortinas e seu varão para cada vão da sala."""
    def emit(window, material, points, normal, uv, ao, faces):
        return _emit(make_mesh, window, layers[material], points, normal, uv, ao, faces)

    origin = (0, _ROD_Y, _ROD_Z)
    across, inward = np.eye(3)[[0, 2]]
    for (x, _, z), horizontal, _ in panes(0):
        window = (x, z, horizontal[2] < 0)
        for side in (-1, 1):
            yield from _curtain(window, side, emit)

        points, normal, uv, faces = _turned(((-1.278, .013), (1.278, .013)), across, origin)
        yield emit(window, 'frame_walnut', points, normal, uv, .96, faces)
        for side in (-1, 1):
            # A ponteira prolonga o varão sem duplicar as faces de junção.
            profile = ((1.278, .013), (1.282, .019), (1.291, .019), (1.296, .012))
            tip = ((1.296, .012), (1.310, .015), (1.326, .022), (1.348, .024),
                   (1.369, .019), (1.381, .010), (1.384, .003))
            for material, section, end_cap in (('brass', profile, False), ('frame_fillet', tip, True)):
                if side < 0:
                    section = tuple((-x, r) for x, r in reversed(section))
                caps = (end_cap and side < 0, end_cap and side > 0)
                points, normal, uv, faces = _turned(section, across, origin, caps=caps)
                yield emit(window, material, points, normal, uv, .95, faces)

            foot = (side * 1.270, _ROD_Y - .012, 0)
            rosette = ((.09, .022), (.095, .024), (.102, .022), (.105, .015))
            peg = ((.105, .015), (.115, .011), (.134, .009), (.151, .008))
            for material, section, caps in (('frame_recess', rosette, (True, False)),
                                            ('brass', peg, (False, True))):
                points, normal, uv, faces = _turned(section, inward, foot, caps=caps)
                yield emit(window, material, points, normal, uv, .93, faces)


def _branch(leaf_draw, bloom_draw, stitch_draw, root, span, lean, flip, size):
    # Ramos desenhados em coordenadas do tecido, com folha lanceolada e cinco pétalas.
    def point(t):
        return np.asarray(root) + span * np.array((flip * (lean * t + .42 * t * (1 - t)), -t))

    def pixels(points):
        return [tuple(p * size) for p in points]

    main = pixels([point(t) for t in np.linspace(0, 1, 24)])
    leaf_draw.line(main, fill=175, width=max(1, round(.0019 * size)))
    for t, direction, length in ((.26, -1, .25), (.42, 1, .28), (.57, -1, .24), (.74, 1, .20)):
        start = point(t)
        delta = span * length * np.array((flip * direction, -.54))
        axis = np.array((-delta[1], delta[0]))
        shape = [start, start + .28 * delta + .18 * axis, start + .58 * delta + .20 * axis,
                 start + delta, start + .66 * delta - .147 * axis, start + .31 * delta - .11 * axis]
        leaf_draw.polygon(pixels(shape), fill=205)
        stitch_draw.line(pixels((start + .08 * delta, start + .82 * delta)), fill=144,
                         width=max(1, round(.0011 * size)))

    for t, offset, scale in ((1, 0, 1), (.83, -.21, .53), (.64, .22, .64)):
        center = point(t) + span * np.array((offset * flip, -.028))
        leaf_draw.line(pixels((point(t - .12), center)), fill=156, width=max(1, round(.0016 * size)))
        for i in range(5):
            angle = math.tau * i / 5 + .36 * flip
            along = np.array((math.cos(angle), math.sin(angle)))
            across = np.array((-along[1], along[0]))
            radius = span * .164 * scale
            petal = [center + radius * (a * along + b * across)
                     for a, b in ((.13, 0), (.47, -.38), (.78, -.32), (1, -.10),
                                  (.91, .23), (.67, .38), (.34, .28))]
            bloom_draw.polygon(pixels(petal), fill=185 + 9 * i)
        x, y = center * size
        r = span * .037 * scale * size
        stitch_draw.ellipse((x - r, y - r, x + r, y + r), fill=236)


def linen(size):
    """Linho cru, bordado botânico desbotado e relevo leve da trama."""
    leaf_image, bloom_image, stitch_image = (Image.new('L', (size, size)) for _ in range(3))
    leaf_draw, bloom_draw, stitch_draw = (ImageDraw.Draw(image)
                                          for image in (leaf_image, bloom_image, stitch_image))
    offsets = ((-.010, .019, -.022), (.023, -.016, .014), (-.016, .014, .003))
    for row in range(6):
        for column in range(3):
            shift = offsets[row % 3][column]
            root = (.20 + .278 * column + shift, .165 + .143 * row + .027 * column - .014 * (row % 2))
            span = .061 + .006 * ((3 * row + 2 * column) % 5)
            lean = .44 + .085 * ((row + column) % 3)
            flip = 1 if (row + column) % 2 == 0 else -1
            _branch(leaf_draw, bloom_draw, stitch_draw, root, span, lean, flip, size)
    for line, ink in ((.024, stitch_draw), (.955, bloom_draw), (.974, leaf_draw)):
        for i in range(5, 96):
            ink.line(((i * .0102 * size, line * size), ((i + .51) * .0102 * size, line * size)),
                     fill=116, width=max(1, round(.0014 * size)))
    for i in range(6, 94):
        stitch_draw.line(((.031 * size, i * .0104 * size), (.031 * size, (i + .54) * .0104 * size)),
                         fill=102, width=max(1, round(.0014 * size)))
        stitch_draw.line(((.969 * size, i * .0104 * size), (.969 * size, (i + .54) * .0104 * size)),
                         fill=114, width=max(1, round(.0014 * size)))
    leaf, bloom, stitch = (np.asarray(image, dtype=np.float32) / 255
                           for image in (leaf_image, bloom_image, stitch_image))

    t = (np.arange(size, dtype=np.float32) + .5) / size
    u, v = t[None, :], t[:, None]
    phase = np.float32(math.tau)
    warp = np.cos(phase * (181 * u + .16 * np.sin(phase * 3 * v)))
    weft = np.cos(phase * (257 * v + .14 * np.sin(phase * 4 * u)))
    crossing = np.cos(phase * (90 * u + 128 * v))
    yarn = .52 * warp + .43 * weft + .31 * crossing * (warp - weft)
    slubs = np.sin(phase * 37 * u) * np.sin(phase * (7 * v + 18 * u)) ** 4
    wear = (.5 * np.sin(phase * (2 * u + v)) + .34 * np.cos(phase * (3 * v - u))
            + .16 * np.sin(phase * (7 * u + 4 * v)))
    hem = (np.exp(-((v - .972) / .013) ** 2) + .48 * np.exp(-((u - .972) / .016) ** 2)
           + .35 * np.exp(-((u - .029) / .016) ** 2))
    rgb = np.array((190, 184, 160), dtype=np.float32) + (3.1 * yarn + 2.1 * slubs + 4 * wear - 4 * hem)[..., None]
    thread = (.85 + .15 * crossing) * (1 - .12 * wear)
    rgb += (leaf * thread)[..., None] * (-71, -68, -65)
    rgb += (bloom * thread)[..., None] * (-63, -100, -98)
    rgb += stitch[..., None] * (-11, -12, -15)

    base = np.empty((size, size, 4), dtype=np.uint8)
    base[..., :3] = np.rint(np.clip(rgb, 0, 255)).astype(np.uint8)
    rough = .905 + .015 * wear + .008 * yarn - .064 * leaf - .053 * bloom - .037 * stitch
    base[..., 3] = np.rint(255 * np.clip(rough, .85, .93)).astype(np.uint8)
    height = .00019 * yarn + .00010 * slubs + .00045 * (leaf + bloom) * thread + .00040 * stitch
    # As linhas da textura avançam em +V, como no mapa tangente do bake.
    dx = (np.roll(height, 1, axis=1) - np.roll(height, -1, axis=1)) * (.5 * size)
    dy = (np.roll(height, 1, axis=0) - np.roll(height, -1, axis=0)) * (.5 * size)
    normal = np.empty_like(base)
    normal[..., :3] = np.rint(127.5 * (1 + _unit(np.stack((dx, dy, np.ones_like(dx)), axis=-1)))).astype(np.uint8)
    normal[..., 3] = 0
    return base, normal
