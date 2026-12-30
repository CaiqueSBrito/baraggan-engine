"""Cenários e rotas de exploração no renderizador Vulkan."""
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

import project

ENGINE = Path(__file__).resolve().parents[1]
SCENARIOS = ('entrar_casa', 'subir_escada', 'examinar_pista', 'mover_poltrona', 'abrir_porta')


def _root():
    return project.BUILD / 'dev' / 'replay'


def _output(prefix):
    runs = _root() / 'execucoes'
    runs.mkdir(parents=True, exist_ok=True)
    return Path(tempfile.mkdtemp(prefix=f'{prefix}-', dir=runs))


def _write(path, result):
    path.write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')


def _last_line(path):
    with path.open('rb') as stream:
        stream.seek(max(0, path.stat().st_size - 8192))
        lines = stream.read().decode('utf-8', errors='replace').splitlines()
    return next((line for line in reversed(lines) if line.strip()), '')


def _run(action, name, route=None):
    output = _output(f'{action}-{name}')
    log = output / 'execucao.log'
    report = output / 'relatorio.json'
    from host import LAUNCH
    command = [*LAUNCH, f'--{action}', str(route) if route is not None else name]
    environment = {**os.environ, 'VIGILIA_REPLAY_OUTPUT': str(output)}
    launch_error = None
    with log.open('wb') as stream:
        try:
            code = subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, env=environment).returncode
        except OSError as error:
            launch_error = f'Não foi possível iniciar a engine: {error}'
            stream.write((launch_error + '\n').encode('utf-8'))
            code = None

    result = {}
    if report.is_file():
        try:
            result = json.loads(report.read_text(encoding='utf-8'))
            if not isinstance(result, dict) or not isinstance(result.get('ok'), bool):
                raise ValueError('estrutura inválida')
        except (UnicodeError, ValueError):
            result = {'ok': False, 'erro': 'O relatório da engine é inválido'}
    if not result:
        last = _last_line(log)
        result = {'ok': False, 'erro': launch_error or last or 'A engine encerrou sem relatório'}
    if code != 0:
        result['ok'] = False
        result.setdefault('erro', f'A engine encerrou com código {code}')
    result.update(comando=command, relatorio=str(report), log=str(log), codigo_saida=code)
    if route is not None:
        result['rota'] = str(route)
    else:
        result['cenario'] = name
    _write(report, result)
    return result


def _scenario_summary(result):
    summary = dict(ok=result['ok'], scenario=result.get('id', result.get('cenario')))
    if 'relatorio' in result:
        summary['report'] = result['relatorio']
    if not result['ok']:
        divergence = result.get('divergencia', {})
        if 'step' in result:
            summary['step'] = result['step']
        elif 'passo' in divergence:
            summary['step'] = divergence['passo']
        if 'expected' in result:
            summary['expected'] = result['expected']
        elif 'esperado' in divergence:
            summary['expected'] = divergence['esperado']
        if 'actual' in result:
            summary['actual'] = result['actual']
        elif 'observado' in divergence:
            summary['actual'] = divergence['observado']
        if 'error' in result or 'erro' in result:
            summary['error'] = result.get('error', result.get('erro'))
    return summary


def _scenario(args):
    if args.nome.endswith('.json'):
        import scenario
        data = scenario.load(args.nome)
        output = _output(f'cenario-{data["id"]}')
        result = scenario.run(data, output)
        result['relatorio'] = str(output / 'relatorio.json')
        _write(output / 'relatorio.json', result)
        return _scenario_summary(result) if args.summary else result
    if args.nome != 'all':
        if args.nome not in SCENARIOS:
            raise ValueError(f'Cenário desconhecido: {args.nome}. Use um arquivo .json, {", ".join(SCENARIOS)} ou all')
        result = _run('scenario', args.nome)
        return _scenario_summary(result) if args.summary else result
    results = []
    for name in SCENARIOS:
        try:
            results.append(_run('scenario', name))
        except (OSError, RuntimeError, ValueError) as error:
            results.append({'ok': False, 'cenario': name, 'erro': str(error)})
    report = _output('cenarios') / 'relatorio.json'
    result = {'ok': all(item['ok'] for item in results), 'cenarios': results, 'relatorio': str(report)}
    _write(report, result)
    if args.summary:
        return dict(ok=result['ok'], report=str(report),
                    scenarios=[_scenario_summary(item) for item in results])
    return result


def _replay(args):
    if re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_-]{0,63}', args.nome) is None:
        raise ValueError('Use um nome de rota com 1 a 64 letras ASCII, números, hífens ou sublinhados, começando por letra ou número')
    route = _root() / 'rotas' / f'{args.nome}.jsonl'
    if args.replay_action != 'record' and not route.is_file():
        raise ValueError(f'Rota não encontrada: {route}')
    return _run(args.replay_action, args.nome, route)


def register(subparsers):
    test = subparsers.add_parser('test', help='Executar provas de exploração')
    test_commands = test.add_subparsers(dest='teste', required=True, metavar='COMANDO')
    command = test_commands.add_parser('scenario', help='Executar um cenário, todos em série ou um arquivo')
    command.add_argument('nome', metavar='NOME', help=f'{", ".join((*SCENARIOS, "all"))} ou ARQUIVO.json')
    command.add_argument('--summary', action='store_true', help='Só resultado, primeira falha e caminho do relatório')
    command.set_defaults(handler=_scenario)

    replay = subparsers.add_parser('replay', help='Gravar, reproduzir ou verificar uma rota de exploração')
    replay_commands = replay.add_subparsers(required=True, metavar='COMANDO')
    for action, help_text in (
        ('record', 'Gravar entradas; encerre com Esc ou feche a janela para salvar'),
        ('play', 'Reproduzir a rota usando a mecânica e o renderizador do jogo'),
        ('verify', 'Verificar a rota até o primeiro quadro divergente'),
    ):
        command = replay_commands.add_parser(action, help=help_text, description=help_text)
        command.add_argument('nome', metavar='NOME')
        command.set_defaults(handler=_replay, replay_action=action)
