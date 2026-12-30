"""Elencos de ocorrência: cada projeto traz os seus, e um projeto sem elencos não herda os de outro."""
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest import mock

import casts
import incident
import occurrence
import occurrence_editing
import project
import scenario
from structure import Invalid


def cast(**changes):
    return dict(rotulo='Os Prado', hospedeiro='rui', cabine=False, especies=['mofo'],
                provas=[dict(id='marca_dupla', titulo='Marca "dupla"', nota='Duas marcas.')]) | changes


class CastsTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        (self.root / 'projeto.json').write_text(json.dumps(dict(nome='Outro', planta='plan.json')))
        self.enterContext(mock.patch.dict(os.environ, UMBRA_PROJECT=str(self.root)))

    def write(self, value):
        (self.root / 'elencos.json').write_text(json.dumps(value))

    def manifest(self, elenco, **opening):
        value = occurrence_editing.template(())
        value.update(titulo='Prova', local=dict(planta='plan.json'), elenco=elenco,
                     vestigios=[dict(id='marca', titulo='Marca', nota='Nota', posicao=[0, 1, 2], alcance=1.6)])
        value['contrato'].update(contratante='A', cliente='B', endereco='C', pedido='D')
        value['abertura'].update(opening)
        return value

    def test_project_without_casts_offers_none(self):
        with self.assertRaises(Invalid) as caught:
            occurrence.validate(self.manifest('venn'))
        self.assertEqual(caught.exception.detail['field'], 'elenco')
        occurrence.validate(self.manifest(''))
        listing = occurrence_editing.Desk(self.root).request(dict(op='list'))
        self.assertEqual([row['id'] for row in listing['casts']], [''])
        self.assertEqual(listing['template']['id'], 'ocorrencia-001')

    def test_project_uses_its_own_cast(self):
        self.write(dict(prado=cast()))
        manifest = occurrence.validate(self.manifest('prado'))
        with self.assertRaisesRegex(ValueError, '"mofo" não existe'):
            incident.require_species(manifest)
        with self.assertRaises(Invalid) as caught:
            occurrence.validate(self.manifest('prado', cabine=True, degrau=[0, 0, 0]))
        self.assertEqual(caught.exception.detail['field'], 'abertura.cabine')
        self.write(dict(prado=cast(cabine=True)))
        occurrence.validate(self.manifest('prado', cabine=True, degrau=[0, 0, 0]))

    def test_bad_cast_names_the_field(self):
        proof = cast()['provas'][0]
        for change, field in ((dict(hospedeiro=None), 'hospedeiro'), (dict(cabine=1), 'cabine'), (dict(outro=1), 'outro'),
                              (dict(especies=['A B']), 'especies[0]'), (dict(provas=[proof, proof]), 'provas[1].id')):
            with self.subTest(field=field), self.assertRaises(Invalid) as caught:
                casts.validate(dict(prado=cast(**change)))
            self.assertEqual(caught.exception.detail['field'], f'prado.{field}')

    def test_native_table_escapes_the_texts(self):
        self.assertIn('VENN_EVIDENCE(MarcaDupla, "marca_dupla", "Marca \\"dupla\\"", "Duas marcas.")\n',
                      casts.render_evidence(cast()))

    def test_scenario_lines_come_from_the_cast_house(self):
        self.write(dict(prado=cast()))
        (self.root / 'cenas').mkdir()
        npcs = {f'{house}/npc/rui': dict(categories=[dict(lines=[dict(id=f'fala{house}', title='T')])]) for house in 'AB'}
        (self.root / 'cenas' / 'plan.json').write_text(json.dumps(dict(studio=dict(npcs=npcs))))
        self.assertEqual(scenario.lines(self.manifest('prado')), {'falaA'})
        self.assertEqual(scenario.lines(self.manifest('')), set())


class NativeTableTests(unittest.TestCase):
    def test_native_table_matches_the_project(self):
        table = project.ROOT / 'nativo' / 'provas.inc'
        if not table.is_file():
            self.skipTest('Projeto sem módulo nativo')
        self.assertEqual(table.read_text(encoding='utf-8'), casts.render_evidence(casts.load()['venn']),
                         'Regenere com: python3 engine/scene/casts.py venn projeto/nativo/provas.inc')


if __name__ == '__main__':
    unittest.main()
