#pragma once

#include "../gameplay/exploration.hpp"
#include "gesture.hpp"
#include <array>
#include <cstdint>
#include <optional>

namespace venn {
// Quais mãos podem pegar algo neste quadro: a esquerda sai da carga e da arma; a direita também
// depende de a arma estar guardada. `still` diz se o corpo está parado sobre os pés.
struct Able {
    bool left{}, right{}, still{};
    bool rooted{}; // corpo preso à câmera: as mãos estendem, mas o corpo não anda
};

// Mãos do corpo jogável: o alvo de cada uma sai dos pés, do olho e da guinada do personagem, nunca da
// câmera. Um ato por mão; um ato solto desliza de volta ao corpo enquanto a mão perde peso.
class Hands {
public:
    void advance(const Exploration& player, glm::vec3 eye, glm::vec3 forward, const Able& able,
                 std::optional<Grip> work, bool tending, float dt);
    const HandTargets& targets() const { return targets_; }
    // Desloca alvos, pés e pontos de pega junto com o referencial do mundo; âncoras locais ficam.
    void translate(glm::vec3 d) {
        feet_ += d;
        for (auto& target : targets_) target.point += d;
        for (auto& act : acts_) {
            act.start.point += d;
            act.frozen.point += d;
            act.grip.point += d;
        }
    }
    // Quanto o corpo deve andar neste quadro para que as mãos alcancem o que pegaram.
    glm::vec3 step() const { return stride_; }
    // As duas mãos ocupadas: a arma sai de cena.
    bool both() const;

private:
    enum class Doing : uint8_t { Idle, Grasp, Press, Take, Drag, Work, Brace, Tend };
    struct Timing { float enter, hold, leave; };
    struct Act {
        Doing doing = Doing::Idle;
        bool leaving = false;
        float age = 0, leave = 0;
        float span = .30f; // entrada e saída de Work, em segundos: o tempo de andar até o ponto
        float crouch = 0;  // Take no chão: de 0 a 1, quanto o ato precisa de joelhos; alonga a pega e a ida ao peito
        HandTarget start{}, frozen{};
        glm::vec3 anchor{};
        Grip grip{};
        int door = -1;
    };

    static Timing timing(const Act& a);
    void start(int h, Doing doing, const Grip& grip, int door = -1);
    void leave(int h, float dt);
    void startUse(const Exploration& player, const Exploration::Use& use, const Able& able);
    bool bracePoint(int h, const Exploration& player, Grip& out) const;
    // Quanto falta, na horizontal, para a mão `h` alcançar `point`.
    float lack(int h, glm::vec3 point) const;
    // Se a mão `h` alcança `point` com um passo de até `step` metros; `slop` é a folga em metros.
    bool inReach(int h, glm::vec3 point, const Exploration& player, float slop, float step) const;
    // Quanto o corpo pode andar em `step` sem os pés ficarem perto demais do ponto de trabalho.
    float workRoom(glm::vec3 point, glm::vec3 step) const;
    void pickFace(const Exploration& player);
    HandTarget goal(int h, const Exploration& player) const;
    HandTarget dragTarget(int h, const Exploration& player) const;
    HandTarget rest(int h) const;
    glm::vec3 shoulder(int h) const;
    glm::vec3 side(int h) const;
    glm::vec3 local(glm::vec3 p) const;
    glm::vec3 world(glm::vec3 a) const;

    HandTargets targets_{};
    std::array<Act, 2> acts_{};
    glm::vec3 feet_{}, front_{0,0,1}, left_{1,0,0}, stride_{};
    float clock_ = 0, calm_ = 0, rest_ = 0, slack_ = 0, fade_ = 0;
    bool glide_ = false; // o passo anda devagar até o desejado enquanto há mão em Work
    bool rooted_ = false; // corpo preso à câmera neste quadro: o Grasp não encurta o alvo
    float shoulderY_ = 0; // altura do ombro neste quadro: olho menos pés, desce ao agachar
    std::optional<unsigned> seen_;
    int dragging_ = -1;
    bool alongAxis_ = true; // a face do móvel arrastado é a das pontas (eixo) ou a dos lados
    float face_ = 1;        // lado da face escolhida: 1 ou -1
};
} // namespace venn
