VENN_BLUEPRINT_NODE("item.mudar", "Dar ou tirar item", "Itens", action, "cena", "entrada:exec,item:text!,onde:text!,quantidade:number!|feito:exec,recusado:exec",
    "Soma unidades do item na mão (mao), no depósito (deposito) ou em outro recipiente; número negativo tira. Sem unidades ou sem espaço, segue por recusado.")
VENN_BLUEPRINT_PIN("item.mudar", "quantidade", "-9999..9999")
VENN_BLUEPRINT_NODE("item.passar", "Passar item", "Itens", action, "cena", "entrada:exec,item:text!,de:text!,para:text!,quantidade:number!|feito:exec,recusado:exec",
    "Leva unidades do item de um recipiente para outro. Se faltar unidade ou espaço, nada muda e segue por recusado.")
VENN_BLUEPRINT_PIN("item.passar", "quantidade", "0..9999")
VENN_BLUEPRINT_NODE("item.quantidade", "Quantidade do item", "Itens", value, "", "item:text!,onde:text!|quantidade:number",
    "Informa quantas unidades do item há no recipiente.")
VENN_BLUEPRINT_NODE("item.empunhar", "Empunhar item", "Itens", action, "cena", "entrada:exec,item:text!|feito:exec,recusado:exec",
    "Põe em uso um item que está na mão do jogador. Texto vazio guarda o que ele empunha.")
VENN_BLUEPRINT_NODE("item.empunhado", "Item empunhado", "Itens", value, "", "|item:text",
    "Informa o item em uso, ou vazio.")
VENN_BLUEPRINT_NODE("item.colocar", "Colocar item", "Itens", action, "cena", "entrada:exec,item:text!,em:alvo!|feito:exec,recusado:exec,objeto:alvo",
    "Tira uma unidade da mão e a fixa no ponto. O que foi colocado vira um alvo do grupo item: seguido do nome dele, como item:camera.")
VENN_BLUEPRINT_NODE("item.recolher", "Recolher item", "Itens", action, "cena", "entrada:exec,objeto:alvo!|feito:exec,recusado:exec",
    "Tira da cena o que foi colocado e devolve a unidade à mão. Com a mão cheia, segue por recusado.")
VENN_BLUEPRINT_NODE("item.deposito", "Definir depósito", "Itens", action, "cena", "entrada:exec,nome:text!,alcance:number!,dica:text|saida:exec",
    "Diz como o inventário chama o depósito, com o artigo, e de que distância o jogador o alcança. O depósito é o que está no grupo deposito. A dica aparece no inventário quando ele está longe.")
VENN_BLUEPRINT_PIN("item.deposito", "alcance", "0.5..10")
VENN_BLUEPRINT_NODE("item.painel", "Abrir inventário", "Itens", action, "cena", "entrada:exec|saida:exec",
    "Abre o inventário e para o jogo até ele fechar. Perto do depósito, o jogador também retira e guarda.")
VENN_BLUEPRINT_NODE("golpe.desferir", "Desferir golpe", "Golpes", action, "cena", "entrada:exec,alcance:number!,projeteis:number!,abertura:number!,tremor:number|saida:exec",
    "Atinge o que está à frente do jogador, com um ou mais projéteis. A abertura espalha os projéteis, em metros a cada metro. O tremor é quanto o corpo desvia a mira: 1 é o normal, e zero, nada. Cansaço e ferimentos no braço o aumentam, e a mira firme o diminui.")
VENN_BLUEPRINT_PIN("golpe.desferir", "alcance", "0.1..200")
VENN_BLUEPRINT_PIN("golpe.desferir", "projeteis", "1..64")
VENN_BLUEPRINT_PIN("golpe.desferir", "abertura", "0..1")
VENN_BLUEPRINT_PIN("golpe.desferir", "tremor", "0..20")
VENN_BLUEPRINT_NODE("golpe.acertou", "Golpe acertou", "Golpes", event, "", "|saida:exec,alvo:alvo,ponto:alvo,parte:text,projeteis:number",
    "Começa uma vez para cada coisa atingida, com a parte do corpo e quantos projéteis pegaram. Na parede, no piso e no teto, o alvo é o próprio ponto; só conta quando o projétil do meio chega lá e ninguém foi atingido.")
VENN_BLUEPRINT_NODE("golpe.firmar", "Firmar mira", "Golpes", action, "cena", "entrada:exec,firme:bool!|saida:exec",
    "Firma ou solta a mira. Ao mirar, segure a corrida para prender a respiração e eliminar o tremor enquanto durar o fôlego.")
VENN_BLUEPRINT_NODE("golpe.firme", "Mira firme", "Golpes", value, "", "|resultado:bool,folego:number",
    "Informa se a mira está firme e quanto fôlego resta, de 0 a 1.")
VENN_BLUEPRINT_NODE("golpe.recarregar", "Recarregar arma", "Golpes", action, "cena", "entrada:exec,segundos:number!|saida:exec,parou:exec",
    "O blueprint segue quando termina a animação de recarga. O tempo em segundos só vale sem clipe. Com o braço ferido, a animação demora mais. Segue por parou se algo interrompe o gesto.")
VENN_BLUEPRINT_PIN("golpe.recarregar", "segundos", "0.1..60")
VENN_BLUEPRINT_NODE("sensor.vigiar", "Vigiar com aparelho", "Aparelhos", action, "cena", "entrada:exec,aparelho:alvo!,grupo:text!,alcance:number!,intervalo:number!,angulo:number,movimento:number,de:number,ate:number|saida:exec",
    "O item colocado passa a registrar quem do grupo ele vê, um de cada vez. Separe mais de um grupo com vírgula: vale o primeiro em que houver alguém. Alcance zero o desliga. Intervalo é o tempo até registrar de novo, movimento, a velocidade mínima em metros por segundo, e de e até, as horas em que ele registra, em segundos desde a meia-noite; iguais, o dia todo.")
VENN_BLUEPRINT_PIN("sensor.vigiar", "alcance", "0..100")
VENN_BLUEPRINT_PIN("sensor.vigiar", "intervalo", "0.1..3600")
VENN_BLUEPRINT_PIN("sensor.vigiar", "angulo", "1..360")
VENN_BLUEPRINT_PIN("sensor.vigiar", "movimento", "0..50")
VENN_BLUEPRINT_PIN("sensor.vigiar", "de", "0..86399")
VENN_BLUEPRINT_PIN("sensor.vigiar", "ate", "0..86399")
VENN_BLUEPRINT_NODE("sensor.registrou", "Aparelho registrou", "Aparelhos", event, "", "item:text|saida:exec,aparelho:alvo,quem:alvo,metros:number",
    "Começa quando um item colocado que vigia registra alguém.")
VENN_BLUEPRINT_NODE("aparelho.ligar", "Ligar aparelho", "Aparelhos", action, "cena", "entrada:exec,aparelho:alvo!,ligado:bool!|saida:exec",
    "Liga ou desliga a TV ou a caixa de som. Sem energia, a caixa continua desligada.")
VENN_BLUEPRINT_NODE("aparelho.estado", "Estado do aparelho", "Aparelhos", value, "", "aparelho:alvo!|ligado:bool,energia:bool,nas_maos:bool,tomada:bool",
    "Informa se o aparelho está ligado, se recebe energia, se está nas mãos do jogador e se está na tomada.")
VENN_BLUEPRINT_NODE("aparelho.pegar", "Pegar aparelho", "Aparelhos", action, "cena", "entrada:exec,aparelho:alvo!|feito:exec,recusado:exec",
    "Põe a caixa de som ou o gravador nas mãos do jogador. Com as mãos ocupadas por outro, segue por recusado.")
VENN_BLUEPRINT_NODE("aparelho.apoiar", "Apoiar aparelho", "Aparelhos", action, "cena", "entrada:exec,em:alvo!|feito:exec,recusado:exec",
    "Apoia no ponto o aparelho que está nas mãos. Numa parede, ele desce até o piso. Sem nada nas mãos, segue por recusado.")
VENN_BLUEPRINT_NODE("aparelho.nas_maos", "Aparelho nas mãos", "Aparelhos", value, "", "grupo:text|tem:bool,aparelho:alvo",
    "Informa qual aparelho o jogador leva nas mãos. Com o grupo, só vale um dele, como aparelho:gravador.")
VENN_BLUEPRINT_NODE("aparelho.painel", "Abrir painel do aparelho", "Aparelhos", action, "cena", "entrada:exec,aparelho:alvo!,todos:bool|saida:exec",
    "Abre os controles da TV, da caixa de som ou do gravador. Com todos, o painel também mostra os outros aparelhos da casa. O tempo continua a correr.")
VENN_BLUEPRINT_NODE("aparelho.monitor", "Abrir monitor de câmeras", "Aparelhos", action, "cena", "entrada:exec|saida:exec",
    "Abre as imagens das câmeras colocadas, ao vivo e gravadas.")
VENN_BLUEPRINT_NODE("fita.comandar", "Comandar gravador", "Aparelhos", action, "cena", "entrada:exec,gravador:alvo!,comando:text!|feito:exec,recusado:exec",
    "Grava, toca, repete, para ou arquiva a fita do gravador. Fita vazia não toca nem se arquiva.")
VENN_BLUEPRINT_PIN("fita.comandar", "comando", "opções: gravar, tocar, repetir, parar, arquivar")
VENN_BLUEPRINT_NODE("fita.mudou", "Fita mudou", "Aparelhos", event, "", "|saida:exec,gravador:alvo,situacao:text",
    "Começa quando a fita muda, com a situação: gravando, tocando, repetindo, parada ou arquivada.")
VENN_BLUEPRINT_NODE("foto.modo", "Modo foto", "Aparelhos", action, "cena", "entrada:exec,ligado:bool!|saida:exec",
    "Abre ou fecha o visor da câmera fotográfica. Nele, o clique ou a tecla de disparo fotografa, e Esc fecha.")
VENN_BLUEPRINT_NODE("foto.tirada", "Foto tirada", "Aparelhos", event, "", "|saida:exec,quem:alvo",
    "Começa quando a foto fica pronta, com o que estava no centro dela.")
VENN_BLUEPRINT_NODE("alvo.temperatura", "Temperatura do alvo", "Alvos", value, "", "alvo:alvo!|graus:number",
    "Informa a temperatura aparente do alvo, em graus Celsius. A propriedade temperatura do objeto, se houver, vale no lugar da calculada.")
VENN_BLUEPRINT_NODE("tela.destacar", "Destacar alvo", "Tela", action, "cena", "entrada:exec,alvo:alvo!,ligado:bool!|saida:exec",
    "Marca o alvo na tela enquanto ele estiver à vista.")
