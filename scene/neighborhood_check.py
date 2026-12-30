"""Publica, atravessa e mede o bairro oficial intacto e com uma ruptura preparada em A."""
import argparse
from hashlib import sha256
import json
import math
import os
from pathlib import Path
import shlex
import struct
import subprocess
import sys
from time import perf_counter

# Os únicos arquivos gerados por esta CLI devem ficar em --output.
sys.dont_write_bytecode = True

import project
from host import DAYLIGHT, ENGINE_EXE, LAUNCH

SCENE = Path(__file__).resolve().parent
ROOT = SCENE.parents[1]
BUILD = SCENE.parent / 'build'
IMPACT = dict(id='A/wall/sala/north', x=-1.73, z=-.73, height=1.58, pd=5, radius=.66, side=-1)
RESOLUTION = (1920, 1080)
ZONE = struct.Struct('<5f48s')
BATCH = struct.Struct('<6f4I')
NAVIGATION = struct.Struct('<4s2I')
DETAIL_BATCH = 4
# Bytes por amostra da grade: 1 = altura f32; 3 = altura f32 mais seis índices e seis pesos u8 (16 bytes).
SAMPLE_BYTES = {1: 4, 3: 16}
PROOFS = ('início em A', 'porta A acionada', 'porta A aberta', 'saída de A', 'portão A cruzado',
          'entrada na rua', 'rua entre os lotes', 'rua atravessada', 'portão B cruzado',
          'porta B acionada', 'porta B aberta', 'destino em B')


def require(condition, message):
    if not condition:
        raise ValueError(message)


def load(path):
    return json.loads(path.read_bytes())


def read_struct(stream, fmt):
    return fmt.unpack(stream.read(fmt.size))


def studio_block(path):
    length = struct.Struct('<I')
    with path.open('rb') as stream:
        size, = read_struct(stream, length)
        data = json.loads(stream.read(size))
        payload, = read_struct(stream, length)
        stream.seek(payload, 1)
        if 'regional' in data:
            sectors, = read_struct(stream, length)
            region = data['regional']
            import world_delta
            require(sectors == world_delta.prefix_size(region), f'Setores regionais truncados: {path}')
            stream.seek(sectors, 1)
        if 'height_grid' not in data:
            require(stream.tell() == path.stat().st_size, f'Studio truncado: {path}')
        else:
            grid = data['height_grid']
            require(grid.get('format') in SAMPLE_BYTES, f'Formato de grade desconhecido: {path}')
            heights_bytes, = read_struct(stream, length)
            sample = SAMPLE_BYTES[grid['format']]
            require(heights_bytes == sample * (grid['nx'] + 1) * (grid['nz'] + 1), f'Studio truncado: {path}')
            require(stream.tell() + heights_bytes == path.stat().st_size, f'Studio truncado: {path}')
    return data


def in_rect(points, low, high, margin=0):
    return ((points >= low - margin) & (points <= high + margin)).all(axis=-1)


def intersections(triangles, point, axis, span):
    """Interseções do eixo normal com triângulos publicados, por coordenadas baricêntricas."""
    import numpy as np

    other = [i for i in range(3) if i != axis]
    plane = triangles[:, :, other]
    mask = in_rect(point, plane.min(axis=1), plane.max(axis=1), 1e-6)
    plane = plane[mask]
    start = plane[:, 0]
    u, v = plane[:, 1] - start, plane[:, 2] - start
    d = point - start
    det = u[:, 0]*v[:, 1] - u[:, 1]*v[:, 0]
    valid = abs(det) > 1e-8
    weights_u = (d[:, 0]*v[:, 1] - d[:, 1]*v[:, 0])[valid] / det[valid]
    weights_v = (u[:, 0]*d[:, 1] - u[:, 1]*d[:, 0])[valid] / det[valid]
    normal = triangles[mask, :, axis][valid]
    depth = normal[:, 0] + weights_u*(normal[:, 1] - normal[:, 0]) + weights_v*(normal[:, 2] - normal[:, 0])
    hits = ((weights_u >= -1e-6) & (weights_v >= -1e-6) & (weights_u + weights_v <= 1 + 1e-6) &
            (depth >= span[0]) & (depth <= span[1]))
    return np.unique(depth[hits].round(5)).tolist()


def colliders_at(bodies, x, height, z):
    delta_x, delta_z = x - bodies[:, 0], z - bodies[:, 1]
    u, v = bodies[:, 4], bodies[:, 5]
    return ((abs(delta_x*u + delta_z*v) <= bodies[:, 2]) & (abs(delta_z*u - delta_x*v) <= bodies[:, 3]) &
            (bodies[:, 6] < height) & (height < bodies[:, 7])).nonzero()[0].tolist()


def inspect_package(path, buildings):
    import numpy as np
    import bake
    import grounds

    index = load(path.with_suffix('.edit.json'))
    studio = studio_block(path.with_suffix('.studio'))
    baked = load(path.with_suffix('.report.json'))
    size = path.stat().st_size
    require(index['bytes'] == baked['bytes'] == size, f'Tamanhos publicados divergem: {path}')

    with path.open('rb') as stream:
        header = read_struct(stream, bake.HEADER)
        magic, vertex_count, index_count, opaque_count, layers, resolution = header[:6]
        body_count, batch_count, gx, gy, gz, resident, doors, _, zone_count = header[25:34]
        require(magic == bake.MAGIC and 0 < opaque_count < index_count and opaque_count % 3 == index_count % 3 == 0
                and len(index['layers']) == layers and studio['layers'] == index['layers']
                and resolution == bake.LAYER_SIZE and 1 < doors <= 30 and body_count >= doors + 4,
                f'Cabeçalho/atlas VG10 inválido: {path}')
        stream.seek((9 + 4)*4, os.SEEK_CUR)  # Pistas e lance legado de A.
        zones = {}
        for _ in range(zone_count):
            *rect, name = read_struct(stream, ZONE)
            zones[name.split(b'\0', 1)[0].decode()] = rect
        bodies = np.fromfile(stream, '<f4', body_count*8).reshape(-1, 8)
        batches = [read_struct(stream, BATCH) for _ in range(batch_count)]
        nav_magic, slab_count, flight_count = read_struct(stream, NAVIGATION)
        require(nav_magic == b'NAV1', f'Navegação NAV1 ausente: {path}')
        slabs = np.fromfile(stream, '<f4', slab_count*6).reshape(-1, 6)
        flights = np.fromfile(stream, '<f4', flight_count*5).reshape(-1, 5)
        tail = (2*(layers*bake.LAYER_BYTES + (layers-resident)*bake.THUMBNAIL_BYTES) + 24*gx*gy*gz*4 +
                3*bake.texture_bytes(*bake.PANORAMA_SIZE))
        require(stream.tell() + vertex_count*bake.VERTEX_SIZE + index_count*4 + tail == size,
                f'Layout VG10 incompatível: {path}')
        vertices = np.fromfile(stream, np.uint8, vertex_count*bake.VERTEX_SIZE).reshape(-1, bake.VERTEX_SIZE)
        indices = np.fromfile(stream, '<u4', index_count).reshape(-1, 3)
    require(indices.size and int(indices.max()) < len(vertices), f'Índices VG10 inválidos: {path}')
    xyz = vertices[:, :12].view('<f4')
    opaque = indices[:opaque_count//3]
    batch_ranges = []
    for number, (*bounds, end, motion, layer, flags) in enumerate(batches):
        start = batch_ranges[-1][1] if batch_ranges else 0
        require(start < end//3 <= len(opaque) and end % 3 == 0 and layer < layers,
                f'Lote VG10 inválido: {path} lote {number}')
        batch_ranges.append((start, end//3, motion, index['layers'][layer], flags, np.asarray(bounds)))
    require(batch_ranges and batch_ranges[-1][1] == len(opaque), f'Lotes incompletos: {path}')

    def draw_proof(low, high, *, scenery_height=None):
        digest = sha256()
        count, tris, base_tris, static = 0, 0, 0, True
        materials = set()
        for start, end, motion, material, flags, bounds in batch_ranges:
            center, half = bounds[:3][[0, 2]], bounds[3:][[0, 2]]
            if not (in_rect(center - half, low, high, .002) and in_rect(center + half, low, high, .002)):
                continue
            rows = vertices[opaque[start:end]]
            # Posição, normal, UV e AO; o bake de luz e as numerações globais não são geometria.
            digest.update(struct.pack('<4I', end - start, motion, flags, len(material.encode())))
            digest.update(material.encode())
            digest.update(rows[:, :, :32].tobytes())
            digest.update(rows[:, :, 36:40].tobytes())
            static &= motion == 0 and not rows[:, :, 55].any()
            count += 1
            tris += end - start
            materials.add(material)
            if not flags & DETAIL_BATCH:
                base_tris += end - start
            if scenery_height is not None:
                points = xyz[opaque[start:end]]
                # Desconsidere a base e o beiral do invólucro ao procurar superfícies internas.
                center = points.mean(axis=1)
                inner = in_rect(center[:, [0, 2]], low + .6, high - .6)
                require(not (inner & (center[:, 1] > .35) & (center[:, 1] < scenery_height - .12)).any(),
                        f'Malha de cenário com conteúdo no interior em {low}–{high}: {path}')
        return dict(sha256=digest.hexdigest(), batches=count, triangles=tris, base_triangles=base_tris,
                    static=bool(static), materials=sorted(materials))

    def rooms(root):
        return {name: rect for name, rect in zones.items() if name.startswith(root+'/')}

    def bounds_of(root):
        x, _, z = buildings[root]['position']
        if 'size' in buildings[root]:
            w, _, d = buildings[root]['size']
            return np.array([x-w/2, z-d/2]), np.array([x+w/2, z+d/2])
        return np.array([x+grounds._LOT_LEFT, z+grounds._STREET]), np.array([x+grounds._LOT_RIGHT, z+grounds._BACK])

    door_geometry, homologous, scenery = {}, {}, {}
    for root in ('A', 'B'):
        ox, _, oz = buildings[root]['position']
        low, high = bounds_of(root)
        inside = rooms(root)
        require(root+'/entrada' in inside, f'Entrada de {root} ausente em {path}')
        door_ids = np.flatnonzero(in_rect(bodies[:doors, :2], low, high)).tolist()
        entry = [i for i in door_ids if abs(bodies[i, 0]-ox-4.03) < .05 and abs(bodies[i, 1]-oz+.73) < .15]
        require(len(entry) == 1 and any(row[2] == entry[0]+1 for row in batch_ranges),
                f'Folha articulada de entrada não publicada para {root}: {path}')
        door_geometry[root] = dict(entry=entry[0], ids=door_ids, batch_motion=entry[0]+1)
        x, y, z = IMPACT['x'] + ox, IMPACT['height'], IMPACT['z'] + oz
        wall_span = (z-.22, z+.22)
        # Conte a superfície opaca e os colisores no mesmo ponto das duas peças homólogas.
        homologous[root] = dict(point_xyz=[x, y, z], surfaces_z=intersections(xyz[opaque], (x, y), 2, wall_span),
                                colliders=colliders_at(bodies, x, y, z))
        gate = [root, ox+4.03, grounds._STREET+oz+.09]
        require(not colliders_at(bodies, gate[1], .4, gate[2]), f'Vão do portão {gate[0]} não está livre: {path}')
    require(not (set(door_geometry['A']['ids']) & set(door_geometry['B']['ids'])) and
            sum(len(item['ids']) for item in door_geometry.values()) == doors,
            f'Índices de folhas com sobreposição ou fora dos lotes: {path}')

    b_low, b_high = bounds_of('B')
    glass = indices[len(opaque):]
    glass_xyz = xyz[glass][:, :, [0, 2]]
    b_glass = glass[in_rect(glass_xyz, b_low, b_high).all(axis=1)]
    b_objects = [item for item in index['objects'] if item['path'].startswith('B/')]
    house_b = dict(opaque=draw_proof(b_low, b_high), glass_triangles=len(b_glass),
                   glass_sha256=sha256(vertices[b_glass][:, :, :36].tobytes()).hexdigest(), zones=rooms('B'),
                   bodies=bodies[in_rect(bodies[:, :2], b_low, b_high)].tolist(),
                   slabs=slabs[in_rect(slabs[:, :2], b_low, b_high)].tolist(),
                   flights=flights[in_rect(flights[:, [0, 2]], b_low, b_high)].tolist(),
                   entities={k: v for k, v in studio['entities'].items() if k.startswith('B/')},
                   objects=[{k: item[k] for k in ('path', 'pose', 'count', 'vertices', 'bodies')} for item in b_objects])
    require(house_b['opaque']['triangles'] and len(b_glass) and house_b['slabs'] and house_b['flights'] and b_objects,
            f'Conteúdo jogável da casa B incompleto: {path}')

    for root in 'CDEFGH':
        low, high = bounds_of(root)
        s = draw_proof(low-.34, high+.34, scenery_height=buildings[root]['size'][1])
        prefix = root+'/'
        hull = in_rect(bodies[:, :2], low, high, .34)
        require(s['static'] and s['base_triangles'] and
                {'procedural: frame_recess', 'procedural: frame_walnut'} <= set(s['materials']),
                f'Fachada sem painéis estáticos: {root} em {path}')
        require(not (hull.any() or rooms(root) or in_rect(slabs[:, :2], low, high).any() or
                     in_rect(flights[:, [0, 2]], low, high).any() or
                     in_rect(glass_xyz, low, high, .34).all(axis=1).any() or
                     any(k.startswith(prefix) for k in studio['entities']) or
                     any(item['path'].startswith(prefix) for item in index['objects'])),
                f'Fachada com conteúdo jogável ou vidro independente: {root} em {path}')
        scenery[root] = dict(s, zones=0, slabs=0, flights=0, bodies=0, fractures=0)

    street_layer = f'procedural: {grounds._EARTH}'
    street_batches = [opaque[start:end] for start, end, motion, material, _, _ in batch_ranges
                      if not motion and material == street_layer]
    require(street_batches, f'Material viário ausente: {path}')
    street = np.concatenate(street_batches)
    road = {str(x): intersections(xyz[street], (x, -10.), 1, (-.029, -.027)) for x in (4.03, 14.5, 28.03)}
    require(all(road.values()), f'Faixa viária do percurso ausente na geometria publicada: {path}')

    fragments = studio['fragments']
    material_counts = {}
    for fragment in fragments:
        require(fragment['boxes'], f'Fragmento vazio no Studio: {path}')
        for box in fragment['boxes']:
            x, y, z = box['center']
            require(abs(x-IMPACT['x']) <= IMPACT['radius'] and abs(y-IMPACT['height']) <= IMPACT['radius'] and
                    abs(z-IMPACT['z']) < .22 and all(d > 0 for d in box['size']) and 0 <= box['layer'] < layers,
                    f'Fragmento fora da ruptura localizada em A ou inválido: {box}')
            label = index['layers'][box['layer']]
            material_counts[label] = material_counts.get(label, 0) + 1
    return dict(vig8=dict(bytes=size, vertices=vertex_count, triangles=index_count//3, doors=doors,
                          bodies=body_count, batches=batch_count, grid=[gx, gy, gz], layers=layers,
                          atlas_resolution=[resolution, resolution]),
                doors=door_geometry, wall=homologous, B=house_b, scenery=scenery, road=road,
                fragments=dict(count=len(fragments), boxes_by_atlas_layer=material_counts,
                               bounds='localizados no furo de A'), bake_report=baked)


def compare_packages(before, after):
    a0, a1 = before['wall']['A'], after['wall']['A']
    b0, b1 = before['wall']['B'], after['wall']['B']
    an_intact_wall = lambda wall: len(wall['surfaces_z']) >= 2 and bool(wall['colliders'])
    require(an_intact_wall(a0) and not (a1['surfaces_z'] or a1['colliders']),
            'O ponto de impacto em A não passou de parede sólida a rombo na malha e na colisão')
    # Índices globais de colisores podem mudar com os recortes de A; o conteúdo de B não pode.
    require(an_intact_wall(b0) and an_intact_wall(b1) and a0['surfaces_z'] == b0['surfaces_z'] == b1['surfaces_z'] and
            before['B'] == after['B'],
            'A geometria, os colisores, a navegação ou os objetos de B mudaram com o impacto em A')
    require(before['scenery'] == after['scenery'], 'As fachadas C–H mudaram com o impacto em A')
    require(before['doors'] == after['doors'], 'O impacto alterou os índices das portas dos lotes')
    require(before['road'] == after['road'], 'A faixa viária mudou com o impacto em A')
    require(before['fragments']['count'] == 0 and after['fragments']['count'] > 0 and
            after['fragments']['boxes_by_atlas_layer'].get('procedural: limewash', 0) > 0,
            'Os fragmentos localizados não demonstram a ruptura da alvenaria com a camada real de cal')
    return dict(A=dict(intact=a0, damaged=a1, fragments=after['fragments']),
                B=dict(intact=b0, after_impact=b1, opaque=before['B']['opaque'],
                       glass_triangles=before['B']['glass_triangles'], glass_sha256=before['B']['glass_sha256'],
                       zones=len(before['B']['zones']), colliders=len(before['B']['bodies']),
                       slabs=len(before['B']['slabs']), flights=len(before['B']['flights']),
                       studio_entities=len(before['B']['entities']), objects=len(before['B']['objects'])),
                scenery=before['scenery'], doors=before['doors'], road=before['road'])


def invoke(entry, *options, log, replay_dir=None):
    package = entry['package']
    argv = [*LAUNCH, '--package', package, *map(str, options), '--no-hud']
    variables = {'VIGILIA_REPLAY_OUTPUT': str(replay_dir)} if replay_dir is not None else {}
    command = ' '.join(f'{name}={shlex.quote(value)}' for name, value in variables.items())
    command = f'{command} {shlex.join(argv)}'.lstrip()
    entry['commands'].append(dict(cwd=str(ROOT), command=command, log=str(log)))
    print(command, file=sys.stderr, flush=True)
    with log.open('w', encoding='utf-8') as stream:
        stream.write(f'{command}\n\n')
        stream.flush()
        start = perf_counter()
        result = subprocess.run(argv, cwd=ROOT, env=os.environ | variables, stdout=stream,
                                stderr=subprocess.STDOUT, timeout=600, check=False)
        elapsed = perf_counter() - start
    entry['commands'][-1].update(exit_code=result.returncode, wall_seconds=elapsed)
    require(result.returncode == 0, f'Engine encerrou com código {result.returncode}; consulte {log}')
    return elapsed


def replay(entry, base, package_info, validation):
    from PIL import Image

    directory = base / 'replay'
    options = ['--validation'] if validation else []
    seconds = invoke(entry, '--scenario', 'bairro', *options, log=base/'replay.log', replay_dir=directory)
    path = directory / 'relatorio.json'
    raw = load(path)
    require(raw['ok'] is True and raw['cenario'] == 'bairro' and raw['frequencia_hz'] == 60 and
            raw['zona_inicial'] == 'A/entrada' and raw['zona_final'] == 'B/entrada', f'Replay inválido: {path}')
    proofs, checkpoints = raw['provas'], raw['marcos']
    expected = ('ruptura', *PROOFS[1:])
    require(tuple(item['marco'] for item in checkpoints) == expected and set(proofs) == set(PROOFS),
            f'Marcos/provas ausentes, extras ou fora de ordem: {path}')
    last = 0
    for proof, checkpoint in zip(PROOFS, checkpoints, strict=True):
        observed = proofs[proof]
        require(observed['ok'] is True and last < observed['quadro'] == checkpoint['quadro'] and
                observed['zona'] == checkpoint['zona'], f'Marco {proof} não provado: {path}')
        last = checkpoint['quadro']
        png = Path(checkpoint['png']).resolve()
        require(png.parent == directory and png.name == f'quadro-{last}.png', f'Captura inesperada: {png}')
        with Image.open(png) as image:
            require(image.format == 'PNG' and image.size == RESOLUTION, f'Captura inválida ou fora de 1080p: {png}')
            image.verify()
    require(last == raw['quadros'], f'Último marco não corresponde ao fim da travessia: {path}')
    door_ids = {key: item['entry'] for key, item in package_info['doors'].items()}
    require(raw['portas_entrada'] == door_ids, f'Portas acionadas não correspondem ao pacote: {path}')
    state_a, state_b = proofs['porta A acionada'], proofs['porta B acionada']
    a, b = 1 << door_ids['A'], 1 << door_ids['B']
    require(state_a['entrada_E'] and state_a['mascara_anterior'] == 0 and state_a['mascara_solicitada'] == a and
            state_a['mascara_fechada'] & b and state_b['entrada_E'] and state_b['mascara_anterior'] == a and
            state_b['mascara_solicitada'] == a | b and proofs['destino em B']['mascara_aberta'] == a | b,
            f'Transições isoladas das folhas por E ausentes: {path}')
    return dict(report=str(path), simulation_frames=last, simulation_seconds=last/raw['frequencia_hz'],
                process_seconds=seconds, rupture_camera=raw['camera_ruptura'], overview_camera=raw['camera_bairro'],
                checkpoints=checkpoints, proofs=proofs)


def profile(entry, base, package_info):
    raw = base / 'perfil.txt'
    invoke(entry, '--benchmark', '--profile', raw, '--period', 'day', '--weather', 'dry', log=base/'perfil.log')
    runs, batch_counts = [], []
    with raw.open(encoding='utf-8') as stream:
        for line in stream:
            if line.startswith('{'):
                runs.append(json.loads(line))
                batch_counts.append(0)
            else:
                *counts, pixels = line.split()
                require(runs and len(counts) == 5 and all(int(value) >= 0 for value in counts) and
                        math.isfinite(float(pixels)), f'Amostra de lote inválida: {raw}')
                batch_counts[-1] += 1
    require([run['flashlight'] for run in runs] == [False, True] and all(n > 0 for n in batch_counts),
            f'Perfil sem as duas medições e registros por lote: {raw}')
    for run in runs:
        require((run['width'], run['height']) == RESOLUTION and run['frames'] > 0 and
                all(math.isfinite(run[key]) and run[key] > 0 for key in ('fps', 'low', 'gpu_ms', 'vram_mib', 'rss_mib')) and
                run['physics']['bodies'] >= package_info['vig8']['bodies'] and
                run['physics']['doors'] == package_info['vig8']['doors'] and
                run['timing']['p95_ms'] > 0 and run['cpu_ms']['exploration'] > 0,
                f'Perfil 1080p ou custos de gameplay ausentes: {raw}')
    return dict(raw=str(raw), runs=runs, batch_samples=batch_counts,
                scope='Benchmark nativo 1080p com Exploration e áudio em repouso na câmera padrão; não é o replay nem o quadro da ruptura.')


def compare_presentations(before, after):
    from PIL import Image, ImageChops

    require(before['rupture_camera'] == after['rupture_camera'] and before['overview_camera'] == after['overview_camera'],
            'As câmeras de evidência não correspondem entre os pacotes')
    camera = before['rupture_camera']
    require(camera['tempo_s'] == 0 and camera['exposicao'] == 1 and camera['exposicao_automatica'] is False and
            camera['clima'] == 'dry' and camera['periodo'] == 'day', 'Condições da comparação de ruptura mudaram')
    paths = [item['checkpoints'][0]['png'] for item in (before, after)]
    w, h = RESOLUTION
    crop = (w//2-w//12, h//2-h//12, w//2+w//12, h//2+h//12)
    with Image.open(paths[0]) as intact, Image.open(paths[1]) as damaged:
        delta = ImageChops.difference(intact.convert('RGB').crop(crop), damaged.convert('RGB').crop(crop))
    require(delta.getbbox(), 'As vistas comparáveis não mudaram no centro do impacto')
    return dict(camera=camera, png_intact=paths[0], png_damaged=paths[1], analyzed_crop=crop,
                changed_bbox_in_crop=delta.getbbox())


def source_digests(paths):
    return {str(path): sha256(path.read_bytes()).hexdigest() for path in paths}


def ready_library():
    executable, library = BUILD / ENGINE_EXE, BUILD / DAYLIGHT
    require(executable.is_file() and os.access(executable, os.X_OK) and library.is_file(),
            'Prepare a engine e libdaylight com ./engine/run build antes de rodar a prova')
    return library


def run(output, validation):
    output = output.resolve()
    library = ready_library()
    output.mkdir(parents=True, exist_ok=True)
    require(not any(output.iterdir()), f'O diretório de saída deve estar vazio: {output}')
    district_path = project.DISTRICT
    report_path = output / 'relatorio.json'
    report = dict(ok=False, district=str(district_path), impact=IMPACT, resolution=RESOLUTION, variants={},
                  runtime_rupture=dict(measured=False, frame_ms=None,
                                       reason='Dano e fragmentos foram preparados por neighborhood.build, antes do gameplay.'))
    command = ['python3', 'engine/scene/neighborhood_check.py', '--output', str(output)]
    if validation:
        command.append('--validation')
    report['reproduction'] = dict(cwd=str(ROOT), command=shlex.join(command), output_must_be_empty=True)
    report['preparation_scope'] = 'Tempo de neighborhood.build, incluindo publicação e cache de bake compartilhado.'
    try:
        import bake
        import neighborhood

        bake.CACHE_DIR = output / 'cache'
        buildings = {row['id']: row for row in load(district_path)['buildings']}
        require(set(buildings) == set('ABCDEFGH') and
                all(item['classification'] == ('playable' if name in 'AB' else 'scenery')
                    for name, item in buildings.items()), 'O bairro oficial requer A/B jogáveis e C–H cenário')
        sources = {district_path, SCENE/'scene.json', *(district_path.parent/item['plan'] for item in buildings.values() if 'plan' in item)}
        original = source_digests(sorted(sources))
        inspected = {}
        for name, impacts in (('intacto', []), ('ruptura', [IMPACT])):
            package = output/name/'bairro.vig'
            entry = report['variants'][name] = dict(package=str(package), commands=[])
            start = perf_counter()
            neighborhood.build(district_path, impacts, package, library)
            entry['preparation_seconds'] = perf_counter() - start
            info = inspected[name] = inspect_package(package, buildings)
            entry['vig8'], entry['bake_report'] = info['vig8'], info['bake_report']
        report['publication_proofs'] = compare_packages(inspected['intacto'], inspected['ruptura'])
        ready_library()  # O launcher não deve compilar automaticamente após o bake.
        for name, entry in report['variants'].items():
            base = output / name
            entry['replay'] = replay(entry, base, inspected[name], validation)
            entry['benchmark'] = profile(entry, base, inspected[name])
        intact, damaged = (report['variants'][name] for name in ('intacto', 'ruptura'))
        report['rupture_comparison'] = compare_presentations(intact['replay'], damaged['replay'])
        identity = ('version', 'adapter', 'width', 'height', 'present_mode')
        for a, b in zip(intact['benchmark']['runs'], damaged['benchmark']['runs'], strict=True):
            require(all(a[key] == b[key] for key in identity), 'Perfis dos pacotes não são comparáveis')
        require(source_digests(sorted(sources)) == original, 'As fontes mudaram durante a prova')
        report['sources_sha256'] = original
        report['ok'] = True
    except (OSError, ValueError, RuntimeError, KeyError, TypeError, IndexError, struct.error, ImportError,
            subprocess.TimeoutExpired) as error:
        report['error'] = str(error)
        print(f'Prova do bairro: {error}', file=sys.stderr)
    finally:
        report_path.write_text(json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False)+'\n', encoding='utf-8')
        print(f'Relatório: {report_path}')
    return 0 if report['ok'] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument('--output', type=Path, required=True, help='Diretório vazio para pacotes, PNGs, logs e métricas')
    parser.add_argument('--validation', action='store_true', help='Ativa a validação Vulkan nos replays, não no benchmark')
    args = parser.parse_args()
    try:
        return run(args.output, args.validation)
    except (OSError, ValueError) as error:
        print(f'Prova do bairro: {error}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
