VENN_BLUEPRINT_NODE("acao.pedida", "Ação pedida", "Eventos", event, "", "acao:text!,grupo:text,alcance:number,prioridade:number|saida:exec,alvo:alvo",
    "Começa quando o jogador pede a ação com um alvo do grupo na mira. Sem grupo, ou com ele vazio, vale em qualquer lugar. Só a regra de maior prioridade recebe. Acima de 100, vem antes do uso normal da casa.")
VENN_BLUEPRINT_PIN("acao.pedida", "acao", "ações")
VENN_BLUEPRINT_PIN("acao.pedida", "alcance", "0..1000")
VENN_BLUEPRINT_PIN("acao.pedida", "prioridade", "-1000..1000")
VENN_BLUEPRINT_NODE("acao.passar", "Passar a ação adiante", "Eventos", action, "cena", "entrada:exec|",
    "Devolve a ação pedida para a próxima regra, quando esta não serve agora.")
VENN_BLUEPRINT_NODE("acao.segurar", "Segurar ação", "Fluxo", flow, "", "entrada:exec,acao:text!,segundos:number!,alvo:alvo,alcance:number|completa:exec,interrompida:exec",
    "Espera o jogador manter a ação segurada pelo tempo escolhido, sem sair do alcance do alvo.")
VENN_BLUEPRINT_PIN("acao.segurar", "acao", "ações")
VENN_BLUEPRINT_PIN("acao.segurar", "segundos", "0..600")
VENN_BLUEPRINT_PIN("acao.segurar", "alcance", "0..1000")
VENN_BLUEPRINT_NODE("evento.emitir", "Emitir evento", "Eventos", action, "cena", "entrada:exec,nome:text!,alvo:alvo,valor:number|saida:exec",
    "Avisa todos os blueprints que ouvem este nome.")
VENN_BLUEPRINT_NODE("evento.recebido", "Evento recebido", "Eventos", event, "", "nome:text!|saida:exec,alvo:alvo,valor:number",
    "Começa quando algum blueprint emite o evento com este nome.")
VENN_BLUEPRINT_NODE("evento.entrou", "Entrou na área", "Eventos", event, "", "centro:alvo!,raio:number!,grupo:text!|saida:exec,quem:alvo",
    "Começa quando alguém do grupo entra no raio, em metros. Só repete depois que sai e volta.")
VENN_BLUEPRINT_PIN("evento.entrou", "raio", "0..1000")
VENN_BLUEPRINT_NODE("fluxo.para_cada", "Para cada", "Fluxo", flow, "", "entrada:exec,grupo:text!,centro:alvo,raio:number|corpo:exec,fim:exec,alvo:alvo",
    "Executa o corpo para cada elemento do grupo, do mais perto ao mais longe, e depois segue por fim.")
VENN_BLUEPRINT_PIN("fluxo.para_cada", "raio", "0..1000")
VENN_BLUEPRINT_NODE("relogio.chegou", "Chegou a hora", "Relógio", event, "", "hora:number!|saida:exec",
    "Começa todo dia quando o relógio do jogo passa da hora, em segundos desde a meia-noite.")
VENN_BLUEPRINT_PIN("relogio.chegou", "hora", "0..86399")
VENN_BLUEPRINT_NODE("mira.alvo", "Alvo na mira", "Mira", value, "", "alcance:number!,grupo:text,angulo:number|achou:bool,alvo:alvo,metros:number",
    "Informa o que está no centro da visão, até o alcance em metros. Com o ângulo, vale do grupo o mais perto que o jogador vê dentro dele.")
VENN_BLUEPRINT_PIN("mira.alvo", "angulo", "0..360")
VENN_BLUEPRINT_PIN("mira.alvo", "alcance", "0..1000")
VENN_BLUEPRINT_NODE("mira.mudou", "Mira mudou", "Mira", event, "", "alcance:number!,grupo:text,angulo:number|saida:exec,achou:bool,alvo:alvo",
    "Começa quando a mira entra ou sai de um alvo do grupo. Com o ângulo, vale o mais perto que o jogador vê dentro dele, até um ponto sem volume.")
VENN_BLUEPRINT_PIN("mira.mudou", "angulo", "0..360")
VENN_BLUEPRINT_PIN("mira.mudou", "alcance", "0..1000")
VENN_BLUEPRINT_NODE("mira.superficie", "Superfície na mira", "Mira", value, "", "alcance:number!|achou:bool,ponto:alvo,parede:bool",
    "Informa o ponto da parede, do piso ou do móvel no centro da visão.")
VENN_BLUEPRINT_PIN("mira.superficie", "alcance", "0..1000")
VENN_BLUEPRINT_NODE("jogador.quem", "Jogador", "Jogador", value, "", "|jogador:alvo",
    "Informa quem está sendo jogado, como alvo.")
VENN_BLUEPRINT_NODE("alvo.igual", "Mesmo alvo", "Alvos", value, "", "a:alvo!,b:alvo!|resultado:bool",
    "Responde sim quando os dois alvos são a mesma coisa.")
VENN_BLUEPRINT_NODE("alvo.do_grupo", "Alvo é do grupo", "Alvos", value, "", "alvo:alvo!,grupo:text!|resultado:bool",
    "Responde sim quando o alvo pertence ao grupo.")
VENN_BLUEPRINT_NODE("alvo.nome", "Nome do alvo", "Alvos", value, "", "alvo:alvo!|nome:text",
    "Informa o nome do alvo como aparece para o jogador.")
VENN_BLUEPRINT_NODE("alvo.descricao", "Descrição do alvo", "Alvos", value, "", "alvo:alvo!|id:text,texto:text",
    "Informa o ID do alvo e o que o caderno anota dele: o nome e, se houver, o que se descobre ali.")
VENN_BLUEPRINT_NODE("alvo.distancia", "Distância entre alvos", "Alvos", value, "", "a:alvo!,b:alvo!|metros:number",
    "Informa a distância entre os dois alvos, em metros.")
VENN_BLUEPRINT_NODE("alvo.ve", "Alvo vê", "Alvos", value, "", "de:alvo!,ate:alvo!,alcance:number!,angulo:number|resultado:bool",
    "Responde sim quando nada tapa a visão entre os dois, dentro do alcance e do ângulo à frente.")
VENN_BLUEPRINT_PIN("alvo.ve", "alcance", "0..1000")
VENN_BLUEPRINT_PIN("alvo.ve", "angulo", "0..360")
VENN_BLUEPRINT_NODE("alvo.escolher", "Escolher alvo", "Alvos", value, "", "grupo:text!,perto_de:alvo!,longe_de:alvo,alcance:number|achou:bool,alvo:alvo",
    "Escolhe no grupo o alvo alcançável mais perto do primeiro e, se informado, mais longe do segundo.")
VENN_BLUEPRINT_PIN("alvo.escolher", "alcance", "0..1000")
VENN_BLUEPRINT_NODE("alvo.valor", "Valor do alvo", "Alvos", value, "", "alvo:alvo!,nome:text!|valor:number",
    "Informa o número guardado no alvo com este nome. Sem nada guardado, zero.")
VENN_BLUEPRINT_NODE("alvo.gravar", "Gravar no alvo", "Alvos", flow, "", "entrada:exec,alvo:alvo!,nome:text!,valor:number!|saida:exec",
    "Guarda um número no alvo. Diferente de zero, o nome também vale como grupo.")
VENN_BLUEPRINT_NODE("alvo.prazo", "Contar prazo", "Alvos", flow, "", "entrada:exec,alvo:alvo!,nome:text!,segundos:number!,pelo_relogio:bool|saida:exec",
    "Começa a contar um prazo para o alvo. O mesmo nome recomeça a conta, e zero a cancela.")
VENN_BLUEPRINT_PIN("alvo.prazo", "segundos", "0..31536000")
VENN_BLUEPRINT_NODE("alvo.venceu", "Prazo venceu", "Alvos", event, "", "nome:text!|saida:exec,alvo:alvo",
    "Começa quando o prazo com este nome termina.")
VENN_BLUEPRINT_NODE("alvo.mostrar", "Mostrar ou esconder", "Alvos", action, "cena", "entrada:exec,alvo:alvo!,visivel:bool!|saida:exec",
    "Mostra ou esconde o alvo. Escondido, ele também não bloqueia nem responde.")
VENN_BLUEPRINT_NODE("alvo.pulsar", "Pulsar", "Alvos", action, "cena", "entrada:exec,alvo:alvo!,amplitude:number!,segundos:number!|saida:exec",
    "Faz uma peça da Biblioteca crescer e voltar sem parar, como quem respira. A amplitude é a parte do tamanho que ela ganha; zero para.")
VENN_BLUEPRINT_PIN("alvo.pulsar", "amplitude", "0..0.5")
VENN_BLUEPRINT_PIN("alvo.pulsar", "segundos", "0.2..60")
VENN_BLUEPRINT_NODE("alvo.mover", "Mover para", "Alvos", action, "cena", "entrada:exec,alvo:alvo!,para:alvo!|saida:exec",
    "Põe o alvo no lugar escolhido de uma vez, no piso mais próximo.")
VENN_BLUEPRINT_NODE("alvo.dono", "Dono do blueprint", "Alvos", value, "", "|dono:alvo",
    "Informa o objeto, o interruptor ou o NPC que usa este blueprint. Numa regra da cena, que não é de ninguém, para com erro.")
VENN_BLUEPRINT_NODE("valor.calcular", "Calcular", "Valores", value, "", "a:number!,b:number!|resultado:number",
    "Faz a conta escolhida com a e b: menos, vezes, dividido, menor ou maior.")
VENN_BLUEPRINT_PIN("valor.calcular", "operacao", "opções: menos, vezes, dividido, menor, maior")
VENN_BLUEPRINT_NODE("valor.texto", "Montar texto", "Valores", value, "", "modelo:text!,a:text,n:number,b:text|texto:text",
    "Troca {a} e {b} no modelo pelos textos e {n} pelo número.")
VENN_BLUEPRINT_NODE("tela.dica", "Mostrar dica", "Tela", action, "cena", "entrada:exec,texto:text!|saida:exec",
    "Mostra a dica de uso no centro da tela. Texto vazio tira a que este blueprint mostrou.")
