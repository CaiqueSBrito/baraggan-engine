#pragma once
#include "creature.hpp"
#include <memory>

namespace venn {
// Quem divide a cena com as criaturas neste quadro: jogador, NPC ou alimento.
struct Inhabitant {
    int id; // Estável entre salvamentos e abaixo de Habitat::firstCreature.
    std::string_view name; // Por onde `hospedeiro` o encontra.
    glm::vec3 feet;
    float height, radius;
    float speed = 0;   // m/s
    float effort = 0;  // Fôlego gasto, de 0 a 1.
    float voice = 0;   // Quanto está falando, de 0 a 1.
    float blood = 0;  // Quanto cheira a sangue, de 0 a 1.
    bool torch = false; // Lanterna acesa na mão.
    bool alive = true;
    std::string_view food; // Vazio: não é alimento.
};

// Luz das lâmpadas, do dia e da lanterna da vista. Sol é céu aberto acima do ponto.
class RoomLight final : public Ambient {
public:
    RoomLight(const Room& room, const View& view) : room(room), view(view) {}
    float light(glm::vec3 p) const override;
    float sun(glm::vec3 p) const override;
private:
    const Room& room;
    const View& view;
};

struct HabitatEvent { int creature; CreatureEvent event; };

// As criaturas de uma cena. Elas percebem quem o chamador apresenta e as de outra espécie; das iguais só
// ouvem os ruídos, para que um bando não cace a si mesmo.
class Habitat {
public:
    static constexpr int firstCreature = 1<<16; // Id de presença da criatura de índice zero.

    struct Member { std::shared_ptr<const Species> species; Individual who; };
    // Caixa de uma parte com a criatura apoiada na origem, frente em +Z e +Y para fora do apoio.
    struct PartBox { int part; glm::vec3 low, high; };
    struct Scene {
        const Room& room;
        const View& view;
        const Acoustics* acoustics; // Nulo: o som atravessa tudo.
        const Ambient& ambient;
        std::span<const Inhabitant> inhabitants;
        std::span<const Noise> noises; // Os que começaram neste quadro.
        std::span<const uint8_t> seals = {}; // Portas de fresta vedada, por folha.
        const WeatherConditions* weather = nullptr; // Consulta válida só durante o avanço.
        std::span<const int> perceptionTokens{}; // Habitantes seguidos dos membros; vazio no laboratório.
    };
    struct Aim { int creature = -1, part = -1; float distance = 0; };

    Habitat() = default;
    explicit Habitat(std::span<const Member> members); // Lança com o id da criatura.

    // Clona apenas membros nativos e caixas para restauração, sem navegação ou ruídos do habitat vivo.
    Habitat layout(size_t count) const { Habitat copy; copy.creatures.assign(creatures.begin(), creatures.begin()+count); return copy; }
    bool empty() const { return creatures.empty(); }
    size_t size() const { return creatures.size(); }
    Creature& creature(size_t i) { return creatures[i].body; }
    const Creature& creature(size_t i) const { return creatures[i].body; }
    const std::string& id(size_t i) const { return creatures[i].id; }
    void setHost(size_t i, std::string host) { creatures[i].host = std::move(host); }
    const std::string& host(size_t i) const { return creatures[i].host; }

    // Sem caixas, o tiro fere só o corpo.
    void shape(std::string_view species, std::span<const PartBox> boxes);
    // A geometria mudou sem mudar de tamanho; contagens diferentes são notadas sozinhas.
    void invalidate() { stale = true; }

    void advance(const Scene& scene, float dt);
    // O que aconteceu no último advance().
    std::span<const HabitatEvent> events() const { return log; }

    // Primeira criatura no raio e a parte atingida ou a mais próxima. `direction` é unitária.
    Aim aim(glm::vec3 origin, glm::vec3 direction, float limit) const;

    nlohmann::json saveMember(size_t i, const OriginFrame& frame) const;
    // Entrada autorada do catálogo, com posição e território globais; localId identifica alvos nesta cena.
    // Insere somente após validar; não ajusta posição após a chegada nem visibilidade.
    size_t appendMember(const Member& authored, std::string localId, const nlohmann::json& saved, const OriginFrame& frame);
    void save(nlohmann::json& out, const OriginFrame& frame) const;
    // Confere o estado salvo sem alterar nada; lança std::invalid_argument em erro.
    void check(const nlohmann::json& in, const OriginFrame& frame) const;
    // Em erro, lança com a causa e não altera nada.
    void restore(const nlohmann::json& in, const OriginFrame& frame);
    // Fica com as criaturas de `staged`, feito dos mesmos membros, e mantém as caixas e a navegação.
    void adopt(Habitat&& staged);
    // A base da cena mudou: soma d às criaturas, aos sons, aos eventos e à navegação. As caixas são relativas.
    void translate(glm::vec3 d) {
        for (auto& entry : creatures) entry.body.translate(d), entry.home += d;
        for (auto& sound : sounds) sound.noise.point += d;
        for (auto& event : log) event.event.point += d;
        if (terrain) terrain->low += xz(d), terrain->high += xz(d);
        if (navigator) navigator->translate(d);
    }

private:
    struct Entry {
        std::shared_ptr<const Species> species;
        std::string id, host;
        std::vector<PartBox> boxes;
        glm::vec3 home;
        Creature body;
    };
    struct Sound { int creature; Noise noise; };
    static constexpr size_t emissionCount = 11;
    using Emissions = std::array<Emission,emissionCount>;

    void collect(int creature);

    std::vector<Entry> creatures;
    std::vector<Sound> sounds; // Feitos pelas criaturas; as outras ouvem no quadro seguinte.
    std::vector<HabitatEvent> log;
    std::optional<Terrain> terrain;
    std::optional<Navigator> navigator;
    bool stale = true;
    // Reaproveitados a cada quadro.
    std::vector<Emissions> emissions;
    std::vector<Presence> present, others;
    std::vector<Noise> heard;
};
} // namespace venn
