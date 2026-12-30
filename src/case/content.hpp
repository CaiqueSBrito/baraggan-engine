#pragma once

#include "../gameplay/occurrence.hpp"
#include "../gameplay/playable.hpp"
#include <memory>
#include <span>
#include <string_view>

namespace venn {
class CastCase;
struct OccurrenceSpec;
struct Room;

// O que o módulo nativo de um projeto oferece: um elenco com regras próprias, que o manifesto pede em `elenco`.
struct CaseContent {
    std::string_view cast;    // O valor de `elenco`.
    std::string_view species; // A ficha da criatura do elenco, publicada pelo projeto.
    std::span<const CastMember> members;
    std::unique_ptr<CastCase> (*open)(const Room&, const OccurrenceSpec&, Playable);
};
// O do módulo aberto; nulo, só há ocorrências sem elenco. Só o executável o lê e troca.
inline const CaseContent* caseContent = nullptr;
} // namespace venn
