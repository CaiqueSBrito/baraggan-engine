"""Mundo único do projeto: a campanha que acompanha o pacote principal e a revisão efetiva de cada caso."""
import json

import editing
import occurrence
import occurrence_rules
import project
import studio

NAME = 'campanha.json'
FORMAT = 1


def path():
    return project.BUILD / NAME


def document():
    return editing.Document(project.WORLD, neighborhood=True)


def revision(doc, manifest):
    """Revisão só do que as casas e a área do caso embutem: editar outro caso não a muda."""
    place = manifest['local']
    houses = set(occurrence.houses_of(place))
    if area := place.get('area'):
        x0, z0, x1, z1 = area
        houses.update(row['id'] for row in doc.data['buildings']
                      if row.get('classification') == 'playable'
                      and x0 <= row['position'][0] <= x1 and z0 <= row['position'][2] <= z1)
    prefixes = tuple(f'{house}/' for house in houses)
    data = studio.contents(doc.data)
    own = {section: {key: value for key, value in items.items() if key in houses or key.startswith(prefixes)}
           for section, items in data.items() if isinstance(items, dict)}
    graphs = {binding['graph']: data['graphs'].get(binding['graph']) for binding in own.get('bindings', {}).values()}
    return editing.digest([
        area, [row for row in doc.data['buildings'] if row['id'] in houses],
        [entity.describe() for house in sorted(houses) for entity in doc.buildings[house].entities.values()],
        own, graphs])


def compose(doc=None):
    """(campanha, avisos): as ocorrências do projeto que podem ser jogadas no mundo como está no disco."""
    import incident  # Ele importa o empacotador, que importa este módulo.

    doc = document() if doc is None else doc
    rows, warnings = [], []
    for file in sorted(project.OCCURRENCES.glob('*.json')):
        try:
            manifest = occurrence.load_file(file, expected_id=file.stem)
            occurrence.check_place(manifest, doc, f'occurrence/{file.stem}')
            if missing := occurrence_rules.notice(manifest, doc):
                raise ValueError(missing)
            incident.require_species(manifest)
        except (OSError, ValueError) as error:
            warnings.append(f'Ocorrência {file.stem} fora da campanha: {error}')
            continue
        manifest['local']['revisao'] = revision(doc, manifest)
        rows.append(manifest)
    data = dict(formato=FORMAT, mundo=occurrence._relative_to_scene(project.WORLD), ocorrencias=rows)
    if regions := studio.contents(doc.data).get('spatial', {}).get('regions'):
        data['regioes'] = regions  # Nome → [x0, z0, x1, z1]; o mapa dos contratos os desenha.
    return data, warnings


def write(doc=None):
    """Grava campanha.json ao lado do pacote principal, só quando muda, e devolve os avisos."""
    data, warnings = compose(doc)
    text = json.dumps(data, ensure_ascii=False, indent=2, allow_nan=False) + '\n'
    target = path()
    if not target.is_file() or target.read_text(encoding='utf-8') != text:
        target.parent.mkdir(parents=True, exist_ok=True)
        editing._replace(target, text)
    return warnings
