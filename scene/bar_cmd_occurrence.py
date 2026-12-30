"""Marcadores e manifestos do mundo. A gravação é a mesma do painel Ocorrências."""
from copy import deepcopy

import bar_cmd_space as space
import occurrence
from occurrence_editing import Desk, token, _notices
import project
from structure import Invalid
import studio

COMMANDS = {
    'occurrence list': 'Listar chegadas, áreas e vínculos; filtre por --house ID e/ou --region NOME ou --rect X0,Z0,X1,Z1',
    'occurrence show': 'Consultar o manifesto completo de --id ID e o token para edição',
    'occurrence save': 'Criar com --manifest JSON ou atualizar com --manifest JSON --token TOKEN. '
                       'Para simular, use --preview; confirme com occurrence save --proposal ARQUIVO',
}
_OPTIONS = {
    'occurrence list': {'house', 'region', 'rect'},
    'occurrence show': {'id'},
    'occurrence save': {'manifest', 'token', 'proposal', 'preview'},
}


def execute(doc, name, p):
    if doc.path != project.world_path():
        raise ValueError('use o mundo principal do projeto, sem --plan nem outro --district')
    extra = p.keys() - _OPTIONS[name] - {'revision', 'agent'}
    if extra:
        raise ValueError(f'{name}: opções desconhecidas: {", ".join(sorted(extra))}')
    if name == 'occurrence show':
        manifest = occurrence.load(space._text(p.get('id'), 'id'))
        return dict(manifest=manifest, token=token(manifest))
    desk = Desk(project.BUILD)
    if name == 'occurrence list':
        return _markers(doc, desk, p)
    return _save(doc, desk, p)


def _markers(doc, desk, p):
    bounds = space.rect(doc, p) if 'region' in p or 'rect' in p else None
    house = space._text(p['house'], 'house') if 'house' in p else None
    if house is not None and house not in doc.buildings:
        raise ValueError(f'construção não encontrada: {house}')
    manifests, errors, _ = desk._manifests()
    items = []
    for _, manifest in manifests:
        place = manifest['local']
        try:
            occurrence.check_world(place, f'occurrence/{manifest["id"]}')
            occurrence._check_links(manifest, doc, f'occurrence/{manifest["id"]}')
        except Invalid as error:
            errors.append(dict(id=manifest['id'], message=error.detail['cause'], fix=error.detail['fix']))
            continue
        if house is not None and house != place['casa'] and house not in place.get('casas', ()):
            continue
        opening = manifest['abertura']
        arrival = opening['degrau'] if opening['cabine'] else opening['olho']
        area = place.get('area')
        if bounds is not None:
            x, _, z = arrival
            x0, z0, x1, z1 = area or (x, z, x, z)
            if x1 < bounds[0] or z1 < bounds[1] or x0 > bounds[2] or z0 > bounds[3]:
                continue
        items.append(dict(id=manifest['id'], title=manifest['titulo'], house=place['casa'],
                          houses=place.get('casas', []), area=area, arrival=arrival))
        if 'estacionamento' in opening:
            items[-1]['parking'] = opening['estacionamento']
    return dict(items=items, errors=errors)


def _save(doc, desk, p):
    preview = p.get('preview', False)
    revision = studio.revision(doc)
    if 'proposal' in p:
        proposal = p['proposal']
        if preview or 'manifest' in p or 'token' in p:
            raise ValueError('use --proposal sozinho para confirmar a prévia')
        if not isinstance(proposal, dict) or proposal.keys() != {'source', 'revision', 'manifest', 'token'}:
            raise ValueError('informe a prévia de occurrence save')
        if proposal['source'] != str(doc.path) or proposal['revision'] != revision:
            raise Invalid('occurrence', 'revision', 'mundo diferente ou modificado desde a prévia',
                          'Gere outra prévia.', code='stale_revision')
    else:
        proposal = dict(source=str(doc.path), revision=revision, manifest=p.get('manifest'), token=p.get('token'))
    draft = proposal['manifest']
    if not isinstance(draft, dict):
        raise ValueError('informe um objeto JSON em --manifest')
    # _accept pode completar regras. Na confirmação, elas devem ser criadas pelo painel,
    # não enviadas como referências a regras que ainda não existem no mundo.
    valid, scene = desk._accept(deepcopy(draft) if preview else draft, proposal['token'], preview=preview)
    result = dict(saved=not preview, manifest=valid, token=token(valid), revision=studio.revision(scene.doc),
                  notices=_notices(valid, scene.doc))
    if preview:
        result['proposal'] = proposal
    return result
