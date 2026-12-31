#pragma once
#include "../actors/actors.hpp"
#include "../audio/acoustics.hpp"
#include "city.hpp"
#include "room.hpp"
#include "passersby.hpp"
#include "traffic.hpp"
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace venn {
class Renderer;
struct View;

// Gente e carros do bairro: junta o trânsito e os pedestres ao relógio, à vista e ao jogador.
class Population {
public:
    struct Scene {
        float hour = 12, rain = 0;
        glm::vec3 eye{}, forward{0,0,1};
        std::optional<glm::vec3> player;
        std::span<const PlacedActor> others;
        unsigned shots = 0;
        std::optional<StreetVehicle> vehicle;
        const View* view{};
        const Acoustics* acoustics{};
    };
    Population(const Room& room, std::span<const CharacterInfo> cast); // Só com room.city; lança se não houver cidade.
    void advance(float dt, const Scene& scene); // Passos de 1/30 s com acumulador, no máximo 3 por quadro; dt 0 não anda.
    void settle(const Scene& scene, float seconds); // Corre a simulação antes de alguém ver (abertura, prévia).
    void shoot(glm::vec2 p); // Tiro no chão: os pedestres perto de `p` fogem.
    std::span<const PlacedActor> with(std::span<const PlacedActor> others); // Os da cena e os da rua, num vetor reaproveitado.
    void present(Renderer& renderer) const; // fleet() e headlight() deste quadro.
    std::span<const Body> solids() const; // Carros e pessoas, para o corpo do jogador.
    // Desloca os sólidos já prontos em `d`, no plano do piso.
    void translate(glm::vec3 d) {
        for (Body& body : solids_) body.center += glm::vec2(d.x, d.z);
    }
    struct Count { int people, cars; float idle; };
    Count count() const;
#ifdef VIGILIA_DEVELOPMENT
    nlohmann::json inspect() const;
#endif

private:
    void perceive(const Scene& scene, glm::vec3 base);
    void step(float dt, const Scene& scene, bool watched);

    std::shared_ptr<const City> city_; // Antes de traffic_ e passersby_: eles leem a cidade na construção.
    const Room* room_;
    Traffic traffic_;
    Passersby passersby_;
    float accumulator_ = 0, alpha_ = 0, hour_ = 12, rain_ = 0;
    uint64_t hornSeen_{};
    Acoustics::Field hornField_;
    std::optional<unsigned> shots_; // Último contador de tiros visto; o primeiro não conta como tiro.
    std::vector<Mover> movers_, extra_;
    std::vector<Body> cars_, solids_;
    std::vector<PlacedActor> crowd_;
    mutable std::vector<ModelPose> poses_;
};
} // namespace venn
