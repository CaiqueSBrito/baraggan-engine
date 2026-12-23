#pragma once
#include "exploration.hpp"
#include <array>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <span>
#include <vector>

namespace venn {
struct View;

// Chão externo ao cômodo: vale como apoio em low..high onde nenhuma zona cobre o ponto.
struct Terrain {
    glm::vec2 low, high;
};

// Medidas do viajante. `climbs` libera descer e subir pelo vão de um lance.
struct Traveler {
    float radius, height, doorClearance = 0;
    bool climbs = false;
};

struct Waypoint { glm::vec3 p; bool climb; };

// Caminho em andamento. `retry` espera antes de replanejar após uma falha.
struct Route {
    std::vector<Waypoint> points;
    glm::vec3 goal{};
    size_t next{};
    float retry{};
    bool assigned{};
    void clear() { points.clear(); next = 0; retry = 0; assigned = false; }
};

inline glm::vec2 xz(glm::vec3 p) { return {p.x,p.z}; }
inline glm::vec3 point(glm::vec2 x, float y) { return {x.x,y,x.y}; }
inline glm::vec2 across(glm::vec2 x) { return {-x.y,x.x}; }
inline float norm2(glm::vec3 v) { return glm::dot(v,v); }
inline float norm2(glm::vec2 v) { return glm::dot(v,v); }
inline bool inside(glm::vec2 p, glm::vec2 lo, glm::vec2 hi) {
    return p.x >= lo.x && p.y >= lo.y && p.x <= hi.x && p.y <= hi.y;
}
inline float ramp(const StairFlight& f, glm::vec2 p) { return f.floor+3.f*(p.y-f.rect.z)/(f.rect.w-f.rect.z); }
inline bool onFlight(const StairFlight& f, glm::vec2 p) { return inside(p,{f.rect.x,f.rect.z},{f.rect.y,f.rect.w}); }

bool active(const Room& room, int i);
Body posed(const Room& room, const View& view, int i);
glm::vec2 local(const Body& b, glm::vec3 p);
bool segmentBox(glm::vec3 a, glm::vec3 b, glm::vec3 low, glm::vec3 high, float enter = 0, float leave = 1);
// Terreno plano em volta da casa e dos pontos dados, um pouco além do último obstáculo.
Terrain surroundings(const Room& room, std::span<const glm::vec3> points);
// Apoio sob p até `maximum`: lances, lajes ou zonas; fora delas, o terreno.
float support(const Room& room, glm::vec2 p, float maximum, const Terrain& terrain);
// Altura do piso visível sob p: nos lances quem anda sobe uma rampa, e o pé, o degrau. Fora deles, p.y.
float tread(const Room& room, glm::vec3 p);
// Gira `yaw` na direção de `target`, no máximo 5 rad/s vezes dt.
void turn(float& yaw, float target, float dt);
// Gira `yaw` para `target` a partir dos pés; sobre o alvo não gira.
void face(glm::vec3 feet, float& yaw, glm::vec3 target, float dt);

// Grade de navegação sobre a geometria: nós por coluna, corpos móveis e A*.
class Navigator {
public:
    // `low`/`high` são os limites iniciais da grade, estendidos pela geometria em rebuild.
    Navigator(Terrain terrain, glm::vec2 low, glm::vec2 high);
    // Reindexa a geometria inteira. Não mexe em rotas: quem chama as limpa.
    void rebuild(const Room& room);
    // Reconstrói se as contagens mudaram e atualiza os corpos móveis. Devolve true se reconstruiu.
    bool updateGeometry(const View& view);
    size_t nodeCount() const { return nodes.size(); }

    bool clear(glm::vec3 a, glm::vec3 b, const Traveler& traveler, bool stairs = false) const;
    bool walk(glm::vec3 a, glm::vec3 b, const Traveler& traveler) const;
    bool gap(glm::vec3 a, glm::vec3 b, const Traveler& traveler) const;
    int nearest(glm::vec3 at, const Traveler& traveler, bool start) const;
    void plan(Route& route, glm::vec3 from, glm::vec3 goal, const Traveler& traveler);

    struct Progress { bool arrived; float traveled; };
    // Anda pela rota até `goal`: replaneja, replaneja se o alvo saiu de `redirect`
    // e gira `yaw` para o trecho. `speed` já inclui ritmo e ferimentos de quem chama.
    Progress follow(Route& route, glm::vec3& feet, float& yaw, glm::vec3 goal, float dt, float speed,
                    const Traveler& traveler, float redirect);

private:
    struct Node {
        glm::vec3 p;
        int column, parent = -1, heapIndex = -1;
        unsigned search = 0;
        float cost{}, rank{};
    };
    struct Column { int begin{}, end{}; };

    int column(glm::ivec2 i) const { return i.x+i.y*dimensions.x; }
    glm::ivec2 index(glm::vec2 p) const;
    bool contains(glm::ivec2 i) const { return i.x >= 0 && i.y >= 0 && i.x < dimensions.x && i.y < dimensions.y; }
    glm::ivec2 bucket(glm::vec2 p) const;
    void promote(int position);
    int pop();

    Terrain terrain;
    glm::vec2 gridLow, gridHigh;
    const Room* room{};
    std::vector<Node> nodes;
    std::vector<Column> columns;
    std::vector<int> heap, reverse;
    // Índice métrico para obstáculos estáticos. Folhas e os dois móveis
    // manipuláveis usam sempre a pose de View, fora desse índice.
    std::vector<std::vector<int>> buckets;
    std::array<Body,32> moving{};
    glm::vec2 origin{};
    glm::ivec2 dimensions{}, bucketSize{};
    size_t bodyCount{}, slabCount{}, flightCount{}, zoneCount{};
    unsigned search{};
    int movingCount{};
};
} // namespace venn
