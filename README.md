# Baraggan Engine

Engine 3D em C++23 e Vulkan para jogos de casas, bairros e investigação, com editor próprio. Gratuita e de código aberto, sob a licença [MIT](LICENSE).

**0.1.0-pre-alpha.** Os formatos de arquivo ainda podem mudar. Linux x64 testado numa GeForce RTX 4050; port experimental para Windows x64. Ambos exigem Vulkan 1.3.

![Editor com a Casa de exemplo](docs/editor.jpg)

## O que faz

- **Casas e bairros:** desenhe cômodos, paredes, portas, escadas e ruas na planta ou direto na cena 3D.
- **Luz:** iluminação indireta calculada no preparo, sol, chuva, tempestade, lanterna e luz volumétrica nas janelas.
- **Destruição:** paredes, lajes e escadas quebram de verdade durante o jogo.
- **Blueprints:** ligue objetos, luzes, sons e personagens sem escrever código. A Biblioteca traz 62 mecânicas prontas, como vestígios, conversa, câmeras, criaturas e pagamento.
- **Personagens e criaturas:** andar por captura de movimento, rotinas, percepção e um criador de criaturas.
- **Terminal:** o que o editor grava também se faz por comando, com a mesma validação e o mesmo desfazer.
- **Exportação:** gera uma pasta com o jogo, que abre sem a engine e sem Python.

## Trama — um diferencial gráfico da Baraggan

A **Trama** reduz o trabalho da GPU sem baixar a resolução, simplificar a geometria ou diminuir o número de amostras de sombra. A engine faz isso automaticamente, sem exigir que o criador prepare uma segunda versão dos materiais.

Nas sombras, a Trama agrupa leituras do mapa de profundidade. Nas superfícies, a **Trama Fio** escolhe o shader antes de desenhar cada lote. Assim, uma parede opaca pode dispensar os testes por pixel necessários para recortar as folhas de uma planta.

No giro de câmera pela sala em **1080p nativo**, a Trama Fio reduziu o tempo mediano de GPU por quadro de **9,601 para 6,935 ms (−27,77%)** numa RTX 4050 Laptop, sem janela nem DLSS. O resultado vale para esse percurso. Veja [como a Trama funciona, as comparações de imagem e como repetir os ensaios](TRAMA.md).

## Instalar

**Linux:** extraia `Baraggan-<versão>-linux-x86_64.tar.gz` e execute `./baraggan`.

**Windows 10 (1903+) ou 11:** instale o [Visual C++ Redistributable x64](https://aka.ms/vs/17/release/vc_redist.x64.exe), extraia o ZIP completo e abra `Baraggan.cmd`. O pacote traz Python e as bibliotecas de preparo.

Nos exemplos, substitua `./engine/run` pelo lançador do pacote. **Ajuda** (F1) reúne os tutoriais offline. No terminal: `./engine/run help --search "planta"`.

Os pacotes dispensam compilador e instalação separada de Python. No Linux use Ubuntu 24.04, Fedora 39, Debian 13 ou mais novos.

**A partir do código:** `./engine/pacote/montar.sh PASTA` gera esse pacote com o Docker. Para compilar direto na sua máquina:

Requisitos: driver com Vulkan 1.3, compilador C++23, CMake 3.24, Ninja, SDL 3.4, Python 3.10 com NumPy e Pillow, e [Slang](https://github.com/shader-slang/slang/releases). No Ubuntu 26.04:

```bash
sudo apt install g++ cmake ninja-build libsdl3-dev libvulkan-dev \
    libglm-dev libvulkan-memory-allocator-dev libembree-dev \
    python3-numpy python3-pil
```

Deixe `slangc` no `PATH`. `./engine/run doctor` mostra o que falta.

No Windows 10 (1903+) ou 11, instale o [MSYS2](https://www.msys2.org) em `C:\msys64` e, no terminal **UCRT64** dele:

```bash
pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,sdl3,glm,embree,libsndfile,python,python-numpy,python-pillow} \
    mingw-w64-ucrt-x86_64-vulkan-{headers,loader,memory-allocator}
```

Extraia o Slang para Windows em `baraggan-sdk\slang`, ao lado da pasta `engine`, ou deixe `slangc` no `PATH`. Daí em diante use o PowerShell ou o Prompt comum, com `run.cmd` no lugar de `run`:

```bat
engine\run.cmd build --engine-only
engine\run.cmd doctor
engine\run.cmd projects
```

Se o MSYS2 estiver em outra pasta, aponte `BARAGGAN_MSYS` para ela (por exemplo, `D:\msys64`).

## Primeiro projeto

```bash
./engine/run projects
```

1. Escolha **Novo projeto**, dê um nome e comece por **Casa de exemplo** (uma investigação curta, já jogável), **Casa vazia** ou **Bairro inicial**. O editor abre na hora e mostra o primeiro preparo, que leva cerca de um minuto. **Esc** ou **Projetos** cancela e volta à lista; se algo falhar, a mesma tela diz como corrigir e oferece **Tentar novamente**.
2. Na aba **Cena**, mova a câmera com o botão direito e `W A S D`. Arraste um modelo da **Biblioteca** para o cômodo.
3. Na aba **Planta**, puxe uma parede para mudar o tamanho do cômodo.
4. Em **Biblioteca > Blueprints > Prontos**, arraste o **Quadro de luz** até um objeto: acioná-lo no jogo corta e religa a energia. Também dá para criar um blueprint do zero.
5. **Ctrl+S** salva. **F5** joga a partir da opção escolhida em **Teste**. Para uma ocorrência, use **Preparar a cena** se o editor pedir.
6. **Arquivo > Exportar jogo** grava o jogo pronto em `exportado/`.

O mesmo começo pelo terminal:

```bash
./engine/run project new --name "Meu Jogo" --dir ~/jogos --template exemplo
./engine/run --project ~/jogos/"Meu Jogo" editor
./engine/run --project ~/jogos/"Meu Jogo" project export --dir ~/saida
```

O [guia de primeiros passos](GUIA.md) joga, muda e exporta a Casa de exemplo.

![A investigação da Casa de exemplo](docs/jogo.jpg)

## Desenvolver a engine

O [padrão de projeto da Baraggan](PADRAO.md) mostra onde implementar uma funcionalidade, quais dependências são permitidas e como validá-la. O código nativo fica em `src/`, os shaders do jogo em `shaders/` e as ferramentas de autoria em `scene/`.

## Como um projeto é organizado

A estrutura abaixo é a do **jogo**, não a do motor.

```text
MeuJogo/
  projeto.json     nome, planta e bairro iniciais
  elencos.json     elencos das ocorrências e suas provas (opcional)
  cenas/           plantas, bairros e modelos importados
  ocorrencias/     missões
  criaturas/       fichas de espécies
  modelos/         móveis e objetos
  vozes/           gravações
  .umbra/          arquivos gerados, fora do Git
```

## Limites conhecidos

- O editor e o jogo são só em português.
- A exportação gera um jogo para o sistema que está executando o editor. DLSS e o comando `bench` são exclusivos da versão Linux.
- Numa ocorrência (pasta `ocorrencias/`), os blueprints comandam as criaturas declaradas no manifesto. Uma criatura do elenco continua sob a lógica própria de `behavior` e `consequences`. No modo livre, as criaturas vêm da cena.

Componentes de terceiros e suas licenças: [TERCEIROS.md](TERCEIROS.md).
