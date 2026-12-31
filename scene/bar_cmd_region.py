"""Consulta das famílias publicadas e reconstrução regional."""
import json

COMMANDS = {
    'region dependencies': "Consultar fontes de uma família: ./bar region dependencies --chunk '[X,Z,DOMAIN]' (domínio 0 cenário, 1 terreno, 2 bloco, 3 casa)",
    'region inspect': "Inspecionar família no disco e no jogo: ./bar region inspect --chunk '[X,Z,DOMAIN]' (domínio 0 cenário, 1 terreno, 2 bloco, 3 casa)",
    'region rebuild': "Reconstruir região da grade: ./bar region rebuild --region '[RX,RZ]' (índices relativos à origem da grade, não chaves SEC2)",
}
PROJECT_COMMANDS = frozenset(COMMANDS)


def _key(name, params, field, length):
    if set(params) != {field}:
        raise ValueError(f'{name}: informe somente --{field}')
    value = params[field]
    if isinstance(value, str):
        try:
            value = json.loads(value)
        except ValueError as error:
            raise ValueError(f'{name}: --{field} deve ser uma lista JSON de inteiros') from error
    if (not isinstance(value, list) or len(value) != length or
            any(type(v) is not int or not -(2**31) <= v < 2**31 for v in value) or
            length == 3 and not 0 <= value[2] <= 3):
        raise ValueError(f'{name}: --{field} contém coordenadas ou domínio inválidos')
    return tuple(value)


def execute(doc, name, params):
    if name == 'region rebuild':
        key = _key(name, params, 'region', 2)
        import region_rebuild
        return region_rebuild.rebuild(key)
    key = _key(name, params, 'chunk', 3)
    import region_publication
    published = region_publication.publication()
    disk = dict(publication=published.state, path=str(published.path), cause=published.cause)
    details = published.details(key)
    if details is not None:
        disk['details'] = details
    result = dict(ok=True, chunk=list(key), state='present' if key in published.families else 'absent', disk=disk)
    if name == 'region inspect':
        import live
        try:
            reply = live.request('region-residency', optional=True, chunk=list(key))
            if reply is None:
                result['live'] = dict(connection='disconnected', levels=None)
            else:
                result['live'] = dict(connection='connected', supported=True, levels=reply['levels'])
        except (OSError, RuntimeError, ValueError, KeyError) as error:
            if str(error) == 'Comando local desconhecido':
                result['live'] = dict(connection='connected', supported=False, levels=None)
            else:
                result['live'] = dict(connection='error', error=str(error), levels=None)
    return result
