#pragma once

#include "../blueprint/domain.hpp"
#include "../blueprint/nodes/node.hpp"
#include "../world/origin_frame.hpp"
#include "../world/room_bindings.hpp"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
class Exploration;
struct Room;
struct HeightGrid;

// Gente, criatura ou coisa que outro sistema põe na cena, onde está agora.
struct Being {
    std::string_view id, name;       // De uma pessoa, o ID do NPC na planta; do resto, o que quem fornece deu.
    Target::Kind kind{};             // Npc, Creature ou Placed.
    std::uint32_t index{}, serial{}; // O lugar na lista de quem fornece. De pessoa, não contam.
    glm::vec3 feet{};
    float yaw{}, height{}, radius{}; // `yaw` em radianos; 0 aponta para +Z.
    bool visible = true;
    std::string_view group = {}; // Mais um grupo a que pertence, como "item:camera".
    bool alive = true;
    std::string_view note = {}; // O que se descobre ali.
    float reach = 0;            // Só é visto até aqui, em metros; 0: de qualquer lugar.
    std::optional<glm::vec3> grip = std::nullopt; // Onde a mão o pega por cima; sem ele, o que se vê do olho.
    bool trappable = true;      // Falso: a armadilha não o pega agora, como a uma aparição.
    int body = -1;              // O corpo da casa que ele é: a mira e o golpe ali pegam nele.
    bool shaped = false;        // O golpe pergunta à fonte onde pega nele; preenchido por SceneTargets.
};

// A cena como os blueprints a escolhem: as entidades da planta, o jogador e quem outros sistemas põem nela.
// O que uma regra esconde ou move vai para o save, em `alvos`, e dura até `close`, que devolve a casa como estava.
class SceneTargets final : public Targets, public Domain {
public:
    // Desenha a peça `id` da Biblioteca neste lugar: `yaw` em graus, e escala zero some com ela.
    using Draw = std::function<void(std::string_view id, glm::vec3 at, float yaw, float scale)>;

    // `room` é a casa de `player`. Os três precisam durar até `close`.
    // Os pontos da planta junto do veículo andam com ele; vazio: nenhum anda.
    void carry(std::function<glm::vec3(glm::vec3)> moved) { carry_ = std::move(moved); }
    // `draw` é opcional e serve à apresentação; o estado da simulação não depende dele.
    void open(Exploration& player, Room& room, View& view, Draw draw = {});
    // Desenha o movimento contínuo, sem apagar o histórico da imagem. Vale até `close`; vazio: usa o de `open`.
    void glide(Draw draw) { glide_ = std::move(draw); }
    // Antes de trocar o jogador ou a casa. Sem partida aberta, não faz nada.
    void close();
    // Avisa o novo quadro: a mira e a lista de `add` se refazem no próximo uso. Depois do que pode refazer a casa e antes
    // de qualquer leitura do jogador.
    void frame(View& view);
    void requestTeleport(NodeCall&, const Target&, std::string_view node);
    // Falso enquanto o worker ainda busca o apoio; a simulação e a resposta ao comando aguardam.
    bool finishTeleport();
    bool teleportPending() const { return pending_.has_value(); }
    const HeightGrid* heightGrid() const;
    // Onde um golpe pega quem a fonte põe na cena. `part`: a parte da espécie; -1, o corpo.
    struct Touch { Target who; float metres{}; int part = -1; };
    using Strike = std::function<std::optional<Touch>(glm::vec3 from, glm::vec3 way, float reach)>;
    // Quem mais está na cena, por quadro e só se um blueprint consulta. Vale até `close`.
    // Sem `strike`, o golpe usa o volume de cada um, como a mira.
    void add(std::function<void(std::vector<Being>&)> source, Strike strike = {});
    // O que uma fonte de `add` põe na cena mudou no meio do quadro.
    void changed();
    // Leva a peça da Biblioteca a este ponto exato, sem procurar o piso.
    void put(const Thing& owner, glm::vec3 feet);
    // Desloca as peças movidas por regras em `d`, acompanhando a casa; o destino de teleporte global não muda.
    void translate(glm::vec3 d);
    // O primeiro contato deste raio com a casa, as coisas e, com `others`, a gente e o que outros sistemas põem na cena.
    // `way` tem comprimento um.
    Aim cast(glm::vec3 from, glm::vec3 way, float reach, bool others = true) const;
    // O caminho de um projétil: para na casa ou num corpo e atravessa as peças sem colisão, que entrega a `through`.
    struct Shot {
        Aim met;
        float solid{};       // A distância até a casa, mesmo com alguém na frente.
        int part = -1;
        bool structure = false; // Parou na casa, e não numa coisa ou em alguém.
    };
    Shot shoot(glm::vec3 from, glm::vec3 way, float reach, const std::function<void(const Target&, const Aim&)>& through) const;
    const Being* being(const Target&) const; // Nulo: não é um dos de `add`. Vale até a cena mudar.
    // Para onde se olha ao procurar por ele; nulo: já não existe.
    std::optional<glm::vec3> middle(const Target&) const;
    std::optional<glm::vec3> grip(const Target&) const override;

    std::optional<Target> named(std::string_view entity) const override;
    std::string saved(const Target&) const override;
    std::optional<glm::vec3> at(const Target&) const override;
    std::string_view name(const Target&) const override;
    About about(const Target&) const override;
    bool in(const Target&, std::string_view group) const override;
    void each(std::string_view group, const std::function<void(const Target&)>& visit) const override;
    bool sees(const Target& from, const Target& to, float reach, float degrees) const override;
    bool reaches(const Target& from, const Target& to) const override;
    Target player() const override;
    const Aim& aim() const override;
    const Aim& surface() const override;
    std::string_view show(const Target&, bool visible) override;
    std::string_view pulse(const Target&, float amplitude, float seconds) override;
    std::string_view move(const Target&, const Target& to) override;

    std::string_view key() const override { return "alvos"; }
    void advance(float dt) override;
    void save(nlohmann::json& out) const override;
    void check(const nlohmann::json& in) const override;
    void load(const nlohmann::json& in) override;

private:
    std::function<glm::vec3(glm::vec3)> carry_;
    // Peça da Biblioteca que uma regra já moveu ou escondeu. Escondida ou não, quem sabe é Exploration::hidden.
    struct Transfer { Ticket ticket; GlobalPoint destination; std::string_view node; };
    std::optional<Transfer> pending_;
    struct Piece {
        glm::vec3 at{};                // Onde está agora; na planta, Thing::at.
        Body box;                      // Na planta: o volume de uso e, se ela tem um, o colisor.
        std::optional<glm::vec3> grip; // Na planta.
    };
    // O que o olhar encontra, montado na primeira mira.
    struct Index {
        std::vector<int> owners; // Por corpo de Room, a linha em Room::things; -1: de ninguém.
        std::vector<int> boxes;  // Linhas com volume próprio em vez de colisor.
        std::vector<int> npcs;   // Linhas dos NPCs com modelo ou gatilho; os outros não aparecem.
    };
    struct Person { glm::vec3 feet; float yaw, height; };
    struct Pulse { float amplitude{}, seconds{}, phase{}; };
    Target ownerOf(const RayHit&) const; // A coisa do corpo em que o raio parou; vazio: parede, piso ou nada.
    // `shaped` falso: deixa de fora quem responde a golpes por conta própria.
    void meetOthers(glm::vec3 from, glm::vec3 way, float reach, bool shaped, RayHit& hit, Target& found) const;

    const Thing* thing(const Target&) const; // Nulo: não é da planta.
    const std::vector<Being>& beings() const;
    std::optional<Person> person(const Target&) const; // Nulo: não é gente nem criatura.
    bool visible(const Target&) const;
    const Index& index() const;
    Body box(const Thing& owner) const; // Volume próprio, onde a peça está agora.
    static Body shifted(const Thing& owner, const Piece& piece);
    Piece& touch(const Thing& owner);
    void apply(const Thing& owner, const Piece& piece);
    void forget();

    Exploration* player_ = nullptr;
    Room* room_ = nullptr;
    View* view_ = nullptr;
    Draw draw_, glide_;
    std::uint32_t revision_{}; // A de `room_` ao abrir ou no último quadro.
    std::map<std::string, Piece, std::less<>> pieces_; // Fica aqui mesmo de volta à planta.
    std::map<std::string, Pulse, std::less<>> pulses_;
    std::set<std::string, std::less<>> led_;           // NPCs fora dos blueprints que uma regra moveu.
    struct Source { std::function<void(std::vector<Being>&)> beings; Strike strike; };
    std::vector<Source> sources_;
    mutable std::optional<std::vector<Being>> beings_;
    mutable std::optional<Index> index_;
    mutable std::optional<Aim> aim_, surface_;
};

} // namespace venn
