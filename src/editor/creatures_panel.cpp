#include "creatures_panel.hpp"
#include "../ui/editor_ui.hpp"
#include "../render/view.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
namespace {
using Json = nlohmann::json;

double round2(double v) {
    return std::round(v * 100.0) / 100.0;
}

const Json* savedEntry(const Json& saved, const std::string& id) {
    if (!saved.is_object() || !saved.contains("creatures") || !saved.at("creatures").is_object()) return nullptr;
    const auto& table = saved.at("creatures");
    const auto found = table.find(id);
    return found == table.end() ? nullptr : &*found;
}

std::string nextId(const Json& table) {
    for (int i = 1;; ++i) {
        std::string candidate = "criatura-" + std::to_string(i);
        if (!table.contains(candidate)) return candidate;
    }
}
} // namespace

bool creaturesPanel(Json& draft, const Json& saved, const Json& shelf, const View& view, std::string_view home,
                    bool district) {
    if (!ui::section("Criaturas da cena", false)) return false;

    std::vector<std::pair<std::string, std::string>> published;
    if (shelf.is_object() && shelf.contains("itens") && shelf.at("itens").is_array()) {
        for (const auto& item : shelf.at("itens")) {
            if (!item.is_object() || item.value("estado", std::string{}) == "rascunho") continue;
            const std::string id = item.value("id", std::string{});
            if (id.empty()) continue;
            published.emplace_back(id, item.value("nome", id));
        }
    }

    static std::string selected;
    const bool hasTable = draft.contains("creatures") && draft.at("creatures").is_object();
    std::vector<std::string> ids;
    if (hasTable) {
        for (const auto& [id, row] : draft.at("creatures").items()) {
            const std::string casa = row.value("casa", std::string{});
            // Fora do bairro só há uma casa: a criatura sem `casa` também é dela.
            if (home.empty() || casa == home || (casa.empty() && !district)) ids.push_back(id);
        }
        std::ranges::sort(ids);
    }
    if (std::ranges::find(ids, selected) == ids.end()) {
        selected = ids.empty() ? std::string{} : ids.front();
    }

    bool changed = false;
    ImGui::PushID("criaturas_cena");
    if (ui::label("Criatura")) {
        // Sem ação de restaurar aqui.
    }
    const auto shown = [&](const std::string& id) {
        if (!home.empty()) return id;
        const std::string casa = draft.at("creatures").at(id).value("casa", std::string{});
        return id + (casa.empty() ? "  ·  Fora das casas" : "  ·  Casa " + casa);
    };
    const std::string preview = selected.empty() ? "Nenhuma" : shown(selected);
    if (ui::beginCombo("##selecionada", preview.c_str())) {
        for (const auto& id : ids) {
            const bool chosen = id == selected;
            if (ImGui::Selectable(shown(id).c_str(), chosen)) selected = id;
        }
        ImGui::EndCombo();
    }

    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float half = std::floor((ImGui::GetContentRegionAvail().x - gap) * 0.5f);

    ImGui::BeginDisabled(published.empty());
    if (ImGui::Button("Pôr", {half, 0})) {
        Json& table = draft["creatures"];
        if (!table.is_object()) table = Json::object();
        const std::string id = nextId(table);
        table[id] = {
            {"especie", published.front().first},
            {"posicao", {round2(view.eye.x + view.forward.x * 2.0), 0.0, round2(view.eye.z + view.forward.z * 2.0)}},
            {"direcao", 0.0},
        };
        if (!home.empty()) table[id]["casa"] = home;
        selected = id;
        changed = true;
    }
    ImGui::EndDisabled();
    if (published.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Publique uma espécie na aba Criaturas antes de pôr na cena.");

    ImGui::SameLine(0, gap);
    ImGui::BeginDisabled(selected.empty() || !hasTable);
    if (ImGui::Button("Apagar", {half, 0})) {
        draft.at("creatures").erase(selected);
        if (draft.at("creatures").empty()) draft.erase("creatures");
        selected.clear();
        changed = true;
    }
    ImGui::EndDisabled();

    if (!selected.empty() && draft.contains("creatures") && draft.at("creatures").contains(selected)) {
        Json& row = draft.at("creatures").at(selected);
        const Json* old = savedEntry(saved, selected);

        const std::string currentSpec = row.value("especie", std::string{});
        const bool specChanged = old && old->value("especie", std::string{}) != currentSpec;
        if (ui::label("Espécie", specChanged)) {
            row["especie"] = old->at("especie");
            changed = true;
        }
        std::string specLabel = currentSpec;
        for (const auto& [id, name] : published) {
            if (id == currentSpec) {
                specLabel = name;
                break;
            }
        }
        if (ui::beginCombo("##especie", specLabel.c_str())) {
            for (const auto& [id, name] : published) {
                const bool chosen = id == currentSpec;
                if (ImGui::Selectable(name.c_str(), chosen) && !chosen) {
                    row["especie"] = id;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }

        const Json defaultPos = Json::array({0.0, 0.0, 0.0});
        const Json& posJson = row.contains("posicao") && row.at("posicao").is_array() && row.at("posicao").size() == 3
            ? row.at("posicao") : defaultPos;
        float pos[3] = {posJson[0].get<float>(), posJson[1].get<float>(), posJson[2].get<float>()};
        const bool posChanged = old && old->contains("posicao") && old->at("posicao") != row.at("posicao");
        if (ui::label("Posição", posChanged)) {
            row["posicao"] = old->at("posicao");
            pos[0] = row["posicao"][0].get<float>();
            pos[1] = row["posicao"][1].get<float>();
            pos[2] = row["posicao"][2].get<float>();
            changed = true;
        }
        ImGui::NewLine();
        constexpr const char* formats[3] = {"X %.2f m", "Y %.2f m", "Z %.2f m"};
        const float axisGap = ui::px(4);
        const float axisWidth = std::floor((ImGui::GetContentRegionAvail().x - 2 * axisGap) / 3);
        bool posEdited = false;
        bool posEnded = false;
        for (int axis = 0; axis < 3; ++axis) {
            ImGui::PushID(axis);
            if (axis) ImGui::SameLine(0, axisGap);
            ImGui::SetNextItemWidth(axisWidth);
            posEdited |= ImGui::DragFloat("##eixo", pos + axis, 0.05f, -1000.0f, 1000.0f, formats[axis],
                                          ImGuiSliderFlags_ClampOnInput);
            posEnded |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::PopID();
        }
        if (posEdited && std::isfinite(pos[0]) && std::isfinite(pos[1]) && std::isfinite(pos[2])) {
            row["posicao"] = {round2(pos[0]), round2(pos[1]), round2(pos[2])};
        }
        if (posEnded && std::isfinite(pos[0]) && std::isfinite(pos[1]) && std::isfinite(pos[2])) {
            row["posicao"] = {round2(pos[0]), round2(pos[1]), round2(pos[2])};
            changed = true;
        }

        float yaw = row.value("direcao", 0.0f);
        const bool yawChanged = old && old->value("direcao", 0.0f) != yaw;
        if (ui::label("Direção", yawChanged)) {
            row["direcao"] = old->at("direcao");
            changed = true;
        }
        if (ImGui::DragFloat("##direcao", &yaw, 1.0f, -180.0f, 180.0f, "%.0f°", ImGuiSliderFlags_ClampOnInput) &&
            std::isfinite(yaw)) {
            row["direcao"] = std::round(double(yaw));
        }
        if (ImGui::IsItemDeactivatedAfterEdit() && std::isfinite(yaw)) {
            row["direcao"] = std::round(double(yaw));
            changed = true;
        }
    }

    ImGui::PopID();
    return changed;
}

} // namespace venn
