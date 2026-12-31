#pragma once

#include "../blueprint/blueprint.hpp"
#include "../animation/movement.hpp"
#include "../animation/state_poses.hpp"
#include "../world/room.hpp"
#include "../blueprint/systems.hpp"
#include "../audio/utterance.hpp"
#include "../actors/fallen.hpp"
#include "footing.hpp"
#include "../animation/gesture.hpp"
#include <nlohmann/json_fwd.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace venn {
class Audio;
struct BanePose;
struct View;
class Machine;
class Navigator;
struct NpcState;

class Exploration {
public:
    // `cited`: as regras desligadas que esta partida usa. Lança std::runtime_error se uma delas não está na casa.
    // Com `freePlay`, os IDs de regras `free` se juntam a `cited`.
    Exploration(const Room& room, const View& start, Playable playable = {}, std::vector<std::string> cited = {}, bool freePlay = true);
    // Gente e carros da rua: o corpo do jogador os desliza como paredes. Guarda só o span; quem o dá vive junto.
    void crowd(std::span<const Body> people) { crowd_ = people; }
    // Quem se joga: os números e o equipamento do personagem.
    const Playable& who() const { return who_; }
    // Troca quem se joga, sem mover o corpo.
    void become(Playable next) { who_ = std::move(next); }
    // Põe o jogador em pé no piso sob a câmera, de qualquer altura; sem cômodos, no terreno.
    void stand(View& view);
    // Desloca tudo que guarda posição do mundo em `d`: jogador, objetos, mira, uso, assentos e o navegador. Não mexe em
    // offsets, direções, multidão, máquina, casa nem na View.
    void translate(glm::vec3 d);
    // O ponto de partida padrão vale para qualquer planta, e pode haver uma parede ou um móvel nele: começa então no
    // lugar livre mais perto, no mesmo cômodo e no mesmo piso. O de uma ocorrência é do autor e não muda.
    void clearStart(View& view);
    // Leva o jogador a outro lugar: em pé no piso `feet`, sem o móvel que arrastava nem o que examinava.
    void put(View& view, glm::vec3 feet);
    bool canStand(glm::vec3 feet) const;
    // Tempo dos blueprints: corre mesmo sem controle do jogador e só para na pausa.
    // A partida acabou de voltar do arquivo: os nós que esperavam rodam outra vez, e as regras ouvem partida.carregou.
    void returned(View& view);
    void circuits(View& view, float dt);
    // Liga o pacote antes do primeiro evento de uma partida ou da restauração da candidata.
    void bindCognition(const std::filesystem::path& folder);
    const std::shared_ptr<const intelligence::Package>& cognitionPackage() const { return cognitivePackage; }
    void bindAnimations(const std::filesystem::path& folder);
    // Candidato explícito; nulo inicia uma sessão sem perfil.
    void bindAnimations(const std::filesystem::path& folder, std::shared_ptr<const intelligence::Package> candidate);
    // Avança e entrega o estado de todos, vistos ou não.
    void animate(const std::filesystem::path& folder, float dt);
    void animatePlayer(BanePose&, float dt);
    // Troca só por um controlador preparado para o modelo do NPC. Falso mantém o vínculo e a execução.
    bool changeController(std::string_view npc, std::string_view id);
    // Parâmetros e gatilhos do NPC; nulo: sem controlador.
    animation::Instance* controller(std::string_view npc) { return controllers.find(npc); }
    const animation::Instance* controller(std::string_view npc) const { return controllers.find(npc); }
    void hear(); // As regras respondem já ao que os sistemas avisaram, sem esperar o próximo quadro.
    // Liga a gravação das falas, para a duração real.
    void attach(const Audio* audio) { sound = audio; }
    // Sistemas da cena para os blueprints; nulo: nenhum.
    void join(Systems* sys) { systems = sys; }
    const Targets* targets() const { return systems ? systems->targets : nullptr; }
    // Oferece a ação do jogador às regras, com o que está na mira, e diz se alguma ficou com ela. `early`: as que vêm
    // antes do uso normal da casa.
    bool request(ActionId action, bool early);
    // Alguma regra em pé pode ficar com esta ação. Barato: não olha a mira.
    bool awaits(ActionId action) const;
    bool complete(const Ticket& ticket, const std::function<std::string_view()>& apply);
    // Continua o nó que esperava um sistema, pela saída `exit`; ver Machine::resume.
    bool resume(const Ticket& ticket, std::size_t exit, std::span<const Value> out = {});
    void advance(View& view, Movement input, float dt, Audio& audio);
    void interact();
    bool focused() const { return inspecting() || focus > 0 || study; }
    bool inspecting() const { return inspection >= 0 || (study && study->open); }
    bool pointing() const { return target >= 0 || trigger >= 0 || evidence >= 0; } // Há algo perto sob o olhar, com ou sem uso.
    bool usable() const; // O próximo interact() faz alguma coisa.
    // A casa foi refeita (Room::revision): a mira apontava para os gatilhos de antes, e a do próximo passo vale.
    void lose();
    const char* action() const;
    const char* observation() const;
    // Último blueprint que parou por erro; vazio enquanto todos rodam.
    const std::string& failure() const { return halted; }
    // Grafo, nó e objeto em que `failure()` parou; vazio enquanto nada parou.
    const Machine::Halt& haltedAt() const { return haltAt; }
    // Máquina em execução, com as falas e poses dos NPCs; nula sem blueprints.
    const Machine* blueprintMachine() const { return machine.get(); }
    // Registra percepção do domínio, fora da execução de um nó.
    bool observeNpc(std::string_view npc, intelligence::Observation observed);
    // O lugar tem regras de cena. Sem casa não há onde vinculá-las, e a partida salva e carrega sozinha.
    bool ruled() const;
    // NPCs com modelo, onde os blueprints os deixaram.
    std::span<const PlacedActor> npcs();
    // Boca do NPC que fala agora, pela gravação; id vazio: ninguém. `npcs()` a copia para o rosto dele.
    void speak(std::string_view id, Utterance mouth);
    // NPCs que caem agora, para o módulo de queda.
    std::vector<Downed> downed();
    // Põe o NPC onde o corpo está: no blueprint, se ele está na máquina; senão guarda o ponto para `npcs()`.
    void lay(std::string_view id, glm::vec3 feet);
    // Leva o NPC a outro lugar e acaba com a caminhada dele. Falso: ele não está nos blueprints, que por isso não o salvam.
    bool put(std::string_view npc, glm::vec3 feet);
    // Devolve à planta um NPC que os blueprints não têm.
    void replant(std::string_view npc);
    // Esconde ou volta a mostrar um NPC ou uma peça: escondido, sai de `npcs()`, da mira e do uso.
    void show(std::string_view id, bool visible);
    bool hidden(std::string_view id) const { return unseen.contains(id); }
    // Outro sistema comanda este NPC ou aparelho; ver `reserve`.
    bool claimed(std::string_view id) const { return reserved && reserved(id); }
    // Onde está um NPC da planta agora, e o volume dele; `yaw` em radianos.
    struct Spot { glm::vec3 feet; float yaw; };
    Spot spot(const Thing& npc) const;
    Body volume(const Thing& npc) const;
    // As marcas de um NPC da planta: as da máquina, se ele está nela; senão as da planta.
    std::span<const Mark> marks(const PlacedActor& placed) const;
    // NPCs que a ocorrência comanda por conta própria: os blueprints não os mudam, e eles saem de npcs().
    // `puppet`: o corpo dos que ainda aceitam as decisões do perfil deles.
    void reserve(std::function<bool(std::string_view)> cast,
                 std::function<std::optional<NpcPuppet>(std::string_view)> puppet = {});
    // Varre uma esfera (raio zero: um raio) pela casa sólida, com portas e móveis onde estão.
    // `through`: os corpos desta peça não contam.
    RayHit sweep(glm::vec3 origin, glm::vec3 direction, float limit, float radius = 0, const Thing* through = nullptr) const;
    // Piso sob o ponto, ou até 0,5 m acima dele; nulo sem nenhum.
    std::optional<float> ground(glm::vec3 at) const;
    // Dá para ir a pé de um ponto ao outro com as portas como estão. `opens`: gente, que abre as destrancadas.
    bool reaches(const View& view, glm::vec3 from, glm::vec3 to, bool opens = false);
    // Distância do que está no centro do olhar: a casa ou um NPC dos blueprints.
    float gaze(const View& view, float limit) const;
    // Onde a mão encontra o que o olho vê em `point`: a superfície do choque, ou o próprio ponto se nada ali tem colisor.
    Grip contact(const View& view, glm::vec3 point) const;
    // O último uso de algo da casa: a mão do corpo vai até lá. Não muda a mecânica.
    struct Use { Handling kind{}; Grip grip; int door = -1; unsigned count = 0; };
    const Use& use() const { return lastUse; }
    void used(Handling kind, const Grip& grip, int door = -1);
    // O móvel que o jogador arrasta; -1 sem nenhum.
    int dragging() const { return tow && tow->pulled ? tow->body : held; }
    // Arrasto pedido por uma regra: o corpo `body` segue o jogador a `speed` m/s, com o G solto ou não, até `drop`, uma
    // queda ou uma troca de lugar. Falso: o corpo não está no piso do jogador, ou ele já arrasta ou examina algo.
    bool drag(int body, float speed);
    void drop() { if (tow) tow->pulled = false; }
    // A peça da Biblioteca que uma regra fez arrastar. Largada, ela fica onde está até quem a pediu gravar o lugar na
    // cena e chamar `settle`.
    struct Tow { int body; float speed; Body box; bool pulled = true; };
    const std::optional<Tow>& towed() const { return tow; }
    void settle() { tow.reset(); }
    // Aproxima o olhar de `point` e mostra a nota até o jogador voltar. Vazio: volta já.
    struct Study { glm::vec3 point; std::string note; float focus = 0; bool open = true; };
    const std::optional<Study>& studying() const { return study; }
    void examine(std::optional<Study> what);
    // Senta o jogador em `at`, com os olhos `eyes` metros acima. Ele olha e usa as coisas, sem andar, até `put` ou `rise`.
    void sit(View& view, glm::vec3 at, float eyes);
    void rise() { seat.reset(); }
    // Sentado num veículo que anda: o assento é dele, e não da casa.
    void ride(View& view, glm::vec3 at, float eyes) { sit(view,at,eyes); aboard_ = true; }
    bool riding() const { return seat.has_value() && aboard_; }
    bool seated() const { return seat.has_value(); }
    // Puxador da porta `door` na folha onde ela está agora, do lado de `from`; nulo se a porta não existe.
    std::optional<Grip> knob(int door, glm::vec3 from) const;
    // Portas que os NPCs não abrem; vazio: nenhuma. Repassa ao navegador, também quando ele é recriado.
    void bar(std::span<const uint8_t> locked);
    std::span<const uint8_t> bolts() const { return locks; } // Por folha: 1 trancada. Vazio: nenhuma.
    bool locked(int door) const { return size_t(door) < locks.size() && locks[door]; }
    // Abre a porta, se ela não está trancada. Fica aberta.
    void open(int door);
    void shut(int door) { doors[door].open = false; }
    // `open`: aberta ou abrindo; `angle` em radianos, zero encostada.
    struct Leaf { float angle; bool open; };
    Leaf leaf(int door) const { return {doors[door].angle,doors[door].open}; }
    // A porta trancada que o jogador tentou abrir desde a última pergunta; -1: nenhuma.
    int refused() { return std::exchange(tried,-1); }
    // Corpo sólido `i` (portas, móveis e paredes) onde está agora; os índices são os de `Room::bodies`.
    const Body& solid(int i) const { return body(i); }
    const Room& house() const { return room; }
    unsigned examined = 0;
    glm::vec3 feet() const { return {position.x, floor, position.y}; }
    glm::vec2 wishVelocity() const { return wish_; }
    // Desequilíbrio de quem anda; dura instantes e não é salvo.
    const Footing& balance() const { return footing; }
    float exertion() const { return effort; } // De quem corre, de 0 a 1.
    bool onGround() const { return grounded; }
    int aimedBody() const { return target; }
    bool aimedDetail() const { return trigger >= 0 || evidence >= 0; }
    size_t doorCount() const { return doors.size(); }
    size_t storageBytes() const { return sizeof(*this) + moving.capacity()*sizeof(Body) + doors.capacity()*sizeof(Door); }

private:
    friend class Replay;
    friend class Case;
    friend class CaseControl;
    friend struct Snapshot;

    void bindCognition(std::shared_ptr<const intelligence::Package> approved);
    void bindProfiles(const std::shared_ptr<const intelligence::Package>& package); // Na máquina de agora.
    void bindAnimationState(const std::filesystem::path& folder, const std::shared_ptr<const intelligence::Package>* candidate);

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
    const Body& body(int i) const { return i < room.movingEnd() ? moving[i] : tow && i == tow->body ? tow->box : room.bodies[i]; }
    // As buscas de Room, com a peça arrastada, que já não está onde o índice a põe.
    void within(glm::vec2 low, glm::vec2 high, std::vector<int>& out) const;
    void along(glm::vec2 a, glm::vec2 b, float pad, std::vector<int>& out) const;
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
    // Instância do dono do gatilho, um de `room.triggers`; kNoInstance se ele não está na máquina desta partida.
    uint32_t instance(const Room::Trigger& trigger) const;
    void bind() const;
    // NPC dono do gatilho, ou nulo quando ele é de um objeto parado.
    const NpcState* npc(const Room::Trigger& trigger) const;
    Body volume(const Room::Trigger& trigger) const;
    Body volume(Body box, const NpcState& npc) const; // `box`: a do lugar na planta.
    struct Lights;
    void restart();
    Navigator& paths(); // O navegador, montado no primeiro uso.
    void report(std::optional<std::string> error);

    glm::vec2 position;
    glm::vec2 wish_{};
    glm::vec3 oldDirection{};
    float floor = 0, lowered = 0, gait = 0, effort = 0, focus = 0;
    float fallSpeed = 0;
    bool grounded = true;
    struct Door { float angle = 0; bool open = false, blocked = false; };
    std::vector<Door> doors;
    int target = -1, evidence = -1, held = -1, inspection = -1;
    int tried = -1;
    std::optional<Tow> tow;
    std::optional<Study> study;
    struct Seat { glm::vec3 at; float eyes; };
    std::optional<Seat> seat;
    bool aboard_ = false;
    int trigger = -1;
    std::vector<uint8_t> states; // Um por luz da planta.
    // Copiar a exploração compartilha a máquina; a cópia chama restart() antes de alterá-la.
    std::shared_ptr<Machine> machine;
    // Instâncias em `machine`, paralelas a `room.triggers`: quem troca a máquina troca junto.
    struct Bound { std::vector<uint32_t> instances; uint32_t revision{}; };
    mutable Bound bound; // Refeito no primeiro uso depois que o editor muda os gatilhos.
    std::vector<PlacedActor> bodies;
    // Estado lógico da animação por NPC; a cópia da partida leva o seu e partilha as definições.
    std::shared_ptr<const animation::Bank> bank;
    std::shared_ptr<const intelligence::Package> cognitivePackage;
    std::optional<std::pair<std::filesystem::path, uint32_t>> animated; // Pasta e revisão da casa já vinculadas.
    animation::Controllers controllers;
    std::optional<animation::Instance> playerController;
    std::map<std::string, std::string, std::less<>> animationChoices; // Só escolhas da partida.
    struct RootRig { const animation::ModelPoses* poses{}; float scale{1.f}; };
    std::map<std::string, RootRig, std::less<>> rootRigs;
    void bindRoot(const PlacedActor&, const animation::Bank::Use&);
    std::optional<glm::vec2> npcRoot(std::string_view, float);
    void syncAnimations();
    void restoreAnimations(const nlohmann::json&);
    void checkAnimationWaits();
    AnimationReply commandAnimation(const AnimationOrder&);
    AnimationOutcome animationOutcome(std::string_view, std::uint32_t);
    void animationFacts(std::span<const std::pair<std::string, animation::Event>>);
    // Snapshot e anfitriões sem animação não precisam ligar o módulo que abre o banco.
    struct AnimationOps {
        nlohmann::json (*save)(const Exploration&);
        void (*restore)(Exploration&, const nlohmann::json&);
        AnimationReply (*command)(Exploration&, const AnimationOrder&);
        AnimationOutcome (*outcome)(Exploration&, std::string_view, std::uint32_t);
        std::optional<glm::vec2> (*root)(Exploration&, std::string_view, float);
        void (*cutVoice)(const Audio&, int);
    };
    const AnimationOps* animationOps = nullptr;
    std::function<bool(std::string_view)> reserved;
    std::function<std::optional<NpcPuppet>(std::string_view)> puppets;
    std::set<std::string, std::less<>> unseen; // NPCs e peças que uma regra escondeu.
    std::vector<std::string> cited;            // Regras desligadas que esta partida usa.
    // Nasce com a cena, se ela tem NPC; sem nenhum, quando uma regra pergunta por um caminho.
    std::shared_ptr<Navigator> navigation;
    std::string halted;
    Machine::Halt haltAt;
    Footing footing;
};
} // namespace venn
