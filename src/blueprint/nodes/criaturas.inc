VENN_BLUEPRINT_NODE("criatura.fez", "Criatura fez", "Criaturas", event, "", "o_que:text!|saida:exec,criatura:alvo,alvo:alvo,valor:number,nome:text,ponto:alvo",
    "Começa quando uma criatura faz o que foi escolhido: vai atacar, acertou, bateu na casa, perdeu parte, mudou de forma, quer comer, deixou rastro, escapou ou morreu.")
VENN_BLUEPRINT_PIN("criatura.fez", "o_que", "opções: vai atacar, acertou, bateu na casa, perdeu parte, mudou de forma, quer comer, deixou rastro, escapou, morreu")
VENN_BLUEPRINT_NODE("criatura.percebeu", "Criatura percebeu", "Criaturas", event, "", "sentido:text|saida:exec,criatura:alvo,alvo:alvo,intensidade:number,ponto:alvo,viu_jogador:bool",
    "Começa quando uma criatura percebe uma pista. Ponto e alvo são o ponto copiado naquele instante; viu_jogador é verdadeiro só quando reconhece o jogador à vista.")
VENN_BLUEPRINT_PIN("criatura.percebeu", "sentido", "opções: visao, audicao, olfato, vibracao, temperatura, campo_eletrico, respiracao, batimentos, ar, agua, memorias, emocoes, pensamentos")
VENN_BLUEPRINT_NODE("criatura.estado", "Estado da criatura", "Criaturas", value, "", "criatura:alvo!|viva:bool,visivel:bool,vida:number,fazendo:text",
    "Informa se a criatura vive e está visível, quanta vida tem e o que faz agora. A criatura do elenco só informa viva e visível.")
VENN_BLUEPRINT_NODE("criatura.ferir", "Ferir criatura", "Criaturas", action, "cena", "entrada:exec,criatura:alvo!,dano:number!,agente:text!,parte:text|saida:exec",
    "Fere a criatura com o agente escolhido. A ficha dela decide quanto cada parte resiste. Para a criatura do elenco, segue sem efeito.")
VENN_BLUEPRINT_PIN("criatura.ferir", "dano", "0..1000")
VENN_BLUEPRINT_PIN("criatura.ferir", "agente", "opções: tiro, luz, sol, fogo, som, frio")
VENN_BLUEPRINT_NODE("criatura.prender", "Prender criatura", "Criaturas", action, "cena", "entrada:exec,criatura:alvo!,segundos:number!|saida:exec",
    "Segura a criatura no lugar pelos segundos do jogo. Para a criatura do elenco, segue sem efeito.")
VENN_BLUEPRINT_PIN("criatura.prender", "segundos", "0..3600")
VENN_BLUEPRINT_NODE("criatura.expor", "Expor parte", "Criaturas", action, "cena", "entrada:exec,criatura:alvo!,parte:text!,segundos:number!|saida:exec",
    "Deixa a parte da criatura vulnerável por um tempo. Para a criatura do elenco, segue sem efeito.")
VENN_BLUEPRINT_PIN("criatura.expor", "segundos", "0..3600")
VENN_BLUEPRINT_NODE("criatura.ir", "Mandar criatura", "Criaturas", action, "cena", "entrada:exec,criatura:alvo!,modo:text!,para:alvo!|saida:exec",
    "A criatura foge para o alvo, vai investigar o alvo, volta a ele ou é lançada para longe dele. Para a criatura do elenco, segue sem efeito.")
VENN_BLUEPRINT_PIN("criatura.ir", "modo", "opções: fugir, investigar, voltar, lançar")
VENN_BLUEPRINT_NODE("criatura.hospedar", "Ligar a hospedeiro", "Criaturas", action, "cena", "entrada:exec,criatura:alvo!,ligada:bool!,hospedeiro:alvo|saida:exec",
    "Abriga a criatura no hospedeiro ou a separa dele. Para a criatura do elenco, segue sem efeito.")
VENN_BLUEPRINT_NODE("criatura.alimentar", "Alimentar criatura", "Criaturas", action, "cena", "entrada:exec,criatura:alvo!,alimento:text!,quantidade:number!|saida:exec",
    "Dá o alimento à criatura. Pode começar uma mutação da ficha. Para a criatura do elenco, segue sem efeito.")
VENN_BLUEPRINT_PIN("criatura.alimentar", "quantidade", "0..1000")
