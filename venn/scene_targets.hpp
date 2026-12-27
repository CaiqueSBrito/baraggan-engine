#pragma once

#include "domain.hpp"
#include "exploration.hpp"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace venn {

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
};

// A cena como os blueprints a escolhem: as entidades da planta, o jogador e quem outros sistemas põem nela.
// O que uma regra esconde ou move vai para o save, em `alvos`, e dura até `close`, que devolve a casa como estava.
class SceneTargets final : public Targets, public Domain {
public:
    // Desenha a peça `id` da Biblioteca neste lugar: `yaw` em graus, e escala zero some com ela.
    using Draw = std::function<void(std::string_view id, glm::vec3 at, float yaw, float scale)>;

    // `room` é a casa de `player`. Os três precisam durar até `close`.
    void open(Exploration& player, Room& room, View& view, Draw draw);
    // Antes de trocar o jogador ou a casa. Sem partida aberta, não faz nada.
    void close();
    // Avisa o novo quadro: a mira e a lista de `add` se refazem no próximo uso. Depois do que pode refazer a casa e antes
    // de qualquer leitura do jogador.
    void frame(View& view);
    // Quem mais está na cena, por quadro e só se um blueprint consulta. Vale até `close`.
    void add(std::function<void(std::vector<Being>&)> source);
    // O que uma fonte de `add` põe na cena mudou no meio do quadro.
    void changed();
    // O primeiro contato deste raio com a casa, a gente e as coisas; `way` tem comprimento um.
    Aim cast(glm::vec3 from, glm::vec3 way, float reach) const;
    // Para onde se olha ao procurar por ele; nulo: já não existe.
    std::optional<glm::vec3> middle(const Target&) const;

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
    std::string_view show(const Target&, bool visible) override;
    std::string_view move(const Target&, const Target& to) override;

    std::string_view key() const override { return "alvos"; }
    void save(nlohmann::json& out) const override;
    void check(const nlohmann::json& in) const override;
    void load(const nlohmann::json& in) override;

private:
    // Peça da Biblioteca que uma regra já moveu ou escondeu. Escondida ou não, quem sabe é Exploration::hidden.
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

    const Thing* thing(const Target&) const; // Nulo: não é da planta.
    const std::vector<Being>& beings() const;
    const Being* being(const Target&) const; // Nulo: não é um dos de `add`.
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
    Draw draw_;
    std::uint32_t revision_{}; // A de `room_` ao abrir ou no último quadro.
    std::map<std::string, Piece, std::less<>> pieces_; // Fica aqui mesmo de volta à planta.
    std::set<std::string, std::less<>> led_;           // NPCs fora dos blueprints que uma regra moveu.
    std::vector<std::function<void(std::vector<Being>&)>> sources_;
    mutable std::optional<std::vector<Being>> beings_;
    mutable std::optional<Index> index_;
    mutable std::optional<Aim> aim_;
};

} // namespace venn
