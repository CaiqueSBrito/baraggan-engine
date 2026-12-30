#include "items_panel.hpp"
#include "../actors/actors.hpp"
#include "../ui/editor_ui.hpp"
#include "../platform/text_input.hpp"
#include <cmath>
#include <string_view>

namespace venn {
namespace {

using Json = nlohmann::json;
using namespace ui;

constexpr int kLimit = 99; // Cabem na mão quando o item não diz quantos.

// Aparelho de gear.inc: id gravado e nome que aparece na lista.
struct GearName { const char* id; const char* text; };
constexpr GearName gears[] = {
#define VENN_GEAR(id, text, gear) {id, text},
#include "../catalog/gear.inc"
#undef VENN_GEAR
};

// Aparência que o item pode ter: a arma do corpo e os aparelhos de mão do elenco, menos a lanterna.
bool offered(const GearName& gear, const Actors* actors) {
    const std::string_view id = gear.id;
    if (id == "lanterna") return false;
    return id == "espingarda" || (actors && actors->held(id));
}

// Nome da aparência no combo; sem aparência, "Nenhuma"; um id desconhecido aparece como está.
std::string appearance(const std::string& model) {
    if (model.empty()) return "Nenhuma";
    for (const auto& gear : gears) if (model == gear.id) return gear.text;
    return model;
}

} // namespace

bool ItemsPanel::draw(Json& items, const Actors* actors, bool& ended) {
    bool changed = false;
    if (!items.contains(chosen)) chosen = items.empty() ? std::string{} : items.begin().key();

    const float half = std::floor((ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)/2);
    if (ImGui::Button("Novo",{half,0})) {
        int n = 1;
        while (items.contains("item-"+std::to_string(n))) ++n;
        chosen = "item-"+std::to_string(n);
        items[chosen] = Json{{"nome","Item "+std::to_string(n)}};
        changed = ended = true;
    }
    ImGui::SetItemTooltip("Cria um item com nome e sem aparência.");
    ImGui::SameLine();
    ImGui::BeginDisabled(chosen.empty());
    if (ImGui::Button("Apagar",{half,0})) {
        items.erase(chosen);
        chosen.clear();
        changed = ended = true;
    }
    ImGui::SetItemTooltip("Apaga o item escolhido do projeto.");
    ImGui::EndDisabled();

    if (items.empty()) {
        ImGui::TextDisabled("Nenhum item neste projeto.");
        return changed;
    }
    for (const auto& [id, row] : items.items()) {
        ImGui::PushID(id.c_str());
        if (ImGui::Selectable(row.value("nome",id).c_str(),id == chosen)) chosen = id;
        ImGui::PopID();
    }
    if (chosen.empty()) return changed;

    Json& row = items.at(chosen);
    label("Identificador");
    ImGui::TextUnformatted(chosen.c_str());
    ImGui::SetItemTooltip("O id do item; não muda depois de criado.");

    std::string name = row.value("nome",std::string{});
    label("Nome");
    if (inputText("##nome","Como o item aparece",name)) {
        row["nome"] = name;
        changed = true;
    }
    ended |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SetItemTooltip("Nome do item na cena e no inventário.");

    const std::string model = row.value("modelo",std::string{});
    label("Aparência");
    if (ui::beginCombo("##aparencia",appearance(model).c_str())) {
        if (ImGui::Selectable("Nenhuma",model.empty()) && !model.empty()) {
            row.erase("modelo");
            changed = ended = true;
        }
        bool listed = model.empty();
        for (const auto& gear : gears) {
            if (!offered(gear,actors)) continue;
            listed |= model == gear.id;
            ImGui::PushID(gear.id);
            if (ImGui::Selectable(gear.text,model == gear.id) && model != gear.id) {
                row["modelo"] = gear.id;
                changed = ended = true;
            }
            ImGui::PopID();
        }
        if (!listed) ImGui::Selectable(model.c_str(),true);
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Aparelho que o personagem segura com este item; Nenhuma: item sem aparência.");

    int limit = row.value("maximo",kLimit);
    label("Cabem na mão");
    if (ImGui::DragInt("##maximo",&limit,.2f,1,999,"%d",ImGuiSliderFlags_AlwaysClamp)) {
        row["maximo"] = limit;
        changed = true;
    }
    ended |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SetItemTooltip("Quantos deste item cabem na mão do personagem, de 1 a 999.");

    bool visible = row.value("visivel",true);
    label("Aparece na cena");
    if (ui::checkbox("##visivel",&visible)) {
        if (visible) row.erase("visivel");
        else row["visivel"] = false;
        changed = ended = true;
    }
    ImGui::SetItemTooltip("Desligado, o item posto na cena funciona sem que ninguém o veja.");
    return changed;
}

} // namespace venn
