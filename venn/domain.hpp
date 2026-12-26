#pragma once

#include <nlohmann/json_fwd.hpp>

#include <string_view>

namespace venn {

// Um sistema da cena com estado na partida, gravado em `mundo.<key>`. A cena o liga em Systems::domains.
struct Domain {
    virtual ~Domain() = default;
    virtual std::string_view key() const = 0;
    virtual void advance(float) {}                          // Tempo do jogo, já sem as pausas.
    virtual void save(nlohmann::json& out) const = 0;       // Nulo: nada a gravar.
    virtual void check(const nlohmann::json& in) const = 0; // std::invalid_argument com a causa; não muda nada.
    virtual void load(const nlohmann::json& in) = 0;        // Depois de `check`. Nulo: a partida não tinha o campo.
};

} // namespace venn
