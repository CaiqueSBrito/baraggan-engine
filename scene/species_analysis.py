"""Análise de uma espécie: opções de cada campo, avisos, bloqueios e etapas. Só lê; nunca altera a ficha."""
import re

import guide
import species_mesh
import species_schema as schema

STEPS = (('base', 'Base'), ('corpo', 'Corpo'), ('movimento', 'Movimento'), ('mente', 'Mente'),
         ('habilidades', 'Habilidades'), ('mundo', 'Mundo'), ('teste', 'Teste'))
WORLD_STEP = 6

CLASSES = {
    'corporeo': 'I · Corpóreos', 'metamorfico': 'II · Metamórficos', 'simbiotico': 'III · Simbióticos',
    'incorporeo': 'IV · Incorpóreos', 'cognitivo': 'V · Cognitivos', 'ambiental': 'VI · Ambientais',
    'extradimensional': 'VII · Extradimensionais', 'inclassificavel': 'VIII · Inclassificáveis',
}
ROMAN = ('0', 'I', 'II', 'III', 'IV', 'V', 'VI')
GRADES = ('Reativo', 'Instintivo', 'Animal', 'Estratégico', 'Humano', 'Superior', 'Incompreensível')
UNDEFINED = 'mecânica a definir'
BODIES = {'corpo': 'Com corpo', 'manifestacao': 'Sem corpo: estágios de manifestação'}
# Classe que só admite um tipo de corpo; as demais admitem os dois.
CLASS_BODY = {'corporeo': 'corpo', 'metamorfico': 'corpo', 'incorporeo': 'manifestacao'}
# Dado que cada classe pede na etapa 1 e o texto que cobra a falta.
CLASS_ASKS = {
    'simbiotico': ('vinculo', 'Diga quais hospedeiros a espécie aceita e o efeito do vínculo.'),
    'cognitivo': ('influencia', 'Diga quem a espécie afeta, como e por quanto tempo.'),
    'ambiental': ('local', 'Diga as condições do local para a manifestação.'),
    'extradimensional': ('transito', 'Diga as condições de entrada e de saída.'),
}
SENSES = {
    'visao': 'Visão', 'audicao': 'Audição', 'olfato': 'Olfato', 'vibracao': 'Vibração',
    'temperatura': 'Temperatura', 'campo_eletrico': 'Campos elétricos', 'respiracao': 'Respiração',
    'batimentos': 'Batimentos cardíacos', 'ar': 'Correntes de ar', 'agua': 'Água', 'memorias': 'Memórias',
    'emocoes': 'Emoções', 'pensamentos': 'Pensamentos',
}
HEARING = ('audicao', 'vibracao', 'respiracao', 'batimentos')
MEDIA = ('corpo', 'ambiente')  # De onde um sentido parte sem citar parte nem estágio.
MOVES = {'chao': 'Chão', 'parede': 'Parede', 'teto': 'Teto', 'fresta': 'Fresta', 'voo': 'Voo'}
CONDITIONS = {
    'sempre': 'Sempre', 'nunca': 'Nunca', 'tempo': 'Depois de um tempo', 'escuro': 'No escuro', 'luz': 'Na luz',
    'presenca': 'Com alguém por perto', 'ferida': 'Quando é ferida', 'silencio': 'Em silêncio',
    'ruido': 'Com ruído',
}
HARMS = {'tiro': 'Tiro', 'luz': 'Luz', 'sol': 'Sol', 'fogo': 'Fogo', 'som': 'Som', 'frio': 'Frio'}
EXPOSURES = {'sol': 'Sol', 'luz': 'Luz', 'fogo': 'Fogo', 'frio': 'Frio', 'som': 'Som', 'escuro': 'Escuro'}
CAUSES = {'perda': 'Perda de uma parte', 'tempo': 'Tempo', 'alimentacao': 'Alimentação', 'exposicao': 'Exposição'}
STATES = {'viva': 'Viva', 'ferida': 'Ferida', 'morta': 'Morta'}
DEPENDS = {'sentido': 'Sentido', 'deslocamento': 'Deslocamento', 'habilidade': 'Habilidade'}
EFFECTS = {'enfraquece': 'Enfraquece', 'para': 'Para de funcionar'}
KEEPS = {'som': ('Sons', 0), 'posicao': ('Posições', 0), 'ameaca': ('Ameaças', 1), 'lugar': ('Lugares', 2),
         'habito': ('Hábitos', 3)}
ROUTINE = {'repousar': 'Repousar', 'rondar': 'Rondar', 'alimentar': 'Alimentar-se', 'voltar': 'Voltar ao abrigo'}
WHEN = {
    'sempre': 'Sempre', 'som': 'Ao ouvir um som', 'visao': 'Ao ver alguém', 'presenca': 'Ao perceber uma presença',
    'ferida': 'Ao ser ferida', 'ameaca': 'Diante de uma ameaça', 'luz': 'Com luz', 'silencio': 'Em silêncio',
}
# Comportamento: rótulo e grau mínimo.
BEHAVIOURS = {
    'rotina': ('Seguir a rotina', 0), 'investigar_som': ('Investigar o som', 0), 'aproximar': ('Aproximar-se', 0),
    'evitar': ('Afastar-se', 0), 'fugir_ferida': ('Fugir quando ferida', 0), 'revidar': ('Revidar', 0),
    'reconhecer_ameaca': ('Reconhecer ameaça', 1), 'esconder': ('Esconder-se', 2),
    'aprender_habitos': ('Aprender hábitos', 3), 'armar_armadilha': ('Armar armadilha', 3),
    'cacar': ('Caçar', 4), 'planejar': ('Planejar', 4), 'conversar': ('Conversar', 4), 'mentir': ('Mentir', 4),
    'negociar': ('Negociar', 4), 'investigar_pistas': ('Investigar pistas', 5),
    'provocar_teste': ('Provocar um teste', 5), 'preparar_plano': ('Preparar um plano', 5),
}
TALK = ('conversar', 'mentir', 'negociar')
TALK_REASON = {4: 'o motor ainda não tem conversa com criatura',
               5: 'a definir: falta decidir se o Superior conversa'}
SKILLS = {'ataque': 'Ataque', 'passiva': 'Passiva', 'regeneracao': 'Regeneração'}
DAMAGE = ('sem rombo', 'rombo pequeno em madeira', 'rombo grande em madeira, pequeno em concreto',
          'derruba madeira, rombo pequeno em concreto', 'destrói madeira, rombo grande em concreto',
          'derruba madeira e concreto')

# Os sete campos. Fontes e fenômenos próprios de uma classe trazem a classe na última posição.
SOURCES = {'alimento': ('Aquilo que consome', ''), 'vinculo': ('Vínculo com o hospedeiro', 'simbiotico'),
           'influencia': ('Mente de quem é afetado', 'cognitivo'), 'local': ('Condições do local', 'ambiental'),
           'transito': ('Passagem entre realidades', 'extradimensional')}
PHENOMENA = {'comportamento': ('O próprio comportamento', ''), 'hospedeiro': ('Corpo do hospedeiro', 'simbiotico'),
             'mente': ('Mente de quem é afetado', 'cognitivo'), 'local': ('O próprio local', 'ambiental'),
             'passagem': ('Passagem aberta', 'extradimensional')}
PROCESSING = {'reage': ('Reage ao estímulo', 0), 'ultimo_ponto': ('Lembra o último ponto', 0),
              'ameaca': ('Reconhece ameaça', 1), 'abrigo': ('Associa perigo e abrigo', 2),
              'padroes': ('Aprende padrões', 3), 'intencao': ('Interpreta intenção', 4),
              'hipoteses': ('Formula hipóteses', 5)}
# Opção: rótulo e tipos de execução que a admitem.
ANY = ('parte', 'estagio', 'fenomeno')
COST = {'expoe_parte': ('Expõe a parte', ('parte',)), 'gasta_vida': ('Gasta vida', ANY),
        'interrompe_rotina': ('Interrompe a rotina', ANY), 'faz_ruido': ('Faz ruído', ANY),
        'enfraquece_estagio': ('Enfraquece o estágio', ('estagio',))}
EVIDENCE = {'marca': ('Marca no corpo', ('parte',)), 'residuo': ('Resíduo no trajeto', ('parte',)),
            'som': ('Som característico', ANY), 'pausa': ('Pausa antes de agir', ANY),
            'objeto': ('Objeto deslocado', ANY), 'temperatura': ('Mudança de temperatura', ('estagio', 'fenomeno'))}
LIMITS = {'perde_parte': 'Perde a parte', 'ruido_forte': 'Ruído forte encobre', 'perde_rastro': 'Perde o rastro',
          'fora_alcance': 'Fora do alcance', 'luz_forte': 'Luz forte', 'sem_visao': 'Sem linha de visão',
          'fim_estagio': 'Fim do estágio'}
EXECUTION = {'parte': 'uma parte', 'estagio': 'um estágio', 'fenomeno': 'um fenômeno'}
ANSWERS = {'aquisicao': 'a aquisição', 'processamento': 'o processamento', 'execucao': 'a execução',
           'custo': 'o custo', 'limitacao': 'a limitação', 'evidencia': 'a evidência',
           'contramedida': 'a contramedida'}


def option(ident, label, reason=''):
    return {'id': ident, 'rotulo': label, 'motivo': reason}


def options(labels, reason=None):
    """Opções de um dicionário id → rótulo; `reason(id)` diz por que uma está indisponível."""
    return [option(ident, label, reason(ident) if reason else '') for ident, label in labels.items()]


def rows(path, spec, items):
    """A linha modelo de uma lista, em `*`, e depois cada item no próprio índice."""
    yield f'{path}/*', spec.default()
    for index, item in enumerate(items):
        yield f'{path}/{index}', item


def named(items, noun):
    """Rótulo de cada item com identificador; sem nome, o número dele na lista."""
    return {item['id']: item['nome'] or f'{noun} {index + 1}' for index, item in enumerate(items) if item['id']}


class Analysis:
    def __init__(self, species, root):
        self.species, self.root = species, root
        base, self.body, self.mind = species['base'], species['corpo'], species['mente']
        self.grade, self.main = base['inteligencia'], base['classe']
        self.classes = {self.main, *base['secundarias']} - {''}
        self.kind = self.body['tipo']
        self.parts = named(self.body['partes'], 'Parte')
        self.stages = named(self.body['estagios'], 'Estágio')
        self.forms = named(self.body['formas'], 'Forma')
        self.skills = named(species['habilidades'], 'Habilidade')
        self.senses = {s['id']: SENSES[s['id']] for s in self.mind['sentidos'] if s['id']}
        self.moves = {m: MOVES[m] for m in species['movimento']['deslocamentos']}
        self.options, self.warnings, self.review, self.locked = {}, [], {}, {}
        self.pending = set()  # Etapas com algo a preencher ou a corrigir.

    # Registro. A linha modelo só oferece opções: não há o que cobrar dela.
    def warn(self, path, text, *, blocks=False, step=None, advice=False):
        """`advice` só informa: a etapa pode estar completa mesmo assim."""
        if '*' in path:
            return
        step = step or 1 + next(i for i, (key, _) in enumerate(STEPS) if key == path.split('/')[1])
        if not advice:
            self.pending.add(step)
        text, fix = guide.split(text)
        self.warnings.append({'level': 'error' if blocks else 'notice',
                              'target': f'especie:{self.species["id"]}{path.removesuffix("/opcao")}',
                              'text': text, 'fix': fix, 'etapa': step, 'bloqueia': blocks})

    def block(self, path, text):
        self.warn(path, text, blocks=True)

    def lock(self, path, text):
        if '*' not in path:
            self.locked[path] = text

    def offer(self, path, choices, value=None):
        """Publica as opções do campo e marca para revisão a escolha que elas não admitem mais."""
        general = re.sub(r'/\d+(?=/|$)', '/*', path)
        if path == general or self.options.get(general) != choices:
            self.options[path] = choices
        if '*' in path:
            return
        reasons = {choice['id']: choice['motivo'] for choice in choices}
        for chosen in value if isinstance(value, list) else [value]:
            if chosen in (None, ''):
                continue
            reason = reasons.get(chosen, 'a opção não existe mais')
            if reason:
                self.review.setdefault(path, reason)

    def closed(self, path, choices, value, missing):
        """Campo que o jogo exige preenchido."""
        self.offer(path, choices, value)
        if not value:
            self.block(path, missing)

    def refer(self, path, value, known, noun, owner='A ficha'):
        """Bloqueia a referência a algo que não existe."""
        for ident in value if isinstance(value, list) else [value]:
            if ident not in known:
                self.block(path, f'{owner} não tem {noun} "{ident}". Escolha outra opção.' if ident else f'Escolha {noun}.')

    def limit(self, path, value, text, low=0, high=None, *, open_low=False):
        if value < low or (open_low and value == low) or (high is not None and value > high):
            bounds = f'maior que {low}' if open_low else f'a partir de {low}'
            if high is not None:
                bounds += f' e até {high}'
            self.block(path, f'{text} fora da faixa. Use um valor {bounds}.')

    def file(self, path, resource, read, missing):
        """O que `read` tira de um GLB; None quando não há arquivo legível."""
        if not resource:
            return None
        try:
            return read(self.root / resource)
        except species_mesh.UNREADABLE:
            self.block(path, missing)
            return None

    # Motivos dos filtros.
    def by_grade(self, minimum):
        if self.grade is None:
            return 'escolha a inteligência na etapa 1'
        if self.grade > 5:
            return UNDEFINED
        return '' if self.grade >= minimum else f'exige inteligência {ROMAN[minimum]} ou maior'

    def by_class(self, needed):
        return '' if not needed or needed in self.classes else f'exige a classe {CLASSES[needed]}'

    def by_body(self, wanted):
        only = CLASS_BODY.get(self.main, wanted)
        if only != wanted:
            return f'a classe {CLASSES[self.main]} {"pede corpo físico" if only == "corpo" else "não tem corpo físico"}'
        if self.kind and self.kind != wanted:
            return 'a criatura com corpo age pelas partes' if wanted == 'manifestacao' \
                else 'a criatura sem corpo age pelos estágios'
        return ''

    def limbs(self):
        """Partes e estágios num só campo, com o que o corpo escolhido não usa apagado."""
        return options(self.parts, lambda _: self.by_body('corpo')) \
            + options(self.stages, lambda _: self.by_body('manifestacao'))

    def run(self):
        self.base_step()
        self.body_step()
        self.move_step()
        self.mind_step()
        self.skill_step()
        self.world_step()
        self.test_step()
        for path, reason in self.review.items():
            self.warn(path, f'Revise esta escolha: {reason}.')
        return {'opcoes': self.options, 'avisos': self.warnings, 'revisar': sorted(self.review),
                'travados': self.locked, 'etapas': self.steps(), 'digest': self.digest}

    def base_step(self):
        base = self.species['base']
        if not self.species['nome'].strip():
            self.warn('/nome', 'Dê um nome à espécie.', step=1)
        self.closed('/base/classe', options(CLASSES), self.main, 'Escolha a classe.')
        self.offer('/base/secundarias',
                   options(CLASSES, lambda c: 'já é a classe principal' if c == self.main else ''), base['secundarias'])
        self.offer('/base/inteligencia', [option(grade, f'{ROMAN[grade]} · {name}', UNDEFINED if grade == 6 else '')
                                          for grade, name in enumerate(GRADES)], self.grade)
        if self.grade is None:
            self.block('/base/inteligencia', 'Escolha a inteligência.')
        elif self.grade == 6:
            self.block('/base/inteligencia', 'Incompreensível: mecânica a definir. Escolha até V.')
        elif not 0 <= self.grade < 6:
            self.block('/base/inteligencia', 'A inteligência vai de 0 a VI. Escolha outra.')
        for klass, (field, request) in CLASS_ASKS.items():
            value, path = base[field], f'/base/{field}'
            if klass in self.classes:
                if value is None or '' in value.values():
                    self.warn(path, request)
            elif value is not None:
                self.review[path] = f'só a classe {CLASSES[klass]} usa este dado'
        if base['influencia']:
            self.limit('/base/influencia/segundos', base['influencia']['segundos'], 'Duração do efeito')
        if not self.main:
            self.lock('/corpo', 'Escolha a classe na etapa 1.')
        if not self.main or self.grade is None:
            self.lock('/habilidades', 'Escolha a classe e a inteligência na etapa 1.')

    def body_step(self):
        body, model = self.body, self.body['modelo']
        only = CLASS_BODY.get(self.main)
        self.closed('/corpo/tipo', options(BODIES, lambda kind: self.by_body(kind) if only and only != kind else ''),
                    self.kind, 'Escolha se a criatura tem corpo.')
        recurso = '/corpo/modelo/recurso'
        found = self.file(recurso, model['recurso'],
                          lambda path: (species_mesh.mesh_names(path), species_mesh.bone_names(path),
                                        species_mesh.clips(path)), 'O modelo não existe ou não pode ser lido. Importe de novo o arquivo.')
        self.meshes, self.bones, self.own_clips = found or ([], [], [])
        if self.kind == 'corpo':
            if not model['recurso']:
                self.block(recurso, 'Importe o modelo do corpo.')
            if not body['partes']:
                self.block('/corpo/partes', 'Marque ao menos uma parte do corpo.')
        elif self.kind == 'manifestacao' and not body['estagios']:
            self.block('/corpo/estagios', 'Crie ao menos um estágio de manifestação.')
        for field, wanted in (('partes', 'corpo'), ('estagios', 'manifestacao')):
            if body[field] and self.by_body(wanted):
                self.review[f'/corpo/{field}'] = self.by_body(wanted)
        for field, name in (('altura', 'Altura'), ('raio', 'Raio'), ('escala', 'Escala')):
            self.limit(f'/corpo/modelo/{field}', model[field], name, open_low=True)
        self.limit('/corpo/vida', body['vida'], 'Vida', open_low=True)

        for path, part in rows('/corpo/partes', schema.PART, body['partes']):
            self.part(path, part)
        for path, stage in rows('/corpo/estagios', schema.STAGE, body['estagios']):
            self.identify(path, stage, 'o estágio', {*self.parts, *MEDIA})
            self.limit(f'{path}/resistencia', stage['resistencia'], 'Resistência')
            for moment in ('surge', 'termina'):
                self.closed(f'{path}/{moment}/condicao', options(CONDITIONS), stage[moment]['condicao'],
                            f'Escolha quando o estágio {moment}.')
                self.limit(f'{path}/{moment}/valor', stage[moment]['valor'], 'Valor da condição')
            self.offer(f'{path}/afeta', options(HARMS), stage['afeta'])
            self.offer(f'{path}/habilidades', options(self.skills), stage['habilidades'])
            self.refer(f'{path}/habilidades', stage['habilidades'], self.skills, 'a habilidade')

        if 'metamorfico' in self.classes:
            if not body['formas']:
                self.warn('/corpo/formas', 'Crie ao menos uma forma alternativa.')
        elif body['formas']:
            self.review['/corpo/formas'] = f'só a classe {CLASSES["metamorfico"]} muda de forma'
        for path, form in rows('/corpo/formas', schema.FORM, body['formas']):
            self.identify(path, form, 'a forma')
            self.offer(f'{path}/partes', options(self.parts), form['partes'])
            self.refer(f'{path}/partes', form['partes'], self.parts, 'a parte')
        for path, mutation in rows('/corpo/mutacoes', schema.MUTATION, body['mutacoes']):
            self.mutation(path, mutation)

    def identify(self, path, item, noun, used=()):
        """`used` são os identificadores que os mesmos campos já citam com outro sentido."""
        if not item['id']:
            self.block(f'{path}/id', f'Dê um identificador para {noun}.')
        elif item['id'] in used:
            self.block(f'{path}/id', f'O identificador "{item["id"]}" já tem outro uso. Escolha outro.')

    def part(self, path, part):
        self.identify(path, part, 'a parte', MEDIA)
        self.limit(f'{path}/resistencia', part['resistencia'], 'Resistência')
        for field, names, noun in (('malhas', self.meshes, 'a malha'), ('ossos', self.bones, 'o osso')):
            owners = {name: other['nome'] or other['id'] for other in self.body['partes'] if other is not part
                      for name in other[field]}
            self.offer(f'{path}/{field}', options({name: name for name in names},
                       lambda name: f'já está em {owners[name]}' if name in owners else ''), part[field])
            if self.meshes:  # Sem modelo legível, o bloqueio já está no modelo.
                self.refer(f'{path}/{field}', part[field], names, noun, 'O modelo')
        if not part['malhas'] and not part['ossos']:
            self.warn(path, f'{part["nome"] or "A parte"} ainda não foi marcada no modelo. Marque as malhas ou os ossos dela.')
        for at, dependency in rows(f'{path}/dependem', schema.DEPENDENCY, part['dependem']):
            known = {'sentido': self.senses, 'deslocamento': self.moves, 'habilidade': self.skills}
            targets = known.get(dependency['tipo'], {})
            self.closed(f'{at}/tipo', options(DEPENDS), dependency['tipo'], 'Escolha o que depende da parte.')
            self.offer(f'{at}/alvo', options(targets), dependency['alvo'])
            if dependency['tipo']:
                self.refer(f'{at}/alvo', dependency['alvo'], targets,
                           {'sentido': 'o sentido', 'deslocamento': 'o deslocamento',
                            'habilidade': 'a habilidade'}[dependency['tipo']])
            else:
                self.lock(f'{at}/alvo', 'Escolha primeiro o que depende da parte.')
            self.closed(f'{at}/efeito', options(EFFECTS), dependency['efeito'], 'Escolha o efeito da perda.')
            self.limit(f'{at}/fator', dependency['fator'], 'Fator', high=1)

    def mutation(self, path, mutation):
        cause = mutation['causa']
        self.identify(path, mutation, 'a mutação')
        self.closed(f'{path}/causa', options(CAUSES), cause, 'Escolha a causa da mutação.')
        self.offer(f'{path}/partes', options(self.parts), mutation['partes'])
        self.refer(f'{path}/partes', mutation['partes'], self.parts, 'a parte')
        self.offer(f'{path}/estado', options(STATES), mutation['estado'])
        self.offer(f'{path}/agente', options(EXPOSURES), mutation['agente'])
        # O jogo lê também os números das outras causas.
        self.limit(f'{path}/perdas', mutation['perdas'], 'Perdas', int(cause == 'perda'), 1000)
        self.limit(f'{path}/quantidade', mutation['quantidade'], 'Quantidade', open_low=cause == 'alimentacao')
        self.limit(f'{path}/segundos', mutation['segundos'], 'Tempo', open_low=cause in ('tempo', 'exposicao'))
        if cause == 'alimentacao':
            if not mutation['consome']:
                self.warn(f'{path}/consome', 'Diga o que a criatura consome para mudar.')
            self.warn(f'{path}/causa', f'{mutation["nome"] or "Mutação"}: na ocorrência ainda não há alimento; '
                                       'só acontece na sala de teste. Escolha outra causa para vê-la no jogo.', advice=True)
        elif cause == 'tempo' and not mutation['estado']:
            self.block(f'{path}/estado', 'Escolha em que estado o tempo conta.')
        elif cause == 'exposicao' and not mutation['agente']:
            self.block(f'{path}/agente', 'Escolha a que a criatura se expõe.')
        self.limit(f'{path}/transicao', mutation['transicao'], 'Transição')
        for field in ('retira', 'acrescenta'):
            self.offer(f'{path}/{field}', self.limbs(), mutation[field])
            self.refer(f'{path}/{field}', mutation[field], self.parts | self.stages, 'a parte ou o estágio')
        self.offer(f'{path}/forma', options(self.forms, lambda _: self.by_class('metamorfico')), mutation['forma'])
        if mutation['forma']:
            self.refer(f'{path}/forma', mutation['forma'], self.forms, 'a forma')
        free = {skill['id'] for skill in self.species['habilidades'] if skill['liberada']}
        self.offer(f'{path}/libera', options(self.skills, lambda s: 'já começa liberada' if s in free else ''),
                   mutation['libera'])
        self.refer(f'{path}/libera', mutation['libera'], self.skills, 'a habilidade')

    def move_step(self):
        movement = self.species['movimento']
        self.offer('/movimento/deslocamentos', options(MOVES), list(self.moves))
        if not self.moves:
            self.warn('/movimento/deslocamentos', 'A espécie não se desloca. Marque um deslocamento, se ela deve andar.')
        for move, gait in movement['deslocamentos'].items():
            path = f'/movimento/deslocamentos/{move}'
            self.limit(f'{path}/velocidade', gait['velocidade'], f'{MOVES[move]}, velocidade', open_low=True)
            if 'folga' in gait:
                self.limit(f'{path}/folga', gait['folga'], 'Fresta, folga', open_low=self.kind == 'corpo')
        self.limit('/movimento/passada', movement['passada'], 'Passada', open_low=True)
        found = self.file('/movimento/animacoes', movement['animacoes'], species_mesh.clips,
                          'O arquivo de animações não existe ou não pode ser lido. Importe de novo o arquivo.') or []
        names = {name: name for name, _, _ in (found if movement['animacoes'] else self.own_clips)}
        for clip, name in movement['clipes'].items():
            self.offer(f'/movimento/clipes/{clip}', options(names), name)
            if name:
                self.refer(f'/movimento/clipes/{clip}', name, names, 'o clipe', 'O arquivo de animações')
        if not names:
            self.lock('/movimento/clipes', 'Importe um modelo com animações ou um arquivo de animações.')
        elif any(skill['tipo'] == 'ataque' for skill in self.species['habilidades']):
            for clip, pose in (('alerta', 'de alerta'), ('ataque', 'de ataque')):
                if not movement['clipes'][clip]:
                    self.warn(f'/movimento/clipes/{clip}', f'Escolha a pose {pose}: o ataque precisa ser anunciado.')

    def mind_step(self):
        mind = self.mind
        whole = [option('corpo', 'O corpo todo', self.by_body('corpo')), option('ambiente', 'O ambiente')]
        media = {*self.parts, *self.stages, *MEDIA}
        for path, sense in rows('/mente/sentidos', schema.SENSE, mind['sentidos']):
            used = {other['id'] for other in mind['sentidos'] if other is not sense}
            self.closed(f'{path}/id', options(SENSES, lambda s: 'a espécie já tem este sentido' if s in used else ''),
                        sense['id'], 'Escolha o sentido.')
            self.offer(f'{path}/meio', whole + self.limbs(), sense['meio'])
            self.refer(f'{path}/meio', sense['meio'], media, 'o meio do sentido')
            self.limit(f'{path}/alcance', sense['alcance'], 'Alcance', open_low=True)
            self.limit(f'{path}/limiar', sense['limiar'], 'Limiar')
            self.limit(f'{path}/angulo', sense['angulo'], 'Ângulo', high=360, open_low=True)
        if not mind['sentidos']:
            self.warn('/mente/sentidos', 'Sem sentidos, a criatura não percebe nada. Acrescente um, se ela deve reagir.')
        self.offer('/mente/memoria/guarda', [option(ident, label, self.by_grade(grade) if grade else '')
                                             for ident, (label, grade) in KEEPS.items()], mind['memoria']['guarda'])
        self.limit('/mente/memoria/segundos', mind['memoria']['segundos'], 'Memória')
        for path, step in rows('/mente/rotina', schema.ROUTINE_STEP, mind['rotina']):
            self.closed(f'{path}/acao', options(ROUTINE), step['acao'], 'Escolha a ação da rotina.')
            self.limit(f'{path}/segundos', step['segundos'], 'Duração da rotina', open_low=True)

        if self.grade is None:
            self.lock('/mente/comportamentos', 'Escolha a inteligência na etapa 1.')
        actions = [option(ident, label, self.behaviour(ident, grade)) for ident, (label, grade) in BEHAVIOURS.items()]
        for path, behaviour in rows('/mente/comportamentos', schema.BEHAVIOUR, mind['comportamentos']):
            self.closed(f'{path}/quando', options(WHEN, self.trigger), behaviour['quando'],
                        'Escolha quando o comportamento vale.')
            self.closed(f'{path}/fazer', actions, behaviour['fazer'], 'Escolha o que a criatura faz.')
            if behaviour['fazer'] in TALK:
                self.block(f'{path}/fazer', f'{BEHAVIOURS[behaviour["fazer"]][0]}: {TALK_REASON[4]}. Escolha outro comportamento.')
            self.limit(f'{path}/ritmo', behaviour['ritmo'], 'Ritmo', open_low=True)

    def behaviour(self, ident, grade):
        reason = self.by_grade(grade)
        return TALK_REASON[self.grade] if ident in TALK and not reason else reason

    def trigger(self, when):
        if when == 'som' and not self.senses.keys() & set(HEARING):
            return 'exige um sentido que perceba som'
        if when == 'visao' and 'visao' not in self.senses:
            return 'exige o sentido Visão'
        return 'exige ao menos um sentido' if when == 'presenca' and not self.senses else ''

    def skill_step(self):
        skills = self.species['habilidades']
        if not skills:
            self.warn('/habilidades', 'Crie a mecânica exclusiva da espécie.')
        elif sum(skill['exclusiva'] for skill in skills) != 1:
            self.warn('/habilidades', 'Marque uma habilidade como mecânica exclusiva.')
        for path, skill in rows('/habilidades', schema.SKILL, skills):
            name = skill['nome'] or 'Habilidade'
            self.identify(path, skill, 'a habilidade')
            self.closed(f'{path}/tipo', options(SKILLS), skill['tipo'], f'{name}: escolha o tipo.')
            for field, known, body, noun in (('partes', self.parts, 'corpo', 'a parte'),
                                             ('estagios', self.stages, 'manifestacao', 'o estágio')):
                self.offer(f'{path}/{field}', options(known, lambda _, body=body: self.by_body(body)), skill[field])
                self.refer(f'{path}/{field}', skill[field], known, noun)
            self.offer(f'{path}/sentido', options(self.senses), skill['sentido'])
            if skill['sentido']:
                self.refer(f'{path}/sentido', skill['sentido'], self.senses, 'o sentido')
            self.answers(path, skill, name)
            self.offer(f'{path}/pd', [option(pd, f'PD {pd} · {text}') for pd, text in enumerate(DAMAGE)], skill['pd'])
            self.limit(f'{path}/pd', skill['pd'], f'{name}, PD', high=5)
            attack = skill['tipo'] == 'ataque'
            for field, label in (('alcance', 'alcance'), ('duracao', 'duração')):
                self.limit(f'{path}/{field}', skill[field], f'{name}, {label}', open_low=attack)
            for field, label in (('preparo', 'preparo'), ('recuo', 'recuo'), ('recarga', 'recarga'),
                                 ('dano', 'dano'), ('arco', 'arco')):
                self.limit(f'{path}/{field}', skill[field], f'{name}, {label}')
            self.regrowth(path, skill, name)

    def regrowth(self, path, skill, name):
        regrowth = skill['regenera']
        field = f'{path}/regenera'
        self.offer(f'{field}/parte', options(self.parts, lambda _: self.by_body('corpo')),
                   regrowth['parte'] if regrowth else '')
        if skill['tipo'] == 'regeneracao':
            if not regrowth:
                self.block(field, f'{name} não diz o que volta a crescer. Escolha a parte.')
        elif regrowth:
            self.review[field] = 'só uma habilidade de regeneração usa este dado'
        if regrowth:
            self.refer(f'{field}/parte', regrowth['parte'], self.parts, 'a parte')
            self.limit(f'{field}/segundos', regrowth['segundos'], f'{name}, tempo para crescer', open_low=True)
            self.limit(f'{field}/vida', regrowth['vida'], f'{name}, vida gasta')

    def answers(self, path, skill, name):
        """Os sete campos, cada um filtrado pelos anteriores."""
        source, processing, execution = (skill[field]['opcao'] for field in ('aquisicao', 'processamento', 'execucao'))
        sense = source.removeprefix('sentido:') if source.startswith('sentido:') else ''
        kind, _, target = execution.partition(':')
        kind = kind if target else 'fenomeno' if execution else ''

        def by_execution(kinds):
            if not kind:
                return 'escolha a execução primeiro'
            return '' if kind in kinds else 'exige execução por ' + ' ou '.join(EXECUTION[k] for k in kinds)

        def limitation(ident):
            if not (source and processing and execution):
                return 'escolha a aquisição, o processamento e a execução primeiro'
            if ident in ('perde_parte', 'fim_estagio'):
                return by_execution(('parte',) if ident == 'perde_parte' else ('estagio',))
            if ident == 'ruido_forte':
                return '' if sense in HEARING else 'exige aquisição por um sentido que perceba som'
            if ident == 'perde_rastro':
                return 'exige processamento que lembre o que percebeu' if processing == 'reage' else ''
            if ident == 'luz_forte':
                return '' if sense == 'visao' or kind == 'estagio' else 'exige a visão ou execução por um estágio'
            if ident == 'sem_visao':
                return '' if sense == 'visao' else 'exige aquisição pela visão'
            return '' if sense else 'exige aquisição por um sentido'

        phenomena = [option(ident, label, self.by_class(klass)) for ident, (label, klass) in PHENOMENA.items()]
        choices = {
            'aquisicao': [option(f'sentido:{ident}', label) for ident, label in self.senses.items()]
            + [option(ident, label, self.by_class(klass)) for ident, (label, klass) in SOURCES.items()],
            'processamento': [option(ident, label, self.by_grade(grade))
                              for ident, (label, grade) in PROCESSING.items()],
            'execucao': options({f'parte:{ident}': label for ident, label in self.parts.items()},
                                lambda _: self.by_body('corpo'))
            + options({f'estagio:{ident}': label for ident, label in self.stages.items()},
                      lambda _: self.by_body('manifestacao')) + phenomena,
            'custo': [option(ident, label, by_execution(kinds)) for ident, (label, kinds) in COST.items()],
            'limitacao': options(LIMITS, limitation),
            'evidencia': [option(ident, label, by_execution(kinds)) for ident, (label, kinds) in EVIDENCE.items()],
            'contramedida': self.counters(skill),
        }
        for field, offered in choices.items():
            value, at = skill[field]['opcao'], f'{path}/{field}/opcao'
            self.offer(at, offered, value)
            if not value:
                self.warn(at, f'{name}: falta escolher {ANSWERS[field]}.',
                          step=WORLD_STEP if field == 'contramedida' else None)
        # Só o alvo que sumiu bloqueia; o que continua na ficha e não serve mais fica para revisão.
        if sense:
            self.refer(f'{path}/aquisicao/opcao', sense, self.senses, 'o sentido')
        if kind in ('parte', 'estagio'):
            self.refer(f'{path}/execucao/opcao', target, self.parts if kind == 'parte' else self.stages,
                       'a parte' if kind == 'parte' else 'o estágio')
        counter = skill['contramedida']['opcao']
        if counter:
            self.refer(f'{path}/contramedida/opcao', counter,
                       {item['id'] for item in self.species['mundo']['contramedidas']}, 'a contramedida')
        elif not self.species['mundo']['contramedidas']:
            self.lock(f'{path}/contramedida', 'Crie uma contramedida na etapa 6.')
        if not execution:
            for field in ('custo', 'evidencia'):
                self.lock(f'{path}/{field}', 'Escolha a execução primeiro.')
        if not (source and processing and execution):
            self.lock(f'{path}/limitacao', 'Escolha a aquisição, o processamento e a execução primeiro.')

    def counters(self, skill):
        world, own = self.species['mundo'], f'{skill["id"]}:{skill["limitacao"]["opcao"]}'

        def reason(item):
            if not skill['limitacao']['opcao']:
                return 'escolha a limitação primeiro'
            explored = world['vulnerabilidade']['opcao'] if item['explora'] == 'vulnerabilidade' else item['explora']
            return '' if explored == own else 'explora outra limitação'
        labels = named(world['contramedidas'], 'Contramedida')
        return [option(item['id'], labels[item['id']], reason(item)) for item in world['contramedidas'] if item['id']]

    def world_step(self):
        world = self.species['mundo']
        # A vulnerabilidade nasce de uma limitação: guarda a habilidade e a limitação escolhida.
        limits = {f'{skill["id"]}:{skill["limitacao"]["opcao"]}':
                  f'{self.skills[skill["id"]]}: {LIMITS.get(skill["limitacao"]["opcao"], "limitação antiga")}'
                  for skill in self.species['habilidades'] if skill['id'] and skill['limitacao']['opcao']}
        weakness = world['vulnerabilidade']['opcao']
        self.offer('/mundo/vulnerabilidade/opcao', options(limits), weakness)
        if not self.species['habilidades']:
            self.lock('/mundo', 'Crie uma habilidade na etapa 5.')
        elif not limits:
            self.lock('/mundo/vulnerabilidade', 'Escolha a limitação de uma habilidade na etapa 5.')
        if not weakness:
            self.lock('/mundo/contramedidas', 'Escolha a vulnerabilidade primeiro.')
            self.warn('/mundo/vulnerabilidade/opcao', 'Escolha a vulnerabilidade.')
        elif not world['contramedidas']:
            self.warn('/mundo/contramedidas', 'Vulnerabilidade ainda sem contramedida. Crie uma que a explore.')
        explored = [option('vulnerabilidade', 'A vulnerabilidade da espécie',
                           '' if weakness else 'escolha a vulnerabilidade primeiro')] + options(limits)
        for path, counter in rows('/mundo/contramedidas', schema.COUNTER, world['contramedidas']):
            self.identify(path, counter, 'a contramedida', ('vulnerabilidade',))
            self.offer(f'{path}/explora', explored, counter['explora'])
            if not counter['explora']:
                self.warn(f'{path}/explora', 'Escolha o que a contramedida explora.')
        for field, request in (('ecologia', 'Descreva a ecologia.'), ('assinatura', 'Descreva os vestígios que deixa.'),
                               ('consequencia', 'Descreva a consequência de cada desfecho.')):
            if not world[field].strip():
                self.warn(f'/mundo/{field}', request)

    def test_step(self):
        test = self.species['teste']
        self.digest = schema.digest(self.species)
        if not test['provas']:
            self.warn('/teste', 'Falta provar a criatura. Rode as provas da sala de teste, na etapa 7.')
        elif test['digest'] != self.digest:
            self.warn('/teste', 'A espécie mudou depois da prova. Repita a sala de teste.')
        else:
            pending = [label for sense, label in self.senses.items() if not test['provas'].get(sense)]
            if pending:
                self.warn('/teste', f'Falta a prova sem: {", ".join(pending)}. Rode-a na sala de teste.')
            for sense, result in test['provas'].items():
                if result == 'igual':
                    self.warn(f'/teste/provas/{sense}',
                              f'Agiu igual sem {SENSES[sense].lower()}: usa informação que não deveria ter. Reveja os comportamentos dela.', advice=True)

    def steps(self):
        """Vazia: nada escolhido. Revisar: incompleta ou com algo a corrigir."""
        blank = schema.SPECIES.default()
        return [{'id': number, 'nome': name,
                 'estado': 'vazia' if self.species[key] == blank[key]
                 else 'revisar' if number in self.pending else 'completa'}
                for number, (key, name) in enumerate(STEPS, 1)]


def analyse(species, root):
    """Analisa uma ficha já conferida pelo esquema; `root` resolve os recursos relativos."""
    return Analysis(species, root).run()


def blockers(analysis):
    return [f'{warning["text"]} {warning["fix"]}'.rstrip() for warning in analysis['avisos'] if warning['bloqueia']]
