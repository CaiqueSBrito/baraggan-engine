#pragma once

#include "../ui/workspace.hpp"
#include <glm/vec3.hpp>
#include <imgui.h>
#include <nlohmann/json_fwd.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace venn {
class CreatureLab;

// Câmera em perspectiva que gira em torno de um alvo dentro de uma área da janela.
struct Orbit {
    struct Lens {
        glm::vec3 eye, right, up, back;
        ImVec2 middle;
        float focal, near;
        glm::vec3 local(glm::vec3 p) const; // Direita, cima e distância à frente.
        glm::vec3 ray(ImVec2 mouse) const;
        ImVec2 screen(glm::vec3 local) const {
            return {middle.x+local.x*focal/local.z,middle.y-local.y*focal/local.z};
        }
        // Trecho à frente da câmera; não desenha o que fica atrás dela.
        void line(ImDrawList& list, glm::vec3 from, glm::vec3 to, ImU32 color, float width) const;
        void face(ImDrawList& list, std::span<const glm::vec3> corners, ImU32 color) const;
    };
    glm::vec3 target{};
    float yaw = 0, pitch = 0, distance = 1;
    ImVec2 at{}, size{};

    Lens lens() const;
    void fit(glm::vec3 low, glm::vec3 high, ImVec2 margin);
    // Arrastar gira, os outros botões deslocam e a roda aproxima; `whole` é o tamanho da cena.
    void steer(bool over, bool held, float whole);
    bool operator==(const Orbit& o) const {
        return target == o.target && yaw == o.yaw && pitch == o.pitch && distance == o.distance && at.x == o.at.x &&
               at.y == o.at.y && size.x == o.size.x && size.y == o.size.y;
    }
};
// Modelo de uma criatura desenhado pela própria interface, sem a cena 3D. Os triângulos são ordenados
// por profundidade no processador e refeitos só quando a câmera, o quadro, a área ou o realce muda.
class CreatureView {
public:
    enum class Tone : std::uint8_t { Plain, Faded, Marked, Lethal };
    enum class Side { Front, Left, Top };
    // Triângulos seguidos da mesma malha e do mesmo osso; `above` vai do osso pai à raiz.
    struct Range {
        std::string mesh, bone;
        std::vector<std::string> above;
        std::uint32_t first, count;
    };
    struct Label {
        std::string text;
        ImU32 color;
        std::vector<int> ranges;
    };
    struct Volume { float height = 0, radius = 0; }; // Cilindro que o corpo ocupa ao andar; zero não desenha.
    struct Pointed { int hovered = -1; bool clicked = false, twice = false; };
    struct Vertex { glm::vec3 position, normal; ImU32 color; };
    static_assert(sizeof(Vertex) == 28);

    CreatureView() = default;
    CreatureView(const CreatureView&) = delete;
    CreatureView& operator=(const CreatureView&) = delete;
    ~CreatureView() { clear(); }

    // Abre a malha que `mesh` preparou. `keep` mantém a câmera, como ao trocar só o clipe.
    bool load(const nlohmann::json& reply, bool keep);
    void clear();
    bool ready() const { return data; }
    bool moving() const { return frames > 1; }
    const std::vector<Range>& ranges() const { return parts; }
    std::span<const Vertex> vertices() const { return {data,std::size_t(triangles)*3}; } // Do primeiro quadro.
    glm::vec3 extent() const { return high-low; }
    void frame() { framing = true; } // Enquadra o modelo inteiro.
    void look(Side side);
    // Ocupa a janela atual inteira. `tones` tem uma entrada por intervalo de `ranges`.
    Pointed draw(const Area& area, std::span<const Tone> tones, std::span<const Label> labels, Volume volume);

private:
    // Tudo que muda a imagem do modelo.
    struct Shot : Orbit {
        std::uint32_t frame = 0;
        bool operator==(const Shot&) const = default;
    };
    struct Box { ImVec2 low, high; };
    struct Stroke { ImVec2 from, to; Tone tone; };

    const Vertex* data{}; // Arquivo mapeado: `frames` blocos de `triangles`*3 vértices.
    std::size_t bytes = 0;
    std::uint32_t triangles = 0, frames = 0;
    float seconds = 0, time = 0;
    std::vector<Range> parts;
    glm::vec3 low{}, high{};
    Shot camera, cooked;
    bool framing = true, stale = true, framed = false; // `framed`: o autor ainda não mexeu na câmera.

    std::vector<Tone> shown;
    std::vector<ImDrawVert> soup;  // Triângulos prontos, do mais longe ao mais perto.
    std::vector<Box> boxes;        // Contorno na tela de cada intervalo.
    std::vector<Stroke> strokes;   // Contorno das partes realçadas.
    std::vector<std::pair<float,std::uint32_t>> order;
    std::vector<glm::vec3> projected;
    std::vector<float> mask, smooth;

    void cook();
    void outline(Tone tone);
    int pick(ImVec2 mouse) const;
    void floor(ImDrawList& list) const;
};

// Sala de teste com a criatura dentro. O desenho só lê a simulação.
class LabView {
public:
    enum class Look { Orbit, Top };
    struct Wear { CreatureView::Tone tone{}; float wound = 0; }; // `wound`: fração ferida, de 0 a 1.
    void look(Look side);
    void follow(bool on);                      // Acompanha a criatura de perto.
    bool following() const { return chasing; }
    // Ocupa a janela atual inteira. `worn` tem uma entrada por intervalo de `model`; vazia não desenha o
    // intervalo. Devolve para onde o autor arrasta o visitante.
    std::optional<glm::vec3> draw(const Area& area, const CreatureLab& lab, const CreatureView& model,
                                  std::span<const std::optional<Wear>> worn);

private:
    Orbit camera{.yaw = .5f,.pitch = .95f};
    bool framing = true, framed = false, chasing = false, grabbed = false;
    float grip = 0; // Altura em que o visitante foi pego.
    // Claridade do piso, refeita quando a luz ou a porta mudam.
    std::vector<ImU32> tiles;
    int lit = -1;
    // Reaproveitados a cada quadro.
    std::vector<glm::vec3> projected;
    std::vector<std::pair<float,std::uint32_t>> order;
    struct Paint { CreatureView::Tone tone; bool blood; };
    std::vector<Paint> painted; // De cada triângulo desenhado.

    void floor(ImDrawList& list, const Orbit::Lens& lens, const CreatureLab& lab);
    void body(ImDrawList& list, const Orbit::Lens& lens, const CreatureLab& lab, const CreatureView& model,
              std::span<const std::optional<Wear>> worn);
};
} // namespace venn
