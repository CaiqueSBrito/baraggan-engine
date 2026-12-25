#pragma once

#include "gpu.hpp"
#include "visibility.hpp"
#include "../scene/vertex.hpp"
#include <array>
#include <atomic>
#include <filesystem>
#include <semaphore>
#include <thread>
#include <vector>

namespace venn {
// Alcance do exterior, ajustado pelo editor na chave `exterior` do Studio.
struct ExteriorRange {
    float view = 260;      // m até onde o bairro aparece
    float detail = 1;      // multiplica a distância em que o detalhe dá lugar à versão simples
    uint32_t budget = 192; // MiB de vídeo reservados às malhas
    bool operator==(const ExteriorRange&) const = default;
};

// Exterior do bairro (SEC1): blocos de malha lidos e descartados conforme a distância.
class Sectors {
public:
    enum Kind : uint32_t { Base, Near, Far };
    struct Seen { uint32_t chunk, batch; };
    struct Block { uint32_t chunk; uint64_t first; uint32_t vertices, indices; }; // `first`: primeiro vértice na reserva; os índices vêm depois dos vértices.

    ~Sectors();
    // Sem o arquivo, o exterior não existe. `bytes` é o tamanho do pacote a que ele pertence.
    void open(const std::filesystem::path& path, uint64_t bytes);
    bool active() const { return !chunks.empty(); }
    const ExteriorRange& range() const { return reach; }
    float farther = 0;               // Metros somados ao alcance nesta vista; ver View::farther.
    float view() const { return reach.view+farther; }
    // Muda alcance e reserva; a GPU deve estar ociosa quando `resized` disser que a reserva muda.
    bool resized(const ExteriorRange& next) const { return next.budget != reach.budget || !buffer; }
    void limit(const GPU& gpu, const ExteriorRange& next);
    // `scale` multiplica as distâncias de troca gravadas no pacote. `cut`: a vista pulou, sem transição.
    void stream(vk::CommandBuffer cmd, glm::vec3 eye, float scale, float dt, uint32_t serial, bool cut);
    // Carrega de uma vez o que a vista pede. Exige GPU ociosa.
    void settle(const GPU& gpu, glm::vec3 eye, float scale, uint32_t serial);

    // Lotes dentro da visão; as maiores paredes entram em `camera` para ocultar o resto.
    void gather(const Frustum& frustum, Visibility& camera);
    void cull(Visibility& camera);
    void bind(vk::CommandBuffer cmd) const;
    // `depth`: só o que não está em transição, que o passe de cor recorta.
    void draw(vk::CommandBuffer cmd, bool depth) const;
    // Blocos para sombras e sonda. `simple` troca o detalhe pela versão de longe.
    void cast(vk::CommandBuffer cmd, const Frustum& frustum, bool simple, float smallest = 0,
              const Visibility* from = nullptr) const;
    // Limpa `out` e o preenche com os blocos residentes cuja caixa fica a menos de `within` de `eye`, na regra de `cast` sem `simple`, trocando o nível por `simplified`.
    void near(glm::vec3 eye, float within, std::vector<Block>& out) const;

    Bounds bounds{};                 // Caixa de todos os blocos.
    std::vector<Bounds> arrived;     // Blocos que chegaram desde a última consulta: as sombras deles mudam.
    std::vector<Seen> seen;          // Lotes à vista neste quadro.
    const Batch& batch(uint32_t i) const { return batches[i]; }
    vk::Buffer geometry() const { return buffer ? vk::Buffer(buffer->handle) : vk::Buffer{}; }
    uint64_t used() const { return occupied*unit; }
    uint64_t reserved() const { return capacity*unit; }
    uint32_t uploads = 0, evictions = 0, missing = 0; // `missing`: pedidos ainda fora da memória.

private:
    static constexpr uint64_t unit = sizeof(Vertex); // Os índices seguem os vértices, em múltiplos de 4 bytes.
    static constexpr size_t pieceBytes = 2 << 20;
    static constexpr uint32_t framesInFlight = 2;
    struct Chunk { // Como no arquivo.
        glm::vec3 center, half;
        float near, far;
        uint32_t sector, kind, vertices, indices;
        uint64_t offset;
        Bounds box() const { return {center,half}; }
        uint64_t bytes() const { return vertices*unit+indices*sizeof(uint32_t); }
    };
    static_assert(sizeof(Chunk) == 56);
    enum class Place : uint8_t { Absent, Loading, Resident };
    struct State {
        VmaVirtualAllocation memory{};
        uint64_t base{};            // Em unidades de `unit`.
        uint32_t batch{}, count{};  // Lotes do bloco.
        int pair = -1;              // O outro nível de detalhe do mesmo setor.
        Place place = Place::Absent;
        float shown = 0;            // Opacidade; nos pares, do detalhe.
        float target = 0;           // Opacidade buscada nos pares.
        float urgency = 0;          // Metros até a vista, com o que pode esperar mais adiante.
        uint32_t refused = 0;       // Quadros de espera depois de não caber.
        bool wanted = false;
    };
    struct Piece {
        enum class Status { Free, Reading, Ready, Failed };
        Buffer staging{MemoryKind::Upload};
        std::atomic<Status> status{Status::Free};
        uint32_t chunk{}, used{};
        uint64_t source{}, target{}, bytes{};
        bool last{}, sent{};        // `sent`: a GPU pode ainda ler `staging`.
    };

    void rank(glm::vec3 eye, float scale);
    void request(uint32_t serial, bool idle);
    void receive(vk::CommandBuffer cmd, uint32_t serial, bool all);
    void fade(float dt, bool cut);
    bool allocate(uint32_t chunk);
    void release(uint32_t chunk);
    // Código de instância do bloco: 8 é opaco; os seguintes recortam pela opacidade.
    uint32_t instance(uint32_t chunk) const;
    bool simplified(uint32_t chunk) const; // Vale a versão de longe, por falta ou distância do detalhe.
    void emit(vk::CommandBuffer cmd, uint32_t chunk, uint32_t first, uint32_t last, uint32_t instance) const;

    std::filesystem::path file;
    ExteriorRange reach;
    std::vector<Chunk> chunks;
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
    std::counting_semaphore<3> wake{0};
    std::jthread reader;
};
}
