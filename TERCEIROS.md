# Componentes de terceiros

O código da engine usa a licença MIT (`LICENSE`). Os componentes abaixo mantêm a própria licença. **Arquivo > Exportar jogo** põe os avisos dos que acompanham o jogo em `licencas/`; mantenha essa pasta ao distribuir.

## Vão no jogo exportado

| Componente | Uso | Licença |
|---|---|---|
| [Dear ImGui](https://github.com/ocornut/imgui) 1.91.9b | Interface | MIT |
| [nlohmann/json](https://github.com/nlohmann/json) 3.12.0 | Dados | MIT |
| [Jolt Physics](https://github.com/jrouwe/JoltPhysics) 5.7.0 | Física | MIT |
| [meshoptimizer](https://github.com/zeux/meshoptimizer) 1.3 | Malhas | MIT |
| [SDL](https://github.com/libsdl-org/SDL) 3.4 | Janela, som e controle | zlib |
| [GLM](https://github.com/g-truc/glm) | Matemática | MIT |
| [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) | Memória de vídeo | MIT |
| [Vulkan-Loader](https://github.com/KhronosGroup/Vulkan-Loader) e [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | Vulkan | Apache 2.0 |
| [libstdc++ e libgcc](https://gcc.gnu.org/onlinedocs/libstdc++/manual/license.html), quando a engine foi compilada na sua máquina | Biblioteca do compilador | GPL 3 com a exceção de tempo de execução do GCC |
| [Noto Sans](https://fonts.google.com/noto) | Fonte | SIL OFL 1.1 (`assets/Fonts/OFL.txt`) |
| [IBM Plex](https://github.com/IBM/plex) Sans e Mono | Fontes do editor | SIL OFL 1.1 (`assets/Fonts/IBMPlex.txt`) |
| [Oxanium](https://github.com/sevmeyer/oxanium) | Fonte da assinatura | SIL OFL 1.1 (`assets/Fonts/Oxanium.txt`) |
| [Lucide](https://lucide.dev) | Ícones do editor (`assets/Fonts/Icones.ttf`) | ISC (`assets/Fonts/Lucide.txt`) |
| [DejaVu](https://dejavu-fonts.github.io) | Fontes de rótulos de objetos e da interface em jogo | Bitstream Vera (`assets/Fonts/DejaVu.txt`) |
| [100STYLE](https://zenodo.org/records/8127870) | Movimento de pessoas | CC BY 4.0 (`assets/Motion/Creditos-Movimento.txt`) |
| [HOLD](https://github.com/rai-opensource/hold), RAI Institute e Boston Dynamics (adaptado) | Movimento de pessoas: andar, trotar e correr | CC BY 4.0 (`assets/Motion/Creditos-Movimento.txt`) |
| Corpo livre da personagem jogável, feito com MPFB (MakeHuman Plugin for Blender) | Corpo e roupa | CC0 (`assets/Elenco/Corpo/Creditos.txt`) |
| Móveis da [Poly Haven](https://polyhaven.com) | Projeto de exemplo | CC0 (`templates/exemplo/Creditos.txt`) |
| Sons livres: Kenney, rubberduck (OpenGameArt), [Freesound](https://freesound.org) e síntese própria | Efeitos sonoros | CC0 1.0 (`assets/Sounds/sons.json`) |
| Superfícies da [Poly Haven](https://polyhaven.com) | Texturas de piso e parede | CC0 1.0 (`assets/Source/Superficies/Creditos-Superficies.txt`) |

## Só para criar e compilar

| Componente | Uso | Licença |
|---|---|---|
| [Embree](https://github.com/RenderKit/embree) 4 | Luz indireta | Apache 2.0 |
| [Slang](https://github.com/shader-slang/slang) | Shaders | Apache 2.0 com exceção LLVM |
| [libsndfile](https://github.com/libsndfile/libsndfile) e codecs FLAC, Ogg, Vorbis, Opus, mpg123 e LAME | Leitura de áudio | LGPL 2.1 e BSD |
| [oneTBB](https://github.com/uxlfoundation/oneTBB) | Tarefas do Embree | Apache 2.0 |
| [GNU OpenMP](https://gcc.gnu.org/projects/gomp/) | Tarefas do preparo da luz | GPL 3 com a exceção de tempo de execução do GCC |
| [Python](https://www.python.org) 3.13 | Ferramentas e editor | PSF |
| [NumPy](https://numpy.org) | Preparo das cenas | BSD de 3 cláusulas |
| [Pillow](https://python-pillow.org) | Imagens | MIT-CMU |

No pacote para Linux, os textos dessas bibliotecas ficam em `runtime/licencas/`. As de licença LGPL são arquivos `.so` separados em `runtime/lib/` e podem ser trocadas; o código-fonte delas é o do Ubuntu 24.04.

## Opcional

O DLSS, da NVIDIA, tem licença própria e fechada. Ele não está no repositório e nasce desligado (`VIGILIA_DLSS`). Quem o ligar aceita a licença da NVIDIA e só pode distribuir as bibliotecas dentro do jogo, com a atribuição pedida por ela.
