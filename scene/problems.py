"""Avisos da cena que não impedem salvar: peças longe do terreno, enterradas ou acima do telhado."""
from math import hypot

import guide
from structure import bounds


_MARGIN = 6.  # Calçada, rua e beirada do terreno, sem dono mas à vista de quem joga.
_ROOF = 3.  # Do alto das lajes até a cumeeira, com folga para antena.
_BURIED = .1  # A origem de alguns modelos fica um pouco abaixo da base.
_NOT_BUILDING = ('building', 'boundary', 'gate', 'post')


def _metres(value):
    return f'{value:.1f}'.replace('.', ',') + ' m'


def _limits(plan):
    """Terreno da casa em planta, base e alto da construção; tudo em metros locais."""
    lot, building = [], []
    for entity in plan.building.entities.values():
        spans = [bounds(box) for box in entity.boxes]
        lot.extend(spans)
        if entity.kind not in _NOT_BUILDING and not entity.id.partition('/')[2].startswith('grounds/'):
            building.extend(spans)
    if not lot:
        lot = [bounds(box) for box in plan.boxes]
    x, _, z = zip(*lot)
    _, y, _ = zip(*(building or lot))
    rect = min(lo for lo, _ in x), min(lo for lo, _ in z), max(hi for _, hi in x), max(hi for _, hi in z)
    return rect, min(lo for lo, _ in y), max(hi for _, hi in y)


def _distance(rect, x, z):
    left, front, right, back = rect
    return hypot(max(left-x, 0, x-right), max(front-z, 0, z-back))


def scene(plan, items, root, district=None):
    """Peças, luzes, sons, moradores e objetos de `root` em lugar que o jogador não alcança.

    `district` é a folha do bairro (`neighborhood.sheet`): os outros lotes também contam como terreno.
    """
    rect, floor, top = _limits(plan)
    rects = [rect]
    if district:
        x, _, z = plan.building.entities[root].components['position']
        rects += [(a-x, b-z, c-x, d-z) for a, b, c, d in (lot['rect'] for lot in district['lots'])]
    result = []
    for name, item in items.items():
        if not name.startswith(root+'/') or item['kind'] in ('door', 'switch', 'regra'):
            continue
        x, y, z = item['position']
        away = min(_distance(r, x, z) for r in rects)
        if away > _MARGIN:
            text = f'Está a {_metres(away)} do terreno. Traga para dentro ou apague.'
        elif y < floor-_BURIED:
            text = f'Está {_metres(floor-y)} abaixo do piso. Suba a posição Y.'
        elif y > top+_ROOF:
            text = f'Está {_metres(y-top)} acima da casa. Baixe a posição Y.'
        else:
            continue
        text, fix = guide.split(text)
        result.append(dict(level='notice', target=name, text=text, fix=fix))
    return result
