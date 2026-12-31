#pragma once

#include "../physics/ragdoll.hpp"
#include <glm/ext/quaternion_float.hpp>
#include <glm/vec3.hpp>
#include <nlohmann/json_fwd.hpp>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace venn {
struct Room;
struct BloodPool;
struct View;
class Actors;
struct PlacedActor;

// Um corpo que neste quadro não se sustenta.
struct Downed {
    std::string_view id, model;            // `id` como em Actors::figure. Só precisam durar a chamada.
    glm::vec3 feet{};                      // Onde o dono dele o põe.
    glm::quat orientation{1, 0, 0, 0};     // +Z à frente do corpo.
    glm::vec3 push{};                      // N·s, no peito; vale sem `hit`.
    std::optional<ragdoll::Impulse> hit;   // Só conta para quem começa a cair neste quadro.
    bool resting{};                        // Já estava caído: aparece assentado, sem mostrar o tombo.
    bool bedded{};                         // Deitado num móvel: assenta de costas na altura de `feet`, com os pés para a frente.
    // Uma parte arrancada: cai uma vez, do lugar em que foi vista em `body`, e fica onde parar.
    std::string_view piece{}, body{};
    std::span<const std::string_view> lost{}; // As partes que já não estão em `body`.
    std::shared_ptr<ragdoll::Placement> placement; // Queda já preparada para este apoio; adota-se uma vez.
};
// Os NPCs de `npcs` que caem agora: pose Caindo, sem andar. Onde o corpo está, e de onde ele cai.
std::vector<Downed> downedIn(std::span<const PlacedActor> npcs);

// Quem está caído na cena, e onde o corpo de cada um parou.
class Fallen {
public:
    // Separa, no `id` de uma peça arrancada, o corpo de onde ela saiu e a parte.
    static constexpr char pieceMark = '#';
    explicit Fallen(Actors& actors);
    void publish() noexcept;
    void rebase(const OriginFrame& next); // Migra a origem das quedas; chamado em advance.
#ifdef VIGILIA_DEVELOPMENT
    nlohmann::json fallingSample(const Room&, const View&, glm::vec3 feet) const;
#endif
    ~Fallen();                             // Solta Actors::setFalls.
    // Antes de Actors::animate. Quem entra na lista cai de onde foi visto por último; quem sai volta a ser animado.
    // Se o dono puser o corpo em outro lugar, ele cai de novo ali. `lay` recebe, a cada chamada, o ponto do piso sob o
    // quadril de cada corpo.
    void advance(std::span<const Downed>, const Room&, const View&, float dt,
                 const std::function<void(std::string_view id, glm::vec3 feet)>& lay = {});
    // Cai de novo no próximo advance, da figura de pé no ponto do piso, sem velocidade (botão "Ver a queda").
    void replay(std::string_view id);
    void clear();
    [[nodiscard]] std::optional<glm::vec3> hips(std::string_view id) const;
    // Em cima do quadril: onde a mão pousa.
    [[nodiscard]] std::optional<glm::vec3> top(std::string_view id) const;
    [[nodiscard]] bool settled(std::string_view id) const;
    // As poças sob as peças arrancadas, acrescentadas a `out`.
    void pools(const Room&, std::vector<BloodPool>& out) const;
    [[nodiscard]] bool empty() const;
    [[nodiscard]] nlohmann::json save(const OriginFrame& origin) const;                        // O de Falls::save.
    void load(const nlohmann::json&, const Room&, const View&);       // std::invalid_argument, e nada muda.
    void check(const nlohmann::json&, const Room&, const View&) const; // A mesma conferência, sem mudar nada.

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
