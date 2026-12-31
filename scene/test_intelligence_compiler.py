"""Provas isoladas da publicação cognitiva offline."""
from copy import deepcopy
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import blueprint
import intelligence_compiler as compiler
import intelligence_source as source
import pack
from structure import Invalid


class IntelligenceCompilerTests(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        (self.root / 'projeto.json').write_text(json.dumps({'nome': 'Teste', 'planta': 'casa.json'}), encoding='utf-8')
        environment = patch.dict(os.environ, {'UMBRA_PROJECT': str(self.root)})
        environment.start()
        self.addCleanup(environment.stop)
        self.paths = source.source_files()
        self.paths[0].parent.mkdir()
        rule = {'acao': 'npc.andar', 'objetivo': 'buscar', 'prioridade': 1,
                'condicoes': ['npc.andando'], 'efeitos': ['npc.expressao'],
                'fatores': {'cautela': {'peso': 0.5, 'curva': 'linear'}}}
        profile = {'tracos': {'cautela': 0.2, 'energia': 0.1}, 'objetivos': {'buscar': 3, 'esperar': 2},
                   'regras': {'mover': rule}, 'conhecimento': []}
        changed = deepcopy(rule)
        changed['prioridade'] = 5
        changed['fatores']['cautela'] = {'peso': -0.7, 'curva': 'quadratica'}
        self.document = {'formato': source.SOURCE_FORMAT, 'perfis': {'comum': profile}, 'individuos': {
            'um': {'perfil': 'comum', 'ajuste': {'conhecimento': ['fato.um']}},
            'dois': {'perfil': 'comum', 'ajuste': {'conhecimento': ['fato.dois']}},
            'tres': {'perfil': 'comum', 'ajuste': {'regras': {'mover': changed}, 'conhecimento': []}}}}
        self.grants = {'formato': source.AUTHORIZATION_FORMAT, 'fatos': {'um': ['fato.um'], 'dois': ['fato.dois']},
                       'vozes': {}}
        self.write_source()
        self.target = self.root / '.umbra' / 'inteligencia.vig'

    def write_source(self):
        for path, document in zip(self.paths, (self.document, self.grants)):
            path.write_text(json.dumps(document, ensure_ascii=False), encoding='utf-8')

    def cli(self, command):
        return subprocess.run([sys.executable, str(Path(compiler.__file__).resolve()), command],
                              capture_output=True, text=True, env=os.environ.copy())

    def assert_code(self, code, operation):
        with self.assertRaises(Invalid) as caught:
            operation()
        self.assertEqual(caught.exception.detail['code'], code)

    def assert_clean(self):
        self.assertEqual(list(self.target.parent.glob('.inteligencia-*.tmp')), [])

    def state(self, path):
        stat = path.stat()
        return path.read_bytes(), stat.st_ino, stat.st_mtime_ns

    def test_transactional_snapshot_is_read_only_and_monotonic(self):
        build = self.target.parent
        self.assertIsNone(pack.intelligence_publication())
        self.assertFalse(build.exists())

        def source_digest(snapshot):
            framed = b''.join(len(raw).to_bytes(8, 'little') + raw for raw in snapshot)
            return hashlib.sha256(framed).hexdigest()

        snapshot = source.read_source(self.paths)
        source_states = [self.state(path) for path in self.paths]
        self.assertEqual(compiler.compile_project()['status'], 'published')
        legacy_state = self.state(self.target)
        self.assertIsNone(pack.intelligence_publication())
        self.assertEqual({path.name for path in build.iterdir()}, {'inteligencia.vig', '.inteligencia.lock'})
        self.assertEqual(self.state(self.target), legacy_state)

        sentinels = [build / name for name in ('casa.vig', 'pacotes.json')]
        for path in sentinels:
            path.write_bytes(('sentinela ' + path.name).encode())
        sentinel_states = [self.state(path) for path in sentinels]

        published = pack.publish_intelligence(expected=snapshot)
        self.assertEqual(json.loads(json.dumps(published)), published)
        self.assertEqual(published, {
            'status': 'published', 'arquivo': str(self.target), 'individuos': 3,
            'bytes': len(legacy_state[0]), 'digest': hashlib.sha256(legacy_state[0]).hexdigest(),
            'source_digest': source_digest(snapshot),
        })
        publication = {**published, 'status': 'valid', 'snapshot': snapshot, 'payload': legacy_state[0]}
        receipt, = (build / 'dev' / 'inteligencia-publicada').glob('*/recibo.json')
        receipt_state = self.state(receipt)
        self.assertEqual(pack.intelligence_publication(), publication)
        self.assertEqual(self.state(self.target), legacy_state)
        self.assertEqual([self.state(path) for path in self.paths], source_states)

        with self.paths[0].open('ab') as stream:
            stream.write(b'\n  ')
        updated = source.read_source(self.paths)
        source_states = [self.state(path) for path in self.paths]
        self.assertEqual(pack.intelligence_publication(), publication)
        self.assert_code('intelligence_source_changed', lambda: pack.publish_intelligence(expected=snapshot))
        self.assertEqual(pack.intelligence_publication(), publication)
        self.assertEqual(self.state(receipt), receipt_state)
        self.assertEqual(self.state(self.target), legacy_state)

        republished = pack.publish_intelligence(expected=updated)
        self.assertNotEqual(republished['source_digest'], published['source_digest'])
        self.assertEqual(republished, {**published, 'source_digest': source_digest(updated)})
        self.assertEqual(pack.intelligence_publication(), {
            **republished, 'status': 'valid', 'snapshot': updated, 'payload': legacy_state[0],
        })
        receipt_state = self.state(receipt)
        self.assertEqual(pack.publish_intelligence(expected=updated), {**republished, 'status': 'reused'})
        self.assertEqual(self.state(receipt), receipt_state)
        self.assertEqual(self.state(self.target), legacy_state)
        self.assertEqual(compiler.check_project()['status'], 'valid')
        self.assertEqual([self.state(path) for path in self.paths], source_states)
        self.assertEqual([self.state(path) for path in sentinels], sentinel_states)

    def test_transactional_failure_retains_old_generation_and_legacy_does_not_claim_receipt(self):
        snapshot_a = source.read_source(self.paths)
        published_a = pack.publish_intelligence(expected=snapshot_a)
        state_a = self.state(self.target)
        publication_a = {**published_a, 'status': 'valid', 'snapshot': snapshot_a, 'payload': state_a[0]}
        shelf = self.target.parent / 'dev' / 'inteligencia-publicada'
        receipt, = shelf.glob('*/recibo.json')
        receipt_state = self.state(receipt)

        def assert_generation_a():
            self.assertEqual(pack.intelligence_publication(), publication_a)
            self.assertEqual(self.state(self.target), state_a)
            self.assertEqual(self.state(receipt), receipt_state)
            self.assertEqual(list(shelf.iterdir()), [receipt.parent])
            self.assert_clean()

        objectives = self.document['perfis']['comum']['objetivos']
        objectives['buscar'] = 4
        self.write_source()
        snapshot_b = source.read_source(self.paths)
        read_package = compiler.read_package

        def read_then_change(path=None, *, include_memory=False):
            result = read_package(path, include_memory=include_memory)
            if path is not None and Path(path).match('.inteligencia-*.tmp'):
                self.assertNotEqual(Path(path).read_bytes(), state_a[0])
                objectives['buscar'] = 5
                self.write_source()
            return result

        with patch.object(compiler, 'read_package', side_effect=read_then_change):
            self.assert_code('intelligence_source_changed', lambda: pack.publish_intelligence(expected=snapshot_b))
        snapshot_c = source.read_source(self.paths)
        self.assertNotEqual(snapshot_c, snapshot_b)
        assert_generation_a()

        replace = os.replace
        candidate = None

        def fail_before_rename(staging, destination):
            nonlocal candidate
            if Path(destination) != self.target:
                return replace(staging, destination)
            candidate = Path(staging).read_bytes()
            raise OSError('falha controlada antes da troca')

        with patch.object(pack.os, 'replace', side_effect=fail_before_rename):
            with self.assertRaisesRegex(OSError, 'falha controlada antes da troca'):
                pack.publish_intelligence(expected=snapshot_c)
        assert_generation_a()

        self.assertEqual(compiler.compile_project()['status'], 'published')
        self.assertEqual(self.target.read_bytes(), candidate)
        self.assertIsNone(pack.intelligence_publication())
        self.assert_clean()

    def test_transactional_receipt_matches_commit_after_rename(self):
        snapshot_a = source.read_source(self.paths)
        pack.publish_intelligence(expected=snapshot_a)
        state_a = self.state(self.target)
        self.document['perfis']['comum']['objetivos']['buscar'] = 4
        self.write_source()
        snapshot_b = source.read_source(self.paths)
        replace = os.replace
        candidate = None

        def interrupt_after_rename(staging, destination):
            nonlocal candidate
            if Path(destination) != self.target:
                return replace(staging, destination)
            candidate = Path(staging).read_bytes()
            replace(staging, destination)
            raise RuntimeError('interrupção controlada')

        with patch.object(pack.os, 'replace', side_effect=interrupt_after_rename):
            with self.assertRaisesRegex(RuntimeError, 'interrupção controlada'):
                pack.publish_intelligence(expected=snapshot_b)

        state_b = self.state(self.target)
        self.assertNotEqual(state_b[0], state_a[0])
        self.assertNotEqual(state_b[1], state_a[1])
        self.assertEqual(state_b[0], candidate)
        publication = pack.intelligence_publication()
        self.assertIsNotNone(publication)
        self.assertEqual(publication['status'], 'valid')
        self.assertEqual(publication['snapshot'], snapshot_b)
        self.assertEqual(publication['payload'], candidate)
        self.assertEqual(publication['digest'], hashlib.sha256(candidate).hexdigest())
        self.assert_clean()

        # Altere um fato sem invalidar o formato nativo: o recibo deve detectar a troca.
        info = self.target.stat()
        receipt = (self.target.parent / 'dev' / 'inteligencia-publicada' /
                   f'{info.st_dev:x}-{info.st_ino:x}' / 'recibo.json')
        receipt_state = self.state(receipt)
        offset = state_b[0].index(b'"fato.um"') + len(b'"fato.u')
        with self.target.open('r+b') as stream:
            stream.seek(offset)
            stream.write(b'x')
        tampered = self.state(self.target)
        self.assertEqual(tampered[0], state_b[0][:offset] + b'x' + state_b[0][offset + 1:])
        self.assertEqual(tampered[1], state_b[1])
        profile = compiler.read_package()['um'][1]
        self.assertEqual(profile['objetivos']['buscar'], 4)
        self.assertEqual(profile['conhecimento'], ['fato.ux'])
        self.assert_code('invalid_intelligence_package', pack.intelligence_publication)
        self.assertEqual(self.state(self.target), tampered)
        self.assertEqual(self.state(receipt), receipt_state)

    def test_cold_cli_roundtrip_reuse_and_geometry_isolation(self):
        original = source.read_source(self.paths)
        baked = self.cli('bake')
        self.assertEqual(baked.returncode, 0, baked.stderr)
        self.assertEqual(json.loads(baked.stdout)['status'], 'published')
        checked = self.cli('check')
        self.assertEqual(checked.returncode, 0, checked.stderr)
        self.assertEqual(json.loads(checked.stdout)['status'], 'valid')
        expected = compiler._effective(original)
        self.assertEqual(compiler.read_package(), expected)
        tables = json.loads(self.target.read_bytes())
        self.assertEqual((len(tables['perfis']), len(tables['individuos'])), (2, 3))
        self.assertEqual(expected['um'][1]['conhecimento'], ['fato.um'])
        self.assertEqual(expected['dois'][1]['conhecimento'], ['fato.dois'])
        self.assertEqual(expected['tres'][1]['conhecimento'], [])
        self.assertEqual(expected['um'][1]['tracos'], {'cautela': 0.2, 'energia': 0.1})
        self.assertEqual(expected['um'][1]['objetivos'], {'buscar': 3, 'esperar': 2})
        self.assertEqual(expected['um'][1]['regras']['mover']['prioridade'], 1)
        self.assertEqual(expected['um'][1]['regras']['mover']['fatores']['cautela'],
                         {'peso': 0.5, 'curva': 'linear'})
        self.assertEqual(expected['tres'][1]['regras']['mover']['prioridade'], 5)
        self.assertEqual(expected['tres'][1]['regras']['mover']['fatores']['cautela'],
                         {'peso': -0.7, 'curva': 'quadratica'})
        self.assertEqual(set(p.name for p in self.target.parent.iterdir()), {'inteligencia.vig', '.inteligencia.lock'})
        self.assertEqual(source.read_source(self.paths), original)
        before = self.state(self.target)
        self.document['perfis']['comum']['tracos'] = dict(reversed(list(self.document['perfis']['comum']['tracos'].items())))
        self.document['individuos'] = dict(reversed(list(self.document['individuos'].items())))
        self.write_source()
        reordered = source.read_source(self.paths)
        self.assertEqual(compiler.compile_project()['status'], 'reused')
        self.assertEqual(self.state(self.target), before)
        self.assertEqual(source.read_source(self.paths), reordered)
        sentinels = [self.target.parent / name for name in ('casa.vig', 'casa.edit.json', 'pacotes.json')]
        for path in sentinels:
            path.write_bytes(('sentinela ' + path.name).encode())
        sentinel_states = [self.state(path) for path in sentinels]
        digest = pack._digest_casa()
        self.document['perfis']['comum']['objetivos']['buscar'] = 4
        self.write_source()
        changed = source.read_source(self.paths)
        stale = self.cli('check')
        self.assertEqual(stale.returncode, 1)
        self.assertEqual(json.loads(stale.stderr)['code'], 'intelligence_source_changed')
        self.assertEqual(compiler.compile_project()['status'], 'published')
        self.assertNotEqual(self.target.read_bytes(), before[0])
        self.assertEqual(compiler.read_package(), compiler._effective(changed))
        self.assertEqual(source.read_source(self.paths), changed)
        self.assertEqual([self.state(path) for path in sentinels], sentinel_states)
        self.assertEqual(pack._digest_casa(), digest)

    def test_invalid_source_and_failed_publications_preserve_previous(self):
        self.grants['fatos']['um'] = []
        self.write_source()
        self.assert_code('knowledge_unauthorized', compiler.compile_project)
        self.assertFalse(self.target.parent.exists())
        self.grants['fatos']['um'] = ['fato.um']
        self.write_source()
        compiler.compile_project()
        before = self.state(self.target)
        self.grants['fatos']['um'] = []
        self.write_source()
        invalid_source = source.read_source(self.paths)
        self.assert_code('knowledge_unauthorized', compiler.compile_project)
        self.assertEqual(self.state(self.target), before)
        self.assertEqual(source.read_source(self.paths), invalid_source)
        self.grants['fatos']['um'] = ['fato.um']
        self.document['perfis']['comum']['objetivos']['buscar'] = 8
        self.write_source()
        approved = source.read_source(self.paths)
        real_fsync = os.fsync

        def corrupt(fd):
            os.lseek(fd, 0, os.SEEK_SET)
            os.write(fd, b'!')
            real_fsync(fd)

        with patch.object(compiler.os, 'fsync', side_effect=corrupt):
            self.assert_code('invalid_intelligence_package', compiler.compile_project)
        self.assertEqual(self.state(self.target), before)
        self.assertEqual(source.read_source(self.paths), approved)
        self.assert_clean()
        for error in (OSError('falha simulada'), KeyboardInterrupt()):
            with self.subTest(error=type(error).__name__):
                with patch.object(compiler.os, 'replace', side_effect=error):
                    with self.assertRaises(type(error)):
                        compiler.compile_project()
                self.assertEqual(self.state(self.target), before)
                self.assertEqual(source.read_source(self.paths), approved)
                self.assert_clean()

        def change_source(fd):
            real_fsync(fd)
            self.paths[0].write_bytes(approved[0] + b' ')

        with patch.object(compiler.os, 'fsync', side_effect=change_source):
            self.assert_code('intelligence_source_changed', compiler.compile_project)
        self.assertEqual(self.state(self.target), before)
        self.assertEqual(self.paths[0].read_bytes(), approved[0] + b' ')
        self.assert_clean()
        self.paths[0].write_bytes(approved[0])
        self.assertEqual(compiler.compile_project()['status'], 'published')
        self.assertEqual(compiler.read_package(), compiler._effective(approved))
        self.assertEqual(source.read_source(self.paths), approved)
        self.assert_clean()

    def test_execution_roundtrip_and_invalid_argument_index(self):
        subject = 'bairro/npc/morador'
        self.document['individuos'][subject] = self.document['individuos'].pop('um')
        self.grants['fatos'][subject] = self.grants['fatos'].pop('um')
        rules = self.document['perfis']['comum']['regras']
        declaration = deepcopy(rules['mover'])
        rules['declaracao'] = declaration
        execution = {'alvo': 'bairro/lugar/praca', 'ritmo': 1.25, 'expressao': blueprint.moods()[0]}
        rules['mover']['execucao'] = execution
        self.write_source()
        original = source.read_source(self.paths)
        compiler.compile_project()
        reopened = compiler.read_package()
        self.assertEqual(reopened[subject][1]['regras']['mover']['execucao'], execution)
        self.assertNotIn('execucao', reopened[subject][1]['regras']['declaracao'])
        self.assertEqual(source.read_source(self.paths), original)
        before = self.state(self.target)
        document = json.loads(before[0])
        rule = next(rule for profile in document['perfis'] for rule in profile[4] if rule[10] is not None)
        rule[10][0] = len(document['ids'])
        standalone = self.root / 'leitura.vig'
        standalone.write_bytes(compiler._encode(document))
        self.assert_code('invalid_intelligence_package', lambda: compiler.read_package(standalone))
        self.assertEqual(self.state(self.target), before)

    def test_perception_and_voices_roundtrip_preserves_previous(self):
        rule = self.document['perfis']['comum']['regras']['mover']
        target = {'percepcao': 'pedido_ajuda', 'validade': 5}
        rule['execucao'] = {'alvo': target, 'ritmo': 1, 'expressao': blueprint.moods()[0]}
        self.grants['vozes'] = {'um': ['jogador', 'bairro/npc/voz']}
        self.write_source()
        compiler.compile_project()
        reopened = compiler.read_package()
        self.assertEqual(reopened['um'][1]['regras']['mover']['execucao']['alvo'], target)
        self.assertEqual(reopened['um'][2], ['bairro/npc/voz', 'jogador'])
        self.assertEqual(reopened['dois'][2], [])
        before = self.state(self.target)
        document = json.loads(before[0])
        rows = {document['ids'][row[0]]: row for row in document['individuos']}
        self.assertEqual(rows['um'][1], rows['dois'][1])
        rows['um'][3][0] = len(document['ids'])
        standalone = self.root / 'leitura.vig'
        standalone.write_bytes(compiler._encode(document))
        self.assert_code('invalid_intelligence_package', lambda: compiler.read_package(standalone))
        self.assertEqual(self.state(self.target), before)
        self.assertEqual(compiler.read_package(), reopened)
        valid = json.loads(before[0])
        for bad_target in ([True, 5], [1, 5], [0, True], [0, 0], [0, 31], [0], True):
            with self.subTest(alvo=bad_target):
                document = deepcopy(valid)
                arguments = next(rule[10] for profile in document['perfis'] for rule in profile[4]
                                 if rule[10] is not None)
                arguments[0] = bad_target
                standalone.write_bytes(compiler._encode(document))
                self.assert_code('invalid_intelligence_package', lambda: compiler.read_package(standalone))
                self.assertEqual(self.state(self.target), before)
        for bad_voices in ([True], [len(valid['ids'])], [rows['um'][0]], 'jogador'):
            with self.subTest(vozes=bad_voices):
                document = deepcopy(valid)
                next(row for row in document['individuos'] if document['ids'][row[0]] == 'um')[3] = bad_voices
                standalone.write_bytes(compiler._encode(document))
                self.assert_code('invalid_intelligence_package', lambda: compiler.read_package(standalone))
                self.assertEqual(self.state(self.target), before)

    def test_bake_v2_source_with_v1_grants(self):
        self.document['formato'] = 2
        self.document['perfis']['comum']['regras']['mover']['execucao'] = {
            'alvo': 'bairro/lugar/praca', 'ritmo': 1, 'expressao': blueprint.moods()[0]}
        self.grants = {'formato': 1, 'fatos': {'um': ['fato.um'], 'dois': ['fato.dois']}}
        self.write_source()
        original = source.read_source(self.paths)
        compiler.compile_project()
        self.assertEqual(compiler.read_package(), compiler._effective(original))
        self.assertEqual(compiler.read_package()['um'][2], [])
        self.assertEqual(source.read_source(self.paths), original)

    def test_bake_legacy_source_without_writing_it(self):
        self.document['formato'] = 1
        self.write_source()
        original = source.read_source(self.paths)
        compiler.compile_project()
        self.assertEqual(json.loads(self.target.read_bytes())['formato'], compiler.PACKAGE_FORMAT)
        self.assertEqual(compiler.read_package(), compiler._effective(original))
        self.assertEqual(source.read_source(self.paths), original)
        for _, profile, _ in compiler.read_package().values():
            for rule in profile['regras'].values():
                self.assertNotIn('execucao', rule)

    def test_reader_rejects_invalid_indices_versions_and_noncanonical_data(self):
        compiler.compile_project()
        before = self.state(self.target)
        valid = json.loads(before[0])
        cases = []
        for index in (-1, len(valid['ids'])):
            document = deepcopy(valid)
            document['individuos'][0][0] = index
            cases.append(document)
        for version in (True, 1, 2, compiler.PACKAGE_FORMAT + 1):
            document = deepcopy(valid)
            document['formato'] = version
            cases.append(document)
        document = deepcopy(valid)
        document['perfis'][0][1] = 'revisao-falsa'
        cases.append(document)
        document = deepcopy(valid)
        document['perfis'][0][4][0][4] = -1
        cases.append(document)
        standalone = self.root / 'leitura.vig'
        for document in cases:
            with self.subTest(document=document):
                standalone.write_bytes(compiler._encode(document))
                self.assert_code('invalid_intelligence_package', lambda: compiler.read_package(standalone))
                self.assertEqual(self.state(self.target), before)


if __name__ == '__main__':
    unittest.main()
