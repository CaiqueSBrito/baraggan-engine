"""Como resolver cada recusa: separa a causa da correção e completa a correção que a mensagem não traz.

A janela (`editor.Session.serve`) e o terminal (`change`) usam esta tabela. Quem escreve uma mensagem nova
prefere `structure.Invalid` ou a forma "causa. Correção."; a tabela é para as demais.
"""
import errno
from pathlib import Path
import re

from structure import Invalid


# Verbos que abrem a correção: "causa. Troque o nome."
_ORDERS = ('Abra|Acione|Acrescente|Ajuste|Apague|Arraste|Atualize|Aumente|Baixe|Clique|Coloque|Compile|Confira|Copie|'
           'Corrija|Crie|Defina|Deixe|Desfaça|Desmarque|Desvincule|Dê|Diga|Divida|Encerre|Escolha|Espere|Execute|'
           'Exporte|Feche|Grave|Importe|Inclua|Informe|Instale|Ligue|Marque|Mova|Mude|Ponha|Preencha|Prepare|Publique|'
           'Reabra|Reduza|Refaça|Reimporte|Reveja|Remova|Renomeie|Repita|Revise|Rode|Salve|Selecione|Solte|Suba|Tente|Tire|Traga|'
           'Troque|Una|Use|Veja|Vincule|Volte|Zere')
_ORDER = re.compile(rf'(?:(?<=[.!?…]) |\n|; |^)(?:Correção: )?(?P<fix>(?:[Pp]ara [^,.]+, )?(?:{_ORDERS}|{_ORDERS.lower()})\b.*)'
                    r'|(?<=[.!?…]) Correção: (?P<told>.*)', re.DOTALL)

_MODEL = 'Exporte o modelo de novo como glTF 2.0 binário (.glb), com a malha triangulada e as texturas embutidas, e importe outra vez.'
_FILE = 'O arquivo da cena foi editado por fora: corrija o campo citado nele ou volte à versão anterior e use Arquivo > Reabrir do disco.'
_CATALOG = 'Corrija a entrada citada em elenco.json, ou refaça o cadastro do personagem na Biblioteca, em Personagens.'
_CREATURE = 'Escolha a criatura na cena e refaça o campo citado no inspetor.'
_SPEECH = 'Selecione o NPC, abra Falas e refaça a fala: cada uma precisa de texto, e o título é livre.'
_ENGINE = 'É um arquivo da engine: reinstale-a ou volte à versão original dele.'
_NODE = 'Abra o blueprint, escolha o nó citado e '
_READY = 'Corrija o arquivo do pronto em engine/blueprints.'
_REBUILD = 'Execute ./engine/run project build e abra o editor de novo.'

# (padrão da mensagem, correção). Vale o primeiro que aparecer; `\1` repete o que o padrão capturou.
_RULES = [(re.compile(pattern), fix) for pattern, fix in (
    # Vínculos de blueprint.
    (r'não tem nó de evento', 'Abra o blueprint e acrescente um evento: é ele que diz quando a sequência começa.'),
    (r'reage a (.+?), e não a (.+)$', r'Vincule um blueprint feito para \2, ou abra este e troque o evento dele.'),
    (r'uma regra da cena só aceita eventos sem dono',
     'Vincule este blueprint ao objeto ou NPC a que ele reage, ou troque os eventos citados por eventos da cena.'),
    (r'grafo desconhecido|grafo inexistente|Grafo desconhecido', 'Escolha outro blueprint na seção Blueprint ou desvincule este.'),
    (r'informe todos e apenas os parâmetros do grafo', 'Selecione o dono do blueprint e, na seção Blueprint, escolha todas as referências e remova as que sobraram.'),
    (r'a referência deve apontar para|escolha uma referência da mesma residência',
     'Selecione o dono do blueprint e escolha a referência de novo na seção Blueprint; a lista só mostra o que serve.'),
    (r'variável inexistente ou não ajustável', 'Selecione o dono do blueprint e remova o ajuste que sobrou na seção Blueprint.'),
    (r'fala inexistente para', 'Escolha outra fala no nó, ou crie no NPC uma fala com esse título.'),
    (r'fala ambígua para', 'Dê um título diferente a cada fala do NPC e escolha a fala de novo no nó.'),
    (r'precisa de um blueprint com o evento', 'Vincule ao objeto ligado um blueprint com o evento Objeto ligado, ou ligue outro objeto.'),
    (r'ligação circular', 'Troque o objeto ligado em um dos blueprints, para o caminho não voltar ao começo.'),
    (r'a variável de partida .+ difere da de', 'Deixe iguais o tipo e o valor inicial dela nos dois blueprints, ou dê outro nome a uma delas.'),
    (r'entidade desconhecida', 'Ela saiu da cena ou mudou de nome: escolha outra na seção Blueprint, ou desvincule.'),
    # Dentro de um blueprint.
    (r'tipo de nó desconhecido|só existe no formato 2', 'Abra o blueprint e remova o nó citado, ou troque-o por um da lista atual.'),
    (r'ID de nó duplicado', _NODE + 'apague um dos dois com o mesmo ID; depois refaça as ligações dele.'),
    (r'variável inexistente|não usa variável', _NODE + 'escolha uma variável que exista na lista Variáveis.'),
    (r'operação inválida|não tem operação', _NODE + 'escolha a operação na lista dele.'),
    (r'parâmetro inexistente ou de tipo errado', _NODE + 'escolha uma referência do tipo da entrada, ou crie uma na lista de parâmetros.'),
    (r'entrada obrigatória vazia', _NODE + 'preencha essa entrada ou ligue um valor nela.'),
    (r'ciclo de valores', 'Abra o blueprint e desfaça uma das ligações entre os nós citados.'),
    (r'(pino inexistente|não recebe valor|nó inexistente|sentido errado|exec não liga a valor|tipos incompatíveis|'
     r'aresta duplicada|segunda ligação|esperados dois (pinos|IDs)|a aresta deve ligar|ligação deve ser)',
     'Abra o blueprint, remova a ligação citada no inspetor do nó e ligue de novo, de uma saída para uma entrada do mesmo tipo.'),
    (r'(pose|expressão|gesto|tipo de marca|parte do corpo|lado do corpo) inexistente|não aceita "', _NODE + 'escolha um valor da lista.'),
    (r'espera negativa|intervalo ≤ 0|força de queda fora|fora de \S+ a \S+$', _NODE + 'digite um valor dentro da faixa.'),
    (r'valor incompatível com o tipo|esperado um número$|NaN e infinito', _NODE + 'digite de novo o valor, do tipo que a entrada pede.'),
    (r'tipo de referência desconhecido|tipo desconhecido|esperado verdadeiro ou falso$|esperado "partida"|variável de partida não pode ser ajustável',
     'Abra o blueprint e refaça a variável ou o parâmetro citado, escolhendo o tipo na lista.'),
    (r'^(Catálogo de blueprints|gear\.inc|treatments\.inc|case_actions\.hpp|\S+: linha )|malformada: |esperada a lista de opções', _ENGINE),
    (r'versão desconhecida', 'Abra o projeto com a versão da engine que criou o blueprint, ou recrie o blueprint nesta.'),
    # Prontos.
    (r'o blueprint pronto ".+" reage a (.+)', r'Escolha na lista Usar pronto um que sirva a este dono; este é para \1.'),
    (r'Blueprint pronto desconhecido|Conjunto desconhecido', 'Escolha um da lista Usar pronto; no terminal, ./engine/run blueprint library list mostra todos.'),
    (r'objeto ou regra não encontrado', 'Selecione na cena o dono do blueprint e repita.'),
    (r'referência desconhecida: |ajuste desconhecido: ', 'Use só as referências e os ajustes do pronto: ./engine/run blueprint library show ID mostra quais são.'),
    (r'a casa já tem todos os blueprints', 'Nada a fazer: as regras já estão em Regras da cena, no inspetor da casa.'),
    (r'não veio da biblioteca', 'Escolha um blueprint que tenha entrado por Usar pronto; os outros não têm original para comparar.'),
    (r'\): use (de|no) ', 'Selecione o dono do blueprint e corrija o ajuste na seção Blueprint.'),
    (r'^(Blueprint pronto|Conjunto) |min deve ser menor que max|precisa de um objeto da cena e não entra num conjunto|'
     r'não está no conjunto|o evento espera|esperado um inteiro maior|esperado 1$|igual ao nome do arquivo|'
     r'variáveis ajustáveis do grafo|min e max só valem|fábrica fora da faixa|seção desconhecida|dono: esperado', _READY),
    (r'creatures[.:]', _CREATURE),
    # Elenco: antes das peças, porque os dois falam de nome, altura e raio.
    (r"^(Personagem|Modelo extra|Aparelho) '|^extras\[|moves_like|catálogo de personagens|Catálogo de personagens|"
     r"identificador (de personagem )?(duplicado|inválido)|personagem|deve ser (uma lista|um objeto)$|o catálogo deve ser|\"finishes\"|aparelho precisa de id", _CATALOG),
    # Peças, luzes, sons e objetos da cena.
    (r'escolha (um|uma) (objeto|NPC|som|regra|entidade|modelo) da casa atual',
     r'Selecione na cena \1 \2 desta casa e repita; se for de outra, abra a outra casa antes.'),
    (r'informe o nome da regra|nome de regra inválido', 'Selecione a regra em Regras da cena e escreva um nome.'),
    (r'informe o nome da propriedade|propriedade sem nome', 'Escreva um nome no campo da propriedade antes de acrescentar.'),
    (r'precisa de um número finito e diferente de zero', 'Digite um número na propriedade; para tirá-la, use Apagar.'),
    (r'propriedade em entidade inexistente|(som|aparelho|material acústico) (em|referencia) objeto inexistente|Aparelho referencia objeto inexistente',
     'A peça saiu da cena. Desfaça a remoção com Ctrl+Z, ou apague também o que dependia dela.'),
    (r'(NPC|objeto|som|luz|regra|instância|Aparelho) fora de casa jogável', 'Traga a peça para dentro de uma casa jogável ou marque o lote como jogável no Bairro.'),
    (r'máximo de 32 (sons|fontes de luz) por residência', r'Apague da casa os \1 que não fazem falta; cada casa aceita 32.'),
    (r'ID já usado por uma luz da planta', 'Dê outro nome à luz nova.'),
    (r'informe nome, posição e potência da luz', 'Selecione a luz e preencha nome, posição e potência no inspetor.'),
    (r'(nome|altura|raio|índice de voz|posição) d?e? ?(de )?(objeto|NPC|som|voz)? ?inválid|índice de voz inválido',
     'Selecione a peça e corrija o campo citado no inspetor.'),
    (r'modelo de NPC inválido', 'Selecione o NPC e escolha outro modelo em Aparência.'),
    (r'(fala|falas|categoria|categorias|uncategorized|legacy_order|voice_actor)\b.*(inválid|sem texto|sem nome|duplicada)|título de fala', _SPEECH),
    (r'Objeto não pode ser marcado como aparelho|Tipo de aparelho inválido|tipo de aparelho inválido',
     'Escolha um objeto da Biblioteca que esteja na casa e use tv, amplificador ou gravador.'),
    (r'(Categoria inválida|(Objeto|objeto) (inválido|inexistente) para)', 'Selecione na cena um objeto que você criou e repita.'),
    (r'metadados de importação inválidos|GLB local ausente', 'Importe o modelo de novo com o mesmo nome, em Arquivo > Importar modelo.'),
    (r'recurso ausente|componente de modelo inválido|confira a transformação|componente de luz inválido|esperado número finito|grip fora de',
     'Selecione a peça e corrija posição, giro, escala ou modelo no inspetor.'),
    (r'esperados 3 números finitos', 'Digite de novo os três valores da posição no inspetor.'),
    (r'modelo da planta inválido para remoção', 'Selecione um móvel ou aparelho; paredes, portas e escadas se apagam na Planta.'),
    (r'prefab vazio ou inválido|d[eo] prefab|no prefab', 'Apague o prefab na Biblioteca e salve-o de novo a partir da cena.'),
    (r'Esse prefab já existe', 'Dê outro nome ao prefab ou apague o antigo na Biblioteca.'),
    (r'(Bloco|Identificador|identificador|dados) d[eo]s? (?!espécie).+ inválidos?|Estrutura de biblioteca inválida|auto inválido', _FILE),
    # Planta, bairro e arquivo.
    (r'Cômodo inválido|nome único para o cômodo', 'Dê ao cômodo um nome que nenhum outro tenha, com até 47 letras.'),
    (r'a edição da planta não pode substituir o cômodo|Planta de edição inválida', 'Desfaça com Ctrl+Z e refaça a mudança na aba Planta.'),
    (r'antes de apagá-lo', 'Na aba Planta, apague ou mova as paredes, portas e escadas do cômodo; depois apague o cômodo.'),
    (r'portas articuladas; o máximo|mais de 30 portas', 'Na aba Planta, tire portas ou troque algumas por vãos abertos.'),
    (r'sons nas casas jogáveis; o máximo', 'Apague sons das casas do bairro até caber no limite.'),
    (r'metros? de largura|o máximo é .+ m\.$', 'Encurte a casa na aba Planta ou separe-a em dois lotes.'),
    (r'passa do limite de .+ colisores', 'Tire peças do lugar ou divida o bairro em dois.'),
    (r'materiais em uso; próximo|camadas distintas', 'Repita materiais já usados na casa em vez de acrescentar outros.'),
    (r'nome de ambiente muito longo', 'Encurte o nome do cômodo na aba Planta.'),
    (r'table, chair, rug e radiogram', 'Ponha na planta a peça que falta do conjunto, ou tire as outras três.'),
    (r'Nenhuma alteração', 'Mude algo antes de salvar.'),
    (r'sem revisão de autoria|não é uma planta nem um bairro', 'Abra em Arquivo > Projetos um projeto com uma planta ou um bairro válido.'),
    (r'não tem lotes|não tem bairro para abrir', 'Abra um bairro; uma planta sozinha só tem a casa dela.'),
    (r'^o arquivo não existe|: o arquivo não existe', 'Confira se o arquivo mudou de pasta, ou abra outro projeto em Arquivo > Projetos.'),
    (r'casa jogável não encontrada', 'Escolha outra casa na barra; esta saiu do bairro ou virou cenário.'),
    (r'só alcança o que foi salvo', 'Use Ctrl+Z para o que ainda não foi salvo.'),
    (r'a vista pedida não é|Comando da janela desconhecido|Operação .+ desconhecida|Alvo de importação desconhecido|sequência ordenada de impactos',
     'Feche o editor e abra de novo: a janela e a engine estão em versões diferentes.'),
    (r'(cabeçalho|base|tamanho).+VG10|cache inválido|pacote desconhecido|ambiente inexistente ou ambíguo|falha na preparação de luz|'
     r'sem restringir a iluminação|padrão procedural|arquivo incompleto', _REBUILD),
    (r'placas? por poste', 'Deixe uma ou duas placas em cada poste.'),
    (r'material arrancado ausente', _REBUILD),
    (r'Resposta do canal de desenvolvimento excede', 'Peça menos dados por vez no comando de desenvolvimento.'),
    (r'canal de desenvolvimento já pertence a outra sessão', 'Use a sessão que já está aberta ou feche-a antes de iniciar outra.'),
    # Ocorrências e espécies.
    (r'preparo ou uma exportação em andamento|verificação (ou um preparo para jogar )?em andamento', 'Espere terminar; o andamento aparece em Tarefas.'),
    (r'ocorrência já está aberta ou sendo aberta', 'Volte à janela da ocorrência; se estiver carregando, aguarde a abertura.'),
    (r'pedido de abertura não está', 'Confira as janelas abertas. Se a ocorrência não abriu, selecione-a e peça a abertura de novo.'),
    (r'já está aberta em outra janela', 'Feche a janela do teste antes de abrir outra.'),
    (r'Identificador de espécie inválido', 'Escolha a espécie na lista da aba Criaturas.'),
    (r'não confere com o arquivo|não é um JSON válido|JSON inválido',
     'Corrija o arquivo citado num editor de texto, ou volte à versão anterior dele.'),
    (r'A espécie .+ não existe', 'Escolha outra espécie, ou crie esta na aba Criaturas.'),
    (r'não encontrad[ao] no modelo do jogador', _REBUILD),
    (r'O nome precisa ter letras', 'Escreva um nome com pelo menos uma letra ou número.'),
    (r'Não é possível publicar', 'Na aba Criaturas, resolva cada item da lista "impede publicar".'),
    (r'(o modelo não tem malha|modelo sem malha|modelo sem triângulos|modelo sem superfícies|sem triângulos com área|modelo sem geometria)',
     'Exporte o modelo com a malha visível e triangulada, e importe outra vez.'),
    (r'o arquivo não tem animação|não existe no arquivo', 'Escolha um arquivo que tenha animação, ou exporte de novo com os clipes incluídos.'),
    (r'não move (nenhum osso|nada)', 'Escolha um clipe feito para este esqueleto, ou exporte a animação junto com o modelo.'),
    (r'passa de .+ segundos|dura .+ s; o limite', 'Corte o clipe no programa de animação e importe de novo.'),
    (r'mais de 255 ossos|vértices e o motor aceita|reduzir malha|LOD0|LOD1|formas \(', 'Simplifique o modelo: menos ossos, vértices ou formas; depois importe de novo.'),
    (r'precisa ser maior que zero', 'Digite um valor maior que zero.'),
    (r'cita (a malha|o osso)|não tem malha nem osso', 'Na aba Criaturas, etapa 2, marque de novo no modelo as partes citadas.'),
    # Esqueletos, vozes e movimento.
    (r'(esqueleto|vinculação inversa|escala não uniforme|rotação ou escala inválida no nó)',
     'Exporte o personagem com esqueleto humanoide completo, escala aplicada e pesos na malha; depois importe de novo.'),
    (r'gravação vazia|áudio vazio|formato de áudio|taxa de amostragem', 'Grave ou exporte o áudio de novo em WAV mono ou estéreo de 44,1 ou 48 kHz.'),
    (r'recorte fora do clipe', 'Ajuste o começo e o fim do recorte para dentro da duração do áudio.'),
    (r'falta a fonte|nome de efeito inválido|loop deve ser|trim_ms|ausente em licenses', 'Corrija a entrada do efeito em sons, com arquivo e licença que existam.'),
    (r'legenda longa demais|Texto longo demais', 'Encurte o texto ou divida a fala em duas.'),
    (r'catálogo de entrevistas|catálogo de falas|bloco studio inválido|studio\.npcs', 'Corrija interviews.json do projeto, ou volte à versão anterior dele.'),
    (r'Perfil de movimento|tabela de movimento|perfil de movimento padrão', 'Selecione o NPC e refaça o campo citado em Movimento.'),
    (r'base de movimento inválida|BVH fora do formato', _REBUILD),
    (r'Pacote excede', 'Tire do elenco personagens que o jogo não usa.'),
    (r'não foi possível ler o GLB', _MODEL),
    # Tarefas em segundo plano e cadastro de projetos.
    (r'^Cancelado', 'Repita a operação quando quiser.'),
    (r'compilar shaders', 'Corrija no arquivo .slang o erro citado e recompile.'),
    (r'cadastro|preferencias ausente|projetos não é uma lista|entrada de projeto', 'Apague o arquivo de cadastro citado e abra os projetos de novo pela pasta.'),
    # Validação genérica de um objeto da autoria.
    (r'esperado um objeto|campos esperados|esperado um ID|devem ser listas|esperado um texto|nome não vazio', _FILE),
    # Linha de comando.
    (r'^--|exige NOME=VALOR|exige --house|proposal: |--library|repetido: |não contém a ação|Casa desconhecida|vínculo desconhecido',
     'Confira os argumentos com --help e repita.'),
)]

# Módulos em que toda recusa é do mesmo arquivo: valem antes das regras.
_FILES = {
    'species_schema': 'Abra a espécie na aba Criaturas e refaça o campo citado.',
    'actor_motion': 'Exporte de novo o clipe citado e prepare o elenco outra vez, na Biblioteca, em Personagens.',
    'unity_finishes': _REBUILD, 'scans': _REBUILD, 'play': _REBUILD,
}
# Quando nenhuma regra serve, o módulo que recusou ainda diz de que arquivo se trata.
_ORIGINS = {
    'library': _MODEL, 'models': _MODEL, 'species_mesh': _MODEL, 'actors': _MODEL,
    'bake': 'Se a recusa cita um modelo, exporte-o de novo como .glb com as texturas embutidas; se não, execute ./engine/run project build.',
    'voices': 'Grave ou exporte de novo o áudio citado, em WAV.',
}
GENERIC = 'Desfaça a última mudança com Ctrl+Z e tente de novo.'
_BROKEN = 'É um defeito da engine: desfaça a última mudança com Ctrl+Z e guarde este texto para relatar.'
_SYSTEM = {
    errno.ENOENT: ('O arquivo {} não existe', 'Confira se ele mudou de nome ou de pasta e repita.'),
    errno.EACCES: ('Sem permissão para usar {}', 'Libere a leitura e a escrita do arquivo e da pasta dele e repita.'),
    errno.EROFS: ('{} está num disco só de leitura', 'Copie o projeto para uma pasta em que você possa gravar.'),
    errno.ENOSPC: ('Não há espaço em disco para gravar {}', 'Libere espaço e repita.'),
}


class Refused(ValueError):
    """Falha que veio de outro processo, já com a causa e a correção."""

    def __init__(self, cause, fix):
        self.told = cause, fix
        super().__init__(f'{cause} {fix}'.rstrip())


def _order(text):
    found = _ORDER.search(text)
    # Uma ordem dentro de parênteses é parte da causa: "tipo inválido (veio x; use y)".
    return None if found and text.count('(', 0, found.start()) > text.count(')', 0, found.start()) else found


def split(text):
    """(causa, correção) de um texto na forma "causa. Correção."; correção vazia se o texto não traz uma ou já é uma ordem."""
    found = _order(text)
    if not found or not found.start():
        return text, ''
    fix = found['fix'] or found['told']
    return text[:found.start()].rstrip(' ;'), fix[:1].upper() + fix[1:]


def ordered(text):
    """Se o texto já diz o que fazer."""
    return _order(text) is not None


def specific(text, origin=''):
    """Correção que a tabela dá a `text`, recusado pelo módulo `origin`; vazia se só restar a genérica."""
    if origin in _FILES:
        return _FILES[origin]
    for pattern, fix in _RULES:
        if found := pattern.search(text):
            return found.expand(fix) if '\\' in fix else fix
    return _ORIGINS.get(origin, '')


def _closed(text):
    return text if text[-1:] in '.!?…' else f'{text}.'


def _origin(error):
    """Módulo desta pasta em que a recusa nasceu."""
    name, trace = '', error.__traceback__
    while trace:
        path = Path(trace.tb_frame.f_code.co_filename)
        if path.parent == Path(__file__).parent:
            name = path.stem
        trace = trace.tb_next
    return name


def explain(error):
    """(causa, correção) de qualquer falha, prontas para mostrar. A correção é vazia se a causa já é uma ordem."""
    root = error
    while root.__cause__ is not None and not isinstance(root, Invalid):
        root = root.__cause__
    if isinstance(root, Refused):
        return root.told
    text = str(error).strip()
    if isinstance(root, Invalid):
        fix = root.detail['fix']
        return _closed(text.removesuffix(fix).rstrip(' .') or text), _closed(fix)
    if isinstance(error, OSError) and error.errno in _SYSTEM:
        cause, fix = _SYSTEM[error.errno]
        return _closed(cause.format(Path(error.filename).name if error.filename else 'o arquivo')), fix
    if not isinstance(error, (ValueError, OSError, RuntimeError)):
        return f'Falha interna: {type(error).__name__} {text}'.rstrip() + '.', _BROKEN
    cause, fix = split(text)
    if not fix and not ordered(text):
        fix = specific(text, _origin(root)) or GENERIC
    return _closed(cause), fix and _closed(fix)
