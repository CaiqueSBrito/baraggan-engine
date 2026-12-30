#pragma once

#include "renderer.hpp"
#include "deform.hpp"
#include "../world/scene.hpp"
#include <atomic>
#include <memory>
#include <span>
#include <thread>
#include <utility>
#include <vector>

namespace venn {
// Reflexos por raios das superfícies lisas: as estruturas da cena, o passe que traça e a iluminação que o lê.
// Só existe com a opção ligada; nada dela é criado antes disso.
class Rays {
public:
    // Constrói as malhas da casa e dos modelos e espera; exige GPU.rays.
    Rays(const GPU& gpu, const Scene& scene);
    void reload(const Scene& scene); // Recompila os pipelines; exige GPU ociosa, como `resize` e `models`.
    void resize(vk::Extent2D extent);
    void models(const Scene& scene);                 // As malhas do Studio foram reenviadas.
    void arrive(const Scene& scene, glm::vec3 eye);  // A vista pulou: constrói já o exterior em volta.
    void touch(uint32_t batch, uint32_t count);      // Os vértices destes lotes mudam no quadro que vem.
    void shatter() { broken = true; }                // A malha das paredes partidas mudou.
    // Os blocos do exterior mudaram de número; `to[antigo]` é o novo, ou -1 para quem saiu.
    void renumber(std::span<const int32_t> to);

    // Atualiza as estruturas e traça. `materials` é o conjunto 0 da cena, com o G-buffer já legível.
    void record(vk::CommandBuffer cmd, const Scene& scene, const View& view, const Actors* actors,
                const Deform::Target* cast, vk::DescriptorSet materials, uint32_t serial);
    // Prende a iluminação que lê os reflexos deste quadro; o conjunto 0 continua o da cena.
    void light(vk::CommandBuffer cmd, uint32_t serial) const;

private:
    using Structure = vk::UniqueHandle<vk::AccelerationStructureKHR,vk::detail::DispatchLoaderDynamic>;
    // O que o raio precisa para ler um triângulo atingido; como Piece em rays.comp.slang.
    enum class Kind : uint32_t { House, Model, Cast, Loose, Street };
    struct Piece {
        vk::DeviceAddress vertices, indices;
        Kind kind;
        uint32_t unused;
    };
    static_assert(sizeof(Piece) == 24);
    struct Mesh {
        vk::DeviceAddress vertices{}, indices{};
        uint32_t vertexCount{}, indexCount{};
        bool opaque = true;
    };
    struct Shape {
        std::shared_ptr<Buffer> storage; // Solto depois da estrutura.
        Structure handle;
        vk::DeviceAddress address{};
        vk::DeviceSize size{};
        Shape() = default;
        Shape(Shape&&) = default;
        Shape& operator=(Shape&& other) noexcept {
            handle = std::move(other.handle);
            storage = std::move(other.storage);
            address = std::exchange(other.address,0);
            size = std::exchange(other.size,0);
            return *this;
        }
    };
    // Malha de um corpo com menos triângulos, sobre os mesmos vértices: basta para o reflexo e ajusta-se bem mais
    // depressa. Sai de outra linha de execução; até lá, uma fração de segundo, o corpo não aparece no reflexo.
    struct Slim {
        uint32_t source, count;
        uint64_t print;                              // Identifica os índices de que saiu.
        std::array<uint32_t,WorldMesh::Bands> bands{};
        std::vector<uint32_t> indices;
        std::unique_ptr<Buffer> buffer;
        uint32_t used{};
        std::atomic<bool> ready{};
        std::jthread work;                           // Por último: para antes de o resto se desfazer.
    };
    struct Body {
        const void* id{};
        Slim* slim{};
        uint32_t age{}, used{};
        Shape shape;
    };
    struct Job { // Uma construção no comando do quadro.
        std::array<vk::AccelerationStructureGeometryKHR,3> geometry;
        std::array<vk::AccelerationStructureBuildRangeInfoKHR,3> ranges;
        vk::AccelerationStructureBuildGeometryInfoKHR info;
        vk::DeviceSize scratch;
    };
    struct Target { // O que a CPU escreve, um por quadro em voo. O resto é um só: os quadros passam em ordem pela GPU.
        std::unique_ptr<Buffer> instances, pieces;
        uint32_t instanceLimit{}, pieceLimit{};
        vk::DescriptorSet set;
        bool described = false;
    };

    vk::DeviceAddress address(vk::Buffer buffer) const { return gpu.device->getBufferAddress({.buffer = buffer}); }
    static vk::AccelerationStructureGeometryKHR geometryOf(const Mesh& mesh);
    vk::AccelerationStructureBuildSizesInfoKHR sizesOf(const vk::AccelerationStructureBuildGeometryInfoKHR& info,
                                                       std::span<const uint32_t> triangles) const;
    Structure place(const Buffer& storage, vk::DeviceSize offset, vk::DeviceSize size, vk::AccelerationStructureTypeKHR type) const;
    // Constrói e compacta com espera; malha vazia deixa a forma vazia.
    void settle(std::span<const Mesh> meshes, std::span<Shape*> shapes);
    // Agenda uma construção no quadro, no lugar da anterior quando cabe.
    void raise(Shape& shape, std::span<const Mesh> meshes, vk::BuildAccelerationStructureFlagsKHR flags, bool update = false);
    void build(vk::CommandBuffer cmd, Target& target);
    void retire(Shape&& shape);
    void put(Target& target, const Shape& shape, const vk::TransformMatrixKHR& transform, std::span<const Piece> parts);
    void reserve(Target& target, uint32_t instances, uint32_t pieces);
    void describe(Target& target) const;
    void raiseCast(Target& target, const Actors& actors, const Deform::Target& cast, glm::vec3 eye);
    Slim& slimmed(const Actors& actors, const Deform::Target& cast, size_t body);
    static Mesh blockMesh(const Sectors::Block& block, vk::DeviceAddress base);
    void surround(const Scene& scene, glm::vec3 eye); // Preenche `around` e dá lugar a cada bloco dele.

    const GPU& gpu;
    vk::detail::DispatchLoaderDynamic call; // Antes das estruturas, que a usam para se destruir.
    vk::DeviceSize scratchAlign{};
    vk::UniqueDescriptorSetLayout sets;
    vk::UniqueDescriptorPool pool;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline trace, lighting;
    vk::UniqueSampler sampler;
    vk::Extent2D extent{};
    vk::DeviceAddress geometry{};
    std::vector<Shape> house, stock;       // Por lote e por modelo.
    std::vector<Shape> blocks;             // Por bloco do exterior.
    std::vector<uint32_t> blockUsed;       // Último quadro em que o bloco entrou.
    std::vector<Sectors::Block> around;
    std::vector<uint32_t> dirty;
    std::vector<Job> jobs;
    std::vector<vk::AccelerationStructureBuildGeometryInfoKHR> infos; // De `jobs`, no formato da chamada.
    std::vector<const vk::AccelerationStructureBuildRangeInfoKHR*> pointers;
    std::vector<std::unique_ptr<Slim>> slims;
    std::vector<Body> cast;
    std::vector<Slim*> worn;               // Por corpo, na ordem de `Deform::Target::bodies`.
    uint64_t castRevision{};
    Shape top, debris, remnants;
    Image image{MemoryKind::Rays};
    std::unique_ptr<Buffer> scratch;
    vk::DeviceSize scratchSize{};
    bool broken = true, fresh = true;
    std::array<Target,2> targets;
    std::vector<std::pair<uint32_t,Shape>> retired;
    uint32_t serial = 0, instanceCount = 0, pieceCount = 0;
};
}
