"""Impressão digital dos mapas de um projeto: malha, posição, colisão, navegação e materiais publicados.

capture SAIDA.json [--library LIBDAYLIGHT] [--map ARQUIVO ...]   prepara cada mapa com cache frio e grava os hashes
compare ANTES.json DEPOIS.json                                   lista o que mudou; sai com 1 se algo mudou

Passa pelo gerador real (`neighborhood.build`). Sem --library, só a luz e a compressão de texturas são
trocadas por zeros, e o hash dos materiais vem dos pixels antes da compressão. Nada é publicado no projeto.
"""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import resource
import struct
import sys
import tempfile
from time import perf_counter

sys.dont_write_bytecode = True
SCENE = Path(__file__).resolve().parents[1] / 'scene'
sys.path.insert(0, str(SCENE))


def _hash(data):
    return sha256(data).hexdigest()


def _file(path):
    with path.open('rb') as file:
        value = sha256()
        while block := file.read(1 << 22):
            value.update(block)
    return value.hexdigest()


def _vertices(np, bake, raw):
    """(geometria e atributos, luz) de um bloco de vértices do VG10."""
    rows = np.frombuffer(raw, np.uint8).reshape(-1, bake.VERTEX_SIZE)
    light = np.zeros(bake.VERTEX_SIZE, dtype=bool)
    for columns in bake.LIGHT_BYTES:
        light[columns] = True
    return _hash(rows[:, ~light].tobytes()), _hash(rows[:, light].tobytes())


def package(path):
    """Hashes por seção do VG10, sem a luz misturada à geometria."""
    import numpy as np
    import bake

    result = {}
    with path.open('rb') as file:
        raw = file.read(bake.HEADER.size)
        header = bake.HEADER.unpack(raw)
        vertices, indices, _, layers = header[1:5]
        bodies, batches, gx, gy, gz, resident, _, _, zones = header[25:34]
        result['cabecalho'] = _hash(raw)
        result['pistas_e_lance'] = _hash(file.read((9 + 4)*4))
        result['ambientes'] = _hash(file.read(zones*68))
        result['colisores'] = _hash(file.read(bodies*32))
        result['lotes'] = _hash(file.read(batches*40))
        head = file.read(12)
        magic, slabs, flights = struct.unpack('<4s2I', head)
        if magic != b'NAV1':
            raise ValueError(f'{path}: navegação NAV1 ausente')
        result['navegacao'] = _hash(head + file.read(slabs*24 + flights*20))
        # As tabelas de luz e de portas ficam entre a navegação e os vértices.
        tail = (vertices*bake.VERTEX_SIZE + indices*4 + 2*(resident*bake.LAYER_BYTES + (layers-resident)*bake.THUMBNAIL_BYTES)
                + 24*gx*gy*gz*4 + 3*bake.texture_bytes(*bake.PANORAMA_SIZE) + 2*(layers-resident)*bake.LAYER_BYTES)
        start = path.stat().st_size - tail
        result['volumes_e_portas'] = _hash(file.read(start-file.tell()))
        result['vertices'], result['luz_vertices'] = _vertices(np, bake, file.read(vertices*bake.VERTEX_SIZE))
        result['indices'] = _hash(file.read(indices*4))
        result['texturas_comprimidas'] = _hash(file.read(2*(resident*bake.LAYER_BYTES + (layers-resident)*bake.THUMBNAIL_BYTES)))
        result['luz_grade'] = _hash(file.read(24*gx*gy*gz*4))
    counts = dict(vertices=vertices, triangulos=indices//3, colisores=bodies, lotes=batches, ambientes=zones,
                  lajes=slabs, lances=flights, camadas=layers, bytes=path.stat().st_size)
    return counts, result


def exterior(path):
    """Hashes do SEC1/SEC2 por setor, família e faixa de distância."""
    import numpy as np
    import bake
    import sectors

    result, light = {}, sha256()
    with path.open('rb') as file:
        head = file.read(sectors.HEADER.size)
        magic, chunks, batches, _, families, _ = sectors.HEADER.unpack(head)
        directory = [sectors.FAMILY.unpack(file.read(sectors.FAMILY.size)) for _ in range(families)] if magic == b'SEC2' else []
        table = file.read(chunks*sectors.CHUNK.size)
        rows = file.read(batches*sectors.BATCH.size)
        triangles = points = 0
        for number in range(chunks):
            *bounds, sector, kind, vertices, indices, offset = sectors.CHUNK.unpack_from(table, number*sectors.CHUNK.size)
            if directory:
                i, j, domain, _ = directory[sector]
                label = f'{i},{j}/{domain}'
            else:
                i, j = struct.unpack('<2h', struct.pack('<I', sector))
                label = f'{i},{j}'
            file.seek(offset)
            shape, lit = _vertices(np, bake, file.read(vertices*bake.VERTEX_SIZE))
            result[f'{label}/{("base", "perto", "longe", "muito-longe", "horizonte")[kind]}'] = _hash(
                struct.pack('<8f', *bounds) + shape.encode() + file.read(indices*4))
            light.update(lit.encode())
            points += vertices
            triangles += indices//3
    counts = dict(blocos=chunks, lotes=batches, vertices=points, triangulos=triangles, bytes=path.stat().st_size)
    return counts, dict(lotes=_hash(rows), luz_vertices=light.hexdigest(), blocos=result)


def _without_light(bake, pixels):
    """Troca luz, panorama e compressão por zeros e guarda o hash dos pixels de cada material."""
    import numpy as np

    def solve(library, mesh, yard, solved, shadow_indices, panes, lighting, lamps, posts, reflectance, grid, *_):
        return np.zeros((4, 6, *grid[::-1]), dtype='<u4')

    def compress(cache, library, label, attr, image):
        height, width = image.shape[:2]
        if not label.startswith('vale: '):
            pixels.setdefault(f'{label} [{attr}]', set()).add(_hash(np.ascontiguousarray(image).tobytes()))
        return np.zeros(bake.texture_bytes(width, height), dtype=np.uint8)

    def valley(width, height, village=True):
        blank = np.zeros((height, width, 3), dtype=np.uint8)
        return blank, blank, blank, blank[..., 0]

    bake.solve_light, bake.compress, bake.valley = solve, compress, valley
    bake.diffuse_reflectance = lambda library, mesh, layers: np.zeros((len(mesh.vertices), 3), dtype='<f4')


def capture(output, library, names):
    import project
    work = project.BUILD
    work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.prova-', dir=work) as folder:
        folder = Path(folder)
        # Cache frio: um acerto de cache esconderia um gerador instável.
        os.environ['UMBRA_CACHE'] = str(folder / 'cache')
        project._load()['BUILD'] = folder / 'projeto'
        import bake
        import editing
        import neighborhood

        pixels, maps = {}, {}
        if library is None:
            _without_light(bake, pixels)
        for name in names or [project.DISTRICT.name]:
            source = project.SCENES / name
            before = _file(source)
            doc = editing.Document(source, neighborhood=True)
            primary = next((key for key, building in doc.buildings.items()
                            if building.entities[key].components['classification'] == 'playable'), None)
            target = folder / 'mapa.vig'
            pixels.clear()
            start = perf_counter()
            common = dict(fonte=before, primaria=primary, posicoes={
                key: list(building.entities[key].components['position']) for key, building in doc.buildings.items()})
            outdoors = dict(planta_do_bairro=_hash(bake.encode(neighborhood.sheet(doc))),
                            colisores_do_exterior=_hash(bake.encode(neighborhood.volumes(doc))))
            try:
                neighborhood.build(doc, [], target, library or Path(__file__), primary=primary)
            except ValueError as error:
                # Um mapa que o gerador já recusa também tem linha de base: o motivo e o que não depende do pacote.
                maps[name] = dict(common, recusa=str(error), hashes=outdoors)
                print(f'{name}: recusado: {error}', file=sys.stderr, flush=True)
                continue
            seconds = perf_counter()-start
            counts, sections = package(target)
            outside_counts, outside = exterior(target.with_suffix('.sectors'))
            maps[name] = dict(
                common, contagens=dict(pacote=counts, exterior=outside_counts),
                hashes=dict(outdoors, pacote=sections, exterior=outside,
                            indice=_file(target.with_suffix('.edit.json')), estudio=_file(target.with_suffix('.studio')),
                            estrutura=_file(target.with_suffix('.estrutura')),
                            materiais={key: sorted(value) for key, value in sorted(pixels.items())}),
                medidas=dict(segundos=round(seconds, 2),
                             pico_mib=resource.getrusage(resource.RUSAGE_SELF).ru_maxrss // 1024))
            if _file(source) != before:
                raise ValueError(f'{source}: o preparo alterou a fonte de autoria')
            print(f'{name}: {seconds:.1f} s', file=sys.stderr, flush=True)
    output.write_text(json.dumps(dict(luz=library is not None, mapas=maps), ensure_ascii=False, indent=1) + '\n', encoding='utf-8')
    return 0


def _leaves(value, path=''):
    if isinstance(value, dict):
        for key, item in value.items():
            yield from _leaves(item, f'{path} > {key}' if path else key)
    else:
        yield path, value


def compare(before, after):
    a, b = (json.loads(path.read_text(encoding='utf-8')) for path in (before, after))
    if a['luz'] != b['luz'] or a['mapas'].keys() != b['mapas'].keys():
        print('As capturas não são comparáveis: modo de luz ou mapas diferentes', file=sys.stderr)
        return 2
    first, second = ({path: value for path, value in _leaves(data['mapas']) if ' > medidas > ' not in path} for data in (a, b))
    changed = [path for path in {**first, **second} if first.get(path) != second.get(path)]
    for path in changed:
        print(f'{path}: {first.get(path)} -> {second.get(path)}')
    print(f'{len(changed)} diferenças em {len(first)} valores')
    return int(bool(changed))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest='command', required=True)
    take = commands.add_parser('capture')
    take.add_argument('output', type=Path)
    take.add_argument('--library', type=Path)
    take.add_argument('--map', action='append', metavar='ARQUIVO', help='Mapa em cenas/; padrão: o bairro do projeto')
    check = commands.add_parser('compare')
    check.add_argument('before', type=Path)
    check.add_argument('after', type=Path)
    args = parser.parse_args()
    if args.command == 'capture':
        return capture(args.output.resolve(), args.library and args.library.resolve(), args.map)
    return compare(args.before, args.after)


if __name__ == '__main__':
    sys.exit(main())
