#pragma once

#include "actors.hpp"
#include "blueprint.hpp"
#include "lights.hpp"
#include "nearby.hpp"
#include "placement.hpp"
#include "playable.hpp"
#include "systems.hpp"
#include "utterance.hpp"
#include "fallen.hpp"
#include "footing.hpp"
#include "gesture.hpp"
#include <nlohmann/json_fwd.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace venn {
class Audio;
struct View;
class Machine;
class Navigator;
struct NpcState;

// VG10: eixo local X e sua perpendicular no plano do piso, em metros.
struct Body {
    glm::vec2 center, half, axis;
    float bottom, top;
};
static_assert(sizeof(Body) == 32);
// Tapetes e outros objetos até esta altura do piso não seguram pessoas nem portas.
constexpr float underfoot = .04f;
struct Zone {
    glm::vec2 low, high;
    float floor;
    char name[48];
};
static_assert(sizeof(Zone) == 68);
// NAV1: caixas de laje remanescentes e lances no formato legado X,X,Z,Z.
struct NavSlab {
    glm::vec2 low, high;
    float bottom, top;
    bool operator==(const NavSlab&) const = default;
};
struct StairFlight {
    static constexpr int steps = 18; // Espelhos da malha, em 3 m de altura.
    glm::vec4 rect;
    float floor;
    bool operator==(const StairFlight&) const = default;
};
static_assert(sizeof(NavSlab) == 24 && sizeof(StairFlight) == 20);
// Som contínuo que sai de um ponto da casa; `clip` é um efeito do pacote de áudio.
struct SoundSource {
    std::string clip;
    glm::vec3 position;
    float volume, range;
};
// Fonte de luz presente na luz pré-calculada do pacote.
struct BakedLamp {
    glm::vec3 position;
    float power, radius;
};
// Mancha no piso que tira o apoio do pé.
struct Slick { glm::vec3 center; float radius, slip; };
// Trecho pavimentado de fora de casa (calçada ou pista), retângulo girado; `earth` é terra batida.
struct Paved { glm::vec2 center, half, axis; bool earth; };
// Espelho posto numa parede ou num móvel; `side` e `up` são os meios lados do vidro.
struct Mirror { glm::vec3 center, normal, side, up; };

struct City;
struct Room {
    static constexpr int maxDoors = 120;
    std::shared_ptr<const City> city; // Vida do bairro; nulo sem ela.
    static constexpr size_t maxMotion = 128; // Folhas, mesa e poltrona; o byte do vértice vai até 255.
    int doors{};
    std::vector<uint8_t> latchLeft; // Por porta: o trinco fica à esquerda.
    int table() const { return doors; }
    int chair() const { return doors+1; }
    int rug() const { return doors+2; }
    int radiogram() const { return doors+3; }
    std::vector<BakedLamp> bakedLamps; // A principal primeiro.
    std::vector<Zone> zones;
    const Zone* zone(glm::vec3 eye) const;
    std::array<glm::vec3,3> clues;
    // X inicial/final e Z do primeiro/último espelho da escada.
    glm::vec4 stairs{};
    bool hasNavigation{};
    std::vector<NavSlab> slabs;
    std::vector<StairFlight> flights;
    std::vector<Body> bodies;
    std::vector<uint8_t> removed;
    std::vector<uint8_t> layerSounds;    // SoundMaterialId de cada camada do atlas.
    std::vector<uint8_t> soundMaterials; // SoundMaterialId por corpo; os que faltam são alvenaria.
    std::vector<Body> panes;             // Vidros das janelas; o som não os atravessa inteiro. Vazio: quebrado.
    std::vector<Mirror> mirrors;
    std::vector<uint8_t> floorMaterials; // SoundMaterialId do piso, um por cômodo.
    std::vector<Slick> slicks;
    std::vector<float> floorSlips; // Escorregamento do piso, um por cômodo; vazio: nenhum.
    float damp = 1;                // Multiplica a umidade do piso externo.
    std::vector<Paved> paving;     // Pista e calçada de fora; a primeira que contém o ponto decide.
    // 0: firme; 1: sabão. Maior entre manchas, piso do cômodo e chuva no que está fora.
    float slip(glm::vec3 feet, float wetness) const;
    // Pé sobre piso pavimentado fora de casa; terra e fora de qualquer trecho dão falso.
    bool paved(glm::vec2 p) const;
    // Algo baixo e solto à frente do pé, que faz tropeçar.
    bool snag(glm::vec3 feet, glm::vec2 way, float width) const;
    static constexpr size_t maxSounds = 32;
    std::vector<SoundSource> sounds;
    std::vector<PlacedActor> npcs; // Os que têm modelo, como foram postos na planta.
    std::vector<MarkList> npcMarks; // Dono das listas que `npcs[i].marks` mostra; reservado antes de povoar.
    bool collides(int i) const { return i != rug() && !removed[i]; }
    // Pose da folha da porta aberta em `angle` radianos: cosseno, seno e deslocamento em XZ.
    glm::vec4 swung(int door, float angle) const;
    // `instance` é o blueprint do objeto na máquina montada com `blueprints` e `lightIds`.
    struct Trigger { Body volume; int body; uint32_t instance; std::optional<glm::vec3> grip; };
    std::vector<Trigger> triggers;
    // Pontos de pega dos objetos que os definem, no mundo; a mão vai até eles.
    std::map<std::string, glm::vec3, std::less<>> grips;
    // Puxador da folha `leaf` da porta `door`, do lado de `from`; `leaf` é o corpo que se move com ela.
    Grip knob(int door, const Body& leaf, glm::vec3 from) const;
    // Grafos e vínculos desta casa; nulo quando nenhum objeto tem blueprint.
    std::shared_ptr<const nlohmann::json> blueprints;
    // Perfis de movimento desta cena, para Actors::setMotion; nulo, valem os do pacote.
    std::shared_ptr<const nlohmann::json> profiles;
    // Personagens jogáveis desta cena além do de sempre.
    std::vector<Playable> players;
    std::vector<glm::vec4> lights;
    // Meia aresta do cubo que contém a própria luminária; ela não faz sombra em si.
    std::vector<float> lightRadii;
    std::vector<float> lightBounce;     // multiplica só a luz que rebate nas superfícies
    std::vector<glm::vec4> lightColors; // RGB linear e alcance em metros
    std::vector<glm::vec4> lightCones;  // direção e cosseno da borda do cone; -2 ilumina em volta
    std::vector<uint8_t> lightPublic;   // energia da rua: não dependem do disjuntor e acendem pela hora
    std::vector<std::string> lightIds;
    int roaming = 0; // Primeira das luzes que andam com os carros; lights.size() sem elas.
    // Quanto a luz `light` está acesa agora, de 0 a 1.
    float lit(const View& view, int light) const;
    LightMask controlled;
    int mainLight = -1;
    std::vector<DevicePlacement> devices;

    // Índices do plano do piso. Quem muda corpos, lajes ou zonas chama reindex(); com outra contagem, valem todos.
    void reindex() const;
    // Visitam, sem ordem e às vezes de novo, quem está perto; param quando `f` devolve verdadeiro.
    template<class F> bool bodiesAlong(glm::vec2 a, glm::vec2 b, float pad, F&& f) const {
        return bodyIndex.count() == bodies.size() ? bodyIndex.along(a,b,pad,f) : all(bodies.size(),f);
    }
    template<class F> bool slabsAlong(glm::vec2 a, glm::vec2 b, float pad, F&& f) const {
        return slabIndex.count() == slabs.size() ? slabIndex.along(a,b,pad,f) : all(slabs.size(),f);
    }
    template<class F> bool zonesAt(glm::vec2 p, F&& f) const {
        return zoneIndex.count() == zones.size() ? zoneIndex.in(p,p,f) : all(zones.size(),f);
    }
    // Cada corpo uma vez, em ordem. Os que se movem entram sempre.
    void bodiesIn(glm::vec2 low, glm::vec2 high, std::vector<int>& out) const;
    void bodiesNear(glm::vec2 a, glm::vec2 b, float pad, std::vector<int>& out) const;

private:
    template<class F> static bool all(size_t count, F&& f) {
        for (int i = 0; i < int(count); ++i) if (f(i)) return true;
        return false;
    }
    template<class F> void pick(std::vector<int>& out, F&& found) const;
    mutable Nearby bodyIndex, slabIndex, zoneIndex; // O índice de corpos deixa de fora os que se movem.
};

// Quanto a iluminação da rua está acesa: do fim da tarde ao amanhecer.
float streetLevel(const View& view);

// Primeiro contato de um raio: distância, normal da face e corpo de Room (-2 laje, -3 terreno, -1 nenhum).
struct RayHit { float distance; glm::vec3 normal{}; int body = -1; };
RayHit rayBox(glm::vec3 from, glm::vec3 direction, glm::vec3 low, glm::vec3 high, float limit);

// Hora e clima de abertura; a ordem é a dos canais de luz pré-calculada.
constexpr const char* periods[] = {"Dia", "Entardecer", "Noite"};
constexpr const char* skies[] = {"Seco", "Chuva", "Tempestade"};

struct Movement {
    glm::vec2 direction{};
    bool sprint{}, crouch{}, grab{};
};

// Os NPCs de `npcs` que caem agora: pose Caindo, sem andar. Onde o corpo está, e de onde ele cai.
std::vector<Downed> downedIn(std::span<const PlacedActor> npcs);

class Exploration {
public:
    Exploration(const Room& room, const View& start, Playable playable = {});
    // Gente e carros da rua: o corpo do jogador os desliza como paredes. Guarda só o span; quem o dá vive junto.
    void crowd(std::span<const Body> people) { crowd_ = people; }
    // Quem se joga: os números e o equipamento do personagem.
    const Playable& who() const { return who_; }
    // Troca quem se joga, sem mover o corpo.
    void become(Playable next) { who_ = std::move(next); }
    // Põe o jogador em pé no piso sob a câmera, de qualquer altura; sem cômodos, no terreno.
    void stand(View& view);
    // Tempo dos blueprints: corre mesmo sem controle do jogador e só para na pausa.
    void circuits(View& view, float dt);
    // Liga a gravação das falas, para a duração real.
    void attach(const Audio* audio) { sound = audio; }
    // Sistemas da cena para os blueprints; nulo: nenhum.
    void join(Systems* sys) { systems = sys; }
    const Targets* targets() const { return systems ? systems->targets : nullptr; }
    void advance(View& view, Movement input, float dt, Audio& audio);
    void interact();
    bool focused() const { return inspecting() || focus > 0; }
    bool inspecting() const { return inspection >= 0; }
    bool pointing() const { return target >= 0 || trigger >= 0 || evidence >= 0; } // Há algo utilizável sob o olhar.
    const char* action() const;
    const char* observation() const;
    // Último blueprint que parou por erro; vazio enquanto todos rodam.
    const std::string& failure() const { return halted; }
    // Grafo, nó e objeto em que `failure()` parou; vazio enquanto nada parou.
    const Machine::Halt& haltedAt() const { return haltAt; }
    // Máquina em execução, com as falas e poses dos NPCs; nula sem blueprints.
    const Machine* blueprintMachine() const { return machine.get(); }
    // NPCs com modelo, onde os blueprints os deixaram.
    std::span<const PlacedActor> npcs();
    // Boca do NPC que fala agora, pela gravação; id vazio: ninguém. `npcs()` a copia para o rosto dele.
    void speak(std::string_view id, Utterance mouth);
    // NPCs que caem agora, para o módulo de queda.
    std::vector<Downed> downed();
    // Põe o NPC onde o corpo está: no blueprint, se ele está na máquina; senão guarda o ponto para `npcs()`.
    void lay(std::string_view id, glm::vec3 feet);
    // As marcas de um NPC da planta: as da máquina, se ele está nela; senão as da planta.
    std::span<const Mark> marks(const PlacedActor& placed) const;
    // NPCs que a ocorrência encarna por conta própria: saem de npcs() e os blueprints não os comandam.
    void reserve(std::function<bool(std::string_view)> cast);
    // Varre uma esfera (raio zero: um raio) pela casa sólida, com portas e móveis onde estão.
    RayHit sweep(glm::vec3 origin, glm::vec3 direction, float limit, float radius = 0) const;
    // Distância do que está no centro do olhar: a casa ou um NPC dos blueprints.
    float gaze(const View& view, float limit) const;
    // O último uso de algo da casa: a mão do corpo vai até lá. Não muda a mecânica.
    struct Use { Handling kind{}; Grip grip; int door = -1; unsigned count = 0; };
    const Use& use() const { return lastUse; }
    void used(Handling kind, const Grip& grip, int door = -1);
    // O móvel que o jogador arrasta; -1 sem nenhum.
    int dragging() const { return held; }
    // Puxador da porta `door` na folha onde ela está agora, do lado de `from`; nulo se a porta não existe.
    std::optional<Grip> knob(int door, glm::vec3 from) const;
    // Portas que os NPCs não abrem; vazio: nenhuma. Repassa ao navegador, também quando ele é recriado.
    void bar(std::span<const uint8_t> locked);
    // Abre a porta, se ela não está trancada. Fica aberta.
    void open(int door);
    // Corpo sólido `i` (portas, móveis e paredes) onde está agora; os índices são os de `Room::bodies`.
    const Body& solid(int i) const { return body(i); }
    const Room& house() const { return room; }
    unsigned examined = 0;
    glm::vec3 feet() const { return {position.x, floor, position.y}; }
    // Desequilíbrio de quem anda; dura instantes e não é salvo.
    const Footing& balance() const { return footing; }
    static constexpr float standing = 1.78f; // olho em pé, do piso, qualquer que seja o ponto de partida

private:
    friend struct Pilot;
    friend class Replay;
    friend class Profile;
    friend class Live;
    friend class Case;
    friend class CaseControl;

    const Room& room;
    Playable who_;
    std::vector<Body> moving;
    std::span<const Body> crowd_; // Gente e carros da rua, de population; vazio não muda nada.
    std::map<std::string, glm::vec3, std::less<>> loose; // NPC sem máquina: o quadril que `lay` lhe deu.
    std::vector<uint8_t> locks; // Trancas das portas, para reaplicar ao navegador quando ele é recriado.
    std::string speaker; // Quem fala agora, para `npcs()`; vazio: ninguém.
    Utterance speakerMouth{};
    const Audio* sound = nullptr; // De onde vem a duração das falas gravadas.
    Systems* systems = nullptr; // Sistemas da cena que os nós usam; nulo: nenhum.
    mutable std::vector<int> close, touching; // Rascunho das buscas por corpos.
    const Body& body(int i) const { return i < room.rug() ? moving[i] : room.bodies[i]; }
    bool clear(int index, const Body& candidate, glm::vec2 player) const;
    void swing(View& view, int index, float dt);
    void walk(View& view, glm::vec2 delta);
    float surface(glm::vec2 point, float maximum) const;
    void fall(float dt);
    void aim(const View& view);
    glm::vec3 clue(int index) const;
    // Onde o olhar pousou na última mira, e a normal da face; é o ponto de pega de `interact()`.
    Grip sight;
    Use lastUse;
    // NPC dono do gatilho, ou nulo quando ele é de um objeto parado.
    const NpcState* npc(const Room::Trigger& trigger) const;
    Body volume(const Room::Trigger& trigger) const;
    void restart();
    void report(std::optional<std::string> error);

    glm::vec2 position;
    glm::vec3 oldDirection{};
    float floor = 0, lowered = 0, gait = 0, effort = 0, focus = 0;
    float fallSpeed = 0;
    bool grounded = true;
    struct Door { float angle = 0; bool open = false, blocked = false; };
    std::vector<Door> doors;
    int target = -1, evidence = -1, held = -1, inspection = -1;
    int trigger = -1;
    std::vector<uint8_t> states; // Um por luz da planta.
    // Copiar a exploração compartilha a máquina; a cópia chama restart() antes de alterá-la.
    std::shared_ptr<Machine> machine;
    std::vector<PlacedActor> bodies;
    std::function<bool(std::string_view)> reserved;
    // Só existe quando a cena tem NPC.
    std::shared_ptr<Navigator> navigation;
    std::string halted;
    Machine::Halt haltAt;
    Footing footing;
};
} // namespace venn
