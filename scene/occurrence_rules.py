"""As regras que toda ocorrência usa: quais faltam, e como entram na casa e no manifesto."""
from copy import deepcopy

import district
import editing
import house
import library_blueprints
import project
import studio

SET = '@ocorrencia'
NO_BREAKER = 'Esta ocorrência não tem quadro de luz.'


def _house(manifest, doc):
    place = manifest['local']
    if 'planta' in place:
        return 'A'
    return place['casa'] or next(iter((*place.get('casas', ()), *district.homes(doc.buildings))), None)


def _ready():
    return next(entry for entry in library_blueprints.sets() if entry['id'] == SET)['prontos']


def _owners(d, root):
    """{pronto: regras da casa que vieram dele}."""
    origins, found = d.get('origins', {}), {}
    for owner, binding in d['bindings'].items():
        if owner in d.get('rules', {}) and owner.startswith(f'{root}/') and binding['graph'] in origins:
            found.setdefault(origins[binding['graph']]['blueprint'], []).append(owner)
    return found


def _waiting(d, root, cited):
    """Os prontos do conjunto que ainda não valem para quem cita só `cited`."""
    owners = _owners(d, root)
    return [ident for ident in _ready()
            if not any(d['rules'][owner]['auto'] or owner in cited for owner in owners.get(ident, ()))]


def complete(manifest, doc):
    """(conteúdo da cena, regras do manifesto, regras criadas) com o que falta. Nada é gravado."""
    d, cited, created = deepcopy(studio.contents(doc.data)), list(manifest.get('regras', ())), []
    root = _house(manifest, doc)
    if root is None:
        return d, cited, created
    if any(ident not in _owners(d, root) for ident in _ready()):
        created = studio.arrange(doc, d, root, dict(op='blueprint_set', library=SET))
    for owner in created:
        # A mesma casa aberta sem a ocorrência continua como o autor a deixou.
        studio.arrange(doc, d, root, dict(op='rule', id=owner, auto=False))
    owners = _owners(d, root)
    if manifest['disjuntor'] is None:
        for owner in owners.get('disjuntor', ()):
            if owner in created:
                d['bindings'][owner].setdefault('values', {})['aviso_longe'] = NO_BREAKER
    cited += [owners[ident][0] for ident in _waiting(d, root, cited)]
    return d, cited, created


def publish(doc, d):
    """Grava a cena com o histórico dela."""
    studio.apply(doc.path, doc.neighborhood, studio.preview(doc.path, doc.neighborhood, d, studio.revision(doc)))


def notice(manifest, doc):
    """O que falta e o comando a rodar; vazio se não falta nada."""
    root = _house(manifest, doc)
    waiting = [] if root is None else _waiting(studio.contents(doc.data), root, manifest.get('regras', ()))
    if not waiting:
        return ''
    names = ', '.join(library_blueprints.load(ident)['titulo'] for ident in waiting)
    return f'Faltam regras nesta ocorrência: {names}. Rode ./engine/run works occurrence upgrade {manifest["id"]} --apply.'


def upgrade(identifier, *, apply=False):
    """Põe na casa e no manifesto as regras que faltam; sem `apply`, só diz quais são."""
    import occurrence  # Ele importa este módulo.
    manifest = occurrence.load(identifier)
    place, path = manifest['local'], occurrence._manifest_path(manifest['id'])
    doc = editing.Document(occurrence._resolve_scene_path(place['planta'] if 'planta' in place else place['bairro']),
                           'bairro' in place)
    d, cited, created = complete(manifest, doc)
    added = [rule for rule in cited if rule not in manifest.get('regras', ())]
    result = dict(id=manifest['id'], cena=str(doc.path), criadas=created, citadas=added, gravado=apply and bool(added))
    if not added:
        return result | dict(proximo='Nada falta nesta ocorrência.')
    if not apply:
        return result | dict(proximo=f'./engine/run works occurrence upgrade {manifest["id"]} --apply')
    if created:
        publish(doc, d)
    raw = house.read_json(path) | dict(regras=cited)
    occurrence.validate(raw, expected_id=manifest['id'])
    occurrence._save_manifest(path, raw)
    single = 'planta' in place or project.world_path() is not None
    prepare = 'project build' if single else f'works occurrence prepare {manifest["id"]}'
    return result | dict(proximo=f'Prepare a cena: ./engine/run {prepare}')
