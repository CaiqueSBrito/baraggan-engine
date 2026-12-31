"""Ficha de espécie da Umbra: esquema e digest.

O editor e o jogo leem o mesmo arquivo. Aqui só se confere a forma; faixas, referências e bloqueios
ficam em `species_analysis`.
"""
import hashlib
import json
import re

FORMAT = 1
ID_RE = re.compile(r'^[a-z0-9][a-z0-9-]{0,31}$')

CLASSES = ('corporeo', 'metamorfico', 'simbiotico', 'incorporeo',
           'cognitivo', 'ambiental', 'extradimensional', 'inclassificavel')
BODIES = ('corpo', 'manifestacao')
SENSES = ('visao', 'audicao', 'olfato', 'vibracao', 'temperatura', 'campo_eletrico', 'respiracao',
          'batimentos', 'ar', 'agua', 'memorias', 'emocoes', 'pensamentos')
MOVES = ('chao', 'parede', 'teto', 'fresta', 'voo')
CLIPS = ('parado', 'andar', 'alerta', 'ataque', 'recuo', 'dor', 'morte', 'mutacao', 'fuga', 'recolhido')
CONDITIONS = ('sempre', 'nunca', 'tempo', 'escuro', 'luz', 'presenca', 'ferida', 'silencio', 'ruido')
HARMS = ('tiro', 'luz', 'sol', 'fogo', 'som', 'frio')
EXPOSURES = ('sol', 'luz', 'fogo', 'frio', 'som', 'escuro')
CAUSES = ('perda', 'tempo', 'alimentacao', 'exposicao')
STATES = ('viva', 'ferida', 'morta')
KEEPS = ('som', 'posicao', 'ameaca', 'lugar', 'habito')
ROUTINE = ('repousar', 'rondar', 'alimentar', 'voltar')
WHEN = ('sempre', 'som', 'visao', 'presenca', 'ferida', 'ameaca', 'luz', 'silencio')
BEHAVIOURS = ('rotina', 'investigar_som', 'aproximar', 'evitar', 'fugir_ferida', 'revidar',
              'reconhecer_ameaca', 'esconder', 'aprender_habitos', 'armar_armadilha',
              'cacar', 'planejar', 'conversar', 'mentir', 'negociar',
              'investigar_pistas', 'provocar_teste', 'preparar_plano')
DEPENDS = ('sentido', 'deslocamento', 'habilidade')
EFFECTS = ('enfraquece', 'para')
SKILLS = ('ataque', 'passiva', 'regeneracao')
ANSWERS = ('aquisicao', 'processamento', 'execucao', 'custo', 'limitacao', 'evidencia', 'contramedida')
PROOFS = ('muda', 'igual', 'explicada')
LARGEST = (2 - 2 ** -23) * 2. ** 127  # Maior número que o jogo guarda.


def _fail(path, message):
    raise ValueError(f'{path or "/"}: {message}')


class Text:
    """Regra de um valor: `default()` cria o valor de uma ficha nova; `clean` confere e normaliza."""

    def default(self):
        return ''

    def clean(self, value, path):
        if not isinstance(value, str):
            _fail(path, 'deve ser texto')
        return value


class Id(Text):
    """Identificador; vazio é rascunho."""

    def clean(self, value, path):
        if super().clean(value, path) and not ID_RE.fullmatch(value):
            _fail(path, f'identificador inválido: {value!r}')
        return value


class Choice(Text):
    """Uma das opções; vazio é rascunho."""

    def __init__(self, options):
        self.options = options

    def clean(self, value, path):
        if super().clean(value, path) and value not in self.options:
            _fail(path, f'valor fora do catálogo: {value!r}')
        return value


class Num:
    def __init__(self, initial=0.0):
        self.initial = initial

    def default(self):
        return self.initial

    def clean(self, value, path):
        if isinstance(value, bool) or not isinstance(value, (int, float)) or not abs(value) <= LARGEST:
            _fail(path, 'deve ser número finito')
        return float(value)


class Int:
    def default(self):
        return 0

    def clean(self, value, path):
        if isinstance(value, bool) or not isinstance(value, int):
            _fail(path, 'deve ser inteiro')
        return value


class Bool:
    def default(self):
        return False

    def clean(self, value, path):
        if not isinstance(value, bool):
            _fail(path, 'deve ser verdadeiro ou falso')
        return value


class Opt:
    """Valor que pode ser `null`; quem trata a ausência é o objeto que o contém."""

    def __init__(self, item):
        self.item = item

    def default(self):
        return None

    def clean(self, value, path):
        return self.item.clean(value, path)


class List:
    def __init__(self, item, *, unique=False):
        self.item = item
        self.unique = unique

    def default(self):
        return []

    def clean(self, value, path):
        if not isinstance(value, list):
            _fail(path, 'deve ser lista')
        items = [self.item.clean(entry, f'{path}/{index}') for index, entry in enumerate(value)]
        if self.unique:
            seen = set()
            for item in items:
                if item['id'] in seen:
                    _fail(path, f'identificador repetido: {item["id"]!r}')
                if item['id']:
                    seen.add(item['id'])
        return items


class Obj:
    """Objeto de chaves fixas; a chave ausente ou nula recebe o valor de uma ficha nova."""

    def __init__(self, fields):
        self.fields = fields

    def default(self):
        return {name: spec.default() for name, spec in self.fields.items()}

    def _known(self, value, path):
        if not isinstance(value, dict):
            _fail(path, 'deve ser objeto')
        extra = sorted(value.keys() - self.fields.keys())
        if extra:
            _fail(path, f'chave desconhecida: {extra[0]!r}')

    def clean(self, value, path):
        self._known(value, path)
        return {name: spec.default() if value.get(name) is None else spec.clean(value[name], f'{path}/{name}')
                for name, spec in self.fields.items()}


class Some(Obj):
    """Objeto em que cada chave é opcional: ausente quer dizer que a espécie não tem aquilo."""

    def default(self):
        return {}

    def clean(self, value, path):
        self._known(value, path)
        return {name: spec.clean(value[name], f'{path}/{name}')
                for name, spec in self.fields.items() if value.get(name) is not None}


class Unless(Obj):
    """Objeto que só guarda as chaves de `usual` com valor diferente: ficha antiga conserva o digest."""

    def __init__(self, fields, usual):
        super().__init__(fields)
        self.usual = usual

    def clean(self, value, path):
        value = super().clean(value, path)
        return {name: item for name, item in value.items() if name not in self.usual or item != self.usual[name]}


NOTE = Obj({'opcao': Text(), 'nota': Text()})
DEPENDENCY = Obj({'tipo': Choice(DEPENDS), 'alvo': Text(), 'efeito': Choice(EFFECTS), 'fator': Num()})
PART = Unless({'id': Id(), 'nome': Text(), 'malhas': List(Text()), 'ossos': List(Text()),
               'resistencia': Num(), 'dano_na_vida': Num(1.0), 'letal': Bool(), 'arranca': Bool(),
               'dependem': List(DEPENDENCY)}, {'dano_na_vida': 1.0})
CONDITION = Obj({'condicao': Choice(CONDITIONS), 'valor': Num()})
STAGE = Obj({'id': Id(), 'nome': Text(), 'resistencia': Num(), 'surge': CONDITION, 'termina': CONDITION,
             'ambiente': Text(), 'percebe': Text(), 'afeta': List(Choice(HARMS)), 'habilidades': List(Id())})
FORM = Obj({'id': Id(), 'nome': Text(), 'partes': List(Id())})
MUTATION = Obj({'id': Id(), 'nome': Text(), 'causa': Choice(CAUSES),
                'partes': List(Id()), 'perdas': Int(), 'segundos': Num(),
                'estado': Choice(STATES), 'consome': Text(), 'quantidade': Num(),
                'agente': Choice(EXPOSURES), 'transicao': Num(), 'retira': List(Id()), 'acrescenta': List(Id()),
                'forma': Id(), 'libera': List(Id())})
SENSE = Obj({'id': Choice(SENSES), 'meio': Text(), 'alcance': Num(), 'limiar': Num(), 'angulo': Num(),
             'atravessa': Bool()})
ROUTINE_STEP = Obj({'acao': Choice(ROUTINE), 'segundos': Num()})
BEHAVIOUR = Obj({'quando': Choice(WHEN), 'fazer': Choice(BEHAVIOURS), 'ritmo': Num()})
SKILL = Obj({'id': Id(), 'nome': Text(), 'exclusiva': Bool(), 'tipo': Choice(SKILLS),
             'liberada': Bool(), 'partes': List(Id()), 'estagios': List(Id()), 'sentido': Text(),
             **{answer: NOTE for answer in ANSWERS},
             'pd': Int(), 'alcance': Num(), 'preparo': Num(), 'duracao': Num(), 'recuo': Num(), 'recarga': Num(),
             'dano': Num(), 'arco': Num(),
             'regenera': Opt(Obj({'parte': Id(), 'segundos': Num(), 'vida': Num()}))})
COUNTER = Obj({'id': Id(), 'nome': Text(), 'explora': Text()})
GAIT = {'velocidade': Num()}

SPECIES = Obj({
    'formato': Int(), 'id': Id(), 'nome': Text(), 'publicada': Text(),
    'base': Obj({
        'origem': Text(), 'classe': Choice(CLASSES), 'secundarias': List(Choice(CLASSES)),
        'inteligencia': Opt(Int()),
        'vinculo': Opt(Obj({'aceitos': Text(), 'efeito': Text(), 'morre_junto': Bool()})),
        'influencia': Opt(Obj({'alvo': Text(), 'efeito': Text(), 'segundos': Num()})),
        'local': Opt(Obj({'condicoes': Text()})),
        'transito': Opt(Obj({'entrada': Text(), 'saida': Text()})),
    }),
    'corpo': Obj({
        'tipo': Choice(BODIES),
        'modelo': Obj({'recurso': Text(), 'altura': Num(1.0), 'raio': Num(.3), 'escala': Num(1.0),
                       'eixo_z_para_cima': Bool()}),
        'vida': Num(1.0),
        'partes': List(PART, unique=True), 'estagios': List(STAGE, unique=True),
        'formas': List(FORM, unique=True), 'mutacoes': List(MUTATION, unique=True),
    }),
    'movimento': Obj({
        'deslocamentos': Some({move: Obj(GAIT | {'folga': Num()} if move == 'fresta' else GAIT) for move in MOVES}),
        'animacoes': Text(), 'clipes': Obj({clip: Text() for clip in CLIPS}), 'passada': Num(.6),
    }),
    'mente': Obj({
        'sentidos': List(SENSE, unique=True),
        'memoria': Obj({'guarda': List(Choice(KEEPS)), 'segundos': Num(5.0)}),
        'rotina': List(ROUTINE_STEP), 'comportamentos': List(BEHAVIOUR),
    }),
    'habilidades': List(SKILL, unique=True),
    'mundo': Obj({'ecologia': Text(), 'vulnerabilidade': NOTE, 'contramedidas': List(COUNTER, unique=True),
                  'assinatura': Text(), 'consequencia': Text()}),
    'teste': Obj({'digest': Text(), 'provas': Some({sense: Choice(PROOFS) for sense in SENSES})}),
})


def validate(data):
    """Confere a forma de uma ficha e a devolve completa, na ordem do formato."""
    value = SPECIES.clean(data, '')
    if value['formato'] != FORMAT:
        _fail('/formato', f'formato desconhecido: {value["formato"]}')
    if not value['id']:
        _fail('/id', 'a ficha precisa de identificador')
    return value


def digest(species):
    """Digest do conteúdo jogável: sem `publicada` nem `teste`, que se referem a ele."""
    content = {key: value for key, value in species.items() if key not in ('publicada', 'teste')}
    raw = json.dumps(content, ensure_ascii=False, sort_keys=True, separators=(',', ':'), allow_nan=False)
    return hashlib.sha256(raw.encode('utf-8')).hexdigest()
