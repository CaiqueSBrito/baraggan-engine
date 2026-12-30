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
        note.unlink()
        updated, _ = play.build_game(self.build / 'jogo.json')
        self.assertNotIn('Picape de José', (self.build / updated['creditos']).read_text(encoding='utf-8'))
        exported = json.loads((destination / 'jogo.json').read_text(encoding='utf-8'))
        self.assertEqual((destination / exported['creditos']).read_text(encoding='utf-8'), credits)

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
