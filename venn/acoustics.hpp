#pragma once
#include "exploration.hpp"
#include <span>

namespace venn {
// O que cada material deixa passar do som que o atravessa.
struct SoundMaterial {
    const char* name;
    float gain, cutoff;
};
// A ordem é a de MATERIALS em scene/acoustics.py.
constexpr SoundMaterial soundMaterials[] = {
    {"Alvenaria",.30f,.26f}, {"Madeira",.45f,.46f}, {"Vidro",.50f,.60f}, {"Tecido",.80f,.55f}, {"Metal",.35f,.50f}};
enum class SoundMaterialId : uint8_t { Masonry, Timber, Glass, Cloth, Metal };

// Caminhos do som na casa. O ar é uma grade sobre os cômodos: portas, janelas, escadas e rombos viram
// passagem pela própria geometria, sem portais desenhados. Com casas longe umas das outras, a grade é a da
// casa mais perto da vista; nas demais o som só atravessa ou não as paredes.
class Acoustics {
public:
    struct Area { glm::vec2 low, high; };
    explicit Acoustics(const Room& room);
    // Acompanha folhas, móveis, rombos e escombros. Só refaz o trecho que mudou.
    void update(const View& view);
    // Muda quando a passagem do som muda.
    unsigned revision() const { return changes; }
    // Casa cuja grade está em uso.
    const Area& area() const { return areas[current]; }

    // Distância pelo ar a partir de um ponto. Pode ser calculada aos poucos.
    class Field {
    public:
        glm::vec3 origin{};
        unsigned revision = 0;
        size_t area = 0;
        bool complete = false;
        std::size_t bytes() const;
    private:
        friend class Acoustics;
        struct Route { int cell; bool reached; glm::vec3 first, last; float inner; };
        std::vector<uint16_t> distance;
        std::vector<uint8_t> previous;
        std::array<std::vector<int>,8> buckets;
        std::vector<Route> routes;
        int wave = 0, limit = 0;
    };
    void start(Field& field, glm::vec3 origin, float range) const;
    // O campo é da grade em uso. Se não é, só vale recomeçar.
    bool fits(const Field& field) const { return field.area == current && field.distance.size() == open.size(); }
    // Avança até `cells` células; devolve o campo completo.
    bool expand(Field& field, int cells) const;

    // Como um ponto soa: volume e brilho restantes, e de onde e a que distância parece vir.
    struct Sound {
        float gain = 1, cutoff = 1;
        glm::vec3 position{};
    };
    // `ear` fica junto à origem do campo.
    Sound hear(Field& field, glm::vec3 ear, glm::vec3 source) const;

private:
    struct Solid {
        Body body;
        SoundMaterialId material;
        bool operator==(const Solid& o) const;
    };
    struct Box { glm::vec3 low, high; };
    static Box bounds(const Body& body);
    // Linha sem obstáculo, sem contar os corpos que envolvem as pontas.
    bool clear(glm::vec3 a, glm::vec3 b) const;
    template<class F> void crossed(glm::vec3 a, glm::vec3 b, F&& hit) const;
    void enter(size_t area);
    void refresh(const Box& changed);
    void block(const Solid& solid, glm::ivec3 low, glm::ivec3 high);
    int cell(glm::ivec3 c) const { return (c.z*size.y+c.y)*size.x+c.x; }
    glm::ivec3 at(int cell) const { return {cell%size.x,cell/size.x%size.y,cell/(size.x*size.y)}; }
    glm::vec3 center(int cell) const;
    glm::ivec3 locate(glm::vec3 p) const;
    template<class F> void entries(glm::vec3 p, F&& found) const;
    const Field::Route& route(Field& field, glm::vec3 source) const;

    const Room& room;
    std::vector<Area> areas; // Casas; mais de uma só quando não cabem juntas numa grade.
    size_t current = 0;
    mutable std::vector<int> crossing; // Rascunho de crossed().
    glm::vec3 low{};
    glm::ivec3 size{};
    std::vector<uint32_t> open; // Um bit por vizinho alcançável.
    // Lajes, vidros e corpos; cada lista só muda nos próprios índices.
    std::array<std::vector<Solid>,3> solids, incoming;
    std::array<std::vector<Box>,3> boxes;
    unsigned changes = 1;
};
}
