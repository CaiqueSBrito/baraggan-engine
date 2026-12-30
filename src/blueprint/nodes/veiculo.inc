VENN_BLUEPRINT_NODE("veiculo.embarcar", "Embarcar no veículo", "Veículos", action, "cena", "entrada:exec,passageiro:bool|feito:exec,recusado:exec,motivo:text",
    "Tenta entrar pela porta indicada. Sem passageiro marcado, usa o lugar do motorista.")
VENN_BLUEPRINT_NODE("veiculo.sair", "Desembarcar", "Veículos", action, "cena", "entrada:exec|feito:exec,recusado:exec,motivo:text",
    "Tenta sair do veículo. Em movimento ou sem espaço, conserva o ocupante e informa o motivo.")
VENN_BLUEPRINT_NODE("veiculo.motor", "Ligar ou desligar motor", "Veículos", action, "cena", "entrada:exec,ligado:bool!|feito:exec,recusado:exec,motivo:text",
    "Solicita a partida ou o desligamento do motor, com as mesmas condições dos controles do jogador.")
VENN_BLUEPRINT_NODE("veiculo.destino", "Dirigir até o alvo", "Veículos", action, "cena", "entrada:exec,alvo:alvo!,limite:number|feito:exec,recusado:exec,motivo:text",
    "Pede ao piloto que siga até a posição atual do alvo. Limite em m/s. Feito indica que aceitou o destino, não que já chegou.")
VENN_BLUEPRINT_PIN("veiculo.destino", "limite", "0.5..30")
VENN_BLUEPRINT_NODE("veiculo.estado", "Estado do veículo", "Veículos", value, "", "|velocidade:number,motor:bool,embarcado:bool",
    "Informa a velocidade em m/s, negativa de ré, se o motor está ligado e se o jogador está a bordo.")
VENN_BLUEPRINT_NODE("veiculo.embarcou", "Jogador embarcou", "Veículos", event, "", "|saida:exec",
    "Começa quando o jogador consegue entrar no veículo.")
VENN_BLUEPRINT_NODE("veiculo.saiu", "Jogador desembarcou", "Veículos", event, "", "|saida:exec",
    "Começa quando o jogador desce do veículo.")
VENN_BLUEPRINT_NODE("veiculo.colidiu", "Veículo colidiu", "Veículos", event, "", "|saida:exec,impacto:number",
    "Informa a velocidade do último impacto em m/s no passo de simulação.")
VENN_BLUEPRINT_NODE("veiculo.estacionou", "Veículo estacionou", "Veículos", event, "", "|saida:exec",
    "Começa quando o veículo termina uma manobra e estaciona.")
VENN_BLUEPRINT_NODE("veiculo.entrou_regiao", "Veículo entrou na região", "Veículos", event, "", "regiao:text|saida:exec,nome:text",
    "Começa ao entrar na região indicada do mundo. Sem filtro, informa o nome de cada região em que entrar.")
