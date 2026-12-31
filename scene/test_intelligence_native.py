"""Publicação offline e execução nativa de um pacote cognitivo em projeto vazio."""
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import intelligence_compiler
import intelligence_source
from test_blueprint import ENGINE, SOURCES, compile_probe


def rule(action, objective, target, *, priority=1, pace=None, mood=None, conditions=(), factors=None, **timing):
    return dict(acao=action, objetivo=objective, prioridade=priority, condicoes=list(conditions),
                efeitos=['npc.expressao'] if mood else [], fatores=factors or {},
                execucao=dict(alvo=target, ritmo=pace, expressao=mood, **timing))


class IntelligenceNativeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = TemporaryDirectory()
        cls.addClassCleanup(temporary.cleanup)
        sources = tuple('tests/native/intelligence_probe.cpp' if src == 'tests/native/blueprint_probe.cpp' else src
                        for src in SOURCES)
        cls.probe = compile_probe(Path(temporary.name) / 'agora', sources, ('-iquote', ENGINE / 'src'))

    def test_offline_package_decision_and_native_execution(self):
        profiles = {
            'calculo': dict(tracos={'pulso': 0.0}, objetivos={'rotina': 1, 'socorro': 2}, conhecimento=[], regras={
                'a': rule('npc.falar', 'rotina', 'aviso'),
                'b': rule('npc.falar', 'rotina', 'aviso', factors={'pulso': dict(peso=1, curva='linear')}),
                'urgente': rule('npc.falar', 'socorro', 'aviso', conditions=('pessoa.estado',)),
            }),
            'trajeto': dict(tracos={}, objetivos={'rotina': 1}, conhecimento=[], regras={
                'ir': rule('npc.andar', 'rotina', 'prova/alvo/abrigo', pace=1, mood='Alegria'),
            }),
            'fala': dict(tracos={}, objetivos={'rotina': 1}, conhecimento=[], regras={
                'avisar': rule('npc.falar', 'rotina', 'aviso', mood='Medo'),
            }),
            'turno': dict(tracos={}, objetivos={'rotina': 1}, conhecimento=[], regras={
                'dormir': rule('npc.andar', 'rotina', 'prova/alvo/cama', priority=2, pace=1,
                               conditions=('relogio.entre',), horario={'de': '22:00', 'ate': '06:00'}),
                'oficio': rule('npc.andar', 'rotina', 'prova/alvo/abrigo', pace=1, permanencia=1),
                'casa': rule('npc.andar', 'rotina', 'prova/npc/turno', pace=1, permanencia=1),
            }),
        }
        individuals = {f'prova/npc/{name}': dict(perfil=name, ajuste={}) for name in profiles}
        with TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / 'projeto.json').write_text(
                json.dumps({'nome': 'Sonda cognitiva', 'planta': 'casa.json'}, ensure_ascii=False), encoding='utf-8')
            with patch.dict(os.environ, {'UMBRA_PROJECT': str(root)}):
                profiles_path, grants_path = intelligence_source.source_files()
                profiles_path.parent.mkdir()
                profiles_path.write_text(json.dumps(dict(formato=3, perfis=profiles, individuos=individuals)),
                                         encoding='utf-8')
                grants_path.write_text(json.dumps(dict(formato=2, fatos={}, vozes={})), encoding='utf-8')
                publication = intelligence_compiler.compile_project()
            self.assertEqual(publication['status'], 'published')
            probe = subprocess.run([self.probe, root / '.umbra/inteligencia.vig'],
                                   capture_output=True, text=True, timeout=15)
            diagnostic = f'saída:\n{probe.stdout}\nerro:\n{probe.stderr}'
            self.assertEqual(probe.returncode, 0, diagnostic)
            self.assertEqual(probe.stdout.splitlines(), ['decision', 'walk', 'stops', 'speech', 'clock'], diagnostic)
            self.assertEqual(probe.stderr, '')
