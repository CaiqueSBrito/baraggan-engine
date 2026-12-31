"""Dependências locais, inclusive indiretas. Remova a exceção ao cortar o último caminho."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
# Pontos de integração existentes, não permissões para todos os arquivos com o mesmo prefixo.
CASE = {'case/case.cpp', 'case/case_control.cpp', 'case/case_creatures.cpp', 'case/case_field.cpp', 'case/case_save.cpp',
        'case/case_ui.cpp', 'case/incident.cpp', 'app/main.cpp', 'case/pilot.cpp', 'case/journey.cpp',
        'case/journey_scene.cpp'}
LEGACY = {
    'gameplay/exploration.hpp': CASE | {'animation/avatar.cpp', 'gameplay/devices.cpp', 'blueprint/domains/casa.cpp',
                               'blueprint/domains/caso.cpp', 'blueprint/domains/caso_partida.cpp', 'blueprint/domains/criaturas.cpp',
                               'blueprint/domains/itens.cpp', 'blueprint/domains/pessoas.cpp', 'blueprint/domains/inteligencia.cpp',
                               'gameplay/exploration.cpp', 'animation/hands.cpp',
                               'diagnostics/live.cpp', 'diagnostics/profile.cpp', 'diagnostics/replay.cpp', 'gameplay/scene_targets.cpp', 'gameplay/session.cpp',
                               'gameplay/driving.cpp',
                               'gameplay/exploration_animation.cpp',  # Implementa o passo lógico da própria Exploration.
                               'gameplay/snapshot.cpp'},
    'case/case.hpp': CASE,
    'case/incident.hpp': {'case/case.cpp', 'case/case_save.cpp', 'case/incident.cpp', 'case/journey_scene.cpp',
                          'app/main.cpp'},
    'editor/editor.hpp': {'editor/editor.cpp', 'editor/editor_blueprint.cpp', 'editor/editor_cast.cpp', 'editor/editor_creatures.cpp',
                   'editor/editor_drawer.cpp', 'editor/editor_frame.cpp', 'editor/editor_handles.cpp', 'editor/editor_inspector.cpp',
                   'editor/editor_outline.cpp', 'editor/editor_scene.cpp', 'editor/editor_session.cpp', 'editor/editor_stages.cpp',
                   'editor/editor_surface.cpp', 'editor/editor_tools.cpp', 'editor/editor_world.cpp', 'app/main.cpp', 'editor/palette.cpp'},
}


def dependencies(root=ROOT):
    includes = re.compile(r'^\s*#\s*include\s*["<]([^">]+)[">]', re.MULTILINE)
    units = sorted((root / 'src').rglob('*.cpp'))
    graph = {}
    pending = units.copy()
    while pending:
        source = pending.pop()
        if source in graph:
            continue
        edges = graph[source] = set()
        for name in includes.findall(source.read_text(encoding='utf-8')):
            for folder in (source.parent, root / 'src', root):
                target = (folder / name).resolve()
                if target.is_relative_to(root) and target.is_file():
                    edges.add(target)
                    pending.append(target)
                    break
    result = {}
    for unit in units:
        reached = set()
        pending = [unit]
        while pending:
            source = pending.pop()
            if source not in reached:
                reached.add(source)
                pending.extend(graph[source])
        result[unit.relative_to(root / 'src').as_posix()] = reached
    return result


class Boundaries(unittest.TestCase):
    def test_dependencies(self):
        graph = dependencies()
        for header, allowed in LEGACY.items():
            with self.subTest(header=header):
                actual = {unit for unit, deps in graph.items() if ROOT / 'src' / header in deps}
                self.assertSetEqual(actual, allowed, 'Dependência nova ou exceção vencida: ' + header)

    def test_world_units_do_not_reach_case_or_project_headers(self):
        graph = dependencies()
        src = ROOT / 'src'
        forbidden = {src / 'case' / 'case.hpp', src / 'case' / 'incident.hpp'}
        for unit, deps in graph.items():
            if not unit.startswith('world/'):
                continue
            with self.subTest(unit=unit):
                self.assertFalse(forbidden & deps, 'Unidade genérica depende de caso: ' + unit)
                self.assertFalse(any(dep.is_relative_to(src / 'case') for dep in deps),
                                 'Unidade genérica depende de diretório de projeto: ' + unit)

