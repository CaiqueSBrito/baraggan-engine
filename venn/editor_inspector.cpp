#include "editor.hpp"
#include "editor_ui.hpp"
#include "actors.hpp"
#include "blueprint.hpp"
#include <cmath>
#include <cstring>
#include <map>

namespace venn {
using glm::vec2;
using glm::vec3;
using namespace ui;

void Editor::inspector(View& view) {
    const auto size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({size.x-12,64},ImGuiCond_Always,{1,0});
    ImGui::SetNextWindowSize({284,0});
    ImGui::SetNextWindowSizeConstraints({284,0},{284,size.y-142});
    ImGui::Begin("##inspector",nullptr,(fixed & ~ImGuiWindowFlags_NoScrollbar) | ImGuiWindowFlags_AlwaysAutoResize);
    auto& o = objects[selected];
    ImGui::TextColored(amber,"INSPETOR   /   %s",o.isSwitch ? "Interruptor" : o.loose() ? o.resource.c_str() : o.name());
    ImGui::TextWrapped("%s",o.id.c_str());
    ImGui::TextDisabled("%s",o.room.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",o.resource.c_str());
    if (!o.isSwitch) {
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    const auto* ownedLight = o.isLight ? ownLight(o.id) : nullptr;
    const bool freeLight = ownedLight && ownedLight->contains("name");
    if (o.isNpc || o.isEmpty || o.isSound || freeLight) {
        if (renameTargetId != o.id || renameSyncedName != o.resource) {
            renameTargetId = o.id;
            renameSyncedName = o.resource;
            std::strncpy(renameBuf,o.resource.c_str(),sizeof(renameBuf)-1);
            renameBuf[sizeof(renameBuf)-1] = '\0';
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Nome");
        ImGui::SameLine(96);
        ImGui::SetNextItemWidth(-1);
        const bool enterRename = ImGui::InputText("##nome_objeto",renameBuf,sizeof(renameBuf),
                                                  ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsItemDeactivatedAfterEdit() || enterRename) {
            std::string trimmed = renameBuf;
            auto first = trimmed.find_first_not_of(" \t\r\n");
            auto last = trimmed.find_last_not_of(" \t\r\n");
            if (first == std::string::npos) {
                error = true;
                message = "O nome do objeto não pode ficar vazio.";
                std::strncpy(renameBuf,o.resource.c_str(),sizeof(renameBuf)-1);
                renameBuf[sizeof(renameBuf)-1] = '\0';
            } else {
                trimmed = trimmed.substr(first,last-first+1);
                if (trimmed != o.resource) {
                    const char* section = o.isNpc ? "npcs" : o.isLight ? "lights" : o.isSound ? "sounds" : "objects";
                    draft.at(section).at(o.id)["name"] = trimmed;
                    o.resource = trimmed;
                    renameSyncedName = trimmed;
                    recordStudio();
                }
            }
        }
        ImGui::Spacing();
    }
    if (!o.point()) {
    constexpr struct { const char* key; const char* label; } categoryOptions[] = {
        {"", "Nenhuma"},
        {"npc", "NPC"},
        {"tv", "TV"},
        {"amplificador", "Amplificador"},
        {"gravador", "Gravador"},
    };
    std::string currentCategory;
    if (o.isNpc) {
        currentCategory = "npc";
    } else if (auto devs = draft.find("devices"); devs != draft.end() && devs->is_object()) {
        if (auto it = devs->find(o.id); it != devs->end() && it->is_string())
            currentCategory = it->get<std::string>();
    }
    const char* currentLabel = "Nenhuma";
    for (const auto& opt : categoryOptions) {
        if (currentCategory == opt.key) { currentLabel = opt.label; break; }
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Categoria");
    ImGui::SameLine(96);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##categoria",currentLabel)) {
        for (const auto& opt : categoryOptions) {
            const bool chosen = currentCategory == opt.key;
            if (ImGui::Selectable(opt.label,chosen) && !chosen) {
                const std::string target = opt.key;
                if (currentCategory == "npc" && DialoguePanel::hasDialogues(draft,o.id)) {
                    pendingCatId = o.id;
                    pendingCatTarget = target;
                    openCategoryConfirm = true;
                } else if (!o.isNpc && !o.isEmpty && target == "npc") {
                    error = true;
                    message = "Objetos com malha de cenário não podem receber a categoria NPC. Use 'Criar objeto'.";
                } else {
                    arrange({{"op","category"},{"id",o.id},{"category",target}},{});
                    ImGui::EndCombo();
                    ImGui::End();
                    return;
                }
            }
        }
        ImGui::EndCombo();
    }
    }
    if (o.isNpc) {
        ImGui::Spacing();
        const char* modelLabel = "Nenhum";
        if (actors && !o.npcModel.empty()) {
            if (const auto* info = actors->findCharacter(o.npcModel)) modelLabel = info->name.c_str();
            else modelLabel = o.npcModel.c_str();
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Modelo 3D");
        ImGui::SameLine(96);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##modelo_3d",modelLabel)) {
            const bool noneSelected = o.npcModel.empty();
            if (ImGui::Selectable("Nenhum",noneSelected) && !noneSelected) {
                o.npcModel.clear();
                draft.at("npcs").at(o.id)["model"] = "";
                recordStudio();
            }
            if (actors) {
                for (const auto& info : actors->characters()) {
                    const bool chosen = o.npcModel == info.id;
                    if (ImGui::Selectable(info.name.c_str(),chosen) && !chosen) {
                        o.npcModel = info.id;
                        o.npcHeight = info.height;
                        o.npcRadius = info.radius;
                        auto& npc = draft.at("npcs").at(o.id);
                        npc["model"] = info.id;
                        npc["height"] = info.height;
                        npc["radius"] = info.radius;
                        recordStudio();
                    }
                }
            }
            ImGui::EndCombo();
        }
        auto& npc = draft.at("npcs").at(o.id);
        auto row = [](const char* label) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::SameLine(96);
            ImGui::SetNextItemWidth(-1);
        };
        static constexpr const char* poseNames[] = {
#define VENN_POSE(label, motion) label,
#include "poses.inc"
#undef VENN_POSE
        };
        const auto pose = npc.value("pose",std::string{});
        row("Pose");
        if (ImGui::BeginCombo("##pose_inicial",pose.empty() ? "Automática" : pose.c_str(),ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable("Automática",pose.empty()) && !pose.empty()) {
                npc.erase("pose");
                o.npcPose = ResidentMotion::Auto;
                recordStudio();
            }
            for (const char* name : poseNames) {
                if (!ImGui::Selectable(name,pose == name) || pose == name) continue;
                npc["pose"] = name;
                o.npcPose = *residentMotion(name);
                recordStudio();
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Como ele está quando a casa abre. Um blueprint pode mudar depois.");
        float speed = npc.value("speed",NpcState::defaultSpeed);
        row("Ao andar");
        if (ImGui::DragFloat("##velocidade",&speed,.01f,.4f,2.5f,"%.2f m/s",ImGuiSliderFlags_AlwaysClamp) && std::isfinite(speed)) {
            if (std::abs(speed-NpcState::defaultSpeed) < .005f) npc.erase("speed");
            else npc["speed"] = std::round(double(speed)*100)/100;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) recordStudio();
        std::map<int,std::string> voices; // Quem já usa cada voz.
        for (const auto& [id,other] : draft.at("npcs").items())
            if (const auto voice = other.find("voice_actor"); voice != other.end()) {
                auto& users = voices[voice->get<int>()];
                users += (users.empty() ? "" : ", ")+other.value("name",id);
            }
        const int voice = npc.value("voice_actor",-1);
        auto voiceLabel = [&](int index) {
            return "Voz "+std::to_string(index+1)+(voices.contains(index) ? " · "+voices.at(index) : std::string{});
        };
        row("Voz");
        if (ImGui::BeginCombo("##voz",voice < 0 ? "Sem voz" : voiceLabel(voice).c_str())) {
            auto choose = [&](int index) {
                if (index < 0) npc.erase("voice_actor");
                else npc["voice_actor"] = index;
                recordStudio();
            };
            if (ImGui::Selectable("Sem voz",voice < 0) && voice >= 0) choose(-1);
            int unused = 0;
            for (const auto& [index,users] : voices) {
                if (ImGui::Selectable(voiceLabel(index).c_str(),voice == index) && voice != index) choose(index);
                if (index == unused) ++unused;
            }
            if (unused < 255 && ImGui::Selectable("Nova voz")) choose(unused);
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("As gravações são achadas pela voz e pelo texto da fala. Sem voz, a fala sai só na legenda.");
        ImGui::Spacing();
        if (dialoguePanel.draw(draft,o.id)) recordStudio();
    } else if (o.isEmpty) {
        ImGui::TextWrapped("A categoria define o que o objeto é. NPC abre o modelo 3D e as falas.");
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::PushID(selected);
    for (const auto& f : fields) {
        if ((o.isNpc || o.isEmpty) && f.unit != "deg" && f.count != 3) continue;
        if (o.point() && f.count != 3) continue;
        ImGui::PushID(f.name.c_str());
        bool angle = f.unit == "deg";
        if (f.count == 3) ImGui::TextUnformatted("Posição na casa");
        for (uint32_t axis = 0; axis < f.count; ++axis) {
            ImGui::PushID(int(axis));
            ImGui::AlignTextToFramePadding();
            if (f.count == 3) ImGui::Text("  %c","XYZ"[axis]);
            else ImGui::TextUnformatted(angle ? "Giro Y" : "Escala");
            ImGui::SameLine(96);
            ImGui::SetNextItemWidth(-1);
            auto pose = o.pose;
            auto& value = pose[f.offset+axis];
            bool changed = ImGui::DragFloat("##valor",&value,angle ? .5f : .005f,f.low,f.high,
                angle ? "%.2f°" : f.unit == "m" ? "%.4f m" : "%.3f x",ImGuiSliderFlags_ClampOnInput);
            if (ImGui::IsItemActivated()) start = o.pose;
            if (changed && std::isfinite(value)) transform(o,pose);
            if (ImGui::IsItemDeactivatedAfterEdit()) finishEdit();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s  /  Ctrl + clique para digitar",f.name.c_str());
            ImGui::PopID();
        }
        ImGui::PopID();
    }
    ImGui::PopID();
    ImGui::Spacing();
    ImGui::Checkbox("Grade ao arrastar: 10 cm",&snap);
    ImGui::Separator();
    ImGui::TextDisabled("Arraste na cena para mover.");
    ImGui::TextDisabled("Ctrl + clique para digitar.");
    ImGui::Spacing();
    if (ImGui::Button("Focar  [F]",{110,28})) focus(view);
    ImGui::SameLine();
    ImGui::BeginDisabled(o.pose == o.saved);
    if (ImGui::Button("Restaurar",{-1,28})) {
        start = o.pose;
        transform(o,o.saved);
        finishEdit();
    }
    ImGui::EndDisabled();
    if (ImGui::Button("Duplicar",{-1,28})) {
        arrange({{"op","duplicate"},{"id",o.id},{"offset",{0.35,0.0,0.0}}},{});
        ImGui::End();
        return;
    }
    ImGui::PushStyleColor(ImGuiCol_Button,{.36f,.17f,.14f,1});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{.50f,.21f,.16f,1});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,{.29f,.12f,.10f,1});
    const char* removeLabel = o.loose() ? "Apagar" : "Apagar do mapa";
    const bool planted = o.isLight && !ownedLight;
    ImGui::BeginDisabled(planted);
    bool remove = ImGui::Button(removeLabel,{-1,28});
    ImGui::EndDisabled();
    ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s",planted ? "Esta luz pertence à planta. Para apagá-la, use potência 0." :
                               o.loose() ? "Remove este objeto da cena." :
                               "Remove só este modelo da cena. A biblioteca mantém o recurso.");
    }
    if (remove) {
        arrange({{"op","remove"},{"id",o.id}},{});
        ImGui::End();
        return;
    }
    ImGui::Spacing();
    ImGui::Separator();
    }
    if (o.isEmpty) {
        ImGui::End();
        return;
    }
    if (o.isSound) {
        auto& item = draft.at("sounds").at(o.id);
        bool changed = false;
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Som");
        ImGui::SameLine(96);
        ImGui::SetNextItemWidth(-1);
        const auto current = item.at("clip").get<std::string>();
        if (ImGui::BeginCombo("##clipe",clips.value(current,current).c_str())) {
            for (const auto& [clip,label] : clips.items())
                if (ImGui::Selectable(label.get_ref<const std::string&>().c_str(),clip == current) && clip != current) {
                    item["clip"] = clip;
                    changed = true;
                }
            ImGui::EndCombo();
        }
        auto drag = [&](const char* key, const char* label, const char* format, float step, float low, float high) {
            ImGui::PushID(key);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::SameLine(96);
            ImGui::SetNextItemWidth(-1);
            float value = item.at(key);
            if (ImGui::DragFloat("##valor",&value,step,low,high,format,ImGuiSliderFlags_AlwaysClamp) && std::isfinite(value)) {
                item[key] = value;
                changed = true;
            }
            ImGui::PopID();
        };
        drag("volume","Volume","%.2f",.005f,0,1);
        drag("range","Alcance","%.1f m",.05f,.5f,32);
        ImGui::TextWrapped("Paredes e portas fechadas abafam o som. O círculo mostra até onde ele chega sem obstáculo.");
        if (changed) request("show",house);
        ImGui::End();
        return;
    }
    if (o.isLight) {
        auto* own = ownLight(o.id);
        const auto* fixed = lightOverride(o.id);
        const bool direct = own && !fixed;
        Json settings = direct ? *own : fixed ? *fixed : Json::object();
        // Potência é obrigatória no registro próprio: restaurar volta ao valor de criação.
        const Json created{{"power",1.0}};
        if (Finishes::light(settings,direct ? created : entities.at(o.id),o.light != mesh.room->mainLight)) {
            if (direct) {
                if (!settings.contains("power")) settings["power"] = created.at("power");
                *own = std::move(settings);
            } else overrideLight(o.id,std::move(settings));
            request("show",house);
            ImGui::End();
            return;
        }
        ImGui::Spacing();
        ImGui::Separator();
    }
    if (o.isNpc) {
        graph.inspector(draft,entities,o.id);
        ImGui::End();
        return;
    }
    if (o.instance >= 0) {
        auto& item = draft.at("instances").at(o.id);
        bool solid = item.at("solid");
        if (ImGui::Checkbox("Colisão",&solid)) item["solid"] = solid;
        ImGui::SameLine();
        bool light = item.contains("light");
        if (ImGui::Checkbox("Emitir luz",&light)) {
            if (light) item["light"] = {{"offset",{0,1,0}},{"power",1.2}};
            else item.erase("light");
            if (!request("restore",house)) draft = checkpoint;
            ImGui::End();
            return;
        }
    }
    if (!o.isSwitch && !o.isLight) {
        const auto chosen = Json::json_pointer("/acoustics")/o.id;
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Som");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("De que o objeto é feito para o som: o quanto ele abafa.");
        ImGui::SameLine(96);
        if (const auto material = Finishes::soundMaterial(draft.contains(chosen) ? draft.at(chosen) : Json{})) {
            if (!material->empty()) draft[chosen] = *material;
            else {
                draft.at("acoustics").erase(o.id);
                if (draft.at("acoustics").empty()) draft.erase("acoustics");
            }
            request("show",house);
            ImGui::End();
            return;
        }
    }
    graph.inspector(draft,entities,o.id);
    ImGui::End();
}
} // namespace venn
