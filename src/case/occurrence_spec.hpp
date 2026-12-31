#pragma once

#include "../actors/habitat.hpp"
#include "../world/region.hpp"
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace venn {

struct OccurrenceDeposit {
    glm::vec3 position{};
    float reach{};
    int shells{};
    int medical{};
    int cameras{};
    int sensors{};
    int traps{};
    std::string notice;
};

struct OccurrenceTrace {
    std::string id;
    std::string title;
    std::string note;
    glm::vec3 position{};
    float reach{};
    std::string group; // Vazio quando independente.
    std::optional<double> washMinutes; // Ausente quando não lavável.
};

struct OccurrenceParking { glm::vec3 position{}; float degrees{}; }; // Global; o giro é de +X para +Z.

struct OccurrenceSpec {
    std::string id;
    std::string label;
    std::string title;
    std::string contractor;
    std::string client;
    std::string address;
    std::string request;
    std::string cast;
    std::string player; // Id de quem joga, em `players` do lugar ou o id do personagem de sempre; vazio: o escolhido da cena.
    std::vector<std::string> rules; // Regras da cena que esta ocorrência cita, `<casa>/regra/<chave>`; vazia se nenhuma.
    std::string notice;
    int payment{};
    std::string currency; // Escrita depois do valor; vazia: só o número.
    int damageDiscount{};
    int clock{};
    int medical{};
    glm::vec3 eye{};
    glm::vec3 forward{};
    glm::vec3 step{};
    bool cab{};
    std::optional<OccurrenceParking> parking;
    std::optional<OccurrenceDeposit> deposit;
    std::optional<glm::vec3> breaker;
    std::vector<glm::vec3> watch;
    std::vector<OccurrenceTrace> traces;
    std::vector<Habitat::Member> creatures;
    std::shared_ptr<const Species> castSpecies; // Ficha da criatura do elenco; nula sem elenco.
    std::string house;               // `local.casa`; vazio: planta solta ou bairro inteiro.
    std::vector<std::string> houses; // `local.casas`: outras casas do caso.
    std::optional<glm::vec4> area;   // `local.area`: x0, z0, x1, z1 do mundo.

    static OccurrenceSpec load(const std::filesystem::path& path);
    bool hasCast() const { return !cast.empty(); }
    // NPC da planta que a ocorrência já encarna com o próprio elenco.
    bool embodies(std::string_view npc) const;
    std::string upperId() const;
    std::string money(int amount) const { return std::to_string(amount) + (currency.empty() ? "" : " " + currency); }
    int payout(bool damaged) const { return payment * (damaged ? 100 - damageDiscount : 100) / 100; }
    // O ponto do mundo está na área do caso ou, sem área, a até `reach` metros da chegada.
    bool covers(glm::vec3 at, float reach) const;
};

// `campanha.json`, ao lado do pacote único de um mundo: as ocorrências que acontecem nele.
struct CampaignSpec {
    std::filesystem::path file;
    std::vector<OccurrenceSpec> occurrences;
    std::vector<WorldRegion> regions; // Opcional no arquivo; o mapa as desenha.

    static CampaignSpec load(const std::filesystem::path& path);
    // Nulo sem o arquivo ao lado do pacote; um arquivo errado é erro.
    static std::shared_ptr<CampaignSpec> beside(const std::filesystem::path& package);
    const OccurrenceSpec* find(std::string_view id) const;
};

} // namespace venn
