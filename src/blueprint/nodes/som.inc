VENN_BLUEPRINT_NODE("som.tocar", "Tocar som", "Sons", action, "cena", "entrada:exec,som:text!,em:alvo,volume:number|saida:exec",
    "Toca o som uma vez, no alvo ou direto para o jogador. Além dos sons do projeto, a engine traz batida, tiro, desabamento e estalo. Texto vazio não toca nada.")
VENN_BLUEPRINT_PIN("som.tocar", "volume", "0..1")
VENN_BLUEPRINT_NODE("som.continuo", "Som contínuo", "Sons", action, "cena", "entrada:exec,nome:text!,som:text!,volume:number!,em:alvo|saida:exec",
    "Mantém um som tocando com este nome, no alvo ou direto para o jogador. Repetir o nome troca o volume, e volume zero o encerra.")
VENN_BLUEPRINT_PIN("som.continuo", "volume", "0..1")
VENN_BLUEPRINT_NODE("som.ruido", "Fazer ruído", "Sons", action, "cena", "entrada:exec,em:alvo!,intensidade:number!|saida:exec",
    "Faz um ruído que gravadores, NPCs e criaturas podem ouvir. Ele não toca nada: use Tocar som para isso.")
VENN_BLUEPRINT_PIN("som.ruido", "intensidade", "0..1")
VENN_BLUEPRINT_NODE("som.pedir_ajuda", "Pedir ajuda", "Sons", action, "cena", "entrada:exec,de:alvo!,intensidade:number!|saida:exec",
    "Emite um pedido na posição do jogador ou NPC. Pessoas próximas podem ouvi-lo; reconhecer a voz depende da autorização individual. Não toca áudio.")
VENN_BLUEPRINT_PIN("som.pedir_ajuda", "intensidade", "0..1")
VENN_BLUEPRINT_NODE("som.recebido", "Som que chega", "Sons", value, "", "fonte:alvo!,ouvinte:alvo!,alcance:number!|intensidade:number",
    "Informa quanto do som da fonte chega ao ouvinte, de 0 a 1, contando paredes e distância.")
VENN_BLUEPRINT_PIN("som.recebido", "alcance", "0.1..32")
