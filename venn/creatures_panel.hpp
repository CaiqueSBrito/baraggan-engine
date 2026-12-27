#pragma once

#include <nlohmann/json_fwd.hpp>

#include <string_view>

namespace venn {

struct View;

// Painel de criaturas soltas no inspetor. `home` é a casa aberta, vazia na vista do bairro, que mostra todas; `district`
// diz se a cena é um bairro. Devolve verdadeiro quando o rascunho mudou.
bool creaturesPanel(nlohmann::json& draft, const nlohmann::json& saved, const nlohmann::json& shelf, const View& view,
                    std::string_view home, bool district);

} // namespace venn
