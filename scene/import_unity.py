"""Publica os modelos originais da Casa dos Venn na biblioteca do Editor 3D."""
from copy import deepcopy
import json
from pathlib import Path


PROJECT = Path(__file__).resolve().parents[2]


def register(commands):
    parser = commands.add_parser('import', help='Importar os móveis da Unity sem posicioná-los na planta')
    parser.add_argument('--source', type=Path, default=PROJECT / 'unity' / 'Source',
                        help='pasta da extração contendo room.json')
    parser.add_argument('--plan', type=Path, default=Path(__file__).with_name('plan.json'),
                        help='planta cuja biblioteca receberá os modelos')
    parser.set_defaults(handler=run)


def run(args):
    import bake
    import editing
    import library
    import studio

    room = json.loads((args.source / 'room.json').read_text(encoding='utf-8'))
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

    doc = editing.Document(args.plan)
    before = studio.contents(doc.data)
    data = deepcopy(before)
    imports = data['imports']
    warnings = {}
    for path in sorted(paths):
        source = (bake.ASSET_DIR / path).resolve()
        if not source.is_relative_to(bake.ASSET_DIR.resolve()):
            raise ValueError(f'Origem fora do projeto: {path}')
        key = 'unity-' + path.stem
        if key in imports and imports[key]['source'] != str(source):
            raise ValueError(f'Identificador de modelo já ocupado: {key}')
        model = library.import_model(doc.path, source, 'Unity')
        imports[key] = model
        if model.get('warnings'):
            warnings[key] = model['warnings']

    if data != before:
        proposal = doc.preview([], studio=data, token=studio.revision(doc))
        doc.publish('apply', proposal)
    return dict(ok=True, models=len(paths), changed=data != before, warnings=warnings)
