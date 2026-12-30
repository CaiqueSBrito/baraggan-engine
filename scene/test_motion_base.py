"""Base de movimento: o que o motor lê tem de reproduzir a captura, e a tabela de perfis, recusar o que ele recusa."""
from copy import deepcopy
import json
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import numpy as np

import motion_base as base
import probes
import studio
from structure import Invalid

JOINTS, PARENTS = base.JOINTS, base.PARENTS


class Package:
    """Leitura de um movimento.vig pelo formato combinado com o motor."""

    def __init__(self, path):
        self.raw, self.at = Path(path).read_bytes(), 0
        magic, version, self.rate, joints, styles, clips, frames, features = self.take('4sIf5I')
        assert (magic, version, joints, features) == (b'VMOT', 2, len(JOINTS), 27)
        self.parents = self.block('<i4', joints)
        self.offsets = self.block('<f4', joints, 3)
        self.mean, self.deviation = self.block('<f4', 27), self.block('<f4', 27)
        self.ankle, = self.take('f')
        self.styles = [(self.text(), self.text(), self.text(), self.take('B')[0]) for _ in range(styles)]
        self.clips = self.block('<u4', clips, 3)
        self.features = self.block('<f4', frames, 27)
        self.rotations = self.block('<u2', frames, joints, 3)
        self.hips = self.block('<i2', frames, 3)
        self.root = self.block('<f4', frames, 3)
        self.contact = self.block('u1', frames, 2)
        self.gait = self.block('u1', frames)
        size, = self.take('I')
        self.profiles = json.loads(self.raw[self.at:])
        assert self.at + size == len(self.raw)

    def take(self, fmt):
        values = struct.unpack_from('<' + fmt, self.raw, self.at)
        self.at += struct.calcsize('<' + fmt)
        return values

    def block(self, dtype, *shape):
        values = np.frombuffer(self.raw, dtype=dtype, count=int(np.prod(shape)), offset=self.at).reshape(shape)
        self.at += values.nbytes
        return values

    def text(self):
        size, = self.take('H')
        self.at += size
        return self.raw[self.at - size:self.at].decode('utf-8')

    def body(self, first, count):
        """Giros e posições das juntas no espaço da raiz."""
        turns = matrices(base.decode_rot(self.rotations[first:first + count]))
        return base._forward(turns, self.hips[first:first + count] / 10000., self.offsets)

    def walked(self, first, count):
        """Giro e lugar da raiz no mundo, somando as velocidades gravadas."""
        root = self.root[first:first + count].astype(np.float64)
        middle = (root[1:] + root[:-1]) / 2 / self.rate
        yaw = np.concatenate(([0], np.cumsum(middle[:, 2])))
        half = (yaw[1:] + yaw[:-1]) / 2
        step = np.stack((middle[:, 0] * np.cos(half) + middle[:, 1] * np.sin(half),
                         middle[:, 1] * np.cos(half) - middle[:, 0] * np.sin(half)), axis=1)
        return yaw, np.concatenate((np.zeros((1, 2)), np.cumsum(step, axis=0)))


def matrices(q):
    x, y, z, w = np.moveaxis(np.asarray(q, dtype=np.float64), -1, 0)
    return np.stack((1 - 2 * (y*y + z*z), 2 * (x*y - z*w), 2 * (x*z + y*w),
                     2 * (x*y + z*w), 1 - 2 * (x*x + z*z), 2 * (y*z - x*w),
                     2 * (x*z - y*w), 2 * (y*z + x*w), 1 - 2 * (x*x + y*y)), axis=-1).reshape(*x.shape, 3, 3)


def slip(points, contact, rate):
    """Velocidade horizontal (m/s) do ponto mais baixo do pé enquanto ele está apoiado.
    `points`: quadros, pontos do pé e xyz, no mundo."""
    low = np.argmin(points[:-1, :, 1], axis=1)[:, None, None]
    moved = np.take_along_axis(np.diff(points, axis=0), low, axis=1)[:, 0, [0, 2]]
    return np.linalg.norm(moved, axis=1)[(contact[1:] > 0) & (contact[:-1] > 0)] * rate


class PackageCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with TemporaryDirectory() as folder:
            base.pack(Path(folder) / 'movimento.vig')
            cls.package = Package(Path(folder) / 'movimento.vig')

    def test_clips_cover_every_frame_once(self):
        package = self.package
        self.assertEqual([row[0] for row in package.styles], [style['id'] for style in base.styles()])
        self.assertEqual(package.clips[0, 1], 0)
        np.testing.assert_array_equal(package.clips[1:, 1], package.clips[:-1, 1] + package.clips[:-1, 2])
        self.assertEqual(package.clips[-1, 1] + package.clips[-1, 2], len(package.gait))
        self.assertEqual(package.profiles, base.catalog())

    def test_supported_foot_stays_where_it_stepped(self):
        """Errar um sinal do giro, da velocidade ou das juntas faria o pé apoiado correr com o corpo."""
        package = self.package
        for name in ('Neutral', 'Rushed', 'LimpLeft'):
            style = [row[0] for row in package.styles].index(name)
            slips = []
            for _, first, count in package.clips[package.clips[:, 0] == style][::4]:
                if not (package.gait[first:first + count] == 1).any():
                    continue
                _, at = package.body(first, count)
                yaw, place = package.walked(first, count)
                c, s = np.cos(yaw)[:, None], np.sin(yaw)[:, None]
                world = np.stack((at[..., 0] * c + at[..., 2] * s + place[:, :1], at[..., 1],
                                  at[..., 2] * c - at[..., 0] * s + place[:, 1:]), axis=-1)
                for foot, side in enumerate(('Left', 'Right')):
                    pair = [JOINTS.index(side + 'Ankle'), JOINTS.index(side + 'Toe')]
                    slips.append(slip(world[:, pair], package.contact[first:first + count, foot], package.rate))
            self.assertLess(np.median(np.concatenate(slips)), .1, name)

    def test_features_describe_the_pose(self):
        package = self.package
        _, first, count = package.clips[0]
        _, at = package.body(first, count)
        raw = package.features[first:first + count] * package.deviation + package.mean
        for start, joint in ((0, 'LeftAnkle'), (3, 'RightAnkle')):
            np.testing.assert_allclose(raw[:, start:start + 3], at[:, JOINTS.index(joint)], atol=.005)

    def test_walking_never_leaves_the_ground(self):
        """O motor escolhe por andar: trote rotulado como passo faria o corpo saltitar devagar."""
        package = self.package
        for style, first, count in package.clips:
            gait = package.gait[first:first + count]
            air = (package.contact[first:first + count] == 0).all(axis=1)
            longest = max((b - a for a, b in base._runs(air & (gait == 1))), default=0)
            self.assertLessEqual(longest, 2, (package.styles[style][0], int(first)))


class MathCase(unittest.TestCase):
    def test_packed_rotation_comes_back(self):
        q = np.random.default_rng(7).normal(size=(4000, 4))
        q[:4] = np.eye(4)
        q /= np.linalg.norm(q, axis=1, keepdims=True)
        dot = np.abs(np.sum(base.decode_rot(base.encode_rot(q)) * q, axis=1))
        self.assertLess(np.degrees(2 * np.arccos(np.clip(dot, 0, 1))).max(), .02)

    def test_mirrored_features_are_the_features_of_the_mirrored_motion(self):
        rng = np.random.default_rng(3)
        mate = [JOINTS.index(name.replace('Left', '#').replace('Right', 'Left').replace('#', 'Right')) for name in JOINTS]
        offsets = rng.normal(size=(len(JOINTS), 3)) * .2
        flip = np.diag((-1., 1., 1.))
        offsets = (offsets + offsets[mate] @ flip) / 2
        offsets[[JOINTS.index(name) for name in ('LeftHip', 'LeftShoulder')], 0] = .15
        offsets[[JOINTS.index(name) for name in ('RightHip', 'RightShoulder')], 0] = -.15
        t = np.arange(90)[:, None] / base.FPS
        swing = np.sin(t * rng.uniform(1, 4, len(JOINTS)) + rng.uniform(0, 6, len(JOINTS))) * .3
        turns = base._axis('X', swing) @ base._axis('Y', swing[:, ::-1] * .5)
        root = np.column_stack((.3 * t, 1 + 0 * t, t * t * .4))
        tilt = {base.NECK: .1, base.HEAD: 0.}
        one = base._piece(turns, root, offsets, 'FW', tilt)
        two = base._piece(flip @ turns[:, mate] @ flip, root @ flip, offsets, 'FW', tilt)
        np.testing.assert_allclose(two['feat'], base.mirror_features(one['feat']), atol=1e-9)
        np.testing.assert_array_equal(two['contact'], one['contact'][:, ::-1])
        np.testing.assert_allclose(two['root'], one['root'] * (-1, 1, -1), atol=1e-9)

    def test_horizon_uses_short_interior_offsets(self):
        self.assertEqual(base.HORIZON, (6, 12, 18))
        offsets = np.zeros((len(JOINTS), 3))
        offsets[[JOINTS.index(name) for name in ('LeftHip', 'LeftShoulder')], 0] = .15
        offsets[[JOINTS.index(name) for name in ('RightHip', 'RightShoulder')], 0] = -.15
        frames = 90
        turns = np.broadcast_to(np.eye(3), (frames, len(JOINTS), 3, 3)).copy()
        t = np.arange(frames) / base.FPS
        root = np.column_stack((np.zeros(frames), np.ones(frames), t))
        piece = base._piece(turns, root, offsets, 'FW', {base.NECK: 0., base.HEAD: 0.})
        np.testing.assert_allclose(piece['feat'][0, 15:21], [0., .2, 0., .4, 0., .6], atol=1e-6)
        np.testing.assert_allclose(piece['feat'][0, 21:27], [0., 1., 0., 1., 0., 1.], atol=1e-6)

    def test_tr1_preserves_root_velocity_without_detrend(self):
        self.assertNotIn('TR1', base.DRIFT)
        self.assertIn('ID', base.DRIFT)
        self.assertIn('TR1', base.KEEP_WHOLE)
        offsets = np.zeros((len(JOINTS), 3))
        offsets[[JOINTS.index(name) for name in ('LeftHip', 'LeftShoulder')], 0] = .15
        offsets[[JOINTS.index(name) for name in ('RightHip', 'RightShoulder')], 0] = -.15
        frames = 90
        turns = np.broadcast_to(np.eye(3), (frames, len(JOINTS), 3, 3)).copy()
        t = np.arange(frames) / base.FPS
        root = np.column_stack((np.zeros(frames), np.ones(frames), t))
        tilt = {base.NECK: 0., base.HEAD: 0.}
        tr1 = base._piece(turns, root, offsets, 'TR1', tilt)
        idle = base._piece(turns, root, offsets, 'ID', tilt)
        np.testing.assert_allclose(tr1['root'][:, 1], 1.0, atol=1e-5)
        np.testing.assert_allclose(tr1['feat'][0, 15:21], [0., .2, 0., .4, 0., .6], atol=1e-6)
        np.testing.assert_allclose(idle['root'][:, 1], 0.0, atol=1e-5)


class ProfileCase(unittest.TestCase):
    def setUp(self):
        self.table = base.catalog()

    def test_own_profile_only_replaces_what_it_says(self):
        standard = self.table['*']
        table = base.overlay(self.table, {'nilo': {'styles': {'walk': ['Old']}, 'weights': {'feet': 2}}})
        found = base.effective(table, 'npc_7', 'nilo')
        self.assertEqual(found['styles'], standard['styles'] | {'walk': ['Old']})
        self.assertEqual(found['weights'], standard['weights'] | {'feet': 2})
        self.assertEqual(found['depth'], standard['depth'])
        self.assertEqual(base.effective(table, 'npc_7', 'mara'), standard)

    def test_instance_inherits_from_its_model(self):
        table = base.overlay(self.table, {'nilo': {'styles': {'walk': ['Old'], 'run': ['Neutral']}, 'depth': .1},
                                          'npc_7': {'styles': {'walk': ['Depressed']}}})
        before = deepcopy(table)
        found = base.effective(table, 'npc_7', 'nilo')
        self.assertEqual(found['styles'], self.table['*']['styles'] | {'walk': ['Depressed'], 'run': ['Neutral']})
        self.assertEqual((found['depth'], found['rate']), (.1, self.table['*']['rate']))
        self.assertEqual(table, before)

    def test_change_leaves_the_original_and_can_be_undone(self):
        before = deepcopy(self.table)
        changed = base.change(self.table, 'mara', 'styles', {'walk': ['Depressed']})
        self.assertEqual(changed['mara'], {'styles': {'walk': ['Depressed']}})
        self.assertEqual(base.change(changed, 'mara', 'styles', {'walk': None}), before)
        self.assertEqual(base.change(changed, 'mara', 'styles', None), before)
        self.assertEqual(self.table, before)

    def test_draft_without_the_standard_profile_is_enough(self):
        base.validate({'mara': {'depth': .1}})
        base.validate({'*': {'rate': [1, 1]}, 'bane': None})
        base.validate({'bane': {'styles': {'limp': []}}})

    def test_refusal_names_the_profile_and_the_field(self):
        for field, value, place in (
                ('styles', {'walk': ['Zumbi']}, 'styles.walk'), ('styles', {'walk': []}, 'styles.walk'),
                ('styles', {'limp': 'Old'}, 'styles.limp'), ('styles', {'voar': ['Old']}, 'styles.voar'),
                ('speeds', {'walk': 3}, 'speeds'), ('speeds', {'run': 'x'}, 'speeds.run'),
                ('rate', [1.1, 1.2], 'rate'), ('rate', 1, 'rate'), ('depth', .6, 'depth'), ('depth', True, 'depth'),
                ('weights', {'feet': -1}, 'weights'), ('weights', {'nariz': 1}, 'weights'), ('altura', 1, 'altura')):
            with self.subTest(field=field, value=value), \
                    self.assertRaisesRegex(ValueError, f'"mara", campo "{place}"'):
                base.validate({'mara': {field: value}})
        with self.assertRaisesRegex(ValueError, 'padrão'):
            base.validate({'*': None})
        with self.assertRaisesRegex(ValueError, '"mara"'):
            base.validate({'mara': 5})


class MovementCase(unittest.TestCase):
    def setUp(self):
        self.table = base.catalog()
        self.movements = {
            'm1': {
                'name': 'Modo A',
                'states': [
                    {'name': 'Cansado', 'styles': ['Old']},
                    {'name': 'Passo', 'styles': ['Depressed'], 'when': 'walk'},
                ],
                'speeds': {'run': 3.2},
                'depth': 0.15,
            },
            'm2': {
                'name': 'Modo B',
                'states': [
                    {'name': 'Bêbado', 'styles': ['InTheDark']},
                ],
                'rate': [0.7, 1.4],
                'weights': {'feet': 2.0},
            },
        }

    def test_resolution_order_and_single_winning_movement(self):
        table = base.overlay(self.table, {
            'modelo': {'movement': 'm1', 'styles': {'walk': ['Neutral']}, 'depth': 0.05},
            'npc-1': {'movement': 'm2', 'styles': {'run': ['Rushed']}},
            'npc-2': {'styles': {'run': ['Rushed']}},
        })
        # npc-2 herda m1 do modelo; `when: walk` de m1 vence `styles.walk` do modelo; instância vence o resto.
        p2 = base.effective(table, 'npc-2', 'modelo', movements=self.movements)
        self.assertEqual(p2['styles']['walk'], ['Depressed'])
        self.assertEqual(p2['styles']['run'], ['Rushed'])
        self.assertEqual(p2['depth'], 0.15)
        self.assertEqual(p2['speeds']['run'], 3.2)
        self.assertEqual(base.states_of(table, 'npc-2', 'modelo', movements=self.movements), ['Cansado', 'Passo'])

        # npc-1 tem m2: só m2 vale; nem `when: walk` nem `depth` nem estados de m1 vazam.
        p1 = base.effective(table, 'npc-1', 'modelo', movements=self.movements)
        self.assertEqual(p1['styles']['walk'], ['Neutral'])
        self.assertEqual(p1['styles']['run'], ['Rushed'])
        self.assertEqual(p1['depth'], 0.05)
        self.assertEqual(p1['rate'], [0.7, 1.4])
        self.assertEqual(p1['weights']['feet'], 2.0)
        self.assertEqual(base.states_of(table, 'npc-1', 'modelo', movements=self.movements), ['Bêbado'])

    def test_validate_movement_rules(self):
        # 40 caracteres UTF-8 acentuados são aceitos; vazio, espaço nas pontas e 41 são recusados.
        accented_40 = 'ê' * 40
        base.validate_movement('ok', {'name': 'Ok', 'states': [{'name': accented_40, 'styles': ['Neutral']}]})
        base.validate_movement('vazio', {'name': 'Sem estados', 'states': []})
        base.validate_movement('when', {'name': 'Com when', 'states': [
            {'name': 'Trote', 'styles': ['Rushed'], 'when': 'run'},
            {'name': 'Mancando', 'styles': ['LimpLeft'], 'when': 'limp'},
        ]})

        bad_cases = [
            ({'name': '', 'states': []}, 'name'),
            ({'name': ' Ok ', 'states': []}, 'name'),
            ({'name': 'Ok', 'states': 'nao'}, 'states'),
            ({'name': 'Ok', 'states': [], 'extra': 1}, 'extra'),
            ({'name': 'Ok', 'states': [{'name': '', 'styles': ['Neutral']}]}, 'states[0].name'),
            ({'name': 'Ok', 'states': [{'name': ' x', 'styles': ['Neutral']}]}, 'states[0].name'),
            ({'name': 'Ok', 'states': [{'name': 'ê' * 41, 'styles': ['Neutral']}]}, 'states[0].name'),
            ({'name': 'Ok', 'states': [{'name': 'Normal', 'styles': ['Neutral']}]}, 'states[0].name'),
            ({'name': 'Ok', 'states': [
                {'name': 'Um', 'styles': ['Neutral']},
                {'name': 'Um', 'styles': ['Old']},
            ]}, 'states[1].name'),
            ({'name': 'Ok', 'states': [{'name': 'Vazio', 'styles': []}]}, 'states[0].styles'),
            ({'name': 'Ok', 'states': [{'name': 'Ruim', 'styles': ['Zumbi']}]}, 'states[0].styles'),
            ({'name': 'Ok', 'states': [{'name': 'Ruim', 'styles': ['Neutral'], 'when': 'voar'}]}, 'states[0].when'),
            ({'name': 'Ok', 'states': [
                {'name': 'A', 'styles': ['Neutral'], 'when': 'walk'},
                {'name': 'B', 'styles': ['Old'], 'when': 'walk'},
            ]}, 'states[1].when'),
            ({'name': 'Ok', 'states': [{'name': 'A', 'styles': ['Neutral'], 'foo': 1}]}, 'states[0].foo'),
        ]
        for spec, expected_field in bad_cases:
            with self.subTest(spec=spec), self.assertRaises(Invalid) as ctx:
                base.validate_movement('m', spec)
            self.assertEqual(ctx.exception.detail['field'], expected_field)

        # Cobertura sintética: sem parado ou sem corrida.
        known = {
            'SoParado': {'idle': {'seconds': 5}, 'walk': {'seconds': 0}, 'run': {'seconds': 0}},
            'SoAndar': {'idle': {'seconds': 0}, 'walk': {'seconds': 5}, 'run': {'seconds': 0}},
            'SoCorrer': {'idle': {'seconds': 0}, 'walk': {'seconds': 0}, 'run': {'seconds': 5}},
        }
        synthetic_base = deepcopy(base.catalog()['*'])
        synthetic_base['styles'] = {'idle': ['SoParado'], 'walk': ['SoAndar'], 'run': ['SoCorrer']}
        base.validate_movement('ok', {'name': 'Ok', 'states': [
            {'name': 'Correr', 'styles': ['SoCorrer'], 'when': 'run'},
        ]}, base_profile=synthetic_base, known=known)
        with self.assertRaises(Invalid):
            base.validate_movement('bad', {'name': 'Bad', 'states': [
                {'name': 'Correr', 'styles': ['SoAndar'], 'when': 'run'},
            ]}, base_profile=synthetic_base, known=known)
        with self.assertRaises(Invalid):
            base.validate_movement('bad', {'name': 'Bad', 'states': [
                {'name': 'Livre', 'styles': ['SoParado']},
            ]}, base_profile=synthetic_base, known=known)
        with self.assertRaises(Invalid):
            base.validate_movement('bad', {'name': 'Bad', 'states': [
                {'name': 'Livre', 'styles': ['SoAndar']},
            ]}, base_profile=synthetic_base, known=known)

        # Campos parciais inválidos de perfil passam por _check.
        with self.assertRaisesRegex(ValueError, 'campo "depth"'):
            base.validate_movement('bad', {'name': 'Bad', 'states': [], 'depth': 0.9})
        with self.assertRaisesRegex(ValueError, 'campo "rate"'):
            base.validate_movement('bad', {'name': 'Bad', 'states': [], 'rate': [1.2, 1.5]})
        with self.assertRaisesRegex(ValueError, 'campo "weights"'):
            base.validate_movement('bad', {'name': 'Bad', 'states': [], 'weights': {'feet': -1}})

    def test_motion_table_restrictions(self):
        # elenco.json.motion (sem movements) recusa `movement` e `@id`.
        with self.assertRaises(Invalid) as ctx:
            base.validate({'modelo': {'movement': 'm1'}})
        self.assertEqual(ctx.exception.detail['field'], 'movement')
        with self.assertRaises(Invalid):
            base.validate({'@m1': self.movements['m1']})

        # Com movements: recusa `*` com movement e movimento inexistente.
        with self.assertRaises(Invalid):
            base.validate({'*': {'movement': 'm1'}}, movements=self.movements)
        with self.assertRaises(Invalid):
            base.validate({'modelo': {'movement': 'inexistente'}}, movements=self.movements)
        base.validate({'modelo': {'movement': 'm1'}}, movements=self.movements)

        # studio._validate_motion recusa dono começando com '@'.
        with mock.patch('cast.read', return_value={'characters': [], 'extras': [], 'motion': {}, 'movements': self.movements}):
            with self.assertRaises(Invalid):
                studio._validate_motion({'@m1': {'depth': 0.1}}, {})

    def test_cpp_engine_profiles_and_free_state_mover(self):
        engine = Path(__file__).resolve().parents[1]
        probe_src = r'''
#include "motion.hpp"
#include <algorithm>
#include <cassert>
#include <iostream>
#include <string>

using namespace venn::motion;
using Json = nlohmann::json;

int main(int argc, char** argv) {
    auto check = [](bool ok, const char* msg) {
        if (!ok) {
            std::cerr << "FALHOU: " << msg << '\n';
            std::exit(1);
        }
    };
    check(argc == 2, "argc == 2");
    Library lib(argv[1]);
    Profiles profiles(lib);

    auto styleClips = [&](const std::string& id) {
        std::vector<uint32_t> out;
        const auto styles = lib.styles();
        const auto it = std::ranges::find(styles, id, &Style::id);
        check(it != styles.end(), "style found");
        const uint32_t idx = uint32_t(it - styles.begin());
        for (uint32_t c = 0; c < lib.clips().size(); ++c)
            if (lib.clips()[c].style == idx) out.push_back(c);
        return out;
    };

    const auto accented40 = [] {
        std::string s;
        for (int i = 0; i < 40; ++i) s += "\xC3\xAA";
        return s;
    }();
    const auto accented41 = accented40 + "\xC3\xAA";

    // Rejeições esperadas.
    auto mustReject = [&](const Json& table, const char* label) {
        bool threw = false;
        try { profiles.overlay(table); }
        catch (const ProfilesError&) { threw = true; }
        check(threw, label);
    };
    mustReject(Json::parse(R"({"*":{"movement":"m"}})"), "star movement");
    mustReject(Json::parse(R"({"npc":{"movement":"falta"}})"), "missing movement");
    mustReject(Json::parse(R"({"@m":{"name":"X","states":[{"name":"Normal","styles":["Old"]}]}})"), "reserved Normal");
    mustReject(Json{{"@m", {{"name", "X"}, {"states", Json::array({Json{{"name", accented41}, {"styles", Json::array({"Old"})}}})}}}}, "41 utf8 chars");
    mustReject(Json::parse(R"({"@m":{"name":"X","states":[{"name":"A","styles":[]}]}})"), "empty styles");
    mustReject(Json::parse(R"({"@m":{"name":"X","states":[{"name":"A","styles":["Zumbi"]}]}})"), "unknown style");
    mustReject(Json::parse(R"({"@m":{"name":"X","states":[{"name":"A","styles":["Old"]},{"name":"A","styles":["Neutral"]}]}})"), "dup state name");
    mustReject(Json::parse(R"({"@m":{"name":"X","states":[{"name":"A","styles":["Old"],"when":"walk"},{"name":"B","styles":["Neutral"],"when":"walk"}]}})"), "dup when");
    mustReject(Json::parse(R"({"@m":{"name":"X","states":[],"extra":1}})"), "unknown field");

    // Ordem de resolução: "*", modelo, movimento (instância vence modelo sem vazar), instância.
    Json valid = {
        {"@m1", {
            {"name", "M1"},
            {"depth", 0.2},
            {"states", Json::array({
                {{"name", "Passo1"}, {"styles", Json::array({"Depressed"})}, {"when", "walk"}},
                {{"name", "Livre1"}, {"styles", Json::array({"Old"})}}
            })}
        }},
        {"@m2", {
            {"name", "M2"},
            {"rate", Json::array({0.7, 1.5})},
            {"states", Json::array({
                {{"name", accented40}, {"styles", Json::array({"InTheDark"})}}
            })}
        }},
        {"modelo", {{"movement", "m1"}, {"styles", {{"walk", Json::array({"Neutral"})}}}, {"depth", 0.05}}},
        {"npc2", {{"styles", {{"run", Json::array({"Rushed"})}}}}},
        {"npc1", {{"movement", "m2"}}},
    };
    profiles.overlay(valid);

    const Profile& p2 = profiles.find("npc2", "modelo");
    check(p2.findState("Livre1") == 1, "p2 Livre1");
    check(p2.findState("Normal") == None, "p2 Normal");
    check(std::abs(p2.depth - 0.2f) < 1e-5f, "p2 depth");
    check(p2.clips[size_t(Tag::Walk)] == styleClips("Depressed"), "p2 walk clips");
    check(p2.clips[size_t(Tag::Run)] == styleClips("Rushed"), "p2 run clips");

    const Profile& p1 = profiles.find("npc1", "modelo");
    check(p1.findState(accented40) == 0, "p1 accented40");
    check(p1.findState("Livre1") == None, "p1 no leak Livre1");
    check(std::abs(p1.depth - 0.05f) < 1e-5f, "p1 no leak depth");
    check(p1.clips[size_t(Tag::Walk)] == styleClips("Neutral"), "p1 no leak walk");

    // Mover escolhe trechos do estado livre (parado e andando) e volta ao automático com state == None.
    Mover mover;
    Intent idleFree{{0.f, 0.f}, 0.f, Tag::Idle, p1.findState(accented40)};
    Pose pose{};
    glm::vec3 hips{};
    check(mover.advance(lib, p1, idleFree, 1.f, 1.f / 30.f), "jump into idleFree");
    mover.sample(lib, 0.f, pose, hips);
    // Troca para andando no estado livre e depois volta ao automático.
    Intent walkFree{{0.f, 1.2f}, 0.f, Tag::Idle, p1.findState(accented40)};
    bool jumpedWalk = false;
    for (int i = 0; i < 6; ++i) jumpedWalk |= mover.advance(lib, p1, walkFree, 1.f, 1.f / 30.f);
    check(jumpedWalk, "jump into walkFree");
    Intent backAuto{{0.f, 1.2f}, 0.f, Tag::Idle, None};
    bool jumpedAuto = false;
    for (int i = 0; i < 6; ++i) jumpedAuto |= mover.advance(lib, p1, backAuto, 1.f, 1.f / 30.f);
    check(jumpedAuto, "jump back to auto");
    std::cout << "OK\n";
    return 0;
}
'''
        with TemporaryDirectory() as folder:
            tmp = Path(folder)
            pkg = tmp / 'movimento.vig'
            base.pack(pkg)
            src = tmp / 'motion_probe.cpp'
            src.write_text(probe_src, encoding='utf-8')
            env = probes.environment()
            cmd = probes.template('CMakeFiles/vigilia-engine.dir/src/app/main.cpp.o', env)
            cmd.remove('-O3')
            cmd += [f'-iquote', str(engine / 'src/animation'), '-O1', '-ffunction-sections', '-fdata-sections']
            motion_obj = tmp / 'motion.o'
            probe_obj = tmp / 'motion_probe.o'
            subprocess.run([*cmd, '-c', str(engine / 'src/animation/motion.cpp'), '-o', str(motion_obj)],
                           env=env, check=True)
            subprocess.run([*cmd, '-c', str(src), '-o', str(probe_obj)], env=env, check=True)
            exe = tmp / 'probe'
            subprocess.run([cmd[0], '-Wl,--gc-sections', str(motion_obj), str(probe_obj), '-o', str(exe)],
                           env=env, check=True)
            res = subprocess.run([str(exe), str(pkg)], capture_output=True, text=True, check=False)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout.strip(), 'OK')


if __name__ == '__main__':
    unittest.main()
