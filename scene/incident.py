"""Lança uma ocorrência diretamente no motor nativo."""
import argparse
import os
from pathlib import Path
import sys

import bake
import editing
import house
import live
import neighborhood
import project
import occurrence
import occurrence_rules
import species_schema
import studio

SCENE = Path(__file__).resolve().parent
BUILD = SCENE.parent / 'build'
# Espécies que um elenco traz sem estar em `criaturas`; o modelo delas vem no elenco do projeto.
CAST_SPECIES = {'venn': ('vig-001',)}


def require_species(manifest, directory=None, packages=None):
    """Recusa espécie sem publicação, alterada depois dela ou sem o modelo que o jogo carrega."""
    directory = project.CREATURES if directory is None else Path(directory)
    packages = project.BUILD / 'especies' if packages is None else Path(packages)
    placed = dict.fromkeys(creature['especie'] for creature in manifest.get('criaturas', ()))
    for ident in dict.fromkeys((*placed, *CAST_SPECIES.get(manifest['elenco'], ()))):
        path = directory / f'{ident}.json'
        if not path.is_file():
            raise ValueError(f'A espécie "{ident}" não existe em {path.parent}.')
        value = species_schema.validate(house.read_json(path))
        publish = 'Publique-a na etapa 7 da aba Criaturas da Biblioteca'
        if not value['publicada']:
            raise ValueError(f'A espécie "{ident}" ainda não foi publicada. {publish}.')
        if value['publicada'] != species_schema.digest(value):
            raise ValueError(f'A espécie "{ident}" mudou depois de publicada. {publish} antes de jogar.')
        if ident in placed and not (packages / f'{ident}.vig').is_file():
            raise ValueError(f'O modelo da espécie "{ident}" não está em {packages}. {publish} de novo.')


def main():
    parser = argparse.ArgumentParser(prog='./engine/run case', description=__doc__, allow_abbrev=False)
    parser.add_argument('--ocorrencia', default=occurrence.VIG_ID, help='ID da ocorrência (padrão: vig-001)')
    parser.add_argument('--validation', action='store_true')
    parser.add_argument('--weather', choices=('dry', 'rain', 'storm'), default='rain')
    parser.add_argument('--dlss', choices=live.UPSCALE, help='Reconstrução DLSS desta partida')
    parser.add_argument('--raios', action='store_true', help='Reflexos por raios nesta partida')
    parser.add_argument('--resgate', type=Path, help='Executar resgate automático em diretório novo, com save isolado')
    parser.add_argument('--headless', action='store_true', help='Rodar o resgate sem tela nem servidor gráfico')
    parser.add_argument('--live-fd', type=int, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.headless and not args.resgate and args.live_fd is None:
        parser.error('--headless requer --resgate')
    try:
        resolved = occurrence.resolve(args.ocorrencia)
        occ_id = resolved['id']
        require_species(resolved['manifest'])
        if resolved['is_legacy'] or not (project.BUILD / 'audio.pack').is_file():
            import pack

            pack.ensure()
        try:
            bake.require_base(resolved['package'], resolved['index'])
        except ValueError as error:
            prepare = 'project build' if resolved['is_legacy'] else f'works occurrence prepare {occ_id}'
            raise ValueError(f'Pacote da ocorrência "{occ_id}" ausente ou de outra versão. '
                             f'Execute ./engine/run {prepare}') from error
        if not resolved['structure'].is_file():
            prepare = 'project build' if resolved['is_legacy'] else f'works occurrence prepare {occ_id}'
            raise ValueError(f'Estrutura da ocorrência "{occ_id}" ausente ({resolved["structure"].name}). '
                             f'Execute ./engine/run {prepare}')
        if resolved['is_legacy']:
            plan = house.load(resolved['plan_path'])
            doc = editing.Document(resolved['plan_path'])
            layout = house.layout(plan.building)
            update = 'project build'
        else:
            if not resolved['studio'].is_file():
                raise ValueError(
                    f'Pacote da ocorrência "{occ_id}" ausente ({resolved["studio"].name}). '
                    f'Execute ./engine/run works occurrence prepare {occ_id}'
                )
            doc = editing.Document(resolved['district_path'], neighborhood=True)
            expected_rev = resolved['manifest']['local']['revisao']
            if not expected_rev or studio.package_revision(doc) != expected_rev:
                raise ValueError(
                    f'O bairro mudou após o preparo de "{occ_id}". '
                    f'Execute ./engine/run works occurrence prepare {occ_id}'
                )
            _, layout = neighborhood.houses(doc, resolved['casa'])
            update = f'works occurrence prepare {occ_id}'
        index = house.read_json(resolved['index'])
        if layout != index['layout']:
            raise ValueError(f'A planta mudou. Atualize o pacote com ./engine/run {update}')
        command = [
            str(BUILD / 'vigilia-engine'), '--packages', str(project.BUILD),
            '--ocorrencia', str(resolved['manifest_path']),
        ]
        if not resolved['is_legacy']:
            command.extend(('--package', str(resolved['package'])))
        command.extend(('--weather', args.weather))
        if args.dlss:
            command.extend(('--dlss', args.dlss))
        if args.raios:
            command.append('--raios')
        env = os.environ.copy()
        if args.validation:
            command.append('--validation')
        if args.headless:
            command.append('--headless')
        if args.resgate:
            directory = args.resgate.resolve()
            directory.mkdir(parents=True)
            env['XDG_DATA_HOME'] = str(directory / 'dados')
            command.extend(('--resgate', str(directory)))
        if args.live_fd is not None:
            os.set_inheritable(args.live_fd, True)
            command.extend(('--live-fd', str(args.live_fd)))
        if missing := occurrence_rules.notice(resolved['manifest'], doc):
            print(missing, file=sys.stderr)
        os.execvpe(command[0], command, env)
    except (OSError, ValueError) as error:
        sys.exit(f'Ocorrência: {error}')


if __name__ == '__main__':
    sys.exit(main())
