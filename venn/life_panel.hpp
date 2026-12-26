#pragma once
#include <nlohmann/json.hpp>
#include <string>

namespace venn {
// Campos da vida do bairro no inspetor. Trabalham numa cópia de `life` e devolvem se mudou e se o gesto acabou;
// o Editor grava no rascunho e refaz o Studio. `saved` é o `life` salvo; `options` é district["options"]["life"].
class LifePanel {
public:
    // Bairro inteiro: pessoas, carros, semente, horário do comércio e as tabelas de 24 horas.
    bool district(nlohmann::json& life, const nlohmann::json& saved, const nlohmann::json& options, bool& ended);
    // Rua escolhida: só os multiplicadores e a mão dela, em life["streets"][id].
    bool street(nlohmann::json& life, const nlohmann::json& saved, const nlohmann::json& options,
                const std::string& id, bool& ended);

    // Tira do `life` o que já é o padrão de `options`; sem nada sobra um objeto vazio.
    static void trim(nlohmann::json& life, const nlohmann::json& options);

private:
    bool bars(const char* text, const char* key, nlohmann::json& life, const nlohmann::json& saved,
              const nlohmann::json& options, bool& ended);
    std::string painting; // Tabela em arraste; vazio fora dele.
    int paint = -1;       // Última hora pintada no arraste.
};
} // namespace venn
