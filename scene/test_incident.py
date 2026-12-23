"""Ruptura em um pacote com mais de uma casa jogável."""
import json
from pathlib import Path
import unittest

import editing
import incident
import neighborhood

ROOT = Path(__file__).resolve().parent


class DistrictRuptureTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.doc = editing.Document(ROOT / 'district.json', neighborhood=True)
        cls.plans, cls.layout = neighborhood.houses(cls.doc, 'B')
        materials = sorted({box['material'] for plan in cls.plans.values() for box in plan.boxes})
        cls.index = dict(layers=['procedural: ' + name for name in materials])
        cls.points = {key: next(tuple(box['center']) for entity in plan.building.entities.values()
                                if entity.kind == 'wall' for box in entity.boxes
                                if box.get('wallCore') and incident.impact(plan, box['center']))
                      for key, plan in cls.plans.items()}

    def rebuild(self, structure, houses, applied=0):
        event, *payload = structure.rebuild([self.points[key] for key in houses], applied)
        event = json.loads(event)
        del event['ms']
        return event, [bytes(block) for block in payload]

    def structure(self):
        return incident.Structure(self.plans, self.index)

    def test_primary_house_leads_the_package(self):
        self.assertEqual(list(self.plans), ['B', 'A'])
        self.assertNotEqual(self.layout, neighborhood.houses(self.doc, 'A')[1])

    def test_each_house_keeps_its_own_damage(self):
        first = self.structure()
        only_a = self.rebuild(first, 'A')[0]
        only_b = self.rebuild(self.structure(), 'B')[0]
        both = self.rebuild(first, 'AB', 1)[0]
        self.assertTrue(only_a['hidden'] and only_b['hidden'])
        # Lotes e corpos de B vêm antes dos de A no pacote.
        self.assertLess(max(only_b['hidden']), min(only_a['hidden']))
        self.assertLess(max(only_b['removed']), min(only_a['removed']))
        for field in ('hidden', 'removed'):
            self.assertEqual(sorted(both[field]), sorted(only_a[field] + only_b[field]))
        # O segundo impacto só solta peças da casa atingida.
        self.assertEqual(both['fragments'], only_b['fragments'])

    def test_reload_restores_both_houses(self):
        played = self.structure()
        self.rebuild(played, 'A')
        live, geometry = self.rebuild(played, 'AB', 1)
        saved, restored = self.rebuild(self.structure(), 'AB', 2)
        self.assertEqual(restored, geometry)
        self.assertEqual(saved['fragments'], [])
        for field in ('hidden', 'removed', 'bodies', 'layers', 'broken_panes'):
            self.assertEqual(saved[field], live[field])


if __name__ == '__main__':
    unittest.main()
