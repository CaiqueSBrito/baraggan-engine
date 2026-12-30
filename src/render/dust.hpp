#pragma once

#ifdef __cplusplus
#include <array>
#include <cstddef>
#include <cstdint>
#include <glm/glm.hpp>

namespace venn { struct View; }

namespace venn {
namespace dust {
// Faixas de SV_VulkanInstanceID no mesmo pass aditivo. O bloco ambiente fica
// intacto em 0..3071; as partículas da lanterna e as nuvens de fratura entram
// depois, sem alterar a matemática da sala.
inline constexpr uint32_t ambientInstances = 3072;
inline constexpr uint32_t portableInstances = 512; // Células 8³ de 1 m em volta da lanterna.
inline constexpr uint32_t maxBreaches = 8;
inline constexpr uint32_t particlesPerBreach = 30;
inline constexpr uint32_t breachInstances = maxBreaches * particlesPerBreach;
inline constexpr uint32_t portableFirst = ambientInstances;
inline constexpr uint32_t breachFirst = ambientInstances + portableInstances;
inline constexpr uint32_t instances = ambientInstances + portableInstances + breachInstances;
inline constexpr uint32_t breachFloats = maxBreaches * 2; // centro+início, eixo+semente/flags.
} // namespace dust

// Acompanha os pés e as fraturas recentes para o Frame; o deslocamento e os
// puffs são gerados nos shaders de poeira.
class DustEffects {
public:
    // Limpa eventos e impulso (reinício ou troca de cena).
    void reset();
    // Pés em metros, dt em segundos. dt <= 0 mantém a deriva sem decair.
    void advance(glm::vec3 feet, float dt, const View& view);
    // point: centro da espessura da parede no impacto; eject: normal para o
    // lado dianteiro. collapse gera a nuvem de 30 partículas; blind estreita o
    // espalhamento dianteiro para .048 e suprime a nuvem do verso.
    void breach(glm::vec3 point, glm::vec3 eject, bool mineral, bool collapse, double time,
                bool blind = false);
    // Preenche View::dustFeet, View::dustMotion e View::dustBreach para o tempo.
    void fill(View& view, double time) const;
    // A base da cena mudou: soma d à poeira; a revisão nova não reinicia deriva nem intensidade.
    void translate(glm::vec3 d, uint64_t revision) {
        previousFeet_ += d;
        feetField_ += glm::vec4(d, 0.f);
        for (std::size_t i = 0; i < eventCount_; ++i) events_[i].center += d;
        revision_ = revision;
    }

private:
    struct Event {
        glm::vec3 center{};
        glm::vec3 eject{};
        float start = -1e9f;
        uint32_t seed = 0;
        bool mineral = false, collapse = false, blind = false, back = false, used = false;
    };
    void prune(float now);
    void append(const Event& event);
    std::array<Event, dust::maxBreaches> events_{};
    std::size_t eventCount_ = 0;
    glm::vec3 previousFeet_{};
    glm::vec3 drift_{};
    glm::vec4 feetField_{};
    glm::vec4 motionField_{};
    bool tracked_ = false;
    uint64_t revision_{}, cut_{};
};
} // namespace venn
#else
// Mesmas constantes para o Slang (dust.hpp é incluído pelos shaders).
#define DUST_AMBIENT_INSTANCES 3072u
#define DUST_PORTABLE_INSTANCES 512u
#define DUST_BREACH_MAX 8u
#define DUST_BREACH_PARTICLES 30u
#define DUST_PORTABLE_FIRST 3072u
#define DUST_BREACH_FIRST 3584u
#define DUST_INSTANCES 3824u
#define DUST_BREACH_FLOATS 16u
#define DUST_PORTABLE_FLAG 2.0
#define DUST_MINERAL_FLAG 2.0
#define DUST_PORTABLE_CELL 1.0
#define DUST_PORTABLE_MIN_DEPTH .5
#define DUST_PORTABLE_MAX_DEPTH 3.6
#define DUST_FEET_REACH .49
#endif
