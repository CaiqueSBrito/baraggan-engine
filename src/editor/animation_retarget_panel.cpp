#include "animation_retarget_panel.hpp"
#include "../platform/text_input.hpp"
#include "../ui/editor_ui.hpp"

#include <algorithm>
#include <string_view>
#include <utility>

namespace venn {
namespace {
using Json = nlohmann::json;
using ui::px;

const std::string& text(const Json& row, const char* key) {
    return row.at(key).get_ref<const std::string&>();
}

const char* modeLabel(std::string_view mode) {
    if (mode == "humanoide") return "Humanoide";
    if (mode == "proprio") return "Esqueleto próprio";
    return "Automático";
}

void problems(const Json& row) {
    for (const auto& problem : row.at("problems")) ImGui::BulletText("%s",text(problem,"message").c_str());
}
} // namespace

void AnimationRetargetPanel::forget() {
    profile.clear();
    name.clear();
    focused.clear();
    checked = false;
    report = nullptr;
    pairs.clear();
    translate.clear();
}

void AnimationRetargetPanel::selectSource(const std::string& id) {
    if (id == source) return;
    source = id;
    mode.clear();
    forget();
}

Json AnimationRetargetPanel::edits(const char* operation) const {
    Json request{{"op",operation},{"source",source},{"body",body},{"mode",mode},
                 {"pairs",pairs},{"translate",translate}};
    if (!profile.empty()) request["id"] = profile;
    if (!name.empty()) request["name"] = name;
    return request;
}

void AnimationRetargetPanel::reply(const Json& request, Json& result) {
    const auto& op = text(request,"op");
    if (op == "bodies") {
        bodies = std::move(result.at("bodies"));
        return;
    }
    if (op == "profile-save") {
        profile = text(result,"id");
        return;
    }
    if (op == "profile-show") {
        const auto& saved = result.at("profile");
        profile = text(saved,"id");
        name = text(saved,"name");
        body = text(saved,"body");
        mode = text(saved,"mode");
        pairs = saved.at("pairs");
        checked = text(saved,"status") == "ok";
        report = std::move(result.at("report"));
        if (report.is_null()) {
            report = {{"problems",saved.at("problems")}};
            translate = saved.value("translate",Json::array());
            return;
        }
        translate = report.at("translate");
        report["problems"] = saved.at("problems");
        return;
    }
    if (op == "suggest" || op == "check") {
        report = std::move(result);
        checked = report.at("problems").empty();
        if (op == "suggest") {
            mode = text(report,"mode");
            pairs = report.at("pairs");
            translate = report.at("translate");
        }
    }
}

void AnimationRetargetPanel::bones() {
    if (!ImGui::TreeNode("Correspondências e eixos")) return;
    if (ImGui::BeginTable("##ossos",3,ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("Osso do corpo");
        ImGui::TableSetupColumn("Osso da fonte");
        ImGui::TableSetupColumn("Translação e eixos");
        ImGui::TableHeadersRow();
        for (const auto& entry : report.at("body_bones")) {
            const auto& name = text(entry,"name");
            const auto pair = pairs.find(name);
            const bool assigned = pair != pairs.end();
            ImGui::PushID(name.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name.c_str());
            if (entry.at("parent").is_string()) ImGui::SetItemTooltip("Pai: %s · Lado: %s",
                    text(entry,"parent").c_str(),text(entry,"side").c_str());
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            const auto hasTranslation = [&](const Json& entry) { return entry == name; };
            if (ImGui::BeginCombo("##fonte",assigned ? pair->get_ref<const std::string&>().c_str() : "Sem par")) {
                if (ImGui::Selectable("Sem par",!assigned) && assigned) {
                    pairs.erase(name);
                    const auto moved = std::ranges::find_if(translate,hasTranslation);
                    if (moved != translate.end()) translate.erase(moved);
                    checked = false;
                }
                for (const auto& other : report.at("source_bones")) {
                    const auto& from = text(other,"name");
                    const bool active = pairs.contains(name) && pairs.at(name) == from;
                    ImGui::PushID(from.c_str());
                    if (ImGui::Selectable(from.c_str(),active) && !active) {
                        pairs[name] = from;
                        checked = false;
                    }
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            ImGui::TableNextColumn();
            const auto moved = std::ranges::find_if(translate,hasTranslation);
            bool translation = moved != translate.end();
            ImGui::BeginDisabled(!pairs.contains(name));
            if (ImGui::Checkbox("##translacao",&translation)) {
                if (translation) translate.push_back(name);
                else translate.erase(moved);
                checked = false;
            }
            ImGui::EndDisabled();
            ImGui::SetItemTooltip("Transferir também o deslocamento local");
            ImGui::SameLine();
            if (ui::choice("Eixos",focused == name)) {
                if (focused == name) focused.clear();
                else focused = name;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::TreePop();
}

Json AnimationRetargetPanel::draw(const Json& clip, const Json& profiles, int availableFrames) {
    if (!requested) {
        requested = true;
        return {{"op","bodies"},{"all",true}};
    }
    bool searching = inputText("##buscar_corpo","Buscar corpo",query,px(150),ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (ImGui::Button("Buscar corpos") || searching) return {{"op","bodies"},{"all",true},{"search",query}};
    if (bodies.is_null()) return {};

    Json request;
    ImGui::SetNextItemWidth(px(260));
    if (ImGui::BeginCombo("Perfil gravado",profile.empty() ? "Novo perfil" : name.c_str())) {
        if (ImGui::Selectable("Novo perfil",profile.empty())) forget();
        for (const auto& item : profiles.items()) {
            const auto& saved = item.value();
            if (saved.at("source") != source) continue;
            ImGui::PushID(item.key().c_str());
            if (ImGui::Selectable(text(saved,"name").c_str(),item.key() == profile))
                request = {{"op","profile-show"},{"id",item.key()}};
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (!request.is_null()) return request;

    ImGui::SetNextItemWidth(px(260));
    if (ImGui::BeginCombo("Corpo",body.empty() ? "Escolha o esqueleto de destino" : body.c_str())) {
        for (const auto& item : bodies) {
            const auto& id = text(item,"body");
            ImGui::PushID(id.c_str());
            if (ImGui::Selectable(text(item,"name").c_str(),id == body) && body != id) {
                body = id;
                forget();
            }
            ImGui::SetItemTooltip("%s",id.c_str());
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::SetNextItemWidth(px(180));
    if (ImGui::BeginCombo("Mapa",modeLabel(mode))) {
        for (const char* kind : {"","humanoide","proprio"}) {
            if (ImGui::Selectable(modeLabel(kind),mode == kind) && mode != kind) {
                mode = kind;
                forget();
            }
        }
        ImGui::EndCombo();
    }

    ImGui::BeginDisabled(body.empty());
    const bool suggest = ImGui::Button("Sugerir correspondências");
    ImGui::EndDisabled();
    if (suggest) {
        Json proposal{{"op","suggest"},{"source",source},{"body",body}};
        if (!mode.empty()) proposal["mode"] = mode;
        return proposal;
    }
    if (report.is_null()) return {};
    problems(report);
    if (!report.contains("body_bones")) return {};
    if (report.at("ratio").is_number()) ImGui::Text("Escala de deslocamento: %.3f ×",report.at("ratio").get<double>());
    bones();
    if (ImGui::Button("Conferir mapa")) return edits("check");
    ImGui::SameLine();
    ImGui::BeginDisabled(!checked);
    const bool preview = ImGui::Button("Ensaiar no corpo");
    ImGui::EndDisabled();
    const auto trial = [&] {
        return Json{{"op","retarget"},{"clip",clip.at("id")},{"body",body},{"mode",mode},
                    {"pairs",pairs},{"translate",translate}};
    };
    if (preview) return trial();
    if (checked && availableFrames > 0) {
        meshFrame = std::clamp(meshFrame,0,availableFrames-1);
        ImGui::SetNextItemWidth(px(135));
        ImGui::SliderInt("Quadro", &meshFrame,0,availableFrames-1);
        ImGui::SameLine();
        if (ImGui::Button("Ver malha neste quadro")) {
            auto request = trial();
            request["mesh_frame"] = meshFrame;
            return request;
        }
        ImGui::SameLine();
        if (ImGui::Button("Ver malha em repouso")) {
            auto request = trial();
            request["mesh_frame"] = -1;
            return request;
        }
    }
    inputText("Nome do perfil","Nome no projeto",name,px(260));
    ImGui::BeginDisabled(!checked || name.empty());
    const bool save = ui::primary("Salvar perfil");
    ImGui::EndDisabled();
    if (save) return edits("profile-save");
    return {};
}
} // namespace venn
