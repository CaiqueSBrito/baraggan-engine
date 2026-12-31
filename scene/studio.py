"""Autoria da biblioteca e dos circuitos, na própria planta ou bairro."""
from copy import deepcopy
from itertools import count
import json
from math import cos, isfinite, pi, radians, sin
from pathlib import Path
import re
import unicodedata

import acoustics
import blueprint
import cast
import editing
import life
import library_blueprints
import player_actions
import project
import species_schema
import unity_finishes
from structure import Invalid, bounds, key, number, vector


SECTIONS = ('imports', 'instances', 'prefabs', 'graphs', 'bindings')
DEVICE_KINDS = ('tv', 'amplificador', 'gravador')

# Rótulos fixos das camadas 0 a 5 do atlas de casa.
_RESERVED_LAYERS = {'vidro', 'linho', 'atlas de evidências',
                    'microdetalhe de madeira', 'microdetalhe de cal', 'microdetalhe de tecido'}
_MATERIAL_FIELDS = {'color': (0, 1), 'texture': None, 'relief': (0, 2),
                    'roughness': (0, 1), 'metallic': (0, 1), 'scale': (.1, 10), 'sound': None, 'slip': (0, 1)}
_DECAL_FIELDS = {'position': (-1000, 1000), 'normal': (-1, 1), 'radius': (.02, 3),
                 'color': (0, 1), 'opacity': (0, 1), 'slip': (0, 1)}
# Campos opcionais de qualquer luz. `color` é RGB linear, `range` vai em metros,
# `radius` é a meia aresta da luminária, que não faz sombra em si, e `angle` é a
# abertura total do cone em graus; sem ele a luz sai em todas as direções.
# `bounce` multiplica só o que a luz rebate nas superfícies.
_LAMP_FIELDS = {'color': (0, 1), 'range': (.5, 12), 'radius': (.05, 1),
                'direction': (-1, 1), 'angle': (5, 170), 'bounce': (0, 4)}
_LIGHT_FIELDS = {'position': (-1000, 1000), 'power': (0, 1000)} | _LAMP_FIELDS
# `range` é a distância em metros, pelo caminho que o som percorre. `pause`, opcional, é o silêncio médio
# em segundos entre duas vezes; sem ele o som é contínuo.
_SOUND_FIELDS = {'position': (-1000, 1000), 'volume': (0, 1), 'range': (.5, 32), 'pause': (0, 120)}
# `wetness` multiplica a água da chuva e `damp` é o mínimo que fica no chão com tempo seco. `haze` vai de zero a
# um e começa a `haze_start` metros; `haze_color` e `dusk`, o céu ao entardecer, mudam o matiz e não o brilho.
# `hour` (h) escolhe o período e a direção do sol, e `precipitation`, a chuva com que a cena abre; sem eles
# valem os da partida. `sun` e `sky` são independentes.
_EXTERIOR_FIELDS = {'sky': (0, 2), 'sun': (0, 2), 'wetness': (0, 2), 'damp': (0, 1), 'contrast': (0, 1), 'bloom': (0, 1),
                    'haze': (0, 1), 'haze_start': (0, 200), 'haze_color': (0, 1), 'dusk': (0, 1),
                    'hour': (0, 24), 'precipitation': None}
PRECIPITATION = ('dry', 'rain', 'storm')  # Na ordem dos climas de app/main.cpp.
NOON = 60  # Elevação solar máxima, em graus, da curva fixa do dia: nasce às 6 h e se põe às 18 h.
# `facade` é até onde aparece o detalhe das fachadas de cenário, em metros; `detail` é o
# desvio aceito na silhueta dos modelos simplificados, em pixels.
_DISTANCE_FIELDS = {'facade': (8, 500), 'detail': (.25, 8)}
# Bairro inteiro: visão em metros, multiplicador das distâncias de detalhe, memória de vídeo em MiB e
# multiplicador da reverberação ao ar livre.
# Campo: (padrão, mínimo, máximo).
EXTERIOR_RANGE = {'view': (260., 60, 400), 'detail': (1., .25, 4), 'budget': (192, 64, 1024), 'echo': (1., 0, 2), 'small': (0., 0, 180)}
# Ar, som e lente de um cômodo, por `<casa>/<id do cômodo>`: `fog` multiplica a névoa, `low` é quanto dela
# fica junto ao piso, `reverb` multiplica a reverberação, `blur`, o desfoque do fundo em conversa e foto, e
# `window` multiplica a luz que as janelas jogam no ar.
# Campo: (padrão, mínimo, máximo).
AMBIENT_RANGE = {'fog': (1., 0, 4), 'low': (0., 0, 1), 'reverb': (1., 0, 2), 'blur': (1., 0, 2), 'window': (1., 0, 4)}
# Personagens jogáveis, como em playable.hpp: campo: (padrão, mínimo, máximo). O padrão não ocupa o arquivo.
PLAYER_RANGE = {'eye': (1.78, 1.2, 2.1), 'stoop': (.7, .3, 1), 'walk': (1.55, .6, 3), 'run': (3.75, 1.5, 7),
                'sneak': (.82, .3, 2), 'sway': (1, 0, 1)}
# O que `studio.treatments` muda num procedimento de socorro, o tempo de cada etapa e o estoque ao começar.
TREATMENT_FIELDS = ('nome', 'guia', 'etapas', 'segundos', 'estoque')
TREATMENT_SECONDS = (.1, 600.)
TREATMENT_STOCK = (0, 99)
PLAYER_FIELDS = ('name', 'model', 'view', *PLAYER_RANGE, 'carries', 'starts', 'plays')
# Equipamento com quantidade: só esses podem começar na mão.
COUNTED_GEAR = ('camera', 'sensor', 'gravador', 'microfone', 'uv', 'termica', 'kit_amostras')
PLAYER_ID = re.compile(r'[a-z0-9][a-z0-9-]{0,31}')
# Itens do jogo, em `studio.items`: id, campos e quantos cabem na mão, no limite de ITEM_LIMIT.
ITEM_ID = re.compile(r'[a-z0-9][a-z0-9_-]{0,31}')
ITEM_FIELDS = ('nome', 'modelo', 'maximo', 'visivel')
ITEM_LIMIT = (1, 999)


def contents(source):
    return blueprint.upgrade(source.get('studio', {section: {} for section in SECTIONS}))


def revision(doc):
    # Inclui as plantas referenciadas pelo bairro, não só as substituições locais.
    # Guardada no documento: os dados e as construções dele são trocados, nunca alterados no lugar.
    cached = doc.__dict__.get('_revision')
    if cached is None or cached[0] is not doc.data or cached[1] is not doc.buildings:
        cached = doc.data, doc.buildings, editing.digest(
            [doc.data, [e.describe() for b in doc.buildings.values() for e in b.entities.values()]])
        doc._revision = cached
    return cached[2]


def package_revision(doc):
    """Revisão do que o pacote embute: a cena e os movimentos do elenco que ela usa.
    À parte de `revision`, para mudar um movimento não invalidar o histórico da cena."""
    token = revision(doc)
    world = doc.data.get('world')
    if world is not None and world['enabled'] and 'surface' in world:
        # Só o pacote com paleta ativa depende das texturas do solo.
        import terrain_tiles
        token = editing.digest([token, terrain_tiles.signature(world)])
    motion = doc.data.get('studio', {}).get('motion', {})
    used = {f'@{mid}' for mid in ((entry or {}).get('movement') for entry in motion.values()) if mid}
    if not used:
        return token
    return editing.digest([token, {key: value for key, value in cast.bundle_motion(motion).items() if key in used}])


def originals(doc):
    result = {}
    for building in doc.buildings.values():
        for entity in building.entities.values():
            if entity.kind == 'door':
                # Só o lugar, para um blueprint apontar a porta; o resto dela se edita na planta.
                x, y, z = entity.components['opening']['center']
                half = [v/2 for v in entity.components['opening']['size']]
                result[entity.id] = dict(kind='door', position=[x, y-half[1], z], half=half)
                continue
            if entity.kind not in ('switch', 'light', 'asset'):
                continue
            item = dict(entity.components, kind=entity.kind)
            if entity.kind == 'switch':
                box = bounds(entity.boxes[0])
                item['position'] = [(lo+hi)/2 for lo, hi in box]
                item['half'] = [(hi-lo)/2 for lo, hi in box]
            result[entity.id] = item
    return result


def rooms(doc):
    """Cômodos das casas jogáveis, pela chave que têm em `ambients`: (casa, nome exibido)."""
    return {f'{root}/{room.id.rpartition("/")[2]}': (root, room.components['name'])
            for root, building in doc.buildings.items()
            for room in building.entities.values() if room.kind == 'room'}


def trim_ambients(d):
    """O padrão não ocupa o arquivo: saem os campos iguais a ele e os cômodos sem nada próprio."""
    table = d.get('ambients')
    if not isinstance(table, dict):
        return
    for name, item in list(table.items()):
        if isinstance(item, dict):
            table[name] = {k: v for k, v in item.items() if k not in AMBIENT_RANGE or v != AMBIENT_RANGE[k][0]}
            if not table[name]:
                del table[name]
    if not table:
        del d['ambients']


def trim_treatments(d):
    """O de fábrica não ocupa o arquivo: saem os campos iguais a ele e, sem mudança, o procedimento e a seção."""
    table = d.get('treatments')
    if not isinstance(table, dict):
        return
    factory = blueprint.treatments()
    for name, item in list(table.items()):
        if name in factory and isinstance(item, dict):
            table[name] = {k: v for k, v in item.items() if v != factory[name].get(k)}
            if not table[name]:
                del table[name]
    if not table:
        del d['treatments']


def trim_origins(d):
    """Tira das origens os grafos que o autor apagou; a seção some se ficar vazia."""
    origins = d.get('origins')
    if not isinstance(origins, dict):
        return
    graphs = d.get('graphs', {})
    for name in [name for name in origins if name not in graphs]:
        del origins[name]
    if not origins:
        del d['origins']


def trim_players(d):
    """O padrão não ocupa o arquivo: saem os campos iguais a ele e, sem personagens, a seção inteira."""
    table = d.get('players')
    if not isinstance(table, dict):
        return
    defaults = _player_defaults()
    for name, item in list(table.items()):
        if isinstance(item, dict):
            table[name] = {k: v for k, v in item.items() if k not in defaults or v != defaults[k]}
    if not table:
        del d['players']


def trim_items(d):
    """Sem itens, a seção some: o mapa não tem padrões a aparar nos campos."""
    if 'items' in d and not d['items']:
        del d['items']


def release_room(d, owner):
    """Descarta o ambiente de um cômodo apagado na planta; `owner` é o ID dele, `<casa>/room/<id>`."""
    root, _, local = owner.partition('/room/')
    _remove_entry(d, 'ambients', f'{root}/{local}')


def _model(item, owner, resources):
    if not isinstance(item, dict) or set(item) - {'resource', 'position', 'yaw', 'scale', 'solid', 'light', 'grip'}:
        raise ValueError(f'{owner}: componente de modelo inválido')
    if not isinstance(item.get('resource'), str) or item['resource'] not in resources:
        raise ValueError(f'{owner}: recurso ausente')
    vector(item.get('position'), owner, 'position')
    if (abs(number(item.get('yaw'), owner, 'yaw')) > editing.MAX_YAW or
            not editing.MIN_SCALE <= number(item.get('scale'), owner, 'scale') <= editing.MAX_SCALE or
            type(item.get('solid')) is not bool):
        raise ValueError(f'{owner}: confira a transformação e a colisão')
    if 'grip' in item:
        vector(item['grip'], owner, 'grip')
        if any(abs(v) > 3 for v in item['grip']):
            raise ValueError(f'{owner}: grip fora de 3 m da origem do modelo')
    if 'light' in item:
        light = item['light']
        if not isinstance(light, dict) or not {'offset', 'power'} <= set(light):
            raise ValueError(f'{owner}: componente de luz inválido')
        vector(light['offset'], owner, 'offset')
        _finish_controls({k: v for k, v in light.items() if k != 'offset'}, owner, 'light',
                         {k: v for k, v in _LIGHT_FIELDS.items() if k != 'position'})


def _turn(v, yaw):
    x, y, z = v
    a = radians(yaw)
    return [x*cos(a)+z*sin(a), y, z*cos(a)-x*sin(a)]


def _offset(item, offset):
    return [v + item['scale'] * d for v, d in zip(item['position'], _turn(offset, item['yaw']))]


def _optional(light):
    return {k: deepcopy(light[k]) for k in _LAMP_FIELDS if k in light}


def _add(result, name, item):
    result[name] = dict(item, kind='asset')
    if 'light' in item:
        light = item['light']
        placed = _optional(light)
        if 'direction' in placed:
            placed['direction'] = _turn(placed['direction'], item['yaw'])
        result[name+'/light'] = dict(kind='light', position=_offset(item, light['offset']),
                                     power=light['power'], **placed)


def _override(d, name):
    return d.get('finishes', {}).get(name.partition('/')[0], {}).get('lights', {}).get(name, {})


def _component(d, owner, name, light):
    """Luz montada em `owner` como componente local, com os ajustes feitos no editor."""
    changed = _override(d, name)
    result = dict(offset=list(light['offset']), power=changed.get('power', light['power']))
    if 'position' in changed:
        gap = [a-b for a, b in zip(changed['position'], owner['position'])]
        result['offset'] = [v/owner['scale'] for v in _turn(gap, -owner['yaw'])]
    result |= _optional(light) | _optional(changed)
    if 'direction' in changed:
        result['direction'] = _turn(changed['direction'], -owner['yaw'])
    return result


def _finite_number(value, owner, field):
    if type(value) not in (int, float) or not isfinite(value):
        raise ValueError(f'{owner}: {field} inválido (esperado número finito)')
    return value


def _is_valid_text(value, *, allow_empty=False):
    if not isinstance(value, str) or '\x00' in value:
        return False
    return allow_empty or bool(value.strip())


def _validate_line(prefix, line):
    if not isinstance(line, dict):
        raise ValueError(f'{prefix}: fala inválida')
    if not _is_valid_text(line.get('text')):
        raise ValueError(f'{prefix}: fala sem texto')
    if 'title' in line and line['title'] is not None and not _is_valid_text(line['title'], allow_empty=True):
        raise ValueError(f'{prefix}: título de fala inválido')
    if 'id' in line and not _is_valid_text(line['id']):
        raise ValueError(f'{prefix}: identificador de fala inválido')
    if 'grants' in line and not _is_valid_text(line['grants']):
        raise ValueError(f'{prefix}: campo grants de fala inválido')
    if 'when' in line and not isinstance(line['when'], dict):
        raise ValueError(f'{prefix}: campo when de fala inválido')
    if 'legacy_order' in line:
        order = line['legacy_order']
        if type(order) is not int or order < 0:
            raise ValueError(f'{prefix}: campo legacy_order de fala inválido')


def _validate_interviews(npc_id, name, lines):
    interviews = [line for line in lines if 'entrevista' in line.get('when', {})]
    if not interviews:
        return

    from intelligence_validation import native_id

    by_id = {}
    for line in lines:
        if 'id' in line:
            by_id.setdefault(line['id'], []).append(line)

    def invalid(field, cause, fix):
        raise Invalid(npc_id, field, cause, fix)

    def account_size(field, title, provenance, text):
        try:
            size = len(f'{name} · {title}\nProcedência declarada: {provenance}\n{text}'.encode('utf-8'))
        except UnicodeEncodeError:
            invalid(field, 'texto não é UTF-8', 'Use texto UTF-8 válido')
        if size > 1000:
            invalid(field, 'registro de entrevista excede 1000 bytes', 'Reduza os textos do registro')

    required = {'fala', 'modo', 'procedencia'}
    allowed = required | {'perfil', 'disposicao', 'prova', 'fonte', 'confianca_min'}
    modes = ('direta', 'relato', 'desconhece', 'omite', 'engano')
    for line in interviews:
        where = 'when.entrevista'
        policy = line['when']['entrevista']
        if not isinstance(policy, dict) or set(policy) != {'fato', 'variantes'}:
            invalid(where, 'política com campos inválidos', 'Use exatamente fato e variantes')
        key(policy['fato'], npc_id, f'{where}.fato')
        if 'id' not in line or len(by_id[line['id']]) != 1:
            invalid(where, 'pergunta sem ID explícito único', 'Informe um ID exclusivo para a pergunta')
        title = line.get('title')
        if not _is_valid_text(title):
            invalid(where, 'pergunta sem título', 'Informe um título não vazio')
        variants = policy['variantes']
        if not isinstance(variants, list) or not variants:
            invalid(where, 'lista de variantes inválida', 'Informe ao menos uma variante')
        account_size(where, title, 'Fonte não declarada', line['text'])
        seen = set()
        for index, variant in enumerate(variants):
            field = f'{where}.variantes[{index}]'
            if not isinstance(variant, dict) or not required <= variant.keys() or not variant.keys() <= allowed:
                invalid(field, 'variante com campos inválidos', 'Informe fala, modo e procedencia e apenas os campos permitidos')
            for part in required | (variant.keys() & {'perfil', 'disposicao', 'prova', 'fonte'}):
                if not _is_valid_text(variant[part]):
                    invalid(f'{field}.{part}', 'texto inválido', 'Informe texto não vazio')
            speech_id = variant['fala']
            if speech_id in seen:
                invalid(f'{field}.fala', 'fala repetida na política', 'Use uma fala diferente por variante')
            seen.add(speech_id)
            matches = by_id.get(speech_id, [])
            if len(matches) != 1 or matches[0].get('title'):
                invalid(f'{field}.fala', 'referência de fala inválida', 'Use o ID único de uma fala sem título deste morador')
            mode = variant['modo']
            if mode not in modes:
                invalid(f'{field}.modo', 'modo desconhecido', f'Use {", ".join(modes)}')
            if 'perfil' in variant:
                key(variant['perfil'], npc_id, f'{field}.perfil')
            if 'disposicao' in variant and variant['disposicao'] not in blueprint.moods():
                invalid(f'{field}.disposicao', 'expressão desconhecida', f'Use {", ".join(blueprint.moods())}')
            if 'fonte' in variant:
                if mode != 'relato':
                    invalid(f'{field}.fonte', 'fonte permitida apenas em relato', 'Remova a fonte ou use relato')
                native_id(variant['fonte'], npc_id, f'{field}.fonte')
            if 'confianca_min' in variant:
                if mode == 'desconhece':
                    invalid(f'{field}.confianca_min', 'limiar incompatível com desconhece', 'Remova o limiar')
                try:
                    confidence = _finite_number(variant['confianca_min'], npc_id, f'{field}.confianca_min')
                except ValueError:
                    invalid(f'{field}.confianca_min', 'número inválido', 'Use um número finito de 0 a 1')
                if not 0 <= confidence <= 1:
                    invalid(f'{field}.confianca_min', 'valor fora do intervalo', 'Use um número de 0 a 1')
            account_size(field, title, variant['procedencia'], matches[0]['text'])


def _validate_objects(doc, objects):
    if not isinstance(objects, dict):
        raise ValueError('Bloco de objetos vazios inválido')
    result = {}
    for obj_id, obj in objects.items():
        if not isinstance(obj_id, str):
            raise ValueError('Identificador de objeto inválido')
        root, sep, local = obj_id.partition('/object/')
        if (not sep or root not in doc.buildings or
                doc.buildings[root].entities[root].components['classification'] != 'playable'):
            raise ValueError(f'{obj_id}: objeto fora de casa jogável')
        if not local or '/' in local or local != local.strip():
            raise ValueError(f'{obj_id}: identificador de objeto inválido')
        if not isinstance(obj, dict):
            raise ValueError(f'{obj_id}: dados do objeto inválidos')
        name = obj.get('name')
        if not _is_valid_text(name):
            raise ValueError(f'{obj_id}: nome de objeto inválido')
        position = obj.get('position')
        if not isinstance(position, (list, tuple)) or len(position) != 3:
            raise ValueError(f'{obj_id}: posição de objeto inválida')
        pos = [float(_finite_number(v, obj_id, 'posição')) for v in position]
        yaw = float(_finite_number(obj.get('yaw', 0.0), obj_id, 'rotação'))
        result[obj_id] = dict(kind='object', name=name, position=pos, yaw=yaw,
                              rotation=[0.0, 0.0, 0.0], scale=1.0)
    return result


def _validate_lights(doc, lights, planted):
    """Luzes criadas no editor, sem modelo que as carregue."""
    result = {}
    for name, light in lights.items():
        root, sep, local = name.partition('/light/')
        if (not sep or root not in doc.buildings or
                doc.buildings[root].entities[root].components['classification'] != 'playable'):
            raise ValueError(f'{name}: luz fora de casa jogável')
        key(local, name)
        if name in planted:
            raise ValueError(f'{name}: ID já usado por uma luz da planta')
        _finish_object(light, name, 'light', ('name', *_LIGHT_FIELDS))
        if not {'name', 'position', 'power'} <= set(light) or not _is_valid_text(light['name']):
            raise ValueError(f'{name}: informe nome, posição e potência da luz')
        _finish_controls({k: v for k, v in light.items() if k != 'name'}, name, 'light', _LIGHT_FIELDS)
        result[name] = dict(light, kind='light')
    return result


def _validate_sounds(doc, sounds):
    """Sons criados no editor, contínuos ou repetidos com intervalo."""
    result, count = {}, {}
    for name, sound in sounds.items():
        root, sep, local = name.partition('/sound/')
        if (not sep or root not in doc.buildings or
                doc.buildings[root].entities[root].components['classification'] != 'playable'):
            raise ValueError(f'{name}: som fora de casa jogável')
        key(local, name)
        _finish_object(sound, name, 'sound', ('name', 'clip', *_SOUND_FIELDS), required=True, optional=('pause',))
        if not _is_valid_text(sound['name']):
            raise ValueError(f'{name}: nome de som inválido')
        if sound['clip'] not in acoustics.clips():
            raise Invalid(name, 'sound.clip', 'som desconhecido', f'Use {", ".join(acoustics.clips())}')
        _finish_controls({k: sound[k] for k in _SOUND_FIELDS if k in sound}, name, 'sound', _SOUND_FIELDS)
        count[root] = count.get(root, 0) + 1
        if count[root] > 32:
            raise ValueError(f'{root}: máximo de 32 sons por residência')
        result[name] = dict(sound, kind='sound')
    return result


def _validate_rules(doc, rules):
    """Regras da cena: um blueprint sem objeto. São entidades sem lugar na casa."""
    result = {}
    for name, rule in rules.items():
        root, sep, local = name.partition('/regra/')
        if (not sep or root not in doc.buildings or
                doc.buildings[root].entities[root].components['classification'] != 'playable'):
            raise ValueError(f'{name}: regra fora de casa jogável')
        key(local, name)
        _finish_object(rule, name, 'rules', ('name', 'auto', 'free'), required=True, optional=('free',))
        if not _is_valid_text(rule['name']):
            raise ValueError(f'{name}: nome de regra inválido')
        if not isinstance(rule['auto'], bool):
            raise ValueError(f'{name}: auto inválido (esperado verdadeiro ou falso)')
        if 'free' in rule and not isinstance(rule['free'], bool):
            raise ValueError(f'{name}: free inválido (esperado verdadeiro ou falso)')
        result[name] = dict(kind='regra', name=rule['name'])
    return result


def _validate_properties(properties, items):
    """Números com nome em qualquer entidade; zero é o mesmo que não ter."""
    for owner, values in properties.items():
        if owner not in items:
            raise ValueError(f'{owner}: propriedade em entidade inexistente')
        _finish_object(values, owner, 'properties')
        for name, value in values.items():
            if not _is_valid_text(name):
                raise ValueError(f'{owner}: propriedade sem nome')
            if type(value) not in (int, float) or not isfinite(value) or not value:
                raise ValueError(f'{owner}: propriedade {name!r} precisa de um número finito e diferente de zero')


def _validate_start(doc, table):
    """Onde a partida começa em cada casa: os pés, no espaço da casa, e a direção do olhar (0 = +Z)."""
    if not isinstance(table, dict):
        raise Invalid('começo', 'start', 'bloco inválido', 'Informe um mapa por casa')
    for house, item in table.items():
        if house not in doc.buildings or doc.buildings[house].entities[house].components['classification'] != 'playable':
            raise Invalid(house, 'start', 'casa jogável não encontrada', 'Use o ID de uma casa jogável')
        _finish_object(item, house, 'start', ('position', 'yaw'), required=True)
        _finite_vec3(item['position'], house, 'start.position')
        _finite_number(item['yaw'], house, 'start.yaw')


def _validate_ambients(doc, table):
    known = rooms(doc)
    for name, item in table.items():
        if name not in known:
            raise Invalid(name, 'ambients', 'cômodo não encontrado em casa jogável',
                          'Use <casa>/<id do cômodo>, com o cômodo na planta')
        _finish_controls(item, name, 'ambients', {field: limits for field, (_, *limits) in AMBIENT_RANGE.items()})


NPC_SPEED = .4, 2.5  # m/s; fora disso a passada do clipe de andar não acompanha os pés.
NPC_PUSH_YAW = -180, 180  # Graus a partir da frente do NPC; 0 empurra para a frente, 180 para trás.
NPC_PUSH_FORCE = 0, 300  # N·s no peito; zero só desaba o NPC.
NPC_GAZES = 'jogador', 'frente'  # Sem escolha, olha quem chega perto.
NPC_FACE = dict(mood_amount=1, skin=2, eyes=2, hair=2, life=2)  # Máximo de cada força do rosto; o mínimo é zero.
NPC_MARK_FIELDS = ('kind', 'part', 'side', 'along', 'radius', 'amount', 'age')  # Os campos de `Mark`, sem a espécie.
NPC_MARK_LIMIT = 8  # Como MaxMarks do corpo: as marcas além disso não aparecem.


def _validate_marks(npc_id, marks):
    """Marcas do corpo de um NPC: até oito, cada uma com exatamente os campos de `Mark`."""
    if not isinstance(marks, list) or len(marks) > NPC_MARK_LIMIT:
        raise Invalid(npc_id, 'npc.marks', 'lista de marcas inválida', f'Use uma lista de até {NPC_MARK_LIMIT} marcas')
    kinds, parts, sides = blueprint.mark_kinds(), blueprint.body_parts(), blueprint.body_sides()
    for index, mark in enumerate(marks):
        where = f'npc.marks[{index}]'
        if not isinstance(mark, dict) or set(mark) != set(NPC_MARK_FIELDS):
            raise Invalid(npc_id, where, 'marca com campos errados', f'Use exatamente {", ".join(NPC_MARK_FIELDS)}')
        if mark['kind'] not in kinds:
            raise Invalid(npc_id, f'{where}.kind', 'tipo de marca desconhecido', f'Use {", ".join(kinds)}')
        if mark['part'] not in parts:
            raise Invalid(npc_id, f'{where}.part', 'parte do corpo desconhecida', f'Use {", ".join(parts)}')
        if mark['side'] not in sides:
            raise Invalid(npc_id, f'{where}.side', 'lado do corpo desconhecido', f'Use {", ".join(sides)}')
        for field in ('along', 'radius', 'amount', 'age'):
            low, high = blueprint.MARK_RANGE[field]
            value = mark[field]
            if type(value) not in (int, float) or not low <= value <= high:
                raise Invalid(npc_id, f'{where}.{field}', 'valor fora do intervalo', f'Use de {low:g} a {high:g}')


def _validate_npcs(doc, npcs):
    if not isinstance(npcs, dict):
        raise ValueError('Bloco de NPCs inválido')
    result = {}
    for npc_id, npc in npcs.items():
        if not isinstance(npc_id, str):
            raise ValueError('Identificador de NPC inválido')
        root, sep, local = npc_id.partition('/npc/')
        if (not sep or root not in doc.buildings or
                doc.buildings[root].entities[root].components['classification'] != 'playable'):
            raise ValueError(f'{npc_id}: NPC fora de casa jogável')
        if not local or '/' in local or local != local.strip():
            raise ValueError(f'{npc_id}: identificador de NPC inválido')
        if not isinstance(npc, dict):
            raise ValueError(f'{npc_id}: dados do NPC inválidos')
        name = npc.get('name')
        if not _is_valid_text(name):
            raise ValueError(f'{npc_id}: nome de NPC inválido')
        position = npc.get('position')
        if not isinstance(position, (list, tuple)) or len(position) != 3:
            raise ValueError(f'{npc_id}: posição de NPC inválida')
        pos = [float(_finite_number(v, npc_id, 'posição')) for v in position]
        yaw = float(_finite_number(npc.get('yaw'), npc_id, 'rotação'))
        height = float(_finite_number(npc.get('height', 1.7), npc_id, 'altura'))
        if height <= 0:
            raise ValueError(f'{npc_id}: altura de NPC inválida')
        radius = float(_finite_number(npc.get('radius', 0.25), npc_id, 'raio'))
        if radius <= 0:
            raise ValueError(f'{npc_id}: raio de NPC inválido')
        if 'voice_actor' in npc:
            voice_actor = npc['voice_actor']
            if type(voice_actor) is not int or not 0 <= voice_actor < 255:  # Um byte no pacote de áudio.
                raise ValueError(f'{npc_id}: índice de voz inválido')
        if 'model' in npc:
            model = npc['model']
            if (not isinstance(model, str) or '\x00' in model or '/' in model or
                    '\n' in model or '\r' in model or model != model.strip()):
                raise ValueError(f'{npc_id}: modelo de NPC inválido')
        if 'pose' in npc and npc['pose'] not in blueprint.poses():
            raise Invalid(npc_id, 'npc.pose', 'pose desconhecida', f'Use {", ".join(blueprint.poses())}')
        if 'speed' in npc:
            speed = npc['speed']
            if type(speed) not in (int, float) or not NPC_SPEED[0] <= speed <= NPC_SPEED[1]:
                raise Invalid(npc_id, 'npc.speed', 'velocidade fora do intervalo',
                              f'Use de {NPC_SPEED[0]} a {NPC_SPEED[1]} m/s')
        if 'push_yaw' in npc:
            push_yaw = npc['push_yaw']
            if type(push_yaw) not in (int, float) or not NPC_PUSH_YAW[0] <= push_yaw <= NPC_PUSH_YAW[1]:
                raise Invalid(npc_id, 'npc.push_yaw', 'giro do golpe fora do intervalo',
                              f'Use de {NPC_PUSH_YAW[0]} a {NPC_PUSH_YAW[1]} graus')
        if 'push_force' in npc:
            push_force = npc['push_force']
            if type(push_force) not in (int, float) or not NPC_PUSH_FORCE[0] <= push_force <= NPC_PUSH_FORCE[1]:
                raise Invalid(npc_id, 'npc.push_force', 'força do golpe fora do intervalo',
                              f'Use de {NPC_PUSH_FORCE[0]} a {NPC_PUSH_FORCE[1]} N·s')
        if 'mood' in npc and npc['mood'] not in blueprint.moods():
            raise Invalid(npc_id, 'npc.mood', 'expressão desconhecida', f'Use {", ".join(blueprint.moods())}')
        if 'gesture' in npc and npc['gesture'] not in blueprint.gestures():
            raise Invalid(npc_id, 'npc.gesture', 'gesto desconhecido', f'Use {", ".join(blueprint.gestures())}')
        if 'gaze' in npc and npc['gaze'] not in NPC_GAZES:
            raise Invalid(npc_id, 'npc.gaze', 'olhar desconhecido', f'Use {", ".join(NPC_GAZES)}')
        for field, high in NPC_FACE.items():
            if field in npc and (type(npc[field]) not in (int, float) or not 0 <= npc[field] <= high):
                raise Invalid(npc_id, f'npc.{field}', 'valor fora do intervalo', f'Use de 0 a {high}')
        if 'marks' in npc:
            _validate_marks(npc_id, npc['marks'])
        categories = npc.get('categories')
        if not isinstance(categories, list):
            raise ValueError(f'{npc_id}: lista de categorias inválida')
        seen_categories = set()
        all_lines = []
        for category in categories:
            if not isinstance(category, dict):
                raise ValueError(f'{npc_id}: categoria inválida')
            cat_name = category.get('name')
            if not _is_valid_text(cat_name):
                raise ValueError(f'{npc_id}: categoria sem nome')
            norm = cat_name.strip()
            if norm in seen_categories:
                raise ValueError(f"{npc_id}: categoria duplicada '{cat_name}'")
            seen_categories.add(norm)
            lines = category.get('lines')
            if not isinstance(lines, list):
                raise ValueError(f'{npc_id}/{cat_name}: lista de falas inválida')
            for line in lines:
                _validate_line(f'{npc_id}/{cat_name}', line)
                all_lines.append(line)
        if 'uncategorized' in npc:
            uncategorized = npc['uncategorized']
            if not isinstance(uncategorized, list):
                raise ValueError(f'{npc_id}: lista de falas sem categoria inválida')
            for line in uncategorized:
                _validate_line(f'{npc_id}/sem categoria', line)
                all_lines.append(line)
        _validate_interviews(npc_id, name, all_lines)
        result[npc_id] = dict(kind='npc', name=name, position=pos, yaw=yaw, height=height, radius=radius)
    return result


def _validate_devices(doc, d, items):
    if 'devices' not in d:
        return
    devices = d['devices']
    if not isinstance(devices, dict):
        raise ValueError('Bloco de aparelhos inválido (esperado um objeto)')
    removed = d.get('removed', {})
    for obj_id, kind in devices.items():
        if not isinstance(obj_id, str) or not obj_id or obj_id != obj_id.strip():
            raise ValueError(f'Identificador de aparelho inválido: {obj_id!r}')
        root, sep, _ = obj_id.partition('/')
        if (not sep or root not in doc.buildings or
                doc.buildings[root].entities[root].components['classification'] != 'playable'):
            raise ValueError(f'Aparelho fora de casa jogável: {obj_id}')
        if obj_id in removed or obj_id not in items:
            raise ValueError(f'Aparelho referencia objeto inexistente ou removido: {obj_id}')
        item = items[obj_id]
        if not isinstance(item, dict) or item.get('kind') not in ('asset', 'object'):
            raise ValueError(f'Objeto não pode ser marcado como aparelho: {obj_id}')
        if not isinstance(kind, str) or kind not in DEVICE_KINDS:
            raise ValueError(f'Tipo de aparelho inválido para {obj_id}: {kind!r} (use tv, amplificador ou gravador)')


def _validate_acoustics(chosen, items):
    for owner, material in chosen.items():
        if items.get(owner, {}).get('kind') != 'asset':
            raise ValueError(f'{owner}: material acústico em objeto inexistente ou sem modelo')
        if material not in acoustics.MATERIALS:
            raise Invalid(owner, 'acoustics', 'material acústico desconhecido', f'Use {acoustics.NAMES}')


def _validate_motion(table, npcs):
    """Perfis de movimento por cima dos do catálogo: de um NPC da cena, de um personagem, de uma espécie ou de todos."""
    if not table:
        return
    # Importado aqui para manter `studio` carregável sem numpy: só a validação de movimento pede a base.
    import motion_base
    catalog = cast.read()
    movements = catalog['movements']
    for owner in table:
        if isinstance(owner, str) and owner.startswith('@'):
            raise Invalid(owner, 'motion', 'dono de movimento não pode começar com "@"',
                          'Use o ID de um NPC desta cena, de um personagem ou de uma espécie.')
    motion_base.validate(table, movements=movements)
    known = {entry.get('id', entry.get('species')) for entry in (*catalog['characters'], *catalog.get('extras', ()))}
    known |= {'*', *catalog['motion'], *(path.stem for path in project.CREATURES.glob('*.json'))}
    for owner in table:
        if owner not in known and owner not in npcs:
            raise Invalid(owner, 'motion', 'perfil de movimento sem dono',
                          'Use o ID de um NPC desta cena, de um personagem ou de uma espécie')
    # O NPC herda do personagem dele: cada perfil pode servir sozinho e os dois juntos não.
    whole = motion_base.overlay(motion_base.catalog(), table)
    motion_base.validate({owner: motion_base.effective(whole, owner, npcs[owner].get('model', ''), movements=movements)
                          for owner in table if owner in npcs}, movements=movements)


def _player_defaults():
    """Valores de `playable.hpp`: o que não sai do arquivo."""
    return dict(view='terceira', carries=list(blueprint.gear()), starts=['kit_amostras'], plays=False,
                **{field: default for field, (default, _, _) in PLAYER_RANGE.items()})


def _player_models():
    """Ids válidos de `model`: o elenco e os corpos jogáveis do pacote."""
    catalog = cast.read()
    bodies = {entry['id'] for entry in catalog['extras'] if entry.get('kind') == 'player'}
    return {entry['id'] for entry in catalog['characters']} | bodies


def _player_body():
    """Id do personagem de sempre, o corpo que o jogador usa sem escolher modelo."""
    return cast.usual()['id']


def _validate_players(table):
    """Personagens jogáveis da cena: cada regra do contrato, com o campo e o conserto."""
    if not table:
        return
    if not isinstance(table, dict):
        raise Invalid('personagens', 'players', 'bloco inválido', 'Informe um mapa de personagens')
    known = _player_models()
    figura = cast.usual()
    body, armed = figura['id'], figura['armed']
    gear = list(blueprint.gear())
    defaults = _player_defaults()
    plays = []
    for ident, item in table.items():
        if not isinstance(ident, str) or not PLAYER_ID.fullmatch(ident):
            raise Invalid(ident, 'players', 'id inválido', 'Use letras minúsculas, números e hífens, até 32 caracteres')
        if ident == body:
            raise Invalid(ident, 'players', 'id reservado ao personagem de sempre', 'Escolha outro id')
        if not isinstance(item, dict):
            raise Invalid(ident, 'players', 'registro inválido', 'Informe um mapa de campos')
        for field in item:
            if field not in PLAYER_FIELDS:
                raise Invalid(ident, f'players.{field}', 'campo desconhecido', 'Remova este campo')
        if not _is_valid_text(item.get('name')):
            raise Invalid(ident, 'players.name', 'nome ausente ou vazio', 'Informe um nome não vazio')
        if 'model' in item and (not isinstance(item['model'], str) or item['model'] not in known):
            raise Invalid(ident, 'players.model', 'modelo desconhecido', f'Use {", ".join(sorted(known))}')
        if 'view' in item and item['view'] not in ('primeira', 'terceira'):
            raise Invalid(ident, 'players.view', 'vista desconhecida', 'Use "primeira" ou "terceira"')
        usual = item.get('model', body) == body and armed
        if usual and item.get('view') == 'primeira' and not figura['view']:
            raise Invalid(ident, 'players.view', 'este corpo só tem vista em terceira pessoa',
                          'Use "terceira" ou escolha outro corpo')
        values = {}
        for field, (default, low, high) in PLAYER_RANGE.items():
            value = item.get(field, default)
            if type(value) not in (int, float) or not low <= value <= high:
                raise Invalid(ident, f'players.{field}', 'valor fora do intervalo', f'Use de {low:g} a {high:g}')
            values[field] = value
        if values['eye'] - values['stoop'] < .5:
            raise Invalid(ident, 'players.stoop', 'olhos a menos de .5 m do piso ao agachar',
                          'Use um agachar menor ou olhos mais altos')
        if values['run'] <= values['walk']:
            raise Invalid(ident, 'players.run', 'corrida não é mais rápida que a caminhada',
                          'Use uma corrida maior que a passada')
        carries = item.get('carries', gear)
        if not isinstance(carries, list) or any(not isinstance(g, str) or g not in gear for g in carries):
            raise Invalid(ident, 'players.carries', 'equipamento desconhecido', f'Use ids de gear.inc: {", ".join(gear)}')
        if len(set(carries)) != len(carries):
            raise Invalid(ident, 'players.carries', 'equipamento repetido', 'Remova a repetição')
        if not usual and 'espingarda' in carries:
            fix = 'Tire "espingarda" de "carries"'
            if armed:
                fix += f' ou use o corpo de {figura["name"]}'
            raise Invalid(ident, 'players.carries', 'o corpo escolhido não tem arma', fix)
        starts = item.get('starts', defaults['starts'])
        if not isinstance(starts, list) or any(g not in COUNTED_GEAR for g in starts):
            raise Invalid(ident, 'players.starts', 'equipamento sem quantidade ou desconhecido',
                          f'Use ids de: {", ".join(COUNTED_GEAR)}')
        if len(set(starts)) != len(starts):
            raise Invalid(ident, 'players.starts', 'equipamento repetido', 'Remova a repetição')
        if any(g not in carries for g in starts):
            raise Invalid(ident, 'players.starts', 'começa na mão com equipamento que não pode carregar',
                          'Tire este id de "starts" ou o inclua em "carries"')
        if 'plays' in item and type(item['plays']) is not bool:
            raise Invalid(ident, 'players.plays', 'valor inválido', 'Use true ou false')
        if item.get('plays'):
            plays.append(ident)
    if len(plays) > 1:
        raise Invalid(plays[1], 'players.plays', f'mais de um escolhido para a cena: {plays[0]} e {plays[1]}',
                      'Deixe "plays" só em um personagem')


def item_models():
    """Aparelhos do elenco que podem ir na mão (a lanterna é equipamento, não item) e a arma do corpo."""
    return {h['id'] for h in cast.read()['held'] if h['id'] != 'lanterna'} | {'espingarda'}


def _validate_items(table):
    """Itens do jogo: cada regra do contrato, com o campo e o conserto."""
    if not table:
        return
    if not isinstance(table, dict):
        raise Invalid('itens', 'items', 'bloco inválido', 'Informe um mapa de itens')
    models = item_models()
    for ident, item in table.items():
        if not isinstance(ident, str) or not ITEM_ID.fullmatch(ident):
            raise Invalid(ident, 'items', 'id inválido',
                          'Use letras minúsculas, números, hífens ou sublinhados, até 32 caracteres')
        if ident in ('lanterna', 'pessoa'):
            raise Invalid(ident, 'items', 'equipamento que não é item', 'Escolha outro id')
        if not isinstance(item, dict):
            raise Invalid(ident, 'items', 'registro inválido', 'Informe um mapa de campos')
        for field in item:
            if field not in ITEM_FIELDS:
                raise Invalid(ident, f'items.{field}', 'campo desconhecido', 'Remova este campo')
        if not _is_valid_text(item.get('nome')):
            raise Invalid(ident, 'items.nome', 'nome ausente ou vazio', 'Informe um nome não vazio')
        model = item.get('modelo', '')
        if not isinstance(model, str) or (model and model not in models):
            raise Invalid(ident, 'items.modelo', 'modelo desconhecido',
                          f'Use "" ou um destes: {", ".join(sorted(models))}')
        if 'maximo' in item and (type(item['maximo']) is not int or not ITEM_LIMIT[0] <= item['maximo'] <= ITEM_LIMIT[1]):
            raise Invalid(ident, 'items.maximo', 'valor fora do intervalo',
                          f'Use um inteiro de {ITEM_LIMIT[0]} a {ITEM_LIMIT[1]}')
        if not isinstance(item.get('visivel', True), bool):
            raise Invalid(ident, 'items.visivel', 'valor inválido', 'Use true ou false')


def _validate_treatments(table):
    """O que a cena muda nos procedimentos de socorro: textos, segundos por etapa e estoque inicial."""
    factory = blueprint.treatments()
    for name, item in table.items():
        if name not in factory:
            raise Invalid(name, 'treatments', 'procedimento desconhecido', f'Use {", ".join(factory)}')
        usual = factory[name]
        _finish_object(item, name, 'treatments', TREATMENT_FIELDS)
        for field in ('nome', 'guia'):
            if field in item and not _is_valid_text(item[field]):
                raise Invalid(name, f'treatments.{field}', 'texto ausente ou vazio', 'Informe um texto não vazio')
        count = len(usual['etapas'])
        for field in ('etapas', 'segundos'):
            if field in item and (not isinstance(item[field], list) or len(item[field]) != count):
                raise Invalid(name, f'treatments.{field}', 'número de etapas diferente do de fábrica',
                              f'Informe uma lista de {count}: {", ".join(usual["etapas"])}')
        if any(not _is_valid_text(text) for text in item.get('etapas', ())):
            raise Invalid(name, 'treatments.etapas', 'texto ausente ou vazio', 'Dê um nome a cada etapa')
        low, high = TREATMENT_SECONDS
        if any(type(value) not in (int, float) or not low <= value <= high for value in item.get('segundos', ())):
            raise Invalid(name, 'treatments.segundos', 'valor fora do intervalo', f'Use de {low:g} a {high:g}')
        if 'estoque' in item:
            if not usual['estoque']:
                raise Invalid(name, 'treatments.estoque', 'este procedimento não gasta material', 'Remova este campo')
            low, high = TREATMENT_STOCK
            if type(item['estoque']) is not int or not low <= item['estoque'] <= high:
                raise Invalid(name, 'treatments.estoque', 'valor fora do intervalo', f'Use um inteiro de {low} a {high}')


def _next_instance_id(root, instances, number=1):
    while (owner := f'{root}/instance/item-{number:03}') in instances:
        number += 1
    return owner, number + 1


def _next_scoped_id(root, container, scope, stem, number=1):
    while (owner := f'{root}/{scope}/{stem}-{number:03}') in container:
        number += 1
    return owner, number


def _remove_entry(d, section, owner):
    if section in d:
        d[section].pop(owner, None)
        if not d[section]:
            del d[section]


def _remove_device(d, owner):
    _remove_entry(d, 'devices', owner)


def _copy_lines(lines):
    copied = []
    for line in lines:
        item = deepcopy(line)
        item.pop('legacy_order', None)
        item.pop('id', None)
        when = item.get('when')
        if isinstance(when, dict) and 'entrevista' in when:
            del when['entrevista']
            if not when:
                del item['when']
        copied.append(item)
    return copied


def _validate_position_yaw(action, owner):
    position = action.get('position', [0.0, 0.0, 0.0])
    if not isinstance(position, (list, tuple)) or len(position) != 3:
        raise ValueError(f'{owner}: posição inválida (esperados 3 números finitos)')
    pos = [float(_finite_number(v, owner, 'posição')) for v in position]
    yaw = float(_finite_number(action.get('yaw', 0.0), owner, 'rotação'))
    return pos, yaw


CREATURE_FIELDS = ('especie', 'posicao', 'direcao')
CREATURE_OPTIONAL = ('ferimentos', 'memoria', 'traumas', 'adaptacoes', 'territorio', 'hospedeiro', 'casa')


def _finite_vec3(value, owner, field):
    if not isinstance(value, (list, tuple)) or len(value) != 3:
        raise ValueError(f'{owner}.{field}: posição inválida (esperados 3 números finitos)')
    return [float(_finite_number(v, owner, field)) for v in value]


def _validate_creatures(doc, table):
    if not isinstance(table, dict):
        raise ValueError('creatures: esperado um objeto com criaturas por ID')
    allowed = set(CREATURE_FIELDS) | set(CREATURE_OPTIONAL)
    for cid, item in table.items():
        if not isinstance(cid, str) or not species_schema.ID_RE.fullmatch(cid):
            raise ValueError(f'creatures.{cid}: identificador inválido')
        if not isinstance(item, dict):
            raise ValueError(f'creatures.{cid}: esperado um objeto')
        extra = sorted(set(item) - allowed)
        if extra:
            raise ValueError(f'creatures.{cid}: campos desconhecidos: {", ".join(extra)}')
        missing = [f for f in CREATURE_FIELDS if f not in item]
        if missing:
            raise ValueError(f'creatures.{cid}: campos obrigatórios ausentes: {", ".join(missing)}')
        spec = item['especie']
        if not isinstance(spec, str) or not species_schema.ID_RE.fullmatch(spec):
            raise ValueError(f'creatures.{cid}.especie: identificador de espécie inválido')
        _finite_vec3(item['posicao'], cid, 'posicao')
        _finite_number(item['direcao'], cid, 'direcao')
        if 'ferimentos' in item:
            wounds = item['ferimentos']
            if not isinstance(wounds, dict):
                raise ValueError(f'creatures.{cid}.ferimentos: esperado um objeto')
            for part, share in wounds.items():
                if not isinstance(part, str) or not species_schema.ID_RE.fullmatch(part):
                    raise ValueError(f'creatures.{cid}.ferimentos.{part}: identificador de parte inválido')
                value = _finite_number(share, cid, f'ferimentos.{part}')
                if not 0 <= value <= 1:
                    raise ValueError(f'creatures.{cid}.ferimentos.{part}: use um valor entre 0 e 1')
        if 'memoria' in item:
            memory = item['memoria']
            if not isinstance(memory, list):
                raise ValueError(f'creatures.{cid}.memoria: esperada uma lista')
            for index, entry in enumerate(memory):
                if not isinstance(entry, dict) or set(entry) != {'sentido', 'posicao'}:
                    raise ValueError(f'creatures.{cid}.memoria[{index}]: campos esperados: sentido, posicao')
                if not isinstance(entry['sentido'], str) or not entry['sentido']:
                    raise ValueError(f'creatures.{cid}.memoria[{index}].sentido: esperado texto não vazio')
                _finite_vec3(entry['posicao'], cid, f'memoria[{index}].posicao')
        if 'traumas' in item:
            traumas = item['traumas']
            if not isinstance(traumas, list):
                raise ValueError(f'creatures.{cid}.traumas: esperada uma lista')
            for index, trauma in enumerate(traumas):
                if not isinstance(trauma, str) or not species_schema.ID_RE.fullmatch(trauma):
                    raise ValueError(f'creatures.{cid}.traumas[{index}]: identificador inválido')
        if 'adaptacoes' in item:
            adaptations = item['adaptacoes']
            if not isinstance(adaptations, list):
                raise ValueError(f'creatures.{cid}.adaptacoes: esperada uma lista')
            for index, entry in enumerate(adaptations):
                if not isinstance(entry, dict) or set(entry) != {'agente', 'fator'}:
                    raise ValueError(f'creatures.{cid}.adaptacoes[{index}]: campos esperados: agente, fator')
                if not isinstance(entry['agente'], str) or not species_schema.ID_RE.fullmatch(entry['agente']):
                    raise ValueError(f'creatures.{cid}.adaptacoes[{index}].agente: identificador inválido')
                _finite_number(entry['fator'], cid, f'adaptacoes[{index}].fator')
        if 'territorio' in item and item['territorio'] is not None:
            territory = item['territorio']
            if not isinstance(territory, dict) or set(territory) != {'centro', 'raio'}:
                raise ValueError(f'creatures.{cid}.territorio: campos esperados: centro, raio')
            _finite_vec3(territory['centro'], cid, 'territorio.centro')
            radius = _finite_number(territory['raio'], cid, 'territorio.raio')
            if radius <= 0:
                raise ValueError(f'creatures.{cid}.territorio.raio: deve ser maior que zero')
        if 'hospedeiro' in item and item['hospedeiro'] is not None:
            host = item['hospedeiro']
            if not isinstance(host, str) or not species_schema.ID_RE.fullmatch(host):
                raise ValueError(f'creatures.{cid}.hospedeiro: identificador inválido')
        if 'casa' in item:
            casa = item['casa']
            if (not isinstance(casa, str) or casa not in doc.buildings or
                    doc.buildings[casa].entities[casa].components['classification'] != 'playable'):
                raise ValueError(f'creatures.{cid}.casa: casa jogável não encontrada: {casa}')


def entities(doc, d):
    if (not isinstance(d, dict) or
            set(d) - {'treatments', 'removed', 'finishes', 'npcs', 'devices', 'objects',
                      'lights', 'sounds', 'acoustics', 'exterior', 'motion', 'ambients', 'players', 'life', 'origins',
                      'rules', 'properties', 'items', 'actions', 'creatures', 'start', 'spatial'} != set(SECTIONS) or
            not all(isinstance(v, dict) for k, v in d.items() if k != 'finishes')):
        raise ValueError('Estrutura de biblioteca inválida')
    if 'spatial' in d:
        import bar_cmd_space  # Local: os comandos espaciais consultam o studio.
        bar_cmd_space.validate(d['spatial'])
    result = originals(doc)
    planted = set(result)
    resources = {e['resource'] for e in result.values() if e['kind'] == 'asset'}
    # A planta continua sendo a fonte dos recursos e dos índices de edição.
    # Só a ocorrência indicada sai do mapa, inclusive no bairro.
    removed = d.get('removed', {})
    for owner, flag in removed.items():
        if flag is not True or result.get(owner, {}).get('kind') != 'asset':
            raise ValueError(f'{owner}: modelo da planta inválido para remoção')
        del result[owner]
    if removed:
        result = {name: item for name, item in result.items() if item.get('mount') not in removed}
    for name, metadata in d['imports'].items():
        key(name, 'imports')
        if (not isinstance(metadata, dict) or not all(isinstance(metadata.get(k), str) and metadata[k]
                for k in ('file', 'source', 'category', 'digest'))):
            raise ValueError(f'{name}: metadados de importação inválidos')
        file = (doc.path.parent / metadata['file']).resolve()
        if not file.is_relative_to(doc.path.parent) or file.suffix != '.glb' or not file.is_file():
            raise ValueError(f'{name}: GLB local ausente ou fora da pasta da cena')
        resources.add(name)
    lights = {}
    for name, item in d['instances'].items():
        root, sep, local = name.partition('/instance/')
        if not sep or root not in doc.buildings or doc.buildings[root].entities[root].components['classification'] != 'playable':
            raise ValueError(f'{name}: instância fora de casa jogável')
        key(local, name)
        _model(item, name, resources)
        _add(result, name, item)
    if 'lights' in d:
        result.update(_validate_lights(doc, d['lights'], planted))
    if 'sounds' in d:
        result.update(_validate_sounds(doc, d['sounds']))
    for name, item in result.items():
        if item['kind'] == 'light':
            root = name.partition('/')[0]
            lights[root] = lights.get(root, 0) + 1
            if lights[root] > 32:
                raise ValueError(f'{root}: máximo de 32 fontes de luz por residência')
    if 'npcs' in d:
        result.update(_validate_npcs(doc, d['npcs']))
    if 'objects' in d:
        result.update(_validate_objects(doc, d['objects']))
    if 'rules' in d:
        result.update(_validate_rules(doc, d['rules']))
    if 'exterior' in d:
        exterior = _finish_object(d['exterior'], 'exterior', 'exterior', (*EXTERIOR_RANGE, 'atmosphere'))
        if 'budget' in exterior:
            mib = exterior['budget']
            _, lo, hi = EXTERIOR_RANGE['budget']
            if type(mib) not in (int, float) or not lo <= mib <= hi or mib != int(mib):
                raise Invalid('exterior', 'exterior.budget', 'orçamento inválido',
                              f'Use um número inteiro de {lo} a {hi} MiB')
        _finish_controls({name: exterior[name] for name in EXTERIOR_RANGE if name in exterior}, 'exterior', 'exterior',
                         {name: limits for name, (_, *limits) in EXTERIOR_RANGE.items()})
        if 'atmosphere' in exterior:
            _finish_controls(exterior['atmosphere'], 'exterior', 'exterior.atmosphere', _EXTERIOR_FIELDS)
    if 'ambients' in d:
        _validate_ambients(doc, d['ambients'])
    return result


def _finish_object(value, owner, field, fields=None, *, required=False, optional=()):
    if not isinstance(value, dict):
        raise Invalid(owner, field, 'objeto inválido', 'Informe um mapa de campos')
    if fields is not None:
        for name in value:
            if name not in fields:
                raise Invalid(owner, f'{field}.{name}', 'campo desconhecido', 'Remova este campo')
        if required:
            for name in fields:
                if name not in value and name not in optional:
                    raise Invalid(owner, f'{field}.{name}', 'campo ausente', 'Informe este campo')
    return value


def _finish_layer(name, owner, field, editable):
    if not isinstance(name, str) or not name.strip() or name != name.strip():
        raise Invalid(owner, field, 'nome de camada inválido', 'Use o nome exato da camada, sem espaços nas pontas')
    if name in _RESERVED_LAYERS or (editable is not None and name not in editable):
        raise Invalid(owner, field, f'camada não editável: {name}', 'Escolha uma camada editável do atlas da casa')


def period_at(hour):
    """0 dia, 1 entardecer, 2 noite; o mesmo corte de periodAt em world/room_geometry.hpp."""
    return 2 if hour < 6 or hour >= 19 else 0 if hour < 17 else 1


def sun_toward(hour):
    """Direção para o sol, como sunToward em world/room_geometry.hpp: nasce em +X, passa alto em -Z e se põe
    em -X. Fica ao menos 3° acima do horizonte, para o dia e o entardecer terem sombra."""
    turn = min(pi, max(0., pi*(hour-6)/12))
    elevation = radians(max(3., NOON*sin(turn)))
    return [cos(elevation)*cos(turn), sin(elevation), -cos(elevation)*sin(turn)]


def _finish_controls(value, owner, field, fields, *, required=False, editable=None, sources=None, optional=()):
    _finish_object(value, owner, field, fields, required=required, optional=optional)
    for name, control in value.items():
        path = f'{field}.{name}'
        if name == 'texture':
            _finish_layer(control, owner, path, sources if sources is not None else editable)
            continue
        if name == 'sound':
            if control not in acoustics.MATERIALS:
                raise Invalid(owner, path, 'material acústico desconhecido', f'Use {acoustics.NAMES}')
            continue
        if name == 'precipitation':
            if control not in PRECIPITATION:
                raise Invalid(owner, path, 'precipitação desconhecida', f'Use {", ".join(PRECIPITATION)}')
            continue
        lo, hi = fields[name]
        fix = f'Use valores de {lo:g} a {hi:g}'
        try:
            values = (vector(control, owner, path) if name in ('color', 'position', 'normal', 'direction', 'haze_color', 'dusk')
                      else (number(control, owner, path),))
        except OverflowError:
            raise Invalid(owner, path, 'medida fora do intervalo', fix) from None
        if any(not lo <= v <= hi for v in values):
            raise Invalid(owner, path, 'medida fora do intervalo', fix)
        if name in ('normal', 'direction') and sum(v*v for v in values) <= 1e-8:
            raise Invalid(owner, path, 'direção nula ou quase nula', 'Informe para onde ela aponta')


def validate_finishes(doc, d, items, *, layers=None, root=None):
    """Valida acabamentos usando o mapa de entidades da cena e, se disponível, o atlas da casa."""
    finishes = _finish_object(d.get('finishes', {}), 'studio', 'finishes')
    if root is not None:
        if root not in finishes:
            return
        finishes = {root: finishes[root]}
    editable = set(unity_finishes.editable_targets(layers)) if layers is not None else None
    sources = set(unity_finishes.texture_sources(layers)) if layers is not None else None
    for owner, item in finishes.items():
        building = doc.buildings.get(owner)
        if building is None or building.entities[owner].components['classification'] != 'playable':
            raise Invalid(owner, 'finishes', 'casa jogável não encontrada', 'Escolha o ID de uma casa jogável')
        _finish_object(item, owner, 'finishes', ('materials', 'decals', 'lights', 'exterior', 'distances'))
        if 'materials' in item:
            materials = _finish_object(item['materials'], owner, 'finishes.materials')
            if len(materials) > 58:
                raise Invalid(owner, 'finishes.materials', 'camadas demais', 'Edite no máximo 58 camadas')
            for name, material in materials.items():
                path = f'finishes.materials.{name}'
                if isinstance(name, str) and name.startswith(unity_finishes.UNITY_PREFIX):
                    raise Invalid(owner, path, f'camada não editável: {name}',
                                  'Use uma camada nativa editável como alvo')
                _finish_layer(name, owner, path, editable)
                _finish_controls(material, owner, path, _MATERIAL_FIELDS, editable=editable, sources=sources)
        if 'decals' in item:
            decals = item['decals']
            if not isinstance(decals, list) or len(decals) > 8:
                raise Invalid(owner, 'finishes.decals', 'lista inválida', 'Informe uma lista de até 8 decalques')
            for i, decal in enumerate(decals):
                _finish_controls(decal, owner, f'finishes.decals[{i}]', _DECAL_FIELDS, required=True, optional=('slip',))
        if 'lights' in item:
            lights = _finish_object(item['lights'], owner, 'finishes.lights')
            for name, light in lights.items():
                path = f'finishes.lights.{name}'
                if (not isinstance(name, str) or not name.startswith(owner+'/') or
                        items.get(name, {}).get('kind') != 'light'):
                    raise Invalid(owner, path, 'luz não encontrada nesta casa', 'Use o ID completo de uma luz desta casa')
                _finish_controls(light, owner, path, _LIGHT_FIELDS)
        if 'exterior' in item:
            _finish_controls(item['exterior'], owner, 'finishes.exterior', _EXTERIOR_FIELDS)
        if 'distances' in item:
            _finish_controls(item['distances'], owner, 'finishes.distances', _DISTANCE_FIELDS)


def validate(doc, d, *, layers=None, check_perception=True):
    items = entities(doc, d)
    _validate_devices(doc, d, items)
    _validate_properties(d.get('properties', {}), items)
    _validate_items(d.get('items', {}))
    _validate_acoustics(d.get('acoustics', {}), items)
    _validate_motion(d.get('motion', {}), d.get('npcs', {}))
    _validate_players(d.get('players', {}))
    _validate_treatments(d.get('treatments', {}))
    player_actions.validate(d.get('actions', {}))
    _validate_creatures(doc, d.get('creatures', {}))
    _validate_start(doc, d.get('start', {}))
    if 'life' in d:
        life.validate(d['life'])
    validate_finishes(doc, d, items, layers=layers)
    blueprint.validate(d, items, check_perception=check_perception)
    library_blueprints.validate(d)
    resources = {e['resource'] for e in originals(doc).values() if e['kind'] == 'asset'} | d['imports'].keys()
    for name, prefab in d['prefabs'].items():
        key(name, 'prefabs')
        if (not isinstance(prefab, dict) or
                not ({'parts', 'bindings'} <= set(prefab) <= {'parts', 'bindings', 'devices', 'acoustics'}) or
                not isinstance(prefab['parts'], dict) or not prefab['parts'] or not isinstance(prefab['bindings'], dict)):
            raise ValueError(f'{name}: prefab vazio ou inválido')
        local = {}
        for part, item in prefab['parts'].items():
            key(part, name)
            _model(item, name, resources)
            _add(local, 'local/'+part, item)
        if 'devices' in prefab:
            pdevs = prefab['devices']
            if not isinstance(pdevs, dict):
                raise ValueError(f'{name}: aparelhos do prefab inválidos')
            for part, kind in pdevs.items():
                if part not in prefab['parts']:
                    raise ValueError(f'{name}: aparelho referencia peça inexistente no prefab: {part}')
                if not isinstance(kind, str) or kind not in DEVICE_KINDS:
                    raise ValueError(f'{name}: tipo de aparelho inválido no prefab para {part}: {kind!r}')
        chosen = _finish_object(prefab.get('acoustics', {}), name, 'acoustics')
        _validate_acoustics({'local/'+part: material for part, material in chosen.items()}, local)
        blueprint.validate(dict(d, bindings=prefab['bindings']), local, check_perception=check_perception)
    return items


def load(path, neighborhood=False, *, check_perception=True):
    doc = editing.Document(path, neighborhood)
    d = contents(doc.data)
    return d, validate(doc, d, check_perception=check_perception), revision(doc)


def affected(old, new):
    def changed(section):
        a, b = old.get(section, {}), new.get(section, {})
        return {k for k in a.keys() | b.keys() if a.get(k) != b.get(k)}
    graphs, models = changed('graphs'), changed('imports')
    targets = changed('bindings') | changed('instances') | changed('removed')
    targets.update(changed('finishes'))
    targets.update(changed('npcs'))
    targets.update(changed('devices'))
    targets.update(changed('objects'))
    targets.update(changed('lights'))
    targets.update(changed('sounds'))
    targets.update(changed('treatments'))
    targets.update(changed('acoustics'))
    targets.update(changed('motion'))
    targets.update(changed('ambients'))
    targets.update(changed('players'))
    targets.update(changed('rules'))
    targets.update(changed('properties'))
    targets.update(changed('items'))
    targets.update(changed('actions'))
    targets.update(changed('creatures'))
    targets.update(changed('start'))
    for section in ('life', 'spatial'):
        if old.get(section) != new.get(section):
            targets.add(section)
    for d in (old, new):
        targets.update(k for k, v in d['bindings'].items() if v['graph'] in graphs)
        targets.update(k for k, v in d['instances'].items() if v['resource'] in models)
    return sorted(targets)


def preview(path, neighborhood, d, revision):
    d = deepcopy(d)
    trim_treatments(d)
    trim_ambients(d)
    trim_players(d)
    trim_origins(d)
    trim_items(d)
    doc = editing.Document(path, neighborhood)
    life.trim(d, [row['id'] for row in doc.data.get('buildings', []) if row.get('classification') == 'street'])
    return doc.preview([], studio=d, token=revision)


def apply(path, neighborhood, proposal):
    return editing.Document(path, neighborhood).publish('apply', proposal)


def history(path, neighborhood, redo):
    return editing.Document(path, neighborhood).publish('redo' if redo else 'undo')


def _remap(binding, names):
    if any(target not in names for target in binding['refs'].values()):
        raise ValueError('Inclua também os modelos com as luzes vinculadas. Um prefab não guarda IDs de outra casa.')
    return binding | {'refs': {k: names[v] for k, v in binding['refs'].items()}}


def _release_lights(doc, d, root, items, lights, owner):
    """Recusa apagar luz usada por outro vínculo e descarta os ajustes das que saem."""
    for trigger, binding in d['bindings'].items():
        if trigger != owner and not lights.isdisjoint(binding['refs'].values()):
            raise ValueError(f'Troque a luz ou remova o vínculo de {trigger} antes de apagar {owner}.')
    if lights:
        validate_finishes(doc, d, items, root=root)
        overrides = d.get('finishes', {}).get(root, {}).get('lights', {})
        for name in lights:
            overrides.pop(name, None)


def _rule_id(root, rules, name):
    """`<casa>/regra/<nome sem acento>`, com número se já existir."""
    plain = unicodedata.normalize('NFKD', name).encode('ascii', 'ignore').decode().lower()
    stem = f'{root}/regra/{re.sub("[^a-z0-9]+", "-", plain).strip("-") or "regra"}'
    return next(owner for number in count(1) if (owner := stem if number == 1 else f'{stem}-{number}') not in rules)


def arrange(doc, d, root, action):
    """Aplica uma operação ao rascunho `d` e devolve os IDs criados; as propriedades seguem a entidade."""
    created = _arrange(doc, d, root, action)
    op, owner, properties = action['op'], action.get('id'), d.get('properties')
    if not properties:
        return created
    if op == 'remove':
        # Um modelo leva junto a luz dele.
        items = entities(doc, d)
        for name in [name for name in properties if name not in items]:
            _remove_entry(d, 'properties', name)
    elif op == 'duplicate' and owner in properties:
        properties[created[0]] = dict(properties[owner])
    elif op == 'category' and created and owner in properties:
        properties[created[0]] = properties.pop(owner)
    return created


def _arrange(doc, d, root, action):
    op = action['op']
    if op == 'create_rule':
        rules = d.get('rules', {})
        name = action.get('name')
        if name is None:
            name = f"Regra {next(n for n in count(1) if f'{root}/regra/regra-{n}' not in rules)}"
        if not _is_valid_text(name):
            raise ValueError(f'{root}/regra: informe o nome da regra')
        owner = _rule_id(root, rules, name)
        d['rules'] = rules | {owner: dict(name=name.strip(), auto=True)}
        return [owner]
    if op == 'rule':
        owner = action.get('id')
        rule = d.get('rules', {}).get(owner)
        if rule is None or not owner.startswith(root + '/'):
            raise ValueError(f'{owner}: escolha uma regra da casa atual')
        if 'name' in action:
            if not _is_valid_text(action['name']):
                raise ValueError(f'{owner}: informe o nome da regra')
            rule['name'] = action['name'].strip()
        for field in ('auto', 'free'):
            if field in action:
                if not isinstance(action[field], bool):
                    raise ValueError(f'{owner}: {field} inválido (esperado verdadeiro ou falso)')
                rule[field] = action[field]
        return []
    if op == 'property':
        owner, name = action.get('id'), action.get('name')
        if not isinstance(owner, str) or not owner.startswith(root + '/') or owner not in entities(doc, d):
            raise ValueError(f'{owner}: escolha uma entidade da casa atual')
        if not _is_valid_text(name):
            raise ValueError(f'{owner}: informe o nome da propriedade')
        value = float(_finite_number(action.get('value'), owner, name))
        values = d.get('properties', {}).get(owner, {}) | {name: value}
        if not value:
            del values[name]
        if values:
            d.setdefault('properties', {})[owner] = values
        else:
            _remove_entry(d, 'properties', owner)
        return []
    if op == 'blueprint':
        owner = action['owner']
        if not isinstance(owner, str) or not owner.startswith(root + '/'):
            raise ValueError(f'{owner}: escolha um objeto da casa atual')
        library_blueprints.insert(d, entities(doc, d), action['library'], owner, action.get('refs', {}), action.get('values', {}))
        return []
    if op == 'blueprint_set':
        created = []
        items = entities(doc, d)
        found = library_blueprints.missing(d, root, action['library'])
        chosen = next(entry for entry in library_blueprints.sets() if entry['id'] == action['library'])
        library_blueprints.fill(d, chosen['dados'])
        for ident, title in found:
            owner, = _arrange(doc, d, root, dict(op='create_rule', name=title))
            library_blueprints.insert(d, items | {owner: dict(kind='regra')}, ident, owner, {}, chosen['valores'].get(ident, {}))
            created.append(owner)
        return created
    if op == 'create_light':
        lights = d.setdefault('lights', {})
        new_id, number = _next_scoped_id(root, lights.keys() | originals(doc).keys(), 'light', 'luz')
        pos, _ = _validate_position_yaw(action, new_id)
        lights[new_id] = dict(name=f'Luz {number}', position=pos, power=1.0)
        return [new_id]
    if op == 'create_sound':
        sounds = d.setdefault('sounds', {})
        new_id, number = _next_scoped_id(root, sounds, 'sound', 'som')
        pos, _ = _validate_position_yaw(action, new_id)
        clip = action.get('clip', acoustics.DEFAULT_CLIP)
        sounds[new_id] = dict(name=f'Som {number}', clip=clip, position=pos, volume=.3, range=8.0)
        if clip in acoustics.occasional():
            sounds[new_id]['pause'] = 20.0
        return [new_id]
    if op == 'create_object':
        pos, yaw = _validate_position_yaw(action, f'{root}/object')
        objects = d.setdefault('objects', {})
        new_id, number = _next_scoped_id(root, objects, 'object', 'objeto')
        name = action.get('name')
        if not _is_valid_text(name):
            name = f'Objeto {number}'
        objects[new_id] = dict(name=name.strip(), position=pos, yaw=yaw)
        return [new_id]
    if op == 'category':
        owner = action.get('id')
        target = action.get('category', '')
        if not isinstance(owner, str) or not owner.startswith(root + '/'):
            raise ValueError(f'Objeto inválido para troca de categoria: {owner}')
        if not isinstance(target, str) or target not in ('', 'npc', *DEVICE_KINDS):
            raise ValueError(f'Categoria inválida para {owner}: {target!r}')
        objects = d.get('objects') if isinstance(d.get('objects'), dict) else None
        npcs = d.get('npcs') if isinstance(d.get('npcs'), dict) else None
        if objects is not None and owner in objects:
            if target == '':
                _remove_device(d, owner)
                return []
            if target in DEVICE_KINDS:
                d.setdefault('devices', {})[owner] = target
                return []
            src = objects.pop(owner)
            if not objects:
                d.pop('objects', None)
            _remove_device(d, owner)
            npc_map = d.setdefault('npcs', {})
            new_id, _ = _next_scoped_id(root, npc_map, 'npc', 'npc')
            npc_map[new_id] = dict(
                name=src['name'],
                position=list(src['position']),
                yaw=float(src.get('yaw', 0.0)),
                model='',
                height=1.7,
                radius=0.25,
                categories=[],
            )
            return [new_id]
        if npcs is not None and owner in npcs:
            if target == 'npc':
                return []
            src = npcs.pop(owner)
            if not npcs:
                d.pop('npcs', None)
            _remove_device(d, owner)
            _remove_entry(d, 'motion', owner)
            obj_map = d.setdefault('objects', {})
            new_id, _ = _next_scoped_id(root, obj_map, 'object', 'objeto')
            obj_map[new_id] = dict(
                name=src['name'],
                position=list(src['position']),
                yaw=float(src.get('yaw', 0.0)),
            )
            if target in DEVICE_KINDS:
                d.setdefault('devices', {})[new_id] = target
            return [new_id]
        items = entities(doc, d)
        if items.get(owner, {}).get('kind') != 'asset':
            raise ValueError(f'Objeto inexistente para troca de categoria: {owner}')
        if target == 'npc':
            raise ValueError("Objetos com malha de cenário não podem receber a categoria NPC. Use 'Criar objeto'.")
        if target == '':
            _remove_device(d, owner)
        else:
            d.setdefault('devices', {})[owner] = target
        return []
    if op == 'remove':
        owner = action['id']
        if isinstance(d.get('objects'), dict) and owner in d['objects']:
            if not owner.startswith(root + '/'):
                raise ValueError(f'{owner}: escolha um objeto da casa atual')
            del d['objects'][owner]
            if not d['objects']:
                d.pop('objects', None)
            _remove_device(d, owner)
            return []
        if isinstance(d.get('npcs'), dict) and owner in d['npcs']:
            if not owner.startswith(root + '/'):
                raise ValueError(f'{owner}: escolha um NPC da casa atual')
            del d['npcs'][owner]
            if not d['npcs']:
                d.pop('npcs', None)
            _remove_device(d, owner)
            _remove_entry(d, 'motion', owner)
            return []
        if owner in d.get('sounds', {}):
            if not owner.startswith(root + '/'):
                raise ValueError(f'{owner}: escolha um som da casa atual')
            _remove_entry(d, 'sounds', owner)
            return []
        if owner in d.get('rules', {}):
            if not owner.startswith(root + '/'):
                raise ValueError(f'{owner}: escolha uma regra da casa atual')
            _remove_entry(d, 'rules', owner)
            d['bindings'].pop(owner, None)
            return []
        items = entities(doc, d)
        if owner.startswith(root+'/') and items.get(owner, {}).get('kind') == 'light':
            mount = owner.removesuffix('/light')
            if owner in d.get('lights', {}):
                _release_lights(doc, d, root, items, {owner}, owner)
                del d['lights'][owner]
                if not d['lights']:
                    del d['lights']
            elif mount in d['instances']:
                _release_lights(doc, d, root, items, {owner}, owner)
                del d['instances'][mount]['light']
            else:
                raise ValueError('Esta luz pertence à planta. Para apagá-la, use potência 0.')
            return []
        if not owner.startswith(root+'/') or items.get(owner, {}).get('kind') != 'asset':
            raise ValueError(f'{owner}: escolha um modelo da casa atual')
        instance = owner in d['instances']
        if instance:
            lights = {owner+'/light'} if 'light' in items[owner] else set()
        else:
            lights = {name for name, item in items.items() if item['kind'] == 'light' and item.get('mount') == owner}
        _release_lights(doc, d, root, items, lights, owner)
        d['bindings'].pop(owner, None)
        _remove_device(d, owner)
        _remove_entry(d, 'acoustics', owner)
        if instance:
            del d['instances'][owner]
        else:
            d.setdefault('removed', {})[owner] = True
        return []
    if op == 'device':
        owner = action.get('id')
        kind = action.get('kind')
        items = entities(doc, d)
        if (not isinstance(owner, str) or not owner.startswith(root+'/') or
                items.get(owner, {}).get('kind') not in ('asset', 'object')):
            raise ValueError(f'Objeto não pode ser marcado como aparelho: {owner}')
        if kind is None or kind == '':
            _remove_device(d, owner)
        else:
            if not isinstance(kind, str) or kind not in DEVICE_KINDS:
                raise ValueError(f'Tipo de aparelho inválido para {owner}: {kind!r} (use tv, amplificador ou gravador)')
            if 'devices' not in d or not isinstance(d['devices'], dict):
                d['devices'] = {}
            d['devices'][owner] = kind
        return []
    if op == 'duplicate':
        owner = action.get('id')
        if not isinstance(owner, str) or not owner:
            raise ValueError('Informe o objeto a duplicar')
        offset = action.get('offset', [0.0, 0.0, 0.0])
        if (not isinstance(offset, (list, tuple)) or len(offset) != 3 or
                not all(type(v) in (int, float) and isfinite(v) for v in offset)):
            raise ValueError('Deslocamento de duplicação inválido (esperados 3 números finitos)')
        dx, dy, dz = (float(offset[0]), float(offset[1]), float(offset[2]))
        if not owner.startswith(root + '/'):
            raise ValueError(f'Objeto inválido para duplicação: {owner}')
        if isinstance(d.get('objects'), dict) and owner in d['objects']:
            src = d['objects'][owner]
            new_id, _ = _next_scoped_id(root, d['objects'], 'object', 'objeto')
            d['objects'][new_id] = dict(
                name=src['name'] + ' (cópia)',
                position=[src['position'][0] + dx, src['position'][1] + dy, src['position'][2] + dz],
                yaw=float(src.get('yaw', 0.0)),
            )
            if isinstance(d.get('devices'), dict) and owner in d['devices']:
                d['devices'][new_id] = d['devices'][owner]
            return [new_id]
        if isinstance(d.get('npcs'), dict) and owner in d['npcs']:
            src = d['npcs'][owner]
            new_id, _ = _next_scoped_id(root, d['npcs'], 'npc', 'npc')
            copied = dict(
                name=src['name'] + ' (cópia)',
                position=[src['position'][0] + dx, src['position'][1] + dy, src['position'][2] + dz],
                yaw=float(src.get('yaw', 0.0)),
                height=float(src.get('height', 1.7)),
                radius=float(src.get('radius', 0.25)),
                categories=[
                    dict(name=cat['name'], lines=_copy_lines(cat.get('lines', [])))
                    for cat in src.get('categories', [])
                ],
            )
            for field in ('model', 'pose', 'speed', 'push_yaw', 'push_force', 'voice_actor', 'mood', 'gesture', 'gaze', 'marks', *NPC_FACE):
                if field in src:
                    copied[field] = deepcopy(src[field])
            if 'uncategorized' in src:
                copied['uncategorized'] = _copy_lines(src['uncategorized'])
            d['npcs'][new_id] = copied
            if owner in d.get('motion', {}):
                d['motion'][new_id] = deepcopy(d['motion'][owner])
            return [new_id]
        if owner in d.get('sounds', {}):
            src = d['sounds'][owner]
            new_id, _ = _next_scoped_id(root, d['sounds'], 'sound', 'som')
            d['sounds'][new_id] = src | dict(name=src['name'] + ' (cópia)',
                                             position=[a+b for a, b in zip(src['position'], (dx, dy, dz))])
            return [new_id]
        items = entities(doc, d)
        if items.get(owner, {}).get('kind') == 'light':
            light = items[owner] | _override(d, owner)
            lights = d.setdefault('lights', {})
            new_id, number = _next_scoped_id(root, lights.keys() | originals(doc).keys(), 'light', 'luz')
            name = light['name'] + ' (cópia)' if owner in lights else f'Luz {number}'
            lights[new_id] = dict(name=name, position=[a+b for a, b in zip(light['position'], (dx, dy, dz))],
                                  power=light['power'], **_optional(light))
            return [new_id]
        if items.get(owner, {}).get('kind') != 'asset':
            raise ValueError(f'Objeto inválido para duplicação: {owner}')
        if owner in d['instances']:
            copy = deepcopy(d['instances'][owner])
            if 'light' in copy:
                copy['light'] = _component(d, copy, owner+'/light', copy['light'])
        else:
            source_item = items[owner]
            copy = dict(
                resource=source_item['resource'],
                position=list(source_item['position']),
                yaw=source_item['yaw'],
                scale=source_item['scale'],
                solid=source_item.get('solid', source_item.get('collider') == 'footprint'),
            )
            if 'grip' in source_item:
                copy['grip'] = list(source_item['grip'])
            for target, light in items.items():
                if light['kind'] == 'light' and light.get('mount') == owner:
                    copy['light'] = _component(d, source_item, target, light)
                    break
        copy['position'] = [copy['position'][0] + dx, copy['position'][1] + dy, copy['position'][2] + dz]
        new_id, _ = _next_instance_id(root, d['instances'])
        d['instances'][new_id] = copy
        if owner in d.get('acoustics', {}):
            d['acoustics'][new_id] = d['acoustics'][owner]
        if isinstance(d.get('devices'), dict) and owner in d['devices']:
            d['devices'][new_id] = d['devices'][owner]
        return [new_id]
    if op in ('import', 'reimport'):
        import library
        name = key(action['name'], 'imports')
        if op == 'import':
            if name in d['imports']:
                raise ValueError('ID ocupado. Escolha outro ou use Reimportar.')
            info = action
        else:
            info = d['imports'][name]
        d['imports'][name] = library.import_model(doc.path, Path(info['source']).expanduser(), info['category'])
        return []
    if op == 'prefab':
        name = key(action['name'], 'prefabs')
        if name in d['prefabs']:
            raise ValueError('Esse prefab já existe')
        selected = action['selection']
        if not selected or any(not k.startswith(root+'/') for k in selected):
            raise ValueError('Escolha objetos de uma mesma casa')
        items = entities(doc, d)
        origin = items[selected[0]]['position']
        parts, names, prefab_devices = {}, {}, {}
        devices = d.get('devices', {}) if isinstance(d.get('devices'), dict) else {}
        for i, owner in enumerate(selected):
            item = items[owner]
            part = str(i+1)
            names[owner] = 'local/'+part
            model = dict(resource=item['resource'], yaw=item['yaw'], scale=item['scale'],
                         solid=item.get('solid', item.get('collider') == 'footprint'),
                         position=[a-b for a, b in zip(item['position'], origin)])
            if 'grip' in item:
                model['grip'] = list(item['grip'])
            if 'light' in item:
                model['light'] = _component(d, item, owner+'/light', item['light'])
                names[owner+'/light'] = names[owner]+'/light'
            for target, light in items.items():
                if light['kind'] == 'light' and light.get('mount') == owner:
                    model['light'] = _component(d, item, target, light)
                    names[target] = names[owner]+'/light'
            parts[part] = model
            if owner in devices:
                prefab_devices[part] = devices[owner]
        bindings = {names[k]: _remap(d['bindings'][k], names) for k in selected if k in d['bindings']}
        entry = dict(parts=parts, bindings=bindings)
        chosen = d.get('acoustics', {})
        if chosen := {str(i+1): chosen[owner] for i, owner in enumerate(selected) if owner in chosen}:
            entry['acoustics'] = chosen
        if prefab_devices:
            entry['devices'] = prefab_devices
        d['prefabs'][name] = entry
        return []
    if op not in ('place', 'instantiate'):
        raise ValueError('Operação de biblioteca desconhecida')
    if op == 'place':
        parts = {'1': dict(resource=action['name'], position=[0, 0, 0], yaw=0, scale=1, solid=True)}
        bindings, prefab_devices, prefab_acoustics = {}, {}, {}
    else:
        prefab = d['prefabs'][action['name']]
        parts, bindings = prefab['parts'], prefab['bindings']
        prefab_devices = prefab.get('devices', {})
        prefab_acoustics = prefab.get('acoustics', {})
    names, created = {}, []
    number = 1
    for part, original in parts.items():
        owner, number = _next_instance_id(root, d['instances'], number)
        item = deepcopy(original)
        item['position'] = [a+b for a, b in zip(item['position'], action['position'])]
        d['instances'][owner] = item
        if part in prefab_devices:
            d.setdefault('devices', {})[owner] = prefab_devices[part]
        if part in prefab_acoustics:
            d.setdefault('acoustics', {})[owner] = prefab_acoustics[part]
        created.append(owner)
        names['local/'+part] = owner
        names['local/'+part+'/light'] = owner+'/light'
    for trigger, binding in bindings.items():
        d['bindings'][names[trigger]] = _remap(binding, names)
    return created
