import unittest

import route

LINE = ('Percurso: 7583 quadros | 139.7 FPS | 1% low 60.6 FPS | p50 6.15 ms | p95 12.50 ms | p99 14.02 ms | '
        'máximo 40.08 ms | acima de 16,67 ms: 19 | capturas excluídas: 30 | VMA pico 944.1 MiB | RAM RSS 556.8 MiB\n')
HEAD = 'Vulkan | 1920x1080 | Immediate\n'
RUPTURE = 'Quadro da ruptura até a apresentação: 13.03 ms\n'


class RouteTests(unittest.TestCase):
    def missed(self, run):
        return route.missed(run, route.FLOORS, route.CEILINGS)

    def test_reads_the_run_among_unrelated_lines(self):
        run = route.parse(HEAD + 'Memória | texturas 700 MiB\n' + RUPTURE + LINE +
                          'Quadro lento: 512 | etapa saída de emergência | 40.08 ms\nVMA por classe | malhas 12.0 MiB\n')
        self.assertEqual((run['frames'], run['fps'], run['low'], run['p99'], run['worst'], run['late'], run['vram']),
                         (7583, 139.7, 60.6, 14.02, 40.08, 19, 944.1))
        self.assertEqual(run['slow'], [dict(frame=512, stage='saída de emergência', ms=40.08)])
        self.assertEqual(self.missed(run), [])

    def test_worst_rupture_decides_the_goal(self):
        run = route.parse(HEAD + 'Quadro da ruptura até a apresentação: 16.68 ms\n' + RUPTURE + LINE)
        self.assertEqual(self.missed(run), ['rupture'])

    def test_route_without_rupture_is_judged_by_the_other_goals(self):
        run = route.parse(HEAD + LINE.replace('14.02', '20.01').replace('60.6', '49.9'))
        self.assertIsNone(run['rupture'])
        self.assertEqual(self.missed(run), ['low', 'p99'])
        self.assertIn('não se aplica', route.table([run], route.FLOORS, route.CEILINGS))

    def test_one_run_below_the_goal_fails_the_metric(self):
        good, bad = route.parse(HEAD + LINE), route.parse(HEAD + LINE.replace('139.7', '59.9'))
        rows = {line[:20].strip(): line for line in route.table([good, good, bad], route.FLOORS, route.CEILINGS).splitlines()}
        self.assertTrue(rows['FPS médio'].endswith('FALHOU'))
        self.assertTrue(rows['1% low (FPS)'].endswith('ok'))

    def test_incomplete_or_smaller_run_is_rejected(self):
        for log in (HEAD + RUPTURE, 'Vulkan | 1280x720 | Immediate\n' + LINE):
            with self.assertRaises(ValueError):
                route.parse(log)


if __name__ == '__main__':
    unittest.main()
