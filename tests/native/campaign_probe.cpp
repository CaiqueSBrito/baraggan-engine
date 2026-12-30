// Lê um `campanha.json` e responde o que o jogo usa dele. Entrada: {"arquivo", "pontos": [[x,y,z]], "alcance"}.
#include "../../src/case/occurrence_spec.hpp"

#include <nlohmann/json.hpp>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>

// O montador dos bancos de prova conta alocações (`--wrap=_Znwm`); este só repassa.
extern "C" void* __real__Znwm(std::size_t size);
extern "C" void* __wrap__Znwm(std::size_t size) { return __real__Znwm(size); }

int main() {
    try {
        const auto script = nlohmann::json::parse(std::cin);
        const auto campaign = venn::CampaignSpec::load(script.at("arquivo").get<std::string>());
        const float reach = script.at("alcance").get<float>();
        auto out = nlohmann::json::array();
        for (const auto& spec : campaign.occurrences) {
            auto covers = nlohmann::json::array();
            for (const auto& at : script.at("pontos"))
                covers.push_back(spec.covers({at[0].get<float>(), at[1].get<float>(), at[2].get<float>()}, reach));
            out.push_back({{"id", spec.id}, {"casa", spec.house}, {"casas", spec.houses}, {"cobre", covers}});
        }
        std::cout << out.dump();
    } catch (const std::exception& error) {
        std::fputs(error.what(), stderr);
        return 1;
    }
}
