#pragma once
#include "../actors/actors.hpp"
#include "city.hpp"
#include "room_geometry.hpp"
#include <glm/vec2.hpp>
#include <nlohmann/json_fwd.hpp>
#include <array>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace venn {
class Traffic;

// O que a pessoa faz agora. Walk, Cross e Flee andam; Look só olha; Wait espera a travessia livre.
enum class Act : uint8_t { Walk, Wait, Cross, Pause, Window, Look, Flee };
// Tiro ou barulho: quem está a `reach` do ponto se assusta. `shot` tira a chance de ficar paralisado.
struct Threat { glm::vec2 p; float reach; bool shot; };
// Atenção breve sem substituir a decisão de andar, ceder ou atravessar.
enum class StreetCue : uint8_t { None, Horn, Headlights };

// Uma pessoa na calçada. `side` é o lado relativo ao sentido de andar (+1 é a direita).
struct Walker {
    glm::vec2 p{}, prev{}, velocity{}, threat{}, look{};
    float yaw{}, prevYaw{}, pace{1.3f}, v{}, run{}, scale{1.f}, wet{}, openDelay{}, timer{}, recheck{};
    float blocked{}, s{};
    uint8_t cloth{};  // Como em PlacedActor.
    int model{}, umbrellaSlot{}, edge{-1}, dir{1}, side{1};
    Act act{Act::Walk};
    bool alive{}, umbrella{}, scared{}, frozen{}, fleeing{};
    std::vector<int> route; // Nós a visitar; o último é o próximo a alcançar.
    glm::vec2 streetLook{};
    float streetGlance{}, beamGrace{};
    StreetCue streetCue{};
#ifdef VIGILIA_DEVELOPMENT
    unsigned heardHorns{}, seenBeams{};
#endif
};

class Passersby {
public:
    Passersby(const City& city, const RoomGeometry& room, std::span<const CharacterInfo> models);

    void alarm(const Threat& threat);
    void notice(size_t index, StreetCue cue, glm::vec2 source);
    void step(float dt, float hour, float rain, glm::vec2 player, std::span<const Mover> movers,
              std::span<const Body> cars, const Traffic* traffic, const Seen& seen, std::span<const Mover> vehicle = {});

    std::span<const Crosswalk> crosswalks() const { return crosswalks_; }
    void movers(std::vector<Mover>& out) const;
    void actors(float alpha, std::vector<PlacedActor>& out) const;
    void poses(float alpha, std::vector<ModelPose>& out) const; // Só guarda-chuvas abertos.
    std::span<const Walker> walkers() const { return walkers_; }

    nlohmann::json save() const;
    void restore(const nlohmann::json& data);

private:
    struct Node { glm::vec2 p; float weight{}; std::vector<int> adj; };
    struct Edge {
        int from{}, to{}, way{}, side{}, crosswalk{-1};
        float len{};
        std::vector<glm::vec2> pts;
        std::vector<float> at, margin; // Distância acumulada e folga lateral em cada ponto.
    };
    struct Pose { glm::vec2 p, t; float margin; };

    int people_{};
    float open_{}, close_{};
    std::array<float, 24> peopleHours_{};
    const City* city_; // De quem cria; vive mais que este objeto.
    std::vector<City::Shop> shops_;
    City::Range umbrellas_{};
    uint64_t seed_{}, counter_{};
    bool seeded_{};
    std::vector<CharacterInfo> models_;
    std::vector<float> modelCum_, wayPeople_;
    std::vector<Body> obstacles_;
    std::unordered_map<uint64_t, std::vector<int>> cells_; // Grade dos obstáculos, célula de 4 m.
    std::vector<Node> nodes_;
    std::vector<Edge> edges_;
    std::vector<Crosswalk> crosswalks_;
    std::vector<int> shopNode_, spawnEdges_;
    std::vector<float> spawnCum_, goalCum_;
    std::vector<Walker> walkers_;

    // Estado do passo atual, válido só dentro de step().
    glm::vec2 player_{};
    float rain_{}, hour_{};
    std::span<const Mover> movers_, vehicle_;
    std::span<const Body> cars_;
    const Traffic* traffic_{};

    // Dijkstra: buffers reaproveitados; mark_ guarda a época da última busca.
    std::vector<float> g_;
    std::vector<int> from_;
    std::vector<uint32_t> mark_;
    uint32_t epoch_{};
    std::vector<std::pair<float, int>> heap_;

    uint64_t next();
    float unit();
    float roll(float lo, float hi);
    int pick(int n);

    void buildObstacles(const RoomGeometry& room);
    void buildNetwork(const City& city);
    void buildGoals(const City& city);
    static void finish(Edge& e);

    Pose pose(int edge, float s) const;
    int count() const;
    int targetCount(float hour, float rain) const;
    void makeWalker(Walker& w, int edge, float s, int dir);
    bool trySpawn(const Seen& seen);
    void despawn(const Seen& seen);
    bool hits(int self, glm::vec2 q) const;
    bool roadClear(glm::vec2 a, glm::vec2 b, float seconds) const;
    bool laneFree(int self, int side) const;
    int edgeBetween(int a, int b) const;

    void explore(int from, float maxCost, int goal);
    int farthest(glm::vec2 from) const;
    void buildRoute(std::vector<int>& route, int from, int goal) const;
    int chooseGoal();
    void planAfter(Walker& w, int node);
    void startFlee(int i);

    void think(int i, float dt);
    void move(int i, float dt);
    void arrive(int i, int node);
    void followers();
};
}
