#pragma once

#include "../render/gpu.hpp"
#include "height_grid.hpp"
#include "visibility.hpp"
#include "../../scene/vertex.hpp"
#include <array>
#include <atomic>
#include <bitset>
#include <compare>
#include <filesystem>
#include <fstream>
#include <memory>
#include <semaphore>
#include <span>
#include <thread>
#include <vector>

namespace venn {
// Alcance do exterior, ajustado pelo editor na chave `exterior` do Studio.
struct ExteriorRange {
    float view = 260;      // m até onde o bairro aparece
    float detail = 1;      // multiplica a distância em que o detalhe dá lugar à versão simples
    uint32_t budget = 192; // MiB de vídeo reservados às malhas
    float small = 0;        // Limita o detalhe descartável (m); zero não acrescenta recorte.
    bool operator==(const ExteriorRange&) const = default;
};

inline constexpr uint32_t houseDomain = 3; // Casa do bairro em família própria; scene/sectors.py: HOUSE.
// Byte de movimento do vértice: folhas e móveis de 1 a windSlot-1; o próprio windSlot é tecido ao vento.
inline constexpr uint32_t windSlot = 123;

// Setor de uma família do exterior; `domain` como em scene/sectors.py.
struct SectorKey {
    int32_t x, z;
    uint32_t domain;
    auto operator<=>(const SectorKey&) const = default;
};

// Um lote de uma família, contado dentro do bloco dela.
struct SectorLot {
    SectorKey family;
    uint32_t batch;
    bool operator==(const SectorLot&) const = default;
};

// O chamador já prendeu o pipeline comum. Sem variante, a sonda, o vidro e o diagnóstico seguem como entraram.
struct SectorPass {
    vk::Pipeline regular{}, solid{};
    bool usingSolid = false;

    void select(vk::CommandBuffer cmd, bool next) {
        if (!solid || next == usingSolid) return;
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, next ? solid : regular);
        usingSolid = next;
    }
};

// Exterior do bairro (SEC1/SEC2): blocos de malha lidos e descartados conforme a distância.
class Sectors {
public:
    enum Kind : uint32_t { Base, Near, Far, VeryFar, Last, KindCount };
    struct Seen { uint32_t chunk, batch, code; };
    struct Block { uint32_t chunk; uint64_t first; uint32_t vertices, indices; }; // `first`: primeiro vértice na reserva; os índices vêm depois dos vértices.

    ~Sectors();
    // Sem o arquivo, o exterior começa vazio. `bytes` é o tamanho do pacote a que ele pertence.
    void open(const std::filesystem::path& path, uint64_t bytes);
    // Troca famílias inteiras: cada setor presente em `delta` (saída de sectors.write com tamanho 0) substitui o
    // seu; os de `removed` saem. O arquivo base fica intacto e os bytes novos ficam na memória, também depois do
    // descarte. Só CPU: com a reserva criada, chame `settle` antes do próximo quadro. Recusa sem mudar nada.
    // Devolve o número novo de cada bloco antigo, ou -1.
    std::vector<int32_t> apply(std::span<const std::byte> delta, std::span<const SectorKey> removed);
    // Substitui o conjunto de lotes de casa que não existem mais (fratura): somem do desenho, das sombras, da
    // oclusão e dos raios, também depois de trocada a família. Como `sculpt`; vazio quando nada muda.
    std::vector<int32_t> conceal(std::span<const SectorLot> lots);
    // Poses por slot de vértice (índice = slot-1), como nos uniforms. O que girar entra em `changed`.
    void pose(std::span<const glm::vec4> slots);
    bool editable = false; // Autoria: reserva o orçamento inteiro, para o que o delta acrescentar caber.
    // Prévia do pincel: refaz altura, normal e pesos dos vértices de terreno sob o recorte, já gravado em `grid`.
    // `before`: alturas do recorte antes da gravação. Os blocos tocados voltam no próximo `settle`.
    // Devolve o número de cada bloco, ou -1 nos refeitos.
    std::vector<int32_t> sculpt(const HeightGrid& grid, const HeightRect& rect, std::span<const float> before);
    std::vector<int32_t> revertSculpt();
    bool active() const { return !chunks.empty(); }
    const ExteriorRange& range() const { return reach; }
    float farther = 0;               // Metros somados ao alcance nesta vista; ver View::farther.
    float view() const { return reach.view+farther; }
    // Muda alcance e reserva; a GPU deve estar ociosa quando `resized` disser que a reserva muda.
    bool resized(const ExteriorRange& next) const { return next.budget != reach.budget || !buffer; }
    void limit(const GPU& gpu, const ExteriorRange& next);
    // `scale` multiplica as distâncias de troca gravadas no pacote. `cut`: a vista pulou, sem transição.
    void stream(vk::CommandBuffer cmd, glm::vec3 eye, float scale, float dt, uint32_t serial, bool cut,
                const Frustum& lens, glm::vec3 movement);
    // Carrega de uma vez o que a vista pede, antes do próximo envio da fila. O resultado
    // guarda o que a GPU ainda lê: solte só depois que os quadros em voo terminarem.
    [[nodiscard]] std::shared_ptr<void> settle(const GPU& gpu, glm::vec3 eye, float scale, uint32_t serial,
                                               const Frustum* initial = nullptr);

    // Lotes dentro da visão; as maiores paredes entram em `camera` para ocultar o resto.
    // `ground`: altura do terreno sob a vista; FLT_MAX quando desconhecida.
    void gather(const Frustum& frustum, Visibility& camera, float ground);
    void cull(Visibility& camera);
    void bind(vk::CommandBuffer cmd) const;
    // `depth`: só o que não está em transição. `glass`: lotes transparentes do exterior.
    void draw(vk::CommandBuffer cmd, bool depth, bool glass = false, const Frustum* closed = nullptr,
              SectorPass pass = {}) const;
    bool glassVisible() const;
    // Panos de janela à vista (Batch::Pane), no pipeline de vidro já preso.
    bool panesVisible() const;
    void drawPanes(vk::CommandBuffer cmd) const;
    // Folhas e móveis à vista, no pipeline de vetores de movimento já preso.
    void drawMoving(vk::CommandBuffer cmd) const;
    // Caixas do tecido residente a menos de `within` de `eye`: a sombra dele muda a cada quadro.
    template<class F> void eachWind(glm::vec3 eye, float within, F&& f) const {
        for (uint32_t i = 0; i < chunks.size(); ++i) {
            const auto& s = states[i];
            if (!s.wind || s.place != Place::Resident) continue;
            for (uint32_t b = s.batch; b < s.batch+s.count; ++b) {
                const Bounds box = place(b);
                if (batches[b].motion == windSlot && !batches[b].removed() && box.distance(eye) < within) f(box);
            }
        }
    }
    // Blocos para sombras e sonda. `simple` troca o detalhe pela versão de longe; `walls`, só o que oculta.
    // Diz se desenhou tecido ao vento.
    bool cast(vk::CommandBuffer cmd, const Frustum& frustum, bool simple, float smallest = 0,
              const Visibility* from = nullptr, bool walls = false, SectorPass pass = {}) const;
    // Limpa `out` e o preenche com os blocos residentes cuja caixa fica a menos de `within` de `eye`, na regra de `cast` sem `simple`, trocando o nível por `simplified`.
    void near(glm::vec3 eye, float within, std::vector<Block>& out) const;

    Bounds bounds{};                 // Caixa de todos os blocos.
    std::vector<Bounds> changed;     // Blocos que chegaram ou saíram: as sombras deles mudam.
    std::vector<Seen> seen;          // Lotes à vista neste quadro.
    const Batch& batch(uint32_t i) const { return batches[i]; }
    vk::Buffer geometry() const { return buffer ? vk::Buffer(buffer->handle) : vk::Buffer{}; }
    // Blocos distintos na lista visível (base, perto, longe, muito longe, último); uma troca em fade conta em ambos.
    std::array<uint32_t,KindCount> visibleChunks() const {
        std::array<uint32_t,KindCount> out{};
        uint32_t last = UINT32_MAX;
        for (const auto& one : seen)
            if (one.chunk != last) { last = one.chunk; ++out[chunks[last].kind]; }
        return out;
    }
    uint64_t used() const { return occupied*unit; }
    uint64_t reserved() const { return capacity*unit; }
    uint32_t uploads = 0, evictions = 0, missing = 0; // `missing`: pedidos ainda fora da memória.

private:
    static constexpr uint64_t unit = sizeof(Vertex); // Os índices seguem os vértices, em múltiplos de 4 bytes.
    static constexpr size_t pieceBytes = 2 << 20;
    static constexpr uint64_t settleBytes = 32 << 20; // Transferência do salto; acima disso, vai em partes.
    static constexpr uint32_t framesInFlight = 2;
    static constexpr float houseEssential = 32; // Casa mais longe que isto espera a reserva ter lugar.
    struct Chunk { // Como no arquivo.
        glm::vec3 center, half;
        float near, far;
        uint32_t sector, kind, vertices, indices;
        uint64_t offset;
        Bounds box() const { return {center,half}; }
        uint64_t bytes() const { return vertices*unit+indices*sizeof(uint32_t); }
        uint64_t units() const { return (bytes()+unit-1)/unit; }
    };
    static_assert(sizeof(Chunk) == 56);
    struct Family {
        std::array<int,KindCount> levels{-1,-1,-1,-1,-1};
        Bounds box{};
        int desired = -1, from = -1, to = -1;
        float progress = 0.f;
        bool house = false; // Longe da vista, pode ficar de fora quando a reserva não basta.
    };
    enum class Place : uint8_t { Absent, Loading, Resident };
    struct State {
        VmaVirtualAllocation memory{};
        uint64_t base{};            // Em unidades de `unit`.
        uint32_t batch{}, count{};  // Lotes do bloco.
        uint32_t firstRidge{}, ridgeCount{};
        int family = -1;           // Família explícita SEC2; fachada legada mantém o par.
        int pair = -1;              // O outro nível de detalhe do mesmo setor.
        Place place = Place::Absent;
        float shown = 0;            // Opacidade; nos pares, do detalhe.
        float target = 0;           // Opacidade buscada nos pares.
        float urgency = 0;          // Metros até a vista, com o que pode esperar mais adiante.
        bool essential = false;     // Base, casca distante ou último nível da família.
        bool wanted = false;
        bool beyondRetention = false;
        std::shared_ptr<const std::byte[]> source{}; // Bytes de um bloco trocado; nulo lê do arquivo.
        bool moving = false, wind = false; // Algum lote tem folha ou móvel; algum é tecido.
        bool solid = false; // Bloco imóvel, sem recorte nem vidro. Só vale quando residente.
        bool concealed = false;            // `source` é uma cópia sem os lotes escondidos; abaixo, o de antes.
        std::shared_ptr<const std::byte[]> whole{};
        uint64_t wholeOffset{};
    };
    struct Original {
        uint32_t index, ridgeCount;
        Chunk chunk;
        Bounds family;
        std::shared_ptr<const std::byte[]> source;
        std::vector<Batch> batches;
    };
    std::vector<Original> originals;
    Bounds originalBounds{};
    void invalidate(uint32_t index);
    std::vector<SectorLot> concealed;
    std::vector<int32_t> applyConcealed();
    std::array<glm::vec4,windSlot-1> poses = [] {
        std::array<glm::vec4,windSlot-1> rest;
        rest.fill({1,0,0,0});
        return rest;
    }();
    Bounds place(uint32_t batch) const; // Caixa do lote na pose atual.
    void read(uint32_t chunk, std::byte* out); // O bloco inteiro, da memória ou do arquivo.
    // Desenha os lotes à vista que `pick` aceita, unindo vizinhos.
    template<class Pick> void drawPicked(vk::CommandBuffer cmd, Pick&& pick) const;
    struct Table { // Um arquivo lido, ou o resultado de uma troca.
        std::vector<SectorKey> keys; // `Chunk::sector` indexa aqui.
        std::vector<Chunk> chunks;
        std::vector<State> states;   // Faixas de lotes e de cristas de cada bloco.
        std::vector<Batch> batches;
        std::vector<Ridge> ridges;
    };
    static constexpr uint32_t dead = UINT32_MAX; // Peça de um bloco que saiu.
    struct Piece {
        enum class Status { Free, Reading, Ready, Failed };
        Buffer staging{MemoryKind::Upload};
        std::atomic<Status> status{Status::Free};
        uint32_t chunk{}, used{};
        uint64_t source{}, target{}, bytes{};
        bool last{}, sent{};        // `sent`: a GPU pode ainda ler `staging`.
        std::shared_ptr<const std::byte[]> memory{}; // Origem na memória; nulo lê do arquivo.
    };

    // `read(destino, n)` consome em sequência e diz se havia n bytes.
    template<class Read>
    static Table parse(Read&& read, uint64_t size, uint64_t package);
    void link(Table table); // Confere famílias e pares antes de publicar a tabela.

    void rank(glm::vec3 eye, float scale, const Frustum* lens = nullptr, glm::vec3 ahead = {});
    void request(uint32_t serial);
    void classify(uint32_t chunk, const void* data, uint64_t offset, uint64_t bytes);
    void receive(vk::CommandBuffer cmd, uint32_t serial, bool all);
    void fade(float dt, bool cut);
    bool allocate(uint32_t chunk);
    void release(uint32_t chunk);
    // Código de instância do bloco: 8 é opaco; os seguintes recortam pela opacidade.
    uint32_t instance(uint32_t chunk) const;
    bool resident(int chunk) const { return chunk >= 0 && states[chunk].place == Place::Resident; }
    int coverage(const Family& family, bool coarse) const;
    bool simplified(uint32_t chunk) const; // Vale a versão de longe, por falta ou distância do detalhe.
    void emit(vk::CommandBuffer cmd, uint32_t chunk, uint32_t first, uint32_t last, uint32_t instance) const;

    std::ifstream direct, background; // Abertos juntos: o pacote pode ser trocado por rename.
    ExteriorRange reach;
    std::vector<SectorKey> keys;
    std::vector<Chunk> chunks;
    std::vector<Ridge> ridges; // RDG1 ordenado por bloco; independente da residência.
    std::vector<Family> families;
    std::vector<State> states;
    std::vector<Batch> batches;
    std::vector<uint32_t> order;     // Blocos pedidos, do mais urgente ao menos.
    std::unique_ptr<Buffer> buffer;
    VmaVirtualBlock block{};
    uint64_t capacity{}, occupied{};
    int loading = -1;
    uint64_t loaded{};               // Bytes já pedidos do bloco `loading`.
    std::array<Piece,3> pieces;
    uint32_t next{}, oldest{};       // Peças pedidas e consumidas em rodízio.
    uint32_t trimCursor{};
    std::counting_semaphore<3> wake{0};
    std::jthread reader;
};
}
