from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest import mock
import json
import re
import unittest

import diagnostics
import unity_finishes


ALL = SimpleNamespace(filter=None)
CMAKE = '''project(Baraggan VERSION 1.0)
add_executable(vigilia-engine src/sample/main.cpp src/sample/case.cpp src/sample/case_save.cpp src/sample/deep.cpp
               src/sample/orphan.cpp src/sample/orphan_ui.cpp src/sample/allocator.cpp)
include(physics.cmake)
'''
PHYSICS = 'target_sources(vigilia-engine PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/sample/rubble.cpp)\n'
FILES = {
    'src/sample/main.cpp': '#include "case.hpp"\n#include "mid.hpp"\n#include "rubble.hpp"\n\nint main() { return 0; }\n',
    'src/sample/case.hpp': '#pragma once\n',
    'src/sample/case.cpp': '#include "case.hpp"\n',
    'src/sample/case_save.cpp': '#include "case.hpp"\n',
    'src/sample/mid.hpp': '#include "deep.hpp"\n',
    'src/sample/deep.hpp': '#pragma once\n',
    'src/sample/deep.cpp': '#include "deep.hpp"\n',
    'src/sample/rubble.hpp': '#pragma once\n',
    'src/sample/rubble.cpp': '#include "rubble.hpp"\n',
    'src/sample/orphan.hpp': '#pragma once\n',
    'src/sample/orphan.cpp': '#include "orphan.hpp"\n',
    'src/sample/orphan_ui.cpp': '#include "orphan.hpp"\n',
    'src/sample/allocator.cpp': '// Implementa a VMA, sem cabeçalho próprio.\n',
    'src/sample/loose.cpp': 'int helper() { return 1; }\n',
}


class WiringTests(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name).resolve()
        engine = root / 'engine'
        (engine / 'scene').mkdir(parents=True)
        (engine / 'CMakeLists.txt').write_text(CMAKE, encoding='utf-8')
        (engine / 'physics.cmake').write_text(PHYSICS, encoding='utf-8')
        for name, text in FILES.items():
            (engine / name).parent.mkdir(parents=True, exist_ok=True)
            (engine / name).write_text(text, encoding='utf-8')
        patcher = mock.patch.multiple(diagnostics, ROOT=root, ENGINE=engine, SCENE=engine / 'scene',
                                      MANIFEST=engine / 'CMakeLists.txt')
        patcher.start()
        self.addCleanup(patcher.stop)
        self.wiring = diagnostics._inspect_wiring(ALL)

    def test_unused_module_is_listed_with_all_units(self):
        self.assertEqual([item['path'] for item in self.wiring['unused_modules']], ['engine/src/sample/orphan.cpp'])
        unused = self.wiring['unused_modules'][0]
        self.assertEqual(unused['header'], 'engine/src/sample/orphan.hpp')
        self.assertEqual(unused['units'], ['engine/src/sample/orphan.cpp', 'engine/src/sample/orphan_ui.cpp'])

    def test_module_reached_through_another_header_is_used(self):
        unused = [item['path'] for item in self.wiring['unused_modules']]
        self.assertNotIn('engine/src/sample/deep.cpp', unused)
        self.assertIn('engine/src/sample/deep.hpp', self.wiring['reached_headers'])

    def test_suffixed_unit_follows_module_header(self):
        for item in self.wiring['unused_modules']:
            self.assertNotIn('engine/src/sample/case_save.cpp', item['units'])
        self.assertIn('engine/src/sample/case.hpp', self.wiring['reached_headers'])

    def test_unit_without_own_header_is_reported_separately(self):
        self.assertEqual([item['path'] for item in self.wiring['without_header']], ['engine/src/sample/allocator.cpp'])
        self.assertNotIn('engine/src/sample/allocator.cpp', [item['path'] for item in self.wiring['unused_modules']])

    def test_source_outside_cmake_is_reported(self):
        self.assertEqual([item['path'] for item in self.wiring['outside_build']], ['engine/src/sample/loose.cpp'])
        self.assertIsNone(self.wiring['outside_build'][0]['header'])

    def test_source_from_included_cmake_counts_as_built(self):
        self.assertIn('engine/physics.cmake', self.wiring['manifests'])
        self.assertNotIn('engine/src/sample/rubble.cpp', [item['path'] for item in self.wiring['outside_build']])
        self.assertNotIn('engine/src/sample/rubble.cpp', [item['path'] for item in self.wiring['unused_modules']])

    def test_consumers_skip_units_of_the_module(self):
        system = dict(roots=['engine/src/sample/case.cpp'], modules=['case'], data=[], build=[], tests=[])
        with mock.patch.dict(diagnostics._SYSTEMS, {'fixture': system}):
            dependencies = diagnostics._system_dependencies('fixture', ALL)
        self.assertEqual(dependencies['consumers'], ['engine/src/sample/main.cpp'])

    def test_unused_module_has_no_consumers_and_keeps_pending(self):
        system = dict(roots=['engine/src/sample/orphan.cpp'], modules=['orphan'], data=[], build=[], tests=[])
        with mock.patch.dict(diagnostics._SYSTEMS, {'fixture': system}):
            dependencies = diagnostics._system_dependencies('fixture', ALL)
        self.assertEqual(dependencies['consumers'], [])
        self.assertEqual([item.split(' ')[0] for item in dependencies['pending']], ['engine/src/sample/orphan.cpp'])


class SystemContextTests(unittest.TestCase):
    def test_four_systems_are_registered(self):
        self.assertEqual(sorted(diagnostics._SYSTEMS), ['ai', 'audio', 'clinic', 'dialogue'])

    def test_every_listed_file_and_section_exists(self):
        for key, system in diagnostics._SYSTEMS.items():
            with self.subTest(system=key):
                feature = diagnostics._system_feature(key, ALL)
                dependencies = diagnostics._system_dependencies(key, ALL)
                self.assertEqual([name for name in dependencies['consumers'] if Path(name).stem in system['modules']], [])
                self.assertEqual(dependencies['pending'], feature['pending'])
                self.assertEqual([item['path'] for item in feature['sources']], system['roots'])
                for item in feature['sources']:
                    self.assertTrue(item['exists'], item['path'])
                for section in feature['design']:
                    self.assertGreaterEqual(section['line'], 1, section['heading'])
                    self.assertTrue(section['excerpt'], section['heading'])
                for item in feature['data']:
                    self.assertTrue(item['exists'], item['path'])
                for item in dependencies['graph']['files']:
                    self.assertTrue((diagnostics.ROOT / item).is_file(), item)
                for entry in dependencies['build']:
                    self.assertTrue((diagnostics.ROOT / entry.split(':')[0]).exists(), entry)
                for item in feature['tests']:
                    self.assertTrue(item['exists'], item['path'])
                if not system['tests']:
                    self.assertEqual(feature['tests'], [])
                    self.assertIn('lista vazia', feature['tests_status'])

    def test_missing_heading_names_field_cause_and_fix(self):
        with self.assertRaisesRegex(ValueError, 'clinic.design.*Causa.*Correção'):
            diagnostics._section('clinic.design', 'VIGILIA_Design.md', '### Título inexistente')

    def test_validate_project_without_district(self):
        import os
        import projects

        with TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            with mock.patch.dict(os.environ, {'XDG_CONFIG_HOME': str(base / 'cfg')}):
                projects.create('SemBairro', base, 'casa', register=False)
            proj = base / 'SemBairro'
            with mock.patch.dict(os.environ, {'UMBRA_PROJECT': str(proj)}):
                result = diagnostics._validate(SimpleNamespace(package=None))
            self.assertIsNone(result['district'])
            by_check = {c['check']: c for c in result['checks']}
            self.assertEqual(by_check['autoria da planta']['status'], 'válido')
            self.assertEqual(by_check['autoria do bairro']['status'], 'não configurado')
            self.assertEqual(by_check['pacote VG10']['fix'], diagnostics._command('project', 'build'))


class AtlasLimitTests(unittest.TestCase):
    # Um número divergente entre C++, shader e Python gera textura errada sem erro; lê-se cada fonte.
    def test_layer_limit_agrees_across_cpp_shader_and_python(self):
        engine = diagnostics.ENGINE
        atlas = (engine / 'src/world/atlas.hpp').read_text(encoding='utf-8')
        light = (engine / 'shaders/light.slang').read_text(encoding='utf-8')
        cpp = int(re.search(r'constexpr uint32_t atlasLayerLimit = (\d+);', atlas).group(1))
        shader_layers = int(re.search(r'static const int atlasLayers = (\d+)', light).group(1))
        self.assertEqual(cpp, unity_finishes.ATLAS_LAYER_LIMIT)
        self.assertEqual(shader_layers, cpp)


class BuildWithoutProjectTests(unittest.TestCase):
    def test_snapshot_covers_the_engine_before_any_project_exists(self):
        with TemporaryDirectory() as folder:
            snapshot = Path(folder) / 'baseline.json'
            with mock.patch.object(diagnostics, 'SNAPSHOT', snapshot), \
                    mock.patch.object(diagnostics.project, 'configured', return_value=False), \
                    mock.patch.object(diagnostics.project, '_load', side_effect=AssertionError('leu um projeto')), \
                    mock.patch.object(diagnostics, '_manifest', side_effect=ValueError('sem projeto')):
                diagnostics.snapshot()
            files = json.loads(snapshot.read_text(encoding='utf-8'))['files']
        self.assertTrue(any(name.endswith('src/app/main.cpp') or name.endswith('CMakeLists.txt') for name in files))


if __name__ == '__main__':
    unittest.main()
