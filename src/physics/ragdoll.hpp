#pragma once

#include "../animation/motion.hpp"
#include "../world/origin_frame.hpp"
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
struct Room;
struct View;
}

// Queda física curta de um corpo com ossos: começa na pose exibida, assenta em cerca de três segundos e congela. Daí em
// diante só resta a pose. Não conhece elenco nem casa: quem chama traz o rig, a pose e o lugar.
namespace venn::ragdoll {
struct Pose { glm::vec3 origin{}; glm::quat rotation{1, 0, 0, 0}; };

// O que a física precisa de um modelo. Em repouso, no espaço da malha: +Y para cima, +Z à frente.
struct Rig {
    std::string model;
    std::vector<int32_t> parents;              // -1 na raiz.
    std::vector<uint32_t> order;               // Os pais antes dos filhos.
    std::vector<Pose> rest;
    std::vector<std::vector<glm::vec3>> flesh; // Por junta, os pontos extremos da malha que ela mais move.
    std::array<uint32_t, motion::Joints> roles; // Junta de cada papel do corpo de gente; motion::None sem ela.
};
// Um corpo como aparece agora.
struct Figure {
    const Rig* rig{};
    std::vector<Pose> world;   // De cada junta, no mundo.
    std::vector<uint8_t> lost; // 1 na junta que não está mais no corpo.
    glm::vec3 velocity{};      // Do corpo inteiro, no mundo, em m/s; vazia quando parado.
};
struct Impulse {
    glm::vec3 point{}, direction{};
    float force{}; // N·s.
};

struct Placement; // Uma queda pronta e ainda fora da cena.
struct PlacementFit {
    bool clear{};
    std::shared_ptr<Placement> fall; // Vazio quando a própria figura não se articula.
};
// Põe o quadril no XZ de `feet`. Usa o rumo atual quando couber; caso contrário procura o mais próximo sem sobreposição.
// Sem articulação suficiente, testa a figura no seu lugar e rumo originais, sem preparar uma queda.
[[nodiscard]] PlacementFit fitPlacement(std::string_view id, const Figure&, glm::vec3 feet, const Room&, const View&);
// Corpo sem modelo: testa a caixa física nominal apoiada em `feet`, nos mesmos sólidos da queda.
[[nodiscard]] bool clearBodyBox(glm::vec3 feet, glm::vec3 half, glm::quat turn, const Room&, const View&);

class Falls {
public:
    Falls();
    ~Falls();

    // Falso, sem mudar nada, se o corpo já caiu ou se faltam juntas para cair: ele fica na pose pronta.
    // `view` dá onde estão agora as portas e os móveis que se movem.
    bool start(std::string_view id, const Figure&, glm::vec3 velocity, const Room&, const View&,
               const std::optional<Impulse>& = {});
    // Adota a mesma queda que passou pelo teste geométrico, uma vez, sem recriar seus contatos.
    bool adopt(Placement&, const OriginFrame&);
    void rebase(const OriginFrame& next);
    void advance(float dt);
    // Simula o que resta da queda até assentar, de uma vez. Sem efeito em corpo já assentado ou sem queda.
    void finish(std::string_view id);
    void release(std::string_view id); // O corpo volta a ser de quem o anima.
    void clear();

    [[nodiscard]] bool has(std::string_view id) const;
    [[nodiscard]] bool settled(std::string_view id) const; // Assentado, não muda mais nem custa.
    [[nodiscard]] std::optional<glm::vec3> hips(std::string_view id) const;
    // Em cima do quadril: onde a mão pousa.
    [[nodiscard]] std::optional<glm::vec3> top(std::string_view id) const;
    // O sangue que escorre do corte de uma peça: cresce em degraus até ela assentar.
    struct Pool { glm::vec3 at; float radius; };
    [[nodiscard]] std::optional<Pool> pool(std::string_view id) const;
    [[nodiscard]] std::span<const Pose> pose(std::string_view id) const; // De cada junta, no mundo; vazio sem queda.

    [[nodiscard]] nlohmann::json save(const OriginFrame& origin = {}) const;
    // Repõe o que save() guardou, sem simular de novo; a queda interrompida segue de onde estava. Dado inválido lança
    // std::invalid_argument, com o motivo em português, e nada muda.
    void load(const nlohmann::json&, const std::function<const Rig*(std::string_view model)>& rigs, const Room&, const View&);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
