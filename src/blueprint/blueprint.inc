// Catálogo único de nós: lido por scene/blueprint.py e por blueprint_program.cpp.
// VENN_BLUEPRINT_NODE(id, título, grupo, tipo, alvo, pinos,
//     descrição)
// tipo: event, action, flow ou value. Alvo: entidade que dispara o evento ou recebe a ação.
// Pinos: "entradas|saídas"; cada pino é "nome:tipo", com "!" quando obrigatório.
// Descrição: o que o nó faz, em uma ou duas frases, para quem monta o quadro.
// Tipos de pino: exec, number, bool, text, variavel, light, asset, npc, lugar, alvo. Até duas saídas exec por nó.
// VENN_BLUEPRINT_PIN(nó, pino, regra), ao lado do nó: "opções: a, b", "0..300" ou "ações" (os IDs das ações do jogador).
//     O pino `operacao` vale para o campo `operacao` do nó.
// Nós de cada domínio ficam em nodes/<domínio>.inc, no mesmo formato, com a função registrada no .cpp ao lado e o
// domínio listado em nodes.inc e nodes/all.hpp.
VENN_BLUEPRINT_NODE("interruptor.acionado", "Interruptor acionado", "Eventos", event, "switch", "|saida:exec",
    "Começa quando o jogador aciona o interruptor que usa este blueprint.")
VENN_BLUEPRINT_NODE("objeto.acionado", "Objeto acionado", "Eventos", event, "asset", "|saida:exec",
    "Começa quando o jogador aciona o objeto que usa este blueprint.")
VENN_BLUEPRINT_NODE("objeto.ligado", "Objeto ligado", "Eventos", event, "asset", "|saida:exec",
    "Começa quando outro objeto liga este com o nó Ligar objeto.")
VENN_BLUEPRINT_NODE("evento.inicio", "Ao iniciar", "Eventos", event, "", "|saida:exec",
    "Começa uma só vez, assim que a casa abre no jogo.")
VENN_BLUEPRINT_NODE("evento.intervalo", "A cada intervalo", "Eventos", event, "", "segundos:number!,pelo_relogio:bool|saida:exec",
    "Começa de novo a cada intervalo, em segundos. Pelo relógio, conta o tempo do jogo, que pode correr mais rápido. Se a vez anterior ainda estiver esperando, esta é pulada.")
VENN_BLUEPRINT_NODE("npc.acionado", "NPC acionado", "NPCs", event, "npc", "|saida:exec",
    "Começa quando o jogador aciona o NPC que usa este blueprint.")
VENN_BLUEPRINT_NODE("npc.perto", "Jogador perto do NPC", "NPCs", event, "npc", "distancia:number!|saida:exec",
    "Começa quando o jogador entra na distância, em metros. Só repete depois que ele sai e volta.")
VENN_BLUEPRINT_NODE("npc.chegou", "NPC chegou", "NPCs", event, "npc", "|saida:exec",
    "Começa quando o NPC que usa este blueprint chega ao destino de NPC andar até.")
VENN_BLUEPRINT_NODE("npc.andar", "NPC andar até", "NPCs", action, "npc", "entrada:exec,npc:npc!,destino:lugar!,ritmo:number|saida:exec",
    "Põe o NPC a caminho do lugar e segue sem esperar a chegada. O ritmo multiplica a velocidade dele, de 0,25 a 3. Se não houver caminho, o blueprint para com erro.")
VENN_BLUEPRINT_PIN("npc.andar", "ritmo", "0.25..3")
VENN_BLUEPRINT_NODE("npc.parar", "Parar NPC", "NPCs", action, "npc", "entrada:exec,npc:npc!|saida:exec",
    "Interrompe a caminhada do NPC onde ele está.")
VENN_BLUEPRINT_NODE("npc.olhar", "NPC olhar para", "NPCs", action, "npc", "entrada:exec,npc:npc!,alvo:lugar!|saida:exec",
    "Vira o NPC de frente para o lugar escolhido.")
VENN_BLUEPRINT_NODE("npc.olhar_jogador", "NPC olhar para o jogador", "NPCs", action, "npc", "entrada:exec,npc:npc!|saida:exec",
    "Vira o NPC para onde o jogador está agora. Ele não continua acompanhando.")
VENN_BLUEPRINT_NODE("npc.animar", "Animar NPC", "NPCs", action, "npc", "entrada:exec,npc:npc!,pose:text!|saida:exec",
    "Põe o NPC na pose escolhida. Ela vale até outra pose ou até ele andar.")
VENN_BLUEPRINT_NODE("npc.derrubar", "Derrubar NPC", "NPCs", action, "npc", "entrada:exec,npc:npc!,direcao:number!,forca:number!|saida:exec",
    "Derruba o NPC com um golpe no peito. A direção é em graus a partir da frente dele: 0 empurra para a frente, 180 para trás. A força vai de 0 a 300 N·s. Ele fica caído até outra pose ou até andar.")
VENN_BLUEPRINT_NODE("npc.expressao", "Expressão do NPC", "NPCs", action, "npc", "entrada:exec,npc:npc!,humor:text!|saida:exec",
    "Muda a expressão do rosto do NPC. Ela vale até outra expressão.")
VENN_BLUEPRINT_NODE("npc.gesto", "Gesto do NPC", "NPCs", action, "npc", "entrada:exec,npc:npc!,gesto:text!|saida:exec",
    "Põe o gesto das mãos do NPC. Ele vale até outro gesto. Automático gesticula só ao falar, conforme a expressão.")
VENN_BLUEPRINT_NODE("npc.movimento", "Mudar movimento do NPC", "NPCs", action, "npc", "entrada:exec,npc:npc!,estado:text!|saida:exec",
    "Põe o NPC num estado do movimento dele, como os que você criou no painel Movimento. Vale até outro estado; Normal volta ao automático.")
VENN_BLUEPRINT_NODE("npc.marcar", "Marcar NPC", "NPCs", action, "npc", "entrada:exec,npc:npc!,tipo:text!,parte:text!,lado:text,altura:number,raio:number,forca:number,idade:number|saida:exec",
"Põe uma ferida, sangue, curativo ou sujeira no corpo do NPC. No mesmo lugar, troca a do mesmo tipo.")
VENN_BLUEPRINT_NODE("npc.limpar_marcas", "Limpar marcas do NPC", "NPCs", action, "npc", "entrada:exec,npc:npc!,tipo:text|saida:exec",
"Tira do corpo do NPC as marcas do tipo escolhido, ou todas se não escolher tipo.")
VENN_BLUEPRINT_NODE("npc.falar", "Falar", "NPCs", action, "npc", "entrada:exec,npc:npc!,fala:text!|saida:exec",
    "O NPC diz a fala escolhida, com legenda e com a voz dele, se houver. O blueprint segue sem esperar o fim da fala.")
VENN_BLUEPRINT_NODE("animacao.marcador", "Marcador de animação", "Animação", event, "", "npc:npc,marcador:text|saida:exec,entidade:text,id:text,origem:text,execucao:number,ciclo:number",
    "Ouve um marcador, inclusive fora da câmera. Filtros opcionais: NPC e ID do marcador. Só o Blueprint decide os efeitos.")
VENN_BLUEPRINT_NODE("animacao.terminou", "Animação terminou", "Animação", event, "", "npc:npc,estado_ou_camada:text|saida:exec,entidade:text,clipe:text,origem:text,execucao:number,ciclo:number",
    "Ouve o fim natural de uma execução de clipe pelo ID do estado ou camada. Não dispara a cada volta de um clipe repetido.")
VENN_BLUEPRINT_NODE("animacao.interrompida", "Animação interrompida", "Animação", event, "", "npc:npc,estado_ou_camada:text|saida:exec,entidade:text,clipe:text,origem:text,execucao:number,ciclo:number",
    "Ouve a interrupção de uma execução de clipe pelo ID do estado ou camada. Uma pose saindo em mistura não entrega marcadores.")
VENN_BLUEPRINT_NODE("animacao.tocar", "Tocar animação", "Animação", action, "npc", "entrada:exec,npc:npc!,estado:text!,mistura:number|feito:exec,recusado:exec,execucao:number,motivo:text",
    "Toca do início um estado de clipe do controlador vinculado. A execução identifica esta vez e pode ligar a Parar ou Aguardar animação.")
VENN_BLUEPRINT_PIN("animacao.tocar", "estado", "texto não vazio")
VENN_BLUEPRINT_PIN("animacao.tocar", "mistura", "0..300")
VENN_BLUEPRINT_NODE("animacao.parar", "Parar animação", "Animação", action, "npc", "entrada:exec,npc:npc!,execucao:number!,retorno:text!,mistura:number|feito:exec,recusado:exec,motivo:text",
    "Interrompe só a execução indicada, retornando ao estado automático ou de mistura escolhido. Mistura opcional em segundos.")
VENN_BLUEPRINT_PIN("animacao.parar", "retorno", "texto não vazio")
VENN_BLUEPRINT_PIN("animacao.parar", "mistura", "0..300")
VENN_BLUEPRINT_NODE("animacao.aguardar", "Aguardar animação", "Animação", flow, "npc", "entrada:exec,npc:npc!,execucao:number!|terminou:exec,interrompida:exec",
    "Segue quando esta execução termina ou é interrompida. Continua esperando ao salvar e reabrir; um clipe repetido precisa ser interrompido.")
VENN_BLUEPRINT_NODE("animacao.parametro", "Definir parâmetro de animação", "Animação", action, "npc", "entrada:exec,npc:npc!,parametro:text!,numero:number,sim:bool|feito:exec,recusado:exec,motivo:text",
    "Preencha só Número para inteiro ou real, ou só Sim para um parâmetro lógico. Gatilhos têm um nó próprio.")
VENN_BLUEPRINT_PIN("animacao.parametro", "parametro", "texto não vazio")
VENN_BLUEPRINT_NODE("animacao.gatilho", "Disparar gatilho de animação", "Animação", action, "npc", "entrada:exec,npc:npc!,gatilho:text!|feito:exec,recusado:exec,motivo:text",
    "Deixa o gatilho do controlador pendente até uma transição consumir o pedido.")
VENN_BLUEPRINT_PIN("animacao.gatilho", "gatilho", "texto não vazio")
VENN_BLUEPRINT_NODE("animacao.estado", "Pedir estado de animação", "Animação", action, "npc", "entrada:exec,npc:npc!,estado:text!,mistura:number|feito:exec,recusado:exec,motivo:text",
    "Pede um estado pelo ID, para o próximo passo que permitir interrupção. Mistura opcional em segundos.")
VENN_BLUEPRINT_PIN("animacao.estado", "estado", "texto não vazio")
VENN_BLUEPRINT_PIN("animacao.estado", "mistura", "0..300")
VENN_BLUEPRINT_NODE("animacao.peso", "Alterar peso da camada", "Animação", action, "npc", "entrada:exec,npc:npc!,camada:text!,peso:number|feito:exec,recusado:exec,motivo:text",
    "Define o peso desejado da camada, de 0 a 1. Se não informar peso, volta a usar o peso autorado e o parâmetro dele.")
VENN_BLUEPRINT_PIN("animacao.peso", "camada", "texto não vazio")
VENN_BLUEPRINT_PIN("animacao.peso", "peso", "0..1")
VENN_BLUEPRINT_NODE("animacao.controlador", "Trocar controlador de animação", "Animação", action, "npc", "entrada:exec,npc:npc!,controlador:text!|feito:exec,recusado:exec,motivo:text",
    "Troca para um controlador preparado para este modelo e guarda a escolha na partida. Interrompe as execuções anteriores.")
VENN_BLUEPRINT_PIN("animacao.controlador", "controlador", "texto não vazio")
VENN_BLUEPRINT_NODE("npc.distancia", "Distância até o jogador", "NPCs", value, "", "npc:npc!|metros:number",
    "Informa a distância entre o NPC e o jogador, em metros.")
VENN_BLUEPRINT_NODE("npc.andando", "NPC andando", "NPCs", value, "", "npc:npc!|resultado:bool",
    "Informa se o NPC está andando agora.")
VENN_BLUEPRINT_NODE("objeto.ligar", "Ligar objeto", "Objetos", action, "asset", "entrada:exec,objeto:asset!|saida:exec",
    "Dispara o evento Objeto ligado no blueprint do objeto escolhido e depois segue.")
VENN_BLUEPRINT_NODE("luz.acender", "Acender luz", "Luzes", action, "light", "entrada:exec,luz:light!|saida:exec",
    "Acende a luz escolhida. Se já estiver acesa, nada muda.")
VENN_BLUEPRINT_NODE("luz.apagar", "Apagar luz", "Luzes", action, "light", "entrada:exec,luz:light!|saida:exec",
    "Apaga a luz escolhida. Se já estiver apagada, nada muda.")
VENN_BLUEPRINT_NODE("luz.alternar", "Alternar luz", "Luzes", action, "light", "entrada:exec,luz:light!|saida:exec",
    "Acende a luz se estiver apagada e apaga se estiver acesa.")
VENN_BLUEPRINT_NODE("fluxo.condicao", "Se", "Fluxo", flow, "", "entrada:exec,teste:bool!|verdadeiro:exec,falso:exec",
    "Segue por verdadeiro ou por falso, conforme o teste.")
VENN_BLUEPRINT_NODE("fluxo.sequencia", "Sequência", "Fluxo", flow, "", "entrada:exec|1:exec,2:exec",
    "Executa a saída 1 até o fim e depois a saída 2.")
VENN_BLUEPRINT_NODE("fluxo.esperar", "Esperar", "Fluxo", flow, "", "entrada:exec,segundos:number!,pelo_relogio:bool|saida:exec",
    "Espera os segundos e depois segue. Pelo relógio, conta o tempo do jogo, que pode correr mais rápido. Enquanto espera, o evento que começou não recomeça.")
VENN_BLUEPRINT_NODE("fluxo.enquanto", "Enquanto", "Fluxo", flow, "", "entrada:exec,teste:bool!|corpo:exec,fim:exec",
    "Repete o corpo enquanto o teste for verdadeiro e depois segue por fim. Sem Esperar no corpo, repetir demais para o blueprint com erro.")
VENN_BLUEPRINT_NODE("fluxo.uma_vez", "Uma vez", "Fluxo", flow, "", "entrada:exec|saida:exec",
    "Segue só na primeira vez em cada objeto. As outras terminam aqui.")
VENN_BLUEPRINT_NODE("valor.comparar", "Comparar números", "Valores", value, "", "a:number!,b:number!|resultado:bool",
    "Compara os números a e b e responde sim ou não.")
VENN_BLUEPRINT_NODE("valor.comparar_texto", "Comparar textos", "Valores", value, "", "a:text!,b:text!|resultado:bool",
    "Responde sim quando os dois textos são idênticos, com as mesmas maiúsculas e acentos.")
VENN_BLUEPRINT_NODE("valor.e", "E", "Valores", value, "", "a:bool!,b:bool!|resultado:bool",
    "Responde sim quando a e b são sim.")
VENN_BLUEPRINT_NODE("valor.ou", "Ou", "Valores", value, "", "a:bool!,b:bool!|resultado:bool",
    "Responde sim quando ao menos um dos dois é sim.")
VENN_BLUEPRINT_NODE("valor.nao", "Não", "Valores", value, "", "a:bool!|resultado:bool",
    "Troca sim por não e não por sim.")
VENN_BLUEPRINT_NODE("valor.somar", "Somar", "Valores", value, "", "a:number!,b:number!|resultado:number",
    "Soma a com b.")
VENN_BLUEPRINT_NODE("variavel.ler", "Ler variável", "Variáveis", value, "", "|valor:variavel",
    "Informa o valor atual da variável neste objeto.")
VENN_BLUEPRINT_NODE("variavel.gravar", "Gravar variável", "Variáveis", flow, "", "entrada:exec,valor:variavel!|saida:exec",
    "Guarda o valor na variável deste objeto e segue.")
