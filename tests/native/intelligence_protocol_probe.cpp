#include <nlohmann/json.hpp>

#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace venn::diagnostics {
void validateIntelligenceScenario(const nlohmann::json& scenario);
nlohmann::json explainIntelligence(std::string_view individual, const nlohmann::json& trace);
nlohmann::json compareIntelligenceReplay(const nlohmann::json& expected, const nlohmann::json& actual);
}

int main() {
    try {
        const auto input = nlohmann::json::parse(std::cin);
        const auto& operation = input.at("operation").get_ref<const std::string&>();
        nlohmann::json result;
        if (operation == "validate") {
            try {
                venn::diagnostics::validateIntelligenceScenario(input.at("scenario"));
                result = {{"ok", true}};
            } catch (const std::invalid_argument&) {
                result = {{"ok", false}, {"error", "invalid_argument"}};
            }
        } else if (operation == "explain") {
            result = venn::diagnostics::explainIntelligence(
                input.at("individual").get_ref<const std::string&>(), input.at("trace"));
        } else if (operation == "compare") {
            result = venn::diagnostics::compareIntelligenceReplay(input.at("expected"), input.at("actual"));
        } else {
            throw std::invalid_argument("operação desconhecida");
        }
        std::cout << result << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "sonda do protocolo: " << error.what() << '\n';
        return 1;
    }
}
