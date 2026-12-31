from dataclasses import dataclass
from math import cos, hypot, sin, tau


MATERIALS = {
    'wainscot_petrol': {'color': [52, 70, 64], 'roughness': 0.78, 'metalness': 0, 'pattern': 'boards',
                        'painted': True, 'scan': 'tabuas-pintadas'},
    'wainscot_frame': {'color': [52, 70, 64], 'roughness': 0.78, 'metalness': 0, 'pattern': 'wood',
                       'painted': True, 'scan': 'madeira-envernizada'},
    'brass': {'color': [142, 107, 62], 'roughness': 0.43, 'metalness': 1, 'pattern': 'metal'},
    'electrical_ivory': {'color': [159, 146, 117], 'roughness': 0.59, 'metalness': 0},
}

_HEIGHT = 2.84
_WALL_DEPTH = 0.10
_WINDOW_WIDTH = 2.10
_SILL = 1.24
_SILL_APRON = 0.037
_SILL_OVERHANG = 0.048
_WINDOW_HEAD = 2.56
_STOREY = 3.
FACADE = 'facade_'  # Prefixo do material externo de cada cor: massa lisa, independente da tinta dos cômodos.
_SKIN = .004  # Revestimento externo, à frente do núcleo da parede.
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
    floor: float
    thickness: float = _WALL_DEPTH
    height: float = _HEIGHT
    overhang: float = 0
    corner_trim: bool = True
    authored: bool = False
    joins: tuple[float, float] | None = None
    # Pontas em Z sem parede cruzando: nada cobre o canto, então núcleo e perfis vão até o fim.
    loose: tuple[bool, bool] = (False, False)
    # Cor da face externa e onde o revestimento dela começa e termina.
    facade: str | None = None
    skin: tuple[float, float] = (0, 0)

    def depth(self, d):
        if self.thickness == _WALL_DEPTH or d >= 0:
            return d
        if d <= -_WALL_DEPTH:
            return d - (self.thickness - _WALL_DEPTH)
        return d * (self.thickness / _WALL_DEPTH)

    def _point(self, u, v, d):
        return (self.x + self.ux * u - self.uz * d, self.floor + v, self.z + self.uz * u + self.ux * d)

    def point(self, u, v, d):
        return self._point(u, v, self.depth(d))

    def ends(self, depth):
        # As paredes em X atravessam os cantos; os perfis em Z encostam nelas.
        if self.uz and self.corner_trim:
            return (self.start + (0 if self.loose[0] else depth),
                    self.end - (0 if self.loose[1] else depth))
        return self.start, self.end

    def core_ends(self):
        return self.joins or (self.start - self.overhang, self.end + self.overhang)

    def box(self, out, u0, u1, v0, v1, d0, d1, material, **extra):
        d0, d1 = self.depth(d0), self.depth(d1)
        width, height, depth = u1 - u0, v1 - v0, d1 - d0
        box = {
            'center': list(self._point((u0 + u1) / 2, (v0 + v1) / 2, (d0 + d1) / 2)),
            'size': [width, height, depth] if self.ux else [depth, height, width],
            'material': material,
        }
        box.update(extra)
        out.append(box)
        return box

    def _out(self, inside):
        # Eixo e sinal da normal que aponta para o lado pedido da parede.
        s = 1 if inside else -1
        return [0, -self.uz*s] if self.uz else [2, self.ux*s]

    def moulding(self, out, u0, u1, v0, v1, d0, d1, material, name, inside=True, up=None,
                 ends=((0, 0), (0, 0))):
        side = self._out(inside)
        up = [1, 1] if up is None else list(up)
        run = 0 if self.ux else 2
        ends = [list(end) for end in ends]
        # Parede que corre para o sul ou oeste: u cresce contra o eixo do mundo, então ponta e sinal trocam.
        if self.ux + self.uz < 0:
            if up[0] == run:
                up[1] = -up[1]
            else:
                ends.reverse()
        box = self.box(out, u0, u1, v0, v1, d0, d1, material)
        box['profile'] = dict(name=name, out=side, up=up, ends=ends, of=list(box['size']))
        return box

    def panel(self, out, u0, u1, v0, v1, d0, d1, material, name, inside=True):
        box = self.box(out, u0, u1, v0, v1, d0, d1, material, grain=1)
        box['panel'] = dict(name=name, out=self._out(inside), of=list(box['size']))
        return box

    def core(self, out, u0, u1, v0, v1):
        box = self.box(out, u0, u1, v0, v1, -_WALL_DEPTH, 0, self.plaster)
        box['wallCore'] = True
        box['solid'] = True
        if self.facade is not None:
            # O revestimento cobre a face externa do núcleo, e o verso dele encosta ali: nenhuma das duas se vê.
            axis, side = (2, self.ux) if self.ux else (0, -self.uz)
            box['hidden'] = [axis, -side]
            first, last = self.core_ends()
            # Na altura padrão o revestimento sobe até o piso de cima e cobre a borda das lajes.
            skin = self.box(out, self.skin[0] if u0 == first else u0, self.skin[1] if u1 == last else u1,
                            v0, _STOREY if v1 == self.height >= _HEIGHT else v1,
                            -_WALL_DEPTH - _SKIN, -_WALL_DEPTH + .002, self.facade)
            skin['hidden'] = [axis, side]
        return box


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
_JAMB = .021
_ARCH_TRIM = .047
_HANDLE_HEIGHT = 1.015


def _masonry(out, wall, u0, u1, bottom, head):
    # Cada faixa é maciça; em particular, nenhum AABB atravessa o vão.
    start, end = wall.core_ends()

    def span(a, b, low, high):
        wall.core(out, a, b, low, high)

    if bottom:
        # O peitoril ocupa o rasgo do topo, sem faces coplanares com o reboco.
        seat = bottom - _SILL_APRON
        span(start, end, 0, seat)
        span(start, u0 - _SILL_OVERHANG, seat, bottom)
        span(u1 + _SILL_OVERHANG, end, seat, bottom)
    span(start, u0, bottom, head)
    span(u1, end, bottom, head)
    span(start, end, head, wall.height)


def _trim_ranges(wall, depth, gap):
    start, end = wall.ends(depth)
    runs = ((start, end),) if gap is None else ((start, min(end, gap[0])), (max(start, gap[1]), end))
    return ((a, b) for a, b in runs if a < b)


def _wall_finish(out, wall, door=None, window_center=None):
    door_gap = None if door is None else (door.u0 - _CASING, door.u1 + _CASING)
    crown = max(_WINDOW_HEAD+.042 if window_center is not None else _DOOR_HEAD+_CASING if door else _SILL,
                wall.height - .095)
    # Perfis dobram nas quinas; rodameio e rodapé são cortados pelo batente.
    for low, high, face, base, material, name in (
            (.006, .150, .034, -.002, 'skirting', 'rodape'),
            (1.180, _SILL, .028, -.002, 'skirting', 'rodameio'),
            (crown, wall.height, .067, -.003, 'skirting', 'cimalha')):
        high = min(high, wall.height)
        if low >= high:
            continue
        for start, end in _trim_ranges(wall, 0, door_gap if low < _DOOR_HEAD else None):
            wall.moulding(out, start, end, low, high, base, face, material, name)

    # Travessas são peças retas; entre os montantes ficam almofadas recuadas.
    for low, high in ((.110, .204), (1.085, 1.180)):
        high = min(high, wall.height)
        if low >= high:
            continue
        for start, end in _trim_ranges(wall, .021, door_gap):
            wall.box(out, start, end, low, high, -.002, .021, 'wainscot_frame', bevel=.0025)
    if wall.height <= .204:
        return
    top = min(1.085, wall.height)
    for start, end in _trim_ranges(wall, .021, door_gap):
        panels = max(1, round((end - start) / .65))
        pitch = (end - start) / panels
        posts = [start + i * pitch for i in range(panels + 1)]
        for u in posts:
            wall.box(out, max(start, u - .027), min(end, u + .027), .204, top, -.002, .021,
                     'wainscot_frame', bevel=.0025)
        for u0, u1 in zip(posts, posts[1:]):
            a, b = min(end, u0 + .027), max(start, u1 - .027)
            if a < b:
                wall.panel(out, a, b, .204, top, -.002, .012, 'wainscot_petrol', 'lambri')


def _room_trim(out, wall, gap, trims, inset, kind):
    """Cimalha, barra e rodameio de cada lado da parede, conforme o acabamento do cômodo.

    Cada lado traz o acabamento e o que há em cada ponta: 0 é canto interno, 1 é parede
    que segue reta e 2 é quina externa, que os perfis precisam dobrar.
    """
    for inside, trim in zip((True, False), trims):
        if trim is None:
            continue
        finish, through = trim
        dado, band = finish.get('dado'), finish.get('band')
        profiles = []
        if wall.height >= _HEIGHT:
            profiles.append((wall.height - .095, wall.height, .067, 'skirting', 'cimalha'))
        if kind != 'arch':
            profiles.append((0, .14, .024, 'skirting', 'rodape'))
        if dado:
            profiles.append((.13, 1.0 if band else 1.1, .008, dado, None))
            profiles.append((1.1, 1.152, .028, 'skirting', 'rodameio'))
        if band:
            profiles.append((1.0, 1.1, .010, band, None))
        for low, high, face, material, name in profiles:
            high = min(high, wall.height)
            if low >= high:
                continue
            # Perfil dobra na quina e leva meia-esquadria; peça reta segue a parede.
            start, end = wall.ends(0 if name else face)
            # Onde o cômodo continua além do encontro, o perfil não para no canto.
            if through[0] and not wall.loose[0]:
                start = wall.start - inset*through[0] - (face if through[0] == 2 else 0)
            if through[1] and not wall.loose[1]:
                end = wall.end + inset*through[1] + (face if through[1] == 2 else 0)
            first = [-1, 0] if through[0] == 2 and not wall.loose[0] else [0, 0]
            last = [-1, 0] if through[1] == 2 and not wall.loose[1] else [0, 0]
            depths = (-.002, face) if inside else (-_WALL_DEPTH - face, -_WALL_DEPTH + .002)
            if gap is None or low >= _DOOR_HEAD:
                runs = [(start, end, first, last)]
            else:
                runs = [(start, gap[0], first, [0, 0]), (gap[1], end, [0, 0], last)]
            for a, b, ends_a, ends_b in runs:
                if a >= b:
                    continue
                if name:
                    wall.moulding(out, a, b, low, high, *depths, material, name, inside=inside,
                                  ends=(ends_a, ends_b))
                else:
                    wall.box(out, a, b, low, high, *depths, material)


def _window(out, wall, center, width=_WINDOW_WIDTH):
    u0 = center - width / 2
    u1 = center + width / 2
    _masonry(out, wall, u0, u1, _SILL, _WINDOW_HEAD)
    frame = len(out)

    # Marco com ombreiras inteiras, verga e peitoril; os quatro campos ficam vazados.
    stile = 0.045
    for a, b in ((u0, u0 + stile), (u1 - stile, u1)):
        wall.box(out, a, b, _SILL, _WINDOW_HEAD, -0.090, 0.015, 'frame_walnut', bevel=.003)
    wall.box(out, u0 + stile, u1 - stile, _WINDOW_HEAD - stile, _WINDOW_HEAD,
             -0.090, 0.015, 'frame_walnut', bevel=.003)
    wall.box(out, u0 - _SILL_OVERHANG, u1 + _SILL_OVERHANG, _SILL - _SILL_APRON, _SILL,
             -0.10, 0.060, 'frame_walnut', bevel=.006)
    wall.box(out, u0 + stile, u1 - stile, _SILL, _SILL + 0.031,
             -0.074, 0.012, 'frame_walnut', bevel=.003)

    # A moldura interna recobre a junta com o reboco; um filete estreito pega luz.
    for a, b in ((u0 - 0.042, u0 + 0.010), (u1 - 0.010, u1 + 0.042)):
        wall.box(out, a, b, _SILL, _WINDOW_HEAD + 0.042, 0.002, 0.032, 'frame_recess', bevel=.003)
    wall.box(out, u0 + 0.010, u1 - 0.010, _WINDOW_HEAD - 0.010, _WINDOW_HEAD + 0.042,
             0.002, 0.032, 'frame_recess', bevel=.003)
    wall.box(out, u0 - 0.043, u1 + 0.043, _SILL - 0.028, _SILL - 0.014,
             0.057, 0.066, 'frame_fillet')

    bar = 0.018
    cross = 1.90
    wall.box(out, center - bar, center + bar, _SILL + 0.031, _WINDOW_HEAD - stile,
             -0.066, -0.008, 'frame_walnut', bevel=.003)
    for a, b in ((u0 + stile, center - bar), (center + bar, u1 - stile)):
        wall.box(out, a, b, cross - 0.012, cross + 0.012, -0.066, -0.008, 'frame_walnut', bevel=.003)
    return frame


def _door(out, door, motion):
    wall, u0, u1 = door.wall, door.u0, door.u1
    _masonry(out, wall, u0, u1, 0, _DOOR_HEAD)
    frame = len(out)

    jamb = _JAMB
    for a, b in ((u0, u0 + jamb), (u1 - jamb, u1)):
        wall.box(out, a, b, 0, _DOOR_HEAD, -0.098, 0.019, 'frame_recess')
        out[-1]['solid'] = True
    wall.box(out, u0 + jamb, u1 - jamb, _DOOR_HEAD - jamb, _DOOR_HEAD,
             -0.098, 0.019, 'frame_recess')

    # Batentes são perfis com meia-esquadria nas quinas; a base fica reta, com chanfro.
    along = 0 if wall.ux else 2
    top = _DOOR_HEAD + _CASING
    for a, b, sign in ((u0 - _CASING, u0 + 0.016, 1), (u1 - 0.016, u1 + _CASING, -1)):
        wall.box(out, a, b, 0, 0.154, -0.001, 0.039, 'frame_walnut', bevel=.003)
        wall.moulding(out, a, b, 0.154, top, -0.001, 0.030, 'frame_walnut', 'guarnicao',
                      up=[along, sign], ends=((0, 0), (0, 1)))
        wall.moulding(out, a, b, 0, top, -0.130, -0.099, 'frame_walnut', 'guarnicao',
                      inside=False, up=[along, sign], ends=((0, 0), (0, 1)))
    wall.moulding(out, u0 - _CASING, u1 + _CASING, _DOOR_HEAD - 0.016, top, -0.001, 0.030,
                  'frame_walnut', 'guarnicao', up=[1, -1], ends=((0, 1), (0, 1)))
    wall.moulding(out, u0 - _CASING, u1 + _CASING, _DOOR_HEAD - 0.016, top, -0.130, -0.099,
                  'frame_walnut', 'guarnicao', inside=False, up=[1, -1], ends=((0, 1), (0, 1)))

    # O ressalto de encosto fica atrás da folha; aparecem 4 mm de folga no batente.
    for a, b in ((u0 + jamb, u0 + jamb + 0.014), (u1 - jamb - 0.014, u1 - jamb)):
        wall.box(out, a, b, 0.008, _DOOR_HEAD - jamb, -0.069, -0.048, 'frame_walnut')
    wall.box(out, u0 + jamb + 0.014, u1 - jamb - 0.014, _DOOR_HEAD - jamb - 0.014,
             _DOOR_HEAD - jamb, -0.069, -0.048, 'frame_walnut')
    wall.box(out, u0, u1, 0.001, 0.008, -0.10, 0.028, 'skirting', bevel=.002)
    start = len(out)

    low, high = 0.015, _DOOR_HEAD - jamb - 0.004
    left, right = u0 + jamb + 0.004, u1 - jamb - 0.004
    inner_left, inner_right = left + 0.110, right - 0.110
    for a, b in ((left, inner_left), (inner_right, right)):
        wall.box(out, a, b, low, high, -0.049, -0.009, 'frame_walnut', bevel=.003)
    for a, b in ((low, 0.195), (0.960, 1.080), (high - 0.117, high)):
        wall.box(out, inner_left, inner_right, a, b, -0.049, -0.009, 'frame_walnut', bevel=.003)

    # Almofadas ficam entre as travessas, uma por face da folha.
    for a, b in ((0.195, 0.960), (1.080, high - 0.117)):
        wall.panel(out, inner_left, inner_right, a, b, -0.029, -0.013, 'frame_walnut', 'porta')
        wall.panel(out, inner_left, inner_right, a, b, -0.045, -0.029, 'frame_walnut', 'porta',
                   inside=False)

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
        box['motion'] = motion
    return frame


def leaves(doors):
    """Centro, meias dimensões, eixo da dobradiça à fechadura, base e topo."""
    for door in doors:
        wall = door.wall
        x, y, z = wall.point((door.u0 + door.u1) * .5, 0, -.029)
        yield (x, z, (door.u1 - door.u0) * .5 - .025, .023 * (wall.thickness / _WALL_DEPTH), wall.ux * door.latch_side,
               wall.uz * door.latch_side, y + .015, y + _DOOR_HEAD - .025)


def _electrical(out, wall, u, v, depth, switch):
    wall.box(out, u - 0.032, u + 0.032, v - 0.047, v + 0.047,
             depth - 0.002, depth + 0.007, 'electrical_ivory', bevel=.0025)
    if switch:
        wall.box(out, u - 0.013, u + 0.013, v - 0.017, v + 0.017,
                 depth + 0.006, depth + 0.011, 'electrical_ivory', bevel=.002)
    else:
        for x, y in ((-0.009, -0.004), (0.009, -0.004), (0, 0.007)):
            wall.box(out, u + x - 0.0023, u + x + 0.0023, v + y - 0.0023, v + y + 0.0023,
                     depth + 0.006, depth + 0.008, 'frame_recess')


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


def meshes(make_mesh, layers, doors):
    for door in doors:
        yield _knob(make_mesh, layers['brass'], door)
