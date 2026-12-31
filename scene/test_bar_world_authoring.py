import json
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
import unittest

import editing

ROOT = Path(__file__).resolve().parents[2]
ENGINE = ROOT / 'engine'


class BarWorldAuthoringTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory(prefix='bar-world-authoring-', dir='/var/tmp')
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        scenes = self.root / 'cenas'
        scenes.mkdir()
        self.scene = scenes / 'district.json'
        self.scene.write_text('{"format":1,"buildings":[]}', encoding='utf-8')
        shutil.copyfile(ENGINE / 'templates' / 'bairro' / 'cenas' / 'plan.json', scenes / 'plan.json')
        (self.root / 'projeto.json').write_text(
            '{"nome":"BAR","planta":"plan.json","bairro":"district.json"}', encoding='utf-8')
        self.bar('world', 'create', '--size', '64x64', '--spacing', '1', '--grid-region', '8')

    def bar(self, *args, engine=False, body=None, ok=True):
        command = ([str(ENGINE / 'run'), '--project', str(self.root), 'bar', *args] if engine
                   else [str(ROOT / 'bar'), *args, '--project', str(self.root)])
        env = dict(os.environ, TMPDIR=str(self.root), OPENBLAS_NUM_THREADS='1', OMP_NUM_THREADS='1',
                   PYTHONDONTWRITEBYTECODE='1', UMBRA_CACHE=str(self.root / 'cache'),
                   UMBRA_CONFIG_DIR=str(self.root / 'config'), XDG_CACHE_HOME=str(self.root / 'xdg-cache'),
                   XDG_CONFIG_HOME=str(self.root / 'xdg-config'), XDG_DATA_HOME=str(self.root / 'xdg-data'))
        env.pop('UMBRA_PROJECT', None)
        result = subprocess.run([*command, '--json'], input=json.dumps(body) if body is not None else None,
                                text=True, capture_output=True, cwd=ROOT, env=env, timeout=60)
        self.assertEqual(result.returncode, 0 if ok else 1, result.stdout or result.stderr)
        response = json.loads(result.stdout)
        self.assertIs(response['ok'], ok, response)
        return response

    def document(self):
        return editing.Document(self.scene, neighborhood=True)

    def files(self):
        return self.scene.read_bytes(), self.document().history.read_bytes()

    def test_recipe_undo_redo_and_enable(self):
        before = self.document().world
        count = len(self.bar('history')['undo'])
        steps = [dict(cmd='world spawn', at=[3, 4]),
                 dict(cmd='layer add', layer='detalhe'),
                 dict(cmd='world enable', enabled=False)]
        self.bar('run', '-', body=steps, engine=True)
        world = self.document().world
        self.assertEqual(world['spawn'], [3, 4])
        self.assertIs(world['enabled'], False)
        self.assertEqual(next(layer for layer in world['layers'] if layer['id'] == 'detalhe'),
                         dict(id='detalhe', stage='finish', enabled=True, delta={}))
        self.assertEqual(len(self.bar('history')['undo']), count + 1)
        self.bar('undo')
        self.assertEqual(self.document().world, before)
        self.bar('redo', engine=True)
        self.assertEqual(self.document().world, world)
        self.bar('world', 'enable', '--enabled', 'true')
        self.assertIs(self.document().world['enabled'], True)
        self.bar('world', 'enable', '--enabled', 'false', engine=True)
        self.assertIs(self.document().world['enabled'], False)

    def test_rejections_leave_scene_and_history_unchanged(self):
        self.bar('layer', 'add', '--layer', 'detalhe')
        self.bar('terrain', 'raise', '--at', '20,20', '--radius', '2', '--amount', '10')
        before = self.files()
        for args in [
            ('world', 'enable', '--enabled', 'sim'),
            ('world', 'enable'),
            ('layer', 'add', '--layer', 'detalhe'),
            ('world', 'spawn', '--at', '100,100'),
            ('world', 'spawn', '--at', '19,20'),
        ]:
            with self.subTest(args=args):
                self.bar(*args, ok=False)
                self.assertEqual(self.files(), before)
        self.bar('run', '-', body=[dict(cmd='world spawn', at=[3, 4]),
                                   dict(cmd='layer add', layer='detalhe')], engine=True, ok=False)
        self.assertEqual(self.files(), before)
        self.bar('run', '-', body=[dict(cmd='world enable', enabled='false')], ok=False)
        self.assertEqual(self.files(), before)

    def test_preview_apply_across_entrypoints_and_stale_revision(self):
        before = self.files()
        preview = self.bar('world', 'spawn', '--at', '2,3', '--relative', '4,5', '--preview')
        self.assertEqual(self.files(), before)
        self.bar('apply', '--proposal', '-', body=preview, engine=True)
        self.assertEqual(self.document().world['spawn'], [6, 8])
        stale = self.bar('layer', 'add', '--layer', 'outra', '--preview', engine=True)
        self.bar('world', 'spawn', '--at', '8,8')
        before = self.files()
        self.bar('apply', '--proposal', '-', body=stale, ok=False)
        self.assertEqual(self.files(), before)
        fresh = self.bar('layer', 'add', '--layer', 'outra', '--preview', engine=True)
        self.bar('apply', '--proposal', '-', body=fresh)
        self.assertTrue(any(layer['id'] == 'outra' and layer['enabled']
                            for layer in self.document().world['layers']))


if __name__ == '__main__':
    unittest.main()
