#pragma once

// O que um contexto (o mundo livre ou um caso) passa ao outro, só em JSON. "Cena" é o documento de uma partida:
// `exploracao`, `camera`, `blueprints`, `mundo` e `quedas`.

#include <nlohmann/json.hpp>

#include <array>
#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace venn::journey {
using Json = nlohmann::json;

// Variáveis de partida das regras que o caso guarda para si; as demais são do mundo.
inline constexpr const char* watchHour = "hora_da_vigilia"; // Do pronto `vigilia`, como as duas seguintes.
inline constexpr const char* watchPace = "velocidade_da_vigilia";
inline constexpr const char* watchOn = "vigiando";
inline constexpr const char* leaving = "evacuando";      // Do pronto `evacuacao`.
inline constexpr const char* visitStage = "recepcao";    // Do pronto `bater-e-ser-recebido`.
inline constexpr const char* routeOn = "rota_pendente";  // Do pronto `rota-guiada`.
inline constexpr const char* routeStep = "passo_rota";
inline constexpr std::array caseVariables{watchHour, watchPace, watchOn, leaving, visitStage, routeOn, routeStep};

struct Context {
    std::string_view id; // Vazio: mundo livre.
    // Corpos e NPCs que o caso encena: ficam com ele e não passam pelo mundo.
    std::function<bool(std::string_view)> body, npc;
    std::span<const std::string> traces{}; // Vestígios do manifesto: o que se descobriu fora do caso vale neles.
    bool firstCase = false;
    // A cena pode omitir um NPC conhecido pelo pacote sem apagar a memória dele.
    std::function<bool(std::string_view)> npcResident;
    std::function<bool(std::string_view, std::string_view)> npcRecognizesVoice;
};

// Passa para `world` e `knowledge` o que a cena tem de comum.
void harvest(Json& world, Json& knowledge, const Json& scene, const Context& context);
// Põe na cena o que é comum. `sameLayout` falso: o lugar mudou de portas, móveis ou luzes, e o que se guarda por
// índice fica como a cena o tem.
void overlay(Json& scene, const Json& world, const Json& knowledge, const Context& context, bool sameLayout);
// Para trás, carga sem metadados continua local; com cápsula, guarda origem e autor e só aceita uma cápsula embarcada com esse par.
void captureCargo(Json& vehicle, const Json& scene, std::string_view context);
void restoreCargo(Json& vehicle, const Json& scene);
// Os rombos têm duas formas: `mundo.casa.golpes` na cena e `caso.impactos` no documento do caso.
void golpesFromImpacts(const Json& document, Json& scene);
void impactsFromGolpes(Json& document);
} // namespace venn::journey
