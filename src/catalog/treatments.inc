// Procedimentos de socorro do jogador, na ordem de Clinic::Treatment. Lido por clinic.cpp e por scene/blueprint.py.
// VENN_CARE(id, nome, guia, estoque inicial), com zero em quem não gasta material, e depois as etapas dele:
// VENN_CARE_STAGE(nome, segundos). Uma cena troca estes valores em `studio.treatments`.
VENN_CARE("compressao", "Compressão", "Sem material. Estanca sangramento leve; reduz o moderado, mas não substitui a bandagem.", 0)
VENN_CARE_STAGE("Pressionar", 3)
VENN_CARE_STAGE("Manter compressão", 5)
VENN_CARE("bandagem", "Bandagem", "Uma bandagem. Controla sangramento leve ou moderado; reduza uma hemorragia grave antes de aplicar.", 6)
VENN_CARE_STAGE("Comprimir", 4)
VENN_CARE_STAGE("Fixar bandagem", 5)
VENN_CARE("torniquete", "Torniquete", "Um torniquete. Só em braço ou perna, com hemorragia moderada ou grave. No tórax, agrava a lesão.", 2)
VENN_CARE_STAGE("Posicionar", 3)
VENN_CARE_STAGE("Apertar torniquete", 2)
VENN_CARE("antisseptico", "Antisséptico", "Uma dose. Limpa a ferida e trata sinais iniciais de infecção. Controle primeiro o sangramento intenso.", 4)
VENN_CARE_STAGE("Higienizar", 6)
VENN_CARE("repouso", "Cuidado em casa", "Apenas em casa. Trata feridas graves, infecção e torniquetes. Não deixe o torniquete apertado por muito tempo.", 0)
VENN_CARE_STAGE("Estabilizar", 5)
VENN_CARE_STAGE("Tratar e fazer curativo", 9)
