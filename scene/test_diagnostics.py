from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest import mock
import re
import unittest

import diagnostics
import unity_finishes


ALL = SimpleNamespace(filter=None)
CMAKE = '''project(Venn VERSION 1.0)
add_executable(vigilia-engine venn/main.cpp venn/case.cpp venn/case_save.cpp venn/deep.cpp
               venn/orphan.cpp venn/orphan_ui.cpp venn/allocator.cpp)
include(physics.cmake)
'''
PHYSICS = 'target_sources(vigilia-engine PRIVATE ${CMAKE_CURRENT_LIST_DIR}/venn/rubble.cpp)\n'
FILES = {
    'venn/main.cpp': '#include "case.hpp"\n#include "mid.hpp"\n#include "rubble.hpp"\n\nint main() { return 0; }\n',
    'venn/case.hpp': '#pragma once\n',
    'venn/case.cpp': '#include "case.hpp"\n',
    'venn/case_save.cpp': '#include "case.hpp"\n',
    'venn/mid.hpp': '#include "deep.hpp"\n',
    'venn/deep.hpp': '#pragma once\n',
    'venn/deep.cpp': '#include "deep.hpp"\n',
    'venn/rubble.hpp': '#pragma once\n',
    'venn/rubble.cpp': '#include "rubble.hpp"\n',
    'venn/orphan.hpp': '#pragma once\n',
    'venn/orphan.cpp': '#include "orphan.hpp"\n',
    'venn/orphan_ui.cpp': '#include "orphan.hpp"\n',
    'venn/allocator.cpp': '// Implementa a VMA, sem cabeçalho próprio.\n',
    'venn/loose.cpp': 'int helper() { return 1; }\n',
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
        self.assertEqual([item['path'] for item in self.wiring['unused_modules']], ['engine/venn/orphan.cpp'])
        unused = self.wiring['unused_modules'][0]
        self.assertEqual(unused['header'], 'engine/venn/orphan.hpp')
        self.assertEqual(unused['units'], ['engine/venn/orphan.cpp', 'engine/venn/orphan_ui.cpp'])

    def test_module_reached_through_another_header_is_used(self):
        unused = [item['path'] for item in self.wiring['unused_modules']]
        self.assertNotIn('engine/venn/deep.cpp', unused)
        self.assertIn('engine/venn/deep.hpp', self.wiring['reached_headers'])

    def test_suffixed_unit_follows_module_header(self):
        for item in self.wiring['unused_modules']:
            self.assertNotIn('engine/venn/case_save.cpp', item['units'])
        self.assertIn('engine/venn/case.hpp', self.wiring['reached_headers'])

    def test_unit_without_own_header_is_reported_separately(self):
        self.assertEqual([item['path'] for item in self.wiring['without_header']], ['engine/venn/allocator.cpp'])
        self.assertNotIn('engine/venn/allocator.cpp', [item['path'] for item in self.wiring['unused_modules']])

    def test_source_outside_cmake_is_reported(self):
        self.assertEqual([item['path'] for item in self.wiring['outside_build']], ['engine/venn/loose.cpp'])
        self.assertIsNone(self.wiring['outside_build'][0]['header'])

    def test_source_from_included_cmake_counts_as_built(self):
        self.assertIn('engine/physics.cmake', self.wiring['manifests'])
        self.assertNotIn('engine/venn/rubble.cpp', [item['path'] for item in self.wiring['outside_build']])
        self.assertNotIn('engine/venn/rubble.cpp', [item['path'] for item in self.wiring['unused_modules']])

    def test_consumers_skip_units_of_the_module(self):
        system = dict(roots=['engine/venn/case.cpp'], modules=['case'], data=[], build=[], tests=[])
        with mock.patch.dict(diagnostics._SYSTEMS, {'fixture': system}):
            dependencies = diagnostics._system_dependencies('fixture', ALL)
        self.assertEqual(dependencies['consumers'], ['engine/venn/main.cpp'])

    def test_unused_module_has_no_consumers_and_keeps_pending(self):
        system = dict(roots=['engine/venn/orphan.cpp'], modules=['orphan'], data=[], build=[], tests=[])
        with mock.patch.dict(diagnostics._SYSTEMS, {'fixture': system}):
            dependencies = diagnostics._system_dependencies('fixture', ALL)
        self.assertEqual(dependencies['consumers'], [])
        self.assertEqual([item.split(' ')[0] for item in dependencies['pending']], ['engine/venn/orphan.cpp'])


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
        scene_hpp = (engine / 'venn' / 'scene.hpp').read_text(encoding='utf-8')
        finishes_cpp = (engine / 'venn' / 'finishes.cpp').read_text(encoding='utf-8')
        light = (engine / 'venn' / 'light.slang').read_text(encoding='utf-8')
        cpp = int(re.search(r'constexpr uint32_t atlasLayerLimit = (\d+);', scene_hpp).group(1))
        finishes = int(re.search(r'\blayerLimit = (\d+)[;,]', finishes_cpp).group(1))
        shader_pages = int(re.search(r'int4 pages\[(\d+)\];', light).group(1))
        shader_layers = int(re.search(r'static const int atlasLayers = (\d+)', light).group(1))
        self.assertEqual(cpp, unity_finishes.ATLAS_LAYER_LIMIT)
        self.assertEqual(finishes, cpp)
        self.assertEqual(shader_layers, cpp)
        self.assertEqual(shader_pages * 4, cpp)


if __name__ == '__main__':
    unittest.main()
