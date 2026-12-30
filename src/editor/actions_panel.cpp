#include "actions_panel.hpp"
#include "../gameplay/case_actions.hpp"
#include "../ui/editor_ui.hpp"
#include "../gameplay/player_actions.hpp"
#include "../platform/text_input.hpp"

#include <algorithm>
#include <cmath>

namespace venn {
namespace {

using Json = nlohmann::json;
using namespace ui;

// Outra ação do projeto ou de fábrica já usa esta tecla. O E é de todas: o alvo na mira decide.
bool used(const Json& actions, const std::string& key, bool shift, const std::string& but) {
    if (key == "E") return false;
    for (const auto& [id, row] : actions.items())
        if (id != but && row.value("tecla",std::string{}) == key && row.value("shift",false) == shift) return true;
    return std::ranges::any_of(caseActions,[&](const CaseAction& one) {
        return one.id != but && !actions.contains(one.id) && one.key == PlayerActions::keyNamed(key) && one.shift == shift;
    });
}

bool offered(const std::string& key) {
    return std::ranges::any_of(PlayerActions::keys,[&](const char* one) { return key == one; });
}

// Uma tecla que nenhuma outra ação usa; sem nenhuma, o E, que é de todas.
std::string freeKey(const Json& actions, bool shift, const std::string& but) {
    for (const std::string key : PlayerActions::keys) if (key != "E" && !used(actions,key,shift,but)) return key;
    return "E";
}

// Outra ação do projeto já usa este botão do controle.
bool claimed(const Json& actions, std::string_view button, const std::string& but) {
    return std::ranges::any_of(actions.items(),[&](const auto& other) {
        return other.key() != but && other.value().value("controle",std::string{}) == button;
    });
}

// O nome de uma ação de fábrica, sem a tecla. As duas do horário dividem um rótulo: vale o nome delas na roda do controle.
std::string factoryName(const CaseAction& one) {
    const std::string key = PlayerActions::keyName(one.key);
    if (!offered(key)) for (const auto& page : casePad.wheel) for (const auto& choice : page.choices)
        if (choice.key == one.key) return choice.label;
    const std::string_view label = one.label;
    const auto at = label.find(key+" ");
    return std::string(at == label.npos ? label : label.substr(at+key.size()+1));
}

} // namespace

bool ActionsPanel::draw(Json& actions, bool& ended) {
    bool changed = false;
    if (!actions.contains(chosen)) chosen = actions.empty() ? std::string{} : actions.begin().key();
    const auto done = [&] { changed = ended = true; };

    const float half = std::floor((ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)/2);
    if (ImGui::Button("Nova",{half,0})) {
        int n = 1;
        while (actions.contains("acao-"+std::to_string(n))) ++n;
        chosen = "acao-"+std::to_string(n);
        const std::string key = freeKey(actions,false,chosen);
        actions[chosen] = {{"rotulo","Ação "+std::to_string(n)},{"tecla",key}};
        done();
    }
    ImGui::SetItemTooltip("Cria uma ação numa tecla livre. Os blueprints a escolhem em Ação pedida.");
    ImGui::SameLine();
    ImGui::BeginDisabled(chosen.empty());
    if (ImGui::Button("Apagar",{half,0})) {
        actions.erase(chosen);
        chosen.clear();
        done();
    }
    ImGui::SetItemTooltip("Apaga a ação criada, ou devolve a de fábrica à tecla dela.");
    ImGui::EndDisabled();

    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ui::beginCombo("##trocar","Trocar uma de fábrica")) {
        for (const auto& one : caseActions) {
            if (PlayerActions::native(one.id) || actions.contains(one.id)) continue;
            const std::string key = PlayerActions::keyName(one.key), name = factoryName(one);
            if (!ImGui::Selectable(((one.shift ? "Shift+" : "")+key+" "+name).c_str())) continue;
            chosen = one.id;
            // A tecla de fábrica pode não caber num projeto: as do horário não estão na lista, e o G já é de arrastar.
            const bool keeps = offered(key) && !used(actions,key,one.shift,chosen);
            actions[chosen] = {{"rotulo",name},{"tecla",keeps ? key : freeKey(actions,one.shift,chosen)}};
            if (one.hold) actions[chosen]["segurar"] = true;
            if (one.shift) {
                actions[chosen]["shift"] = true;
                for (const auto& [text, pad] : PlayerActions::buttons) if (!claimed(actions,text,chosen)) {
                    actions[chosen]["controle"] = text;
                    break;
                }
            }
            done();
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Muda a tecla ou o nome de uma ação que já vem com a engine.");

    if (actions.empty()) {
        ImGui::TextDisabled("Este projeto usa as teclas de fábrica.");
        return changed;
    }
    for (const auto& [id, row] : actions.items()) {
        ImGui::PushID(id.c_str());
        const auto line = row.value("tecla",std::string{})+"  "+row.value("rotulo",id);
        if (ImGui::Selectable(line.c_str(),id == chosen)) chosen = id;
        ImGui::PopID();
    }
    if (chosen.empty()) return changed;

    Json& row = actions.at(chosen);
    label("Identificador");
    ImGui::TextUnformatted(chosen.c_str());
    ImGui::SetItemTooltip("O nome que os blueprints usam; não muda depois de criado.");

    std::string name = row.value("rotulo",std::string{});
    label("Nome");
    if (inputText("##rotulo","Como a ação aparece no guia",name)) {
        row["rotulo"] = name;
        changed = true;
    }
    ended |= ImGui::IsItemDeactivatedAfterEdit();

    const std::string key = row.value("tecla",std::string{});
    bool shift = row.value("shift",false);
    label("Tecla");
    if (ui::beginCombo("##tecla",key.c_str())) {
        for (const auto* one : PlayerActions::keys) {
            ImGui::BeginDisabled(used(actions,one,shift,chosen));
            if (ImGui::Selectable(one,key == one) && key != one) {
                row["tecla"] = one;
                done();
            }
            ImGui::EndDisabled();
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("As apagadas já são de outra ação. Várias ações podem dividir o E: o alvo na mira decide.");

    const std::string button = row.value("controle",std::string{});
    label("No controle");
    if (ui::beginCombo("##controle",button.empty() ? "Roda de ações" : button.c_str())) {
        if (!shift && ImGui::Selectable("Roda de ações",button.empty()) && !button.empty()) {
            row.erase("controle");
            done();
        }
        for (const auto& [text, pad] : PlayerActions::buttons) {
            ImGui::BeginDisabled(claimed(actions,text,chosen));
            if (ImGui::Selectable(text,button == text) && button != text) {
                row["controle"] = text;
                done();
            }
            ImGui::EndDisabled();
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("O botão que faz a ação. Com Shift, ela precisa de um.");

    label("Com Shift");
    ImGui::BeginDisabled(button.empty() || used(actions,key,!shift,chosen));
    if (ui::checkbox("##shift",&shift)) {
        if (shift) row["shift"] = true;
        else row.erase("shift");
        done();
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Escolha antes o botão do controle: a roda não faz ações com Shift.");

    bool hold = row.value("segurar",false);
    label("Segurar");
    if (ui::checkbox("##segurar",&hold)) {
        if (hold) row["segurar"] = true;
        else row.erase("segurar");
        done();
    }
    ImGui::SetItemTooltip("Mostra no guia que a tecla fica apertada. Use com o nó Segurar ação.");
    return changed;
}

} // namespace venn
