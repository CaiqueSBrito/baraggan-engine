# BARAGGAN — Criação de mundos no Editor 3D

**Estado:** proposta de produto e arquitetura. As capacidades descritas a partir da seção 2 são requisitos, não uma lista de funções já disponíveis.

**Objetivo:** permitir que o autor construa um mapa inteiro, do relevo ao interior das casas, sem precisar sair do Editor 3D para modelar o terreno. O autor pode desenhar tudo à mão, gerar regiões por regras ou combinar os dois métodos. Regenerar uma região não deve apagar o trabalho manual.

## 1. O que aproveitar da engine

A BARAGGAN já transforma dados de autoria em geometria. O PCG (geração procedural de conteúdo) deve coordenar esses geradores, não reimplementar suas regras.

| Base atual | Papel na criação do mundo |
|---|---|
| [Plantas](scene/house.py), [divisórias](scene/partitions.py) e [arquitetura](scene/architecture.py) | Compilar cômodos, pavimentos, paredes, vãos e acabamentos a partir de medidas em metros. |
| [Ruas](scene/streets.py) | Aproveitar ruas retangulares e traçados por pontos, com pista, calçada, canteiro e sinalização. Um caminho por pontos não implica suporte atual a curvas suaves ou perfil de elevação. |
| [Bairros](scene/district.py) | Compor lotes, ruas, casas jogáveis e construções de cenário com plantas reutilizáveis. |
| [Solo](scene/grounds.py) e [composição do bairro](scene/neighborhood.py) | Integrar a superfície de terreno ao preparo do bairro sem criar um segundo chão sobre o existente. |

Mapas existentes sem dados de relevo devem manter aparência, posição e colisão originais. A adoção do novo terreno é explícita e reversível.

## 2. Como o autor constrói um mapa

1. Cria um mundo e escolhe dimensões em metros, origem e resolução do terreno. Antes de confirmar, vê o custo estimado em memória e disco.
2. Começa com uma superfície plana, importa um mapa de alturas ou gera relevo por semente. Esculpe montanhas, colinas, vales, depressões e rampas.
3. Delimita rios, lagos, biomas e áreas protegidas. Pinta materiais e vegetação diretamente ou aplica regras.
4. Desenha uma estrada, inspeciona o perfil de elevação e escolhe onde acompanhar o terreno ou fazer cortes e aterros.
5. Delimita uma região urbana. Traça ruas e lotes à mão ou gera quadras, lotes, casas e interiores a partir de regras e plantas do projeto.
6. Ajusta uma casa, remove uma árvore da entrada e protege as duas alterações. Regenera o entorno e confere a prévia antes de aplicar.
7. Escolhe um ponto de partida válido, executa o jogo, salva e reabre o mundo para continuar a edição.

O autor não precisa montar um grafo para esculpir uma colina, construir uma casa ou desenhar uma rua.

## 3. Responsabilidades

| Sistema | Dados que controla | Responsabilidade |
|---|---|---|
| **Terrain** | Alturas, pesos de materiais, máscaras e camadas de escultura | Fornecer uma superfície comum para desenho, colisão, posicionamento e consulta de altura, normal e inclinação. |
| **PCG** | Grafos, parâmetros, sementes, versões e vínculos com resultados | Gerar propostas reproduzíveis, validar restrições e atualizar apenas o que depende da mudança. |
| **World** | Coordenadas, regiões, entidades persistentes, referências e alterações manuais | Compor o mapa, salvar, carregar e decidir quais regiões permanecem ativas no editor e no jogo. |

A engine fornece as ferramentas. Cada projeto fornece plantas, modelos, materiais, biomas, regras e valores de autoria. Em `engine/scene`, os caminhos passam por `project.py`. Pacotes e caches derivados ficam em `.umbra/`, nunca como única cópia dos dados editáveis.

## 4. Terrain — relevo e pintura

### Superfície e pincéis

Usar uma grade de alturas em metros, com X/Z no plano e Y para cima. Separar o tamanho físico do mapa do espaçamento entre amostras. Uma grade representa uma altura por posição: pontes, túneis, cavernas e saliências exigem geometria própria, não uma segunda altura inventada pelo pincel.

- **Elevar e rebaixar:** variar a altura conforme intensidade e distância ao centro do pincel.
- **Suavizar:** reduzir descontinuidades sem alterar áreas protegidas.
- **Nivelar:** escolher uma cota ou capturá-la da superfície. Mostrar o resultado antes de aplicar.
- **Rampa:** definir início e fim com alturas distintas e controlar a largura da transição.
- **Ruído:** combinar frequência, amplitude e semente para formar relevo; permitir limitar o efeito por máscara.
- **Importar e exportar mapas de alturas:** declarar resolução, orientação, escala vertical e intervalo de altitudes. Avisar sobre perda de precisão antes da conversão.

Todo pincel oferece raio, intensidade e suavidade da borda. Um gesto contínuo corresponde a uma ação de desfazer/refazer, inclusive quando cruza regiões.

### Materiais e biomas

Misturar terra, grama, areia, lama, pedra e rocha por pesos normalizados. Combinar pintura manual com regras de altitude, inclinação e proximidade da água. A superfície consultada pela física deve refletir o material aplicado; o projeto determina propriedades como atrito e som de passo.

### Ordem de composição

Partir da base plana, importada ou gerada. Aplicar escultura, depois intervenções de infraestrutura e, por último, acabamentos locais. Exibir as camadas e permitir desativá-las. Uma rua lê o relevo anterior ao próprio corte; remover a rua revela novamente a superfície de base. Se duas intervenções exigirem cotas incompatíveis, apontar o conflito antes de gravar.

## 5. PCG — geração por regras

**Autoria híbrida proposta:** componentes configuráveis no Inspector para tarefas diretas e um grafo visual para compor regras reutilizáveis. Ambos editam os mesmos parâmetros. Volumes e máscaras delimitam onde cada regra vale.

| Família de nós | Operações previstas |
|---|---|
| Entradas | Região, volume, superfície, caminho, spline, máscara, seleção de objetos e recursos do projeto. |
| Distribuição | Grade, pontos aleatórios com distância mínima, distribuição ao longo de caminhos e densidade por máscara. |
| Ruído e filtros | Perlin, Simplex, Worley, altitude, inclinação, distância, material, colisão e áreas de exclusão. |
| Transformação | Projetar no solo, alinhar à normal, variar escala e rotação, escolher modelos por peso. |
| Construção | Gerar ruas, quadras, lotes, casas e interiores usando os geradores especializados. |
| Saídas | Instâncias, conjuntos reutilizáveis, objetos editáveis e subgrafos parametrizados. |

**Exemplo — floresta de encosta:** delimitar uma área, distribuir pontos, excluir pistas e entradas, filtrar declives, selecionar árvores por peso, ajustar escala e instanciar. Permitir inspecionar em cada nó os pontos aceitos e o motivo das recusas.

### Prévia, aplicação e edição manual

- **Prévia:** mostrar o resultado no mapa sem substituir a cena válida. Permitir cancelar e comparar com o estado anterior.
- **Aplicar:** gravar uma operação reversível após validar todas as regiões afetadas. Mostrar quantos objetos serão criados, alterados e removidos.
- **Regenerar:** atualizar somente resultados vinculados à regra. Preservar objetos manuais, ajustes protegidos e exclusões explícitas. Se um objeto protegido perder sua origem, apresentar o conflito ao autor.
- **Converter em objetos editáveis (bake):** retirar o conjunto escolhido do controle do gerador e registrar a exclusão necessária para não duplicá-lo na próxima geração.
- **Gerar durante o jogo:** permitir apenas grafos habilitados pelo projeto. A geração não pode desfazer alterações persistentes da partida ao recarregar uma região.

### Reprodutibilidade

Registrar semente, versão do gerador, parâmetros e referências das entradas. Usar identidades estáveis por regra e elemento, independentes da ordem de carregamento. Separar sorteios de decoração daqueles que afetam a jogabilidade. Uma mudança na vegetação não deve alterar a planta de uma casa.

Gerar dados antes de instanciar. Recusar ciclos, tipos incompatíveis e referências ausentes. Limitar tentativas de posicionamento e informar nó, região, semente e restrição que falhou. Na falha, manter a última versão válida.

## 6. Integração com o relevo

| Elemento | Regra de implantação | Quando não couber |
|---|---|---|
| Ruas e estradas | Acompanhar a superfície ou usar perfil com corte e aterro. Conectar cruzamentos na mesma cota. | Destacar trechos acima da inclinação permitida ou com perfis incompatíveis. |
| Calçadas e acessos | Derivar a altura da borda da rua e conectar às entradas. | Sinalizar degraus involuntários ou passagem obstruída. |
| Casas | Preservar pisos horizontais. Escolher nivelamento da fundação ou implantação sobre base própria. | Recusar fundação sem apoio ou entrada inacessível. |
| Muros e cercas | Acompanhar o perfil ou formar degraus por segmento. | Marcar vãos e interseções inválidas. |
| Árvores e rochas | Respeitar solo, altitude, declive, afastamento e áreas de exclusão. | Descartar candidatos inválidos sem invadir vias ou interiores. |
| Rios e lagos | Rios seguem um perfil descendente; lagos usam uma cota de superfície. | Destacar fluxo em subida e margens abertas. Não pressupor simulação hidráulica. |

Uma edição de relevo deve mostrar quais construções e acessos serão afetados. Não deslocar silenciosamente uma casa posicionada à mão. Validar ponto inicial, saídas e conexões jogáveis; quando houver acessos condicionais, considerar os recursos alcançáveis antes de cada bloqueio.

## 7. World — mapas grandes e persistência

- Dividir o mundo em regiões (*chunks*) com coordenadas globais estáveis. Um objeto que atravessa várias regiões tem um único dono e referências nas demais.
- Compartilhar amostras de borda e atualizar vizinhos afetados por pincéis, normais, colisão e regras de distância. A ordem de carregamento não pode criar fendas ou objetos duplicados.
- Carregar e descarregar regiões por distância, com margem para evitar alternância constante. Preparar a colisão antes de liberar a travessia. Manter regiões necessárias a entidades ativas.
- Usar níveis de detalhe para terreno e objetos e instanciamento para vegetação repetida. Alterar o detalhe visual não deve mudar o chão físico.
- Invalidar apenas regiões e dependências atingidas. Medir tempo de atualização, memória, disco, instâncias e custo de travessia antes de fixar tamanho de região ou distância de desenho.
- Salvar separadamente as fontes de autoria, os dados derivados e o estado da partida. Persistir alterações por identidade, não por índice. A semente sozinha não recupera um mundo já modificado.
- Versionar o formato, migrar dados antigos com segurança e recusar versões futuras sem sobrescrever o original.

## 8. Editor 3D e terminal

Toda ação nova de autoria deve nascer com operação equivalente no terminal, usando o mesmo caminho de validação, gravação, histórico e recusa. O terminal recebe os dados do gesto (por exemplo, trajetória, raio e intensidade), não eventos de mouse. A prévia informa as regiões afetadas sem gravar. A aplicação produz o mesmo resultado pelos dois caminhos.

Cobrir a paridade em `scene/test_parity.py` e as fronteiras entre engine e projeto em `scene/test_boundaries.py`. Os nomes dos comandos e o formato dos arquivos devem ser definidos junto aos contratos de implementação, sem apresentar comandos futuros como disponíveis.

## 9. Ordem de implementação e critérios de aceite

| Etapa | Entrega | Prova de aceite |
|---|---|---|
| 1. Terrain e base do World | Coordenadas, regiões, alturas, pincéis, importação, exportação e colisão. | Esculpir uma rampa entre regiões, atravessá-la, desfazer, refazer e reabrir sem fendas. Confirmar que um bairro antigo permanece inalterado. |
| 2. Superfícies | Camadas, materiais, máscaras e biomas. | Pintar uma encosta, verificar a transição visual e a resposta física e recuperar a pintura após reabrir. |
| 3. Infraestrutura | Perfis de ruas, cruzamentos, lotes, fundações, acessos e água. | Construir em desnível, remover uma estrada e recuperar o solo. Recusar uma entrada bloqueada sem perder a edição válida. |
| 4. PCG | Inspector, grafo, volumes, subgrafos, prévia, regeneração e conversão. | Repetir a mesma semente em ordens distintas, comparar sementes diferentes e preservar uma casa editada e uma árvore removida. |
| 5. Mundo em execução | Carregamento regional, níveis de detalhe, instâncias e geração em jogo. | Cruzar fronteiras nos dois sentidos, salvar e recarregar duas vezes sem duplicação, perda de alterações ou queda por falta de colisão. |

**Cenário integrado de referência:** criar um mapa de 4 × 4 km, esculpir uma montanha, abrir uma estrada, implantar um bairro, distribuir uma floresta e entrar em uma casa jogável. Alterar manualmente a entrada, regenerar o entorno e reabrir o mapa. Medir o custo no editor e no jogo. As dimensões são uma meta de validação, não um limite nem uma capacidade já comprovada.

## 10. BAR CLI — autoria compacta para pessoas e agentes

Use `./bar catalog --json` para descobrir os comandos e `./bar catalog resources --json` para listar modelos, importações, prefabs e materiais da cena. A API de mundo também está disponível em `./engine/run change catalog --section world --json`.

O autor deve conseguir observar uma região, propor mudanças, avaliar o impacto, aplicar, conferir e reverter sem abrir o editor nem editar o JSON da cena à mão. `./bar` traduz comandos curtos para a mesma API do Editor 3D (§8). Não mantém outro mundo, histórico ou conjunto de regras.

### Consultar sem despejar o mapa

O resumo padrão identifica o alvo, a revisão, as contagens, os avisos e os conflitos. Listas grandes retornam uma página e a indicação de como continuar. O catálogo informa operações, recursos disponíveis, argumentos, unidades e limites. Coordenadas podem ser globais ou relativas a uma referência explícita, inclusive regiões nomeadas. A origem flutuante do jogo não altera as coordenadas de autoria.

| Domínio | O que o autor controla |
|---|---|
| `world` | Criar, abrir, dimensionar e resumir o mundo. |
| `occurrence` | Consultar os contratos do mundo por casa ou região e editar os marcadores pelo mesmo fluxo da aba Ocorrências. |
| `terrain` | Gerar relevo por semente, elevar, nivelar, abrir vales, simular erosão e importar ou exportar mapas de altura com um arquivo de especificação. |
| `surface` | Pintar materiais, aplicar máscaras e definir biomas. |
| `pcg` | Consultar e editar grafos, sementes, regras e dependências; regenerar ou converter para edição manual. |
| `district` | Organizar bairros, quadras e lotes; a quadra só é criada quando o espaçamento permite que os portões deem para uma rua. |
| `road` | Traçar ruas, estradas, calçadas e cruzamentos, com perfis de altura. |
| `building` | Implantar casas, editar interiores e acessos, preencher lotes com modelos reutilizáveis. |
| `scatter` | Distribuir vegetação, pedras e objetos respeitando exclusões, ou montar cercas com peças alinhadas a um traçado. |
| `water` | Delimitar lagos, traçar rios e conferir margens e níveis de água. |
| `environment` | Configurar iluminação, horário, clima e atmosfera. |
| `region` | Consultar células, carregamento, níveis de detalhe e orçamentos locais. |
| `inspect` | Examinar vizinhança, declive, colisão, navegação, desempenho e mapas de diagnóstico. |

`--json` entrega dados estruturados; `--verbose` expõe o diagnóstico detalhado. `--preview` calcula o efeito sem gravar a cena. `--batch` agrupa operações em uma transação. `--capture` registra o resultado visual. Receitas podem vir de arquivo ou da entrada padrão.

`world resize` recusa cortes que descartariam amostras editadas, a menos que você informe `--confirm-loss true`. A saída do ponto inicial ou de infraestrutura dos limites continua sujeita a validação. Ao traçar água, o CLI recusa áreas proibidas e declives incompatíveis e avisa ao cruzar uma via.

Em projetos com `mundo`, `./bar world open` abre a consulta ao mapa principal. Use `./bar region list` e `./bar occurrence list --region NOME` para ver chegadas e áreas. `./bar occurrence show --id ID --json` fornece o manifesto e o token. Para atualizar, use `./bar occurrence save --manifest ARQUIVO --token TOKEN --preview --json`; para criar, omita o token. Passe o objeto `proposal` da resposta a `./bar occurrence save --proposal ARQUIVO`. Se o mapa ou o contrato mudou desde a prévia, consulte de novo. A gravação de um contrato é individual, fora dos lotes de edição do terreno.

### Planejar e modificar

- **Consultas espaciais e tags:** localizar áreas livres por dimensões e declive, medir distâncias e selecionar objetos por região, tipo ou significado. Aplique o JSON da prévia com `--proposal`; ele fixa os IDs, mesmo que o agente mude a seleção no intervalo.
- **Camadas e proteção:** `layer hide` oculta o desenho sem apagar elementos nem desligar colisões. Em `gameplay`, isso oculta corpos de NPCs, não suas regras. `lights` não é uma camada de desenho: a iluminação é ajustada separadamente. Proteger uma seleção impede que a regeneração substitua os objetos marcados.
- **Prefabs e splines:** atualizar conjuntos reutilizáveis preservando ajustes locais. Usar curvas de controle para estradas, rios, cercas e faixas de distribuição.
- **Restrições e dependências:** respeitar inclinação, afastamentos, acessos e áreas proibidas. Informar quais regiões e elementos dependentes precisam ser recalculados, inclusive do outro lado de uma divisa. Não regenerar o restante do mapa.

Exemplo de trabalho: procurar terreno para um bairro, preservar as construções existentes e simular a distribuição de árvores antes de alterar o mundo.

```sh
./bar find free --size 200x200 --slope-max 8
./bar select buildings --region centro --agent autor
./bar protect selected --agent autor --preview --json > protecao.json
./bar apply --agent autor --proposal protecao.json
./bar scatter forest --id mata --models arvore.glb --region centro --exclude roads,buildings --preview
```

Para uma cerca, use `scatter fence --id cerca --path '[[40,40],[50,40],[50,47]]' --spline true --model cerca.glb --length 2 --width 0.2`. `length` e `width` correspondem ao módulo fornecido; a prévia informa os trechos onde não coube uma peça inteira.

### Gravar, colaborar e recuperar

Uma receita (`./bar run vila-serrana.json`) reúne operações ordenadas, recursos e sementes. Use IDs explícitos nos passos que modificam uma seleção. A mesma base e os mesmos dados devem reproduzir o resultado. A prévia mostra as alterações, o orçamento estimado do bairro resultante e as parcelas desconhecidas; `--budget` compara com os limites informados. O lote inteiro é validado antes de gravar: uma operação inválida não pode deixar alterações parciais.

Cada agente mantém sua seleção separada. Ao aplicar, conferir a revisão consultada e as dependências compartilhadas. Se a base mudou, recusar a proposta obsoleta sem sobrescrever o trabalho alheio e indicar o que consultar de novo. Regiões distintas podem compartilhar uma estrada, um grafo ou um prefab.

`diff` compara revisões por região e ID. Em `regions`, `cells` lista células, `window` indica a janela com fim exclusivo e `all` indica efeito global. Desfazer e refazer atuam sobre uma transação inteira. Um **snapshot** é um ponto de restauração nomeado, independente do último comando. Gere a prévia com `./bar snapshot restore --name marco --preview --json > retorno.json` e aplique com `./bar snapshot restore --name marco --proposal retorno.json`. Se a cena mudou no intervalo, gere outra prévia.

### Provas de aceite

1. **Paridade:** aplicar pelo editor e pelo CLI a mesma alteração sobre bases idênticas. Comparar o mundo reaberto e a recusa de uma posição inválida.
2. **Atomicidade e recuperação:** falhar na última operação de uma receita e verificar que nenhum arquivo de autoria mudou. Aplicar a receita válida, examinar o diff, desfazer, refazer e restaurar o snapshot.
3. **Concorrência:** dois agentes consultam a mesma revisão. Um grava; o outro tenta aplicar uma proposta desatualizada. Preservar a primeira edição e permitir nova prévia. Repetir com regiões independentes e com uma via compartilhada.
4. **Geração:** repetir a receita do cenário de 4 × 4 km, variar uma semente e comparar os IDs afetados. Preservar exclusões, elementos protegidos e regiões sem dependência.
5. **Validação espacial e visual:** localizar objetos flutuantes, sobreposições, buracos e caminhos inacessíveis. Entregar coordenadas e IDs, minimapa, vista aérea e mapas de altura, densidade, colisão, iluminação e desempenho. Comparar capturas com câmera, horário e clima fixos.
6. **Orçamento regional:** informar triângulos, chamadas de desenho, RAM e VRAM por região. Separar estimativas de medições em execução, identificar dados indisponíveis e apontar excessos sem reduzir qualidade automaticamente.
