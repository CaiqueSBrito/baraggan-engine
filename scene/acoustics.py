"""Materiais do som: o que cada superfície, corpo e objeto da casa deixa passar."""
import json
import re
from functools import cache
from pathlib import Path

# A ordem é a de soundMaterials em venn/acoustics.hpp.
MATERIALS = ('alvenaria', 'madeira', 'vidro', 'tecido', 'metal')
NAMES = ', '.join(MATERIALS)

_LAYERS = {
    'vidro': ('vidro', 'bath_glass'),
    'tecido': ('linho', 'linen', 'microdetalhe de tecido'),
    'metal': ('grounds_iron', 'brass'),
    'madeira': ('microdetalhe de madeira', 'interior_cabinet', 'interior_worktop', 'skirting', 'frame_recess',
                'frame_walnut', 'frame_fillet', 'parquet', 'bead', 'engraving', 'wainscot_petrol',
                'wainscot_frame'),
}
_BY_LAYER = {name: material for material, names in _LAYERS.items() for name in names}
_MODELS = {
    'tecido': ('armchair', 'sofa', 'bed', 'junior', 'single', 'kilim'),
    'metal': ('metal', 'lavadora', 'rack', 'amplificador'),
    'alvenaria': ('sanitary', 'tanque', 'vasilha', 'ceramica'),
}
_BY_WORD = {word: material for material, words in _MODELS.items() for word in words}


DEFAULT_CLIP = 'fridge_hum'


@cache
def clips():
    """Efeitos contínuos do pacote de áudio, os únicos que servem de som do ambiente, e seus rótulos."""
    effects = json.loads(Path(__file__).with_name('sounds.json').read_text(encoding='utf-8'))['effects']
    return {effect['name']: effect.get('label', effect['name']) for effect in effects if effect['loop']}


def layer(label):
    """Material de uma superfície pelo rótulo da camada no atlas."""
    return _BY_LAYER.get(label.removeprefix('procedural: '), 'alvenaria')


def model(resource):
    """Material de um modelo pelo nome do arquivo ou do recurso importado."""
    for word in re.split(r'[^a-z0-9]+', Path(resource).stem.lower()):
        if word in _BY_WORD:
            return _BY_WORD[word]
    return 'madeira'


def body(material):
    """Código de um corpo sem camada no atlas; os demais guardam o índice da própria camada."""
    return -1 - MATERIALS.index(material)


def pane(center, horizontal, vertical):
    """Vidro como corpo fino: centro, meias dimensões, eixo, base e topo."""
    x, y, z = map(float, center)
    dx, _, dz = map(float, horizontal)
    half = (dx*dx + dz*dz) ** .5
    height = abs(float(vertical[1]))
    return [x, z, half, .004, dx/half, dz/half, y-height, y+height]


def resolve(d, index, root):
    """Materiais do pacote com os ajustes feitos nas superfícies e nos objetos."""
    sound = index['sound']
    finish = d.get('finishes', {}).get(root, {}).get('materials', {})
    layers = [MATERIALS.index(finish.get(label, {}).get('sound') or layer(label)) for label in index['layers']]
    bodies = [layers[code] if code >= 0 else -1 - code for code in sound['bodies']]
    chosen = d.get('acoustics', {})
    if chosen:
        for obj in index['objects']:
            # No bairro o índice guarda o ID completo; na casa isolada, só a parte local.
            material = chosen.get(obj['path'], chosen.get(f'{root}/{obj["path"]}'))
            if material:
                first = obj['body']
                bodies[first:first+obj['bodies']] = [MATERIALS.index(material)] * obj['bodies']
    return dict(layers=layers, bodies=bodies, floors=[layers[code] for code in sound['floors']], panes=sound['panes'])


def slips(d, index, root):
    """Escorregamento de cada cômodo, o da camada do piso no pacote; zero sem ajuste."""
    finish = d.get('finishes', {}).get(root, {}).get('materials', {})
    return [float(finish.get(index['layers'][code], {}).get('slip', 0)) for code in index['sound']['floors']]


def instance(d, name):
    """Material de um modelo acrescentado no editor."""
    return MATERIALS.index(d.get('acoustics', {}).get(name) or model(d['instances'][name]['resource']))
