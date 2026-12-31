#pragma once
#include "room_geometry.hpp"
#include "../animation/movement.hpp"
#include <algorithm>
#include <array>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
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
    float tread = underfoot; // Obstáculo até esta altura do piso não o segura.
    bool opens = false;      // Gente: vira antes de andar e abre as portas do caminho.
};

// Parte do passo de quem está virado `off` radianos fora do rumo: inteira até 30°, nada de 75° em diante. Sem isso o
// corpo anda de lado ou de costas enquanto gira.
inline float facingPace(float off) { return std::clamp((1.308997f-off)/.785398f,0.f,1.f); }

// Quem anda no lugar do jogador: as medidas dele, sem abrir portas.
constexpr Traveler onFoot{.25f,playerStandingEye,.5f,true};

struct Waypoint { glm::vec3 p; bool climb; };

// Caminho em andamento. `retry` espera antes de replanejar após uma falha.
struct Route {
    std::vector<Waypoint> points;
    glm::vec3 goal{};
    size_t next{};
    float retry{};
    bool assigned{};
    bool partial{}; // Só chega perto: a procura acabou antes do destino.
    int trials{};   // Procuras seguidas que acabaram assim; cada uma dá mais fôlego à próxima.
    int door = -1;  // Folha que está sendo aberta; -1: nenhuma.
    bool holding{}; // Diante do trinco, virada, empurrando a folha.
    bool turning{}; // Parada, virando para o próximo ponto antes de andar.
    bool moved{};   // Andou no passo anterior.
    float clock{};  // Segundos na etapa atual da porta.
    void clear() { points.clear(); next = 0; retry = 0; assigned = partial = false; trials = 0; door = -1; holding = turning = false; clock = 0; }
};

enum class Medium : uint8_t { Floor, Wall, Ceiling, Air, Count };

// Viajante que também anda por parede e teto ou voa.
struct Climber {
    Traveler body;
    std::array<float,size_t(Medium::Count)> speeds{}; // m/s; 0: não tem o deslocamento.
    float speed(Medium m) const { return speeds[size_t(m)]; }
};

// Onde o corpo se apoia e para onde fica o seu alto. No ar, `up` é vertical.
struct Hold {
    // Como se chega aqui: pela mesma superfície, virando um canto, por um vão da laje ou voando.
    enum class Link : uint8_t { Along, Corner, Drop, Fly, Count };
    glm::vec3 p, up{0,1,0};
    Medium medium = Medium::Floor;
    Link link = Link::Along;
};

// Caminho por superfícies e pelo ar. O primeiro ponto é a partida.
struct Trek {
    std::vector<Hold> points;
    glm::vec3 goal{};
    size_t next{};
    float retry{};
    bool assigned{};
    bool partial{}; // Só chega perto: o limite do planejamento acabou antes do destino.
    void clear() { points.clear(); next = 0; retry = 0; assigned = partial = false; }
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

bool active(const RoomGeometry& room, int i);
Body posed(const RoomGeometry& room, const View& view, int i);
glm::vec2 local(const Body& b, glm::vec3 p);
bool segmentBox(glm::vec3 a, glm::vec3 b, glm::vec3 low, glm::vec3 high, float enter = 0, float leave = 1);
// Terreno plano em volta da casa e dos pontos dados, um pouco além do último obstáculo.
Terrain surroundings(const RoomGeometry& room, std::span<const glm::vec3> points);
// Apoio sob p até `maximum`: lances, lajes ou zonas; fora delas, o terreno.
float support(const RoomGeometry& room, glm::vec2 p, float maximum, const Terrain& terrain);
// Altura do piso visível sob p: nos lances quem anda sobe uma rampa, e o pé, o degrau. Fora deles, p.y.
float tread(const RoomGeometry& room, glm::vec3 p);
// Gira `yaw` na direção de `target`, no máximo `rate` rad/s vezes dt (5 por padrão).
void turn(float& yaw, float target, float dt, float rate = 5.f);
// Gira `yaw` para `target` a partir dos pés; sobre o alvo não gira.
void face(glm::vec3 feet, float& yaw, glm::vec3 target, float dt, float rate = 5.f);

// Grade de navegação sobre a geometria: nós por coluna, corpos móveis e A*. Num terreno grande, só existe
// o trecho por onde as procuras passam, e cada uma tem limite: se ele acaba, a rota chega perto e continua de lá.
class Navigator {
public:
    // `low`/`high` são os limites iniciais da grade, estendidos pela geometria em rebuild.
    Navigator(Terrain terrain, glm::vec2 low, glm::vec2 high);
    ~Navigator();
    Navigator(Navigator&&) noexcept;
    Navigator& operator=(Navigator&&) noexcept;
    // Reindexa a geometria inteira. Não mexe em rotas: quem chama as limpa.
    void rebuild(const RoomGeometry& room);
    // Desloca a grade, os corpos móveis e os nós em `d` acompanhando translateGeometry; zera as superfícies de
    // escalada. Mantém revisão, buckets e trincos.
    void translate(glm::vec3 d);
    // Reconstrói se as contagens ou RoomGeometry::shifted mudaram e atualiza os corpos móveis. Devolve true se reconstruiu.
    // `obstacle` é o corpo móvel fora da planta no instante da busca, por exemplo um veículo estacionado.
    bool updateGeometry(const View& view, std::optional<Body> obstacle = {});
    // Pontos da grade, ou o limite de uma procura quando ela não cabe inteira.
    size_t nodeCount() const { return whole ? nodes.size() : size_t(farEffort) << farTrials; }

    // Portas trancadas, por folha: não se abrem. Vazio: nenhuma.
    void bar(std::span<const uint8_t> bolted);
    // Portas de fresta vedada, por folha: ninguém passa por baixo delas. Vazio: nenhuma.
    void seal(std::span<const uint8_t> sealed);
    bool clear(glm::vec3 a, glm::vec3 b, const Traveler& traveler, bool stairs = false) const;
    bool walk(glm::vec3 a, glm::vec3 b, const Traveler& traveler) const;
    bool gap(glm::vec3 a, glm::vec3 b, const Traveler& traveler) const;
    int nearest(glm::vec3 at, const Traveler& traveler, bool start) const;
    void plan(Route& route, glm::vec3 from, glm::vec3 goal, const Traveler& traveler);
    // Como plan(), repetindo com mais fôlego enquanto a procura não sai do lugar. Falso: não há caminho até 0,30 m de
    // `goal`. Com Route::partial, a rota só chega perto e continua de lá.
    bool seek(Route& route, glm::vec3 from, glm::vec3 goal, const Traveler& traveler);

    struct Progress { bool arrived; float traveled; int door = -1; float rootUsed{}; }; // `door`: folha sendo aberta neste passo.
    // Anda pela rota até `goal`: replaneja, replaneja se o alvo saiu de `redirect`
    // e gira `yaw` para o trecho. `speed` já inclui ritmo e ferimentos de quem chama.
    Progress follow(Route& route, glm::vec3& feet, float& yaw, glm::vec3 goal, float dt, float speed,
                    const Traveler& traveler, float redirect, float rootBudget = -1.f);
    // Desloca em XZ sobre o apoio, sem abrir portas; devolve os metros horizontais aceitos.
    float displaceRoot(glm::vec3& feet, glm::vec2 world, Traveler traveler) const;

    // Trechos conferidos por planejamento de escalada ou voo; limita o tempo de um quadro.
    static constexpr int planEffort = 4000;
    // Pontos abertos por rota no chão de um terreno grande; dobram a cada procura que não chega.
    static constexpr int farEffort = 3000, farTrials = 2;
    // Rota mais rápida, contando a velocidade de cada deslocamento. Só troca de superfície entre vizinhas e
    // com os dois deslocamentos. Devolve quanto sobrou de `effort`; sem caminho, `trek` fica vazio.
    int plan(Trek& trek, glm::vec3 feet, glm::vec3 up, glm::vec3 goal, const Climber& climber, int effort = planEffort);
    struct Stride { bool arrived; float traveled; glm::vec3 heading; }; // `heading`: nulo se não andou.
    // Como o outro follow(), mas também leva `up` à normal da superfície. `pace` multiplica as velocidades.
    Stride follow(Trek& trek, glm::vec3& feet, glm::vec3& up, glm::vec3 goal, float dt, float pace,
                  const Climber& climber, float redirect);
    // Apoio em que o corpo se segura agora, com o ponto trazido à superfície; nulo se não há.
    std::optional<Hold> grip(glm::vec3 feet, glm::vec3 up, const Climber& climber);
    // Altura da laje, do terreno, do topo de um corpo ou, sem nada disso, do solo abaixo do centro dos pés.
    float landing(glm::vec3 feet) const;
    // `at.y` é a altura física da base do NPC; devolve a altura visível em XZ próxima dela,
    // ou `at.y` se não houver apoio alcançável.
    [[nodiscard]] float rootFootGround(glm::vec3 at) const;
    // Ponto livre mais próximo ao lado do corpo que está sob os pés, no caminho deles ou os prende.
    std::optional<glm::vec3> aside(glm::vec3 feet, const Traveler& traveler) const;
    // Onde ficar para usar o que está em `at`: ali mesmo, se o corpo cabe; senão, o ponto livre mais próximo no piso do
    // mesmo cômodo, a até `besideReach` do centro e de onde se sai. Nulo: não há.
    std::optional<glm::vec3> beside(glm::vec3 at, const Traveler& traveler) const;
    static constexpr float besideReach = 1.28f;

private:
    struct Surfaces;
    Surfaces& climbing(const Climber& climber, glm::vec3 feet); // Em dia com a geometria viva, em volta de `feet`.
    // Folha i fechada (no eixo do cômodo) e não trancada, que quem abre portas atravessa.
    bool openable(int i, const Traveler& traveler) const;
    bool shut(int i) const;
    bool locked(int i) const;
    // Folga que `traveler` usa para passar pelo corpo i: sob uma folha sem vedação, a de quem se comprime.
    float clearance(int i, const Traveler& traveler) const;
    // Ângulo da folha i em relação ao cômodo.
    float leafAngle(int i) const;
    // Folha fechada que o caminho cruza nos próximos passos; -1 se nenhuma.
    int doorAhead(const Route& route, glm::vec3 feet, const Traveler& traveler) const;
    void beginDoor(Route& route, glm::vec3 feet, int door, const Traveler& traveler) const;
    // Parada, gira para o próximo ponto antes de andar. True: só girou neste passo.
    bool turnFirst(Route& route, glm::vec3 feet, float& yaw, float dt) const;
    // Anda até o ponto de espera, vira para o trinco e empurra. Devolve a folha que está sendo aberta, ou -1.
    int doorStep(Route& route, glm::vec3 feet, float& yaw, float dt) const;
    struct Node {
        glm::vec3 p;
        glm::ivec2 column; // O produto das duas dimensões do terreno pode exceder INT_MAX.
        int parent = -1, heapIndex = -1;
        unsigned search = 0;
        float cost{}, rank{};
    };
    struct Column { int begin{}, end{}; };

    static constexpr int tileSide = 32; // Colunas por lado de um ladrilho.
    // Nós da coluna; monta o ladrilho dela na primeira vez, o que pode mover `nodes`.
    Column column(glm::ivec2 i) const {
        const glm::ivec2 t = i/tileSide, in = i-t*tileSide;
        const size_t key = size_t(t.y)*tileCount.x+t.x;
        int& tile = whole ? tiles[key] : sparseTiles.try_emplace(key,-1).first->second;
        if (tile < 0) build(t,tile);
        return columns[size_t(tile)*tileSide*tileSide+in.x+in.y*tileSide];
    }
    void build(glm::ivec2 at, int& tile) const;
    void forget();
    glm::ivec2 index(glm::vec2 p) const;
    bool contains(glm::ivec2 i) const { return i.x >= 0 && i.y >= 0 && i.x < dimensions.x && i.y < dimensions.y; }
    glm::ivec2 bucket(glm::vec2 p) const;
    void promote(int position);
    int pop();

    Terrain terrain;
    glm::vec2 gridLow, gridHigh;
    const RoomGeometry* room{};
    mutable std::vector<Node> nodes;
    mutable std::vector<Column> columns; // Dos ladrilhos montados, na ordem em que foram.
    mutable std::vector<int> tiles;      // Por ladrilho: o lugar em `columns`, ou -1.
    mutable std::unordered_map<size_t,int> sparseTiles; // Fora de uma sala pequena, só os ladrilhos visitados.
    glm::ivec2 tileCount{};
    bool whole{};                        // Terreno pequeno: tudo montado de uma vez.
    std::vector<int> heap, reverse;
    // Índice métrico para obstáculos estáticos. Folhas e os dois móveis
    // manipuláveis usam sempre a pose de View, fora desse índice.
    float bucketSide = 1.f;
    std::vector<std::vector<int>> buckets;
    std::array<Body,RoomGeometry::maxMotion> moving{};
    std::optional<Body> obstacle_;
    glm::vec2 origin{};
    glm::ivec2 dimensions{}, bucketSize{};
    size_t bodyCount{}, slabCount{}, flightCount{}, zoneCount{};
    uint32_t shifted{}; // RoomGeometry::shifted de rebuild.
    unsigned search{};
    int movingCount{};
    std::vector<uint8_t> locks; // Por folha: trancada não se abre. Vazio: nenhuma.
    std::vector<uint8_t> seals; // Por folha: de fresta vedada não se passa por baixo. Vazio: nenhuma.
    unsigned revision{}; // De rebuild.
    // Nascem na primeira escalada ou voo. Num terreno grande, cada uma cobre a vizinhança de um viajante.
    std::array<std::unique_ptr<Surfaces>,3> surfaces;
    unsigned uses{};
};
} // namespace venn
