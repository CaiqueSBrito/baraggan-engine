"""Testes do montador de jogo (play.py) e da recusa de arquivos inválidos."""
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import play


def _write_json(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding='utf-8')


def _manifest(occ_id, title, pedido, local):
    return {
        'formato': 1,
        'id': occ_id,
        'rotulo': occ_id.upper(),
        'titulo': title,
        'contrato': {'pedido': pedido},
        'relogio': 72000,
        'local': local,
        'elenco': '',
        'abertura': {'olho': [0, 1.5, 0], 'frente': [0, 0, 1], 'cabine': False, 'degrau': None, 'aviso': ''},
        'kit': {'socorro': 0},
        'deposito': None,
        'disjuntor': None,
        'vestigios': [],
    }


def _find_binary():
    build = Path(__file__).resolve().parents[1] / 'build'
    for item in sorted(build.glob('*-engine')):
        if item.is_file() and os.access(item, os.X_OK):
            return item
    return None


class PlayTests(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name) / 'Meu Jogo'
        self.build = self.root / '.umbra'
        (self.build / 'ocorrencias' / 'caso-02').mkdir(parents=True)
        (self.build / 'casa.vig').write_bytes(b'pkg-main')
        (self.build / 'ocorrencias' / 'caso-02' / 'casa.vig').write_bytes(b'pkg-02')
        _write_json(self.root / 'projeto.json',
                    {'formato': 1, 'nome': 'Jogo Demo', 'descricao': 'Um teste', 'planta': 'plan.json'})
        for occ_id, title, local in (('caso-01', 'Primeiro caso', {'planta': 'plan.json'}),
                                     ('caso-02', 'Segundo caso', {'bairro': 'b.json', 'casa': 'A'}),
                                     ('caso-03', 'Terceiro caso', {'bairro': 'b.json', 'casa': 'B'})):
            _write_json(self.root / 'ocorrencias' / f'{occ_id}.json', _manifest(occ_id, title, 'Pedido', local))
        _write_json(self.root / 'cenas' / 'plan.json', {'rooms': {}})
        env = mock.patch.dict(os.environ, {'UMBRA_PROJECT': str(self.root)})
        env.start()
        self.addCleanup(env.stop)
        reasons = mock.patch.object(play, 'stale', lambda path: 'Falta preparar.' if path.stem == 'caso-03' else '')
        reasons.start()
        self.addCleanup(reasons.stop)

    def test_prepared_occurrences_enter_with_paths_that_resolve(self):
        out = self.root.parent / 'saida' / 'jogo.json'
        game, warnings = play.build_game(out)
        self.assertEqual((game['nome'], game['subtitulo']), ('Jogo Demo', 'Um teste'))
        self.assertEqual([o['id'] for o in game['ocorrencias']], ['caso-01', 'caso-02'])
        self.assertEqual(len(warnings), 1)
        self.assertIn('caso-03', warnings[0])
        paths = [game['fundo']['pacote']] + [o[k] for o in game['ocorrencias'] for k in ('manifesto', 'pacote')]
        for path in paths:
            self.assertFalse(Path(path).is_absolute())
            self.assertTrue((out.parent / path).resolve().is_file(), path)

    def test_model_attribution_survives_export_and_source_removal(self):
        import export
        note = self.root / 'modelos' / 'Transporte' / 'Creditos-Veiculos.txt'
        note.parent.mkdir(parents=True)
        note.write_text('Picape de José — CC BY 4.0', encoding='utf-8')
        (self.build / 'audio_credits.txt').write_text('Som da chuva', encoding='utf-8')
        for name in ('audio.pack', 'elenco.vig', 'movimento.vig'):
            (self.build / name).write_bytes(b'VACT')
        game, _ = play.build_game(self.build / 'jogo.json')
        credits = (self.build / game['creditos']).read_text(encoding='utf-8')
        self.assertIn('Som da chuva', credits)
        self.assertIn('Picape de José — CC BY 4.0', credits)
        destination = self.root.parent / 'distribuicao'
        export._data(game, self.build, destination)
        self.assertFalse((destination / 'clima').exists())
        note.unlink()
        updated, _ = play.build_game(self.build / 'jogo.json')
        self.assertNotIn('Picape de José', (self.build / updated['creditos']).read_text(encoding='utf-8'))
        exported = json.loads((destination / 'jogo.json').read_text(encoding='utf-8'))
        self.assertEqual((destination / exported['creditos']).read_text(encoding='utf-8'), credits)

    def _intelligence_source(self):
        import intelligence_source

        paths = intelligence_source.source_files()
        profile = {'tracos': {'cautela': 0.2}, 'objetivos': {'avisar': 3},
                   'regras': {'aviso': {'acao': 'npc.falar', 'objetivo': 'avisar',
                                        'prioridade': 1, 'condicoes': [], 'efeitos': [],
                                        'fatores': {'cautela': {'peso': 0.5, 'curva': 'linear'}},
                                        'execucao': {'alvo': 'aviso', 'ritmo': None, 'expressao': None}}},
                   'conhecimento': []}
        documents = ({'formato': intelligence_source.SOURCE_FORMAT, 'perfis': {'comum': profile},
                      'individuos': {'um': {'perfil': 'comum', 'ajuste': {}}}},
                     {'formato': intelligence_source.AUTHORIZATION_FORMAT, 'fatos': {}, 'vozes': {}})
        for path, document in zip(paths, documents):
            _write_json(path, document)
        for name in ('audio.pack', 'elenco.vig', 'movimento.vig'):
            (self.build / name).write_bytes(b'VACT')
        return paths

    def test_export_copies_only_current_published_intelligence(self):
        import export
        import pack

        paths = self._intelligence_source()
        pack.publish_intelligence()
        published = (self.build / 'inteligencia.vig').read_bytes()
        game, _ = play.build_game(self.build / 'jogo.json')
        destination = self.root.parent / 'distribuicao-inteligencia'
        export._data(game, self.build, destination)
        self.assertEqual((destination / 'inteligencia.vig').read_bytes(), published)
        self.assertEqual(list(destination.rglob('inteligencia.vig')), [destination / 'inteligencia.vig'])
        for name in ('perfis.json', 'autorizacoes.json', 'publicacao.json'):
            self.assertEqual(list(destination.rglob(name)), [])
        for path in paths:
            path.unlink()
        game, _ = play.build_game(self.build / 'jogo.json')
        orphan_destination = self.root.parent / 'distribuicao-orfa'
        export._data(game, self.build, orphan_destination)
        self.assertFalse((orphan_destination / 'inteligencia.vig').exists())

    def test_export_refuses_unpublished_stale_or_corrupt_intelligence(self):
        import export
        import pack
        from structure import Invalid

        paths = self._intelligence_source()
        originals = tuple(path.read_bytes() for path in paths)
        destination = self.root.parent / 'distribuicao-inteligencia'
        game, _ = play.build_game(self.build / 'jogo.json')

        def files():
            return {path.relative_to(destination): path.read_bytes()
                    for path in destination.rglob('*') if path.is_file()}

        def refused():
            before = {path: path.read_bytes() for path in paths if path.is_file()}
            previous = files() if destination.exists() else None
            original_game = json.loads(json.dumps(game))
            with self.assertRaises(Invalid):
                export._data(game, self.build, destination)
            self.assertEqual(game, original_game)
            self.assertEqual({path: path.read_bytes() for path in paths if path.is_file()}, before)
            if previous is None:
                self.assertFalse(destination.exists())
            else:
                self.assertEqual(files(), previous)
                self.assertEqual((destination / 'inteligencia.vig').read_bytes(), published)

        published = None
        paths[1].unlink()
        refused()
        paths[1].write_bytes(originals[1])
        refused()
        pack.publish_intelligence()
        published = (self.build / 'inteligencia.vig').read_bytes()
        export._data(game, self.build, destination)
        paths[0].write_bytes(originals[0] + b' ')
        refused()
        paths[0].write_bytes(originals[0])
        paths[1].unlink()
        paths[1].symlink_to('ausente.json')
        refused()
        paths[1].unlink()
        paths[1].write_bytes(originals[1])
        package = self.build / 'inteligencia.vig'
        package.unlink()
        refused()
        package.write_bytes(b'corrompido')
        refused()

    def test_export_uses_only_runtime_climate_assets_and_refuses_missing_blob(self):
        import climate_assets
        import export
        from structure import Invalid

        project_file = self.root / 'projeto.json'
        declaration = json.loads(project_file.read_text(encoding='utf-8'))
        declaration['clima'] = 'panoramas.json'
        _write_json(project_file, declaration)
        _write_json(self.root / 'clima' / 'panoramas.json', {})
        source = self.build / 'clima'
        name = 'a' * 64 + '.pan'
        _write_json(source / 'panoramas.json',
                    {'formato': 1, 'panoramas': {'ceu': {'arquivo': name}}})
        with (source / name).open('wb') as blob:
            blob.truncate(climate_assets.PAYLOAD_BYTES)
        (source / 'sobra.pan').write_bytes(b'sobra')

        destination = self.root.parent / 'distribuicao-clima'
        export._climate(self.build, destination)
        moved = self.root.parent / 'origem-movida'
        self.build.rename(moved)
        copied = climate_assets.published_files(destination / 'clima' / 'panoramas.json')
        self.assertEqual({part.name for part in copied}, {'panoramas.json', name})
        for part in copied:
            self.assertEqual(part.resolve().parent, (destination / 'clima').resolve())
        self.assertEqual({part.name for part in (destination / 'clima').iterdir()},
                         {'panoramas.json', name})

        (moved / 'clima' / name).unlink()
        with self.assertRaises(Invalid) as caught:
            export._climate(moved, self.root.parent / 'distribuicao-incompleta')
        self.assertIn('clima', str(caught.exception))
        self.assertIn('incompletos', str(caught.exception))
        self.assertIn('climate prepare', str(caught.exception))

    def test_play_and_export_use_only_the_current_animation_revision(self):
        from types import SimpleNamespace

        import animation_library
        import export
        from structure import Invalid
        from test_actors import person
        from test_animation_controller import RUN, graph
        from test_cast_cli import _append_animation

        for path in (self.root / 'ocorrencias').glob('*.json'):
            path.unlink()
        cast = self.root / 'elenco'
        cast.mkdir()
        person(cast / 'teste.glb', naming=5)
        _write_json(cast / 'elenco.json', {'characters': [dict(id='pessoa', name='Pessoa', file='teste.glb')]})
        source = self.root.parent / 'gestos.glb'
        person(source, naming=3)
        _append_animation(source, 'Primeiro', 'mixamorig:LeftForeArm',
                          [(0, 0, 0, 1), (.70710678, 0, 0, .70710678), (0, 0, 0, 1)],
                          times=(0, .5, 1.))
        _append_animation(source, 'Segundo', 'mixamorig:LeftForeArm',
                          [(0, 0, 0, 1), (0, .70710678, 0, .70710678), (0, 0, 0, 1)],
                          times=(0, .5, 1.))
        imported = animation_library.request(dict(op='import', file=str(source),
                                                  credits={'autor': 'Autor dos gestos', 'licenca': 'Licença dos gestos'}))
        first, second = imported['added']

        def command(*args):
            result = subprocess.run([RUN, '--project', self.root, 'animation', *args, '--json'],
                                    capture_output=True, text=True, check=True)
            return json.loads(result.stdout)

        profile = command('profile-save', '--source', imported['id'], '--body', 'elenco/teste.glb',
                          '--name', 'Perfil nativo')
        definition = graph(first)
        definition['states']['segundo'] = dict(type='clip', clip=second)
        definition['transitions'][1]['to'] = 'segundo'
        definition['transitions'].append({'from': 'segundo', 'to': 'auto', 'wait_end': True})
        graph_file = self.root.parent / 'grafo.json'
        _write_json(graph_file, definition)
        command('controller-apply', 'gesticular', str(graph_file))
        command('controller-bind', '--model', 'pessoa', '--controller', 'gesticular', '--profile', profile['id'])

        for name in ('audio.pack', 'elenco.vig', 'movimento.vig'):
            (self.build / name).write_bytes(b'VACT')
        (self.build / 'elenco_creditos.txt').write_text('Crédito do corpo', encoding='utf-8')
        output = self.root.parent / 'saida' / 'jogo.json'
        args = SimpleNamespace(output=output, nome=None)
        manifest = self.build / 'animacao.json'
        world = (self.build / 'casa.vig').read_bytes()

        def distribution(folder):
            return {path.relative_to(folder): path.read_bytes() for path in folder.rglob('*') if path.is_file()}

        with mock.patch('pack.ensure'), mock.patch.object(export, '_motor'):
            play.handle(args)
            initial = manifest.read_bytes()
            initial_document = json.loads(initial)
            self.assertEqual(set(initial_document['poses']['pessoa']['clips']), {first, second})
            first_binary = self.build / initial_document['binary']
            first_inode = first_binary.stat().st_ino
            manifest_inode = manifest.stat().st_ino
            play.handle(args)
            self.assertEqual(manifest.read_bytes(), initial)
            self.assertEqual((manifest.stat().st_ino, first_binary.stat().st_ino), (manifest_inode, first_inode))

            animation_library.request(dict(op='set', id=first, speed=2.0))
            play.handle(args)
            current = manifest.read_bytes()
            binary = self.build / json.loads(current)['binary']
            self.assertNotEqual(current, initial)
            self.assertNotEqual(binary, first_binary)
            current_pose = json.loads(current)['poses']['pessoa']['clips']
            original_pose = initial_document['poses']['pessoa']['clips']
            self.assertNotEqual(current_pose[first]['key'], original_pose[first]['key'])
            self.assertEqual(current_pose[second]['key'], original_pose[second]['key'])
            self.assertEqual((self.build / 'casa.vig').read_bytes(), world)
            credits = (self.build / 'creditos.txt').read_text(encoding='utf-8')
            self.assertEqual(credits.count('Autor dos gestos'), 1)
            self.assertEqual(credits.count('Crédito do corpo'), 1)

            result = export.export(self.root.parent / 'distribuicao', quiet=True)
            folder = Path(result['pasta'])
            data = folder / 'dados'
            self.assertEqual((data / 'animacao.json').read_bytes(), current)
            self.assertEqual((data / binary.name).read_bytes(), binary.read_bytes())
            self.assertEqual((data / 'creditos.txt').read_text(encoding='utf-8'), credits)
            exported_game = json.loads((data / 'jogo.json').read_bytes())
            played_game = json.loads(output.read_bytes())
            self.assertEqual(exported_game['nome'], played_game['nome'])
            self.assertEqual(exported_game['ocorrencias'], played_game['ocorrencias'])
            self.assertEqual((data / exported_game['fundo']['pacote']).read_bytes(), world)
            self.assertFalse((data / first_binary.name).exists())
            self.assertFalse((data / 'animacoes').exists())
            previous = distribution(folder)
            prepare = export._prepare

            for kind in ('manifest', 'binary', 'truncated'):
                with self.subTest(kind=kind):
                    def damage(report):
                        receipt = prepare(report)
                        if kind == 'manifest':
                            manifest.unlink()
                        elif kind == 'binary':
                            binary.unlink()
                        else:
                            binary.write_bytes(b'')
                        return receipt

                    saved_binary = binary.read_bytes()
                    try:
                        with mock.patch.object(export, '_prepare', side_effect=damage):
                            with self.assertRaises(Invalid):
                                export.export(self.root.parent / 'distribuicao', quiet=True)
                        self.assertEqual(distribution(folder), previous)
                    finally:
                        manifest.write_bytes(current)
                        binary.write_bytes(saved_binary)

            preserved = self.root / 'animacoes' / imported['sources'][imported['id']]['file']
            saved_source = preserved.read_bytes()
            saved_output = output.read_bytes()
            try:
                preserved.unlink()
                with self.assertRaises(Invalid):
                    play.handle(args)
                self.assertEqual(output.read_bytes(), saved_output)
                with self.assertRaises(Invalid):
                    export.export(self.root.parent / 'distribuicao', quiet=True)
                self.assertEqual(distribution(folder), previous)
            finally:
                preserved.write_bytes(saved_source)

            command('controller-bind', '--model', 'pessoa', '--off')
            export.export(self.root.parent / 'distribuicao', quiet=True)
            self.assertFalse((data / 'animacao.json').exists())
            self.assertFalse(list(data.glob('animacao-*.bin')))
            final_credits = (data / 'creditos.txt').read_text(encoding='utf-8')
            self.assertNotIn('Autor dos gestos', final_credits)
            self.assertIn('Crédito do corpo', final_credits)

    def test_name_override_and_project_without_occurrences(self):
        for item in (self.root / 'ocorrencias').glob('*.json'):
            item.unlink()
        game, warnings = play.build_game(self.build / 'jogo.json', name='Outro nome')
        self.assertEqual((game['nome'], game['ocorrencias'], warnings), ('Outro nome', [], []))

    def test_marked_start_is_the_title_background(self):
        _write_json(self.root / 'cenas' / 'plan.json',
                    {'rooms': {}, 'studio': {'start': {'A': {'position': [2, 0, 3], 'yaw': 90}}}})
        back = play.build_game(self.build / 'jogo.json')[0]['fundo']
        self.assertEqual(back['olho'], [2, 1.6, 3])
        for got, expected in zip(back['alvo'], (3, 1.6, 3)):
            self.assertAlmostEqual(got, expected)

    def test_missing_background_says_how_to_fix(self):
        (self.build / 'casa.vig').unlink()
        with self.assertRaises(ValueError) as caught:
            play.build_game(self.build / 'jogo.json')
        self.assertIn('fundo.pacote', str(caught.exception))
        self.assertIn('Correção:', str(caught.exception))

    def test_write_game_atomic(self):
        with TemporaryDirectory() as tmp:
            target = Path(tmp) / 'nested' / 'jogo.json'
            play.write_game(target, {'formato': 1, 'nome': 'Demo'})
            self.assertTrue(target.is_file())
            loaded = json.loads(target.read_text(encoding='utf-8'))
            self.assertEqual(loaded['nome'], 'Demo')
            leftovers = [p for p in target.parent.iterdir() if p.name.endswith('.tmp')]
            self.assertEqual(leftovers, [])

    def test_engine_rejects_invalid_game_spec(self):
        binary = _find_binary()
        if binary is None:
            self.skipTest('executável do motor não encontrado em engine/build')
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'bg.bin').write_bytes(b'x')

            cases = [
                ('formato', {'formato': 2, 'nome': 'Demo', 'fundo': {
                    'pacote': 'bg.bin', 'olho': [0, 1, 0], 'alvo': [0, 1, 1], 'periodo': 'dusk', 'clima': 'rain'}},
                 'formato'),
                ('periodo', {'formato': 1, 'nome': 'Demo', 'fundo': {
                    'pacote': 'bg.bin', 'olho': [0, 1, 0], 'alvo': [0, 1, 1], 'periodo': 'invalido', 'clima': 'rain'}},
                 'fundo.periodo'),
                ('pacote', {'formato': 1, 'nome': 'Demo', 'fundo': {
                    'pacote': 'bg.bin', 'olho': [0, 1, 0], 'alvo': [0, 1, 1], 'periodo': 'day', 'clima': 'dry'},
                    'ocorrencias': [{'id': 'c1', 'titulo': 'Um', 'manifesto': 'bg.bin', 'pacote': 'falta.bin'}]},
                 'ocorrencias[0].pacote'),
            ]
            for label, payload, expected in cases:
                bad = root / f'bad-{label}.json'
                _write_json(bad, payload)
                proc = subprocess.run([str(binary), '--jogo', str(bad)],
                                      capture_output=True, text=True, check=False)
                self.assertNotEqual(proc.returncode, 0, msg=f'caso {label} deveria falhar')
                self.assertIn(expected, proc.stderr)
                self.assertIn('Correção:', proc.stderr)


if __name__ == '__main__':
    unittest.main()
