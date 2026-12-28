# Primeiros passos

Este guia parte da **Casa de exemplo**, joga a investigação pronta, muda uma parte dela e termina com um jogo exportado. Nenhum passo pede código. Se você usa o pacote pronto, troque `./engine/run` por `./umbra`.

## 1. Criar e jogar

1. Execute `./engine/run projects`, escolha **Novo projeto**, dê um nome e selecione **Casa de exemplo**.
2. Quando o editor abrir, aperte **F5**.
3. Escolha a dificuldade com `1`, `2` ou `3`.

A casa tem um morador, três vestígios e um pagamento:

| Tecla | O que faz |
|---|---|
| `W A S D` e mouse | Andar e olhar |
| `E` | Abrir portas, conversar com Tomás e receber |
| `O` | Registrar o vestígio na mira: livros na sala, cômoda no quarto, armário na cozinha |
| `N` | Abrir o caderno |
| `F5` e `F9` | Salvar e carregar, no jogo exportado |
| `Esc` | Fechar o painel; no teste do editor, voltar à edição |

O canto da tela mostra o objetivo atual. Com os três vestígios, volte a Tomás e aperte `E` para receber.

## 2. Mudar a casa

- **Mover um móvel:** na aba **Cena**, clique nele, escolha **Mover** e arraste. Deixe uns 80 cm livres nas passagens.
- **Pôr um móvel:** arraste um modelo da **Biblioteca** para o piso. **Arquivo > Importar modelo** traz os seus.
- **Aumentar um cômodo:** na aba **Planta**, puxe a parede.
- **Escolher onde a partida começa:** leve a câmera ao lugar, clique em **Casa A** na lista da esquerda e, em **Começo da partida**, use **Usar esta vista**.

**Ctrl+Z** desfaz e **Ctrl+S** salva.

## 3. Mudar a investigação

A investigação é um conjunto de blueprints da lista **Regras da cena**, mais os que estão nos objetos e no morador.

- **Texto de um vestígio:** clique nos livros; o texto está nos ajustes do blueprint, no inspetor.
- **Um vestígio novo:** em **Biblioteca > Blueprints > Prontos**, arraste **Vestígio** até outro objeto e escreva o texto. Para ele ser obrigatório, abra a regra **Desfecho por vestígios** e aumente o total.
- **As falas de Tomás:** clique nele e edite as falas. Cada uma com título vira uma pergunta.
- **Os objetivos:** abra a regra **rota** e troque os três textos.
- **Quem paga e quanto:** o pagador é o personagem com a propriedade `pagador`; o valor fica na regra **Pagamento**.

Para ver ou mudar como uma mecânica funciona por dentro, abra o blueprint dela na aba **Blueprint**. O projeto tem a própria cópia: suas mudanças não alteram a engine.

## 4. Começar do zero

Numa **Casa vazia**, um comando põe a base de uma investigação:

```bash
P=~/jogos/"Meu Jogo"
./engine/run --project "$P" blueprint preview --library @investigacao-basica --house A --json > proposta.json
./engine/run --project "$P" blueprint apply --proposal proposta.json
```

Depois ponha **Vestígio** nos objetos, crie NPCs com falas tituladas e dê a propriedade `pagador` a quem paga. Insira **Conversa por assuntos** uma vez por casa, como regra da cena, sem vincular a cada NPC. Uma cópia antiga já vinculada continua funcionando e não é convertida automaticamente. `./engine/run blueprint library list` mostra os outros prontos, entre eles criaturas, câmeras de vigilância, socorro e porta trancada.

## 5. Entregar o jogo

**Arquivo > Exportar jogo** grava uma pasta em `exportado/`. Quem recebe abre o executável dela no Linux, sem a engine e sem Python.

## Testar sem jogar à mão

Um cenário joga a casa sozinho e acusa o passo que falhou:

```bash
./engine/run --project "$P" test scenario engine/scene/scenarios/casa-de-exemplo.json
```

Ele serve para a Casa de exemplo sem mudanças. Copie o arquivo e ajuste os passos para o seu jogo.
