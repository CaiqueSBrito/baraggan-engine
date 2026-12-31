#pragma once

#include "../case/occurrence_spec.hpp"
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace venn {

class Weather;

// O que dá para fazer com um contrato. O painel e o canal local usam a mesma lista.
enum class ContractAction { Accept, Travel, Mark, Start, Suspend, Conclude, Abandon };
inline constexpr const char* contractActionNames[]{"accept", "travel", "mark", "start", "suspend", "conclude", "abandon"};

struct ContractEntry {
    enum class Status { Unknown, Offered, Accepted, Running, Suspended, Concluded, Abandoned };
    std::string_view id, title, contractor, address, request;
    std::string payment;          // Valor com a moeda do contrato.
    Status status{};
    glm::vec3 site{};             // Chegada, em coordenadas de mundo.
    std::optional<glm::vec4> area;
    float distance{};             // Do jogador à chegada, em metros.
    bool here{};                  // O jogador está no local.
    bool finished{};              // Em curso e já com desfecho.
    bool marked{};                // Destino marcado no mapa.
};

const char* statusName(ContractEntry::Status status);
// Na ordem em que o painel as mostra.
std::vector<std::pair<ContractAction, const char*>> contractActions(const ContractEntry& entry);

struct ContractSheet {
    std::span<const ContractEntry> entries;
    std::span<const WorldRegion> regions;
    glm::vec3 player{};           // Mundo.
    glm::vec3 forward{};
    std::string_view notice;      // A última recusa.
    const Weather* weather = nullptr; // Leitura da previsão do mundo, se disponível.
};

struct ContractChoice {
    ContractAction action{};
    std::string id;
};

// Lista os contratos conhecidos, o mapa e as ações de `selected`. `open` vira falso quando o jogador fecha.
std::optional<ContractChoice> drawContracts(const ContractSheet& sheet, std::string& selected, bool& open);

} // namespace venn
