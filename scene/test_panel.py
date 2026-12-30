"""Painel de criaturas (creature_panel.cpp) sem janela, com respostas do `Shelf` verdadeiro.

Compila `panel_probe.cpp` em pasta temporária com o compilador e as opções da build existente.
"""
from copy import deepcopy
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

import species_schema as schema
import test_creature
import test_species

IMGUI = 'build/_deps/imgui-src/'
SOURCES = (*test_creature.SOURCES[:-1], 'src/actors/habitat.cpp', 'src/editor/creature_lab.cpp', 'src/editor/creature_view.cpp',
           'src/editor/creature_panel.cpp', 'src/ui/workspace.cpp', 'src/editor/palette.cpp', IMGUI + 'imgui.cpp',
           IMGUI + 'imgui_draw.cpp', IMGUI + 'imgui_tables.cpp', IMGUI + 'imgui_widgets.cpp', 'tests/native/panel_probe.cpp')


class PanelTests(test_species.ShelfCase):
    @classmethod
    def setUpClass(cls):
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.probe = test_creature.compile_probe(Path(folder.name), SOURCES)

    def test_restart_and_republish(self):
        value, _, analysis = self.with_stages()
        value['publicada'] = analysis['digest']
        self.shelf.write(schema.validate(value))
        opened = self.ask('open', id=value['id'])
        broken = deepcopy(opened['especie'])
        broken['corpo']['estagios'] = []
        script = dict(aberta=opened, quebrada=broken, publicar='Publicar de novo')
        done = subprocess.run([self.probe], input=json.dumps(script), capture_output=True, text=True, check=False)
        self.assertEqual(done.returncode, 0, done.stderr)
        answer = json.loads(done.stdout)
        # O pacote do modelo pode ter se perdido: publicar de novo continua possível.
        self.assertEqual(answer['pedido'], dict(op='publish'))
        # Reiniciar com uma ficha que não dá mais para simular esvazia a sala e diz o motivo.
        self.assertTrue(answer['solta'])
        # A sala de teste só ocupa o som com o teste correndo e na tela.
        self.assertEqual(answer['som'], [1, 0, 0, 1, 0])
        self.assertEqual(answer['passos'], [0, 1])
        self.assertFalse(answer['sala'])
        self.assertIn('/corpo/estagios', answer['motivo'])
