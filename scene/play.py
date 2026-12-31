"""Monta o arquivo de definição do jogo e inicia o executável."""
import json
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile

import project
from host import ENGINE_EXE


SCENE = Path(__file__).with_name('scene.json')
BINARY = Path(__file__).resolve().parents[1] / 'build' / ENGINE_EXE


def _relative_posix(target, base_dir):
    return os.path.relpath(Path(target).resolve(), Path(base_dir).resolve()).replace(os.sep, '/')


def _read_json_object(path, field_prefix):
    try:
        data = json.loads(Path(path).read_text(encoding='utf-8'))
    except (OSError, ValueError) as exc:
        raise ValueError(
            f"Campo '{field_prefix}': falha ao ler JSON ({exc}). Correção: verifique o arquivo {path}."
        ) from exc
    if not isinstance(data, dict):
        raise ValueError(
            f"Campo '{field_prefix}': esperado objeto JSON. Correção: envolva o conteúdo em '{{ ... }}'."
        )
    return data


def stale(manifest_path):
    """Por que a ocorrência não pode ser jogada agora; vazio se pode."""
    import occurrence
    import occurrence_editing

    manifest = occurrence.load_file(manifest_path, expected_id=manifest_path.stem)
    return occurrence_editing.Desk(project.BUILD / 'dev').stale(manifest)


def _background_pose():
    """Olho e alvo atrás do título: o começo da partida ou, sem ele, a câmera de fábrica."""
    world = project.world_path()
    home, offset = 'A', (0, 0, 0)
    if world is not None:
        import editing
        import occurrence
        doc = editing.Document(world, neighborhood=True)
        home = occurrence.primary(doc)
        if home is not None:
            offset = doc.buildings[home].entities[home].components['position']
    scene = _read_json_object(world or project.PLAN, 'planta')
    start = scene.get('studio', {}).get('start', {}).get(home)
    if start is None:
        pose = _read_json_object(SCENE, 'scene.json')
        return tuple([a + b for a, b in zip(pose[key], offset)] for key in ('camera', 'target'))
    x, y, z = (a + b for a, b in zip(start['position'], offset))
    turn, height = math.radians(start['yaw']), y + 1.6
    return [x, height, z], [x + math.sin(turn), height, z + math.cos(turn)]


def _playable():
    """(manifesto no disco, id, título, pedido, pacote) das ocorrências jogáveis agora, e os avisos."""
    warnings, rows = [], []
    if project.world_path() is not None:
        import campaign
        import pack
        if not pack.world_current():
            raise ValueError("Campo 'ocorrencias': o mundo mudou depois do preparo. "
                             'Correção: ./engine/run project build.')
        data, warnings = campaign.compose()
        for manifest in data['ocorrencias']:
            rows.append((project.OCCURRENCES / f'{manifest["id"]}.json', manifest['id'], manifest['titulo'],
                         manifest['contrato']['pedido'], project.BUILD / 'casa.vig'))
        return rows, warnings
    for manifest_path in sorted(project.OCCURRENCES.glob('*.json')):
        manifest = _read_json_object(manifest_path, f'ocorrencias[{manifest_path.name}]')
        occ_id, title = manifest.get('id'), manifest.get('titulo')
        if not isinstance(occ_id, str) or not isinstance(title, str) or not title.strip():
            warnings.append(f'Ocorrência ignorada ({manifest_path.name}): id ou título ausente.')
            continue
        if reason := stale(manifest_path):
            warnings.append(f'Ocorrência {occ_id} ignorada: {reason} '
                            f'Use ./engine/run works occurrence prepare {occ_id}.')
            continue
        package = (project.BUILD / 'casa.vig' if 'planta' in manifest['local']
                   else project.BUILD / 'ocorrencias' / occ_id / 'casa.vig')
        rows.append((manifest_path, occ_id, title, manifest['contrato'].get('pedido', ''), package))
    return rows, warnings


def _credits():
    """A tela de título e a distribuição usam o mesmo arquivo de atribuições."""
    parts = (project.BUILD / 'audio_credits.txt', project.BUILD / 'elenco_creditos.txt',
             BINARY.parents[1] / 'assets' / 'Motion' / 'Creditos-Movimento.txt',
             *sorted(project.MODELS.rglob('Creditos-*.txt')))
    import animation_controller_prepare
    import animation_library

    data, _ = animation_library.load()
    used, _ = animation_controller_prepare._by_model(data)
    clips = animation_controller_prepare._required(
        {controller for controllers in used.values() for controller in controllers},
        data.get('controllers', {}))
    sources = {data['clips'][clip]['source'] for clip in clips}
    blocks = [part.read_text(encoding='utf-8').strip() for part in parts if part.is_file()]
    for ident in sorted(sources):
        source = data['sources'][ident]
        credits = source['credits']
        if any(credits.get(field) for field in ('autor', 'licenca', 'url', 'notas')):
            blocks.append('\n'.join([Path(source['filename']).name] +
                                   [f'{field}: {credits[field]}' for field in ('autor', 'licenca', 'url', 'notas')
                                    if credits.get(field)]))
    text = '\n\n'.join(dict.fromkeys(blocks))
    if not text.strip():
        return None
    return _write_text(project.BUILD / 'creditos.txt', text + '\n')


def build_game(output_path, *, name=None):
    """Monta a definição do jogo do projeto ativo e devolve (dicionário, avisos)."""
    output_dir = Path(output_path).resolve().parent
    bg_package = project.BUILD / 'casa.vig'
    if not bg_package.is_file():
        raise ValueError(
            "Campo 'fundo.pacote': pacote principal ausente. Correção: gere os pacotes com ./engine/run project build."
        )
    rows, warnings = _playable()
    occurrences = [{
        'id': occ_id,
        'titulo': title.strip(),
        'descricao': request.strip(),
        'manifesto': _relative_posix(manifest_path, output_dir),
        'pacote': _relative_posix(package, output_dir),
    } for manifest_path, occ_id, title, request, package in rows]

    about = project.show()
    game = {'formato': 1, 'nome': name.strip() if name and name.strip() else about['nome']}
    if about['descricao']:
        game['subtitulo'] = about['descricao']
    if credits_file := _credits():
        game['creditos'] = _relative_posix(credits_file, output_dir)
    eye, target = _background_pose()
    game['fundo'] = {
        'pacote': _relative_posix(bg_package, output_dir),
        'olho': eye,
        'alvo': target,
        'periodo': 'dusk',
        'clima': 'rain',
    }
    game['ocorrencias'] = occurrences
    return game, warnings


def write_game(output_path, game_dict):
    """Grava o JSON do jogo por troca atômica."""
    text = json.dumps(game_dict, ensure_ascii=False, indent=2) + '\n'
    return _write_text(Path(output_path).resolve(), text)


def _write_text(target, text):
    target.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix='.jogo-', suffix='.tmp', dir=str(target.parent))
    try:
        with os.fdopen(fd, 'w', encoding='utf-8') as handle:
            handle.write(text)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp_name, target)
    except Exception:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise
    return target


def handle(args):
    import pack

    pack.ensure()
    import animation_controller_prepare
    animation_controller_prepare.ensure()
    output = args.output if args.output is not None else project.BUILD / 'jogo.json'
    game, warnings = build_game(output, name=args.nome)
    for note in warnings:
        print(f'Aviso: {note}', file=sys.stderr)
    written = write_game(output, game)
    if args.output is not None:
        return dict(ok=True, output=str(written), occurrences=len(game['ocorrencias']), warnings=warnings)
    from climate_assets import runtime_env
    import native_module
    completed = subprocess.run([BINARY, *native_module.arguments(), '--jogo', written],
                               check=False, env=runtime_env())
    if completed.returncode != 0:
        raise RuntimeError(f'O motor encerrou com código {completed.returncode}.')
    return dict(ok=True, output=str(written), occurrences=len(game['ocorrencias']), warnings=warnings)


def register(commands):
    parser = commands.add_parser('play', help='Gerar a definição do jogo e abrir a tela inicial')
    parser.add_argument('--output', type=Path, help='Apenas gravar o arquivo JSON neste caminho')
    parser.add_argument('--nome', help='Sobrescrever o nome exibido na tela inicial')
    parser.set_defaults(handler=handle)
