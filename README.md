# Umbra

Engine 3D em C++23 e Vulkan para jogos de casas, bairros e investigação, com editor próprio. Gratuita e de código aberto, sob a licença [MIT](LICENSE).

Está em desenvolvimento: formatos de arquivo ainda podem mudar. Hoje só funciona no Linux e foi testada numa GeForce RTX 4050.

![Editor com a Casa de exemplo](docs/editor.jpg)

## O que faz

- **Casas e bairros:** desenhe cômodos, paredes, portas, escadas e ruas na planta ou direto na cena 3D.
- **Luz:** iluminação indireta calculada no preparo, sol, chuva, tempestade, lanterna e luz volumétrica nas janelas.
- **Destruição:** paredes, lajes e escadas quebram de verdade durante o jogo.
- **Blueprints:** ligue objetos, luzes, sons e personagens sem escrever código. A Biblioteca traz 62 mecânicas prontas, como vestígios, conversa, câmeras, criaturas e pagamento.
- **Personagens e criaturas:** andar por captura de movimento, rotinas, percepção e um criador de criaturas.
- **Terminal:** o que o editor grava também se faz por comando, com a mesma validação e o mesmo desfazer.
- **Exportação:** gera uma pasta com o jogo, que abre sem a engine e sem Python.

## Instalar

**Pacote pronto:** extraia `Umbra-<versão>-linux-x86_64.tar.gz` e execute `./umbra`. Não precisa de compilador nem de Python; só de um driver com Vulkan 1.3 e de um Linux de 2024 em diante (Ubuntu 24.04, Fedora 39, Debian 13 ou mais novos). Nos comandos abaixo, troque `./engine/run` por `./umbra`.

**A partir do código:** `./engine/pacote/montar.sh PASTA` gera esse pacote com o Docker. Para compilar direto na sua máquina:

Requisitos: driver com Vulkan 1.3, compilador C++23, CMake 3.24, Ninja, SDL 3.4, Python 3.10 com NumPy e Pillow, e [Slang](https://github.com/shader-slang/slang/releases). No Ubuntu 26.04:

```bash
sudo apt install g++ cmake ninja-build libsdl3-dev libvulkan-dev \
    libglm-dev libvulkan-memory-allocator-dev libembree-dev \
    python3-numpy python3-pil
```

Deixe `slangc` no `PATH`. `./engine/run doctor` mostra o que falta.

## Primeiro projeto

```bash
./engine/run projects
```

1. Escolha **Novo projeto**, dê um nome e comece por **Casa de exemplo** (uma investigação curta, já jogável), **Casa vazia** ou **Bairro inicial**. O primeiro preparo leva cerca de um minuto.
2. Na aba **Cena**, mova a câmera com o botão direito e `W A S D`. Arraste um modelo da **Biblioteca** para o cômodo.
3. Na aba **Planta**, puxe uma parede para mudar o tamanho do cômodo.
4. Em **Biblioteca > Blueprints > Prontos**, arraste o **Quadro de luz** até um objeto: acioná-lo no jogo corta e religa a energia. Também dá para criar um blueprint do zero.
5. **F5** joga na hora. **Ctrl+S** salva.
6. **Arquivo > Exportar jogo** grava o jogo pronto em `exportado/`.

O mesmo começo pelo terminal:

```bash
./engine/run project new --name "Meu Jogo" --dir ~/jogos --template exemplo
./engine/run --project ~/jogos/"Meu Jogo" editor
./engine/run --project ~/jogos/"Meu Jogo" project export --dir ~/saida
```

O [guia de primeiros passos](GUIA.md) joga, muda e exporta a Casa de exemplo.

![A investigação da Casa de exemplo](docs/jogo.jpg)

## Como um projeto é organizado

```text
MeuJogo/
  projeto.json     nome, planta e bairro iniciais
  cenas/           plantas, bairros e modelos importados
  ocorrencias/     missões
  criaturas/       fichas de espécies
  modelos/         móveis e objetos
  vozes/           gravações
  .umbra/          arquivos gerados, fora do Git
```

## Limites conhecidos

- O editor e o jogo são só em português.
- Exportação só para Linux.
- Numa ocorrência (pasta `ocorrencias/`), os blueprints comandam as criaturas declaradas no manifesto. Uma criatura do elenco continua sob a lógica própria de `behavior` e `consequences`. No modo livre, as criaturas vêm da cena.

Componentes de terceiros e suas licenças: [TERCEIROS.md](TERCEIROS.md).
