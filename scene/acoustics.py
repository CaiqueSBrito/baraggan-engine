"""Materiais do som: o que cada superfície, corpo e objeto da casa deixa passar."""
import json
import re
from functools import cache
from pathlib import Path

import project

# A ordem é a de soundMaterials em src/audio/acoustics.hpp.
MATERIALS = ('alvenaria', 'madeira', 'vidro', 'tecido', 'metal')
NAMES = ', '.join(MATERIALS)

_LAYERS = {
    'vidro': ('vidro', 'bath_glass'),
    'tecido': ('linho', 'linen', 'microdetalhe de tecido'),
    'metal': ('grounds_iron', 'brass'),
    'madeira': ('microdetalhe de madeira', 'interior_cabinet', 'skirting', 'frame_recess',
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


def effects(path=None):
    """Efeitos somados do livre e do projeto, em ordem de nome, com `file` absoluto e `license_text`."""
    path = Path(project.SOUNDS if path is None else path).resolve()
    free = project.FREE_SOUNDS.resolve()
    catalogs = (free,) if path == free else (free, path)
    merged, licenses = {}, {}
    for catalog in catalogs:
        data = json.loads(catalog.read_text(encoding='utf-8'))
        licenses.update(data.get('licenses', {}))
        for effect in data.get('effects', ()):
            merged[effect['name']] = {**effect, 'file': catalog.parent / effect['source']}
    for effect in merged.values():
        if effect['license'] not in licenses:
            raise ValueError(f'{path}: licença "{effect["license"]}" ausente em licenses')
        effect['license_text'] = licenses[effect['license']]
    return [merged[name] for name in sorted(merged)]


def voice_credits(path=None):
    """Linhas `voice_credits` do livre e do projeto, na ordem de leitura; o livre vem antes."""
    path = Path(project.SOUNDS if path is None else path).resolve()
    free = project.FREE_SOUNDS.resolve()
    catalogs = (free,) if path == free else (free, path)
    return [line for catalog in catalogs
            for line in json.loads(catalog.read_text(encoding='utf-8')).get('voice_credits', ())]


@cache
def _clips(path):
    return {effect['name']: effect.get('label', effect['name']) for effect in effects(path)
            if effect['loop'] or 'label' in effect}


def clips(path=None):
    """Efeitos que servem de som do ambiente, os contínuos e os avulsos com rótulo, e seus rótulos."""
    return _clips(Path(project.SOUNDS if path is None else path).resolve())


@cache
def _occasional(path):
    return frozenset(effect['name'] for effect in effects(path) if not effect['loop'] and 'label' in effect)


def occasional(path=None):
    """Sons do ambiente que não emendam: repetem com intervalo."""
    return _occasional(Path(project.SOUNDS if path is None else path).resolve())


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
