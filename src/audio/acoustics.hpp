#pragma once
#include "../world/room.hpp"
#include <span>

namespace venn {
// O que cada material deixa passar do som que o atravessa e quanto absorve, de 0 a 1, do que bate nele em
// graves, médios e agudos (250 Hz, 1 kHz e 4 kHz).
struct SoundMaterial {
    const char* name;
    float gain, cutoff;
    glm::vec3 absorption;
};
// A ordem é a de MATERIALS em scene/acoustics.py.
constexpr SoundMaterial soundMaterials[] = {
    {"Alvenaria",.30f,.26f,{.04f,.05f,.06f}}, {"Madeira",.45f,.46f,{.16f,.10f,.09f}}, {"Vidro",.50f,.60f,{.22f,.10f,.04f}},
    {"Tecido",.80f,.55f,{.20f,.50f,.65f}}, {"Metal",.35f,.50f,{.05f,.05f,.06f}}};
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
        // Desloca o campo junto com a grade: origem e trechos alcançados.
        void translate(glm::vec3 d) {
            origin += d;
            for (auto& r : routes) if (r.reached) { r.first += d; r.last += d; }
        }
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
    // Desloca a grade, as casas, os corpos e os volumes medidos; os índices e as medidas ficam.
    void translate(glm::vec3 d);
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

    // Como um lugar reverbera: tempo para o som cair 60 dB em graves, médios e agudos, e a amplitude que ele
    // sustenta em relação ao som direto a 1 m da fonte.
    struct Reverb {
        glm::vec3 seconds{};
        float level = 0;
        bool operator==(const Reverb&) const = default;
    };
    static constexpr int outside = -1;
    // Cômodo de um ponto, pelo índice em Room::zones; o vão das portas vale pelo cômodo ao lado.
    int place(glm::vec3 p) const;
    // Volume, materiais e aberturas medidos na geometria viva. Porta e rombo somam o cômodo do outro lado na
    // proporção em que o som passa; para fora, o que sai não volta. Fora, vale o que cerca o ouvinte: muros
    // próximos e cobertura devolvem o som, o campo aberto quase não.
    Reverb reverb(int place) const;
    // Multiplicador do tempo de um cômodo, ou de todo o exterior com `outside`, de 0 (seco) a 2.
    void setReverb(int place, float scale);

    // Material em que se apoia um corpo com a normal do apoio `up`; vazio na terra ou sem apoio.
    std::optional<SoundMaterialId> surface(glm::vec3 contact, glm::vec3 up) const;

private:
    struct Solid {
        Body body;
        SoundMaterialId material;
        bool operator==(const Solid& o) const;
    };
    struct Box { glm::vec3 low, high; };
    // Um cômodo medido. `absorbed` já conta o que sai para fora da casa.
    struct Opening { int place; float area; };
    struct Space {
        glm::vec3 absorbed{};
        float surface = 0, volume = 0, scale = 1;
        std::vector<Opening> openings;
        bool known = false, stale = true;
    };
    // Medição em curso: piso, teto e móveis de uma vez, as paredes aos poucos.
    struct Survey {
        int zone = outside, next = 0, rows = 0;
        std::array<int,4> columns{};
        float height = 0;
        Space space;
    };
    // Ar livre em volta do ouvinte, medido por raios em anéis; cada um tem o oposto no mesmo anel.
    struct Yard {
        static constexpr int rings = 4, turns = 12, rays = rings*turns;
        glm::vec3 origin{};
        unsigned revision = 0;
        int next = 0;
        bool known = false;
        std::array<float,rays> closed{}, length{}; // Quanto o raio está fechado, de 0 a 1, e até onde foi.
        std::array<glm::vec3,rays> kept{};         // O que a superfície devolve, por faixa.
        Reverb around;
        float scale = 1;
    };
    static Box bounds(const Body& body);
    // Linha sem obstáculo, sem contar os corpos que envolvem as pontas.
    bool clear(glm::vec3 a, glm::vec3 b) const;
    // `into` conta também o corpo onde a linha termina.
    template<class F> void crossed(glm::vec3 a, glm::vec3 b, F&& hit, bool into = false) const;
    void enter(size_t area);
    void track(const View& view);
    void refresh(const Box& changed);
    void block(const Solid& solid, glm::ivec3 low, glm::ivec3 high);
    void survey(glm::vec3 eye);
    void look(glm::vec3 eye);
    void cast(int ray);
    void enclose();
    void begin(int zone);
    void wall(int sample);
    void leak(Space& space, int place, float area) const;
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
    std::vector<Space> spaces; // Um por cômodo.
    Survey measuring;
    Yard yard;
};
}
