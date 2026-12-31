"""Provas isoladas da publicação cognitiva e do cursor de recuperação."""
from copy import deepcopy
import hashlib
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import bar_tx
import editing
import intelligence_document
import intelligence_source as source
from structure import Invalid


class IntelligenceDocumentTests(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        (self.root / 'projeto.json').write_text(json.dumps({'nome': 'Teste', 'planta': 'casa.json'}), encoding='utf-8')
        environment = patch.dict(os.environ, {'UMBRA_PROJECT': str(self.root)})
        environment.start()
        self.addCleanup(environment.stop)
        rule = {'acao': 'npc.andar', 'objetivo': 'buscar', 'prioridade': 1,
                'condicoes': ['npc.andando'], 'efeitos': ['npc.expressao'],
                'fatores': {'cautela': {'peso': 0.5, 'curva': 'linear'}}}
        profile = {'tracos': {'cautela': 0.2}, 'objetivos': {'buscar': 3},
                   'regras': {'mover': rule}, 'conhecimento': ['fato.um']}
        self.profiles = {'formato': source.SOURCE_FORMAT, 'perfis': {'comum': profile},
                         'individuos': {'um': {'perfil': 'comum', 'ajuste': {}}}}
        self.grants = {'formato': source.AUTHORIZATION_FORMAT, 'fatos': {'um': ['fato.um']}, 'vozes': {}}
        self.paths = source.source_files()
        self.paths[0].parent.mkdir(parents=True)
        self.original = (self.encode(self.profiles).replace(b'\n', b'\r\n'), self.encode(self.grants))
        for path, content in zip(self.paths, self.original):
            path.write_bytes(content)
        self.doc = intelligence_document.Document()
        candidate = deepcopy(self.profiles)
        candidate['perfis']['comum']['tracos']['cautela'] = 0.4
        self.candidate = self.encode(candidate)

    @staticmethod
    def encode(value):
        return (json.dumps(value, ensure_ascii=False, indent=2) + '\n').encode('utf-8')

    def assert_code(self, code, operation):
        with self.assertRaises(Invalid) as caught:
            operation()
        self.assertEqual(caught.exception.detail['code'], code)

    def apply(self, base=None, candidate=None):
        return bar_tx.commit_candidate(self.doc, base=base or self.original,
                                       state=candidate or self.candidate, changes=[], author='teste')

    def test_preview_without_writes(self):
        self.doc.preview(self.original, self.candidate)
        formatted = json.dumps(self.profiles, sort_keys=True).encode('utf-8')
        self.assert_code('no_changes', lambda: self.doc.preview(self.original, formatted))
        self.assertEqual(self.doc.read(), self.original)
        self.assertFalse((self.root / '.umbra').exists())

    def test_apply_undo_redo_preserve_bytes_and_other_files(self):
        sentinel = self.root / '.umbra' / 'sentinela.pack'
        sentinel.parent.mkdir(parents=True)
        sentinel.write_bytes(b'pacote intacto')
        self.assertEqual(self.apply(), {'undo': 1, 'redo': 0})
        reopened = intelligence_document.Document()
        self.assertEqual(reopened.read(), (self.candidate, self.original[1]))
        self.assertEqual(reopened.history(), {'undo': 1, 'redo': 0})
        self.assertEqual(reopened.publish('undo', batch={'base': reopened.read()}), {'undo': 0, 'redo': 1})
        self.assertEqual(reopened.read(), self.original)
        self.assertEqual(reopened.publish('redo', batch={'base': reopened.read()}), {'undo': 1, 'redo': 0})
        self.assertEqual(reopened.read(), (self.candidate, self.original[1]))
        self.assertEqual(sentinel.read_bytes(), b'pacote intacto')

    def test_changed_grants_refuse_commit_and_history_inverse(self):
        self.doc.preview(self.original, self.candidate)
        changed = self.original[1] + b'\n'
        self.paths[1].write_bytes(changed)
        self.assert_code('stale_revision', self.apply)
        self.assertEqual(self.doc.read(), (self.original[0], changed))
        self.assertFalse(self.doc.history_path.exists())
        self.paths[1].write_bytes(self.original[1])
        self.apply()
        journal = self.doc.history_path.read_bytes()
        self.paths[1].write_bytes(changed)
        current = self.doc.read()
        self.assert_code('stale_revision', lambda: self.doc.publish('undo', batch={'base': current}))
        self.assertEqual(self.doc.read(), current)
        self.assertEqual(self.doc.history_path.read_bytes(), journal)

    def test_interrupted_source_replace_rewinds_cursor_and_recovers(self):
        replace = editing._replace

        def fail_source(path, content):
            if path == self.paths[0]:
                raise OSError('falha simulada')
            return replace(path, content)

        with patch.object(editing, '_replace', side_effect=fail_source):
            with self.assertRaises(OSError):
                self.apply()
        reopened = intelligence_document.Document()
        self.assertEqual(reopened.read(), self.original)
        self.paths[1].write_bytes(self.original[1] + b'\n')
        self.assertEqual(reopened.history(), {'undo': 0, 'redo': 0})
        self.paths[1].write_bytes(self.original[1])
        self.assertEqual(self.apply(), {'undo': 1, 'redo': 0})
        self.assertEqual(reopened.history(), {'undo': 1, 'redo': 0})
        self.assertEqual(reopened.publish('undo', batch={'base': reopened.read()}), {'undo': 0, 'redo': 1})
        self.assertEqual(reopened.read(), self.original)

    def test_migration_guard_compares_only_effective_behavior(self):
        behavior = {key: value for key, value in self.profiles['perfis']['comum'].items()
                    if key != 'conhecimento'}
        canonical = json.dumps(behavior, sort_keys=True, ensure_ascii=False,
                               separators=(',', ':'), allow_nan=False).encode('utf-8')
        revision = hashlib.sha256(canonical).hexdigest()
        self.grants.update(formato=4, vozes={'um': ['jogador']},
                           memoria={'fato.um': {'sujeito': 'jogador', 'validade': 5,
                                                'importancia': 0.5, 'relatos': []}},
                           migracoes={'individuos': {}, 'fatos': {},
                                      'perfis': [['um', 'antigo', 'a' * 64, 'comum', revision]]})
        grants = self.encode(self.grants)
        self.paths[1].write_bytes(grants)
        base = (self.original[0], grants)
        with self.assertRaises(Invalid) as caught:
            self.doc.preview(base, self.candidate)
        self.assertEqual(caught.exception.detail['code'], 'invalid_intelligence_source')
        self.assertIn('migracoes.perfis', caught.exception.detail.values())
        unrelated = deepcopy(self.profiles)
        unrelated['perfis']['outro'] = deepcopy(unrelated['perfis']['comum'])
        unrelated['perfis']['outro']['tracos']['cautela'] = 0.7
        self.doc.preview(base, self.encode(unrelated))
        self.assertEqual(self.doc.read(), base)
        self.assertFalse((self.root / '.umbra').exists())

    def test_empty_history_and_stale_base_do_not_write(self):
        self.assert_code('empty_history', lambda: self.doc.publish('undo', batch={'base': self.original}))
        self.assert_code('stale_revision', lambda: self.doc.preview((b'antigo', self.original[1]), self.candidate))
        self.assertFalse((self.root / '.umbra').exists())


if __name__ == '__main__':
    unittest.main()
