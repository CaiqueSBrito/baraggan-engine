#pragma once

#include "habitat.hpp"
#include <glm/vec3.hpp>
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
};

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
    int damageDiscount{};
    int clock{};
    int medical{};
    glm::vec3 eye{};
    glm::vec3 forward{};
    glm::vec3 step{};
    bool cab{};
    std::optional<OccurrenceDeposit> deposit;
    std::optional<glm::vec3> breaker;
    std::vector<glm::vec3> watch;
    std::vector<OccurrenceTrace> traces;
    std::vector<Habitat::Member> creatures;
    std::shared_ptr<const Species> parasite; // Ficha da criatura do elenco; nula sem elenco.

    static OccurrenceSpec load(const std::filesystem::path& path);
    bool venn() const { return cast == "venn"; }
    // NPC da planta que a ocorrência já encarna com o próprio elenco.
    bool embodies(std::string_view npc) const;
    std::string upperId() const;
    int payout(bool damaged) const { return payment * (damaged ? 100 - damageDiscount : 100) / 100; }
};

} // namespace venn
