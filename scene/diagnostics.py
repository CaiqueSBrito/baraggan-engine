"""Inspeção local, sem carregar o jogo nem alterar dados de autoria."""
from datetime import datetime, timezone
from pathlib import Path
from tempfile import NamedTemporaryFile
from types import SimpleNamespace
import ast
import ctypes as ct
import hashlib
import json
import math
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys
import project
from host import ENGINE_EXE, DAYLIGHT, RUN, WINDOWS
import unity_finishes
import vehicle


ENGINE = Path(__file__).resolve().parents[1]
ROOT = ENGINE.parent
SCENE = ENGINE / 'scene'
BUILD = ENGINE / 'build'
STATE = BUILD / 'dev'
MANIFEST = ENGINE / 'CMakeLists.txt'
SNAPSHOT = STATE / 'last-build-inputs.json'
AUTH_TESTS = ['engine/scene/test_authoring.py', 'engine/scene/test_editing.py']
AUTH_TEST_COMMAND = shlex.join(['python3', '-m', 'unittest', 'discover', '-s', str(SCENE), '-p', 'test_*.py'])
VULKAN_REQUIREMENTS = ['Vulkan 1.3', 'dynamicRendering', 'synchronization2', 'textureCompressionBC', 'VK_KHR_swapchain',
                       'fila com gráficos, compute, timestamps e apresentação na superfície SDL']
INCLUDE = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.M)
OPTIONAL_INCLUDE = re.compile(r'\b__has_include\s*\(\s*"([^"]+)"\s*\)')
CMAKE_COMMAND = re.compile(r'(\w+)\s*\(([^()]*)\)')
CMAKE_INCLUDE = re.compile(r'(?m)^\s*include\(\s*([\w./-]+\.cmake)\s*\)')
CMAKE_CPP = re.compile(r'[\w${}./*-]+\.cpp\b')
CMAKE_KEYWORDS = {'PRIVATE', 'PUBLIC', 'INTERFACE'}


def _name(path):
    return str(path.relative_to(ROOT)) if path.is_relative_to(ROOT) else str(path)


def _command(*args):
    return shlex.join([str(RUN), *map(str, args)])


def _json(path):
    return json.loads(path.read_text(encoding='utf-8'))


def write_json(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    with NamedTemporaryFile(mode='w', encoding='utf-8', dir=path.parent, delete=False) as file:
        temporary = Path(file.name)
        try:
            json.dump(data, file, ensure_ascii=False, allow_nan=False, separators=(',', ':'))
            file.write('\n')
            file.close()
            temporary.replace(path)
        finally:
            temporary.unlink(missing_ok=True)


def _shader_source(stage):
    return ENGINE / 'shaders' / (re.sub(r'^(probe|opaque_atlas|opaque_model|opaque_sector)\.', 'room.', stage) + '.slang')


def _expand_glob(pattern):
    candidate = Path(pattern)
    if candidate.is_absolute():
        return Path(candidate.anchor).glob(str(candidate.relative_to(candidate.anchor)))
    return ROOT.glob(pattern)


def _manifest():
    # O scanner cobre caminhos literais do manifesto local, não interpreta CMake.
    source = MANIFEST.read_text(encoding='utf-8')
    text = re.sub(r'(?m)^\s*#.*$', '', source)
    text = text.replace('${scene}/', 'scene/').replace('${CMAKE_CURRENT_SOURCE_DIR}/', '')
    files, globs = set(), []
    if '${project_plan}' in text:
        files.add(project.PLAN.resolve())
    for name in re.findall(r'(?:scene|src|shaders)/[\w./*-]+\.(?:cpp|hpp|py|json|slang|glb)\b', text):
        if '*' in name:
            globs.append(name)
        else:
            files.add((ENGINE / name).resolve())
    for name in re.findall(r'\$\{project\}/([\w./*-]+\.(?:json|glb))\b', text):
        target = project.ROOT / name
        if '*' in name:
            globs.append(_name(target))
        else:
            files.add(target.resolve())
    shader_loop = re.search(r'foreach\s*\(shader\s+IN\s+ITEMS\s+(.*?)\)', text, re.S)
    shaders = shader_loop[1].split() if shader_loop else []
    files.update(_shader_source(shader) for shader in shaders)
    if not shaders or not files:
        raise ValueError('Manifesto sem fontes ou sem a lista de shaders do runtime')
    return source, files, sorted(set(globs)), sorted(shaders)


def _inputs():
    files = {RUN, MANIFEST, ENGINE / 'physics.cmake'}
    globs = ['engine/assets/Elenco/**/*', 'engine/assets/Sounds/*']
    if project.configured():
        files |= {project.ROOT / 'projeto.json', project.PLAN, project.INTERVIEWS,
                  project.MODELS / 'Props/Miscellaneous/workbench.glb'}
        if (district_file := project.district_path()) is not None:
            files.add(district_file)
        # Os padrões também servem se um arquivo de fonte ou o manifesto forem removidos.
        globs += [_name(project.MODELS / 'Furniture/*/*.glb'),
                  _name(project.MODELS / 'Props/Service/*.glb'),
                  _name(project.VOICES / 'fala_*.mp3'),
                  _name(project.VOICES / 'fala_*.ogg'),
                  _name(project.CAST.parent / '**' / '*'),
                  _name(project.SOUNDS.parent / '*')]
    for directory in (SCENE, ENGINE / 'src', ENGINE / 'shaders', ENGINE / 'tests/native'):
        files.update(p for p in directory.rglob('*') if p.is_file() and
                     not any(part.startswith('.') or part == '__pycache__'
                             for part in p.relative_to(directory).parts) and p.suffix != '.pyc')
    if MANIFEST.is_file():
        try:
            _, declared, patterns, _ = _manifest()
        except ValueError:
            pass  # Uma edição inválida ainda precisa aparecer em inspect changes.
        else:
            globs += patterns
            files.update(p for p in declared if p.is_relative_to(ROOT) and p.is_file())
    for pattern in set(globs):
        files.update(p for p in _expand_glob(pattern) if p.is_file())
    result = {}
    for path in sorted(files):
        digest = hashlib.sha256()
        try:
            with path.open('rb') as file:
                for block in iter(lambda: file.read(1024 * 1024), b''):
                    digest.update(block)
        except FileNotFoundError:
            continue  # Uma remoção não é uma falha de leitura da baseline.
        result[_name(path)] = digest.hexdigest()
    return result


def snapshot():
    """Registrar entradas somente após o build bem-sucedido."""
    write_json(SNAPSHOT, dict(format=1, built_at=datetime.now(timezone.utc).isoformat(), files=_inputs()))


def changes():
    """Inventário anterior ao build; baseline ausente nunca equivale a lista vazia."""
    baseline = dict(path=str(SNAPSHOT))
    try:
        saved = _json(SNAPSHOT)
    except FileNotFoundError:
        baseline['status'] = 'ausente'
    except (ValueError, UnicodeError) as error:
        baseline.update(status='inválida', reason=str(error))
    else:
        if (isinstance(saved, dict) and saved.get('format') == 1 and isinstance(saved.get('built_at'), str)
                and isinstance(saved.get('files'), dict) and all(isinstance(v, str) and re.fullmatch(r'[0-9a-f]{64}', v)
                                                                for v in saved['files'].values())):
            baseline.update(status='disponível', built_at=saved['built_at'])
        else:
            baseline.update(status='inválida', reason='Formato do inventário desconhecido')
    current = _inputs()
    if baseline['status'] != 'disponível':
        return dict(baseline=baseline, known=False, current_count=len(current),
                    added=None, modified=None, removed=None, reason='Sem inventário anterior confiável; impacto desconhecido')
    previous = saved['files']
    return dict(baseline=baseline, known=True, current_count=len(current), added=sorted(current.keys() - previous.keys()),
                modified=[p for p in current if p in previous and current[p] != previous[p]],
                removed=sorted(previous.keys() - current.keys()))


def _filter(needle, value):
    return not needle or needle.casefold() in json.dumps(value, ensure_ascii=False).casefold()


def _local_files(roots):
    """Fecho de includes com aspas e imports que correspondem a módulos da cena."""
    pending = list(roots)
    graph = {}
    external = set()
    while pending:
        path = pending.pop().resolve()
        if path in graph:
            continue
        text = path.read_text(encoding='utf-8')
        deps = {path.parent / name for name in INCLUDE.findall(text)}
        deps -= {file for name in OPTIONAL_INCLUDE.findall(text) if not (file := path.parent / name).is_file()}
        if path.suffix == '.py':
            for node in ast.walk(ast.parse(text, filename=str(path))):
                if isinstance(node, ast.Import):
                    modules = [alias.name for alias in node.names]
                elif isinstance(node, ast.ImportFrom) and node.module:
                    modules = [node.module]
                else:
                    continue
                for module in modules:
                    prefix = module.split('.')[0]
                    candidate = SCENE / (prefix + '.py')
                    if candidate.is_file():
                        deps.add(candidate)
                    elif prefix not in sys.stdlib_module_names:
                        external.add(module)
        graph[path] = sorted(dep.resolve() for dep in deps)
        pending.extend(graph[path])
    return dict(files=sorted(_name(p) for p in graph),
                edges={_name(k): [_name(p) for p in graph[k]] for k in sorted(graph) if graph[k]},
                python_external=sorted(external))


def _version(manifest):
    match = re.search(r'project\s*\(\s*Baraggan\s+VERSION\s+([\d.]+)', manifest, re.I)
    if not match:
        raise ValueError('Versão da Baraggan Engine ausente em CMakeLists.txt')
    public = re.search(r'set\(BARAGGAN_VERSION\s+"([^"]+)"\)', manifest)
    return public[1].replace('${PROJECT_VERSION}', match[1]) if public else match[1]


def _dependencies(source):
    kinds = {'find_package': 'pacote CMake', 'find_path': 'cabeçalho', 'find_library': 'biblioteca',
             'find_program': 'executável'}
    entries = []
    for cmd, specification in re.findall(r'^\s*(find_package|find_path|find_library|find_program)\(([^\n)]+)\)', source, re.M):
        name, _, requirement = specification.partition(' ')
        entries.append(dict(name=name, kind=kinds[cmd], requirement=requirement))
    fetch_names = {'imgui': 'Dear ImGui', 'json': 'nlohmann/json'}
    for name, url in re.findall(r'FetchContent_Declare\(\s*(\w+)\s+URL\s+(\S+)', source):
        entries.append(dict(name=fetch_names.get(name, name), kind='FetchContent', requirement=url))
    entries.extend([dict(name='NumPy', kind='Python', requirement='bake.py'),
                    dict(name='Pillow', kind='Python', requirement='bake.py'),
                    dict(name='Driver Vulkan e vídeo SDL', kind='execução', requirement=VULKAN_REQUIREMENTS)])
    return entries


def _inspect_engine(args):
    source, files, patterns, shaders = _manifest()
    return dict(version=_version(source), engine=str(ENGINE), manifest=_name(MANIFEST), executable=str(BUILD / ENGINE_EXE),
                package=str(project.BUILD / 'casa.vig'), entrypoints=['engine/run', 'engine/scene/dev.py',
                                                             'engine/src/app/main.cpp', 'engine/scene/authoring.py'],
                files=[_name(p) for p in sorted(files) if _filter(args.filter, _name(p))],
                asset_globs=[p for p in patterns if _filter(args.filter, p)],
                shaders=[name + '.spv' for name in shaders if _filter(args.filter, name)])


def _module(args):
    _, _, _, shaders = _manifest()
    shader_sources = [_shader_source(name) for name in shaders]
    graph = _local_files([ENGINE / 'src/render/renderer.cpp', *shader_sources])
    graph['files'] = [p for p in graph['files'] if _filter(args.filter, p)]
    graph['edges'] = {p: ds for p, ds in graph['edges'].items() if _filter(args.filter, [p, ds])}
    return dict(module='renderer', graph=graph, interfaces=['venn::Renderer', 'venn::View', 'venn::Metrics', 'venn::Scene::load'],
                build_dependencies=['SDL3 3.4', 'Vulkan 1.3', 'GLM', 'VMA', 'Dear ImGui', 'slangc'],
                runtime_inputs=['casa.vig (VG10)', *[s + '.spv' for s in shaders]],
                commands=[_command('render', 'debug', 'normals', '--output', STATE / 'normals.png'),
                          _command('--capture', STATE / 'casa.png', '--time', '3', '--no-hud'),
                          _command('profile', 'gpu', '--output', STATE / 'gpu.json'), _command('test', 'scenario', 'all')],
                evidence='Capture e meça no runtime; a inspeção de fontes não confirma renderização ou desempenho.')


def _cmake_files(path=None, seen=None):
    """Manifesto e .cmake incluídos por ele, com o texto sem comentários."""
    seen = set() if seen is None else seen
    path = (MANIFEST if path is None else path).resolve()
    if path in seen:
        return []
    seen.add(path)
    text = re.sub(r'(?m)^\s*#.*$', '', path.read_text(encoding='utf-8'))
    files = [(path, text)]
    for name in CMAKE_INCLUDE.findall(text):
        files.extend(_cmake_files(path.parent / name, seen))
    return files


def _cmake_sources(token, base):
    """Fontes .cpp de um argumento CMake com caminho literal ou glob; variáveis não resolvidas são ignoradas."""
    text = token.replace('${CMAKE_CURRENT_LIST_DIR}/', '').replace('${CMAKE_CURRENT_SOURCE_DIR}/', '').replace('${scene}/', 'scene/')
    if '${' in text or not (text.endswith('.cpp') or '*' in text):
        return []
    if '*' in text:
        return [p.resolve() for p in base.glob(text) if p.suffix == '.cpp' and p.is_file()]
    return [(base / text).resolve()]


def _wiring_sources():
    """Fontes citadas pelos manifestos e fontes do alvo vigilia-engine com as bibliotecas que ele liga."""
    files = _cmake_files()
    commands, cited = [], set()
    for path, text in files:
        commands.extend((name, [arg.strip('"') for arg in args.split()], path.parent) for name, args in CMAKE_COMMAND.findall(text))
        for token in CMAKE_CPP.findall(text):
            cited.update(_cmake_sources(token, path.parent))
    sources, links = {}, {}
    for name, args, base in commands:
        if not args:
            continue
        target, *items = args
        items = [item for item in items if item not in CMAKE_KEYWORDS]
        if name in ('add_executable', 'add_library', 'target_sources'):
            for token in items:
                sources.setdefault(target, set()).update(_cmake_sources(token, base))
        elif name == 'target_link_libraries':
            links.setdefault(target, set()).update(items)
    executable, pending, seen = set(), ['vigilia-engine'], set()
    while pending:
        target = pending.pop()
        if target in seen:
            continue
        seen.add(target)
        executable.update(sources.get(target, ()))
        pending.extend(links.get(target, ()))
    return files, cited, executable


def _header_of(unit):
    """Cabeçalho próprio ou do módulo cujo nome é prefixo da unidade (case_save.cpp -> case.hpp)."""
    parts = unit.stem.split('_')
    for size in range(len(parts), 0, -1):
        candidate = unit.with_name('_'.join(parts[:size]) + '.hpp')
        if candidate.is_file():
            return candidate
    return None


def _reach(roots, implementers):
    """Alcance de includes com aspas; alcançar um cabeçalho alcança as unidades que o implementam."""
    reached, pending = set(), list(roots)
    while pending:
        path = pending.pop()
        if path in reached:
            continue
        reached.add(path)
        for name in INCLUDE.findall(path.read_text(encoding='utf-8')):
            target = (path.parent / name).resolve()
            if target.is_file():
                pending.append(target)
        pending.extend(implementers.get(path, ()))
    return reached


def _includers():
    """Arquivos de src/ e scene/ que incluem cada cabeçalho, por caminho resolvido."""
    result = {}
    for folder in (ENGINE / 'src', SCENE):
        for path in folder.rglob('*'):
            if path.suffix not in ('.hpp', '.cpp') or not path.is_file():
                continue
            for name in INCLUDE.findall(path.read_text(encoding='utf-8')):
                result.setdefault((path.parent / name).resolve(), []).append(_name(path))
    return result


def _inspect_wiring(args):
    files, cited, executable = _wiring_sources()
    units = sorted(p for p in executable if p.suffix == '.cpp' and p.is_file())
    entry = [p for p in units if 'int main(' in p.read_text(encoding='utf-8')]
    if len(entry) != 1:
        raise ValueError(f'Fonte de entrada inválida: esperado 1 .cpp com int main( entre as fontes de vigilia-engine, encontrado {len(entry)}. Correção: confira o alvo vigilia-engine em engine/CMakeLists.txt.')
    units = [p for p in units if p != entry[0]]
    implementers, without_header = {}, []
    for unit in units:
        header = _header_of(unit)
        if header is None:
            without_header.append(unit)
        else:
            implementers.setdefault(header, []).append(unit)
    reached = _reach(entry, implementers)
    includers = _includers()
    unused = [dict(path=_name(group[0]), units=[_name(u) for u in group], header=_name(header),
                   included_by=includers.get(header, []), fix='Ligar ao consumidor no jogo ou remover do CMake.')
              for header, group in sorted(implementers.items(), key=lambda item: _name(item[0])) if header not in reached]
    outside = []
    for unit in sorted((ENGINE / 'src').rglob('*.cpp')) + sorted(SCENE.glob('*.cpp')):
        if unit in cited:
            continue
        header = _header_of(unit)
        outside.append(dict(path=_name(unit), header=_name(header) if header else None,
                            included_by=includers.get(header, []) if header else [], fix='Acrescentar ao CMake ou remover.'))
    without = [dict(path=_name(unit), fix='Sem cabeçalho próprio nem módulo associado: o alcance por include não se aplica. Confirme o consumidor ou remova do CMake.')
               for unit in without_header]
    result = dict(entry=_name(entry[0]), executable_units=len(units) + 1, manifests=[_name(path) for path, _ in files],
                  unused_modules=unused, outside_build=outside, without_header=without,
                  other_targets=[_name(p) for p in sorted(cited - executable)],
                  reached_headers=sorted(_name(p) for p in reached if p.suffix == '.hpp'),
                  limitation='Include alcançado não prova que o jogo chama o módulo: a consulta lê fontes e manifestos, sem compilar nem executar.')
    for key in ('unused_modules', 'outside_build', 'without_header', 'other_targets', 'reached_headers'):
        result[key] = [item for item in result[key] if _filter(args.filter, item)]
    return result


def _inspect_dependencies(args):
    source, _, _, _ = _manifest()
    return dict(manifest=_name(MANIFEST), dependencies=[d for d in _dependencies(source) if _filter(args.filter, d)])


def _inspect_changes(args):
    result = changes()
    if result['known']:
        for key in ('added', 'modified', 'removed'):
            result[key] = [path for path in result[key] if _filter(args.filter, path)]
    return result


_ERROR = re.compile(r'^(?:Controle|Baraggan Engine):|\b(?:fatal|errors?|erros?|falha(?:s|ndo)?|exception|traceback|failed|undefined reference|not found|cannot find)\b|\bVUID[-_]', re.I)
_WARNING = re.compile(r'\b(?:warnings?|aviso[s]?|advert[eê]ncia[s]?)\b', re.I)


def scan_log(path, *, limit=30, severity=None, text=None):
    report = dict(path=str(path), status='lido', count=0, errors=0, diagnostics=[])
    try:
        with path.open(encoding='utf-8', errors='replace') as file:
            for number, line in enumerate(file, 1):
                if re.search(r'\b0 (?:errors?|warnings?|erros?|avisos?)\b', line, re.I):
                    line = re.sub(r'\b0 (?:errors?|warnings?|erros?|avisos?)\b', '', line, flags=re.I)
                level = 'error' if _ERROR.search(line) else 'warning' if _WARNING.search(line) else None
                if not level or severity and level != severity or not _filter(text, [path.name, line]):
                    continue
                report['count'] += 1
                if level == 'error':
                    report['errors'] += 1
                if len(report['diagnostics']) < limit:
                    report['diagnostics'].append(dict(line=number, severity=level, message=line.strip()[:2000]))
    except FileNotFoundError:
        report['status'] = 'ausente'
    except OSError as error:
        report.update(status='ilegível', reason=str(error))
    return report


def _inspect_errors(args):
    proj_dev = project.BUILD / 'dev'
    logs = set(STATE.glob('last*.log')) | {STATE / 'last-build.log', proj_dev / 'last-live.log'}
    for pattern in ('profiles/*/engine.log', 'replay/execucoes/*/execucao.log'):
        latest = max(proj_dev.glob(pattern), default=None, key=lambda path: path.stat().st_mtime_ns)
        if latest:
            logs.add(latest)
    result = []
    for path in sorted(logs):
        if args.log and not _filter(args.log, path.name):
            continue
        report = scan_log(path, limit=args.limit, severity=args.severity, text=args.filter)
        if path.name == 'last-build.log':
            report['reproduce'] = _command('build')
        elif path.name == 'last-live.log':
            report.update(reproduce=_command('live', 'connect'),
                          reproduce_note='Inicia uma sessão somente se não houver janela live em execução.')
        if report['count'] or not args.filter or _filter(args.filter, path.name):
            result.append(report)
    return dict(logs=result, note='Busca por mensagens do compilador/runtime; log ausente ou sem ocorrências não é prova de sucesso.')


def _destruction(args):
    district_file = project.district_path()
    files = ['engine/scene/authoring.py', 'engine/scene/structure.py', 'engine/scene/house.py',
             'engine/scene/district.py', _name(project.PLAN),
             *([_name(district_file)] if district_file is not None else []), 'engine/src/world/scene.hpp']
    commands = (
        [_command('scene', 'validate', '--district', district_file),
         _command('scene', 'query', '--district', district_file, '--kind', 'wall'), AUTH_TEST_COMMAND]
        if district_file is not None
        else [_command('scene', 'validate', '--plan', project.PLAN), AUTH_TEST_COMMAND]
    )
    return dict(feature='destruction', files=[p for p in files if _filter(args.filter, p)], tests=AUTH_TESTS,
                interfaces=['Building.validate', 'house.load', 'district.load', 'authoring.execute'],
                commands=commands,
                implemented=['Classificação de autoria jogável/cenário, IDs por instância, dados de dano, apoios até a fundação e validação de vãos.',
                             'O preparo usa a planta ou o bairro do projeto ativo.'],
                restrictions=['Toda estrutura jogável responde a dano; volumes cenográficos não têm interior nem grafo de apoios.'],
                pending=['Aberturas e colapso não são simulados no runtime. Construtor e prova de abertura previstos na 0.9.4.',
                         'Jolt e propagação física de colapso ficam para a 0.10; navegação, acústica e consequências persistentes são posteriores.'],
                native_design=project.design_references().get('destruction', []),
                unity_design=project.design_references().get('unity', []),
                unity_note='Documentos de design não constituem prova de implementação na engine nativa.')


def _lighting(args):
    roots = [SCENE / 'bake.py', SCENE / 'daylight.cpp', _shader_source('lighting.frag'), ENGINE / 'src/render/renderer.cpp']
    graph = _local_files(roots)
    graph['files'] = [p for p in graph['files'] if _filter(args.filter, p)]
    graph['edges'] = {p: ds for p, ds in graph['edges'].items() if _filter(args.filter, [p, ds])}
    return dict(dependency='lighting', graph=graph, inputs=['engine/scene/scene.json', _name(project.PLAN),
                        'GLBs referenciados pela planta e pelo lote', 'Embree 4', 'OpenMP', 'libdaylight.so', 'casa.vig', 'SPIR-V'],
                interfaces=['bake.prepare_light', 'Scene::load', 'Uniforms/Frame (light.slang)', 'venn::View', 'venn::Renderer::draw'],
                flow=['A planta resolve luzes e montagem do abajur; bake.py usa daylight.cpp/Embree/OpenMP e grava a irradiância no VG10.',
                      'O runtime combina irradiância preparada, materiais, sombras, reflexos e luz direta em Vulkan.'],
                constraints=['A prévia reaproveita a iluminação indireta do bake; o build não incorpora overrides do bairro.'],
                pending=['Recálculo contínuo em segundo plano é escopo de design; o comando por ambiente exige base VG10 compatível.'],
                design=project.design_references().get('lighting', []), tests=AUTH_TESTS,
                commands=[_command('build'), _command('rebuild', 'lighting', '--room', 'sala'),
                          _command('--capture', STATE / 'lighting.png', '--time', '3', '--no-hud'),
                          _command('profile', 'gpu', '--output', STATE / 'gpu.json'), AUTH_TEST_COMMAND])


# Sistemas de context feature e context dependencies: dados da consulta, não regra do jogo.
_SYSTEMS = {
    'clinic': dict(
        roots=['engine/src/gameplay/clinic.cpp', 'engine/src/case/case.cpp'],
        modules=['clinic'], data=[], build=[],
        interfaces=['venn::Clinic', 'venn::Case'], tests=[], commands=[], proofs=[],
        notes=['Regras de ferimento e tratamento estão em C++; não há dados de autoria.',
               'O resgate automático não exercita a clínica do jogador.']),
    'dialogue': dict(
        roots=['engine/src/case/dialogue.cpp', 'engine/src/editor/dialogue_panel.cpp', 'engine/src/case/case.cpp', 'engine/scene/voices.py'],
        modules=['dialogue', 'dialogue_panel'], data=[lambda: project.PLAN, lambda: project.INTERVIEWS],
        build=['engine/scene/pack.py: gera audio.pack em .umbra/'],
        interfaces=['venn::dialogue::NpcDialogue', 'studio.validate'],
        tests=['engine/scene/test_scene_content.py', 'engine/scene/test_occurrence.py'],
        commands=[_command('scene', 'dialogue', '--entity', 'ID_DO_NPC'), _command('works', 'occurrence', 'check', 'ID_DA_OCORRENCIA')],
        proofs=[dict(command=_command('case', '--resgate', 'DIR'), covers=['entrevista'])],
        notes=['As falas vêm de studio.npcs em plan.json; os leitores de cada dado aparecem em readers.']),
    'ai': dict(
        roots=['engine/src/actors/creature.cpp', 'engine/src/case/case_creatures.cpp'],
        modules=['creature'], data=[], build=[],
        interfaces=['venn::Case::claims', 'venn::Case::downed'], tests=[], commands=[], proofs=[],
        notes=['As rotinas específicas de um elenco pertencem ao módulo do projeto.']),
    'audio': dict(
        roots=['engine/src/audio/audio.cpp', 'engine/scene/voices.py'], modules=['audio'],
        data=[lambda: project.SOUNDS, lambda: project.PLAN, lambda: project.VOICES, 'engine/assets/Sounds'],
        build=['engine/scene/pack.py: voices.py gera audio.pack e audio_credits.txt em .umbra/'],
        interfaces=['venn::Audio', 'voices.build_pack'], tests=[], commands=[_command('project', 'build')], proofs=[],
        notes=['Nenhuma prova executável automática cobre o áudio.']),
}


def _level(line):
    hashes = len(line) - len(line.lstrip('#'))
    return hashes if hashes and line[hashes:hashes + 1] == ' ' else 0


def _section(field, file, heading):
    """Linha e trecho da seção de título exato; título ausente interrompe a consulta com correção."""
    path = ROOT / file
    if not path.is_file():
        raise ValueError(f'{field}: arquivo {file} ausente. Causa: o documento foi movido ou renomeado. Correção: atualize o caminho em diagnosticos.json do projeto.')
    lines = path.read_text(encoding='utf-8').splitlines()
    for number, line in enumerate(lines, 1):
        if line.rstrip() == heading:
            break
    else:
        raise ValueError(f'{field}: título {heading!r} ausente em {file}. Causa: a seção foi renomeada ou removida. Correção: atualize o título em diagnosticos.json do projeto.')
    level = _level(heading)
    body = []
    for text in lines[number:]:
        if _level(text) and _level(text) <= level:
            break
        body.append(text)
    return dict(file=file, heading=heading, line=number, excerpt=' '.join(' '.join(body).split())[:600])


def _readers(path):
    """Fontes de engine/ que citam o nome do dado; a própria consulta não conta como leitor."""
    skip = {SCENE / 'diagnostics.py', SCENE / 'test_diagnostics.py'}
    readers = []
    for source in sorted(ENGINE.rglob('*')):
        if (source.suffix not in {'.py', '.cpp', '.hpp', '.cmake', '.txt', '.inc'} or source in skip or not source.is_file()
                or 'build' in source.relative_to(ENGINE).parts or '__pycache__' in source.parts):
            continue
        if path.name in source.read_text(encoding='utf-8', errors='replace'):
            readers.append(_name(source))
    return readers


def _data_entries(paths):
    result = []
    for entry in paths:
        path = entry() if callable(entry) else ROOT / entry
        result.append(dict(path=_name(path), exists=path.exists(), readers=_readers(path) if path.is_file() else None))
    return result


def _feature(args):
    if args.feature == 'destruction':
        return _destruction(args)
    return _system_feature(args.feature, args)


def _pending(system):
    """Módulos compilados e não alcançados pelo executável, com a correção do wiring."""
    wiring = _inspect_wiring(SimpleNamespace(filter=None))
    return [f"{item['path']} compilado, mas o cabeçalho {item['header']} não é alcançado pelo executável. {item['fix']}"
            for item in wiring['unused_modules'] if Path(item['path']).stem in system['modules']]


def _system_feature(key, args):
    system = _SYSTEMS[key]
    _, _, executable = _wiring_sources()
    tests = [dict(path=name, exists=(ROOT / name).is_file()) for name in system['tests']]
    return dict(feature=key,
                design=[_section(f'{key}.design', file, heading) for file, heading in project.design_references().get(key, [])],
                sources=[dict(path=name, exists=(ROOT / name).is_file(), in_executable=(ROOT / name).resolve() in executable)
                         for name in system['roots'] if _filter(args.filter, name)],
                data=[item for item in _data_entries(system['data']) if _filter(args.filter, item['path'])],
                tests=tests, tests_status='existentes' if tests else 'nenhum teste existente cobre este sistema; lista vazia',
                interfaces=system['interfaces'], commands=system['commands'], proofs=system['proofs'],
                notes=system['notes'], pending=_pending(system),
                limitation='Fontes, dados e pendências vêm de leitura estática; compilação e execução não foram verificadas.')


def _dependencies_of(args):
    if args.dependency == 'lighting':
        return _lighting(args)
    return _system_dependencies(args.dependency, args)


def _system_dependencies(key, args):
    system = _SYSTEMS[key]
    graph = _local_files([ROOT / name for name in system['roots']])
    modules = set(system['modules'])
    module_headers = {(ROOT / item).resolve() for item in graph['files']
                      if item.endswith('.hpp') and Path(item).stem in modules}
    includers = _includers()
    consumers = {name for header in module_headers for name in includers.get(header, [])}
    consumers = sorted(name for name in consumers
                       if Path(name).stem not in modules and _header_of((ROOT / name).resolve()) not in module_headers)
    data = _data_entries(system['data'])
    graph['files'] = [p for p in graph['files'] if _filter(args.filter, p)]
    graph['edges'] = {p: ds for p, ds in graph['edges'].items() if _filter(args.filter, [p, ds])}
    return dict(dependency=key, graph=graph, data=data, build=system['build'], pending=_pending(system),
                consumers=[name for name in consumers if _filter(args.filter, name)], tests=system['tests'],
                limitation='Include alcançado não prova que o jogo chama o módulo. consumers são includes dos cabeçalhos dos módulos do sistema, sem as unidades do próprio módulo; leitores de dados estão em data[].readers.')



def _entity(args):
    import authoring

    options = {name: str(Path(getattr(args, name)).resolve()) for name in ('plan', 'district') if getattr(args, name)}
    if not options and (project.world_path() or args.entity.split('/')[0] != 'A'):
        options['district'] = str(project.DISTRICT)
    result = authoring.execute('query', entity=args.entity, **options)
    source = Path(next(iter(options.values()), str(project.PLAN)))
    only = [(item['id'], item['kind'], item.get('resource')) for item in result['dependencies']]
    only.extend((item['id'], item['kind'], item['components'].get('resource')) for item in result['entities'])
    resources = {str(source)}
    for identifier, kind, resource in only:
        if resource and kind == 'asset':
            resources.add(_name(project.MODELS / resource))
        elif resource and kind == 'building':
            resources.add(str((source.parent / resource).resolve()))
    command = ['scene', 'query', '--entity', args.entity]
    if options:
        choice, value = next(iter(options.items()))
        command.extend(['--' + choice, value])
    if args.filter:
        result['entities'] = [item for item in result['entities'] if _filter(args.filter, item)]
        result['dependencies'] = [item for item in result['dependencies'] if _filter(args.filter, item)]
    return result | dict(source=str(source), files=sorted(resources) + ['engine/scene/house.py', 'engine/scene/structure.py',
                         'engine/scene/authoring.py'], tests=AUTH_TESTS, commands=[_command(*command), AUTH_TEST_COMMAND],
                         interfaces=['authoring.execute', 'authoring.select', 'Entity.describe'],
                         dependency_scope='Cadeia de apoios e montagens, cômodos e dependentes diretos (autoria).')


def _probe(args, env, timeout=12):
    try:
        done = subprocess.run(args, env=env, cwd=ENGINE, capture_output=True, text=True,
                              encoding='utf-8', errors='replace', timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as error:
        return dict(code=None, reason=str(error))
    report = dict(code=done.returncode, output=done.stdout.strip())
    if done.stderr.strip():
        report['stderr'] = done.stderr.strip()
    return report


def _sdk_env():
    configured = os.environ.get('VIGILIA_SDK')
    sdk = Path(configured).expanduser().resolve() if configured else Path.home() / '.local/share/vigilia-sdk'
    env = os.environ.copy() | {'LC_ALL': 'C'}

    def prepend(key, *paths):
        items = list(map(str, paths)) + env.get(key, '').split(os.pathsep)
        env[key] = os.pathsep.join(dict.fromkeys(p for p in items if p))

    multiarch = ''
    if compiler := shutil.which('g++'):
        result = _probe([compiler, '-dumpmachine'], env)
        multiarch = result.get('output', '') if result['code'] == 0 else ''
    if (sdk / 'usr').is_dir():
        prepend('PATH', sdk / 'bake/bin', sdk / 'tool/cmake/data/bin', sdk / 'usr/bin')
        prepend('CMAKE_PREFIX_PATH', sdk / 'usr')
        prepend('LD_LIBRARY_PATH', sdk / 'usr/lib' / multiarch)
        prepend('VK_ADD_LAYER_PATH', sdk / 'usr/share/vulkan/explicit_layer.d')
    if (sdk / 'slang/bin').is_dir():
        prepend('PATH', sdk / 'slang/bin')
    return sdk, configured is not None, env, multiarch


def _cache():
    path = BUILD / 'CMakeCache.txt'
    try:
        text = path.read_text(encoding='utf-8')
    except FileNotFoundError:
        return {}
    return dict(re.findall(r'^([\w-]+):\w+=(.*)$', text, re.M))


def _tool(env, executable, flags, *, minimum=None):
    path = shutil.which(str(executable), path=env.get('PATH'))
    if not path:
        return dict(status='ausente', fix=f'Disponibilize {executable} no SDK ou no PATH.')
    result = _probe([path, *flags], env)
    output = result.get('output') or result.get('stderr', '')
    version = output.splitlines()[0] if output else None
    status = 'disponível' if result['code'] == 0 else 'falhou'
    if status == 'disponível' and minimum:
        match = re.search(r'\b(\d+)\.(\d+)\b', version or '')
        if not match:
            status = 'não verificado'
        elif tuple(map(int, match.groups())) < minimum:
            status = 'incompatível'
    return dict(path=path, status=status, version=version, code=result['code'],
                **({} if status == 'disponível' else dict(fix=f'Confira a instalação e a versão de {executable}.',
                                                       evidence=result.get('reason', output)[:1500])))


def _vk_version(value):
    return f'{(value >> 22) & 127}.{(value >> 12) & 1023}.{value & 4095}'


def _vulkan_probe():
    """Sonda isolada do loader e da enumeração, sem superfície nem dispositivo lógico."""
    class Application(ct.Structure):
        _fields_ = [('type', ct.c_uint32), ('next', ct.c_void_p), ('name', ct.c_char_p),
                    ('version', ct.c_uint32), ('engine', ct.c_char_p), ('engine_version', ct.c_uint32),
                    ('api', ct.c_uint32)]

    class Instance(ct.Structure):
        _fields_ = [('type', ct.c_uint32), ('next', ct.c_void_p), ('flags', ct.c_uint32),
                    ('app', ct.POINTER(Application)), ('layers', ct.c_uint32), ('layer_names', ct.c_void_p),
                    ('extensions', ct.c_uint32), ('extension_names', ct.c_void_p)]

    report = dict(status='não verificado', devices=[])
    try:
        vk = ct.CDLL('vulkan-1.dll' if WINDOWS else 'libvulkan.so.1')
    except OSError as error:
        return report | dict(status='loader ausente', reason=str(error))
    report['loader'] = 'vulkan-1.dll' if WINDOWS else 'libvulkan.so.1 (dlopen)'
    version = ct.c_uint32(1 << 22)
    enumerate_version = getattr(vk, 'vkEnumerateInstanceVersion', None)
    if enumerate_version and (code := enumerate_version(ct.byref(version))) != 0:
        return report | dict(status='falhou', result=code, reason='vkEnumerateInstanceVersion falhou')
    report['loader_version'] = _vk_version(version.value)
    requested = min(version.value, (1 << 22) | (3 << 12))
    app = Application(0, None, b'VIGILIA doctor', 0, None, 0, requested)
    info = Instance(1, None, 0, ct.pointer(app), 0, None, 0, None)
    instance = ct.c_void_p()
    if (code := vk.vkCreateInstance(ct.byref(info), None, ct.byref(instance))) != 0:
        return report | dict(status='falhou', result=code, reason='vkCreateInstance falhou sem superfície')
    try:
        count = ct.c_uint32()
        code = vk.vkEnumeratePhysicalDevices(instance, ct.byref(count), None)
        if code != 0:
            return report | dict(status='falhou', result=code, reason='vkEnumeratePhysicalDevices falhou')
        handles = (ct.c_void_p * count.value)()
        code = vk.vkEnumeratePhysicalDevices(instance, ct.byref(count), handles) if count.value else 0
        if code != 0:
            return report | dict(status='falhou', result=code, reason='Enumeração de dispositivos incompleta')
        vk.vkGetPhysicalDeviceProperties.argtypes = (ct.c_void_p, ct.c_void_p)
        vk.vkGetPhysicalDeviceProperties.restype = None
        for handle in handles[:count.value]:
            # Prefixo estável de VkPhysicalDeviceProperties, seguido de armazenamento alinhado para o restante.
            properties = (ct.c_uint64 * 512)()
            vk.vkGetPhysicalDeviceProperties(handle, properties)
            api, driver, vendor, device, kind, name = struct.unpack_from('=5I256s', properties)
            report['devices'].append(dict(name=name.split(b'\0')[0].decode('utf-8', 'replace'), api_version=_vk_version(api),
                                          driver_version_raw=driver, vendor_id=f'0x{vendor:04x}', device_id=f'0x{device:04x}',
                                          type_id=kind, api_1_3=api >= ((1 << 22) | (3 << 12))))
    finally:
        vk.vkDestroyInstance.restype = None
        vk.vkDestroyInstance(instance, None)
    return report | dict(status='enumerado' if report['devices'] else 'sem dispositivos',
                         loader_api_1_3=version.value >= ((1 << 22) | (3 << 12)))


def _doctor(args):
    sdk, configured, env, multiarch = _sdk_env()
    cache = _cache()
    python = cache.get('Python3_EXECUTABLE') or cache.get('_Python3_EXECUTABLE') or 'python3'
    compiler = cache.get('CMAKE_CXX_COMPILER') or 'c++'
    tools = {
        'cmake': _tool(env, 'cmake', ['--version'], minimum=(3, 24)),
        'ninja': _tool(env, cache.get('CMAKE_MAKE_PROGRAM') or 'ninja', ['--version']),
        'c++': _tool(env, compiler, ['--version']),
        'python3': _tool(env, python, ['--version'], minimum=(3, 10)),
        'slangc': _tool(env, cache.get('SLANGC_EXECUTABLE') or 'slangc', ['-version']),
    }
    probe_python = sys.executable
    info = shutil.which('vulkaninfo', path=env.get('PATH'))
    module = f'import sys; sys.path.insert(0,{str(SCENE)!r}); import diagnostics as d; print(d.json.dumps(d._vulkan_probe()))'
    raw = _probe([probe_python, '-B', '-c', module], env)
    if raw['code'] == 0:
        try:
            vulkan = json.loads(raw['output'])
        except ValueError:
            vulkan = dict(status='não verificado', reason='A sonda não retornou JSON válido')
    else:
        vulkan = dict(status='não verificado', code=raw['code'], reason=raw.get('reason') or raw.get('stderr'))
    vulkan.update(requirements=VULKAN_REQUIREMENTS, surface='não verificada (diagnóstico sem janela)',
                  limitations='A enumeração não verifica todas as extensões, os recursos exigidos ou a apresentação SDL.',
                  fix='Confira o loader, o driver/ICD e a sessão gráfica; use uma captura real para confirmar compatibilidade.')
    if info:
        detail = _probe([info, '--summary'], env)
        vulkan['vulkaninfo'] = dict(path=info, code=detail['code'], evidence=(detail.get('output') or detail.get('stderr')
                                                                           or detail.get('reason') or '')[-6000:])
    else:
        vulkan['vulkaninfo'] = dict(status='ausente', fix='Instale vulkan-tools para obter o resumo do driver.')
    xdg = [Path(env.get('XDG_CONFIG_HOME') or Path.home() / '.config'),
           Path(env.get('XDG_DATA_HOME') or Path.home() / '.local/share'), Path('/etc'), Path('/usr/local/share'), Path('/usr/share')]
    xdg.extend(Path(value) for key in ('XDG_CONFIG_DIRS', 'XDG_DATA_DIRS') for value in env.get(key, '').split(':') if value)
    vulkan['config'] = {key: env[key] for key in ('VK_DRIVER_FILES', 'VK_ICD_FILENAMES', 'VK_ADD_DRIVER_FILES', 'VK_LAYER_PATH',
                                                'VK_ADD_LAYER_PATH', 'VK_INSTANCE_LAYERS', 'VK_LOADER_DRIVERS_SELECT',
                                                'VK_LOADER_DRIVERS_DISABLE', 'DISPLAY', 'WAYLAND_DISPLAY', 'SDL_VIDEODRIVER') if key in env}
    vulkan['driver_manifests'] = sorted({str(p) for root in xdg for p in (root / 'vulkan/icd.d').glob('*.json')})
    layer_dirs = [root / 'vulkan/explicit_layer.d' for root in xdg]
    layer_dirs.extend(Path(p) for key in ('VK_LAYER_PATH', 'VK_ADD_LAYER_PATH') for p in env.get(key, '').split(':') if p)
    vulkan['explicit_layer_manifests'] = sorted({str(p) for root in layer_dirs for p in root.glob('*.json')})

    paths = ((sdk / 'usr', Path('/usr/local'), Path('/usr')) if (sdk / 'usr').is_dir() else (Path('/usr/local'), Path('/usr')))
    lib_dirs = [p / 'lib' / multiarch for p in paths] + [p / 'lib' for p in paths]
    include_dirs = [p / 'include' for p in paths]
    all_build = {
        'SDL3': ('SDL3_DIR', 'SDL3Config.cmake', [p / 'cmake/SDL3' for p in lib_dirs]),
        'GLM': ('GLM_INCLUDE_DIR', 'glm/glm.hpp', include_dirs),
        'VMA': ('VMA_INCLUDE_DIR', 'vk_mem_alloc.h', include_dirs),
        'Vulkan headers': ('Vulkan_INCLUDE_DIR', 'vulkan/vulkan.hpp', include_dirs),
        'Vulkan link': ('Vulkan_LIBRARY', '', [p / 'libvulkan.so' for p in lib_dirs]),
        'Embree headers': ('EMBREE_INCLUDE_DIR', 'embree4/rtcore.h', include_dirs),
        'Embree link': ('EMBREE_LIBRARY', '', [p / 'libembree4.so' for p in lib_dirs]),
        'Dear ImGui': ('imgui_SOURCE_DIR', 'imgui.cpp', [BUILD / '_deps/imgui-src']),
        'nlohmann/json': ('json_SOURCE_DIR', 'include/nlohmann/json.hpp', [BUILD / '_deps/json-src']),
    }
    development = {}
    for label, (variable, suffix, candidates) in all_build.items():
        cached = cache.get(variable)
        if cached and not cached.endswith('-NOTFOUND'):
            candidates = [Path(cached)]
        found = next((str(p / suffix) for p in candidates if (p / suffix).is_file()), None)
        development[label] = dict(status='localizado' if found else 'não localizado', path=found, cache=cached)
        if not found:
            development[label]['fix'] = ('Disponibilize as fontes para FetchContent e reconfigure.'
                                         if label in ('Dear ImGui', 'nlohmann/json')
                                         else 'Disponibilize os arquivos de desenvolvimento no SDK ou ajuste CMAKE_PREFIX_PATH.')
    development['OpenMP'] = dict(status='configurado' if cache.get('OpenMP_CXX_FLAGS') else 'não verificado',
                                 flags=cache.get('OpenMP_CXX_FLAGS'), libraries=cache.get('OpenMP_CXX_LIB_NAMES'),
                                 fix='O CMake verifica o suporte do compilador e as bibliotecas OpenMP ao configurar.')
    packages = {}
    for name in ('numpy', 'PIL'):
        if tools['python3'].get('path'):
            trial = _probe([tools['python3']['path'], '-B', '-c', f'import {name} as m; print(m.__version__)'], env)
        else:
            trial = dict(code=None, reason='Interpretador indisponível')
        packages[name] = dict(status='importado' if trial['code'] == 0 else 'indisponível',
                              version=trial.get('output') if trial['code'] == 0 else None,
                              reason=None if trial['code'] == 0 else trial.get('reason') or trial.get('stderr'),
                              fix='Disponibilize NumPy e Pillow no Python de preparação da cena.')
    runtime = []
    for target in (BUILD / ENGINE_EXE, BUILD / DAYLIGHT):
        checked = dict(path=str(target))
        ldd = shutil.which('ldd', path=env.get('PATH'))
        if not target.is_file():
            checked.update(status='ausente', fix=_command('build'))
        elif WINDOWS:
            try:
                if target.suffix == '.dll':
                    ct.CDLL(str(target))
                else:
                    trial = _probe([str(target), '--version'], env)
                    # Códigos do Windows para DLL ausente ou incompatível.
                    if trial['code'] in (None, 0xC0000135, 0xC0000139, 0xC000007B):
                        raise OSError(trial.get('stderr') or trial.get('reason') or str(trial['code']))
                checked.update(status='resolvido')
            except OSError as error:
                checked.update(status='faltando bibliotecas', reason=str(error), fix='Extraia o pacote Windows completo ou, no código-fonte, confira o MSYS2 UCRT64.')
        elif not ldd:
            checked.update(status='não verificado', fix='Disponibilize ldd para verificar o vínculo dinâmico.')
        else:
            trial = _probe([ldd, str(target)], env)
            lines = trial.get('output', '').splitlines()
            missing = [line.strip().split()[0] for line in lines if 'not found' in line]
            checked.update(status='faltando bibliotecas' if missing else 'resolvido' if trial['code'] == 0 else 'não verificado',
                           code=trial['code'], libraries=[line.strip() for line in lines], missing=missing)
            if missing or trial['code'] != 0:
                checked['fix'] = 'Confira as bibliotecas do SDK e LD_LIBRARY_PATH.'
                checked['reason'] = trial.get('reason') or trial.get('stderr')
        runtime.append(checked)
    problems = [name for name, value in tools.items() if value['status'] in ('ausente', 'falhou', 'incompatível')]
    problems += [name for name, value in packages.items() if value['status'] == 'indisponível']
    problems += [entry['path'] for entry in runtime if entry['status'] == 'faltando bibliotecas']
    if (vulkan['status'] in ('loader ausente', 'falhou', 'sem dispositivos') or vulkan.get('loader_api_1_3') is False or
            vulkan.get('devices') and not any(gpu['api_1_3'] for gpu in vulkan['devices'])):
        problems.append('Vulkan 1.3')
    return dict(ok=not problems, problems=problems,
                sdk=dict(path=str(sdk), status='encontrado' if (sdk / 'usr').is_dir() else 'ausente',
                         origin='VIGILIA_SDK' if configured else 'padrão',
                         fix='Aponte VIGILIA_SDK para um SDK extraído; sem SDK, as dependências devem estar no sistema.'),
                paths={key: env.get(key) for key in ('PATH', 'CMAKE_PREFIX_PATH', 'LD_LIBRARY_PATH', 'VK_ADD_LAYER_PATH')},
                tools={k: v for k, v in tools.items() if _filter(args.filter, [k, v])}, vulkan=vulkan,
                development={k: v for k, v in development.items() if _filter(args.filter, [k, v])},
                python=packages, runtime=[v for v in runtime if _filter(args.filter, v)],
                limitations=['Ferramentas, sondas e arquivos encontrados não substituem a configuração CMake, o build C++23 ou um teste de GPU.'])


def _glb(path):
    with path.open('rb') as file:
        head = file.read(20)
        if len(head) != 20:
            raise ValueError('Cabeçalho GLB incompleto')
        magic, version, size, chunk, kind = struct.unpack('<4sIII4s', head)
        if (magic != b'glTF' or version != 2 or size != os.fstat(file.fileno()).st_size or
                kind != b'JSON' or chunk == 0 or chunk % 4 or chunk > size - 20):
            raise ValueError('Cabeçalho GLB 2.0 ou bloco JSON inválido')
        doc = json.loads(file.read(chunk))
        if not isinstance(doc, dict) or not isinstance(doc.get('asset'), dict) or doc['asset'].get('version') != '2.0':
            raise ValueError('Metadados glTF 2.0 ausentes')
        if doc.get('extensionsRequired'):
            raise ValueError('O bake não suporta extensões glTF obrigatórias')
        binary_size = None
        offset = 20 + chunk
        while offset < size:
            head = file.read(8)
            if len(head) != 8:
                raise ValueError('Cabeçalho de bloco GLB incompleto')
            length, kind = struct.unpack('<I4s', head)
            offset += 8 + length
            if length % 4 or offset > size:
                raise ValueError('Bloco GLB truncado ou desalinhado')
            if kind == b'BIN\x00':
                if binary_size is not None:
                    raise ValueError('GLB contém mais de um bloco BIN')
                binary_size = length
            file.seek(length, os.SEEK_CUR)
        if binary_size is None:
            raise ValueError('O bake exige um bloco BIN interno')
        for view in doc.get('bufferViews', ()):
            start, length = view.get('byteOffset', 0), view['byteLength']
            if (view.get('buffer') != 0 or type(start) is not int or type(length) is not int or
                    start < 0 or length <= 0 or start + length > binary_size):
                raise ValueError('Vista de buffer inválida ou fora do bloco BIN')


def _source_scene(path, scene):
    import architecture
    import grounds
    import house
    from structure import number, vector

    owner = _name(path)
    for key in ('camera', 'target'):
        vector(scene[key], owner, key)
    if list(scene['camera']) == list(scene['target']):
        raise ValueError('Câmera e alvo coincidem')
    lighting = scene['lighting']
    fov = number(lighting['vertical_fov_degrees'], owner, 'vertical_fov_degrees')
    if not 0 < fov < 180:
        raise ValueError('Campo de visão deve ficar entre 0 e 180 graus')
    directions = lighting['directional_toward_source']
    if not isinstance(directions, list) or len(directions) != 3 or any(not any(vector(direction, owner, 'directional_toward_source')) for direction in directions):
        raise ValueError('São necessárias três direções de luz não nulas')
    for material, spec in scene['materials'].items():
        if any(not 0 <= n <= 255 for n in vector(spec['color'], material, 'color')):
            raise ValueError(f'{material}: canais de cor fora de 0–255')
        for field in ('roughness', 'metalness'):
            if not 0 <= number(spec[field], material, field) <= 1:
                raise ValueError(f'{material}: {field} fora de 0–1')
    plan = house.load(project.PLAN, scene=scene)
    materials = scene['materials'].keys() | architecture.MATERIALS.keys() | grounds.MATERIALS.keys()
    used = {box['material'] for box in plan.boxes}
    used.update(box['material'] for boxes in plan.attachments.values() for box in boxes)
    if missing := used - materials:
        raise ValueError('Materiais sem definição: ' + ', '.join(sorted(missing)))
    roles = {item.get('role') for item in plan.assets}
    if missing := {'table', 'chair', 'rug', 'radiogram'} - roles:
        raise ValueError('Papéis ausentes no bake: ' + ', '.join(sorted(missing)))
    if not 0 < len(plan.zones) <= 1024 or any(len(name.encode()) >= 48 for name, *_ in plan.zones):
        raise ValueError('Quantidade ou nome de setores incompatível com VG10')
    return plan


def _vig(path):
    # ABI espelhada de bake.py HEADER e Scene::load; não leia texturas de centenas de MB.
    MAGIC = b'VG10'  # Espelho de bake.MAGIC; este leitor não importa o módulo bake.
    header = struct.Struct('<4s5I19f9I2f')
    zone = struct.Struct('<5f48s')
    batch = struct.Struct('<6f4I')
    navigation = struct.Struct('<4s2I')
    slab = struct.Struct('<6f')
    flight = struct.Struct('<5f')

    def bc7(width, height):
        return sum(16 * max((width >> i) + 3 >> 2, 1) * max((height >> i) + 3 >> 2, 1)
                   for i in range(max(width, height).bit_length()))

    def valid_flight(rect):
        left, right, first, last = rect
        return all(map(math.isfinite, rect)) and right-left >= .65-1e-5 and last-first >= 3-1e-5

    with path.open('rb') as file:
        raw = file.read(header.size)
        if len(raw) != header.size:
            raise ValueError('Cabeçalho VG10 incompleto')
        values = header.unpack(raw)
        magic, vertices, indices, opaque, layers, side = values[:6]
        fov = values[24]
        bodies, batches, gx, gy, gz, resident, doors, _, zones = values[25:34]
        if not (magic == MAGIC and vertices and indices and 0 < opaque <= indices and not (indices % 3 or opaque % 3)
                and 0 < batches <= opaque // 3 and 2 <= gx <= 4096 and all(2 <= n <= 64 for n in (gy, gz))
                and doors <= 120 and doors + 4 <= bodies <= 8192 and zones <= 1024 and
                7 <= resident < layers <= unity_finishes.ATLAS_LAYER_LIMIT and side == 1024 and 0 < fov < 180 and
                all(map(math.isfinite, (*values[6:25], *values[34:])))):
            raise ValueError('Campos incompatíveis com o leitor VG10')
        streamed = layers - resident
        metadata = 3 * 3 * 4 + 4 * 4 + zones * zone.size + bodies * 32 + batches * batch.size
        geometry = vertices * 60 + indices * 4
        layer = bc7(side, side)
        maps = 2 * (resident * layer + streamed * bc7(256, 256))
        volume = gx * gy * gz * 24 * 4
        panorama = 3 * bc7(4096, 1536)
        pages = streamed * 2 * layer
        size = os.fstat(file.fileno()).st_size
        extra = size - (header.size + metadata + geometry + maps + volume + panorama + pages)
        if extra < 0:
            raise ValueError('Tamanho incompatível com os setores, malhas e texturas declarados no VG10')
        file.seek(3 * 3 * 4, os.SEEK_CUR)
        initial = struct.unpack('<4f', file.read(4 * 4))
        has_initial = any(initial)
        if has_initial and not valid_flight(initial):
            raise ValueError('Lance inicial inválido')
        floors = set()
        for i in range(zones):
            x0, y0, x1, y1, floor, name = zone.unpack(file.read(zone.size))
            if (name[-1] or not (x0 < x1 and y0 < y1) or floor not in range(0, 13, 3)
                    or not all(map(math.isfinite, (x0, y0, x1, y1)))):
                raise ValueError(f'Setor VG10 inválido: {i}')
            floors.add(int(floor) // 3)
        file.seek(bodies * 32, os.SEEK_CUR)
        end = 0
        for i in range(batches):
            *bounds, next_end, motion, layer, _ = batch.unpack(file.read(batch.size))
            if not (end < next_end <= opaque and next_end % 3 == 0 and (motion <= doors + 3 or motion >= vehicle.RIG) and layer < layers and
                    all(map(math.isfinite, bounds))):
                raise ValueError(f'Lote VG10 inválido: {i}')
            end = next_end
        if end != opaque:
            raise ValueError('Lotes VG10 não cobrem todos os índices opacos')
        section = struct.Struct('<4sI')
        light = struct.Struct('<2f3I')
        if extra < navigation.size:
            raise ValueError('Cabeçalho de navegação VG10 incompleto')
        magic, slab_count, flight_count = navigation.unpack(file.read(navigation.size))
        nav_size = navigation.size + slab_count * slab.size + flight_count * flight.size
        if magic != b'NAV1' or flight_count > 64 or slab_count > 16384 or extra < nav_size + 2 * section.size:
            raise ValueError('Seção de navegação VG10 inválida')
        for i in range(slab_count):
            x0, z0, x1, z1, bottom, top = fields = slab.unpack(file.read(slab.size))
            if not (x0 < x1 and z0 < z1 and bottom < top and all(map(math.isfinite, fields))):
                raise ValueError(f'Caixa de laje inválida: {i}')
        launches = {}
        for i in range(flight_count):
            *rect, floor = flight.unpack(file.read(flight.size))
            if floor not in range(0, 10, 3) or not valid_flight(rect):
                raise ValueError(f'Lance de escada inválido: {i}')
            left, right, first, last = rect
            others = launches.setdefault(floor, [])
            if any(a < right and left < b and c < last and first < d for a, b, c, d in others):
                raise ValueError(f'Lances sobrepostos no mesmo pavimento: {i}')
            others.append(tuple(rect))
        if has_initial and initial not in launches.get(0, ()):
            raise ValueError('Lance inicial inconsistente')
        magic, count = section.unpack(file.read(section.size))
        if (magic != b'VOL1' or not 1 <= count <= 64 or
                extra != nav_size + 2 * section.size + count * light.size + doors):
            raise ValueError('Tabela de volumes de luz VG10 inválida')
        for i in range(count):
            x, z, at, width, depth = light.unpack(file.read(light.size))
            if not (math.isfinite(x) and math.isfinite(z) and 2 <= width <= gx - at and 2 <= depth <= gz):
                raise ValueError(f'Volume de luz inválido: {i}')
        if section.unpack(file.read(section.size)) != (b'DOR1', doors):
            raise ValueError('Tabela de portas VG10 inválida')
    return dict(format='VG10', bytes=size, vertices=vertices, indices=indices, opaque_indices=opaque,
                layers=layers, bodies=bodies, batches=batches, zones=zones, floors=sorted(floors),
                navigation=dict(format='NAV1', slabs=slab_count, flights=flight_count))


def _edit_index(path, package, plan):
    import house

    data = house.read_json(path)
    if not isinstance(data, dict) or data.get('bytes') != package['bytes'] or not isinstance(data.get('objects'), list):
        raise ValueError('Índice de edição incompatível com o tamanho do pacote')
    if plan is not None:
        if world := project.world_path():
            import editing
            import neighborhood
            import occurrence
            doc = editing.Document(world, neighborhood=True)
            _, layout = neighborhood.houses(doc, occurrence.primary(doc))
        else:
            layout = house.layout(plan.building)
        if data.get('layout') != layout:
            raise ValueError('Layout do índice não corresponde à cena principal atual')
    if not isinstance(data.get('layout'), str) or not re.fullmatch(r'[0-9a-f]{64}', data['layout']):
        raise ValueError('Identificador de layout ausente ou inválido no índice')
    ids = set()
    for item in data['objects']:
        path_id = item['path']
        if not isinstance(path_id, str) or not path_id or path_id in ids:
            raise ValueError('Identidade ausente ou repetida no índice de edição')
        ids.add(path_id)
        if type(item.get('lamp')) is not bool or not isinstance(item.get('pose'), list) or len(item['pose']) != 5 or not all(
                type(value) in (int, float) and math.isfinite(value) for value in item['pose']):
            raise ValueError(f'Pose ou montagem do abajur inválida no índice: {path_id}')
        streamed = 'family' in item
        if streamed and item['family'] is not None:
            import house_index
            record = data['houses'][path_id.partition('/')[0]]
            if tuple(item['family']) not in house_index.keys(record):
                raise ValueError(f'Família de modelo ausente: {path_id}')
        for start, count, maximum in (('batch', 'count', 'batches'), ('vertex', 'vertices', 'vertices'), ('body', 'bodies', 'bodies')):
            a, b = item[start], item[count]
            limit = len(data['housing']['bodies']) if streamed and count == 'bodies' else package[maximum]
            if type(a) is not int or type(b) is not int or a < 0 or b < 0 or (count != 'bodies' and not streamed and b == 0) or a + b > limit:
                raise ValueError(f'Intervalo {start} fora do pacote: {path_id}')
    return dict(objects=len(ids), layout_checked=plan is not None)


def _validate(args):
    import authoring
    import house

    checked = []

    def check(label, target, action, fix):
        try:
            evidence = action()
        except (OSError, ValueError, KeyError, TypeError, AttributeError, OverflowError, SyntaxError, struct.error) as error:
            checked.append(dict(check=label, path=str(target), status='inválido',
                                error=getattr(error, 'detail', str(error)), fix=fix))
            return None
        checked.append(dict(check=label, path=str(target), status='válido'))
        return evidence

    declared_models = set()

    def source_manifest():
        source, files, patterns, shaders = _manifest()
        absent = [p for p in sorted(files) if not p.is_file()]
        if absent:
            raise ValueError('Fontes declaradas ausentes: ' + ', '.join(map(_name, absent)))
        declared_models.update(p for p in files if p.suffix == '.glb')
        declared_models.update(p.resolve() for pattern in patterns for p in _expand_glob(pattern) if p.is_file())
        authored = {p for p in SCENE.glob('*.py')}
        graph = _local_files(authored | {p for p in files if p.suffix in ('.cpp', '.slang')})
        return dict(version=_version(source), files=len(files), included_or_imported=len(graph['files']), globs=patterns, shaders=len(shaders))

    manifest = check('manifesto local, imports e includes', MANIFEST, source_manifest, 'Confira os caminhos CMake, includes e imports locais.')
    plan_result = check('autoria da planta', project.PLAN, lambda: authoring.execute('validate', plan=str(project.PLAN)), 'Corrija a planta de autoria.')
    district_file = project.district_path()
    if district_file is not None:
        district = check('autoria do bairro', district_file, lambda: authoring.execute('validate', district=str(district_file)), 'Corrija a composição de autoria.')
    else:
        district = None
        checked.append(dict(check='autoria do bairro', path='', status='não configurado'))
    plan = check('entradas do bake', SCENE / 'scene.json',
                 lambda: _source_scene(SCENE / 'scene.json', house.read_json(SCENE / 'scene.json')),
                 'Corrija câmera, iluminação, materiais e planta principal.')
    resources = {item['file'] for item in plan.assets} if plan is not None else set()
    if district and district_file is not None:
        try:
            assets = authoring.execute('query', district=str(district_file), kind='asset')['entities']
        except ValueError as error:
            if getattr(error, 'detail', {}).get('cause') != 'seleção vazia':
                checked.append(dict(check='referências do bairro', path=str(district_file), status='inválido', error=str(error)))
        else:
            resources.update(item['components']['resource'] for item in assets)
    for resource in sorted(resources):
        path = project.MODELS / resource
        check('contêiner GLB', path, lambda p=path: _glb(p), 'Confira o modelo GLB referenciado e seu caminho.')
    path = Path(args.package).resolve() if args.package else project.BUILD / 'casa.vig'
    package = None
    if args.package or path.exists():
        package = check('pacote VG10', path, lambda: _vig(path), 'Gere um pacote compatível com ' + _command('project', 'build'))
    else:
        checked.append(dict(check='pacote VG10', path=str(path), status='não verificado', reason='Pacote não gerado.', fix=_command('project', 'build')))
    index_path = path.with_suffix('.edit.json')
    index = None
    if package is not None:
        index = check('índice de edição', index_path, lambda: _edit_index(index_path, package, plan if not args.package else None),
                      'Gere novamente o pacote e o índice juntos com ' + _command('project', 'build'))
    else:
        checked.append(dict(check='índice de edição', path=str(index_path), status='não verificado', reason='Pacote indisponível ou inválido.'))
    failed = any(item['status'] == 'inválido' for item in checked)
    return dict(ok=not failed, status='inválido' if failed else 'fontes verificadas' if package is None else 'verificado no escopo local',
                checks=checked, manifest=manifest, plan=plan_result, district=district, package=package, edit_index=index,
                limitations=['Validação estática e do contêiner; não compila C++/SPIR-V, executa o bake, decodifica texturas ou valida a GPU.',
                             'Layout e tamanho do índice não provam que o pacote corresponde à versão atual de todas as fontes.'])


def _leaf(parser, handler, filtering=True):
    parser.set_defaults(handler=handler)
    if filtering:
        parser.add_argument('--filter', metavar='TEXTO', help='Filtra resultados por texto, sem distinção entre maiúsculas e minúsculas')
    return parser


def _limit(value):
    number = int(value)
    if number < 1:
        raise ValueError('O limite deve ser positivo')
    return number


def register(subparsers):
    _leaf(subparsers.add_parser('doctor', help='Sonda SDK, dependências e Vulkan sem janela'), _doctor)
    inspect = subparsers.add_parser('inspect', help='Inspeciona fontes, logs e alterações').add_subparsers(dest='subject', required=True)
    _leaf(inspect.add_parser('engine', help='Manifesto e fontes da engine'), _inspect_engine)
    module = _leaf(inspect.add_parser('module', help='Fontes e interfaces de um módulo'), _module)
    module.add_argument('module', choices=['renderer'])
    _leaf(inspect.add_parser('wiring', help='Fontes fora do build, módulos não usados e ligações de cabeçalhos'), _inspect_wiring)
    errors = _leaf(inspect.add_parser('errors', help='Mensagens encontradas nos logs recentes'), _inspect_errors)
    errors.add_argument('--log', metavar='TEXTO', help='Filtra pelo nome do log')
    errors.add_argument('--severity', choices=['error', 'warning'], help='Filtra pela gravidade')
    errors.add_argument('--limit', type=_limit, default=30, metavar='N', help='Máximo de mensagens por log')
    _leaf(inspect.add_parser('dependencies', help='Dependências declaradas para build e execução'), _inspect_dependencies)
    _leaf(inspect.add_parser('changes', help='Mudanças desde o último build bem-sucedido'), _inspect_changes)

    context = subparsers.add_parser('context', help='Localiza implementação, contratos e design').add_subparsers(dest='subject', required=True)
    renderer = _leaf(context.add_parser('module', help='Contexto de um módulo'), _module)
    renderer.add_argument('module', choices=['renderer'])
    entity = _leaf(context.add_parser('entity', help='Entidade e dependências fornecidas pela autoria'), _entity)
    entity.add_argument('entity', metavar='ID')
    source = entity.add_mutually_exclusive_group()
    source.add_argument('--plan', metavar='ARQUIVO', help='Consulta uma planta')
    source.add_argument('--district', metavar='ARQUIVO', help='Consulta um bairro')
    feature = _leaf(context.add_parser('feature', help='Regra de design e estado nativo de uma funcionalidade'), _feature)
    feature.add_argument('feature', choices=['destruction', *_SYSTEMS])
    dependency = _leaf(context.add_parser('dependencies', help='Cadeia de dependências de um sistema'), _dependencies_of)
    dependency.add_argument('dependency', choices=['lighting', *_SYSTEMS])

    validate = subparsers.add_parser('validate', help='Valida fontes, referências e pacote sem build').add_subparsers(dest='subject', required=True)
    project = _leaf(validate.add_parser('project', help='Valida o projeto nativo'), _validate, filtering=False)
    project.add_argument('--package', metavar='ARQUIVO', help='Exige validação de um pacote VG10 indicado')
