"""Paridade e desempenho de Demolition (C++) frente à referência Python."""
from collections import defaultdict
from copy import copy
from dataclasses import replace
from itertools import chain
import json
import math
from pathlib import Path
import random
import struct
import subprocess
from tempfile import TemporaryDirectory
import time
from types import SimpleNamespace
from typing import NamedTuple
import unittest

import numpy as np

import architecture
import bake
import case_pickup
import damage
import editing
import fracture
import grounds
import house
import neighborhood
import occurrence
import project
import scans
import scenery
import streets
from structure import bounds as box_bounds
import test_creature

SCENE = Path(__file__).resolve().parent
ENGINE = SCENE.parent
BUILD = ENGINE / 'build'
PROBE_SOURCES = ('venn/demolition.cpp', 'scene/demolition_probe.cpp')
_WORD = struct.Struct('<I')
_DEBRIS_LIMIT = 1024
_SHOTS = 12
_SHOT_DEBRIS = 64
_USELESS = ('Sem rombo', 'Sem dano adicional')


def _live_ref():
    """A mesma demolição pelos módulos Python que o editor usa."""
    class Impact(NamedTuple):
        x: float
        y: float
        z: float
        pd: int = 5
        centimeters: int = 46
        creature: int = 0

    def find_impact(plan, point, pd=5, radius=.46):
        local = tuple(point)
        x, y, z = local
        for entity in plan.building.entities.values():
            if entity.kind not in ('floor', 'wall'):
                continue
            c = entity.components
            height = y - 3 * c['floor']
            if entity.kind == 'floor':
                if not -c['thickness'] <= height <= 0:
                    continue
                normal, height, side = 1, 0, 1
            else:
                normal = 2 if c['a'][1] == c['b'][1] else 0
                side = 1 if local[normal] >= c['a'][normal // 2] else -1
            for box in entity.boxes:
                if entity.kind == 'wall' and not box.get('wallCore'):
                    continue
                if all(lo - 1e-6 <= a <= hi + 1e-6 for (lo, hi), a in zip(box_bounds(box), local)):
                    return dict(id=entity.id, x=x, z=z, height=height, side=side, pd=pd, radius=radius)
        return None

    def box_key(box):
        return tuple(box['center']), tuple(box['size']), box['material'], bool(box.get('solid'))

    class Structure:
        def __init__(self, plans, index):
            self.base = plans
            self.index = index
            self.layers = fracture._layers(self.index)
            self.materials = _materials()
            self.static = defaultdict(list)
            batch, body = 0, sum(len(plan.doors) for plan in plans.values()) + 4
            for plan in plans.values():
                for box in plan.boxes:
                    solid = box.get('solid')
                    if 'motion' not in box:
                        self.static[box_key(box)].append((batch, body if solid else None))
                        batch += 1
                    if solid:
                        body += 1
            self.previous = self.base
            self.impacts = ()
            self.debris = ()

        def _impact(self, item):
            for name, plan in self.base.items():
                hit = find_impact(plan, item[:3], item.pd, item.centimeters / 100)
                if hit:
                    return name, hit
            return None

        def _damage_plan(self, name, hits):
            plan = self.base[name]
            building = copy(plan.building)
            building.entities = {}
            targets = {hit['id'] for hit in hits}
            for identifier, entity in plan.building.entities.items():
                components = entity.components
                if identifier in targets:
                    damage_state = components['damage']
                    components = dict(components, damage=dict(damage_state, hits=damage_state['hits'].copy()))
                building.entities[identifier] = replace(entity, boxes=entity.boxes.copy(), components=components)
            return replace(plan, building=building, boxes=plan.boxes.copy())

        def rebuild(self, impacts, applied):
            start = time.perf_counter()
            impacts = tuple(impacts)
            prefix = applied if applied and self.impacts == impacts[:applied] else 0
            plans = dict(self.previous if prefix else self.base)
            hits = defaultdict(list)
            event = dict(fragments=[])
            inert, debris, shots = [], list(self.debris[:prefix]), 0
            for i, item in enumerate(impacts):
                shots += not item.creature
                found = self._impact(item)
                if found is None:
                    if item.creature:
                        inert.append(i)
                    elif i >= prefix:
                        debris.append(0)
                    continue
                name, hit = found
                hits[name].append(hit)
                if i < prefix:
                    continue
                before, after = plans[name], self._damage_plan(name, hits[name])
                damage.apply(after, hits[name])
                useless = after.damage['hits'][-1]['result'] in _USELESS
                pieces = None if item.creature and useless else fracture.fracture(before, after, self.index)
                loose = sum(len(piece['boxes']) for piece in pieces['fragments']) if pieces else 0
                if item.creature and (useless or sum(debris) + loose + _SHOT_DEBRIS * (_SHOTS - shots) > _DEBRIS_LIMIT):
                    hits[name].pop()
                    inert.append(i)
                    continue
                debris.append(loose)
                kept = {id(pane) for pane in before.panes}
                after.panes = [pane for pane in after.panes if id(pane) in kept]
                plans[name] = after
                if i >= applied:
                    event['fragments'].extend(pieces['fragments'])
            if inert:
                event['inert'] = inert
                if applied + len(inert) == len(impacts):
                    event['ms'] = 1000 * (time.perf_counter() - start)
                    return (json.dumps(event).encode(),)
                impacts = tuple(item for i, item in enumerate(impacts) if i not in inert)
            remaining = {k: list(v) for k, v in self.static.items()}
            parts, bodies, layers = [], [], []
            for box in chain.from_iterable(plan.boxes for plan in plans.values()):
                if 'motion' in box:
                    continue
                original = remaining.get(box_key(box))
                if original:
                    original.pop()
                    continue
                material = box['material']
                finish = self.materials[material]
                mesh = bake.box_mesh(box, self.layers[material], finish)
                bake.mark_detail(mesh.vertices, bake.grain_family(finish))
                parts.append(mesh)
                if box.get('solid'):
                    bodies.append([*box['center'], *box['size']])
                    layers.append(self.layers[material])
            lost = [pair for group in remaining.values() for pair in group]
            panes = {id(pane) for plan in plans.values() for pane in plan.panes}
            glass = chain.from_iterable(plan.panes for plan in self.base.values())
            event.update(hidden=[b for b, _ in lost], removed=[i for _, i in lost if i is not None], bodies=bodies,
                         layers=layers, broken_panes=[i for i, pane in enumerate(glass) if id(pane) not in panes])
            entities = dict(chain.from_iterable(plan.building.entities.items() for plan in plans.values()))
            nav = memoryview(bake.navigation(SimpleNamespace(building=SimpleNamespace(entities=entities))))
            slab_end = 12 + 24 * _WORD.unpack_from(nav, 4)[0]
            vertices = indices = b''
            if parts:
                mesh = bake.join_meshes(parts)
                vertices, indices = memoryview(mesh.vertices).cast('B'), memoryview(mesh.indices).cast('B')
            self.previous = plans
            self.impacts, self.debris = impacts, tuple(debris)
            event['ms'] = 1000 * (time.perf_counter() - start)
            return json.dumps(event, allow_nan=False).encode(), nav[12:slab_end], nav[slab_end:], vertices, indices

    return SimpleNamespace(Impact=Impact, impact=find_impact, Structure=Structure)


def _f32_point(point):
    return struct.unpack('<3f', struct.pack('<3f', float(point[0]), float(point[1]), float(point[2])))


def _f32_ulp(a, b):
    fa = struct.unpack('<f', struct.pack('<f', float(a)))[0]
    fb = struct.unpack('<f', struct.pack('<f', float(b)))[0]
    if fa == 0.0 and fb == 0.0:
        return 0
    if math.isnan(fa) or math.isnan(fb):
        return 999999
    if math.isinf(fa) or math.isinf(fb):
        return 0 if fa == fb else 999999
    ia = struct.unpack('<i', struct.pack('<f', fa))[0]
    ib = struct.unpack('<i', struct.pack('<f', fb))[0]
    if ia < 0:
        ia = 0x80000000 - ia
    if ib < 0:
        ib = 0x80000000 - ib
    return abs(ia - ib)


class ProbeClient:
    def __init__(self, binary):
        self.proc = subprocess.Popen(
            [str(binary)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            text=True,
            env=test_creature.environment(),
        )

    def _call(self, payload):
        self.proc.stdin.write(json.dumps(payload) + '\n')
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        if not line:
            raise RuntimeError('sonda C++ encerrou inesperadamente')
        return json.loads(line)

    def load(self, structure_path, package_path=None):
        req = {'op': 'load', 'structure': str(structure_path)}
        if package_path is not None:
            req['package'] = str(package_path)
        return self._call(req)

    def rebuild(self, impacts, applied=0):
        return self._call({
            'op': 'rebuild',
            'applied': applied,
            'impacts': [[float(i.x), float(i.y), float(i.z), int(i.pd), int(i.centimeters), int(i.creature)]
                        for i in impacts],
        })

    def close(self):
        if self.proc.poll() is None:
            try:
                self.proc.stdin.write('{"op":"quit"}\n')
                self.proc.stdin.flush()
            except BrokenPipeError:
                pass
            self.proc.wait(timeout=5)
        if self.proc.stdin:
            self.proc.stdin.close()
        if self.proc.stdout:
            self.proc.stdout.close()


def _materials():
    scene = house.read_json(SCENE / 'scene.json')
    return scans.resolve(scene['materials'] | architecture.MATERIALS | grounds.MATERIALS |
                         case_pickup.MATERIALS | scenery.MATERIALS | streets.MATERIALS, scene['scans'])


def _make_index(plans):
    names = sorted({box['material'] for plan in plans.values() for box in plan.boxes})
    return {'layers': ['procedural: ' + n for n in names]}


class DemolitionTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = TemporaryDirectory()
        cls.root = Path(cls.temp.name)
        cls.probe = test_creature.compile_probe(cls.root / 'build', PROBE_SOURCES, ('-iquote', ENGINE / 'venn'))
        cls.ref = _live_ref()
        cls.materials = _materials()

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def _client(self):
        client = ProbeClient(self.probe)
        self.addCleanup(client.close)
        return client

    def _assert_f32_close(self, got, exp, label, max_ulps):
        diff = _f32_ulp(got, exp)
        if diff > max_ulps[0]:
            max_ulps[0] = diff
        if diff > 1:
            self.fail(f'{label}: cpp={got!r} py={exp!r} ulp={diff}')

    def _compare_step(self, py_res, cpp_res, label, max_ulps):
        event_raw, *payload = py_res
        event = json.loads(event_raw)
        py_changed = 'hidden' in event
        self.assertTrue(cpp_res['ok'], cpp_res.get('error'))
        self.assertEqual(cpp_res['changed'], py_changed, label)
        self.assertEqual(cpp_res['inert'], event.get('inert', []), label)
        self.assertEqual(len(cpp_res['fragments']), len(event['fragments']), label)
        for fi, (cf, pf) in enumerate(zip(cpp_res['fragments'], event['fragments'])):
            for k in range(3):
                self._assert_f32_close(cf['velocity'][k], pf['velocity'][k], f'{label}.frag[{fi}].vel[{k}]', max_ulps)
            self.assertEqual(len(cf['boxes']), len(pf['boxes']), f'{label}.frag[{fi}].boxes')
            for bi, (cb, pb) in enumerate(zip(cf['boxes'], pf['boxes'])):
                self.assertEqual(cb['layer'], pb['layer'], f'{label}.frag[{fi}].box[{bi}].layer')
                for k in range(3):
                    self._assert_f32_close(cb['center'][k], pb['center'][k], f'{label}.frag[{fi}].box[{bi}].c[{k}]', max_ulps)
                    self._assert_f32_close(cb['size'][k], pb['size'][k], f'{label}.frag[{fi}].box[{bi}].s[{k}]', max_ulps)
        if not py_changed:
            return event['ms'], cpp_res['ms']

        self.assertEqual(cpp_res['hidden'], event['hidden'], label)
        self.assertEqual(cpp_res['removed'], event['removed'], label)
        self.assertEqual(cpp_res['layers'], event['layers'], label)
        self.assertEqual(cpp_res['broken_panes'], event['broken_panes'], label)
        self.assertEqual(len(cpp_res['bodies']), len(event['bodies']), label)
        for bi, (cb, pb) in enumerate(zip(cpp_res['bodies'], event['bodies'])):
            for k in range(6):
                self._assert_f32_close(cb[k], pb[k], f'{label}.body[{bi}][{k}]', max_ulps)

        py_slabs_bytes, py_flights_bytes, py_verts_bytes, py_idx_bytes = [bytes(b) for b in payload]
        py_slabs = np.frombuffer(py_slabs_bytes, dtype='<f4').reshape(-1, 6)
        py_flights = np.frombuffer(py_flights_bytes, dtype='<f4').reshape(-1, 5)
        self.assertEqual(len(cpp_res['slabs']), len(py_slabs), f'{label}.slabs')
        for si, (cs, ps) in enumerate(zip(cpp_res['slabs'], py_slabs)):
            for k in range(6):
                self._assert_f32_close(cs[k], float(ps[k]), f'{label}.slab[{si}][{k}]', max_ulps)
        self.assertEqual(len(cpp_res['flights']), len(py_flights), f'{label}.flights')
        for fi, (cf, pf) in enumerate(zip(cpp_res['flights'], py_flights)):
            for k in range(5):
                self._assert_f32_close(cf[k], float(pf[k]), f'{label}.flight[{fi}][{k}]', max_ulps)

        cpp_idx_bytes = bytes.fromhex(cpp_res['indices'])
        self.assertEqual(cpp_idx_bytes, py_idx_bytes, f'{label}.indices')

        cpp_verts_bytes = bytes.fromhex(cpp_res['vertices'])
        self.assertEqual(len(cpp_verts_bytes), len(py_verts_bytes), f'{label}.vertices.len')
        if py_verts_bytes:
            cv_f = np.frombuffer(cpp_verts_bytes, dtype='<f4').reshape(-1, 15)
            pv_f = np.frombuffer(py_verts_bytes, dtype='<f4').reshape(-1, 15)
            cv_u = np.frombuffer(cpp_verts_bytes, dtype='<u4').reshape(-1, 15)
            pv_u = np.frombuffer(py_verts_bytes, dtype='<u4').reshape(-1, 15)
            # Campos exatos: layer(8), occlusion(9), sky(10), day(11), dusk(12), night(13), lamp(14)
            np.testing.assert_array_equal(cv_u[:, 8:], pv_u[:, 8:], err_msg=f'{label}.vertices.exact')
            # Campos float32 (pos, normal, uv): <= 1 ULP
            diff_mask = ~np.isclose(cv_f[:, :8], pv_f[:, :8], rtol=0, atol=0)
            diff_mask &= ~((cv_f[:, :8] == 0.0) & (pv_f[:, :8] == 0.0))
            if np.any(diff_mask):
                rows, cols = np.nonzero(diff_mask)
                for r, c in zip(rows, cols):
                    self._assert_f32_close(float(cv_f[r, c]), float(pv_f[r, c]), f'{label}.v[{r}][{c}]', max_ulps)
        return event['ms'], cpp_res['ms']

    def test_load_real_packages_and_reject_mismatched_pairs(self):
        client = self._client()
        for rel in (Path('casa.estrutura'), Path('ocorrencias/vig-002/casa.estrutura')):
            est = project.BUILD / rel
            pkg = est.with_suffix('.vig')
            if not est.is_file():
                self.fail(f'arquivo ausente: {est}')
            res = client.load(est, pkg)
            self.assertTrue(res['ok'], res.get('error'))
            self.assertLess(res['ms'], 100.0, f'{rel} levou {res["ms"]:.2f} ms')
            print(f'[load] {rel}: {res["ms"]:.2f} ms')

        good_est = project.BUILD / 'casa.estrutura'
        good_pkg = project.BUILD / 'casa.vig'
        data = json.loads(good_est.read_text(encoding='utf-8'))

        # Ausente
        res = client.load(self.root / 'nao-existe.estrutura')
        self.assertFalse(res['ok'])
        self.assertIn('Prepare de novo com', res['error'])

        # Magic inválido
        bad_magic = self.root / 'bad_magic.estrutura'
        bad_magic.write_text(json.dumps(data | {'magic': 'XXXX'}), encoding='utf-8')
        res = client.load(bad_magic)
        self.assertFalse(res['ok'])
        self.assertIn('Prepare de novo com', res['error'])

        # Versão inválida
        bad_ver = self.root / 'bad_ver.estrutura'
        bad_ver.write_text(json.dumps(data | {'version': 99}), encoding='utf-8')
        res = client.load(bad_ver)
        self.assertFalse(res['ok'])
        self.assertIn('Prepare de novo com', res['error'])

        # JSON truncado
        trunc = self.root / 'trunc.estrutura'
        trunc.write_bytes(good_est.read_bytes()[:128])
        res = client.load(trunc)
        self.assertFalse(res['ok'])
        self.assertIn('Prepare de novo com', res['error'])

        # Tamanho diferente
        wrong_size = self.root / 'wrong_size.vig'
        wrong_size.write_bytes(good_pkg.read_bytes()[:1024])
        res = client.load(good_est, wrong_size)
        self.assertFalse(res['ok'])
        self.assertIn('Prepare de novo com', res['error'])

        # 1 byte alterado no cabeçalho (com digest válido para o cabeçalho intacto)
        raw_orig = good_pkg.read_bytes()[:bake.STRUCTURE_HEAD_BYTES]
        good_head_pkg = self.root / 'good_head.vig'
        good_head_pkg.write_bytes(raw_orig)
        same_size_est = self.root / 'same_size.estrutura'
        same_size_est.write_text(
            json.dumps(data | {
                'package_bytes': len(raw_orig),
                'package_digest': bake.structure_digest(len(raw_orig), raw_orig),
            }),
            encoding='utf-8',
        )
        ok_head = client.load(same_size_est, good_head_pkg)
        self.assertTrue(ok_head['ok'], ok_head.get('error'))

        bad_byte = self.root / 'bad_byte.vig'
        raw = bytearray(raw_orig)
        raw[0] ^= 0xFF
        bad_byte.write_bytes(raw)
        res = client.load(same_size_est, bad_byte)
        self.assertFalse(res['ok'])
        self.assertIn('Prepare de novo com', res['error'])

    def _collect_sequence(self, plans):
        rng = random.Random(20260401)
        Impact = self.ref.Impact
        cores = {}
        corners = []
        floors = []
        window_hits = []
        stairs_hits = []
        for plan in plans.values():
            for e in plan.building.entities.values():
                if e.kind == 'wall':
                    core = e.components['damage']['core']
                    c_wall = e.components
                    normal = 2 if c_wall['a'][1] == c_wall['b'][1] else 0
                    axis = 2 - normal
                    end_a = c_wall['a'][axis // 2]
                    end_b = c_wall['b'][axis // 2]
                    for b in e.boxes:
                        if not b.get('wallCore'):
                            continue
                        if self.ref.impact(plan, b['center']):
                            cores.setdefault(core, []).append(_f32_point(b['center']))
                        # Procura ponto de núcleo próximo (<= 0,25 m) das extremidades da parede.
                        lo = b['center'][axis] - b['size'][axis] / 2.0
                        hi = b['center'][axis] + b['size'][axis] / 2.0
                        for end_pos, shift in ((end_a, 0.12), (end_b, -0.12)):
                            if lo - 1e-6 <= end_pos + shift <= hi + 1e-6 and abs((end_pos + shift) - end_pos) <= 0.25:
                                pt = list(b['center'])
                                pt[axis] = end_pos + shift
                                if self.ref.impact(plan, pt):
                                    corners.append(_f32_point(pt))
                elif e.kind == 'floor':
                    for b in e.boxes:
                        c = b['center']
                        top = (c[0], 3.0 * e.components['floor'], c[2])
                        if self.ref.impact(plan, top):
                            floors.append((e.components['floor'], _f32_point(top)))
                elif e.kind == 'window' and not window_hits:
                    parent = plan.building.entities.get(e.components['supports'][0]) if e.components.get('supports') else None
                    if parent and parent.kind == 'wall':
                        oc = e.components['opening']['center']
                        os_ = e.components['opening']['size']
                        normal = 2 if parent.components['a'][1] == parent.components['b'][1] else 0
                        axis = 2 - normal
                        candidates = []
                        for d_axis, delta in (
                            (axis, -(os_[axis] / 2.0 + 0.08)),
                            (axis, +(os_[axis] / 2.0 + 0.08)),
                            (1, -(os_[1] / 2.0 + 0.25)),
                            (1, +(os_[1] / 2.0 + 0.25)),
                        ):
                            pt = list(oc)
                            pt[d_axis] += delta
                            if self.ref.impact(plan, pt, 5, 1.5):
                                candidates.append(_f32_point(pt))
                        if len(candidates) == 4:
                            window_hits = candidates
                elif e.kind == 'stairs' and not stairs_hits:
                    x0, x1, z0, z1 = e.components['rect']
                    cx = (x0 + x1) / 2.0
                    y = 3.0 * e.components['floor'] - 0.05
                    candidates = []
                    for t in (0.15, 0.5, 0.85):
                        pt = (cx, y, z0 + (z1 - z0) * t)
                        if self.ref.impact(plan, pt, 5, 1.5):
                            candidates.append(_f32_point(pt))
                    if len(candidates) == 3:
                        stairs_hits = candidates

        seq = []
        # Todos os núcleos presentes
        for _, pts in sorted(cores.items()):
            seq.append(Impact(*pts[0], 5, 46, 0))
        # Canto de parede
        if corners:
            seq.append(Impact(*corners[0], 5, 46, 0))
        # Quebra efetiva de janela (4 impactos ao redor da abertura)
        for pt in window_hits:
            seq.append(Impact(*pt, 5, 150, 0))
        # Queda efetiva de escada (3 impactos grandes no piso suporte)
        for pt in stairs_hits:
            seq.append(Impact(*pt, 5, 150, 0))
        # Dano repetido em madeira PD=1 acumulando até atravessar e depois Sem dano adicional
        if 'wood' in cores:
            wp = cores['wood'][min(1, len(cores['wood']) - 1)]
            seq.extend([Impact(*wp, 1, 46, 0), Impact(*wp, 1, 46, 0), Impact(*wp, 1, 46, 0)])
        # Tiro em concreto PD=1 (Sem rombo), PD=2 (cavidade) e criatura inerte
        if 'concrete' in cores:
            cp = cores['concrete'][0]
            seq.append(Impact(*cp, 1, 46, 1))
            seq.append(Impact(*cp, 1, 46, 0))
            seq.append(Impact(*cp, 2, 46, 0))
        # Fora da casa
        seq.append(Impact(100.0, 50.0, 100.0, 5, 70, 1))
        seq.append(Impact(100.0, 50.0, 100.0, 5, 46, 0))
        # Piso superior (sobre teto inferior)
        upper = [p for fl, p in floors if fl > 0]
        if upper:
            seq.append(Impact(*upper[0], 5, 60, 0))
        elif floors:
            seq.append(Impact(*floors[0][1], 5, 60, 0))
        # Mistura aleatória adicional até 24 impactos
        pool = [p for pts in cores.values() for p in pts]
        while len(seq) < 24 and pool:
            pt = rng.choice(pool)
            pd = rng.randint(1, 5)
            cm = rng.choice((46, 60, 95, 120))
            cr = rng.choice((0, 1))
            seq.append(Impact(*pt, pd, cm, cr))
        return seq[:24], len(corners), len(window_hits), len(stairs_hits)

    def _run_budget_suite(self, name, plans, index, est_path, max_ulps):
        Impact = self.ref.Impact
        spots = []
        for plan in plans.values():
            for e in plan.building.entities.values():
                if e.kind != 'wall':
                    continue
                for b in e.boxes:
                    if b.get('wallCore') and min(b['size'][1], max(b['size'][0], b['size'][2])) > 1.5:
                        pt = _f32_point(b['center'])
                        if self.ref.impact(plan, pt, 5, 1.5):
                            spots.append(pt)
        py_budget = self.ref.Structure(plans, index)
        client_budget = self._client()
        loaded = client_budget.load(est_path)
        self.assertTrue(loaded['ok'], loaded.get('error'))

        kept = []
        boxes = 0
        budget_refused = 0
        for step, pt in enumerate(spots * 2):
            item = Impact(*pt, 5, 150, 1)
            candidate = [*kept, item]
            py_res = py_budget.rebuild(candidate, len(kept))
            cpp_res = client_budget.rebuild(candidate, len(kept))
            self._compare_step(py_res, cpp_res, f'{name}.budget[{step}]', max_ulps)
            if cpp_res['changed']:
                kept.append(item)
                boxes += sum(len(frag['boxes']) for frag in cpp_res['fragments'])
            else:
                self.assertTrue(cpp_res['inert'], f'{name}.budget[{step}]')
                # Distingue limite de escombros de Sem dano adicional checando se um tiro no mesmo ponto ainda rompe.
                if boxes > 0:
                    shot_check = self.ref.Structure(plans, index)
                    shot_check.rebuild(kept, 0)
                    shot_ev = json.loads(shot_check.rebuild([*kept, Impact(*pt, 5, 150, 0)], len(kept))[0])
                    loose = sum(len(f['boxes']) for f in shot_ev['fragments'])
                    if shot_ev.get('hidden') and loose > 0 and boxes + loose + _SHOT_DEBRIS * _SHOTS > _DEBRIS_LIMIT:
                        budget_refused += 1
        self.assertGreater(budget_refused, 0, f'{name}: nenhum golpe recusado pelo limite de escombros')
        self.assertLessEqual(boxes, _DEBRIS_LIMIT - _SHOTS * _SHOT_DEBRIS)

        # Após o limite, um tiro ainda rompe normalmente.
        shot_spot = spots[0]
        shot = Impact(*shot_spot, 5, 46, 0)
        py_shot = py_budget.rebuild([*kept, shot], len(kept))
        cpp_shot = client_budget.rebuild([*kept, shot], len(kept))
        self._compare_step(py_shot, cpp_shot, f'{name}.budget.shot', max_ulps)
        self.assertEqual(cpp_shot['inert'], [])
        self.assertTrue(cpp_shot['changed'])
        return boxes, budget_refused

    def _run_parity_suite(self, name, plans):
        index = _make_index(plans)
        est_path = self.root / f'{name}.estrutura'
        est_path.write_text(json.dumps(bake.structure_data(plans, index['layers'], self.materials)), encoding='utf-8')
        client = self._client()
        loaded = client.load(est_path)
        self.assertTrue(loaded['ok'], loaded.get('error'))

        py_struct = self.ref.Structure(plans, index)
        seq, corners_count, win_count, stairs_count = self._collect_sequence(plans)
        flights_before = sum(1 for p in plans.values() for e in p.building.entities.values() if e.kind == 'stairs')
        flights_min = flights_before
        broken_panes_seen = set()
        inert_seen = 0
        max_ulps = [0]
        py_ms_total = 0.0
        cpp_ms_total = 0.0
        kept = []
        applied = 0
        for step, item in enumerate(seq):
            candidate = [*kept, item]
            py_res = py_struct.rebuild(candidate, applied)
            cpp_res = client.rebuild(candidate, applied)
            py_ms, cpp_ms = self._compare_step(py_res, cpp_res, f'{name}.step{step}', max_ulps)
            py_ms_total += py_ms
            cpp_ms_total += cpp_ms
            inert = set(cpp_res['inert'])
            inert_seen += len(inert)
            if cpp_res['changed']:
                broken_panes_seen.update(cpp_res['broken_panes'])
                flights_min = min(flights_min, len(cpp_res['flights']))
            if inert:
                kept = [x for i, x in enumerate(candidate) if i not in inert]
            else:
                kept = candidate
            if cpp_res['changed']:
                applied = len(kept)

        self.assertGreater(corners_count, 0, f'{name}: nenhum canto de parede encontrado')
        self.assertEqual(win_count, 4, f'{name}: esperado 4 impactos de janela')
        self.assertEqual(stairs_count, 3, f'{name}: esperado 3 impactos de escada')
        self.assertTrue(broken_panes_seen, f'{name}: nenhuma janela quebrou')
        self.assertLess(flights_min, flights_before, f'{name}: nenhuma escada caiu ({flights_min} de {flights_before})')
        self.assertGreater(inert_seen, 0, f'{name}: nenhum golpe de criatura inerte')

        # Recomeço (F9) com applied=0 e applied parcial (0 < mid < len(kept)).
        mid = len(kept) // 2
        self.assertTrue(0 < mid < len(kept))

        py_fresh = self.ref.Structure(plans, index)
        client_fresh = self._client()
        self.assertTrue(client_fresh.load(est_path)['ok'])
        self._compare_step(py_fresh.rebuild(kept, 0), client_fresh.rebuild(kept, 0), f'{name}.fresh.f9', max_ulps)
        py_fresh2 = self.ref.Structure(plans, index)
        client_fresh2 = self._client()
        self.assertTrue(client_fresh2.load(est_path)['ok'])
        self._compare_step(py_fresh2.rebuild(kept, mid), client_fresh2.rebuild(kept, mid), f'{name}.fresh.mid', max_ulps)

        # Instância aquecida até `mid`: reuso de prefixo parcial e chamada idempotente.
        py_warm = self.ref.Structure(plans, index)
        client_warm = self._client()
        self.assertTrue(client_warm.load(est_path)['ok'])
        self._compare_step(py_warm.rebuild(kept[:mid], 0), client_warm.rebuild(kept[:mid], 0), f'{name}.warm.init', max_ulps)
        self._compare_step(py_warm.rebuild(kept, mid), client_warm.rebuild(kept, mid), f'{name}.warm.mid', max_ulps)
        self._compare_step(py_warm.rebuild(kept, len(kept)), client_warm.rebuild(kept, len(kept)), f'{name}.warm.same', max_ulps)

        budget_boxes, budget_refused = self._run_budget_suite(name, plans, index, est_path, max_ulps)

        print(f'[parity] {name}: passos={len(seq)} kept={len(kept)} panes={sorted(broken_panes_seen)} '
              f'flights={flights_before}->{flights_min} inert={inert_seen} budget={budget_boxes}({budget_refused} recusas) '
              f'max_ulp={max_ulps[0]} py={py_ms_total:.2f}ms cpp={cpp_ms_total:.2f}ms')
        self.assertLess(cpp_ms_total, py_ms_total, f'{name}: C++ ({cpp_ms_total:.2f}ms) >= Python ({py_ms_total:.2f}ms)')

    def test_parity_main_house(self):
        plan = house.load(project.PLAN)
        self._run_parity_suite('main', {plan.building.id: plan})

    def test_parity_district_houses(self):
        doc = editing.Document(project.DISTRICT, neighborhood=True)
        plans, _ = neighborhood.houses(doc, 'B')
        self._run_parity_suite('district', plans)


if __name__ == '__main__':
    unittest.main()
