// Tipo de nó, entidade esperada e, nas ações, função do runtime.
VENN_BLUEPRINT_EVENT("interruptor.acionado", "switch")
VENN_BLUEPRINT_EVENT("objeto.acionado", "asset")
VENN_BLUEPRINT_EVENT("objeto.ligado", "asset")
VENN_BLUEPRINT_ACTION("objeto.ligar", "asset", connect)
VENN_BLUEPRINT_ACTION("luz.acender", "light", turnOn)
VENN_BLUEPRINT_ACTION("luz.apagar", "light", turnOff)
VENN_BLUEPRINT_ACTION("luz.alternar", "light", toggle)
