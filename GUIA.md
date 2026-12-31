# Primeiros passos na Baraggan Engine

Este guia parte da **Casa de exemplo**, joga a investigação pronta, muda uma parte dela e termina com um jogo exportado. Nenhum passo pede código. Se você usa o pacote pronto, troque `./engine/run` por `./baraggan` no Linux ou `Baraggan.cmd` no Windows. **F1** abre a aba **Ajuda** com busca e um tour opcional. No terminal, use `./engine/run help` ou `./engine/run help --search "iluminação"`.

## Projetos com mundo aberto

Com `mundo` no `projeto.json`, `./engine/run editor` abre a aba **Mundo**. O mapa inteiro é a cena de jogo. As regiões delimitam bairros; uma casa é uma instância de uma planta, não uma fase. Selecione a casa no mundo, edite o interior e volte à vista anterior. Em **Ocorrências**, crie um contrato, marque a chegada, delimite a área e vincule as casas, pistas e regras. Salve antes de jogar.

Na primeira abertura, a tela de carregamento acompanha o preparo do mundo inteiro. O editor libera os controles quando a cena completa está pronta, sem trocar o terreno ou a iluminação durante a edição. Nas próximas aberturas, o editor reutiliza os pacotes atualizados. Durante o preparo, **Esc** volta aos projetos.

Em **Mundo → Vegetação e PCG**, escolha um modelo e ajuste **Densidade** de 0% a 100%. O controle muda a quantidade de plantas sem mudar o raio. Em 0% o pincel não planta; em 100% ainda respeita o espaçamento mínimo e os obstáculos. Clique ou arraste no terreno, confira a prévia e escolha **Salvar vegetação** ou **Cancelar**. No terminal, use `./bar scatter forest` com `--path`, `--brush-radius` e `--density` de 0 a 1.

Em **Mundo → Terreno**, arraste para esculpir. **Esc** desfaz o traço em andamento. Ao soltar, o editor valida a mudança e atualiza as regiões atingidas, inclusive vizinhas quando a borda, a luz ou uma via dependem do trecho. Escolha **Salvar relevo** para confirmar ou **Cancelar** para voltar ao terreno salvo. Em **Expandir mapa**, acrescente regiões inteiras sem refazer o interior. Criar o terreno, mudar o espaçamento ou o tamanho das regiões ainda exige preparo completo.

Em **Pintura**, o catálogo aceita até 64 materiais e cada região pode misturar até seis, contando as bordas. Se o traço exceder esse limite, o editor recusa a alteração sem gravar. Com mais de seis materiais no catálogo, use até 64 regiões por eixo.

Com o terreno ativo, editar uma casa não exige preparar o mapa inteiro. Mover um móvel atualiza a peça; alterar a planta atualiza a casa e as áreas que recebem sua sombra. Ao mover o lote, a fundação acompanha a casa e o editor atualiza a origem e o destino. Se editar o arquivo de uma planta compartilhada, a alteração vale para todas as casas que a usam. Para mudar só uma delas, abra a instância no editor ou use `./bar building interior --house ID`. Na vista do mundo, o editor acompanha a troca dos arquivos de textura em uso. Materiais novos entram no atlas sem trocar os IDs dos anteriores.

| Teste | Comando equivalente |
|---|---|
| Jogar mundo | `./engine/run editor --campanha` |
| Jogar daqui | `./engine/run editor --campanha --inicio X Z GRAUS` |
| Jogar ocorrência | `./engine/run case --ocorrencia ID` |
| Continuar campanha de teste | `./engine/run editor --continuar-campanha` |

A campanha do editor fica em `.umbra/campanha-teste` dentro do projeto. A abertura direta de uma ocorrência usa um ensaio separado. Para testar mudanças antes de salvar, use **Simular o rascunho nesta janela** na aba **Teste**.

No jogo, entre na área de uma ocorrência ou aguarde uma ligação. Abra **Contratos** com **F4** ou pelo menu de pausa. Aceite, escolha **Ir direto ao local** para viajar ou **Ir pelo mapa** para marcar o caminho e, no local, inicie a ocorrência. Só um contrato fica em curso. Suspender permite explorar e retomar depois. O relógio, os itens e as alterações no mundo acompanham a partida. **F5** salva e **F9** carrega.

**Caminhonete.** Use **E** junto à porta para entrar. Na cabine, **R** liga ou desliga o motor, **W** acelera, **A/D** viram e **S** freia. Para dar ré, pare, solte e aperte **S** de novo. Use **Espaço** para o freio de mão. Pare onde houver espaço ao lado da porta e pressione **E** para descer. A pé, abra **Tab** junto à caçamba para acessar o estoque.

| Na cabine | Ação |
|---|---|
| Mouse / `Z` | Olhar / alternar cabine, câmera externa e ombro |
| `L` / `H` | Faróis / buzina |
| `Q` / `Y` / `T` | Limpadores / pisca-alerta / rádio |
| `B` | Desvirar o veículo |
| `O` / `P` | Reduzir / subir marcha no câmbio manual |

No controle, use os gatilhos para acelerar e frear e o analógico esquerdo para virar. Consulte a roda **Cabine** para os comandos a bordo. A pé, junto ao compartimento de transporte, **G** embarca ou descarrega a criatura.
Em **Controles → Balanço na cabine**, reduza o movimento da câmera sem mudar a suspensão.

**Configurar o veículo.** Abra **Biblioteca → Veículos**. **Modelo e peças** vincula os nós de raiz do GLB aos movimentos. Os pivôs vêm do arquivo. **Cabine e carga** ajusta os pontos locais, em metros. Em **Direção**, confira tração, câmbio e suspensão. **Ensaiar** valida os vínculos e calcula raio de curva e limites teóricos por marcha sem gravar. **Salvar veículo** publica no projeto e **Desfazer** recupera a ficha anterior.

No terminal, `./engine/run vehicle show --json` devolve `definition` e `revision`. Edite uma cópia de `definition` e use `./engine/run vehicle preview --revision REV --definition ficha.json`. Para trocar o modelo, acrescente `--file modelo.glb` ou `--file modelo.gltf`. Troque `preview` por `apply` para gravar. Para voltar, use `./engine/run vehicle undo --revision NOVA_REV`.

Para ver os nós e pivôs de uma nova malha antes de vinculá-la, use **Importar modelo** ou `./engine/run vehicle inspect --revision REV --file modelo.glb --json`. Somente **Salvar veículo** (`apply`) troca o modelo ativo.

Nos **Blueprints**, procure **Veículos**. Use `veiculo.estado` para ler velocidade, motor e ocupação. Embarque, desembarque, motor e destino têm uma saída **recusado** com o motivo. Para reagir a uma viagem, use os eventos de embarque, saída, colisão, estacionamento ou entrada em uma região nomeada.

**Vaga de chegada.** Em **Ocorrências → Ponto de chegada**, use **Marcar vaga na mira**. Ajuste o ponto e a direção em **Estacionamento**. Na chegada embarcada, a vaga posiciona a câmera e a saída. No terminal, edite `abertura.estacionamento` no manifesto de `./bar occurrence show --id ID --json`: `posicao` é `[X,Y,Z]` no mundo e `graus` gira de +X para +Z. Confira com `./bar occurrence save --manifest arquivo.json --token TOKEN --preview`. Use `--proposal` com a proposta devolvida para confirmar.

A vaga vale só na primeira entrada no contrato. Ao suspender ou retomar, você continua no mesmo banco ou a pé, e a caminhonete fica onde estava. Para iniciar uma ocorrência com chegada a pé, desça antes.

## 1. Criar e jogar

1. Execute `./engine/run projects`, escolha **Novo projeto**, dê um nome e selecione **Casa de exemplo**.
2. Quando o editor abrir, aperte **F5**.
3. Escolha a dificuldade com `1`, `2` ou `3`.

**Jogar** e **F5** seguem o ponto de partida da aba **Teste**. Se houver uma única ocorrência para o lugar aberto, ela é selecionada automaticamente e o jogo abre em outra janela. Se houver várias, escolha uma em **Ocorrências**. Salve as alterações. O editor prepara a ocorrência se o pacote estiver ausente ou desatualizado. Para testar só a cena, inclusive alterações não salvas, escolha **Começo da cena** em **Teste**. **Shift+F5** testa da câmera atual.

A casa tem um morador, três vestígios e um pagamento:

| Tecla | O que faz |
|---|---|
| `W A S D` e mouse | Andar e olhar |
| `E` | Abrir portas, conversar com Tomás e receber |
| `O` | Registrar o vestígio na mira: livros na sala, cômoda no quarto, armário na cozinha |
| Botão direito (segurar) ou `Z` (alternar) | Firmar a mira com uma arma equipada |
| Botão esquerdo ou `Enter` | Disparar com a arma equipada |
| `N` | Abrir o caderno |
| `F5` e `F9` | Salvar e carregar, no jogo exportado |
| `Esc` | Fechar o painel; no teste do editor, voltar à edição |

O canto da tela mostra o objetivo atual. Com os três vestígios, volte a Tomás e aperte `E` para receber.

## 2. Mudar a casa

- **Mover um móvel:** na aba **Cena**, clique nele, escolha **Mover** e arraste. Deixe uns 80 cm livres nas passagens.
- **Pôr um móvel:** arraste um modelo da **Biblioteca** para o piso. **Arquivo > Importar modelo** traz os seus.
- **Aumentar um cômodo:** na aba **Planta**, puxe a parede.
- **Criar um objeto vazio no terreno:** na aba **Cena**, clique no chão fora da casa e escolha **Criar objeto vazio aqui** no Inspetor. Se estiver vendo o bairro inteiro, abra primeiro a casa à qual o objeto vai pertencer.
- **Ganhar espaço:** minimize a lista, o Inspetor ou a gaveta pelo botão **−**. Para trazê-los de volta, use o menu **Ver**. **Ctrl+B** alterna a gaveta e **Ctrl+Espaço** alterna a tela limpa.
- **Escolher onde a partida começa:** leve a câmera ao lugar, clique em **Casa A** na lista da esquerda e, em **Começo da partida**, use **Usar esta vista**.
- **Trocar a cor da fachada de uma casa:** abra a planta do bairro, selecione a casa e escolha **Cor da fachada**. A cor vale para as paredes externas, as empenas e o muro rebocado; a tinta dos cômodos não muda. No terminal, use a operação `fields` com `color` na proposta de `change preview`.
- **Ajustar a atmosfera do bairro:** abra o bairro inteiro e use **Exterior do bairro > Atmosfera** para controlar onde a neblina começa, o tom do entardecer, a umidade do chão e o halo das altas luzes. No terminal, os mesmos ajustes ficam em `studio.exterior.atmosphere` na proposta de `change preview`.

**Ctrl+Z** desfaz e **Ctrl+S** salva.

## 3. Mudar a investigação

A investigação é um conjunto de blueprints da lista **Regras da cena**, mais os que estão nos objetos e no morador.

- **Texto de um vestígio:** clique nos livros; o texto está nos ajustes do blueprint, no inspetor.
- **Um vestígio novo:** em **Biblioteca > Blueprints > Prontos**, arraste **Vestígio** até outro objeto e escreva o texto. Para ele ser obrigatório, abra a regra **Desfecho por vestígios** e aumente o total.
- **As falas de Tomás:** clique nele e edite as falas. Cada uma com título vira uma pergunta.
- **Os objetivos:** abra a regra **rota** e troque os três textos.
- **Quem paga e quanto:** o pagador é o personagem com a propriedade `pagador`; o valor fica na regra **Pagamento**.

Para ver ou mudar como uma mecânica funciona por dentro, abra o blueprint dela na aba **Blueprint**. O projeto tem a própria cópia: suas mudanças não alteram a engine.

### Blueprints em texto compacto

Salve como `luz.bp` e troque os IDs pelos dos interruptores e luzes da sua cena:

```text
blueprint Interruptor(luz)
  ao iniciar:
    acender(luz)
  ao acionar:
    alternar(luz)

A/wall/sala/east/entrada/switch → Interruptor(A/light/sala-teto)
A/wall/cozinha/north/corredor/switch -> Interruptor(A/light/cozinha)
```

```bash
./engine/run --project "$P" blueprint preview --text luz.bp --json > proposta.json
./engine/run --project "$P" blueprint apply --proposal proposta.json
./engine/run --project "$P" blueprint query --id Interruptor --compact > editar.bp
```

`--text -` lê da entrada padrão. Use IDs completos. As referências seguem a ordem dos parâmetros; o tipo padrão é `light`. Para outros tipos escreva, por exemplo, `porta:asset`. Eventos e ações lineares aceitam os IDs do catálogo e argumentos na ordem dos pinos de entrada, sem o pino de execução. Use aspas em textos, `true` ou `false` para booleanos e `#` no início de uma linha para comentários.

O editor abre o grafo gerado normalmente. Para continuar depois de editar visualmente, exporte de novo com `query --compact`. Cada linha contém uma lista JSON: `grafo` (nome, parâmetros, variáveis), `no` (ID, tipo, entradas, campos visuais e de operação), `fio` (origem, destino) ou `vinculo` (ID, configuração). Essa forma preserva ramificações e posições. Reimporte com `preview --text`. Grafos e vínculos com o mesmo ID são substituídos por inteiro; os omitidos permanecem. O arquivo `.bp` não é sincronizado automaticamente.

## Animações de personagens

Em **Biblioteca → Animações**, escolha **Importar animações** para conferir os esqueletos e marcar clipes de um GLB, glTF ou FBX. Preencha os créditos da fonte. No clipe, use **Ensaiar clipe** para ver recorte, velocidade, inversão e repetição sem gravar; **Salvar ajustes** confirma. Os **Marcadores** usam segundos da fonte, mesmo com recorte ou inversão. **Fonte e créditos** permite reimportar pelo ID da fonte sem trocar o ID dos clipes; **Desfazer** volta a última gravação da biblioteca.

```bash
./engine/run --project "$P" animation inspect gesto.glb
./engine/run --project "$P" animation import gesto.glb --clip Acenar --author "Nome do autor" --license CC0-1.0
./engine/run --project "$P" animation preview "$CLIPE" --trim 0.2 1.5 --marker contato=0.8
./engine/run --project "$P" animation reimport "$FONTE" --file gesto-revisto.glb
```

Troque `preview` por `set` para confirmar os ajustes; `animation undo` desfaz. Use os IDs devolvidos por `animation list` e `animation show "$CLIPE"`.

Para ensaiar em um personagem do elenco, arraste o clipe, mantenha o botão pressionado sobre **Personagens** até os cartões aparecerem e solte no cartão. A aba **Animações** volta com **Ensaio no personagem**, que mostra o destino e o perfil usado. Uma recusa não troca a última prévia nem grava vínculo. No terminal, `cast list --json` mostra o `id` e o `file` do cartão; `--expect-file` confere que a referência não mudou. Para escolher um esqueleto diretamente, use **Experimentar em outro corpo**: escolha o **Corpo**, sugira ou corrija as correspondências, confira o mapa e ensaie. **Salvar perfil** é um passo separado. Para esqueletos não humanoides, escolha **Esqueleto próprio**.

```bash
./engine/run --project "$P" animation retarget "$CLIPE" --character "$MODELO" --expect-file "$ARQUIVO_DO_CARTAO"
./engine/run --project "$P" animation bodies --all
./engine/run --project "$P" animation retarget "$CLIPE" --body "$CORPO" --pair "$OSSO_DO_CORPO=$OSSO_DA_FONTE"
./engine/run --project "$P" animation retarget "$CLIPE" --body "$CORPO" --mode proprio
```

Em **Blueprint → Animação**, abra ou crie um controlador. Arraste da biblioteca para o quadro vazio para criar um estado, ou solte sobre um estado para ajustar sua fonte. Em **Ensaio**, use **Tocar** ou **Passo** para conferir parâmetros e transições sem gravar. Antes de **Aplicar**, confira **Quem usa**: modelos e NPCs vinculados e outros controladores que o incluem. **Desfazer gravação** volta a última gravação de animação. Em **Vínculos**, escolha perfis e controlador para o modelo; os NPCs o herdam, a menos que tenham vínculo próprio. Para mudar apenas um NPC, selecione-o na cena; **Herdar do modelo** retira a escolha própria.

```bash
./engine/run --project "$P" animation controller-show "$GRAFO" --json
./engine/run --project "$P" animation controller-preview "$GRAFO" passos.json --definition grafo.json
./engine/run --project "$P" animation controller-apply "$GRAFO" grafo.json
./engine/run --project "$P" animation controller-bind --model "$MODELO" --controller "$GRAFO" --profile "$PERFIL"
./engine/run --project "$P" animation controller-bind --model "$MODELO" --instance "$NPC"
```

`passos.json` é uma lista de ações do ensaio, por exemplo `[{"step":0.25}]`; omita `--definition` para usar o grafo salvo. O último comando restabelece a herança; acrescente `--controller` para escolher outro controlador só para aquele NPC.

Em **Camadas de pose**, recorte o gesto por região para somá-lo à marcha automática sem substituir as pernas. **Movimento da raiz** é opcional: por padrão a física desloca o corpo; com a opção, a colisão continua limitando o avanço. Marcadores sinalizam um momento, mas efeitos no jogo são decididos pelo **Blueprint** comum (**Gameplay**).

Em **Somar à pose → Rosto e respiração**, os ajustes positivos ou negativos somam deltas à base; zero a mantém. Cada delta vai de -1 a +1, exceto respiração, de -1,5 a +1,5. O **Ensaio** mostra os valores ponderados pelo peso atual da camada, antes dos limites do corpo. Dor altera apenas o rosto, sem efeito clínico nem de áudio. Em JSON, um campo da camada pode ser `"adjustments":{"dor":0.5,"respiracao":-0.3}`. Antes de **Aplicar**, use `animation controller-check` e `animation controller-preview` para conferir e ensaiar sem gravar.

Use **Validar** e confira **Problemas** antes de jogar. No teste, abra **Estatísticas → Animação em execução** e escolha o NPC para ler parâmetros, estados, pesos, contatos e eventos. No terminal, `animation controller-verify` valida sem gravar, `live animation --npc "$NPC" --json` inspeciona a sessão conectada e `animation controller-prepare` prepara o pacote nativo. **Arquivo → Exportar jogo** (ou `project export --dir "$SAIDA"`) prepara e inclui o pacote; quem recebe não precisa das ferramentas de autoria. Editor e terminal usam a mesma validação e gravação.

## 4. Começar do zero

Numa **Casa vazia**, um comando põe a base de uma investigação:

```bash
P=~/jogos/"Meu Jogo"
./engine/run --project "$P" blueprint preview --library @investigacao-basica --house A --json > proposta.json
./engine/run --project "$P" blueprint apply --proposal proposta.json
```

Depois ponha **Vestígio** nos objetos, crie NPCs com falas tituladas e dê a propriedade `pagador` a quem paga. Insira **Conversa por assuntos** uma vez por casa, como regra da cena, sem vincular a cada NPC. Uma cópia antiga já vinculada continua funcionando e não é convertida automaticamente. `./engine/run blueprint library list` mostra os outros prontos, entre eles criaturas, câmeras de vigilância, socorro e porta trancada.

## 5. Entregar o jogo

**Arquivo > Exportar jogo** grava uma pasta em `exportado/`. Quem recebe abre o executável dela no mesmo sistema da exportação (`.exe` no Windows), sem instalar a engine ou o Python. Envie a pasta inteira.

## Testar sem jogar à mão

Um cenário joga a casa sozinho e acusa o passo que falhou:

```bash
./engine/run --project "$P" test scenario engine/tests/scenarios/casa-de-exemplo.json
```

Ele serve para a Casa de exemplo sem mudanças. Para testar seu jogo, copie o arquivo para `cenarios/percursos/` dentro do projeto, ajuste os passos e passe o caminho da cópia ao comando.

## Consultar e editar por automação

Use consultas pequenas antes de montar uma alteração em JSON:

```bash
./engine/run help --search luz --ids-only --limit 5 --json
./engine/run change catalog --section content --op create_light --json
./engine/run --project "$P" scene query --house A --kind door --fields id,name --limit 10 --json
./engine/run --project "$P" change preview --changes alteracoes.json --output proposta.json --summary --json
./engine/run --project "$P" change apply --proposal proposta.json --json
./engine/run --project "$P" test scenario engine/tests/scenarios/casa-de-exemplo.json --summary --json
```

Abra um item da ajuda pelo ID. Em `scene query`, use `--name` para filtrar por trecho do nome ou do ID. Se `next_offset` não for `null`, passe esse valor em `--offset` para obter a página seguinte. As páginas não incluem dependências; consulte um ID com `context entity` para ver os vínculos.

`change preview --output` exige um nome de arquivo novo e não altera a cena. O resumo mostra a revisão, os IDs afetados e o caminho da proposta; só `change apply` grava a cena. Nas recusas de `change`, consulte `detail.code`, `detail.entity` e `detail.field`; quando o erro vem de um campo dentro de uma ação, `detail.path` aponta sua posição no JSON. O resumo de cenário mostra a primeira falha e aponta o relatório completo.
