"""Publica os modelos originais da Casa dos Venn na biblioteca do Editor 3D."""
from copy import deepcopy
import json
from pathlib import Path
import struct

import project


PROJECT = Path(__file__).resolve().parents[2]
PROPS = Path(__file__).with_name('props')


def register(commands):
    parser = commands.add_parser('import', help='Importar os móveis da Unity sem posicioná-los na planta')
    parser.add_argument('--source', type=Path, default=PROJECT / 'unity' / 'Source',
                        help='pasta da extração contendo room.json')
    parser.add_argument('--plan', type=Path, default=None,
                        help='planta cuja biblioteca receberá os modelos')
    only = parser.add_mutually_exclusive_group()
    only.add_argument('--node', action='append', metavar='ID=NOME',
                      help='extrair só este objeto da cena, que não tem arquivo próprio; repetível')
    only.add_argument('--model', action='append', type=Path, metavar='ARQUIVO',
                      help='publicar um GLB próprio, sem ligação com a Unity; repetível')
    parser.set_defaults(handler=run)


def surfaces(source, room):
    """Lê as malhas de room.bin na ordem de room['materials'], em coordenadas do mundo."""
    import numpy as np

    raw = (source / 'room.bin').read_bytes()
    offset = 0

    def take(kind, count, width):
        nonlocal offset
        values = np.frombuffer(raw, kind, count * width, offset).reshape(-1, width)
        offset += values.nbytes
        return values

    for surface in room['materials']:
        count = int(take('<u4', 1, 1)[0, 0])
        points, normals, uv = take('<f4', count, 3), take('<f4', count, 3), take('<f4', count, 2)
        yield surface, points, normals, uv, take('<u4', int(take('<u4', 1, 1)[0, 0]), 1).ravel()
    if offset != len(raw):
        raise ValueError('room.bin não corresponde a room.json')


def extract(source, room, identifier, target):
    """Grava um objeto da cena como GLB, com o pivô na origem dele, apoiado na base."""
    import numpy as np

    import bake

    owner = next((i for i, node in enumerate(room['nodes']) if node['id'] == identifier), None)
    if owner is None:
        raise ValueError(f'Objeto ausente na extração: {identifier}')
    parts = []
    for surface, points, normals, uv, indices in surfaces(source, room):
        if surface['owner'] != owner:
            continue
        if surface.get('image') or surface.get('glb'):
            raise ValueError(f'{identifier}: objeto com textura ou arquivo próprio; importe o GLB original')
        if len(indices) % 3:
            # Fita de triângulos: a extração guarda os índices sem o tipo e sem normais.
            if normals.any():
                raise ValueError(f'{identifier}: malha sem triângulos')
            faces = np.stack([indices[:-2], indices[1:-1], indices[2:]], axis=1)
            faces[1::2] = faces[1::2, ::-1]
            a, b, c = points[faces].transpose(1, 0, 2)
            flat = np.cross(b-a, c-a)
            normals = np.zeros_like(points)
            for corner in faces.T:
                np.add.at(normals, corner, flat)
        else:
            faces = indices.reshape(-1, 3)
        parts.append((surface, points, normals, uv, faces))
    if not parts:
        raise ValueError(f'Objeto sem malha na extração: {identifier}')

    node = room['nodes'][owner]
    x, y, z, w = (node['rotation'][k] for k in 'xyzw')
    turn = np.array([[1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w)],
                     [2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w)],
                     [2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y)]])
    origin = np.array([node['position'][k] for k in 'xyz'])
    # Vetor-linha vezes a rotação é a inversa dela: do mundo para o objeto.
    local = [(points - origin) @ turn for _, points, *_ in parts]
    pivot = np.array([0., min(p[:, 1].min() for p in local), 0.])

    blob, views, accessors, materials, primitives = bytearray(), [], [], [], []

    def add(values, kind, component, usage, **limits):
        views.append(dict(buffer=0, byteOffset=len(blob), byteLength=values.nbytes, target=usage))
        blob.extend(values.tobytes())
        blob.extend(bytes(-len(blob) % 4))
        count = len(values) if kind != 'SCALAR' else values.size
        accessors.append(dict(bufferView=len(views)-1, componentType=component, count=count, type=kind, **limits))
        return len(accessors) - 1

    for (surface, _, normals, uv, faces), points in zip(parts, local):
        points = (points - pivot).astype('<f4')
        normals = normals @ turn
        length = np.linalg.norm(normals, axis=1, keepdims=True)
        if (length < 1e-6).any():
            raise ValueError(f'{identifier}: normal nula na extração')
        normals = (normals / length).astype('<f4')
        # O glTF usa a face anti-horária; a extração vem na ordem do Godot.
        a, b, c = points[faces].transpose(1, 0, 2)
        inward = np.einsum('ij,ij->i', np.cross(b-a, c-a), normals[faces].sum(axis=1)) < 0
        faces = np.where(inward[:, None], faces[:, ::-1], faces).astype('<u4')
        srgb = np.array([int(surface['color'][i:i+2], 16) / 255 for i in (0, 2, 4)])
        linear = np.where(srgb <= .04045, srgb / 12.92, ((srgb + .055) / 1.055) ** 2.4)
        materials.append(dict(name=surface['name'] or f'{identifier}-{len(materials)}',
                              doubleSided=surface['twoSided'],
                              pbrMetallicRoughness=dict(baseColorFactor=[*linear.tolist(), 1.],
                                                        metallicFactor=surface['metallic'],
                                                        roughnessFactor=surface['roughness'])))
        primitives.append(dict(attributes=dict(
            POSITION=add(points, 'VEC3', 5126, 34962, min=points.min(axis=0).tolist(), max=points.max(axis=0).tolist()),
            NORMAL=add(normals, 'VEC3', 5126, 34962), TEXCOORD_0=add(uv.astype('<f4'), 'VEC2', 5126, 34962)),
            indices=add(faces, 'SCALAR', 5125, 34963), material=len(materials)-1))

    document = json.dumps(dict(asset=dict(version='2.0', generator='UmbraCore import'), scene=0, scenes=[dict(nodes=[0])],
                               nodes=[dict(name=identifier, mesh=0)], meshes=[dict(name=identifier, primitives=primitives)],
                               materials=materials, accessors=accessors, bufferViews=views,
                               buffers=[dict(byteLength=len(blob))]), ensure_ascii=False).encode()
    document += b' ' * (-len(document) % 4)
    target.parent.mkdir(parents=True, exist_ok=True)
    with bake.staged(target) as file:
        file.write(struct.pack('<4sII', b'glTF', 2, 28 + len(document) + len(blob)))
        file.write(struct.pack('<I4s', len(document), b'JSON') + document)
        file.write(struct.pack('<I4s', len(blob), b'BIN\0') + blob)
        bake.replace(file, target)


def originals(room):
    """Arquivos GLB dos móveis da extração, por identificador na biblioteca."""
    # room.bin contém instâncias já transformadas e lotes combinados. O vínculo
    # glb preserva pivô, submateriais e os mapas ORM originais que Glb.material
    # empacota nos alfas de albedo e normal ao criar a instância no editor.
    paths = set()
    owners = set()
    for surface in room['materials']:
        if surface.get('glb'):
            paths.add(Path(surface['glb']))
            owners.add(surface['owner'])
    furniture = [node for i, node in enumerate(room['nodes'])
                 if node['kind'] == 'furniture' and i not in owners]
    if furniture or not paths:
        raise ValueError(f"Extração sem GLB para: {', '.join(node['id'] for node in furniture) or 'casa'}")
    models_dir = project.MODELS.resolve()
    result = {}
    for path in sorted(paths):
        source = (models_dir / path).resolve()
        if not source.is_relative_to(models_dir):
            raise ValueError(f'Origem fora do projeto: {path}')
        result['unity-' + path.stem] = source
    return result


def run(args):
    import editing
    import library
    import studio

    category = 'Projeto' if args.model else 'Unity'
    room = None if args.model else json.loads((args.source / 'room.json').read_text(encoding='utf-8'))
    if args.model:
        sources = {path.stem: path.resolve() for path in args.model}
    elif args.node:
        sources = {}
        for entry in args.node:
            identifier, _, name = entry.partition('=')
            if not identifier or not name or Path(name).name != name:
                raise ValueError(f'--node espera ID=NOME: {entry}')
            sources['unity-' + name] = PROPS / f'{name}.glb'
            extract(args.source, room, identifier, PROPS / f'{name}.glb')
    else:
        sources = originals(room)

    doc = editing.Document(args.plan or project.PLAN)
    before = studio.contents(doc.data)
    data = deepcopy(before)
    imports = data['imports']
    warnings = {}
    for key, source in sources.items():
        if key in imports and imports[key]['source'] != str(source):
            raise ValueError(f'Identificador de modelo já ocupado: {key}')
        model = library.import_model(doc.path, source, category)
        imports[key] = model
        if model.get('warnings'):
            warnings[key] = model['warnings']

    if data != before:
        proposal = doc.preview([], studio=data, token=studio.revision(doc))
        doc.publish('apply', proposal)
    return dict(ok=True, models=len(sources), changed=data != before, warnings=warnings)
