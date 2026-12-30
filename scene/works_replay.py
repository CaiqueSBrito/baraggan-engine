"""Prepara a casa B publicada e roda o replay determinístico da cozinha."""
import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys

import construction
import editing
import house
import project
from host import DAYLIGHT, ENGINE_EXE, LAUNCH
import studio
from works import KITCHEN_BINDING, KITCHEN_HOUSE, KITCHEN_SCENARIO, KITCHEN_WALL, SCENE_DIR


ENGINE = SCENE_DIR.parent
BUILD = ENGINE / 'build'


def run(source, output):
    executable, library = BUILD / ENGINE_EXE, BUILD / DAYLIGHT
    if not executable.is_file() or not os.access(executable, os.X_OK) or not library.is_file():
        raise ValueError('Prepare a engine e libdaylight com ./engine/run build antes de rodar a prova')
    doc = editing.Document(source, neighborhood=True)
    root = KITCHEN_HOUSE
    data = studio.contents(doc.data)
    entities = studio.validate(doc, data)
    trigger = f'{root}/{KITCHEN_WALL}/switch'
    if data['bindings'].get(trigger) != KITCHEN_BINDING or f'{root}/{KITCHEN_WALL}/light' not in entities:
        raise ValueError('Aplique a proposta de works kitchen no bairro antes de preparar a prova')
    plan = construction.plan(doc, root, [])
    token = studio.revision(doc)
    output = output.resolve()
    output.mkdir(parents=True)
    package = output / 'casa.vig'

    import bake
    import stage
    bake.bake(house.read_json(SCENE_DIR / 'scene.json'), plan, library, package,
              removed=data.get('removed', {}), report_path=output / 'bake-report.json')
    stage.build(doc.path, package.with_suffix('.studio'), root=root, neighborhood=True)
    if studio.revision(editing.Document(doc.path, neighborhood=True)) != token:
        raise ValueError('O bairro mudou durante a preparação; repita a prova em outro diretório')

    result_dir = output / 'replay'
    command = [*LAUNCH, '--package', str(package), '--scenario', KITCHEN_SCENARIO,
               '--period', 'night', '--weather', 'dry', '--no-hud']
    replay_env = f'VIGILIA_REPLAY_OUTPUT={shlex.quote(str(result_dir))}'
    reproduce = f'{replay_env} {shlex.join(command)}'
    print(reproduce, file=sys.stderr, flush=True)
    log = output / 'execucao.log'
    with log.open('w', encoding='utf-8') as stream:
        status = subprocess.run(command, env=dict(os.environ, VIGILIA_REPLAY_OUTPUT=str(result_dir)),
                                stdout=stream, stderr=subprocess.STDOUT, check=False).returncode
    report_path = result_dir / 'relatorio.json'
    if not report_path.is_file():
        raise ValueError(f'O replay não gerou relatório (saída {status}); consulte {log}')
    report = house.read_json(report_path)
    print(json.dumps(dict(report, revision=token, report=str(report_path), log=str(log),
                          package=str(package), reproduce=reproduce), ensure_ascii=False, indent=2))
    return 0 if status == 0 and report['ok'] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument('--district', type=Path, default=None, help='Bairro com a proposta publicada')
    parser.add_argument('--output', type=Path, required=True, help='Diretório novo para o pacote, log e capturas')
    args = parser.parse_args()
    try:
        return run(args.district or project.DISTRICT, args.output)
    except (OSError, ValueError, ImportError) as error:
        print(f'Prova da cozinha: {error}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
