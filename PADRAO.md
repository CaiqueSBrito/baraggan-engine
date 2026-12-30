# Padrão de projeto da Baraggan Engine

**Escolha a pasta pela responsabilidade, não pela primeira casa que usou a função.** Uma porta que abre é mecânica. Qual porta começa trancada é dado do jogo. O botão que muda a fechadura é autoria. Não grave as três decisões no painel.

Os caminhos deste guia partem de `engine/`, salvo os comandos, executados na raiz do repositório. Para criar um jogo, consulte o [guia de uso](GUIA.md).

## Onde começar

| Quero alterar… | Abra primeiro | Limite |
| --- | --- | --- |
| Inicialização, lançador, opções | `src/app/main.cpp`, `menu.cpp`, `settings.cpp` | Conectar componentes, não implementar as regras da partida. |
| Janela de autoria, Inspetor, Ajuda | `src/editor/` | Painéis e ferramentas. Não manter uma segunda versão da validação. |
| Aparência, fontes, controles compartilhados | `src/ui/skin.hpp`, `editor_ui.hpp`, `workspace.hpp` | Reutilizar a identidade existente. A interface da partida também fica em `ui/`. |
| Planta carregada, bairro, luzes, navegação | `src/world/` | Usar o contrato de sala pertinente: geometria, conteúdo, luzes, som ou vínculos. |
| Quadro Vulkan, materiais e passes | `src/render/`, `shaders/` | Desenhar os dados recebidos, sem consultar o editor. O cálculo de luz do preparo fica em `scene/daylight*`. |
| Colisão, destruição, corpos físicos | `src/physics/`, `physics.cmake` | Manter os requisitos da biblioteca de física na ponte com o motor. |
| Personagens e criaturas, poses, som | `src/actors/`, `src/animation/`, `src/audio/` | Separar decisões do agente de como o movimento ou áudio é reproduzido. |
| Ações, interação, suporte dos pés, partida | `src/gameplay/` | Mecânica reutilizável, sem nomes de moradores, horários ou coordenadas de um caso. |
| Nós, execução de grafos, tabelas de nomes | `src/blueprint/`, `src/catalog/` | Compartilhar o catálogo com o autor de cenas; não transcrever listas para Python. |
| Integração e regras de ocorrência | `src/case/` | Adaptadores nativos, comportamento e consequências. Conteúdo editável pertence ao projeto do jogo. |
| Arquivos, controles, sockets, integração Windows | `src/platform/`, `scene/host.py` | Confinar diferenças de sistema operacional à integração que precisa delas. |
| Perfil, replay, controle local | `src/diagnostics/`, `scene/diagnostics.py` | Instrumentação não decide a regra de jogo. |
| Terminal, gravação, desfazer, preparo, exportação | `scene/` | Entradas em `dev.py` e `project.py`. Manter o mesmo caminho de autoria usado pelo editor. |
| Provas | `scene/test_*.py`, `tests/native/`, `tests/scenarios/` | Python conduz os testes; as sondas C++ exercitam o motor. Distribua em `tests/scenarios/` apenas exemplos jogáveis sem projetos externos. |
| Distribuição | `pacote/`, `CMakeLists.txt`, `licencas/` | Entregar os recursos lidos em execução, não a árvore de testes. |

`assets/` contém recursos que acompanham a engine; `templates/`, os projetos iniciais; `blueprints/`, a biblioteca pronta. No repositório, `projeto/` é irmão de `engine/`: é um jogo local, não um requisito para abrir outro projeto. Não escreva fontes em `engine/build/` nem em `<jogo>/.umbra/`. São saídas geradas. Não as limpe como parte de uma mudança de código.

Roteiros específicos de um jogo ficam em `<jogo>/cenarios/percursos/` e são executados com `test scenario ARQUIVO.json`.

### Código e dados opcionais do jogo

- Sem `modulo` em `projeto.json`, o motor não carrega biblioteca do projeto. Para regras próprias, coloque o código em `<jogo>/nativo/` e o nome sem extensão em `modulo`. Use a mesma versão do motor e o mesmo compilador. `./engine/run --project PASTA build --module` executa o CMake desse projeto e autoriza o binário local. Só faça isso com código confiável.
- O alvo `modulo` grava `<jogo>/.umbra/modulos/NOME.so` ou `NOME.dll`. Para uma biblioteca recebida e verificada, `./engine/run --project PASTA module-trust` autoriza essa versão na máquina. A autorização não acompanha o projeto. A exportação inclui o módulo, a distribuição do editor não.
- `elencos.json` define os elencos da ocorrência. Cada um traz `rotulo`, `hospedeiro`, `cabine`, `especies` e `provas` (`id`, `titulo`, `nota`); sem o arquivo, o projeto só tem ocorrências sem elenco. Depois de mudar as provas, gere a tabela do módulo com `python3 engine/scene/casts.py ELENCO <jogo>/nativo/provas.inc`. `conjuntos.json` ajusta valores de blueprints ao inseri-los, por conjunto, pronto e variável. Exemplo: `{"ocorrencia":{"veiculo-abrigo":{"aviso_saiu":"Você desembarcou."}}}`. As cenas já gravadas mantêm seus próprios valores.

## Regras de dependência

- `app` conecta editor, partida e adaptadores. O editor pode usar o mundo; o mundo não deve conhecer janelas. O renderizador recebe dados de desenho, não `Editor`.
- O caso usa as mecânicas. Uma mecânica não inclui `case.hpp`, `behavior.hpp`, `consequences.hpp` ou `incident.hpp`, nem por outro cabeçalho. Passe só os dados necessários. Antes de incluir `exploration.hpp`, procure um contrato menor.
- `scene/test_boundaries.py` verifica dependências transitivas e registra integrações existentes. Uma exceção antiga não autoriza outra. Ao remover a última dependência, retire a entrada correspondente.
- A interface gráfica e o terminal chamam a mesma operação de validação, gravação e histórico. Uma ação nova de autoria precisa do comando equivalente. Justifique no registro de `scene/test_parity.py` qualquer exceção genuinamente visual.
- Use `scene/project.py` para resolver caminhos do jogo ativo. Não baseie caminhos no diretório de trabalho. Preserve os identificadores dos formatos e saves: `venn` em um manifesto ou no namespace C++ não é um caminho do código-fonte.

## Como acrescentar uma função

**Exemplo: uma opção de porta no Inspetor.** Defina o campo e sua validação na autoria em `scene/`, incluindo o comportamento de uma cena antiga sem o campo. Exponha a operação no terminal e conecte `src/editor/editor_inspector.cpp` à mesma operação. Se ela afeta a partida, leve o dado pelo preparo ao contrato de mundo e consuma-o na mecânica. Verifique edição válida, recusa sem alterar o arquivo, desfazer, reabrir e jogar. Atualize `scene/tutorials.json` para a Ajuda e a CLI.

**Exemplo: novo nó de energia.** Use os arquivos `energia` de `src/blueprint/nodes/` como referência. Descreva as entradas e saídas no `.inc`, implemente o nó no `.cpp` e só altere `domains/` se a ligação ao mundo mudar. Para um domínio novo registre também o catálogo em `nodes.inc` e os cabeçalhos agregadores em `nodes/all.hpp` e `domains/all.hpp`. Verifique tanto a validação do grafo quanto o resultado na partida. Um exemplo pronto para o usuário vai em `blueprints/`, não no executor.

### Convenções de arquivo

1. Nome curto em inglês, `snake_case`, dentro do domínio. Texto visível em português. Use `.hpp` para contrato e `.cpp` para implementação. Inclua o cabeçalho diretamente com caminho relativo ao arquivo, por exemplo `../world/room_geometry.hpp` a partir de `src/gameplay/`.
2. Use o módulo existente enquanto ele tiver a mesma responsabilidade. Não crie `misc`, `utils`, uma classe-base ou um registro global para um único consumidor.
3. Registre a nova unidade no alvo correto do CMake. `nodes/` e `domains/` já são coletados pelo CMake. Para shaders, declare também os arquivos incluídos que exigem recompilação. Para dados lidos em execução, confira a instalação e os pacotes Linux e Windows.
4. Ao mover um arquivo, atualize também os leitores de catálogos, sondas, diagnósticos, geradores e documentos ativos. Não mantenha uma segunda cópia no caminho anterior.

## Antes de entregar

Execute na raiz, com o monitor ativo. Código 75 significa falta temporária de recursos: aguarde e repita o comando.

```sh
python3 tools/monitor.py run -- env PYTHONPATH=engine/scene python3 -m unittest test_boundaries test_parity
python3 tools/monitor.py run -- ./engine/run build --engine-only
python3 tools/monitor.py run -- ./engine/run help --search planta
```

Rode também os testes da função alterada e de seus consumidores. Para uma sonda nativa, compile primeiro e confirme que o teste não foi pulado. Para mudanças visuais, confira o editor real em 1280×720 e em uma janela maior. Para distribuição, use uma pasta de teste com espaços, crie uma Casa de exemplo, prepare, exporte e abra o jogo fora do editor. Registre em qual sistema ele rodou: Wine não é uma validação em Windows nativo.

## Referências de organização

- [Godot — Introduction to editor development](https://docs.godotengine.org/en/stable/engine_details/editor/introduction_to_editor_development.html): direção das dependências entre editor e motor.
- [Unreal Engine — Directory Structure](https://dev.epicgames.com/documentation/en-us/unreal-engine/unreal-engine-directory-structure): separação entre código do motor, projeto, conteúdo e saídas de compilação.

A Baraggan usa essas distinções sem replicar a hierarquia completa das duas engines. Cada pasta acima corresponde a uma responsabilidade que já existe no código.
