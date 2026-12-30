VENN_BLUEPRINT_NODE("energia.mudar", "Ligar ou desligar energia", "Casa", action, "cena", "entrada:exec,ligada:bool!|saida:exec",
    "Liga ou corta a energia do lugar. Luzes e aparelhos de tomada acompanham.")
VENN_BLUEPRINT_NODE("energia.ligada", "Energia ligada", "Casa", value, "", "|resultado:bool",
    "Informa se o lugar está com energia.")
