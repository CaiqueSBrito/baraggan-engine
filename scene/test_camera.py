"""Testes unitários da câmera livre (--eye/--look) em live.py e render.py."""
import argparse
from contextlib import redirect_stderr
import io
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import live
import render


def _parser(register):
    parser = argparse.ArgumentParser()
    subparsers = parser.add_subparsers(dest='group', required=True)
    register(subparsers)
    return parser


def _parse_failure(parser, argv):
    stderr = io.StringIO()
    with redirect_stderr(stderr):
        try:
            args = parser.parse_args(argv)
        except SystemExit as exc:
            return exc.code
    return args


class LiveCameraTests(unittest.TestCase):
    def setUp(self):
        self.parser = _parser(live.register)

    def test_room_and_player(self):
        for room in ('Sala', 'player'):
            with self.subTest(room=room), mock.patch.object(live, 'request', return_value={'ok': True}) as req:
                args = self.parser.parse_args(['live', 'camera', '--room', room])
                result = live.handle(args)
                self.assertEqual(result, {'ok': True})
                req.assert_called_once_with('camera', room=room)

    def test_free_camera_negative_and_decimal(self):
        with mock.patch.object(live, 'request', return_value={'ok': True}) as req:
            args = self.parser.parse_args(['live', 'camera', '--eye', '-2.5', '1.6', '-10', '--look', '0', '1.6', '-0.73'])
            result = live.handle(args)
            self.assertEqual(result, {'ok': True})
            req.assert_called_once_with('camera', eye=[-2.5, 1.6, -10.0], look=[0.0, 1.6, -0.73])

    def test_free_camera_straight_down(self):
        with mock.patch.object(live, 'request', return_value={'ok': True}) as req:
            args = self.parser.parse_args(['live', 'camera', '--eye', '0', '2.6', '1.8', '--look', '0', '0', '1.8'])
            live.handle(args)
            req.assert_called_once_with('camera', eye=[0.0, 2.6, 1.8], look=[0.0, 0.0, 1.8])

    def test_handle_rejections_without_request(self):
        cases = [
            (['live', 'camera'], 'sem argumentos'),
            (['live', 'camera', '--eye', '0', '1', '2'], 'só --eye'),
            (['live', 'camera', '--look', '0', '1', '2'], 'só --look'),
            (['live', 'camera', '--room', 'Sala', '--eye', '0', '1', '2', '--look', '0', '1', '0'], 'room + eye/look'),
            (['live', 'camera', '--room', 'Sala', '--eye', '0', '1', '2'], 'room + eye'),
            (['live', 'camera', '--eye', 'nan', '1', '2', '--look', '0', '1', '2'], 'nan em eye'),
            (['live', 'camera', '--eye', '-nan', '1', '2', '--look', '0', '1', '2'], '-nan em eye'),
            (['live', 'camera', '--eye', 'inf', '1', '2', '--look', '0', '1', '2'], 'inf em eye'),
            (['live', 'camera', '--eye', '0', '1', '2', '--look', '-inf', '1', '2'], '-inf em look'),
            (['live', 'camera', '--eye', '1', '2', '3', '--look', '1', '2', '3'], 'coincidentes'),
            (['live', 'camera', '--eye', '1', '2', '3', '--look', '1', '2', '3.0000005'], 'distância <= 1e-6'),
        ]
        for argv, label in cases:
            with self.subTest(label=label), mock.patch.object(live, 'request') as req:
                args = self.parser.parse_args(argv)
                with self.assertRaises(ValueError):
                    live.handle(args)
                req.assert_not_called()

    def test_parser_rejections(self):
        cases = [
            ['live', 'camera', '--eye', '1', '2', '--look', '3', '4', '5'],
            ['live', 'camera', '--eye', '1', '2'],
            ['live', 'camera', '--eye', 'x', '1', '2', '--look', '0', '1', '2'],
        ]
        for argv in cases:
            with self.subTest(argv=argv):
                code = _parse_failure(self.parser, argv)
                self.assertIsInstance(code, int)
                self.assertNotEqual(code, 0)


class RenderCameraTests(unittest.TestCase):
    def setUp(self):
        self.parser = _parser(render.register)
        self.temp = TemporaryDirectory(prefix='test-camera-')
        self.root = Path(self.temp.name)
        self.build = self.root / 'build'
        self.dev = self.build / 'dev'
        self.build.mkdir()
        (self.build / 'vigilia-engine').touch()
        self.commands = []

        self.build_patch = mock.patch.object(render, 'BUILD', self.build)
        self.dev_patch = mock.patch.object(render, '_dev', return_value=self.dev)
        self.run_patch = mock.patch.object(render.subprocess, 'run', side_effect=self._fake_run)
        self.build_patch.start()
        self.dev_patch.start()
        self.run_patch.start()

    def tearDown(self):
        self.run_patch.stop()
        self.dev_patch.stop()
        self.build_patch.stop()
        self.temp.cleanup()

    def _fake_run(self, command, **_kwargs):
        from PIL import Image
        cmd = [str(item) for item in command]
        self.commands.append(cmd)
        target = Path(cmd[cmd.index('--capture') + 1])
        Image.new('RGBA', (8, 6), (20, 40, 60, 255)).save(target, format='PNG')
        return subprocess.CompletedProcess(cmd, 0, '', '')

    def _read_metadata(self, path):
        from PIL import Image
        with Image.open(path, formats=('PNG',)) as image:
            return dict(image.info)

    def test_debug_default_camera(self):
        output = self.root / 'default.png'
        args = self.parser.parse_args(['render', 'debug', 'off', '--output', str(output)])
        result = args.handler(args)
        self.assertEqual(result['camera'], 'sala')
        self.assertNotIn('eye', result)
        self.assertNotIn('look', result)
        cmd = self.commands[-1]
        idx = cmd.index('--camera')
        self.assertEqual(cmd[idx + 1], 'sala')
        self.assertNotIn('--eye', cmd)
        self.assertNotIn('--look', cmd)
        self.assertEqual(self._read_metadata(output)[render.CAMERA], 'sala')

    def test_debug_named_camera(self):
        output = self.root / 'corredor.png'
        args = self.parser.parse_args(['render', 'debug', 'off', '--camera', 'Corredor', '--output', str(output)])
        result = args.handler(args)
        self.assertEqual(result['camera'], 'Corredor')
        cmd = self.commands[-1]
        self.assertEqual(cmd[cmd.index('--camera') + 1], 'Corredor')
        self.assertEqual(self._read_metadata(output)[render.CAMERA], 'Corredor')

    def test_debug_free_camera(self):
        output = self.root / 'free.png'
        args = self.parser.parse_args([
            'render', 'debug', 'off',
            '--eye', '-2.5', '1.6', '-10',
            '--look', '0', '1.6', '-0.73',
            '--output', str(output),
        ])
        result = args.handler(args)
        expected = 'eye:-2.5,1.6,-10;look:0,1.6,-0.73'
        self.assertEqual(result['camera'], expected)
        self.assertEqual(result['eye'], [-2.5, 1.6, -10.0])
        self.assertEqual(result['look'], [0.0, 1.6, -0.73])
        cmd = self.commands[-1]
        self.assertNotIn('--camera', cmd)
        eye_idx = cmd.index('--eye')
        look_idx = cmd.index('--look')
        self.assertEqual(cmd[eye_idx + 1:eye_idx + 4], ['-2.5', '1.6', '-10'])
        self.assertEqual(cmd[look_idx + 1:look_idx + 4], ['0', '1.6', '-0.73'])
        self.assertEqual(self._read_metadata(output)[render.CAMERA], expected)

    def test_compare_normalizes_zeros_and_floats(self):
        before = self.root / 'before.png'
        after = self.root / 'after.png'
        diff = self.root / 'diff.png'
        cap = self.parser.parse_args([
            'render', 'debug', 'off',
            '--eye', '1.0', '-0.0', '3',
            '--look', '4', '5', '6',
            '--output', str(before),
        ])
        cap.handler(cap)
        cap2 = self.parser.parse_args([
            'render', 'debug', 'off',
            '--eye', '1', '0', '3.0',
            '--look', '4.0', '5.0', '6.0',
            '--output', str(after),
        ])
        cap2.handler(cap2)
        cmp_args = self.parser.parse_args([
            'render', 'compare',
            '--before', str(before),
            '--after', str(after),
            '--eye', '1', '0', '3.0',
            '--look', '4.0', '5.0', '6.0',
            '--output', str(diff),
        ])
        result = cmp_args.handler(cmp_args)
        self.assertTrue(result['ok'])
        self.assertTrue(result['camera_verified'])
        self.assertEqual(result['changed_pixels'], 0)
        self.assertEqual(result['eye'], [1.0, 0.0, 3.0])
        self.assertEqual(result['look'], [4.0, 5.0, 6.0])

    def test_compare_rejects_mismatched_cameras(self):
        sala = self.root / 'sala.png'
        free_a = self.root / 'free_a.png'
        free_a2 = self.root / 'free_a2.png'
        free_b = self.root / 'free_b.png'
        diff = self.root / 'diff.png'

        for cmd in (
            ['render', 'debug', 'off', '--output', str(sala)],
            ['render', 'debug', 'off', '--eye', '0', '1', '2', '--look', '0', '1', '0', '--output', str(free_a)],
            ['render', 'debug', 'off', '--eye', '0', '1', '2', '--look', '0', '1', '0', '--output', str(free_a2)],
            ['render', 'debug', 'off', '--eye', '1', '1', '2', '--look', '0', '1', '0', '--output', str(free_b)],
        ):
            args = self.parser.parse_args(cmd)
            args.handler(args)

        mismatches = [
            ['render', 'compare', '--before', str(free_a), '--after', str(free_b),
             '--eye', '0', '1', '2', '--look', '0', '1', '0', '--output', str(diff)],
            ['render', 'compare', '--before', str(sala), '--after', str(free_a), '--output', str(diff)],
            ['render', 'compare', '--before', str(sala), '--after', str(free_a),
             '--eye', '0', '1', '2', '--look', '0', '1', '0', '--output', str(diff)],
            ['render', 'compare', '--before', str(free_a), '--after', str(free_a2),
             '--eye', '1', '1', '2', '--look', '0', '1', '0', '--output', str(diff)],
            ['render', 'compare', '--before', str(free_a), '--after', str(free_a2), '--output', str(diff)],
        ]
        for argv in mismatches:
            with self.subTest(argv=argv):
                args = self.parser.parse_args(argv)
                with self.assertRaises(ValueError):
                    args.handler(args)

    def test_debug_and_compare_parameter_rejections(self):
        before = self.root / 'b.png'
        after = self.root / 'a.png'
        valid_cap = self.parser.parse_args(['render', 'debug', 'off', '--output', str(before)])
        valid_cap.handler(valid_cap)
        valid_cap2 = self.parser.parse_args(['render', 'debug', 'off', '--output', str(after)])
        valid_cap2.handler(valid_cap2)
        calls_before = len(self.commands)

        bases = [
            ['render', 'debug', 'off', '--output', str(self.root / 'err.png')],
            ['render', 'compare', '--before', str(before), '--after', str(after), '--output', str(self.root / 'd.png')],
        ]
        bad_flags = [
            ['--eye', '0', '1', '2'],
            ['--look', '0', '1', '2'],
            ['--camera', 'sala', '--eye', '0', '1', '2', '--look', '0', '1', '0'],
            ['--eye', 'nan', '1', '2', '--look', '0', '1', '2'],
            ['--eye', 'inf', '1', '2', '--look', '0', '1', '2'],
            ['--eye', '0', '1', '2', '--look', '-inf', '1', '2'],
            ['--eye', '1', '2', '3', '--look', '1', '2', '3'],
            ['--eye', '1', '2', '3', '--look', '1', '2', '3.0000005'],
        ]
        for base in bases:
            for flags in bad_flags:
                with self.subTest(argv=base + flags):
                    args = self.parser.parse_args(base + flags)
                    with self.assertRaises(ValueError):
                        args.handler(args)

        parser_bad = [
            ['--eye', '1', '2', '--look', '3', '4', '5'],
            ['--eye', '1', '2'],
            ['--eye', 'x', '1', '2', '--look', '0', '1', '2'],
        ]
        for base in bases:
            for flags in parser_bad:
                with self.subTest(argv=base + flags):
                    code = _parse_failure(self.parser, base + flags)
                    self.assertIsInstance(code, int)
                    self.assertNotEqual(code, 0)

        self.assertEqual(len(self.commands), calls_before)


if __name__ == '__main__':
    unittest.main()
