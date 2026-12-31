"""Integração dos comandos de artefatos pelas duas entradas do BAR."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class BarArtifactsTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.projects = [self.make_project('first'), self.make_project('second')]
        self.env = os.environ.copy()
        self.env.pop('UMBRA_CACHE', None)
        self.env.pop('UMBRA_PROJECT', None)

    def make_project(self, name):
        root = self.root / name
        (root / 'cenas').mkdir(parents=True)
        (root / 'projeto.json').write_text(json.dumps(dict(nome=name, planta='planta.json')))
        (root / 'cenas' / 'planta.json').write_text('{planta quebrada')
        return root

    def bar(self, *args, project=None, engine=False, ok=True):
        project = project or self.projects[0]
        command = ([str(ROOT / 'engine' / 'run'), '--project', str(project), 'bar'] if engine
                   else [str(ROOT / 'bar')])
        if not engine:
            args = (*args, '--project', str(project))
        result = subprocess.run([*command, *args, '--json'], cwd=ROOT, env=self.env,
                                text=True, capture_output=True)
        self.assertEqual(result.returncode, 0 if ok else 1, result.stderr + result.stdout)
        payload = json.loads(result.stdout)
        self.assertEqual(payload['ok'], ok)
        return payload

    def populate(self, project):
        script = '''
import json
from pathlib import Path
import sys
from unittest.mock import patch
import numpy as np
sys.path.insert(0, sys.argv[1])
import bake
root = Path(sys.argv[2])
directory = root / '.umbra' / 'dev' / 'bake-cache'
directory.mkdir(parents=True)
(root / '.umbra' / '.build.lock').touch()
with patch.object(bake, 'CACHE_DIR', directory):
    cache = bake.Cache()
    cache.__dict__['bank'] = None
    for name in ('first', 'second'):
        cache.arrays('geometry', name, 'deps', lambda: (np.array([1, 2], dtype='<i4'),), label=name)
    print(json.dumps(dict(ids=['geometry/' + bake.digest(name) + '.bin' for name in ('first', 'second')],
                          key=bake.array_key(cache.runtime, 'deps'))))
'''
        env = self.env | {'UMBRA_PROJECT': str(project)}
        result = subprocess.run(['python3', '-c', script, str(ROOT / 'engine' / 'scene'), str(project)],
                                cwd=ROOT, env=env, text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout)

    def test_selective_cache_clean_and_isolation(self):
        import fcntl

        first = self.populate(self.projects[0])
        second = self.populate(self.projects[1])
        saved = self.projects[0] / 'save.dat'
        foreign = self.projects[0] / '.umbra' / 'foreign.dat'
        saved.write_bytes(b'save')
        foreign.write_bytes(b'unrelated')
        source = self.projects[0] / 'cenas' / 'planta.json'
        original = source.read_bytes()
        status = self.bar('cache', 'status', '--scope', 'bake', engine=True)
        inventory = status['scopes']['bake']
        entries = {item['id']: item for item in inventory['entries']}
        self.assertEqual(set(entries), set(first['ids']))
        self.assertGreater(inventory['bytes'], 0)
        self.assertEqual(status['bytes'], inventory['bytes'])
        target = first['ids'][0]
        explanation = self.bar('cache', 'explain', '--scope', 'bake', '--id', target,
                               '--expect-key', first['key'])
        self.assertEqual(explanation['id'], target)
        self.assertEqual(explanation['state'], 'hit')
        self.assertGreater(explanation['bytes'], 0)
        missing = self.bar('cache', 'explain', '--scope', 'bake', '--id', 'geometry/' + 'f' * 64 + '.bin')
        self.assertEqual(missing['state'], 'missing')
        changed = self.bar('cache', 'explain', '--scope', 'bake', '--id', target,
                           '--expect-key', '0' * 64)
        self.assertEqual(changed['state'], 'miss')
        self.assertEqual(changed['reason'], 'key_changed')
        preview = self.bar('cache', 'clean', '--scope', 'bake', '--id', target, '--preview')
        self.assertTrue(preview['preview'])
        self.assertFalse(preview['removed'])
        token = preview['token']
        implicit = self.bar('cache', 'clean', '--scope', 'bake', '--id', target)
        self.assertTrue(implicit['preview'])
        self.assertFalse(implicit['removed'])
        stale = self.bar('cache', 'clean', '--scope', 'bake', '--id', target,
                         '--confirm', '0' * 64, ok=False)
        self.assertEqual(stale['detail']['code'], 'stale_selection')
        self.bar('cache', 'clean', '--scope', 'bake', '--id', target, '--confirm', token,
                 project=self.projects[1], ok=False)
        target_path = self.projects[0] / '.umbra' / 'dev' / 'bake-cache' / target
        original_target = target_path.read_bytes()
        with (self.projects[0] / '.umbra' / '.build.lock').open('r+') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            busy = self.bar('cache', 'clean', '--scope', 'bake', '--id', target,
                            '--confirm', token, engine=True, ok=False)
            self.assertEqual(busy['detail']['code'], 'cache_busy')
            self.assertEqual(target_path.read_bytes(), original_target)
        removed = self.bar('cache', 'clean', '--scope', 'bake', '--id', target, '--confirm', token)
        self.assertTrue(removed['removed'])
        self.bar('cache', 'clean', '--scope', 'bake', '--id', target, '--confirm', token, ok=False)
        after = self.bar('cache', 'status', '--scope', 'bake')
        self.assertEqual({item['id'] for item in after['scopes']['bake']['entries']}, {first['ids'][1]})
        untouched = self.bar('cache', 'status', '--scope', 'bake', project=self.projects[1])
        self.assertEqual({item['id'] for item in untouched['scopes']['bake']['entries']}, set(second['ids']))
        self.assertEqual(source.read_bytes(), original)
        self.assertEqual(saved.read_bytes(), b'save')
        self.assertEqual(foreign.read_bytes(), b'unrelated')

    def test_catalog_help_and_invalid_project(self):
        catalog = self.bar('catalog')['commands']
        for command in ('cache status', 'cache explain', 'cache clean', 'bench startup'):
            self.assertIn(command, catalog)
            for args in ((*command.split(), '--help'), ('help', *command.split())):
                response = self.bar(*args)
                self.assertEqual(response['command'], command)
                self.assertEqual(response['help'], catalog[command])
        self.bar('bench', 'startup', project=self.root / 'missing', ok=False)

    def test_document_independence_and_argument_refusals(self):
        result = self.bar('cache', 'status', engine=True)
        self.assertEqual(result['project'], str(self.projects[0]))
        self.assertEqual(set(result['scopes']), {'bake', 'model-stages', 'cast-stages'})
        self.assertNotIn('source', result)
        self.assertNotIn('revision', result)
        other = self.bar('cache', 'status', project=self.projects[1])
        self.assertEqual(other['project'], str(self.projects[1]))
        for options in (('--capture', 'shot.png'), ('--plan', 'broken.json'),
                        ('--district', 'broken.json'), ('--preview', '--capture', 'shot.png')):
            self.bar('cache', 'status', *options, ok=False)
        self.bar('cache', 'clean', '--scope', 'bake', '--id', 'unknown',
                 '--preview', '--confirm', 'a' * 64, ok=False)
        self.bar('cache', 'clean', '--scope', 'bake', '--id', 'unknown', '--confirm', 'true', ok=False)
        self.bar('cache', 'explain', '--scope', 'bake', '--id', 'unknown', '--expect-key', 'invalid', ok=False)
        self.bar('cache', 'status', 'extra', ok=False)

    def test_project_equals_and_missing_value(self):
        command = [str(ROOT / 'bar'), 'cache', 'status']
        result = subprocess.run([*command, f'--project={self.projects[0]}', '--json'],
                                cwd=ROOT, env=self.env, text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertEqual(json.loads(result.stdout)['project'], str(self.projects[0]))
        for options in (('--project=', '--json'), ('--project', '--json')):
            result = subprocess.run([*command, *options], cwd=ROOT, env=self.env,
                                    text=True, capture_output=True)
            self.assertEqual(result.returncode, 1, result.stderr + result.stdout)
            self.assertFalse(json.loads(result.stdout)['ok'])

        engine = [str(ROOT / 'engine' / 'run')]
        for options in (('--project', '--json', 'bar', 'cache', 'status'),
                        ('--project=', 'bar', 'cache', 'status', '--json'),
                        ('--project', 'bar', 'cache', 'status', '--json')):
            result = subprocess.run([*engine, *options], cwd=ROOT, env=self.env,
                                    text=True, capture_output=True)
            self.assertEqual(result.returncode, 1, result.stderr + result.stdout)
            payload = json.loads(result.stdout)
            self.assertFalse(payload['ok'])
            self.assertIn('--project', json.dumps(payload))
        for project in self.projects:
            self.assertFalse((project / '.umbra').exists())

    def test_external_cache_and_pagination(self):
        self.populate(self.projects[0])
        page = self.bar('cache', 'status', '--scope', 'bake', '--limit', '1')
        self.assertEqual(len(page['scopes']['bake']['entries']), 1)
        self.assertEqual(page['pages']['scopes.bake.entries']['total'], 2)
        self.env['UMBRA_CACHE'] = str(self.root / 'external')
        status = self.bar('cache', 'status')
        self.assertTrue(status['scopes']['bake']['unmanaged'])
        self.bar('cache', 'status', '--scope', 'bake', ok=False)
        self.bar('cache', 'explain', '--scope', 'bake', '--id', 'unrelated', ok=False)

    def test_refuse_symlink_entry_and_recipe(self):
        import bar_cli

        self.populate(self.projects[0])
        outside = self.root / 'outside'
        outside.write_bytes(b'outside')
        entry = 'geometry/' + 'e' * 64 + '.bin'
        link = self.projects[0] / '.umbra' / 'dev' / 'bake-cache' / entry
        link.symlink_to(outside)
        refused = self.bar('cache', 'clean', '--scope', 'bake', '--id', entry, ok=False)
        self.assertEqual(refused['detail']['code'], 'unsafe_cache_path')
        self.assertTrue(link.is_symlink())
        self.assertEqual(outside.read_bytes(), b'outside')
        dispatch = bar_cli._dispatch(bar_cli._registry())
        for name in ('cache status', 'bench startup'):
            with self.assertRaisesRegex(ValueError, 'receita'):
                dispatch(None, name, {'batch': True})

    def test_refuse_project_symlink_for_clean(self):
        link = self.root / 'link'
        link.symlink_to(self.projects[0], target_is_directory=True)
        refused = self.bar('cache', 'clean', '--scope', 'bake', '--id', 'unknown', project=link, ok=False)
        self.assertEqual(refused['detail']['code'], 'symlink')


if __name__ == '__main__':
    unittest.main()
