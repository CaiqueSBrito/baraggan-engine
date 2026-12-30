#pragma once
#include "../world/room_geometry.hpp"
#include "../platform/parallel.hpp"
#include <array>
#include <memory>
#include <optional>

namespace venn {
// Quanto a luz indireta mudou em relação à luz pré-calculada. Resolve o mesmo volume duas vezes, na
// cena do pré-cálculo e na cena atual, e entrega a razão entre as duas: onde nada mudou, a razão é
// um e a imagem pré-calculada fica como está.
class Bounce {
public:
    struct Lamp {
        glm::vec3 position;
        float power, radius;
        glm::vec4 color{1,1,1,7}; // RGB linear e alcance em metros.
        glm::vec4 cone{0,-1,0,-2};
        bool dome{};              // Cúpula opaca para os lados, aberta em cima e embaixo.
        bool operator==(const Lamp&) const = default;
    };
    struct Period {
        glm::vec3 sky, sun, toSun; // `toSun` é a direção com que a luz foi pré-calculada.
    };
    struct Scene {
        std::vector<Body> bodies;
        std::vector<NavSlab> slabs;
        std::vector<Body> leaves; // Corpos que se movem sem refazer o resto da casa.
        std::vector<Lamp> lamps;
        glm::vec3 daylight{1,0,0};
        // Para onde estão o sol e a lua agora, por período; vazio: como no pré-cálculo. A referência não usa.
        std::optional<std::array<glm::vec3,3>> toSun;
    };
    // Duas fontes (dia e lâmpadas), seis faces por fonte empilhadas em Z, RGBA16F. O alfa do dia é a
    // razão do céu visível.
    struct Field {
        std::vector<uint64_t> texels;
        glm::vec2 floor; // Luz mínima somada aos dois lados da razão, por fonte.
    };
    static constexpr uint32_t slices = 12;

    Bounce(glm::uvec3 grid, glm::vec3 origin, const std::array<Period,3>& periods, Scene reference);
    ~Bounce();
    Bounce(const Bounce&) = delete;
    Bounce& operator=(const Bounce&) = delete;

    // Só o último pedido ainda não iniciado é calculado.
    void request(Scene scene);
    std::optional<Field> take();
    // Espera o cálculo de tudo que já foi pedido.
    void wait();

private:
    struct Solver;
    std::unique_ptr<Solver> solver;
    std::mutex mutex;
    std::condition_variable changed;
    std::optional<Scene> pending;
    std::optional<Field> ready;
    bool busy{}, stopping{};
    std::jthread thread;
};
}
