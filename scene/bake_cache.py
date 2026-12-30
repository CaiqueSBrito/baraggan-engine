"""Lista o excedente do cache de preparo. Com o editor fechado, --apply remove só as entradas listadas."""
import argparse
from pathlib import Path
import re

CACHE = Path(__file__).resolve().parents[1] / 'build/dev/bake-cache'
KINDS = {'lighting', 'materials', 'geometry', 'blocks', 'exterior', 'procedural', 'panorama', 'thumbnails'}


def excess(root, limit):
    entries = []
    total = 0
    for kind in sorted(KINDS):
        folder = root / kind
        if not folder.is_dir() or folder.is_symlink():
            continue
        for path in folder.iterdir():
            if not re.fullmatch(r'[0-9a-f]{64}\.bin', path.name) or path.is_symlink() or not path.is_file():
                continue
            stat = path.stat()
            total += stat.st_size
            entries.append((stat.st_mtime_ns, path, stat.st_size))
    for _, path, size in sorted(entries):
        if total <= limit:
            break
        total -= size
        yield path, size


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--keep-mib', type=int, default=3072, help='MiB a manter, dos mais recentes (padrão: 3072)')
    parser.add_argument('--apply', action='store_true', help='remover o excedente, sem preparo em andamento')
    args = parser.parse_args()
    if args.keep_mib < 0 or CACHE.resolve() != CACHE:
        parser.error('use um limite não negativo e uma pasta de cache local, sem links')
    total = 0
    for path, size in excess(CACHE, args.keep_mib << 20):
        print(f'{size:12d}  {path}')
        if args.apply:
            path.unlink()
        total += size
    print(f'{total / 2**20:.1f} MiB', 'removidos' if args.apply else 'regeneráveis (simulação)')


if __name__ == '__main__':
    main()
