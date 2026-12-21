#pragma once

#include <cstdint>

namespace venn {

// Trovão sorteado de um clarão da tempestade.
struct StormThunder {
    bool due = false;      // um clarão começou na janela consultada
    double at = 0.;        // instante absoluto do trovão (s)
    float delay = 0.f;     // atraso sorteado desde o início do clarão (s)
    float volume = 0.f;    // 0..1, já escalado pela chuva
};

// Leitura de um instante da tempestade.
struct StormFrame {
    float lightning = 0.f; // clarão 0..1 na escala de brilho nativa
    StormThunder thunder{};
};

// Relâmpagos e trovões da tempestade, determinísticos por (tempo, chuva, semente).
// Os valores seguem VennStorm.cs e OccurrenceOpeningVennAuthoring.cs:148.
class Weather {
public:
    static constexpr std::uint32_t defaultSeed = 0x51a7e2d3u;

    explicit Weather(std::uint32_t seed = defaultSeed);

    // R restaura o clima: zera a linha do tempo e volta à semente informada.
    void reset(std::uint32_t seed = defaultSeed);
    std::uint32_t seed() const { return seed_; }

    // Avalia o clarão em `to` e devolve o trovão do clarão iniciado em (from, to].
    // `rain` em 0..1; `from`/`to` em segundos absolutos desde o início do clima.
    StormFrame evaluate(double from, double to, float rain);

private:
    struct Strike {
        double start = 0.;
        float rise = 0.f, hold = 0.f, fall = 0.f, peak = 0.f;
        float thunderDelay = 0.f, thunderVolume = 0.f;
    };

    float roll();
    void rebuild(float rain);
    Strike generate(double start, double& nextStart);

    std::uint32_t seed_ = defaultSeed;
    std::uint32_t rng_ = defaultSeed;
    float rain_ = 0.f;
    double scheduled_ = 0.;   // início do próximo clarão ainda não gerado
    double evaluated_ = -1.;  // maior instante já gerado neste cache
    Strike current_{};
    bool hasStrike_ = false;
    bool cached_ = false;
};

} // namespace venn
