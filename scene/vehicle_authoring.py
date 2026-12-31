"""Ficha compartilhada pela Biblioteca e por ./engine/run vehicle."""
from contextlib import ExitStack
import json
import math
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory

import project
import vehicle


OPERATIONS = ('show', 'inspect', 'preview', 'apply', 'undo')


def _write(path, data):
    import editing
    editing._replace(path, json.dumps(data, indent=2, ensure_ascii=False, allow_nan=False) + '\n')


def _pivots(path):
    return {name: node.get('translation', [0, 0, 0]) for name, node in vehicle._nodes(path).items()}


def _report(data, truck, revision, previous, source=None):
    report = dict(definition=data, revision=revision, undo=previous.is_file(),
                  pivots=_pivots(source or project.MODELS / truck.resource),
                  kinds=vehicle.KINDS, maxParts=vehicle.MAX_PARTS)
    if d := truck.driving:
        # Ensaio cinemático em piso plano, sem patinação ou resistência aerodinâmica.
        wheelbase = d['wheels'][0][0] - d['wheels'][2][0]
        rpm = 2 * math.pi * d['radius'] * d['redline'] * .06 / d['final_drive']
        report['trial'] = dict(radius=d['radius'], wheelbase=wheelbase,
                               turn=wheelbase / math.tan(d['steer']),
                               kmh=[rpm / ratio for ratio in d['gears']])
    return report


def _check_dimensions(truck, bounds):
    """Acessórios podem passar do colisor (retrovisores, por exemplo), não a carroceria inteira."""
    lo, hi = bounds
    cx, cz = truck.center
    hx, hz = truck.half
    for axis, center, half in ((0, cx, hx), (2, cz, hz), (1, truck.top/2, truck.top/2)):
        if max(abs(lo[axis] - center + half), abs(hi[axis] - center - half)) > .25 * half:
            raise ValueError(f'Modelo e volume incompatíveis no eixo {"XYZ"[axis]}. '
                             'Confira a escala em metros, a origem e as dimensões da carroceria.')


def request(action):
    import editing
    from occurrence_editing import manifest_lock
    op = action['op']
    if op not in OPERATIONS:
        raise ValueError('Operação de veículo desconhecida.')
    file = project.VEHICLE
    if file is None:
        if op == 'show':
            return dict(definition=None)
        raise ValueError('Declare a ficha em veiculo no projeto.json antes de editar.')
    history = project.BUILD / 'veiculos'
    with manifest_lock(file), ExitStack() as scratch:
        current = json.loads(file.read_text(encoding='utf-8'))
        revision = editing.digest(current)
        previous = history / (revision + '.json')
        if op == 'show':
            return _report(current, vehicle.parse(file, current), revision, previous)
        if action.get('revision') != revision:
            raise ValueError('O veículo mudou. Releia a ficha antes de aplicar alterações.')
        if op == 'undo':
            if not previous.is_file():
                raise ValueError('Não há alteração a desfazer nesta revisão.')
            data = json.loads(previous.read_text(encoding='utf-8'))
        else:
            data = action.get('definition', current)
        if op == 'inspect' and not action.get('file'):
            raise ValueError('Informe o modelo a inspecionar.')
        if not isinstance(data, dict):
            raise ValueError('A ficha do veículo deve ser um objeto JSON.')
        driving = data.get('conducao', {})
        if (op in ('preview', 'apply', 'undo') and isinstance(driving, dict)
                and current.get('conducao', {}).get('id') != driving.get('id')):
            raise ValueError('A troca de modelo deve preservar a identidade da partida.')
        source = None
        if op != 'undo' and action.get('file'):
            import bake
            import library
            draft = Path(scratch.enter_context(TemporaryDirectory(prefix='veiculo-')))
            info = library.import_model(draft / file.name, Path(action['file']).expanduser(), 'Veículos')
            source = draft / info['file']
            pivots = _pivots(source)
            glb = bake.Glb(source)
            materials = sorted({name for material in glb.data.get('materials', ())
                                if isinstance((name := material.get('name')), str) and name})
            if op == 'inspect':
                return dict(file=info['source'], pivots=pivots, bounds=info['bounds'],
                            triangles=info['triangles'], warnings=info['warnings'],
                            materials=materials, units=info['units'], up=info['up'])
            parts, glass = data.get('partes'), data.get('vidro')
            if isinstance(parts, list) and isinstance(glass, list):
                nodes = {row['no'] for row in parts
                         if isinstance(row, dict) and isinstance(row.get('no'), str)}
                glass_names = {name for name in glass if isinstance(name, str)}
                missing_nodes = nodes - pivots.keys()
                missing_glass = glass_names - set(materials)
                sections = []
                if missing_nodes:
                    sections.append('nós de raiz: ' + ', '.join(sorted(missing_nodes)))
                if missing_glass:
                    sections.append('materiais de vidro: ' + ', '.join(sorted(missing_glass)))
                if sections:
                    raise ValueError('Vínculos ausentes no modelo: ' + '; '.join(sections) + '.')
            data = dict(data, modelo=info['file'])
        truck = vehicle.parse(file, data, source)
        if source or any(data[k] != current[k] for k in ('modelo', 'vidro', 'volume')):
            import bake
            import library
            if not source:
                glb = bake.Glb(truck.resource)
                info = library._inspect(glb)
            if truck.driving:
                _check_dimensions(truck, info['bounds'])
            if not source:
                glass = {m.get('name') for m in glb.data.get('materials', [])}
                if missing := truck.glass - glass:
                    raise ValueError('Material de vidro ausente: ' + ', '.join(sorted(missing)))
        if op == 'preview':
            return _report(data, truck, revision, previous, source)
        new_revision = editing.digest(data)
        if new_revision == revision:
            return _report(current, truck, revision, previous)
        if source:
            target = file.parent / data['modelo']
            target.parent.mkdir(exist_ok=True)
            if target.exists() and library._sha256(target) != info['digest']:
                raise ValueError('Já existe outro modelo no destino da importação.')
            if not target.exists():
                with bake.staged(target) as out:
                    with source.open('rb') as inp:
                        shutil.copyfileobj(inp, out)
                    bake.replace(out, target)
        saved = history / (new_revision + '.json')
        if op == 'apply':
            history.mkdir(parents=True, exist_ok=True)
            _write(saved, current)
        _write(file, data)
        if op == 'undo':
            previous.unlink()
        return _report(data, truck, new_revision, saved)


def _run(args):
    action = dict(op=args.op)
    if args.op != 'show':
        action['revision'] = args.revision
    if args.op == 'inspect':
        action['file'] = args.file
    if args.op in ('preview', 'apply'):
        if args.definition:
            action['definition'] = json.loads(args.definition.read_text(encoding='utf-8'))
        if args.file:
            action['file'] = args.file
    return request(action)


def register(commands):
    root = commands.add_parser('vehicle', help='Biblioteca de veículos: perfil, modelo e ensaio de direção')
    sub = root.add_subparsers(dest='op', required=True)
    for op in OPERATIONS:
        parser = sub.add_parser(op)
        parser.set_defaults(handler=_run)
        if op != 'show':
            parser.add_argument('--revision', required=True, help='Revisão devolvida por show')
        if op in ('preview', 'apply'):
            parser.add_argument('--definition', type=Path, help='Ficha JSON completa (campo definition de show)')
        if op in ('inspect', 'preview', 'apply'):
            parser.add_argument('--file', required=op == 'inspect', help='Modelo articulado .glb ou .gltf para importar')
