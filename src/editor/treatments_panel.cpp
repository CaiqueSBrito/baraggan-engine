#include "treatments_panel.hpp"

#include "../gameplay/clinic.hpp"
#include "../ui/editor_ui.hpp"
#include "../platform/text_input.hpp"

#include <nlohmann/json.hpp>

namespace venn {

using Json = nlohmann::json;
using namespace ui;

bool TreatmentsPanel::draw(Json& treatments, bool& ended) {
    const auto& factory = Clinic::usualCare();
    label("Procedimento");
    if (ui::beginCombo("##procedimento",factory[chosen].name.c_str())) {
        for (std::size_t i = 0; i < factory.size(); ++i)
            if (ImGui::Selectable(factory[i].name.c_str(),i == chosen)) chosen = i;
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("O efeito de cada um não muda. O botão ao lado de um campo volta ao de fábrica.");

    const auto& usual = factory[chosen];
    auto now = Clinic::careOf(treatments)[chosen];
    bool changed = false;
    // O campo igual ao de fábrica sai do arquivo, e o procedimento sem campos também.
    const auto put = [&](const char* key, const Json& value, const Json& before) {
        Json& own = treatments[usual.id];
        if (value == before) own.erase(key);
        else own[key] = value;
        if (own.empty()) treatments.erase(usual.id);
        changed = true;
    };
    const auto closed = [&] { ended |= ImGui::IsItemDeactivatedAfterEdit(); };
    const auto text = [&](const char* title, const char* key, std::string& value, const std::string& before) {
        if (label(title,value != before)) {
            put(key,before,before);
            ended = true;
        }
        ImGui::PushID(key);
        if (inputText("##texto","",value) && !value.empty()) put(key,value,before);
        ImGui::PopID();
        closed();
    };
    ImGui::PushID(usual.id.c_str());
    text("Nome","nome",now.name,usual.name);
    text("Instrução","guia",now.guide,usual.guide);
    ImGui::SetItemTooltip("O que o painel de saúde diz ao jogador sobre este procedimento.");

    const auto list = [](const Clinic::Care& care, auto field) {
        Json out = Json::array();
        for (const auto& stage : care.stages) out.push_back(stage.*field);
        return out;
    };
    using Stage = Clinic::Care::Stage;
    for (std::size_t i = 0; i < usual.stages.size(); ++i) {
        ImGui::PushID(int(i));
        Stage& stage = now.stages[i];
        const auto rename = [&] { put("etapas",list(now,&Stage::name),list(usual,&Stage::name)); };
        const auto time = [&] { put("segundos",list(now,&Stage::seconds),list(usual,&Stage::seconds)); };
        const std::string title = usual.stages.size() > 1 ? "Etapa "+std::to_string(i+1) : "Etapa";
        if (label(title.c_str(),stage.name != usual.stages[i].name)) {
            stage.name = usual.stages[i].name;
            rename();
            ended = true;
        }
        if (inputText("##etapa","",stage.name) && !stage.name.empty()) rename();
        closed();
        if (label("Duração",stage.seconds != usual.stages[i].seconds)) {
            stage.seconds = usual.stages[i].seconds;
            time();
            ended = true;
        }
        if (ImGui::DragFloat("##segundos",&stage.seconds,.1f,.1f,600.f,"%.1f s",ImGuiSliderFlags_AlwaysClamp)) time();
        ImGui::SetItemTooltip("Quanto tempo esta etapa leva.");
        closed();
        ImGui::PopID();
    }
    if (usual.stock) {
        if (label("Ao começar",now.stock != usual.stock)) {
            put("estoque",usual.stock,usual.stock);
            ended = true;
        }
        if (ImGui::DragInt("##estoque",&now.stock,.1f,0,99,"%d",ImGuiSliderFlags_AlwaysClamp)) put("estoque",now.stock,usual.stock);
        ImGui::SetItemTooltip("Quantas unidades do material o jogador tem no começo da partida.");
        closed();
    }
    ImGui::PopID();
    return changed;
}

} // namespace venn
