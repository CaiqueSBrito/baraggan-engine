#pragma once

#include <glm/glm.hpp>
#include <imgui.h>
#include <functional>
#include <limits>
#include <span>
#include <string>
#include <string_view>

namespace venn {

// Instrumentos de mão de campo: microfone de contato, lanterna UV e câmera térmica.
// Módulo genérico: o chamador entrega o alvo mirado, as fontes sonoras e a tabela de
// temperaturas por tipo de superfície. Nada aqui conhece personagens, cômodos ou roteiro.

inline constexpr int microphoneItem = 3;
inline constexpr int ultravioletItem = 4;
inline constexpr int thermalItem = 5;

inline constexpr std::string_view startClip = "field_instrument"; // tocar ao ligar o instrumento
inline constexpr float startLevel = .36f;
inline constexpr std::string_view contactClip = "pipe_drip";       // loop do contato, volume = contactVolume
inline constexpr std::string_view revealNotice = "Vestígio revelado sob luz ultravioleta";

// Temperatura aparente de um tipo de superfície (°C), fornecida pelo chamador.
struct SurfaceHeat {
    std::string_view kind;
    float celsius;
};

// Ponto do mundo -> coordenada normalizada da janela (0..1, origem no canto superior esquerdo)
// e profundidade ao longo do olhar. Falso quando o ponto não tem projeção válida.
using Projector = std::function<bool(glm::vec3 world, glm::vec2& viewport, float& depth)>;
// Verdadeiro quando nada bloqueia a linha entre o olho e o ponto.
using Visible = std::function<bool(glm::vec3 eye, glm::vec3 point)>;

// Marca de telemetria de abertura do instrumento; o chamador traduz para o seu rastreador.
enum class OpeningMark : unsigned char { None, Microphone, Ultraviolet, Thermal };

struct InstrumentInput {
    int item = -1;                         // microphoneItem, ultravioletItem, thermalItem ou outro
    bool active = false;                   // instrumento em uso: equipado, mão livre, em campo, botão direito segurado
    bool hit = false;                      // há superfície sob a mira
    std::string_view surfaceKind;          // tipo do alvo mirado ("wall", "structure", "TV"...); vazio se nenhum
    glm::vec3 eye{}, point{}, normal{};    // olho, ponto atingido e normal da superfície
    float sourceDistance = -1.f;           // distância de point à fonte sonora (criatura); <0 se nenhuma
    bool sourceActive = false;             // há ameaça ativa que o contato pode ouvir
    bool insideStructure = false;          // ganho maior do contato dentro da estrutura
    // °C explícito da superfície. Use NaN para deixar a tabela decidir; para temperaturas que dependem
    // de estado (TV ligada, amplificador ligado, criatura, Daren vivo), o chamador calcula o valor.
    // Sem entrada na tabela, vale 20.4 - point.y * .12.
    float surfaceTemperature = std::numeric_limits<float>::quiet_NaN();
    std::span<const SurfaceHeat> heat;
    // Marcas do caso e locais com amostra sem evidência iluminada, exceto o alvo (o caller filtra).
    std::span<const glm::vec3> uvMarks;
    int pointedSite = -1;                  // alvo mirado; -1 nenhum
    bool pointedHasSample = false;         // alvo tem amostra: sob UV destaca o ponto atingido
    // Alvo tem evidência iluminada (illuminatedEvidence não vazio) e o caller já confirmou página de campo
    // e item UV no inventário. A revelação só ocorre se journal.RevealUnderUv(id) retornar true.
    bool pointedHasIlluminatedEvidence = false;
    // Telemetria de abertura ligada e jogador no local válido (sem cabine, sem P04 externo, sem sentar/sondar/foto).
    bool openingTelemetry = false;
};

struct InstrumentOutput {
    float contactVolume = 0.f;             // volume do loop contactClip
    bool startedSound = false;             // tocar startClip com startLevel
    int revealSite = -1;                   // candidato à revelação UV; -1 nenhum. Ver pointedHasIlluminatedEvidence.
    OpeningMark openingMark = OpeningMark::None;
    std::string strip;                     // texto da faixa de HUD; vazio sem faixa
};

class Instruments {
public:
    // Avança um quadro: volume do contato, início de uso, candidato UV, telemetria e texto da faixa.
    InstrumentOutput advance(const InstrumentInput& in);
    // HUD do instrumento em uso: mira, faixa de texto e marcas UV. Não desenha sem in.active.
    static void draw(ImDrawList& list, ImVec2 origin, ImVec2 size, const InstrumentInput& in,
                     const InstrumentOutput& out, const Projector& project, const Visible& visible);

private:
    bool on_ = false;                      // instrumento estava em uso no quadro anterior
};

} // namespace venn
