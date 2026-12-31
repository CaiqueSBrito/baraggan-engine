VENN_BLUEPRINT_NODE("relogio.agora", "Hora do jogo", "Relógio", value, "", "|segundos:number,dia:number,vezes:number,correndo:bool",
    "Informa a hora do jogo, em segundos desde a meia-noite, o dia da partida, a partir de 1, quantas vezes o relógio está acelerado e se alguém corre o tempo.")
VENN_BLUEPRINT_NODE("relogio.entre", "Hora entre", "Relógio", value, "", "de:number!,ate:number!|resultado:bool",
    "Responde sim da primeira hora até a segunda, sem ela, em segundos desde a meia-noite. Pode atravessar a meia-noite.")
VENN_BLUEPRINT_PIN("relogio.entre", "de", "0..86399")
VENN_BLUEPRINT_PIN("relogio.entre", "ate", "0..86399")
VENN_BLUEPRINT_NODE("relogio.correr", "Correr o tempo", "Relógio", action, "cena", "entrada:exec,vezes:number!,ate:number|chegou:exec,parou:exec",
    "Acelera o relógio e espera a hora marcada, em segundos desde a meia-noite. Segue por parou quando outro Correr o tempo assume antes. Uma vez, sem hora, volta ao normal.")
VENN_BLUEPRINT_PIN("relogio.correr", "vezes", "1..600")
VENN_BLUEPRINT_PIN("relogio.correr", "ate", "0..86399")
VENN_BLUEPRINT_NODE("relogio.ajustar", "Ajustar a corrida do tempo", "Relógio", action, "cena", "entrada:exec,vezes:number!,ate:number|saida:exec",
    "Troca a velocidade e a hora de parar de quem já corre o tempo, sem interromper. Sem hora, vale a mesma. Com o relógio normal, não muda nada.")
VENN_BLUEPRINT_PIN("relogio.ajustar", "vezes", "1..600")
VENN_BLUEPRINT_PIN("relogio.ajustar", "ate", "0..86399")
VENN_BLUEPRINT_NODE("relogio.pular", "Pular tempo", "Relógio", action, "cena", "entrada:exec,segundos:number!|saida:exec",
    "Passa o tempo do jogo de uma vez. Prazos e horas que ficaram no caminho acontecem.")
VENN_BLUEPRINT_PIN("relogio.pular", "segundos", "0..31536000")
VENN_BLUEPRINT_NODE("clima.mudar", "Mudar clima", "Relógio", action, "cena", "entrada:exec,tempo:text!|saida:exec",
    "Passa aos poucos para tempo seco, chuva ou tempestade.")
VENN_BLUEPRINT_PIN("clima.mudar", "tempo", "opções: seco, chuva, tempestade")
VENN_BLUEPRINT_NODE("clima.programar", "Programar clima diário", "Relógio", action, "cena", "entrada:exec,de:number!,ate:number!,dentro:text!,fora:text!|saida:exec",
    "Programa o clima de cada dia em segundos desde a meia-noite. Dentro vale de de até ate, sem incluir ate; o intervalo pode atravessar a meia-noite.")
VENN_BLUEPRINT_PIN("clima.programar", "de", "0..86399")
VENN_BLUEPRINT_PIN("clima.programar", "ate", "0..86399")
VENN_BLUEPRINT_PIN("clima.programar", "dentro", "opções: seco, chuva, tempestade, natural")
VENN_BLUEPRINT_PIN("clima.programar", "fora", "opções: seco, chuva, tempestade, natural")
VENN_BLUEPRINT_NODE("caderno.registrar", "Registrar no caderno", "Caderno", action, "cena", "entrada:exec,tipo:text!,id:text,texto:text!|novo:exec,repetido:exec",
    "Registra uma prova, um relato, uma amostra ou uma nota. O mesmo ID não entra duas vezes. Sem ID, o mesmo texto deste objeto é que não entra.")
VENN_BLUEPRINT_PIN("caderno.registrar", "tipo", "opções: prova, relato, amostra, nota")
VENN_BLUEPRINT_NODE("caderno.tem", "Caderno tem", "Caderno", value, "", "id:text!|resultado:bool",
    "Responde sim quando o registro já está no caderno.")
VENN_BLUEPRINT_NODE("caderno.quantos", "Quantos registros", "Caderno", value, "", "tipo:text!|quantidade:number",
    "Informa quantos registros do tipo o caderno tem.")
VENN_BLUEPRINT_PIN("caderno.quantos", "tipo", "opções: prova, relato, amostra, nota")
VENN_BLUEPRINT_NODE("caderno.foto", "Guardar foto no caderno", "Caderno", action, "cena", "entrada:exec|saida:exec",
    "Põe no álbum do caderno a última foto tirada. Ligue depois de Foto tirada.")
VENN_BLUEPRINT_NODE("conversa.abrir", "Abrir conversa", "Conversa", action, "npc", "entrada:exec,npc:npc!,secoes:bool,falar_ao_abrir:bool|saida:exec",
    "Abre a tela de assuntos do NPC. Cada fala dele com título é um assunto.")
VENN_BLUEPRINT_NODE("conversa.liberar", "Liberar assunto", "Conversa", action, "npc", "entrada:exec,npc:npc!,assunto:text!,liberado:bool!,se_existir:bool|saida:exec",
    "Mostra ou esconde um assunto do NPC pelo ID ou título da fala. Com se_existir, segue sem mudança se o NPC não tiver esse assunto.")
VENN_BLUEPRINT_NODE("conversa.escolheu", "Jogador escolheu assunto", "Conversa", event, "", "assunto:text|saida:exec,npc:alvo,qual:text",
    "Começa quando o jogador escolhe um assunto. Ligue a Falar para o NPC responder.")
VENN_BLUEPRINT_NODE("conversa.disse", "NPC disse", "Conversa", event, "", "assunto:text|saida:exec,npc:alvo,qual:text,relato:text",
    "Começa quando o NPC termina a fala do assunto escolhido. O relato é o nome dele e o que ele disse.")
VENN_BLUEPRINT_NODE("npc.falando", "NPC falando", "NPCs", value, "", "npc:npc!|resultado:bool",
    "Informa se o NPC está falando agora.")
VENN_BLUEPRINT_NODE("tela.painel", "Abrir painel", "Tela", action, "cena", "entrada:exec,nome:text!,aberto:bool!|saida:exec",
    "Abre ou fecha o caderno, o guia, o relatório ou a saúde.")
VENN_BLUEPRINT_PIN("tela.painel", "nome", "opções: caderno, guia, relatorio, saude")
VENN_BLUEPRINT_NODE("tela.painel_aberto", "Painel aberto", "Tela", value, "", "nome:text|resultado:bool",
    "Informa se o painel está aberto. Sem nome, vale qualquer um.")
VENN_BLUEPRINT_PIN("tela.painel_aberto", "nome", "opções: caderno, guia, relatorio, saude, conversa, inventario, monitor, aparelho")
VENN_BLUEPRINT_NODE("tela.escolher", "Perguntar ao jogador", "Tela", action, "cena", "entrada:exec,titulo:text!,a:text!,b:text!,c:text|escolheu:exec,fechou:exec,opcao:number",
    "Mostra até três opções e espera a escolha: 1, 2 ou 3.")
VENN_BLUEPRINT_NODE("tela.objetivo", "Mostrar objetivo", "Tela", action, "cena", "entrada:exec,texto:text!,tecla:text|saida:exec",
    "Mostra o objetivo atual até outro entrar. Texto vazio o tira. A tecla é a da ação escolhida.")
VENN_BLUEPRINT_PIN("tela.objetivo", "tecla", "ações")
VENN_BLUEPRINT_NODE("tela.licao", "Mostrar lição", "Tela", action, "cena", "entrada:exec,id:text!,texto:text!,tecla:text|saida:exec",
    "Mostra uma lição nas dificuldades Fácil e Normal, até ela ser aprendida. A tecla é a da ação escolhida.")
VENN_BLUEPRINT_PIN("tela.licao", "tecla", "ações")
VENN_BLUEPRINT_NODE("tela.licao_aprendida", "Lição aprendida", "Tela", action, "cena", "entrada:exec,id:text!|saida:exec",
    "Marca a lição como aprendida e a tira da tela.")
VENN_BLUEPRINT_NODE("acao.tecla", "Tecla da ação", "Tela", value, "", "acao:text!|tecla:text",
    "Informa a tecla da ação, com as trocas do projeto. Use em Montar texto para escrever uma dica.")
VENN_BLUEPRINT_PIN("acao.tecla", "acao", "ações")
VENN_BLUEPRINT_NODE("relatorio.linha", "Linha do relatório", "Tela", action, "cena", "entrada:exec,titulo:text!,texto:text!|saida:exec",
    "Põe ou troca uma linha do relatório. Texto vazio a tira.")
VENN_BLUEPRINT_NODE("partida.dificuldade", "Dificuldade", "Partida", value, "", "|nivel:number",
    "Informa a dificuldade: 0 é Fácil, 1 é Normal, 2 é Difícil e 3 é Extrema. Sem escolha, é Normal.")
VENN_BLUEPRINT_NODE("partida.mudar_dificuldade", "Mudar dificuldade", "Partida", action, "cena", "entrada:exec,nivel:number!|saida:exec",
    "Troca a dificuldade da partida. A partir daí, o jogador também a troca no guia.")
VENN_BLUEPRINT_PIN("partida.mudar_dificuldade", "nivel", "0..3")
VENN_BLUEPRINT_NODE("partida.dado", "Dado da ocorrência", "Partida", value, "", "nome:text!|numero:number",
    "Informa o total de vestígios exigidos, quantos grupos de vestígios ainda faltam ou o valor a receber após o desconto. Sem ocorrência, zero.")
VENN_BLUEPRINT_PIN("partida.dado", "nome", "opções: vestigios, vestigios_pendentes, a_receber")
VENN_BLUEPRINT_NODE("partida.encerrar", "Encerrar com resultado", "Partida", action, "cena", "entrada:exec,resultado:text!,motivo:text|saida:exec",
    "Marca o resultado como sucesso, parcial ou fracasso. O jogo continua.")
VENN_BLUEPRINT_PIN("partida.encerrar", "resultado", "opções: sucesso, parcial, fracasso")
VENN_BLUEPRINT_NODE("partida.resultado", "Resultado da partida", "Partida", value, "", "|encerrada:bool,resultado:text",
    "Informa se já há resultado e qual é.")
VENN_BLUEPRINT_NODE("partida.encerrou", "Partida encerrada", "Partida", event, "", "|saida:exec,resultado:text",
    "Começa quando o resultado da partida muda.")
VENN_BLUEPRINT_NODE("partida.receber", "Receber valor", "Partida", action, "cena", "entrada:exec,recibo:text!,valor:number!|feito:exec,repetido:exec,falhou:exec",
    "Paga o jogador e grava o recibo na hora, também na partida salva. O mesmo recibo não paga duas vezes. Se o arquivo não pôde ser gravado, nada é pago e segue por falhou.")
VENN_BLUEPRINT_PIN("partida.receber", "valor", "0..1000000000")
VENN_BLUEPRINT_NODE("partida.carregou", "Partida carregada", "Partida", event, "", "|saida:exec",
    "Começa depois que uma partida salva volta.")
VENN_BLUEPRINT_NODE("partida.salvar", "Salvar partida", "Partida", action, "cena", "entrada:exec|feito:exec,falhou:exec,carregada:bool,motivo:text",
    "Grava a partida no fim deste quadro. Carregar volta a este ponto e segue por feito, com carregada em sim.")
VENN_BLUEPRINT_NODE("partida.carregar", "Carregar partida", "Partida", action, "cena", "entrada:exec|falhou:exec,motivo:text",
    "Volta à última partida gravada. Se não puder, a partida atual continua.")
