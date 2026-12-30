"""Manual offline da Baraggan Engine V02."""

import argparse
import json
from pathlib import Path
import sys
import unicodedata

RUN = 'Baraggan.cmd' if sys.platform == 'win32' else './engine/run'


class TutorialFormatter(argparse.HelpFormatter):
    def add_usage(self, usage, actions, groups, prefix=None):
        super().add_usage(usage, actions, groups, prefix='uso: ' if prefix is None else prefix)


class TutorialParser(argparse.ArgumentParser):
    def error(self, _message):
        self.exit(2, 'Argumentos inválidos. Use --help para consultar a sintaxe.\n')


def normalize(text):
    return ''.join(char for char in unicodedata.normalize('NFD', text.casefold())
                   if not unicodedata.category(char).startswith('M'))


def fields(tutorial):
    yield tutorial['id']
    yield tutorial['group']
    yield tutorial['title']
    yield from tutorial['steps']
    yield tutorial['result']
    yield from tutorial['commands']


def matches(tutorial, terms):
    text = [normalize(field) for field in fields(tutorial)]
    return all(any(term in field for field in text) for term in terms)


def print_entry(tutorial):
    print(f"  {tutorial['id']} — {tutorial['title']}")


def print_index(catalog):
    groups = {}
    for tutorial in catalog:
        groups.setdefault(tutorial['group'], []).append(tutorial)
    print('Manual offline da Baraggan Engine V02')
    for group, tutorials in groups.items():
        print(f'\n{group}')
        for tutorial in tutorials:
            print_entry(tutorial)
    print(f'\nAbra com {RUN} help ID ou pesquise com {RUN} help --search "TEXTO".')


def print_detail(tutorial):
    print(f"{tutorial['title']} — {tutorial['group']}\n")
    for number, step in enumerate(tutorial['steps'], 1):
        print(f'{number}. {step}')
    print(f"\nResultado: {tutorial['result']}")
    if tutorial['commands']:
        print('\nComandos:')
        for command in tutorial['commands']:
            print(f'  {command}')


def main(argv=None) -> int:
    parser = TutorialParser(
        prog=f'{RUN} help', usage='%(prog)s [ID | --search TEXTO] [--ids-only] [--limit N] [--json]',
        description='Manual offline da Baraggan Engine V02.',
        allow_abbrev=False, add_help=False, formatter_class=TutorialFormatter,
    )
    positional = parser.add_argument_group('argumento posicional')
    options = parser.add_argument_group('opções')
    positional.add_argument('id', nargs='?', metavar='ID', help='Abre a tarefa com este ID exato.')
    options.add_argument('--search', metavar='TEXTO', help='Pesquisa tarefas por todos os termos do texto.')
    options.add_argument('--ids-only', action='store_true', help='Lista apenas IDs e títulos.')
    options.add_argument('--limit', type=int, metavar='N', help='Retorna até N resultados do índice ou da busca.')
    options.add_argument('--json', action='store_true', help='Emite somente JSON, sem cabeçalho.')
    options.add_argument('-h', '--help', action='help', help='Mostra esta ajuda e sai.')
    try:
        args = parser.parse_args(argv)
    except SystemExit as error:
        return error.code
    if args.id is not None and args.search is not None:
        print('Use um ID ou --search, não os dois.', file=sys.stderr)
        return 2
    if args.id is not None and (args.ids_only or args.limit is not None):
        print('--ids-only e --limit só se aplicam ao índice ou à busca, não a um tutorial.', file=sys.stderr)
        return 2
    if args.limit is not None and args.limit < 1:
        print('--limit deve ser positivo.', file=sys.stderr)
        return 2
    terms = None if args.search is None else normalize(args.search).split()
    if terms == []:
        print('Informe um texto não vazio para a pesquisa.', file=sys.stderr)
        return 2

    try:
        catalog = json.loads(Path(__file__).with_name('tutorials.json').read_text(encoding='utf-8'))
    except (OSError, UnicodeError, json.JSONDecodeError):
        print('Não foi possível ler ou decodificar o catálogo do manual (tutorials.json).', file=sys.stderr)
        return 1

    if args.id is not None:
        result = next((tutorial for tutorial in catalog if tutorial['id'] == args.id), None)
        if result is None:
            print(f'ID de tutorial desconhecido: {args.id}', file=sys.stderr)
            return 1
    elif terms is not None:
        result = [tutorial for tutorial in catalog if matches(tutorial, terms)]
    else:
        result = catalog

    if args.id is None:
        result = result[:args.limit] if args.limit is not None else result
        if args.ids_only:
            result = [{key: item[key] for key in ('id', 'title')} for item in result]
    if args.json:
        print(json.dumps(result, ensure_ascii=False))
    elif args.id is not None:
        print_detail(result)
    elif terms is None and not args.ids_only:
        print_index(result)
    elif result:
        for tutorial in result:
            print_entry(tutorial)
    else:
        print('Nenhuma tarefa corresponde à pesquisa.')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
