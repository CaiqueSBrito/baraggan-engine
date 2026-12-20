from dataclasses import dataclass
from math import cos, hypot, sin, tau


MATERIALS = {
    'wainscot_petrol': {'color': [48, 76, 79], 'roughness': 0.78, 'metalness': 0, 'pattern': 'wood'},
    'brass': {'color': [142, 107, 62], 'roughness': 0.43, 'metalness': 1},
    'electrical_ivory': {'color': [159, 146, 117], 'roughness': 0.59, 'metalness': 0},
}

_HEIGHT = 2.84
_WALL_DEPTH = 0.10
_WINDOW_WIDTH = 2.10
_SILL = 1.24
_SILL_APRON = 0.037
_SILL_OVERHANG = 0.048
_WINDOW_HEAD = 2.56
_CASING = 0.069


@dataclass(frozen=True)
class _Wall:
    # u percorre a parede, v sobe e d é positivo para dentro da sala.
    x: float
    z: float
    ux: int
    uz: int
    start: float
    end: float
    plaster: str

    def point(self, u, v, d):
        return (self.x + self.ux * u - self.uz * d, v, self.z + self.uz * u + self.ux * d)

    def ends(self, depth):
        # As paredes em X atravessam os cantos; os perfis em Z encostam nelas.
        if self.uz:
            return self.start + depth, self.end - depth
        return self.start, self.end

    def box(self, out, u0, u1, v0, v1, d0, d1, material):
        width, height, depth = u1 - u0, v1 - v0, d1 - d0
        out.append({
            'center': list(self.point((u0 + u1) / 2, (v0 + v1) / 2, (d0 + d1) / 2)),
            'size': [width, height, depth] if self.ux else [depth, height, width],
            'material': material,
        })


_FRONT = _Wall(0, -0.68, 1, 0, -2.44, 2.44, 'limewash')
_LEFT = _Wall(-2.44, 0, 0, -1, -6.0, 0.68, 'sage')
_RIGHT = _Wall(2.44, 0, 0, 1, -0.68, 6.0, 'sage')
_REAR = _Wall(0, 6.0, -1, 0, -2.44, 2.44, 'limewash')
_WINDOWS = ((_FRONT, 0.14), (_LEFT, -1.42))


def panes(depth):
    """Centro e meias arestas orientadas para dentro; vidro, tecido e luz usam o mesmo vão."""
    for wall, u in _WINDOWS:
        center = wall.point(u, (_SILL + _WINDOW_HEAD) / 2, depth)
        yield (center, (wall.ux * _WINDOW_WIDTH / 2, 0, wall.uz * _WINDOW_WIDTH / 2),
               (0, (_WINDOW_HEAD - _SILL) / 2, 0))


@dataclass(frozen=True)
class _Door:
    wall: _Wall
    u0: float
    u1: float
    latch_side: int

    @property
    def handle_u(self):
        return self.u1 - 0.100 if self.latch_side > 0 else self.u0 + 0.100


_DOOR_HEAD = 2.14
_HANDLE_HEIGHT = 1.015
_DOORS = (_Door(_RIGHT, 2.55, 3.95, 1), _Door(_REAR, 1.05, 1.93, -1))


def _masonry(out, wall, u0, u1, bottom, head):
    # Cada faixa é maciça; em particular, nenhum AABB atravessa o vão.
    overhang = 0 if wall.uz else _WALL_DEPTH
    start, end = wall.start - overhang, wall.end + overhang

    def span(a, b, low, high):
        wall.box(out, a, b, low, high, -_WALL_DEPTH, 0, wall.plaster)
        if low == 0:
            out[-1]['solid'] = True

    if bottom:
        # O peitoril ocupa o rasgo do topo, sem faces coplanares com o reboco.
        seat = bottom - _SILL_APRON
        span(start, end, 0, seat)
        span(start, u0 - _SILL_OVERHANG, seat, bottom)
        span(u1 + _SILL_OVERHANG, end, seat, bottom)
    span(start, u0, bottom, head)
    span(u1, end, bottom, head)
    span(start, end, head, _HEIGHT)


def _trim_ranges(wall, depth, gap):
    start, end = wall.ends(depth)
    if gap is None:
        return ((start, end),)
    return ((start, gap[0]), (gap[1], end))


def _wall_finish(out, wall, door=None, window_center=None):
    door_gap = None if door is None else (door.u0 - _CASING, door.u1 + _CASING)
    sill_gap = None
    if window_center is not None:
        half = _WINDOW_WIDTH / 2 + _SILL_OVERHANG
        sill_gap = (window_center - half, window_center + half)
    seat = _SILL - _SILL_APRON
    profiles = (
        # Baixo, alto, embutimento, projeção e acabamento.
        (0.009, 1.180, -0.002, 0.012, 'wainscot_petrol'),
        (0.006, 0.120, 0.011, 0.024, 'skirting'),
        (0.120, 0.136, 0.011, 0.022, 'bead'),
        (0.136, 0.204, 0.011, 0.021, 'wainscot_petrol'),
        (1.085, 1.180, 0.011, 0.021, 'wainscot_petrol'),
        (1.180, seat, -0.002, 0.022, 'skirting'),
        (seat, 1.226, -0.002, 0.022, 'skirting'),
        (1.226, _SILL, -0.002, 0.024, 'bead'),
        (2.750, 2.821, -0.003, 0.020, 'skirting'),
        (2.821, _HEIGHT, -0.003, 0.025, 'bead'),
    )
    for low, high, base, face, material in profiles:
        gap = sill_gap if seat <= low < _SILL and sill_gap is not None else door_gap
        # A cimalha passa por cima das portas.
        for start, end in _trim_ranges(wall, face, gap if low < _DOOR_HEAD else None):
            wall.box(out, start, end, low, high, base, face, material)

    # Uma prancha rebaixada contínua serve de fundo aos quadros entre montantes.
    for start, end in _trim_ranges(wall, 0.021, door_gap):
        panels = max(1, round((end - start) / 0.65))
        pitch = (end - start) / panels
        for i in range(panels + 1):
            u = start + i * pitch
            wall.box(out, max(start, u - 0.027), min(end, u + 0.027),
                     0.204, 1.085, 0.011, 0.021, 'wainscot_petrol')


def _window(out, wall, center):
    u0 = center - _WINDOW_WIDTH / 2
    u1 = center + _WINDOW_WIDTH / 2
    _masonry(out, wall, u0, u1, _SILL, _WINDOW_HEAD)

    # Marco com ombreiras inteiras, verga e peitoril; os quatro campos ficam vazados.
    stile = 0.045
    for a, b in ((u0, u0 + stile), (u1 - stile, u1)):
        wall.box(out, a, b, _SILL, _WINDOW_HEAD, -0.090, 0.015, 'frame_walnut')
    wall.box(out, u0 + stile, u1 - stile, _WINDOW_HEAD - stile, _WINDOW_HEAD,
             -0.090, 0.015, 'frame_walnut')
    wall.box(out, u0 - _SILL_OVERHANG, u1 + _SILL_OVERHANG, _SILL - _SILL_APRON, _SILL,
             -0.10, 0.060, 'frame_walnut')
    wall.box(out, u0 + stile, u1 - stile, _SILL, _SILL + 0.031,
             -0.074, 0.012, 'frame_walnut')

    # A moldura interna recobre a junta com o reboco; um filete estreito pega luz.
    for a, b in ((u0 - 0.042, u0 + 0.010), (u1 - 0.010, u1 + 0.042)):
        wall.box(out, a, b, _SILL, _WINDOW_HEAD + 0.042, 0.002, 0.032, 'frame_recess')
    wall.box(out, u0 + 0.010, u1 - 0.010, _WINDOW_HEAD - 0.010, _WINDOW_HEAD + 0.042,
             0.002, 0.032, 'frame_recess')
    wall.box(out, u0 - 0.043, u1 + 0.043, _SILL - 0.028, _SILL - 0.014,
             0.057, 0.066, 'frame_fillet')

    bar = 0.018
    cross = 1.90
    wall.box(out, center - bar, center + bar, _SILL + 0.031, _WINDOW_HEAD - stile,
             -0.066, -0.008, 'frame_walnut')
    for a, b in ((u0 + stile, center - bar), (center + bar, u1 - stile)):
        wall.box(out, a, b, cross - 0.012, cross + 0.012, -0.066, -0.008, 'frame_walnut')


def _door(out, door):
    wall, u0, u1 = door.wall, door.u0, door.u1
    _masonry(out, wall, u0, u1, 0, _DOOR_HEAD)

    jamb = 0.021
    for a, b in ((u0, u0 + jamb), (u1 - jamb, u1)):
        wall.box(out, a, b, 0, _DOOR_HEAD, -0.098, 0.019, 'frame_recess')
        out[-1]['solid'] = True
    wall.box(out, u0 + jamb, u1 - jamb, _DOOR_HEAD - jamb, _DOOR_HEAD,
             -0.098, 0.019, 'frame_recess')

    for a, b in ((u0 - _CASING, u0 + 0.016), (u1 - 0.016, u1 + _CASING)):
        wall.box(out, a, b, 0, 0.154, -0.001, 0.039, 'frame_walnut')
        wall.box(out, a, b, 0.154, _DOOR_HEAD + _CASING, -0.001, 0.030, 'frame_walnut')
    wall.box(out, u0 + 0.016, u1 - 0.016, _DOOR_HEAD - 0.016, _DOOR_HEAD + _CASING,
             -0.001, 0.030, 'frame_walnut')

    # O ressalto de encosto fica atrás da folha; aparecem 4 mm de folga no batente.
    for a, b in ((u0 + jamb, u0 + jamb + 0.014), (u1 - jamb - 0.014, u1 - jamb)):
        wall.box(out, a, b, 0.008, _DOOR_HEAD - jamb, -0.069, -0.048, 'frame_walnut')
    wall.box(out, u0 + jamb + 0.014, u1 - jamb - 0.014, _DOOR_HEAD - jamb - 0.014,
             _DOOR_HEAD - jamb, -0.069, -0.048, 'frame_walnut')
    wall.box(out, u0, u1, 0.001, 0.008, -0.10, 0.028, 'skirting')
    _landing(out, door)
    start = len(out)

    low, high = 0.015, _DOOR_HEAD - jamb - 0.004
    left, right = u0 + jamb + 0.004, u1 - jamb - 0.004
    inner_left, inner_right = left + 0.110, right - 0.110
    wall.box(out, left, right, low, high, -0.049, -0.028, 'frame_recess')
    for a, b in ((left, inner_left), (inner_right, right)):
        wall.box(out, a, b, low, high, -0.035, -0.009, 'frame_walnut')
    for a, b in ((low, 0.195), (0.960, 1.080), (high - 0.117, high)):
        wall.box(out, inner_left, inner_right, a, b, -0.035, -0.009, 'frame_walnut')

    for a, b in ((0.195, 0.960), (1.080, high - 0.117)):
        # O quadro tem degrau escuro e um painel mais alto, abaixo do plano da folha.
        wall.box(out, inner_left + 0.024, inner_right - 0.024, a + 0.024, b - 0.024,
                 -0.031, -0.018, 'frame_walnut')

    hinge_at = left if door.latch_side > 0 else right
    for y in (0.282, 1.834):
        wall.box(out, hinge_at - 0.010, hinge_at + 0.010, y - 0.027, y + 0.027,
                 -0.022, 0.004, 'brass')
    handle = door.handle_u
    wall.box(out, handle - 0.021, handle + 0.021, _HANDLE_HEIGHT - 0.078,
             _HANDLE_HEIGHT + 0.041, -0.011, -0.003, 'brass')
    wall.box(out, handle - 0.003, handle + 0.003, _HANDLE_HEIGHT - 0.055,
             _HANDLE_HEIGHT - 0.043, -0.004, -0.002, 'frame_recess')
    for box in out[start:]:
        box['motion'] = _DOORS.index(door) + 1


def _landing(out, door):
    # Patamar fechado do outro lado da soleira. A residência além dele
    # não faz parte deste recorte da sala.
    wall = door.wall
    left, right = door.u0 - .28, door.u1 + .28
    back, front = -1.82, -_WALL_DEPTH
    wall.box(out, left, right, -.10, 0, back, front, 'parquet')
    wall.box(out, left, right, _HEIGHT, _HEIGHT + .10, back, front, 'limewash')
    for a, b in ((left - .1, left), (right, right + .1)):
        wall.box(out, a, b, 0, _HEIGHT, back, front, 'sage')
        out[-1]['solid'] = True
        edge = left if b == left else right - .022
        wall.box(out, edge, edge + .022, 0, .14, back, front, 'skirting')
    wall.box(out, left, right, 0, _HEIGHT, back - .1, back, 'limewash')
    out[-1]['solid'] = True
    # Armário embutido, com duas folhas almofadadas e puxadores de latão.
    mid = (left + right) * .5
    wall.box(out, left + .08, right - .08, 0, 2.29, back, back + .09, 'frame_recess')
    out[-1]['solid'] = True
    for a, b, knob in ((left + .12, mid - .005, mid - .061), (mid + .005, right - .12, mid + .061)):
        wall.box(out, a, b, .11, 2.23, back + .09, back + .12, 'frame_walnut')
        for low, high in ((.20, .82), (.93, 2.14)):
            wall.box(out, a + .07, b - .07, low, high, back + .12, back + .14, 'wainscot_petrol')
        wall.box(out, knob - .011, knob + .011, .97, 1.12, back + .12, back + .16, 'brass')


def leaves():
    """Centro, meias dimensões, eixo da dobradiça à fechadura, base e topo."""
    for door in _DOORS:
        wall = door.wall
        x, _, z = wall.point((door.u0 + door.u1) * .5, 0, -.029)
        yield (x, z, (door.u1 - door.u0) * .5 - .025, .023, wall.ux * door.latch_side,
               wall.uz * door.latch_side, .015, _DOOR_HEAD - .025)


def _electrical(out, wall, u, v, depth, switch):
    wall.box(out, u - 0.032, u + 0.032, v - 0.047, v + 0.047,
             depth - 0.002, depth + 0.007, 'electrical_ivory')
    if switch:
        wall.box(out, u - 0.013, u + 0.013, v - 0.017, v + 0.017,
                 depth + 0.006, depth + 0.011, 'electrical_ivory')
    else:
        for x, y in ((-0.009, -0.004), (0.009, -0.004), (0, 0.007)):
            wall.box(out, u + x - 0.0023, u + x + 0.0023, v + y - 0.0023, v + y + 0.0023,
                     depth + 0.006, depth + 0.008, 'frame_recess')


def boxes():
    """Retorna a casca em caixas no formato de scene.json, sem piso ou mobiliário."""
    out = []
    for wall, center in _WINDOWS:
        _window(out, wall, center)
        _wall_finish(out, wall, window_center=center)
    for door in _DOORS:
        _door(out, door)
        _wall_finish(out, door.wall, door)

    out.append({'center': [0, _HEIGHT + 0.05, 2.66], 'size': [5.08, 0.10, 6.88], 'material': 'limewash'})
    _electrical(out, _FRONT, -1.70, 0.325, 0.012, False)
    _electrical(out, _RIGHT, 4.58, 0.325, 0.012, False)
    _electrical(out, _RIGHT, 4.14, 1.335, 0, True)
    _electrical(out, _REAR, 0.85, 1.335, 0, True)
    return out


def _knob(make_mesh, layer, door):
    # Perfil torneado em latão.
    profile = ((0.010, -0.004), (0.010, 0.012), (0.014, 0.024), (0.023, 0.030),
               (0.026, 0.040), (0.024, 0.051), (0.017, 0.058))
    sides = 12
    wall = door.wall
    positions, normals, uv, faces = [], [], [], []
    for i, (radius, depth) in enumerate(profile):
        before, after = profile[max(0, i - 1)], profile[min(i + 1, len(profile) - 1)]
        dr, dd = after[0] - before[0], after[1] - before[1]
        length = hypot(dr, dd)
        for j in range(sides + 1):
            angle = tau * (j % sides) / sides
            x, y = cos(angle), sin(angle)
            positions.append(wall.point(door.handle_u + radius * x, _HANDLE_HEIGHT + radius * y, depth))
            n = dd / length
            normals.append((wall.ux * n * x + wall.uz * dr / length,
                            n * y, wall.uz * n * x - wall.ux * dr / length))
            uv.append((j / sides, (depth - profile[0][1]) / (profile[-1][1] - profile[0][1])))
            if i < len(profile) - 1 and j < sides:
                a = i * (sides + 1) + j
                b = a + sides + 1
                faces.extend(((a, a + 1, b + 1), (a, b + 1, b)))

    # Tampas independentes preservam a normal plana e a orientação das UVs.
    for ring, sign in ((0, -1), (len(profile) - 1, 1)):
        center = len(positions)
        positions.append(wall.point(door.handle_u, _HANDLE_HEIGHT, profile[ring][1]))
        normals.append((-wall.uz * sign, 0, wall.ux * sign))
        uv.append((0.5, 0.5))
        for j in range(sides):
            positions.append(positions[ring * (sides + 1) + j])
            normals.append(normals[center])
            angle = tau * j / sides
            uv.append((0.5 + 0.5 * cos(angle), 0.5 + sign * 0.5 * sin(angle)))
            a, b = center + 1 + j, center + 1 + (j + 1) % sides
            faces.append((center, a, b) if sign > 0 else (center, b, a))
    return make_mesh(positions, normals, uv, layer, 1.0, faces)


def meshes(make_mesh, layers):
    """Retorna as maçanetas; layers mapeia o nome do material ao índice do bake."""
    return [_knob(make_mesh, layers['brass'], door) for door in _DOORS]
