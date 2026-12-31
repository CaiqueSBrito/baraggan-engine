VENN_BLUEPRINT_NODE("ia.informar", "Informar fato", "NPCs", action, "cena", "entrada:exec,emissor:alvo,destinatario:alvo,fato:text!,alcance:number|feito:exec,recusado:exec",
    "Copia informação privada que o emissor conhece para o destinatário, se ambos puderem se ouvir. O alcance padrão é 4 metros; uma recusa não altera ninguém.")
VENN_BLUEPRINT_PIN("ia.informar", "alcance", "0.25..12")
VENN_BLUEPRINT_NODE("ia.corrigir", "Corrigir crença", "NPCs", action, "cena", "entrada:exec,npc:alvo,fato:text!,acredita:bool!|feito:exec,recusado:exec",
    "Corrige a crença privada do NPC sobre um fato conhecido; segue por recusado quando não pode alterar a lembrança.")
VENN_BLUEPRINT_NODE("ia.esquecer", "Esquecer fato", "NPCs", action, "cena", "entrada:exec,npc:alvo,fato:text!|feito:exec,recusado:exec",
    "Apaga uma lembrança privada do NPC; segue por recusado quando não pode esquecê-la.")
VENN_BLUEPRINT_NODE("ia.lembra", "Consultar lembrança", "NPCs", value, "", "npc:alvo,fato:text!|lembra:bool,modo:text,sujeito:text,origem:text,fonte:text",
    "Consulta informação privada sem revelar localização. O modo distingue observação direta de relato; origem é a testemunha inicial e fonte quem contou imediatamente.")
VENN_BLUEPRINT_NODE("ia.acredita", "Consultar crença", "NPCs", value, "", "npc:alvo,fato:text!|acredita:bool",
    "Informa se o NPC acredita em uma lembrança privada ativa, sem revelar localização.")
VENN_BLUEPRINT_NODE("ia.confianca", "Consultar confiança", "NPCs", value, "", "npc:alvo,em:alvo|confianca:number",
    "Consulta a confiança dirigida do NPC no outro, sem revelar localização; a relação não é necessariamente recíproca.")
