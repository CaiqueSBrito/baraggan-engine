from copy import deepcopy
import json
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

from occurrence_editing import Desk, template
import project
import test_legacy_fixture

ROOT = Path(__file__).resolve().parents[2]


class BarParkingAuthoringTests(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory(prefix='bar-parking-', dir='/var/tmp')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        scenes = self.root / 'cenas'
        scenes.mkdir()
        self.world = scenes / 'mundo.json'
        self.world.write_text('{"format":1,"buildings":[]}', encoding='utf-8')
        shutil.copyfile(ROOT / 'engine/templates/bairro/cenas/plan.json', scenes / 'plan.json')
        source = test_legacy_fixture.SOURCE
        vehicle = json.loads((source / 'projeto.json').read_bytes())['veiculo']
        (self.root / 'modelos').symlink_to(source / 'modelos')
        shutil.copyfile(source / 'elencos.json', self.root / 'elencos.json')
        (self.root / 'projeto.json').write_text(json.dumps(dict(
            nome='Vaga', planta='plan.json', mundo='mundo.json', veiculo=vehicle)), encoding='utf-8')
        self.manifest = self.root / 'ocorrencias' / 'vaga.json'
        self.bar('world', 'create', '--size', '64x64', '--spacing', '2', '--grid-region', '8')

    def bar(self, *args, engine=False, body=None, ok=True):
        command = ([str(ROOT / 'engine/run'), '--project', str(self.root), 'bar'] if engine else
                   [str(ROOT / 'bar'), '--project', str(self.root)])
        env = dict(os.environ, PYTHONDONTWRITEBYTECODE='1', TMPDIR=str(self.root),
                   UMBRA_CACHE=str(self.root / 'cache'), UMBRA_CONFIG_DIR=str(self.root / 'config'),
                   XDG_CACHE_HOME=str(self.root / 'xdg-cache'), XDG_CONFIG_HOME=str(self.root / 'xdg-config'),
                   XDG_DATA_HOME=str(self.root / 'xdg-data'))
        env.pop('UMBRA_PROJECT', None)
        result = subprocess.run([*command, *args, '--json'], input=json.dumps(body) if body is not None else None,
                                text=True, capture_output=True, cwd=ROOT, env=env, timeout=30)
        self.assertEqual(result.returncode, 0 if ok else 1, result.stdout + result.stderr)
        payload = json.loads(result.stdout)
        self.assertIs(payload['ok'], ok, payload)
        return payload

    def create_occurrence(self, parking=False):
        draft = template([])
        draft.update(id='vaga', titulo='Vaga', elenco='venn',
                     local=dict(bairro='mundo.json', casa=None, revisao=''))
        draft['contrato'].update(contratante='Ana', cliente='Reis', endereco='Rua A', pedido='Inspecione.')
        draft['abertura'].update(cabine=True, olho=[0, 1.48, -8], degrau=[0, .17, -8])
        if parking:
            draft['abertura']['estacionamento'] = dict(posicao=[-15, 0, -8], graus=0)
        self.bar('occurrence', 'save', '--manifest', '-', body=draft)
        return self.bar('occurrence', 'show', '--id', 'vaga')

    def preview(self, at='15,0,-8', degrees='-270', **kwargs):
        return self.bar('occurrence', 'parking', '--id', 'vaga', '--at', at, '--degrees', degrees,
                        '--preview', **kwargs)

    def apply(self, proposal, **kwargs):
        return self.bar('occurrence', 'parking', '--proposal', '-', body=proposal, **kwargs)

    def state(self):
        history = self.world.parent / '.vigilia-history' / self.world.name
        return self.world.read_bytes(), self.manifest.read_bytes(), history.read_bytes()

    def test_preview_apply_reverse_and_anchors(self):
        for initially_parked in (False, True):
            with self.subTest(initially_parked=initially_parked):
                if self.manifest.exists():
                    self.manifest.unlink()
                initial = self.create_occurrence(initially_parked)
                before = self.state()
                draft = deepcopy(initial['manifest'])
                draft['abertura']['estacionamento'] = dict(posicao=[15, 0, -8], graus=-270)
                with mock.patch.dict(os.environ, {'UMBRA_PROJECT': str(self.root)}):
                    expected, _ = Desk(project.BUILD)._accept(draft, initial['token'], preview=True)
                self.assertEqual(self.state(), before)
                preview = self.preview()
                self.assertFalse(preview['saved'])
                self.assertEqual(preview['manifest']['abertura'], expected['abertura'])
                self.assertEqual(self.state(), before)
                applied = self.apply(preview, engine=True)
                self.assertTrue(applied['saved'])
                self.assertEqual(applied['parking']['graus'], 90)
                opened = self.bar('occurrence', 'show', '--id', 'vaga', engine=True)
                self.assertEqual(opened['manifest']['abertura'], applied['manifest']['abertura'])
                self.assertEqual(opened['token'], applied['token'])
                restored = self.apply(applied['reverse'])
                reopened = self.bar('occurrence', 'show', '--id', 'vaga')
                self.assertEqual(restored['manifest']['abertura'], reopened['manifest']['abertura'])
                self.assertEqual(reopened['manifest']['abertura'], initial['manifest']['abertura'])
                self.assertEqual(self.world.read_bytes(), before[0])
                self.assertEqual(self.state()[2], before[2])
                after_reverse = self.state()
                self.assertEqual(self.apply(applied['reverse'], ok=False)['detail']['code'], 'stale_revision')
                self.assertEqual(self.state(), after_reverse)
                opening = expected['abertura']
                print(json.dumps(dict(graus=opening['estacionamento']['graus'], olho=opening['olho'],
                                      degrau=opening['degrau'], restaurou_com_vaga=initially_parked),
                                 ensure_ascii=False), flush=True)

    def test_refusals_preserve_world_manifest_and_history(self):
        initial = self.create_occurrence()
        for at in ('400,0,0', '15,3,-8'):
            with self.subTest(at=at):
                before = self.state()
                self.preview(at=at, engine=(at == '15,3,-8'), ok=False)
                self.assertEqual(self.state(), before)
        before = self.state()
        self.bar('run', '-', body=[dict(cmd='terrain raise', at='0,0', radius=1, amount=.5),
                                   dict(cmd='occurrence parking', id='vaga', at='15,0,-8', degrees=0)], ok=False)
        self.assertEqual(self.state(), before)
        preview = self.preview()
        wrong = dict(preview['proposal'], source=str(self.root / 'outro.json'))
        self.assertEqual(self.apply(wrong, ok=False)['detail']['code'], 'stale_revision')
        self.assertEqual(self.state(), before)
        self.bar('terrain', 'raise', '--at', '0,16', '--radius', '1', '--amount', '.5')
        after_scene_edit = self.state()
        self.assertEqual(self.apply(preview, ok=False)['detail']['code'], 'stale_revision')
        self.assertEqual(self.state(), after_scene_edit)
        old_manifest_preview = self.preview()
        changed = dict(initial['manifest'], titulo='Outra edição')
        self.bar('occurrence', 'save', '--manifest', '-', '--token', initial['token'], body=changed)
        after_manifest_edit = self.state()
        self.assertEqual(self.apply(old_manifest_preview, ok=False)['detail']['code'], 'stale_revision')
        self.assertEqual(self.state(), after_manifest_edit)
        self.bar('occurrence', 'parking', '--id', 'vaga', '--at', '15,0,-8', '--degrees', '0',
                 '--token', initial['token'], '--preview', ok=False)
        self.assertEqual(self.state(), after_manifest_edit)
        applied = self.apply(self.preview())
        current = self.bar('occurrence', 'show', '--id', 'vaga')
        self.bar('occurrence', 'save', '--manifest', '-', '--token', current['token'],
                 body=dict(current['manifest'], titulo='Mais uma edição'))
        after_later_edit = self.state()
        self.assertEqual(self.apply(applied['reverse'], engine=True, ok=False)['detail']['code'], 'stale_revision')
        self.assertEqual(self.state(), after_later_edit)


if __name__ == '__main__':
    unittest.main()
