VENN_BLUEPRINT_NODE("porta.mudou", "Porta mudou", "Portas", event, "", "|saida:exec,porta:alvo,aberta:bool",
    "Começa quando uma porta abre ou encosta.")
VENN_BLUEPRINT_NODE("porta.travada", "Porta trancada", "Portas", event, "", "|saida:exec,porta:alvo",
    "Começa quando o jogador tenta abrir uma porta trancada.")
VENN_BLUEPRINT_NODE("porta.atravessou", "Porta atravessada", "Portas", event, "", "|saida:exec,porta:alvo,dentro:bool",
    "Começa quando o jogador passa por uma porta e se afasta dela, e diz se ele ficou dentro de casa.")
VENN_BLUEPRINT_NODE("porta.abrir", "Abrir ou fechar porta", "Portas", action, "door", "entrada:exec,porta:alvo!,aberta:bool!|saida:exec",
    "Abre ou fecha a porta. Trancada, ela não abre.")
VENN_BLUEPRINT_NODE("porta.trancar", "Trancar porta", "Portas", action, "door", "entrada:exec,porta:alvo!,trancada:bool!|saida:exec",
    "Tranca ou destranca a porta para o jogador e para os NPCs. Aberta, ela ainda fecha, e só então não abre mais.")
VENN_BLUEPRINT_NODE("porta.vedar", "Vedar fresta", "Portas", action, "door", "entrada:exec,porta:alvo!,vedada:bool!|saida:exec",
    "Fecha a fresta da porta para quem passa por frestas. A vedação sai quando a porta abre.")
VENN_BLUEPRINT_NODE("porta.estado", "Estado da porta", "Portas", value, "", "porta:alvo!|aberta:bool,encostada:bool,trancada:bool,vedada:bool",
    "Informa se a porta está aberta, encostada, trancada e vedada.")
VENN_BLUEPRINT_NODE("movel.segurar", "Arrastar móvel", "Objetos", action, "asset", "entrada:exec,movel:alvo!,velocidade:number!|saida:exec",
    "O jogador passa a arrastar o móvel, na velocidade em metros por segundo. Só vale para um móvel com colisão que está no mesmo piso que ele.")
VENN_BLUEPRINT_PIN("movel.segurar", "velocidade", "0.05..3")
VENN_BLUEPRINT_NODE("movel.soltar", "Soltar móvel", "Objetos", action, "cena", "entrada:exec|saida:exec",
    "O jogador larga o móvel que arrasta.")
VENN_BLUEPRINT_NODE("objeto.examinar", "Examinar objeto", "Objetos", action, "asset", "entrada:exec,objeto:alvo!,nota:text!|saida:exec",
    "Aproxima a visão do objeto e mostra a nota até o jogador voltar. O blueprint segue sem esperar.")
VENN_BLUEPRINT_NODE("casa.golpear", "Golpear estrutura", "Casa", action, "cena", "entrada:exec,ponto:alvo!,forca:number!,raio:number!,quem:alvo|saida:exec",
    "Golpeia a parede ou o piso mais perto do ponto, a até 60 cm; longe deles, nada acontece. A força vai de 1 a 5, e o raio é em metros. Sem quem, foi o jogador.")
VENN_BLUEPRINT_PIN("casa.golpear", "forca", "1..5")
VENN_BLUEPRINT_PIN("casa.golpear", "raio", "0.2..1.5")
VENN_BLUEPRINT_NODE("casa.golpeada", "Estrutura golpeada", "Casa", event, "", "|saida:exec,ponto:alvo,quem:alvo,forca:number,abriu:bool",
    "Começa depois de um golpe na estrutura, com quem bateu e se abriu um rombo.")
VENN_BLUEPRINT_NODE("escombro.retirar", "Retirar escombro", "Casa", action, "cena", "entrada:exec,alcance:number!|retirou:exec,nada:exec",
    "Retira o escombro parado que está na mira.")
VENN_BLUEPRINT_PIN("escombro.retirar", "alcance", "0.1..10")
VENN_BLUEPRINT_NODE("jogador.sentar", "Sentar jogador", "Jogador", action, "cena", "entrada:exec,assento:alvo!,altura:number|saida:exec",
    "Põe o jogador no assento, sem andar, com os olhos na altura escolhida, em metros acima da base dele. Sem altura, 1,2 m.")
VENN_BLUEPRINT_PIN("jogador.sentar", "altura", "0.3..3")
VENN_BLUEPRINT_NODE("jogador.levantar", "Levantar jogador", "Jogador", action, "cena", "entrada:exec,ponto:alvo!|saida:exec",
    "Tira o jogador do assento e o põe de pé no ponto.")
VENN_BLUEPRINT_NODE("jogador.sentado", "Jogador sentado", "Jogador", value, "", "|resultado:bool,assento:alvo",
    "Informa se o jogador está sentado e onde.")
VENN_BLUEPRINT_NODE("jogador.pode", "Jogador pode usar", "Jogador", value, "", "item:text!|resultado:bool",
    "Informa se o personagem jogado sabe carregar este equipamento. Item criado no projeto, todos sabem.")
VENN_BLUEPRINT_NODE("jogador.lanterna", "Lanterna do jogador", "Jogador", action, "cena", "entrada:exec,ligada:bool!|saida:exec",
    "Acende ou apaga a lanterna do jogador.")
VENN_BLUEPRINT_NODE("jogador.lanterna_acesa", "Lanterna acesa", "Jogador", value, "", "|resultado:bool",
    "Informa se a lanterna do jogador está acesa.")
VENN_BLUEPRINT_NODE("jogador.usar_mao", "Usar a mão", "Jogador", action, "cena", "entrada:exec,alvo:alvo!,gesto:text!,altura:number|saida:exec",
    "O jogador leva a mão ao alvo e pega, aperta ou segura. A altura sobe a mão na porta, em metros. Só o gesto: o blueprint segue sem esperar.")
VENN_BLUEPRINT_PIN("jogador.usar_mao", "gesto", "opções: pegar, apertar, segurar")
VENN_BLUEPRINT_PIN("jogador.usar_mao", "altura", "0..2")
