"""Modelos da frota e dos itens de rua, gerados por código no Blender.

Execução, em segundo plano e sem interface (Blender 5.0.1):

    blender --background --factory-startup --python engine/scene/fleet_models.py -- [--only nome1,nome2]

Gera projeto/modelos/Props/Veiculos/*.glb, projeto/modelos/Props/Rua/*.glb e engine/scene/fleet.json.
`--only` aceita nomes de arquivo sem extensão para gerar um subconjunto.

Convenção: a frente do veículo é +Z, a altura é +Y, e a direita do veículo é -X
(olhando para +Z). Medidas em metros, origem no chão no centro, salvo onde a
peça pede outra origem (roda: centro da roda; guarda-chuva: cabo; vão e folha:
ver as funções correspondentes).
"""
import argparse
import array
import json
import math
import random
import struct
import sys
import zlib
from pathlib import Path

import bmesh
import bpy
from mathutils import Vector

SCENE = Path(__file__).resolve().parent
if str(SCENE) not in sys.path:
    sys.path.insert(0, str(SCENE))
import project

CATALOG = SCENE / 'fleet.json'

# Materiais compartilhados entre os arquivos. Cada entrada única vira uma camada no
# pacote da engine, por isso o total fica em 24 (ver contrato da frota).
PAINT = {
    'paint-azul-escuro': (0x1f3350, .42, .10),
    'paint-prata': (0xa3a7a8, .50, .25),
    'paint-vinho': (0x5e1d25, .45, .10),
    'paint-branco-gelo': (0xd8dcd9, .40, .08),
    'paint-verde-escuro': (0x203e2e, .45, .10),
    'paint-vermelho': (0x9c3128, .50, .08),
    'paint-bege': (0xc7b595, .55, .06),
    'paint-cinza': (0x8c9092, .50, .15),
    'paint-grafite': (0x3d4145, .50, .12),
}
# nome: (cor sRGB, rugosidade, metalicidade, emissivo glTF, textura)
LOOKS = {
    'vidro': (0x20262c, .06, 0., None, None),
    'borracha': (0x1a1a1a, .70, 0., None, None),
    'preto': (0x161616, .50, 0., None, None),
    'cromado': (0xc4c8cc, .22, 1., None, None),
    'metal-cinza': (0x6e7174, .55, .35, None, None),
    'assoalho': (0x111214, .85, 0., None, None),
    'lente-branca': (0xe9e4d2, .12, 0., None, None),
    'lente-vermelha': (0x9a1c16, .15, 0., None, None),
    'luz-frente': (0xfff3d6, .30, 0., (.60, .55, .43), None),
    'luz-tras': (0x8a1410, .30, 0., (.50, .03, .02), None),
    'luz-freio': (0xb0140e, .30, 0., (1., .07, .04), None),
    'madeira': (0x6e4c2f, .72, 0., None, None),
    'tecido-xadrez': (0x2b3330, .90, 0., None, 'xadrez'),
    'tecido-vinho': (0x5b1c26, .90, 0., None, None),
    'loja-interior': (0x8a6a4c, .80, 0., (.08, .10, .13), 'loja'),
}


def _hex(value):
    return tuple(((value >> s) & 255) / 255 for s in (16, 8, 0))


def _to_linear(rgb):
    return tuple(v / 12.92 if v <= .04045 else ((v + .055) / 1.055) ** 2.4 for v in rgb)


def _clip(v, lo=0., hi=1.):
    return lo if v < lo else hi if v > hi else v


def _sub(a, b):
    return tuple(x - y for x, y in zip(a, b))


def _unit(a):
    n = math.sqrt(sum(v * v for v in a))
    return tuple(v / n for v in a)


def _cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def _sign(x):
    return (x > 0) - (x < 0)


def _span(a, b, n, endpoint=True):
    """Equivalente a np.linspace para pontos igualmente espaçados."""
    div = n - 1 if endpoint else n
    return [a + (b - a) * i / div for i in range(n)]


def _interp(x, xs, ys):
    """Interpolação linear com valores constantes fora do intervalo (como np.interp); xs crescente."""
    if x <= xs[0]:
        return ys[0]
    if x >= xs[-1]:
        return ys[-1]
    i = 1
    while x > xs[i]:
        i += 1
    t = (x - xs[i - 1]) / (xs[i] - xs[i - 1])
    return ys[i - 1] + t * (ys[i] - ys[i - 1])


def _smooth(grid, passes):
    """Média de vizinhança com borda envolvente, como np.roll."""
    n = len(grid)
    for _ in range(passes):
        grid = [[(grid[y][x] + grid[y][x - 1] + grid[y][(x + 1) % n]
                  + grid[y - 1][x] + grid[(y + 1) % n][x]) / 5 for x in range(n)] for y in range(n)]
    return grid


def _random_grid(rng):
    return [[rng.random() for _ in range(256)] for _ in range(256)]


def _standard(grid):
    flat = [v for row in grid for v in row]
    mean = sum(flat) / len(flat)
    std = math.sqrt(sum((v - mean) ** 2 for v in flat) / len(flat))
    return [[(v - mean) / (std + 1e-6) for v in row] for row in grid]


def _flat(pixels):
    """Pixels RGB em linha-maior viram RGBA plano de 256x256, com alfa 1."""
    return array.array('f', [v for px in pixels for v in (*px, 1.)])


def _texture(kind, base, rng):
    """Pixels sRGB 256x256 em [0, 1], como RGBA plano."""
    pixels = []
    if kind == 'sujeira':
        noise = _standard(_smooth(_random_grid(rng), 5))
        for row in noise:
            for n in row:
                k = 1 + .035 * _clip(n, -2, 2) + .012 * rng.gauss(0, 1)
                wear = max(n - 1.1, 0.) * .5
                pixels.append([_clip(c * k * (1 - wear * .12) + wear * .10) for c in base])
    elif kind == 'xadrez':
        for y in range(256):
            for x in range(256):
                c = (.20, .23, .21) if (x // 32 + y // 32) % 2 == 1 else (.27, .27, .24)
                if x % 32 < 2 or y % 32 < 2:
                    c = [_clip(v * 1.25) for v in c]
                k = 1 + .02 * rng.gauss(0, 1)
                pixels.append([_clip(v * k) for v in c])
    else:
        # loja: parede quente, mais escura no alto, com manchas de uso
        noise = _standard(_smooth(_random_grid(rng), 4))
        for y, row in enumerate(noise):
            shade = .80 + .25 * (y / 255)
            for n in row:
                pixels.append([_clip(c * shade * (1 + .05 * n)) for c in (.42, .32, .23)])
    return _flat(pixels)


def material(name):
    """Material Blender de mesmo nome; a aparência é lida por `_look` na hora de gravar."""
    return bpy.data.materials.get(name) or bpy.data.materials.new(name)


def _look(name):
    """Aparência: (cor sRGB, rugosidade, metalicidade, emissão ou None, textura ou None)."""
    if name in PAINT:
        value, rough, metal = PAINT[name]
        return value, rough, metal, None, 'sujeira'
    return LOOKS[name]


def reset_scene():
    for obj in list(bpy.data.objects):
        bpy.data.objects.remove(obj, do_unlink=True)
    for collection in (bpy.data.meshes, bpy.data.materials, bpy.data.images):
        for item in list(collection):
            collection.remove(item)


def _png(pixels):
    """PNG RGB de 8 bits, 256x256, a partir de RGBA plano em [0, 1]; o alfa é descartado."""
    rgb = bytes(min(255, int(v * 255 + .5)) for k, v in enumerate(pixels) if k % 4 != 3)
    row = 256 * 3
    raw = b''.join(b'\0' + rgb[y * row:(y + 1) * row] for y in range(256))

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))

    header = struct.pack('>IIBBBBB', 256, 256, 8, 2, 0, 0, 0)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header) + chunk(b'IDAT', zlib.compress(raw, 9))
            + chunk(b'IEND', b''))


class _Glb:
    """Monta um GLB 2.0: uma malha por objeto, um primitivo por material, texturas PNG embutidas."""

    def __init__(self):
        self.buffer = bytearray()
        self.views, self.accessors, self.meshes, self.nodes = [], [], [], []
        self.materials, self.material_index = [], {}
        self.images, self.textures = [], []

    def _view(self, data):
        self.buffer += b'\0' * (-len(self.buffer) % 4)
        self.views.append({'buffer': 0, 'byteOffset': len(self.buffer), 'byteLength': len(data)})
        self.buffer += data
        return len(self.views) - 1

    def _accessor(self, data, ctype, count, kind, **bounds):
        view = self._view(data)
        self.accessors.append({'bufferView': view, 'componentType': ctype, 'count': count, 'type': kind, **bounds})
        return len(self.accessors) - 1

    def _texture(self, name, pixels):
        view = self._view(_png(pixels))
        self.images.append({'name': name, 'bufferView': view, 'mimeType': 'image/png'})
        self.textures.append({'source': len(self.images) - 1, 'sampler': 0})
        return len(self.textures) - 1

    def _slot_of(self, name):
        """Índice do material glTF, criado na primeira vez: cor linear, textura sRGB."""
        if name not in self.material_index:
            value, rough, metal, emit, tex = _look(name)
            base = _hex(value)
            pbr = {'metallicFactor': metal, 'roughnessFactor': rough}
            if tex:
                rng = random.Random(sum(map(ord, name)))
                pbr['baseColorFactor'] = [1., 1., 1., 1.]
                pbr['baseColorTexture'] = {'index': self._texture(name, _texture(tex, base, rng))}
            else:
                pbr['baseColorFactor'] = [*_to_linear(base), 1.]
            mat = {'name': name, 'pbrMetallicRoughness': pbr}
            if emit:
                mat['emissiveFactor'] = list(emit)
            self.materials.append(mat)
            self.material_index[name] = len(self.materials) - 1
        return self.material_index[name]

    def add_mesh(self, obj):
        """Converte a malha de Blender (Z para cima, -Y à frente) para glTF (Y para cima, +Z à frente)."""
        mesh = obj.data
        uv = mesh.uv_layers.active.data
        groups = {}
        for poly in mesh.polygons:
            name = mesh.materials[poly.material_index].name
            group = groups.setdefault(name, {'pos': [], 'nrm': [], 'uv': [], 'idx': [], 'seen': {}})
            for li in range(poly.loop_start, poly.loop_start + poly.loop_total):
                loop = mesh.loops[li]
                co = mesh.vertices[loop.vertex_index].co
                n = mesh.corner_normals[li].vector
                u, v = uv[li].uv
                key = (loop.vertex_index, tuple(n), (u, v))
                index = group['seen'].get(key)
                if index is None:
                    index = len(group['seen'])
                    group['seen'][key] = index
                    group['pos'].extend((co[0], co[2], -co[1]))
                    group['nrm'].extend((n[0], n[2], -n[1]))
                    group['uv'].extend((u, v))
                group['idx'].append(index)
        primitives = []
        for name, group in groups.items():
            count = len(group['seen'])
            pos = array.array('f', group['pos'])
            bounds = {'min': [min(pos[i::3]) for i in range(3)], 'max': [max(pos[i::3]) for i in range(3)]}
            attributes = {
                'POSITION': self._accessor(pos.tobytes(), 5126, count, 'VEC3', **bounds),
                'NORMAL': self._accessor(array.array('f', group['nrm']).tobytes(), 5126, count, 'VEC3'),
                'TEXCOORD_0': self._accessor(array.array('f', group['uv']).tobytes(), 5126, count, 'VEC2'),
            }
            indices = self._accessor(array.array('I', group['idx']).tobytes(), 5125, len(group['idx']), 'SCALAR')
            primitives.append({'attributes': attributes, 'indices': indices, 'material': self._slot_of(name)})
        self.meshes.append({'name': obj.name, 'primitives': primitives})
        self.nodes.append({'mesh': len(self.meshes) - 1, 'name': obj.name})

    def save(self, path):
        doc = {
            'asset': {'version': '2.0', 'generator': 'vigilia fleet_models'},
            'scene': 0,
            'scenes': [{'nodes': list(range(len(self.nodes)))}],
            'nodes': self.nodes,
            'meshes': self.meshes,
            'accessors': self.accessors,
            'bufferViews': self.views,
            'buffers': [{'byteLength': len(self.buffer)}],
            'materials': self.materials,
            'textures': self.textures,
            'images': self.images,
            'samplers': [{'wrapS': 10497, 'wrapT': 10497, 'magFilter': 9729, 'minFilter': 9987}]
            if self.textures else [],
        }
        doc = {k: v for k, v in doc.items() if v or k not in ('materials', 'textures', 'images', 'samplers')}
        body = json.dumps(doc, separators=(',', ':')).encode()
        body += b' ' * (-len(body) % 4)
        binary = bytes(self.buffer) + b'\0' * (-len(self.buffer) % 4)
        total = 12 + 8 + len(body) + 8 + len(binary)
        path.write_bytes(b''.join([
            struct.pack('<4sII', b'glTF', 2, total),
            struct.pack('<I4s', len(body), b'JSON'), body,
            struct.pack('<I4s', len(binary), b'BIN\0'), binary,
        ]))


def export(path, objects):
    """Grava os objetos finalizados como GLB 2.0.

    O exportador glTF do Blender exige numpy, que o Python desta instalação não tem; por isso o
    binário é montado aqui, com a biblioteca padrão. Os objetos não têm transformação.
    """
    path.parent.mkdir(parents=True, exist_ok=True)
    glb = _Glb()
    for obj in objects:
        glb.add_mesh(obj)
    glb.save(path)


def gl(co):
    """Coordenadas glTF (x, y, z) de um ponto em coordenadas do Blender."""
    return float(co.x), float(co.z), float(-co.y)


class Part:
    """Malha em construção. Os vértices recebem coordenadas glTF (x, y, z)."""

    def __init__(self, name):
        self.name = name
        self.bm = bmesh.new()
        self.names = []

    def slot(self, name):
        if name not in self.names:
            self.names.append(name)
        return self.names.index(name)

    def vert(self, x, y, z):
        return self.bm.verts.new((x, -z, y))

    def face(self, verts, mat, smooth=True):
        face = self.bm.faces.new(verts)
        face.material_index = self.slot(mat)
        face.smooth = smooth
        # UV planar padrão (1 textura por 1,2 m); skin e plane sobrescrevem quando preciso.
        layer = self.bm.loops.layers.uv.verify()
        keep = [i for i in range(3) if i != max(range(3), key=lambda i: abs(face.normal[i]))]
        for loop in face.loops:
            g = gl(loop.vert.co)
            loop[layer].uv = (g[keep[0]] / 1.2, g[keep[1]] / 1.2)
        return face

    def finish(self, outward=True):
        self.bm.loops.layers.uv.verify()
        if outward:
            bmesh.ops.recalc_face_normals(self.bm, faces=self.bm.faces[:])
        bmesh.ops.triangulate(self.bm, faces=self.bm.faces[:])
        mesh = bpy.data.meshes.new(self.name)
        self.bm.to_mesh(mesh)
        self.bm.free()
        mesh.set_sharp_from_angle(angle=math.radians(34))
        for name in self.names:
            mesh.materials.append(material(name))
        obj = bpy.data.objects.new(self.name, mesh)
        bpy.context.scene.collection.objects.link(obj)
        return obj


def skin(part, rings, mat, smooth=True, uvs=None, caps=True):
    """Liga anéis de mesmo tamanho em faixas de quadriláteros, com tampas nas pontas se `caps`.

    `uvs`, quando dado, tem um valor por anel com n + 1 entradas (a última fecha o anel).
    """
    n = len(rings[0])
    layer = part.bm.loops.layers.uv.verify() if uvs else None
    for i in range(len(rings) - 1):
        a, b = rings[i], rings[i + 1]
        for k in range(n):
            k2 = (k + 1) % n
            face = part.face([a[k], a[k2], b[k2], b[k]], mat, smooth)
            if uvs:
                ua, ub = uvs[i], uvs[i + 1]
                for loop, uv in zip(face.loops, (ua[k], ua[k + 1], ub[k + 1], ub[k])):
                    loop[layer].uv = uv
    if caps:
        part.face(list(rings[0]), mat, False)
        part.face(list(rings[-1]), mat, False)


def box(part, center, size, mat, rot=0., smooth=False):
    """Caixa com eixo local X; `rot` gira em torno de X (glTF)."""
    cx, cy, cz = center
    hx, hy, hz = (s / 2 for s in size)
    ca, sa = math.cos(rot), math.sin(rot)
    verts = []
    for dx in (-hx, hx):
        for dy in (-hy, hy):
            for dz in (-hz, hz):
                ry, rz = dy * ca - dz * sa, dy * sa + dz * ca
                verts.append(part.vert(cx + dx, cy + ry, cz + rz))
    for quad in ((0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3)):
        part.face([verts[i] for i in quad], mat, smooth)


def _rim(center, u, v, radius, t):
    c, s = math.cos(t), math.sin(t)
    return tuple(p + radius * (c * a + s * b) for p, a, b in zip(center, u, v))


def tube(part, a, b, radius, mat, sides=8, smooth=True):
    d = _unit(_sub(b, a))
    helper = (0., 1., 0.) if abs(d[1]) < .9 else (1., 0., 0.)
    u = _unit(_cross(d, helper))
    v = _cross(d, u)
    angles = _span(0., 2 * math.pi, sides, endpoint=False)
    rings = [[part.vert(*_rim(p, u, v, radius, t)) for t in angles] for p in (a, b)]
    skin(part, rings, mat, smooth)


def plane(part, corners, mat, uvs):
    face = part.face([part.vert(*c) for c in corners], mat, False)
    layer = part.bm.loops.layers.uv.verify()
    for loop, uv in zip(face.loops, uvs):
        loop[layer].uv = uv


# ---------------------------------------------------------------- carroceria

def _table(rows, z):
    return _interp(z, [r[0] for r in rows], [r[1] for r in rows])


def _half(spec, z):
    """Meia largura na linha mais larga; o casco afina nas pontas."""
    end = spec['L'] / 2
    nose = ((-end, .90), (-end + .10, .965), (-end + .55, 1.), (end - .70, 1.), (end - .12, .955), (end, .885))
    return spec['W'] / 2 * _table(nose, z)


def _under(spec, z):
    """Borda de baixo da lataria: a soleira ou o arco da caixa de roda."""
    reach = spec['wr'] + spec.get('gap', .05)
    for axle in spec['axles']:
        if abs(z - axle) <= reach:
            return max(spec['sill'], spec['wr'] + math.sqrt(max(reach ** 2 - (z - axle) ** 2, 0.)))
    return spec['sill']


def _flank(spec, z, y):
    """x da lataria do lado, da soleira à cintura."""
    half, belt = _half(spec, z), _table(spec['deck'], z)
    crease = .46 * spec.get('tall', 1.)
    return _interp(y, (spec['sill'], crease, belt - .07, belt), (half - .035, half, half - .012, half - .05))


def _columns(spec):
    end, reach = spec['L'] / 2, spec['wr'] + spec.get('gap', .05)
    cuts = [z for z, _ in spec['deck']] + [-end, -end + .03, -end + .10, -end + .30, end - .35, end - .12, end - .03, end]
    cuts += _span(-end + .55, end - .70, 12)
    for axle in spec['axles']:
        cuts = [z for z in cuts if abs(z - axle) > reach + .02]
        cuts += [axle - reach - .002, axle + reach + .002]
        cuts += [axle + reach * math.cos(t) for t in _span(0., math.pi, 13)]
    if spec.get('bed'):
        cuts += [edge + side for edge in spec['bed'] for side in (-.001, .001)]
    cuts = sorted(cuts)
    return [z for i, z in enumerate(cuts) if not i or z - cuts[i - 1] > .0008]


def shell(spec, variant, paint):
    """Casco fechado: assoalho, laterais com os arcos das rodas recortados, capô e porta-malas."""
    part = Part(f'casco-{variant}')
    rings = []
    for z in _columns(spec):
        half, belt, low = _half(spec, z), _table(spec['deck'], z), _under(spec, z)
        crease = max(.46 * spec.get('tall', 1.), low + .012)
        side = [(half - .22, low), (_flank(spec, z, low), low), (half, crease),
                (half - .012, belt - .07), (half - .05, belt)]
        if spec.get('bed') and spec['bed'][0] < z < spec['bed'][1]:
            side += [(half - .10, belt), (half - .105, .60), (0., .60)]
        else:
            side += [(half - .15, belt + .022), (half * .45, belt + .038), (0., belt + .042)]
        ring = side + [(-x, y) for x, y in reversed(side[:-1])]
        rings.append([part.vert(x, y, z) for x, y in ring])
    n = len(rings[0])
    for a, b in zip(rings, rings[1:]):
        for k in range(n):
            under = k in (0, n - 2, n - 1)
            part.face([a[k], a[(k + 1) % n], b[(k + 1) % n], b[k]], 'assoalho' if under else paint)
    part.face(rings[0], paint, False)
    part.face(rings[-1], paint, False)
    return part.finish()


def _patch(part, corners, windows, paint):
    """Painel de quatro cantos (baixo a, baixo b, alto b, alto a) com janelas em (u0, u1, v0, v1)."""
    a, b, c, d = corners
    wide = (math.dist(a, b) + math.dist(c, d)) / 2
    high = (math.dist(a, d) + math.dist(b, c)) / 2
    du, dv = .018 / wide, .018 / high

    def at(u, v):
        return tuple((p * (1 - u) + q * u) * (1 - v) + (s * (1 - u) + r * u) * v for p, q, r, s in zip(a, b, c, d))

    us = sorted({0., 1., *(u for w in windows for u in (w[0] - du, w[0], w[1], w[1] + du))})
    vs = sorted({0., 1., *(v for w in windows for v in (w[2] - dv, w[2], w[3], w[3] + dv))})
    for u0, u1 in zip(us, us[1:]):
        for v0, v1 in zip(vs, vs[1:]):
            u, v = (u0 + u1) / 2, (v0 + v1) / 2
            mat = paint
            for w in windows:
                if w[0] < u < w[1] and w[2] < v < w[3]:
                    mat = 'vidro'
                elif mat == paint and w[0] - du < u < w[1] + du and w[2] - dv < v < w[3] + dv:
                    mat = 'borracha'
            part.face([part.vert(*at(*p)) for p in ((u0, v0), (u1, v0), (u1, v1), (u0, v1))], mat, False)


def cabin(spec, variant, paint):
    """Cabine: quatro painéis com janelas recortadas e o teto abaulado."""
    c = spec['cabin']
    part = Part(f'cabine-{variant}')
    top = spec['H'] - .07
    base = [_table(spec['deck'], z) - .02 for z in c['base']]
    lower = [_half(spec, z) - c['tuck'][0] for z in c['base']]
    upper = [_half(spec, z) - c['tuck'][1] for z in c['roof']]
    (z0, z1), (r0, r1) = c['base'], c['roof']
    foot = {(s, e): (s * lower[e], base[e], (z0, z1)[e]) for s in (-1, 1) for e in (0, 1)}
    head = {(s, e): (s * upper[e], top, (r0, r1)[e]) for s in (-1, 1) for e in (0, 1)}
    for s, name in ((1, 'left'), (-1, 'right')):
        _patch(part, (foot[s, 0], foot[s, 1], head[s, 1], head[s, 0]), c.get(name, c['side']), paint)
    _patch(part, (foot[-1, 1], foot[1, 1], head[1, 1], head[-1, 1]), c['front'], paint)
    _patch(part, (foot[-1, 0], foot[1, 0], head[1, 0], head[-1, 0]), c['rear'], paint)
    loops = []
    for inset, y in ((0., top), (.025, top + .035), (.09, top + .058), (.30, top + .070)):
        loops.append([part.vert(s * (upper[e] - inset), y, (r0 + inset, r1 - inset)[e])
                      for s, e in ((-1, 0), (1, 0), (1, 1), (-1, 1))])
    for a, b in zip(loops, loops[1:]):
        for k in range(4):
            part.face([a[k], a[(k + 1) % 4], b[(k + 1) % 4], b[k]], paint)
    part.face(loops[-1], paint)
    middle = Vector((0., -(z0 + z1) / 2, spec['H'] - .35))
    part.bm.normal_update()
    for face in part.bm.faces:
        if face.normal.dot(face.calc_center_median() - middle) < 0:
            face.normal_flip()
    return part.finish(outward=False)


def _strip(part, points, mat):
    """Faixa fina sobre a lateral: pontos (z, y de baixo, y de cima) já fora das caixas de roda."""
    spec = part.spec
    for s in (-1, 1):
        for (za, la, ha), (zb, lb, hb) in zip(points, points[1:]):
            quad = [(za, la), (zb, lb), (zb, hb), (za, ha)]
            face = part.face([part.vert(s * (_flank(spec, z, y) + .004), y, z) for z, y in quad], mat, False)
            face.normal_update()
            if face.normal.x * s < 0:
                face.normal_flip()


def _band(spec, y0, y1):
    """Trechos em z entre as caixas de roda, para frisos e faixas pintadas."""
    end, reach = spec['L'] / 2 - .14, spec['wr'] + spec.get('gap', .05) + .02
    cuts = [-end]
    for axle in sorted(spec['axles']):
        if y0 < spec['wr'] + reach:
            cuts += [axle - reach, axle + reach]
    cuts.append(end)
    return [[(z, y0, y1) for z in _span(a, b, 6)] for a, b in zip(cuts[::2], cuts[1::2]) if b - a > .9]


def _prism(part, outline, y0, y1, mat):
    """Contorno em planta (x, z) levantado de y0 a y1."""
    low, high = ([part.vert(x, y, z) for x, z in outline] for y in (y0, y1))
    n = len(outline)
    for k in range(n):
        part.face([low[k], low[(k + 1) % n], high[(k + 1) % n], high[k]], mat, False)
    part.face(low[::-1], mat, False)
    part.face(high, mat, False)


def trims(spec, variant):
    """Pára-choques, grade, lentes, placa, retrovisores, frestas das portas, frisos e limpadores."""
    solid = Part(f'pecas-{variant}')
    end, half = spec['L'] / 2, spec['W'] / 2
    low, high = spec['bumper']
    for s in (1, -1):
        wide = half * (.90 if s > 0 else .915)
        _prism(solid, [(-half * .985, s * (end - .26)), (-half * .975, s * (end - .02)), (-wide + .10, s * (end + .07)),
                       (wide - .10, s * (end + .07)), (half * .975, s * (end - .02)), (half * .985, s * (end - .26))],
               low, high, spec.get('bumper_mat', 'preto'))
    x, y, w, h = spec['grille']
    if w:
        box(solid, (x, y, end + .004), (w, h, .02), 'preto')
        for k in range(3):
            box(solid, (x, y + (k - 1) * h * .28, end + .016), (w * .96, .008, .006), 'metal-cinza')
    for x, y, w, h in spec['lamps_front']:
        box(solid, (x, y, end + .006), (w + .03, h + .03, .018), 'preto')
        box(solid, (x, y, end + .012), (w, h, .016), 'lente-branca')
    for x, y, w, h in spec['lamps_rear']:
        box(solid, (x, y, -end - .008), (w, h, .022), 'lente-vermelha')
    for s, y in ((-1, spec['plate'][0]), (1, spec['plate'][1])):
        box(solid, (0, y, s * (end + (.075 if low < y < high else .006))), (.38, .13, .012), 'metal-cinza')
    if not spec['bus']:
        tube(solid, (.42, .20, -end + .1), (.42, .20, -end - .09), .02, 'metal-cinza', 8)
    z, y = spec['mirror']
    for s in (-1, 1):
        x = s * (_half(spec, z) - spec['cabin']['tuck'][0])
        box(solid, (x + s * .06, y - .02, z), (.12, .025, .03), 'preto')
        box(solid, (x + s * .15, y + .02, z - .01), (.15, .10, .06), 'preto')
    for z, y in spec['handles']:
        for s in (-1, 1):
            box(solid, (s * (_flank(spec, z, y) + .008), y, z), (.022, .028, .12), 'preto')
    c = spec['cabin']
    foot = (_table(spec['deck'], c['base'][1]) - .02, c['base'][1])
    head = (spec['H'] - .07, c['roof'][1])
    lean = math.atan2(foot[1] - head[1], head[0] - foot[0])
    v = .11
    y, z = foot[0] + (head[0] - foot[0]) * v, foot[1] + (head[1] - foot[1]) * v
    for x in (-.30, .22):
        box(solid, (x * half, y + .012 * math.sin(lean), z + .012 * math.cos(lean)), (half * .56, .014, .012), 'preto')
    objects = [solid.finish()]
    flat = Part(f'frisos-{variant}')
    flat.spec = spec
    for z in spec['seams']:
        belt = _table(spec['deck'], z)
        rows = [spec['sill'] + .04, .46 * spec.get('tall', 1.), belt - .07, belt - .005]
        for a, b in zip(rows, rows[1:]):
            _strip(flat, [(z - .005, a, b), (z + .005, a, b)], 'borracha')
    for y0, y1, mat in spec['bands']:
        for run in _band(spec, y0, y1):
            _strip(flat, run, mat)
    if flat.names:
        objects.append(flat.finish(outward=False))
    else:
        flat.bm.free()
    if spec['bus']:
        doors = Part(f'portas-{variant}')
        for z0, z1 in spec['doors']:
            zc, wide = (z0 + z1) / 2, z1 - z0
            box(doors, (-half + .005, 1.52, zc), (.05, 2.26, wide), 'preto')
            for k in (-1, 1):
                for y, h in ((2.05, .92), (.98, .92)):
                    box(doors, (-half - .022, y, zc + k * wide * .245), (.012, h, wide * .40), 'vidro')
        box(doors, (0, spec['H'] - .27, end - .10), (1.5, .24, .16), 'preto')
        objects.append(doors.finish())
    return objects


def vehicle_objects(spec, variant, paint):
    return [shell(spec, variant, paint), cabin(spec, variant, paint), *trims(spec, variant)]


def lamp_object(spec, brake):
    p = Part(('freio' if brake else 'farois') + '-' + spec['id'])
    L = spec['L']
    if not brake:
        for x, y, w, h in spec['lamps_front']:
            box(p, (x, y, L / 2 + .022), (w, h, .002), 'luz-frente')
    for x, y, w, h in spec['lamps_rear']:
        box(p, (x, y, -L / 2 - .021), (w, h, .002), 'luz-freio' if brake else 'luz-tras')
    return p.finish()


def wheel_object(kind):
    r, w = (.29, .17) if kind == 'carro' else (.46, .26)
    p = Part('roda-' + kind)
    angles = _span(0., 2 * math.pi, 16, endpoint=False)
    profile = [(-w / 2, .78 * r), (-w / 2 + .012, .93 * r), (-w / 2 + .03, r),
               (w / 2 - .03, r), (w / 2 - .012, .93 * r), (w / 2, .78 * r)]
    rings = [[p.vert(x, rr * math.cos(t), rr * math.sin(t)) for t in angles] for x, rr in profile]
    skin(p, rings, 'borracha', True, caps=False)
    face = w / 2 - .022
    tube(p, (-w / 2 + .02, 0, 0), (face, 0, 0), .80 * r, 'metal-cinza', 16)
    tube(p, (face, 0, 0), (face + .022, 0, 0), .20 * r, 'metal-cinza', 10)
    for i in range(8):
        t = 2 * math.pi * i / 8
        box(p, (face + .001, .54 * r * math.cos(t), .54 * r * math.sin(t)), (.004, .20 * r, .13 * r), 'preto', rot=t)
    return p.finish()


# ---------------------------------------------------------------- rua

def umbrella_object(name, mat):
    """Guarda-chuva aberto: cabo em J na origem (mão), copa a ~0,75 m, avesso visível."""
    p = Part(name)
    tube(p, (0, -.05, 0), (0, .05, 0), .016, 'preto', 8)
    tube(p, (0, .05, 0), (0, .75, 0), .008, 'preto', 8)
    arc = [(.03 + .03 * math.cos(a), -.05 + .03 * math.sin(a))
           for a in _span(math.pi, 2 * math.pi, 7)] + [(.06, -.02)]
    for (x0, y0), (x1, y1) in zip(arc, arc[1:]):
        tube(p, (x0, y0, 0), (x1, y1, 0), .008, 'preto', 6)
    radius = .52
    gomos = 8
    per_gomo = 4
    n = gomos * per_gomo
    hub = .76
    s_values = [.04, .3, .55, .8, 1.]
    rows = []
    for s in s_values:
        r = radius * s
        row = []
        for k in range(n):
            t = 2 * math.pi * k / n
            y = hub + .03 - .20 * s ** 1.6 + .012 * math.sin(gomos * t) * s
            row.append((r * math.cos(t), y, r * math.sin(t)))
        rows.append(row)
    uvs = [[(4 * k / n, 2 * s) for k in range(n + 1)] for s in s_values]
    top = [[p.vert(*pt) for pt in row] for row in rows]
    skin(p, top, mat, uvs=uvs, caps=False)
    under_rows = []
    for row, s in zip(rows, s_values):
        under_rows.append([p.vert(x, y - .004 * (1 - s), z) for x, y, z in row])
    skin(p, under_rows[::-1], mat, uvs=uvs[::-1], caps=False)
    for i in range(gomos):
        t = 2 * math.pi * i * per_gomo / n
        tube(p, (0, hub, 0), (radius * math.cos(t), hub - .15, radius * math.sin(t)), .004, 'preto', 4)
    return p.finish()


def portal_object():
    """Vão escuro com batente de madeira de 7 cm, origem no chão, plano da fachada em z = 0."""
    p = Part('vao-porta')
    w, h, b = .92, 2.12, .07
    z0, z1 = .02, .07
    zc, depth = (z0 + z1) / 2, z1 - z0
    box(p, (0, h / 2, zc), (w, h, depth), 'assoalho')
    box(p, (-(w / 2 + b / 2), (h + b) / 2, zc), (b, h + b, depth), 'madeira')
    box(p, ((w / 2 + b / 2), (h + b) / 2, zc), (b, h + b, depth), 'madeira')
    box(p, (0, h + b / 2, zc), (w, b, depth), 'madeira')
    return p.finish()


def _frame_bars(p, x0, y0, x1, y1, z, t=.05, b=.004):
    cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
    box(p, (cx, y1 - t / 2, z), (x1 - x0, t, b), 'madeira')
    box(p, (cx, y0 + t / 2, z), (x1 - x0, t, b), 'madeira')
    box(p, (x0 + t / 2, cy, z), (t, y1 - y0, b), 'madeira')
    box(p, (x1 - t / 2, cy, z), (t, y1 - y0, b), 'madeira')


def leaf_object():
    """Folha de madeira almofadada; origem na dobradiça no chão, estende-se para +X, frente em +Z."""
    p = Part('folha-porta')
    w, h, t = .9, 2.1, .035
    box(p, (w / 2, h / 2, 0), (w, h, t), 'madeira')
    for s in (1, -1):
        z = s * (t / 2 + .002)
        _frame_bars(p, .08, 1.15, .82, 1.85, z)
        _frame_bars(p, .08, .12, .82, 1.0, z)
    tube(p, (.80, 1.0, t / 2), (.80, 1.0, t / 2 + .05), .018, 'cromado', 8)
    box(p, (.80, 1.0, t / 2 + .008), (.05, .05, .016), 'cromado')
    for y in (.25, 1.85):
        tube(p, (0, y, -.03), (0, y, .03), .012, 'metal-cinza', 8)
    return p.finish()


def shop_object():
    """Fachada de loja aberta: enrolador em cima, vidro à esquerda, interior quente no meio, porta escura à direita."""
    p = Part('loja-aberta')
    box(p, (0, 2.35, .05), (2.5, .30, .10), 'metal-cinza')
    box(p, (0, .12, .05), (2.5, .24, .10), 'assoalho')
    for x0, x1 in ((-1.25, -1.20), (-.45, -.40), (.50, .55), (1.20, 1.25)):
        box(p, ((x0 + x1) / 2, 1.225, .05), (x1 - x0, 1.95, .10), 'madeira')
    box(p, (-.825, 1.225, .105), (.75, 1.95, .005), 'vidro')
    box(p, (.875, 1.225, .05), (.65, 1.95, .10), 'assoalho')
    plane(p, ((-.40, .25, .05), (.50, .25, .05), (.50, 2.20, .05), (-.40, 2.20, .05)),
          'loja-interior', ((0, 0), (.9, 0), (.9, 1.95), (0, 1.95)))
    box(p, (.05, .60, .075), (.9, .70, .05), 'madeira')
    rng = random.Random(7)
    for y in (1.15, 1.60, 2.00):
        box(p, (.05, y, .07), (.9, .025, .04), 'madeira')
        x = -.36
        while x < .40:
            bw = float(rng.uniform(.10, .18))
            bh = float(rng.uniform(.10, .18))
            mat = 'madeira' if rng.random() < .6 else 'metal-cinza'
            box(p, (x + bw / 2, y + .0125 + bh / 2, .07), (bw, bh, .035), mat)
            x += bw + .02
    return p.finish()


def _write_street(name, objects):
    export(project.MODELS / 'Props' / 'Rua' / name, objects)


# ---------------------------------------------------------------- catálogo e execução

_PANE = ((.045, .955, .10, .93),)
VEHICLES = [
    dict(id='seda', name='Sedã', L=4.10, W=1.64, H=1.40, wheel='carro', wi=.13, wr=.29, sill=.19,
         share=4, cruise=12., bus=False,
         variants=[('azul', 'paint-azul-escuro'), ('prata', 'paint-prata'), ('vinho', 'paint-vinho')],
         deck=[(-2.05, .82), (-1.98, .87), (-1.30, .91), (.90, .90), (1.75, .82), (1.98, .76), (2.05, .70)],
         cabin=dict(base=(-1.42, 1.02), roof=(-.78, .22), tuck=(.075, .20),
                    side=((.115, .455, .10, .93), (.505, .885, .10, .93)), front=_PANE, rear=_PANE),
         bands=[(.50, .545, 'preto')], seams=[.88, -.10, -.98], handles=[(.05, .79), (-.88, .79)], mirror=(.70, .97),
         bumper=(.27, .45), plate=(.62, .36), grille=(0, .61, .74, .13),
         lamps_front=[(-.53, .61, .26, .13), (.53, .61, .26, .13)],
         lamps_rear=[(-.53, .68, .32, .14), (.53, .68, .32, .14)], axles=(1.25, -1.25)),
    dict(id='hatch', name='Hatch', L=3.75, W=1.58, H=1.40, wheel='carro', wi=.13, wr=.29, sill=.19,
         share=4, cruise=11., bus=False,
         variants=[('branco', 'paint-branco-gelo'), ('verde', 'paint-verde-escuro'), ('vermelho', 'paint-vermelho')],
         deck=[(-1.875, .86), (-1.80, .90), (.85, .90), (1.55, .82), (1.80, .76), (1.875, .70)],
         cabin=dict(base=(-1.80, .95), roof=(-1.30, .18), tuck=(.075, .19),
                    side=((.13, .46, .10, .93), (.51, .88, .10, .93)), front=_PANE, rear=_PANE),
         bands=[(.50, .545, 'preto')], seams=[.80, -.28], handles=[(-.14, .79)], mirror=(.64, .97),
         bumper=(.27, .45), plate=(.60, .36), grille=(0, .61, .72, .12),
         lamps_front=[(-.51, .61, .24, .13), (.51, .61, .24, .13)],
         lamps_rear=[(-.57, .70, .20, .20), (.57, .70, .20, .20)], axles=(1.175, -1.175)),
    dict(id='perua', name='Perua', L=4.15, W=1.62, H=1.44, wheel='carro', wi=.13, wr=.29, sill=.19,
         share=2, cruise=11., bus=False, variants=[('bege', 'paint-bege'), ('cinza', 'paint-cinza')],
         deck=[(-2.075, .88), (-2.00, .91), (.95, .91), (1.75, .83), (2.00, .77), (2.075, .71)],
         cabin=dict(base=(-2.02, 1.05), roof=(-1.78, .28), tuck=(.075, .18),
                    side=((.05, .33, .10, .93), (.37, .60, .10, .93), (.64, .90, .10, .93)), front=_PANE, rear=_PANE),
         bands=[(.50, .545, 'preto')], seams=[.92, -.05, -.92], handles=[(.08, .80), (-.80, .80)], mirror=(.74, .98),
         bumper=(.27, .45), plate=(.62, .36), grille=(0, .61, .74, .13),
         lamps_front=[(-.53, .61, .26, .13), (.53, .61, .26, .13)],
         lamps_rear=[(-.63, .70, .13, .26), (.63, .70, .13, .26)], axles=(1.275, -1.275)),
    dict(id='furgao', name='Furgão', L=4.45, W=1.72, H=1.95, wheel='carro', wi=.13, wr=.29, sill=.21,
         share=1, cruise=10., bus=False, variants=[('branco', 'paint-branco-gelo')],
         deck=[(-2.225, 1.08), (-2.15, 1.12), (2.13, 1.12), (2.225, 1.06)],
         cabin=dict(base=(-2.18, 2.15), roof=(-2.08, 1.78), tuck=(.055, .11),
                    side=((.73, .945, .06, .72),), front=((.05, .95, .06, .80),),
                    rear=((.08, .47, .10, .70), (.53, .92, .10, .70))),
         bands=[(.52, .57, 'preto')], seams=[1.06, .10, -1.05], handles=[(1.18, .98), (-.02, .98)], mirror=(1.88, 1.22),
         bumper=(.27, .45), plate=(.70, .60), grille=(0, .78, .62, .10),
         lamps_front=[(-.56, .78, .24, .18), (.56, .78, .24, .18)],
         lamps_rear=[(-.68, .82, .11, .30), (.68, .82, .11, .30)], axles=(1.35, -1.35)),
    dict(id='picape', name='Picape', L=4.40, W=1.65, H=1.50, wheel='carro', wi=.13, wr=.29, sill=.21,
         share=1, cruise=11., bus=False, bed=(-2.13, -.18), variants=[('grafite', 'paint-grafite')],
         deck=[(-2.20, .92), (-2.15, .94), (1.10, .93), (1.90, .87), (2.13, .82), (2.20, .76)],
         cabin=dict(base=(-.10, 1.22), roof=(.04, .52), tuck=(.075, .18),
                    side=((.10, .84, .10, .92),), front=_PANE, rear=((.10, .90, .20, .88),)),
         bands=[(.50, .54, 'preto')], seams=[1.06, .02], handles=[(.16, .82)], mirror=(.90, 1.00),
         bumper=(.30, .48), plate=(.62, .39), grille=(0, .66, .76, .16),
         lamps_front=[(-.55, .66, .24, .16), (.55, .66, .24, .16)],
         lamps_rear=[(-.65, .72, .11, .24), (.65, .72, .11, .24)], axles=(1.30, -1.30)),
    dict(id='onibus', name='Ônibus', L=9.60, W=2.45, H=3.05, wheel='onibus', wi=.16, wr=.46, gap=.07, sill=.36, tall=1.7,
         share=1, cruise=8., bus=True, variants=[('bege', 'paint-bege')],
         deck=[(-4.80, 1.32), (-4.70, 1.36), (4.70, 1.36), (4.80, 1.30)],
         cabin=dict(base=(-4.76, 4.76), roof=(-4.68, 4.58), tuck=(.055, .085),
                    side=tuple((.025 + k * .1205, .025 + k * .1205 + .108, .10, .66) for k in range(8)),
                    right=tuple((.025 + k * .1205, .025 + k * .1205 + .108, .10, .66) for k in (0, 1, 2, 4, 5, 6)),
                    front=((.05, .495, .03, .74), (.505, .95, .03, .74)), rear=((.12, .88, .18, .62),)),
         bands=[(.93, 1.14, 'paint-verde-escuro'), (1.17, 1.21, 'paint-verde-escuro')], seams=[], handles=[],
         doors=((3.72, 4.52), (-1.06, .04)), mirror=(4.62, 2.05),
         bumper=(.36, .62), plate=(.90, .49), grille=(0, .88, .0, .0),
         lamps_front=[(-.86, .86, .26, .18), (.86, .86, .26, .18)],
         lamps_rear=[(-.94, .92, .20, .30), (.94, .92, .20, .30)], axles=(3.1, -3.0)),
]


def _vehicle_spec(spec):
    return dict(spec)


def build_all(only):
    car_dir = project.MODELS / 'Props' / 'Veiculos'
    street_dir = project.MODELS / 'Props' / 'Rua'
    specs = [_vehicle_spec(v) for v in VEHICLES]
    jobs = []
    for spec in specs:
        for variant, paint in spec['variants']:
            jobs.append((f"{spec['id']}-{variant}", car_dir / f"{spec['id']}-{variant}.glb",
                         lambda s=spec, v=variant, p=paint: vehicle_objects(s, v, p)))
        jobs.append((f"{spec['id']}-farois", car_dir / f"{spec['id']}-farois.glb",
                     lambda s=spec: [lamp_object(s, False)]))
        jobs.append((f"{spec['id']}-freio", car_dir / f"{spec['id']}-freio.glb",
                     lambda s=spec: [lamp_object(s, True)]))
    jobs += [
        ('roda-carro', car_dir / 'roda-carro.glb', lambda: [wheel_object('carro')]),
        ('roda-onibus', car_dir / 'roda-onibus.glb', lambda: [wheel_object('onibus')]),
        ('guarda-chuva-preto', street_dir / 'guarda-chuva-preto.glb',
         lambda: [umbrella_object('guarda-chuva-preto', 'preto')]),
        ('guarda-chuva-xadrez', street_dir / 'guarda-chuva-xadrez.glb',
         lambda: [umbrella_object('guarda-chuva-xadrez', 'tecido-xadrez')]),
        ('guarda-chuva-vinho', street_dir / 'guarda-chuva-vinho.glb',
         lambda: [umbrella_object('guarda-chuva-vinho', 'tecido-vinho')]),
        ('vao-porta', street_dir / 'vao-porta.glb', lambda: [portal_object()]),
        ('folha-porta', street_dir / 'folha-porta.glb', lambda: [leaf_object()]),
        ('loja-aberta', street_dir / 'loja-aberta.glb', lambda: [shop_object()]),
    ]
    for name, path, make in jobs:
        if only and name not in only:
            continue
        reset_scene()
        objects = make()
        export(path, objects)
        shown = path.relative_to(project.ROOT) if path.is_relative_to(project.ROOT) else path
        print(f'gerado: {shown}')
    if not only:
        write_catalog(specs)


def write_catalog(specs):
    vehicles = []
    for spec in specs:
        vehicles.append({
            'id': spec['id'],
            'name': spec['name'],
            'bodies': [f"Props/Veiculos/{spec['id']}-{v}.glb" for v, _ in spec['variants']],
            'wheel': f"Props/Veiculos/roda-{spec['wheel']}.glb",
            'lamps': f"Props/Veiculos/{spec['id']}-farois.glb",
            'brakes': f"Props/Veiculos/{spec['id']}-freio.glb",
            'size': [spec['W'], spec['H'], spec['L']],
            'axles': [spec['axles'][0], spec['axles'][1]],
            'track': round(2 * (spec['W'] / 2 - spec['wi']), 3),
            'radius': spec['wr'],
            'cruise': spec['cruise'],
            'bus': spec['bus'],
            'share': spec['share'],
        })
    catalog = {
        'vehicles': vehicles,
        'umbrellas': ['Props/Rua/guarda-chuva-preto.glb', 'Props/Rua/guarda-chuva-xadrez.glb',
                      'Props/Rua/guarda-chuva-vinho.glb'],
        'portal': 'Props/Rua/vao-porta.glb',
        'leaf': 'Props/Rua/folha-porta.glb',
        'shop': 'Props/Rua/loja-aberta.glb',
    }
    CATALOG.write_text(json.dumps(catalog, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')


def main():
    argv = sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else []
    parser = argparse.ArgumentParser()
    parser.add_argument('--only', default='')
    args = parser.parse_args(argv)
    only = {name for name in args.only.split(',') if name}
    build_all(only)


if __name__ == '__main__':
    main()
