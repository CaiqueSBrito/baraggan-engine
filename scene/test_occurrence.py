from copy import deepcopy
import json
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory
from unittest import mock
import unittest

import casts
import editing
import house
import test_legacy_fixture
import occurrence
import occurrence_check
import project


SCENE = Path(__file__).resolve().parent
SOURCE_PLAN = project.PLAN
DISTRICT_HOUSE = 'B'
DAREN = 'A/npc/daren'
ESTUDIO = 'estúdio'


def setUpModule():
    test_legacy_fixture.use()


def _line(line_id, when, grants=None):
    line = dict(id=line_id, text='Texto de teste.', title='Teste', when=when, legacy_order=999)
    if grants is not None:
        line['grants'] = grants
    return line


def _lines(npc):
    """Todas as falas do morador: categorizadas e sem categoria."""
    for category in npc['categories']:
        yield from category['lines']
    yield from npc.get('uncategorized', [])


def _strip_grants(plan):
    for npc in plan['studio']['npcs'].values():
        for line in _lines(npc):
            line.pop('grants', None)


def _daren_lines(plan):
    return plan['studio']['npcs'][DAREN]['categories'][0]['lines']


def _solid_centre(plan):
    return next(b['center'] for b in plan.boxes if b.get('solid') and 'motion' not in b and min(b['size']) > .4)


class OccurrenceCheckTests(unittest.TestCase):
    def setUp(self):
        self.tmp = TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.occurrences = self.root / 'occurrences'
        self.occurrences.mkdir()
        self.manifest = json.loads((project.OCCURRENCES / 'vig-001.json').read_text(encoding='utf-8'))
        self.plan = json.loads(SOURCE_PLAN.read_text(encoding='utf-8'))
        # Cópia do bairro e da planta: a criação de ocorrência grava a cena.
        self.district = self.root / 'district.json'
        self.district.write_bytes(project.DISTRICT.read_bytes())
        self.root.joinpath('plan.json').write_bytes(SOURCE_PLAN.read_bytes())
        shutil.copytree(SOURCE_PLAN.parent / 'plantas', self.root / 'plantas')
        for source in (self.plan, json.loads(self.district.read_text(encoding='utf-8'))):
            for entry in source['studio']['imports'].values():
                (self.root / entry['file']).parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(SOURCE_PLAN.parent / entry['file'], self.root / entry['file'])
        (self.occurrences / 'vig-001.json').write_text(json.dumps(self.manifest, ensure_ascii=False), encoding='utf-8')
        patch = mock.patch.object(project, 'OCCURRENCES', self.occurrences)
        patch.start()
        self.addCleanup(patch.stop)

    def _check(self, manifest_change=None, plan_change=None):
        """Checa uma cópia do manifesto. Sem plan_change, usa a planta real (que tem GLBs locais)."""
        plan_path = SOURCE_PLAN
        if plan_change is not None:
            plan = deepcopy(self.plan)
            # GLB locais só existem na pasta da cena: sem imports, instâncias e aparelhos que dependem deles.
            plan['studio'].update(imports={}, instances={}, devices={})
            plan_change(plan)
            plan_path = self.root / 'plan.json'
            plan_path.write_text(json.dumps(plan, ensure_ascii=False), encoding='utf-8')
        manifest = deepcopy(self.manifest)
        manifest['local'] = {'planta': str(plan_path)}
        if manifest_change is not None:
            manifest_change(manifest)
        (self.occurrences / 'vig-001.json').write_text(json.dumps(manifest, ensure_ascii=False), encoding='utf-8')
        return occurrence_check.check('vig-001')

    @staticmethod
    def _entities(items):
        return {item['entity'] for item in items}

    def _assert_refused(self, result, expected):
        """Recusa com exatamente os erros esperados; 'estúdio' nunca deve aparecer."""
        self.assertFalse(result['ok'], result)
        self.assertEqual(self._entities(result['erros']), set(expected), result['erros'])
        self.assertNotIn(ESTUDIO, self._entities(result['erros']))

    def test_vig001_is_approved_without_warnings(self):
        result = self._check()

        self.assertTrue(result['ok'], result['erros'])
        self.assertEqual(result['erros'], [])
        self.assertEqual(result['avisos'], [])

    def test_optional_line_that_never_releases_is_a_warning(self):
        result = self._check(plan_change=lambda p: _daren_lines(p).append(
            _line('testeFalaOpcional', dict(terms=['zzz_inexistente']))))

        self.assertTrue(result['ok'], result['erros'])
        self.assertIn(f'{DAREN}/testeFalaOpcional', self._entities(result['avisos']))

    def test_trace_inside_wall_is_refused(self):
        centre = _solid_centre(house.load(SOURCE_PLAN))
        trace = dict(id='parede', titulo='Marca', nota='Nota', posicao=centre, alcance=1.6)

        result = self._check(lambda m: m.update(vestigios=[trace]))

        self._assert_refused(result, {'vestigio/parede'})
        self.assertEqual([e['field'] for e in result['erros']], ['posicao'])

    def test_trace_on_upper_floor_is_reachable_by_stairs(self):
        slabs, _ = occurrence_check._navigation(house.load(SOURCE_PLAN))
        x0, z0, x1, z1, _bottom, top = next(
            s for s in slabs if s[5] > 2.0 and s[2] - s[0] > 1.0 and s[3] - s[1] > 1.0)
        trace = dict(id='alto', titulo='Marca', nota='Nota', posicao=[(x0 + x1) / 2, top + 1.0, (z0 + z1) / 2],
                     alcance=1.6)

        result = self._check(lambda m: m.update(vestigios=[trace]))

        self.assertTrue(result['ok'], result['erros'])
        self.assertNotIn('vestigio/alto', self._entities(result['erros']))

    def test_line_that_grants_evidence_and_never_releases_is_refused(self):
        def change(plan):
            _strip_grants(plan)
            _daren_lines(plan).append(_line('testeFalaSemTexto', dict(terms=['zzz_inexistente']), 'body'))

        result = self._check(plan_change=change)

        self._assert_refused(result, {f'{DAREN}/testeFalaSemTexto'})

    def test_dependency_cycle_is_refused(self):
        titles = {row['id']: row['titulo'] for row in casts.load()['venn']['provas']}

        def change(plan):
            _strip_grants(plan)
            lines = _daren_lines(plan)
            lines.append(_line('testeCicloA', dict(terms=[titles['denial']]), 'fever'))
            lines.append(_line('testeCicloB', dict(terms=[titles['fever']]), 'denial'))

        result = self._check(plan_change=change)

        self._assert_refused(result, {f'{DAREN}/testeCicloA', f'{DAREN}/testeCicloB'})

    def test_unknown_when_condition_is_refused(self):
        result = self._check(plan_change=lambda p: _daren_lines(p).append(
            _line('testeCondicao', dict(clima='chuva', terms=['Vasilha']))))

        self._assert_refused(result, {f'{DAREN}/testeCondicao'})
        self.assertEqual(result['erros'][0]['field'], 'when.clima')

    def test_deposit_without_cartridges_is_refused(self):
        result = self._check(lambda m: m['deposito'].update(cartuchos=0))

        self._assert_refused(result, {'deposito'})
        self.assertEqual(result['erros'][0]['field'], 'cartuchos')

    def test_district_occurrence_uses_offset_for_reach_and_walls(self):
        doc = editing.Document(self.district, neighborhood=True)
        limits = occurrence._building_bounds(doc, DISTRICT_HOUSE)
        centre = [(lo + hi) / 2 for lo, hi in limits]
        contract = self.manifest['contrato']

        def create(identifier, olho, vestigios):
            return occurrence.create(
                identifier, casa=DISTRICT_HOUSE, titulo='Teste de bairro', contratante=contract['contratante'],
                cliente=contract['cliente'], endereco=contract['endereco'], pedido=contract['pedido'],
                valor=contract['valor'], desconto=contract['desconto_dano'], olho=olho, frente=[0, 0, 1],
                sem_deposito=True, sem_disjuntor=True, vigilia=[], vestigios=vestigios, district=str(self.district),
            )

        # Ocorrência provisória só para obter a geometria real da casa no bairro, com o deslocamento aplicado.
        create('base', centre, [dict(id='base', titulo='Base', nota='Base', posicao=centre, alcance=1.6)])
        resolved = occurrence.resolve('base')
        _doc, plan, _building = occurrence_check._load(resolved)
        plan = occurrence.shift_plan(deepcopy(plan), resolved['offset'])
        slabs, _flights = occurrence_check._navigation(plan)
        floor = min(s[5] for s in slabs)
        x0, z0, x1, z1, _bottom, top = max(
            (s for s in slabs if abs(s[5] - floor) < .05), key=lambda s: (s[2] - s[0]) * (s[3] - s[1]))
        olho = [(x0 + x1) / 2, top + 1.48, (z0 + z1) / 2]
        reach = [x0 + (x1 - x0) / 4, top + .75, z0 + (z1 - z0) / 4]
        wall = _solid_centre(plan)

        create('ok', olho, [dict(id='alcancavel', titulo='Marca', nota='Nota', posicao=reach, alcance=1.6)])
        create('fora', olho, [dict(id='fora', titulo='Marca', nota='Nota', posicao=wall, alcance=1.6)])

        approved = occurrence_check.check('ok')
        self.assertTrue(approved['ok'], approved['erros'])
        self.assertEqual(approved['erros'], [])

        refused = occurrence_check.check('fora')
        self._assert_refused(refused, {'vestigio/fora'})


if __name__ == '__main__':
    unittest.main()
