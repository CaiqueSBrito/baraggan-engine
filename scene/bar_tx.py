"""Lotes de mudanças de autoria aplicados como uma única entrada reversível do histórico."""
from copy import copy

import change
from editing import Document
from structure import Invalid
import studio as library


def _recording_view(doc):
    """Cópia de `doc` que guarda o resultado da transação sem gravar nada."""
    view = copy(doc)
    seen = []

    def transaction(*args, **kwargs):
        result = Document._transaction(view, *args, **kwargs)
        seen.append(result)
        return result

    view._transaction = transaction
    return view, seen


def _guard(doc, p):
    token = library.revision(doc)
    if p.get('revision') not in (None, token):
        raise Invalid('studio', 'revision', 'revisão mudou', 'Consulte novamente antes de gerar outra prévia',
                      code='stale_revision')
    return token


def _step(state, raw):
    """Prévia de uma proposta sobre `state`; devolve o relatório e o próximo estado candidato."""
    view, seen = _recording_view(state)
    report = change._preview(view, raw, None)
    _, data, _ = seen[-1]
    return report, state._candidate(data)


def _expand(state, step, dispatch, agent):
    if not isinstance(step, dict) or 'cmd' not in step:
        return [step], ()
    params = {key: value for key, value in step.items() if key != 'cmd'}
    # Em lote o comando só propõe passos: não publica, não muda a seleção e não captura.
    params['batch'] = True
    params['agent'] = agent
    result = dispatch(state, step['cmd'], params)
    if not isinstance(result, dict) or not isinstance(result.get('steps'), list):
        raise Invalid('scene', 'cmd', 'comando sem propostas', 'Use um comando que devolva steps')
    return result['steps'], result.get('warnings', ())


def _diff(doc, candidate):
    """Alterações entre a cena e o estado final; recusa o lote que não muda nada."""
    import bar_snap
    changes = bar_snap.diff(doc, candidate)
    if not changes:
        # Publicar o mesmo estado deixaria o cursor do histórico ambíguo.
        raise Invalid('scene', 'changes', 'nenhuma alteração', 'O estado final é igual ao atual')
    return changes


def commit_candidate(doc, *, base, state, changes, author=None):
    return doc.publish('apply', author=author, batch=dict(base=base, state=state, changes=changes))


def _finish(doc, p, token, state, result, changes):
    """Devolve a prévia ou publica o estado final com a revisão que passou a valer."""
    if p.get('preview'):
        return result
    report = commit_candidate(doc, base=token, state=state, changes=changes, author=p.get('agent'))
    return result | dict(revision=result['after'], published=report)


def run(doc, steps, p, dispatch, *, recipe=False, expected=None):
    """Confere a sequência inteira em candidatos encadeados; grava só quando `preview` for falso."""
    p = p or {}
    token = _guard(doc, p)
    state = doc
    reports = []
    preview = p.get('preview')
    resolved = [] if preview else None
    warnings = {}
    agent = p.get('agent', 'default')
    for step in steps:
        expanded, notices = _expand(state, step, dispatch, agent)
        if recipe:
            warnings.update(dict.fromkeys(notices))
        for raw in expanded:
            if not isinstance(raw, dict):
                raise Invalid('scene', 'changes', 'operação inválida', 'Use a saída da prévia')
            report, state = _step(state, raw)
            reports.append(report)
            if resolved is not None:
                resolved.append(raw)
            if recipe:
                warnings.update(dict.fromkeys((report.get('world_summary') or {}).get('warnings', ())))
    if not reports:
        raise Invalid('scene', 'changes', 'nenhuma alteração', 'Escolha um modelo e ajuste sua transformação')
    changes = [item for report in reports for item in report['changes']]
    after = library.revision(state)
    if expected is not None and after != expected:
        raise Invalid('scene', 'proposal', 'o resultado não corresponde à prévia', 'Gere a prévia novamente')
    result = dict(revision=token, before=token, after=after, diff=_diff(doc, state),
                  resultados=[dict(ok=True, operations=report['operations'], created=report['created'],
                                   changes=report['changes'], affected=report['affected'],
                                   regenerate=report['regenerate'], world_summary=report.get('world_summary'))
                              for report in reports])
    if warnings:
        result['warnings'] = list(warnings)
    if preview:
        result['proposal'] = dict(bar=1, source=str(doc.path), revision=token, after=after, steps=resolved)
    if recipe and (preview or 'budget' in p):
        if 'budget' in p and not state.neighborhood:
            raise Invalid('scene', 'budget', 'orçamento regional exige um bairro', 'Abra o bairro da receita')
        if state.neighborhood:
            import bar_cmd_perf
            budget = {'budget': p['budget']} if 'budget' in p else {}
            result['budget'] = bar_cmd_perf._region_budget(state, budget)
    return _finish(doc, p, token, state.data, result, changes)


def apply(doc, proposal, p, dispatch):
    """Revalida as operações já resolvidas, sem voltar a consultar a seleção do autor."""
    if (type(proposal.get('bar')) is not int or proposal['bar'] != 1
            or proposal.keys() != {'bar', 'source', 'revision', 'after', 'steps'}
            or proposal['source'] != str(doc.path)
            or not all(isinstance(proposal[key], str) for key in ('revision', 'after'))
            or not isinstance(proposal['steps'], list)
            or any(not isinstance(step, dict) or 'cmd' in step for step in proposal['steps'])):
        raise Invalid('scene', 'proposal', 'prévia BAR inválida ou de outra fonte', 'Gere a prévia da cena aberta')
    if p.get('revision') not in (None, proposal['revision']):
        raise Invalid('scene', 'revision', 'revisão não corresponde à prévia', 'Consulte novamente', code='stale_revision')
    return run(doc, proposal['steps'], dict(p, revision=proposal['revision']), dispatch, expected=proposal['after'])


def restore(doc, data, p):
    """Volta a um estado inteiro guardado, validado por completo antes de virar entrada do histórico."""
    p = p or {}
    token = _guard(doc, p)
    if not isinstance(data, dict):
        raise Invalid('scene', 'snapshot', 'snapshot inválido', 'Use o estado salvo da cena')
    candidate = doc._check(data)
    result = dict(revision=token, before=token, after=library.revision(candidate), diff=_diff(doc, candidate), resultados=[])
    return _finish(doc, p, token, data, result, [])
