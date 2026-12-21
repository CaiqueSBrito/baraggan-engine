#include "occurrence_contract.hpp"
#include "renderer.hpp"

#include <glm/geometric.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace venn {
namespace {
constexpr float aimCosine = .82f;
constexpr ImVec4 ink{.93f, .90f, .84f, 1.f};
constexpr ImVec4 muted{.73f, .75f, .71f, 1.f};
constexpr ImVec4 amber{.96f, .76f, .48f, 1.f};

void hint(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, muted);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}
} // namespace

OccurrenceContract::OccurrenceContract(const OccurrenceSpec& spec)
    : spec_(spec), collected_(spec.traces.size(), false) {}

int OccurrenceContract::aimed(const View& view) const {
    const float forwardLenSq = glm::dot(view.forward, view.forward);
    if (forwardLenSq <= 1e-12f) return -1;
    const glm::vec3 direction = view.forward / std::sqrt(forwardLenSq);

    int best = -1;
    float bestDistSq = 0.f;
    for (std::size_t i = 0; i < spec_.traces.size(); ++i) {
        if (collected_[i]) continue;
        const auto& trace = spec_.traces[i];
        const glm::vec3 delta = trace.position - view.eye;
        const float distSq = glm::dot(delta, delta);
        if (distSq <= 1e-6f || distSq > trace.reach * trace.reach) continue;
        if (glm::dot(direction, delta) < std::sqrt(distSq) * aimCosine) continue;
        if (best < 0 || distSq < bestDistSq) {
            best = static_cast<int>(i);
            bestDistSq = distSq;
        }
    }
    return best;
}

bool OccurrenceContract::collect(const View& view) {
    const int index = aimed(view);
    if (index < 0) return false;
    collected_[static_cast<std::size_t>(index)] = true;
    return true;
}

bool OccurrenceContract::complete() const {
    return !collected_.empty() && std::ranges::all_of(collected_, [](bool done) { return done; });
}

void OccurrenceContract::save(nlohmann::json& out) const {
    if (!out.is_object()) throw std::runtime_error("save de vestígios exige um objeto JSON");
    auto list = nlohmann::json::array();
    for (std::size_t i = 0; i < spec_.traces.size(); ++i) {
        if (collected_[i]) list.push_back(spec_.traces[i].id);
    }
    out["vestigios"] = std::move(list);
}

void OccurrenceContract::load(const nlohmann::json& in) {
    if (!in.is_object()) throw std::runtime_error("dados de vestígios inválidos: esperado objeto JSON");
    std::vector<bool> next(spec_.traces.size(), false);
    if (!in.contains("vestigios") || in.at("vestigios").is_null()) {
        collected_ = std::move(next);
        return;
    }
    const auto& list = in.at("vestigios");
    if (!list.is_array()) throw std::runtime_error("campo \"vestigios\" deve ser uma lista");

    std::unordered_map<std::string, std::size_t> byId;
    byId.reserve(spec_.traces.size());
    for (std::size_t i = 0; i < spec_.traces.size(); ++i) {
        byId.emplace(spec_.traces[i].id, i);
    }
    for (const auto& entry : list) {
        if (!entry.is_string()) throw std::runtime_error("identificador de vestígio deve ser texto");
        const auto id = entry.get<std::string>();
        const auto it = byId.find(id);
        if (it == byId.end()) {
            throw std::runtime_error("vestígio desconhecido no salvamento: \"" + id + "\"");
        }
        if (next[it->second]) {
            throw std::runtime_error("vestígio repetido no salvamento: \"" + id + "\"");
        }
        next[it->second] = true;
    }
    collected_ = std::move(next);
}

void OccurrenceContract::drawEvidence() const {
    ImGui::Spacing();
    ImGui::SeparatorText("Provas");
    if (spec_.traces.empty()) {
        hint("Nenhum vestígio configurado para esta ocorrência.");
        return;
    }
    const auto count = std::ranges::count(collected_, true);
    ImGui::TextColored(ink, "Registrados: %ld / %zu", static_cast<long>(count), spec_.traces.size());
    if (count == 0) {
        hint("Aproxime-se e pressione O para registrar um vestígio.");
    }
    for (std::size_t i = 0; i < spec_.traces.size(); ++i) {
        const auto& trace = spec_.traces[i];
        ImGui::PushID(static_cast<int>(i));
        if (collected_[i]) {
            ImGui::TextColored(amber, "%s", trace.title.c_str());
            ImGui::PushStyleColor(ImGuiCol_Text, ink);
            ImGui::TextWrapped("%s", trace.note.c_str());
            ImGui::PopStyleColor();
            ImGui::Spacing();
        } else {
            hint("• Vestígio pendente");
        }
        ImGui::PopID();
    }
    if (complete()) {
        ImGui::Spacing();
        ImGui::TextColored(amber, "Todos os vestígios foram registrados.");
    }
}

} // namespace venn
