VENN_BLUEPRINT_NODE("pessoa.mudar", "Mudar estado da pessoa", "Pessoas", action, "npc", "entrada:exec,pessoa:alvo!,estado:text!,causa:text|saida:exec",
    "Deixa a pessoa saudável, ferida, crítica, estável ou morta, com o corpo e as marcas da causa.")
VENN_BLUEPRINT_PIN("pessoa.mudar", "estado", "opções: saudavel, ferida, critica, estavel, morta")
VENN_BLUEPRINT_PIN("pessoa.mudar", "causa", "opções: golpe, tiro, queda, desabamento, criatura")
VENN_BLUEPRINT_NODE("pessoa.mudou", "Pessoa mudou de estado", "Pessoas", event, "", "|saida:exec,pessoa:alvo,estado:text,causa:text",
    "Começa quando o estado de uma pessoa muda.")
VENN_BLUEPRINT_NODE("pessoa.estado", "Estado da pessoa", "Pessoas", value, "", "pessoa:alvo!|estado:text,viva:bool,anda:bool,soterrada:bool,curativo:bool",
    "Informa o estado da pessoa e se ela vive, anda, está sob escombros e tem curativo.")
VENN_BLUEPRINT_NODE("pessoa.soterrar", "Soterrar pessoa", "Pessoas", action, "npc", "entrada:exec,pessoa:alvo!,soterrada:bool!|saida:exec",
    "Põe a pessoa sob os escombros ou a tira de lá.")
VENN_BLUEPRINT_NODE("pessoa.curativo", "Pôr curativo", "Pessoas", action, "npc", "entrada:exec,pessoa:alvo!,posto:bool!|saida:exec",
    "Cobre o ferimento da pessoa com um curativo, ou tira o que ela tem. Não muda o estado dela.")
VENN_BLUEPRINT_NODE("pessoa.socorrer", "Socorrer pessoa", "Pessoas", action, "npc", "entrada:exec,pessoa:alvo!,acao:text!,segundos:number!,alcance:number|completa:exec,interrompida:exec",
    "O jogador segura a ação com a pessoa à frente pelo tempo escolhido. Solta antes do fim, segue por interrompida, e o tempo já contado vale para a próxima vez.")
VENN_BLUEPRINT_PIN("pessoa.socorrer", "acao", "ações")
VENN_BLUEPRINT_PIN("pessoa.socorrer", "segundos", "0..600")
VENN_BLUEPRINT_PIN("pessoa.socorrer", "alcance", "0..10")
VENN_BLUEPRINT_NODE("pessoa.carregar", "Carregar pessoa", "Pessoas", action, "npc", "entrada:exec,pessoa:alvo!|feito:exec,recusado:exec",
    "O jogador põe a pessoa no ombro. Soterrada, com outra já no ombro ou sem saber carregar, segue por recusado.")
VENN_BLUEPRINT_NODE("pessoa.acomodar", "Acomodar pessoa", "Pessoas", action, "cena", "entrada:exec,em:alvo!|feito:exec,recusado:exec",
    "Põe quem o jogador carrega no móvel ou no piso escolhido. Longe demais ou com o móvel ocupado, segue por recusado.")
VENN_BLUEPRINT_NODE("pessoa.carregada", "Pessoa carregada", "Pessoas", value, "", "|carregando:bool,pessoa:alvo",
    "Informa se o jogador carrega alguém e quem é.")
VENN_BLUEPRINT_NODE("npc.percebeu", "NPC percebeu", "NPCs", event, "", "sentido:text,grupo:text|saida:exec,npc:alvo,alvo:alvo,intensidade:number",
    "Começa quando um NPC vê, a até 12 m, ou ouve alguém do grupo. Só repete depois de 10 s sem perceber. A intensidade vai de 0 a 1.")
VENN_BLUEPRINT_PIN("npc.percebeu", "sentido", "opções: visao, audicao")
VENN_BLUEPRINT_NODE("ia.percebeu", "IA percebeu", "NPCs", event, "", "estimulo:text|saida:exec,npc:alvo,ponto:alvo,sentido:text,tipo:text,confianca:number",
    "Sinaliza uma percepção nova; o ponto não segue a fonte e nenhuma identidade é retornada.")
VENN_BLUEPRINT_PIN("ia.percebeu", "estimulo", "opções: pedido_ajuda, ruido")
VENN_BLUEPRINT_NODE("ia.decidiu", "IA decidiu", "NPCs", event, "", "regra:text|saida:exec,npc:text,intencao:text",
    "Dispara quando o NPC começa uma intenção nova, sem origem ou posição da pista.")
VENN_BLUEPRINT_NODE("jogador.ferir", "Ferir jogador", "Jogador", action, "cena", "entrada:exec,perda:number!,gravidade:number!,sangramento:number,ponto:alvo,regiao:text|saida:exec",
    "Tira vida do jogador e abre uma ferida, de 0, leve, a 3, crítica, na região escolhida ou na mais perto do ponto.")
VENN_BLUEPRINT_PIN("jogador.ferir", "perda", "0..100")
VENN_BLUEPRINT_PIN("jogador.ferir", "gravidade", "0..3")
VENN_BLUEPRINT_PIN("jogador.ferir", "sangramento", "0..3")
VENN_BLUEPRINT_PIN("jogador.ferir", "regiao", "opções: braco_esquerdo, braco_direito, perna_esquerda, perna_direita, costelas")
VENN_BLUEPRINT_NODE("jogador.ferido", "Jogador ferido", "Jogador", event, "", "|saida:exec,regiao:text,gravidade:number",
    "Começa quando o jogador ganha uma ferida.")
VENN_BLUEPRINT_NODE("jogador.saude", "Saúde do jogador", "Jogador", value, "", "|vida:number,folego:number,sangramento:number,feridas:number,cuidando:bool",
    "Informa a vida de 0 a 100, o fôlego de 0 a 1, o sangramento e quantas feridas estão abertas.")
VENN_BLUEPRINT_NODE("jogador.curar", "Mudar vida e fôlego", "Jogador", action, "cena", "entrada:exec,vida:number,folego:number,fechar_feridas:bool|saida:exec",
    "Soma vida e fôlego ao jogador e, se pedido, fecha as feridas.")
VENN_BLUEPRINT_PIN("jogador.curar", "vida", "-100..100")
VENN_BLUEPRINT_PIN("jogador.curar", "folego", "-1..1")
VENN_BLUEPRINT_NODE("jogador.prender", "Prender jogador", "Jogador", action, "cena", "entrada:exec,preso:bool!|saida:exec",
    "Impede o jogador de andar e usar as mãos, ou o solta. Segurar uma ação já pedida continua valendo.")
VENN_BLUEPRINT_NODE("jogador.derrotado", "Jogador derrotado", "Jogador", event, "", "|saida:exec",
    "Começa quando a vida do jogador acaba.")
VENN_BLUEPRINT_NODE("jogador.soterrar", "Soterrar jogador", "Jogador", action, "cena", "entrada:exec,soterrado:bool!,acao:text!,segundos:number!|saida:exec",
    "Põe o jogador sob escombros até ele somar o tempo segurando a ação, ou o tira de lá. Cavar cansa: sem fôlego ele para, e as feridas o atrasam.")
VENN_BLUEPRINT_PIN("jogador.soterrar", "acao", "ações")
VENN_BLUEPRINT_PIN("jogador.soterrar", "segundos", "1..600")
VENN_BLUEPRINT_NODE("jogador.livre", "Jogador saiu dos escombros", "Jogador", event, "", "|saida:exec",
    "Começa quando o jogador termina de cavar e sai dos escombros.")
