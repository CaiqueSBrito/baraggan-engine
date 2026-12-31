#pragma once

#include "../actors/actors.hpp"
#include "../gameplay/exploration.hpp"
#include "../gameplay/vehicle_profile.hpp"
#include "hands.hpp"
#include "../render/renderer.hpp"
#include <optional>

namespace venn {
// O que o jogo sabe e o corpo não: preenchido por quadro; o padrão serve à exploração livre.
struct Stance {
    bool firstPerson = false; // a cena pede o olho: conversa, foto, cabine
    bool hidden = false;      // o personagem não está no lugar
    bool aiming = false;      // arma firme no ombro
    glm::vec2 aimDrift{};
    float hurt = 0;           // de 0 a 1; ferido, manca
    bool placing = false;     // instala algo na superfície à frente
    bool pointing = false;    // a ferramenta na mão age onde o olhar pousa
    bool carrying = false;
    bool armed = true;                 // mãos livres para a arma
    std::optional<Grip> work;          // ferramenta na mão: age no ponto dado
    bool tending = false;              // as mãos cuidam de algo à frente do corpo
    WeaponGesture weapon;
    unsigned shots = 0;          // contador de disparos para a vibração do controle
    float figure = 36.f;         // distância do personagem mais próximo no centro do olhar
    std::string_view speaker;    // com quem conversa, pelo id que Actors conhece; vazio fora de conversa
    MarkList marks;              // ferimentos à mostra
    std::string_view tool;       // Aparelho na mão, pelo id de gear.inc
    // Dentro do veículo que anda; a pose dele vem de View::vehicle.
    struct Riding {
        const VehicleProfile* profile = nullptr;
        float amount = 1;       // 0 em pé na saída, 1 sentado; quem conduz anima a transição no tempo.
        bool passenger = false;
        float shift = 0;        // Gesto de troca de marcha, de 0 a 1.
        float rest = 0;         // Solta o volante e apoia as mãos nas coxas.
    };
    std::optional<Riding> riding;
};

// Corpo do jogador e câmera sobre o ombro. View continua sendo o olho do personagem, de onde saem
// alcance, tiro e áudio; aqui nasce só a vista desenhada.
class Avatar {
public:
    // fov é o campo vertical do pacote, em graus. dt zero congela o corpo sem perder a pose.
    void advance(const Exploration&, const View& eye, const Stance&, const Movement&, const Actors&,
                 float fov, float dt);
    const BanePose& pose() const { return bane; }
    glm::vec3 camera() const { return position; }
    const View& frame(const View& eye); // cópia da vista com a câmera do último advance
    // Onde o olhar do personagem pousa na tela, de 0 a 1 em cada eixo.
    glm::vec2 reticle(const View& eye, float aspect) const;
    void translate(glm::vec3 d) {
        position += d;
        target += d;
        bane.feet += d;
        if (bane.ride) {
            bane.ride->seat += d;
            for (auto& foot : bane.ride->feet) foot += d;
        }
        for (auto& hand : bane.hands) hand.point += d;
        if (bane.sights) bane.sights->eye += d;
        view.eye += d;
        if (placed) {
            torch.from += d;
            torch.to += d;
        }
        hands.translate(d);
    }

private:
    void gesture(const Stance&, const Actors&, float dt);
    void board(const Stance::Riding&, const View& eye, bool hidden);
    void sight(const Exploration&, glm::vec3 forward, const Stance&, const Movement&, bool flashlight, float dt);

    BanePose bane;
    Hands hands;
    MarkList marks; // O que `bane.marks` mostra.
    View shown;
    View::Torch torch{};
    glm::vec3 position{}, target{};
    glm::vec2 arm{};        // direita e frente do olho, em metros
    glm::vec2 sway{};       // tronco fora do prumo: direita e frente, seguindo o desequilíbrio do passo
    float magnification = 1; // fator sobre View.zoom
    float opening = 0;      // quanto a folhagem entre a câmera e o corpo se dissolve
    glm::vec2 reach{1};     // fração livre de parede em cada trecho do braço
    float raise = 0;        // quanto a câmera subiu por falta de espaço ao lado, em metros
    float clearTime = 0;    // segundos com o ombro direito livre de novo
    bool mirrored = false;  // câmera sobre o ombro esquerdo
    float verticalFov = 1;  // radianos, já ampliado
    bool placed = false;
    // Aparelho na mão e lanterna: o id e o peso erguido, de 0 a 1 (.28 s para subir e descer).
    struct HeldItem { std::string_view id; float lift = 0; };
    HeldItem tool, flash;
    float spent = 0;  // 1 ao correr; cai em 6 s.
    float breath = 0; // Fase da respiração, em radianos.
    float stride = 0; // Fase do passo, em radianos.
    // Modelo de vista: a mira e a guarda no tempo, o passo andado e o atraso do giro.
    Sights view;
    std::string shownHeld, shownLight; // Donos dos ids que `view` mostra.
    float walked = 0, heading = 0, tilt = 0, pace = 0; // pace: força do balanço do passo, suavizada.
    glm::vec2 lag{};
};
}
