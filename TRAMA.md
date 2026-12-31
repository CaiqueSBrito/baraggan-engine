# Trama — otimização de sombras e superfícies da Baraggan

A **Trama** é um dos diferenciais gráficos da Baraggan Engine. Ela reduz o trabalho dos shaders de duas formas: agrupa leituras no filtro de sombras e, com a **Trama Fio**, escolhe antes do desenho quais lotes podem dispensar testes por pixel. A cena mantém a mesma geometria, resolução e quantidade de amostras de sombra.

No giro de câmera da sala em **1080p nativo**, a Trama Fio reduziu a mediana do tempo total de GPU por quadro de **9,601 para 6,935 ms**, um ganho de **2,667 ms (27,77%)**. No trecho curto da TV e da mesa, o ganho foi de **2,912 ms**.

A primeira etapa da Trama, o [filtro de sombras](#trama--sombras-em-720p), já estava ativa nas duas versões do ensaio em 1080p. Seu ganho foi medido separadamente em 720p, de 6,032 para 5,789 ms de GPU total. Não se somam os ganhos das duas resoluções.

As duas etapas são automáticas, sem novo passe Vulkan ou mudança no formato da cena. A implementação é própria da Baraggan; isso não estabelece ineditismo mundial.

## Trama Fio — separar os opacos em 1080p

### Como a engine escolhe o shader

O shader geral pode descartar fragmentos para recortar folhas, separar transparências e fazer a transição entre uma malha e seu cartão distante. Um lote inteiramente opaco não precisa desses testes. Ainda assim, saber que ele é opaco não basta: **é preciso saber de onde vêm as texturas**. Usar o atlas da cena também para os modelos deixava a TV e a mesa brancas.

1. **Classificar a geometria.** Ao carregar a [cena](src/world/scene.hpp), a engine verifica os vértices referenciados pelo lote original. Basta uma [folha recortada](shaders/surface_families.slang) ou uma camada de outro atlas para excluir todo o lote de `opaqueAtlas`. Os níveis reduzidos reutilizam esses vértices. Para os modelos do Studio, `studio.glazed` indica se algum vértice usa vidro.
2. **Selecionar no desenho.** No passe normal de superfícies, `Scene::drawVisible` escolhe a variante pela tabela abaixo. Ao mudar de pipeline, envia primeiro os intervalos acumulados com `run.flush()`. Isso preserva a ordem de desenho e impede que dois lotes com shaders diferentes sejam unidos.
3. **Eliminar trabalho na compilação.** O [CMake](CMakeLists.txt) compila o mesmo [shader de fragmento](shaders/room.frag.slang) com `OPAQUE_ATLAS` ou `OPAQUE_MODEL`. Cada variante fixa a origem das texturas e `canDiscard = false`. Os dois [pipelines](src/render/pipeline.hpp) usam o mesmo `room.vert.spv`, preservando a deformação dos vértices.

| Geometria no passe de superfícies | Shader de fragmento | Descartes no SPIR-V |
|---|---|---:|
| Lote sem vidro, só com camadas do atlas da cena e sem folhas recortadas | `opaque_atlas.frag` | 0 |
| Instância do Studio sem vidro, fora do caminho de cartões e plantas instanciadas | `opaque_model.frag` | 0 |
| Lote parado de uma casa do bairro, sem folhas nem vidro | `opaque_atlas.frag` | 0 |
| Lote parado da rua ou de fachada, sem folhas, vidro nem solo pintado | `opaque_sector.frag` | 0 |
| Lotes mistos, modelos com vidro, cartões e transições | `room.frag` | 4 |

As contagens são do código compilado, não de descartes executados por pixel. Vidros da cena, sombras, sondas e o diagnóstico de sobreposição mantêm seus próprios caminhos. Não se reduziram resolução, amostras de sombra ou geometria.

### Medição em 1920 × 1080

RTX 4050 Laptop, Vulkan, dia com chuva, sem janela, HUD, DLSS ou raios. A ordem foi A → B → B → A. Os percentis usam os quadros válidos reunidos por versão. A contagem de triângulos coincidiu quadro a quadro. Os ganhos foram calculados antes do arredondamento.

- **Trecho curto:** compara o executável anterior à integração com o integrado. A câmera gira até enquadrar a TV e a mesa, sem acender a lanterna.
- **Giro completo:** isola o efeito dos shaders. A e B usam o mesmo executável integrado e fazem as mesmas trocas de pipeline. Em A, os dois pipelines de opacos carregam o shader geral; em B, as variantes da Fio. A câmera repete o giro, primeiro com a lanterna apagada e depois acesa.

| Ensaio | Quadros por versão | GPU mediana (ms) | Ganho (ms) | GPU p95 (ms) | GPU p99 (ms) | GPU máxima (ms) |
|---|---:|---:|---:|---:|---:|---:|
| Trecho curto, antes e depois da integração | 88 | 8,805 → 5,893 | 2,912 | 10,610 → 7,528 | 11,025 → 7,939 | 11,084 → 9,098 |
| Giro completo, isolando os shaders | 752 | 9,601 → 6,935 | 2,667 | 11,726 → 9,229 | 12,438 → 10,343 | 12,964 → 12,945 |

No giro, o passe de superfícies ganhou **2,880 ms** na mediana (6,516 → 3,636 ms). Esse tempo já está incluído na GPU total. A mediana do registro de comandos na CPU passou de 0,303 para 0,355 ms. O pior quadro da GPU quase não mudou. A medição não cobre a travessia da casa nem a apresentação em janela.

| Lanterna no giro | Quadros por versão | GPU total mediana, A → B (ms) |
|---|---:|---:|
| Apagada | 332 | 9,31 → 6,57 |
| Acesa | 420 | 9,84 → 7,22 |

### O que mudou na imagem

O [renderizador](src/render/renderer.cpp) passa ao [fotômetro](shaders/meter.comp.slang) o tempo real desde o quadro anterior. Mesmo com a mesma câmera no mesmo quadro do replay, a exposição pode avançar em ritmos diferentes quando o tempo de GPU muda.

| Comparação em RGB de 8 bits | Resultado observado |
|---|---|
| Adaptação ocular normal, pares do trecho curto e do giro | Diferença máxima de 4 em 255 por canal |
| Adaptação normal com raios, quadros 38, 77 e 108 | Diferença máxima de 2 em 255 por canal |
| Passo ocular igualado, quadro 79 da TV e da mesa e quadros 108, 162, 270, 324, 378 e 432 do giro | **Zero pixels diferentes nas sete capturas** |

Para o último controle, usamos cópias de diagnóstico da versão anterior e da integrada. Apenas no cálculo de `lerp` do fotômetro, substituímos `frame.meter.x` por `(1. / 60.)` nas duas cópias. Isso iguala o passo, sem fixar o brilho. O jogo e as medições de tempo mantêm a adaptação original. A igualdade vale para esses sete quadros, não para os intervalos entre eles.

### Validação da integração

O executável `vigilia-engine` compilou. O `spirv-val` aceitou os oito módulos de fragmento listados no [procedimento de reprodução](#como-repetir-a-comparação). O replay com `--raios --validation` não reportou erros Vulkan. Os 13 testes de [diagnóstico](scene/test_diagnostics.py) passaram; eles verificam, entre outros pontos, se o limite de camadas do atlas coincide em C++, Slang e Python. A fidelidade da imagem foi verificada pelos replays, não por esses testes.

## Trama — sombras em 720p

### Onde estava o custo

Produzir um mapa de sombra e usá-lo são trabalhos diferentes. A GPU primeiro desenha a profundidade vista da luz. Depois, ao sombrear uma superfície, consulta essa profundidade para decidir quanta luz chega ao ponto. Uma borda suave pode exigir várias consultas por pixel e por fonte.

A Trama atua nessa **segunda etapa**. Por isso a coluna principal do [registro por quadro](src/diagnostics/trace.cpp) é `gpu_superficies_ms`, não `gpu_sombras_ms`. A primeira inclui outros trabalhos de superfícies: seus tempos não medem o filtro isoladamente. `gpu_ms` já inclui os passes; não se soma o tempo de superfícies a ele.

### Como o filtro foi implementado

#### 1. Emitir as leituras antes de consumir os resultados

Para estimar a largura da penumbra, o shader procura obstáculos entre a fonte e o ponto iluminado. A posição da próxima consulta depende da rotação do disco, **não** da profundidade que a consulta anterior devolveu. Em [penumbra.slang](shaders/penumbra.slang), `nearSun`, `lampVisibility` e `flashlight` separam as duas operações:

```text
Antes:   ler z0 → testar e acumular z0 → ler z1 → testar e acumular z1 → …
Trama:   ler z0, z1, … → testar e acumular z0, z1, … → calcular raio → filtrar
```

Os laços curtos usam `[ForceUnroll]`. O primeiro guarda as profundidades locais e avança o eixo do disco; o segundo percorre os valores na ordem original. Assim o compilador pode emitir mais consultas independentes antes de precisar dos resultados. É a hipótese de desempenho: os tempos de GPU não medem diretamente quantos ciclos de espera foram evitados.

#### 2. Compartilhar instruções sem encolher a penumbra

O filtro combina comparações de profundidade por hardware (`SampleCmpLevelZero`, PCF). Já havia dois regimes de amostragem. Em vez de um laço com limite variável, a Trama desenrola o disco completo e retorna no fim do trecho curto se `frame.meter.w > 0`. Esse campo indica a fase temporal ativa; não é o indicador de validade do histórico. Ver [Frame](shaders/light.slang) e [preenchimento pelo renderizador](src/render/renderer.cpp).

| Fonte | Busca de bloqueadores | PCF com fase temporal | PCF sem fase temporal |
|---|---:|---:|---:|
| Sol próximo | 5 | 6 | 12 |
| Abajur | 4 | 6 | 12 |
| Lanterna | 4 | 6 | 12 |
| Luz fixa no mapa cúbico | Sem busca separada | 4 | 10 |

São contagens **quando o disco é usado**, não um custo fixo por pixel. Permanecem os caminhos de comparação única para penumbras estreitas e para as consultas simplificadas das sondas (`PROBE`).

O trecho compartilhado é de instruções, não de posições. Para o índice `i` iniciado em zero, `diskRadius` usa `sqrt((i + 0,5) / N)`, onde `N` é a contagem **ativa**. A sexta amostra do disco de seis fica a 95,7% do raio. Tomar as seis primeiras posições do disco de doze só chegaria a 67,7%, endurecendo a sombra. O retorno também divide a soma por `N`. A orientação continua variando por pixel e fase em `diskAxis`.

#### 3. Pular só o trabalho que não pode contribuir

- **Sol:** em [room.frag.slang](shaders/room.frag.slang), a face iluminada e a folha em contraluz passam pelo mesmo ponto de chamada de `visibility`. Cada uma mantém seu deslocamento e sua normal. Se a visibilidade for zero, não se calcula a resposta solar nem se percorrem até quatro alturas do relevo: o relevo só poderia atenuar uma contribuição já nula. A luz ambiente e as demais fontes continuam normalmente.
- **Luzes locais:** sem potência depois da atenuação e do cone, a fonte é descartada antes da consulta. `localVisibility` concentra a transição da luz de rua para o mapa cúbico. Sem peso do mapa, usa só a abertura para o céu; com peso parcial, mistura essa abertura com uma avaliação de `fixedVisibility`; com peso total, usa o mapa. A superfície direta e o ponto atingido pelo reflexo em [rays.comp.slang](shaders/rays.comp.slang) usam a mesma regra.

Não se introduziu um limiar para descartar luz fraca. A mudança também não elimina uma segunda leitura que sempre ocorresse por pixel: os ramos antigos de frente e contraluz já eram mutuamente exclusivos.

#### 4. Conferir o código gerado

O [CMake](CMakeLists.txt) compila com `slangc -O2` e emissão direta de SPIR-V. Foram compilados e validados nove módulos com `spirv-val --target-env vulkan1.3`. Sete binários mudaram: `room.frag`, `actor.frag`, `probe.frag`, `probe_actor.frag`, `mirror.frag`, `blend.frag` e `rays.comp`. `lighting.frag` e `lighting_rays.frag` ficaram iguais à referência.

Desenrolar laços tem custo. `room.frag.spv` passou de 164.508 para 174.876 bytes e `actor.frag.spv` de 184.880 para 198.664 bytes. O tamanho do SPIR-V não informa o uso de registradores nem quantas instruções a GPU executa por pixel. Antes de ampliar a técnica, medir outra vez: mais valores temporários simultâneos podem reduzir a ocupação da GPU.

### Resultado do ensaio em 1280 × 720

GeForce RTX 4050 Laptop, Vulkan, 1280 × 720, dia com chuva, sem janela, HUD ou DLSS. Câmera parada na sala, repetindo o mesmo giro de olhar duas vezes: primeiro com a lanterna apagada e depois acesa. Sem traçado de raios na medição de tempo. O ensaio com raios foi separado, para conferir a imagem.

Duas rodadas por versão, em ordem **referência → Trama → Trama → referência**. Cada rodada forneceu 376 quadros válidos. Os percentis usam os **752 quadros reunidos por versão**, não a média dos percentis de cada rodada. Redução = `100 × (1 − Trama / referência)`, calculada antes do arredondamento.

| Tempo na GPU | Referência (ms) | Trama (ms) | Redução |
|---|---:|---:|---:|
| Superfícies · mediana | 3,906 | 3,683 | 5,71% |
| Superfícies · p95 | 4,602 | 4,244 | 7,78% |
| Superfícies · p99 | 4,937 | 4,483 | 9,20% |
| Superfícies · máximo | 5,465 | 4,947 | 9,48% |
| Quadro inteiro · mediana | 6,032 | 5,789 | 4,03% |
| Quadro inteiro · p95 | 8,044 | 7,798 | 3,06% |
| Quadro inteiro · p99 | 8,921 | 8,476 | 4,99% |
| Quadro inteiro · máximo | 9,576 | 9,457 | 1,24% |

| Lanterna | Quadros por versão | Superfícies, mediana (ms) | GPU total, mediana (ms) |
|---|---:|---:|---:|
| Apagada | 332 | 3,913 → 3,646 | 5,908 → 5,545 |
| Acesa | 420 | 3,905 → 3,732 | 6,132 → 5,989 |

A redução da mediana da GPU foi maior com a lanterna apagada (6,14%) do que acesa (2,32%). O ensaio mede o conjunto das mudanças, não a parcela de cada uma. Duas rodadas por versão em uma GPU não estabelecem o ganho em outras placas, numa travessia completa, em 1080p ou com apresentação em janela. A frequência de 60 Hz do replay é da simulação, não uma medição de FPS.

### O que a comparação de imagem mostrou

| Comparação RGB de 8 bits | Resultado observado |
|---|---|
| Visibilidade de sol, abajur e lanterna (`--debug 5`) | Zero pixels diferentes na vista de diagnóstico. |
| Reflexos (`--debug 7 --raios`) | Zero pixels diferentes na vista de diagnóstico. |
| Imagem final, seis marcos por par de giros | Diferença máxima de 2 em 255 por canal. Duas rodadas da própria referência também chegaram a 2. |
| Imagem final com raios, replay curto nos quadros 38, 77 e 108 | Diferença máxima de 1 em 255 por canal. |

A captura com `--raios --validation` não reportou erros Vulkan. Uma captura avulsa da imagem final com raios, sem alinhar os quadros, chegou a diferir 106 níveis em um canal. Fixar `--time` não fixa a fase temporal. Por isso a comparação da imagem final usa o mesmo quadro de replay. A igualdade dos diagnósticos não significa que toda a imagem seja idêntica ou que não haja cintilação entre os marcos.

## Como repetir a comparação

Execute na raiz do repositório, em Bash, com `engine/build` configurado e o SDK no `PATH`. Defina `PACOTES` com a pasta preparada que contém `casa.vig`. Mantenha compilador, driver, perfil de energia, pacote e opções iguais entre A e B. Código 75 do monitor pede espera e repetição do comando.

### Compilar e validar a Trama Fio

```bash
python3 tools/monitor.py run -- cmake --build engine/build -j 2 --target vigilia-engine || exit $?
modulos=(room.frag actor.frag probe.frag probe_actor.frag mirror.frag blend.frag opaque_atlas.frag opaque_model.frag opaque_sector.frag)
for m in "${modulos[@]}"; do
    spirv-val --target-env vulkan1.3 "engine/build/$m.spv" || exit $?
done
python3 tools/monitor.py run -- env PYTHONPATH=engine/scene python3 -m unittest discover -s engine/scene -p test_diagnostics.py
```

### Recriar as rotas

O giro tem 432 entradas a 60 Hz, com pulso da lanterna na entrada 217. O trecho `corte` termina na entrada 79 sem pulso. Já `reflexo` tem 108 entradas, com pulso na 44, e serve apenas para comparar imagens com raios. As coordenadas são da sala do ensaio, não parâmetros da Trama.

```bash
ensaio=$(mktemp -d)
mkdir "$ensaio/dados"
python3 - "$ensaio" <<'PY'
import json, math, pathlib, sys
pasta = pathlib.Path(sys.argv[1])
camera = dict(olho=[0.550000011920929, 1.7799999713897705, 4.980000019073486],
              olhar=[-0.147, -0.134, -0.98])
for nome, fim, pulso, marcos in [
    ('giro', 432, 217, dict.fromkeys([108, 162, 270, 324, 378], 'giro')),
    ('corte', 79, None, {}),
    ('reflexo', 108, 44, {38: 'antes', 77: 'depois', 108: 'giro'}),
]:
    with (pasta / (nome + '.jsonl')).open('w') as saida:
        def linha(**dados):
            print(json.dumps(dados), file=saida)
        linha(versao=1, frequencia_hz=60, semente_audio=1486697697, camera_inicial=camera)
        for q in range(1, fim + 1):
            t = math.tau * (q - 1) / 216
            h, v = -0.149 + 0.65 * math.sin(t), -0.133 + 0.09 * math.sin(2*t)
            olhar = [math.sin(h)*math.cos(v), math.sin(v), -math.cos(h)*math.cos(v)]
            entrada = dict(movimento=[0, 0], olhar=olhar, correr=False, agachar=False,
                           agarrar=False, interagir=False, restaurar=False, lanterna=q == pulso,
                           abajur=False, periodo=False, clima=False)
            linha(quadro=q, estado={}, entrada=entrada, **({'marco': marcos[q]} if q in marcos else {}))
        linha(fim=fim)
PY
```

### Medir o giro em 1080p

Na mesma sessão de terminal, crie duas cópias da versão integrada. Troque os módulos **só na cópia A**. O diretório de compilação fica intacto. Não há chave no jogo para desligar a Fio.

```bash
mkdir "$ensaio/A" "$ensaio/B"
for versao in A B; do
    cp -p engine/build/{vigilia-engine,*.spv} "$ensaio/$versao/" || exit $?
done
for familia in atlas model; do
    cp "$ensaio/A/room.frag.spv" "$ensaio/A/opaque_$familia.frag.spv" || exit $?
done
A="$ensaio/A/vigilia-engine"
B="$ensaio/B/vigilia-engine"
tamanho=1920x1080

rodar() {
    local exe=$1 nome=$2 rota=$3
    shift 3
    VIGILIA_QUADROS="$ensaio/$nome.csv" VIGILIA_REPLAY_OUTPUT="$ensaio/$nome" \
    SDL_AUDIO_DRIVER=dummy python3 tools/monitor.py run -- "$exe" --headless \
        --packages "$PACOTES" --dados "$ensaio/dados" --play "$ensaio/$rota.jsonl" \
        --size "$tamanho" --dlss off --no-hud "$@"
}
comparar() {
    local rota=$1 referencia=$2 variante=$3
    rodar "$referencia" "$rota-A1" "$rota" && rodar "$variante" "$rota-B1" "$rota" &&
    rodar "$variante" "$rota-B2" "$rota" && rodar "$referencia" "$rota-A2" "$rota"
}
comparar giro "$A" "$B"
```

**Trecho curto e raios em 1080p.** Defina `ANTERIOR` com o caminho do executável preservado antes da integração, com seus próprios `.spv` ao lado. A cópia A acima não substitui essa versão: ela já contém a classificação dos lotes. Sem a versão anterior, só o giro isolado é reproduzível. As duas execuções com raios não entram nos tempos.

```bash
comparar corte "${ANTERIOR:?informe o executável anterior à integração}" "$B"
rodar "$ANTERIOR" A-rt reflexo --raios && rodar "$B" B-rt reflexo --raios --validation
```

**Ensaio original das sombras em 720p.** Use uma pasta de ensaio separada. Em cada versão histórica, valide `room.frag`, `actor.frag`, `probe.frag`, `probe_actor.frag`, `mirror.frag`, `blend.frag`, `rays.comp`, `lighting.frag` e `lighting_rays.frag` com o mesmo `spirv-val`. Defina `A` e `B` com os executáveis que usam, respectivamente, os shaders anteriores e posteriores à mudança de sombras, ambos sem a Fio. Use `tamanho=1280x720` e `comparar giro "$A" "$B"`. Para a imagem com raios, use a rota `reflexo` nas duas versões.

### Ler os resultados

Confira `ok` e `quadros` nos `relatorio.json`. O replay conta a partir de 1 e o CSV, de 0. Conserve `quadro >= 48` no giro ou `quadro >= 32` no corte. Nos dois casos exija `medido == 1`, `captura == 0` e tempos de GPU preenchidos e finitos. Os últimos tempos podem não ter chegado da GPU; não os substitua por zeros. No giro, separe a lanterna em `quadro < 216` e `quadro >= 216`. Concatene A1 com A2 e B1 com B2 de cada rota; use `numpy.percentile` com `[50, 95, 99, 100]` e interpolação linear em `gpu_ms` e `gpu_superficies_ms`.

Compare os PNGs de mesmo número em A1/B1, A2/B2 e A1/A2. O giro tem marcos em 108, 162, 270, 324, 378 e no fim, 432. Para os diagnósticos, troque `--play` por `--capture ARQUIVO.png --camera Sala --flashlight --period day --weather rain --time 12` e acrescente `--debug 5` ou `--debug 7 --raios`. Faça a validação Vulkan à parte, com `--raios --validation` e sem `--debug`. Não inclua esses tempos na comparação.
