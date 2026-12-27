#include "editor.hpp"
#include "creatures_panel.hpp"
#include "editor_ui.hpp"
#include "actors.hpp"
#include "blueprint.hpp"
#include "motion.hpp"
#include "playable.hpp"
#include "renderer.hpp"
#include "text_input.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <utility>

namespace venn {
using glm::vec3;
using namespace ui;
namespace {
using Json = nlohmann::json;

// Nomes de tipo, parte e lado de marca, na ordem dos enums; são o que o JSON guarda.
constexpr const char* markKindNames[] = {
#define VENN_MARK_KIND(label, kind) label,
#include "mark_kinds.inc"
#undef VENN_MARK_KIND
};
constexpr const char* bodyPartNames[] = {
#define VENN_BODY_PART(label, part) label,
#include "body_parts.inc"
#undef VENN_BODY_PART
};
constexpr const char* bodySideNames[] = {
#define VENN_BODY_SIDE(label, side) label,
#include "body_sides.inc"
#undef VENN_BODY_SIDE
};

// Um campo do rascunho de uma peça diante do que está salvo. Peça nova não tem a que voltar.
struct Stored {
    Json& item;
    const Json* saved;
    bool changed(const char* key) const {
        if (!saved) return false;
        const auto now = std::as_const(item).find(key), was = saved->find(key);
        return now == item.end() ? was != saved->end() : was == saved->end() || *now != *was;
    }
    void restore(const char* key) const {
        if (const auto was = saved->find(key); was != saved->end()) item[key] = *was;
        else item.erase(key);
    }
};

// Botão da linha de ações, apagado com o motivo na dica.
bool act(const char* text, const char* why, const char* hint, float width) {
    ImGui::BeginDisabled(*why);
    const bool pressed = ImGui::Button(text,{width,0});
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s",*why ? why : hint);
    return pressed;
}

// Os botões do topo dividem a largura; em duas linhas quando os textos não cabem numa só.
float actionWidth(std::initializer_list<const char*> names, bool& single) {
    const float gap = ImGui::GetStyle().ItemSpacing.x, room = ImGui::GetContentRegionAvail().x;
    float widest = 0;
    for (const char* name : names) widest = std::max(widest,ImGui::CalcTextSize(name).x+px(10));
    const float one = (room-gap*float(names.size()-1))/float(names.size());
    single = one >= widest;
    return std::floor(single ? one : (room-gap)*.5f);
}

void redButton() {
    ImGui::PushStyleColor(ImGuiCol_Button,{.36f,.17f,.14f,1});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{.50f,.21f,.16f,1});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,{.29f,.12f,.10f,1});
}

// X, Y e Z lado a lado; devolve verdadeiro enquanto um deles muda.
bool axes(float* values, float low, float high, bool& started, bool& ended, float step = .005f) {
    constexpr const char* formats[] = {"X %.3f m","Y %.3f m","Z %.3f m"};
    const float gap = px(4), width = std::floor((ImGui::GetContentRegionAvail().x-2*gap)/3);
    bool changed = false;
    for (int axis = 0; axis < 3; ++axis) {
        ImGui::PushID(axis);
        if (axis) ImGui::SameLine(0,gap);
        ImGui::SetNextItemWidth(width);
        changed |= ImGui::DragFloat("##eixo",values+axis,step,low,high,formats[axis],ImGuiSliderFlags_ClampOnInput);
        started |= ImGui::IsItemActivated();
        ended |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::SetItemTooltip("Arraste para mudar  ·  Ctrl + clique para digitar");
        ImGui::PopID();
    }
    return changed && std::isfinite(values[0]) && std::isfinite(values[1]) && std::isfinite(values[2]);
}
} // namespace

// Vínculo inteiro de uma peça, como função e material do som.
bool Editor::linkChanged(const char* section, const std::string& id) const {
    const auto *now = entry(draft,section,id), *was = entry(saved,section,id);
    return !now != !was || (now && *now != *was);
}

void Editor::restoreLink(const char* section, const std::string& id) {
    if (const auto* was = entry(saved,section,id)) draft[section][id] = *was;
    else if (const auto now = draft.find(section); now != draft.end()) {
        now->erase(id);
        if (now->empty() && !saved.contains(section)) draft.erase(section);
    }
}

void Editor::nameField(Object& o) {
    if (*refusal(Edit::Rename)) {
        ImGui::PushStyleColor(ImGuiCol_Text,amber);
        ImGui::TextWrapped("%s",o.isSwitch || o.isLight ? o.path.c_str() : o.name());
        ImGui::PopStyleColor();
        return;
    }
    if (renameTargetId != o.id || renameSyncedName != o.resource) {
        renameTargetId = o.id;
        renameBuffer = renameSyncedName = o.resource;
    }
    if (renaming) ImGui::SetKeyboardFocusHere();
    renaming = false;
    const bool enter = inputText("##nome_objeto","Nome",renameBuffer,-FLT_MIN,
                                 ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    if (!ImGui::IsItemDeactivatedAfterEdit() && !enter) return;
    const auto first = renameBuffer.find_first_not_of(" \t\r\n"), last = renameBuffer.find_last_not_of(" \t\r\n");
    if (first == std::string::npos) {
        notify("O nome da peça não pode ficar vazio.");
        renameBuffer = o.resource;
        return;
    }
    const std::string name = renameBuffer.substr(first,last-first+1);
    renameBuffer = name;
    if (name == o.resource) return;
    draft.at(o.isNpc ? "npcs" : o.isLight ? "lights" : o.isSound ? "sounds" : "objects").at(o.id)["name"] = name;
    o.resource = renameSyncedName = name;
    listed = false;
    recordStudio();
}

void Editor::positionFields(Object& o) {
    for (const auto& f : fields) {
        const bool angle = f.unit == "deg";
        if (o.point() && f.count != 3) continue;
        if (o.loose() && !angle && f.count != 3) continue;
        ImGui::PushID(f.name.c_str());
        auto pose = o.pose;
        bool started = false, ended = false, changed = false, altered = false;
        for (uint32_t k = f.offset; k < f.offset+f.count; ++k) altered |= o.pose[k] != o.saved[k];
        bool back;
        if (f.count == 3) {
            back = label("Na casa",altered);
            ImGui::NewLine();
            changed = axes(&pose[f.offset],f.low,f.high,started,ended);
        } else {
            back = label(angle ? "Giro" : "Escala",altered);
            changed = ImGui::DragFloat("##valor",&pose[f.offset],angle ? .5f : .005f,f.low,f.high,angle ? "%.2f°" : "%.3f x",
                                       ImGuiSliderFlags_ClampOnInput) && std::isfinite(pose[f.offset]);
            started = ImGui::IsItemActivated();
            ended = ImGui::IsItemDeactivatedAfterEdit();
        }
        if (started) start = o.pose;
        if (changed) transform(o,pose);
        if (ended) finishEdit();
        if (back) {
            start = pose = o.pose;
            std::copy_n(o.saved.begin()+f.offset,f.count,pose.begin()+f.offset);
            transform(o,pose);
            finishEdit();
        }
        ImGui::PopID();
    }
}

void Editor::characterFields(Object& o, std::function<void()>& after) {
    auto& npc = draft.at("npcs").at(o.id);
    const Stored stored{npc,entry(saved,"npcs",o.id)};
    // Modelo e pose também vivem na peça da vista: a volta refaz a cena.
    auto back = [&](std::initializer_list<const char*> keys) {
        for (const char* key : keys) stored.restore(key);
        after = [this] { if (request("restore",house)) recordStudio(); else draft = checkpoint; };
    };
    const char* modelLabel = "Nenhum";
    if (!o.npcModel.empty()) {
        const auto* info = actors ? actors->findCharacter(o.npcModel) : nullptr;
        modelLabel = info ? info->name.c_str() : o.npcModel.c_str();
    }
    if (label("Modelo 3D",stored.changed("model"))) back({"model","height","radius"});
    if (ImGui::BeginCombo("##modelo_3d",modelLabel)) {
        if (ImGui::Selectable("Nenhum",o.npcModel.empty()) && !o.npcModel.empty()) {
            o.npcModel.clear();
            npc["model"] = "";
            recordStudio();
        }
        if (actors) for (const auto& info : actors->characters()) {
            const bool chosen = o.npcModel == info.id;
            if (!ImGui::Selectable(info.name.c_str(),chosen) || chosen) continue;
            o.npcModel = info.id;
            o.npcHeight = info.height;
            o.npcRadius = info.radius;
            npc["model"] = info.id;
            npc["height"] = info.height;
            npc["radius"] = info.radius;
            recordStudio();
        }
        ImGui::EndCombo();
    }
    static constexpr const char* poseNames[] = {
#define VENN_POSE(label, motion) label,
#include "poses.inc"
#undef VENN_POSE
    };
    const auto pose = npc.value("pose",std::string{});
    if (label("Pose",stored.changed("pose"))) back({"pose"});
    if (ImGui::BeginCombo("##pose_inicial",pose.empty() ? "Automática" : pose.c_str(),ImGuiComboFlags_HeightLarge)) {
        if (ImGui::Selectable("Automática",pose.empty()) && !pose.empty()) {
            npc.erase("pose");
            npc.erase("push_yaw");
            npc.erase("push_force");
            o.npcPose = ResidentMotion::Auto;
            recordStudio();
        }
        for (const char* name : poseNames) {
            const auto motion = *residentMotion(name);
            const bool usable = !actors || actors->hasPose(o.npcModel,motion);
            ImGui::BeginDisabled(!usable);
            const bool picked = ImGui::Selectable(name,pose == name);
            ImGui::EndDisabled();
            if (!usable && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Este corpo não tem esta animação.");
            if (!picked || pose == name || !usable) continue;
            npc["pose"] = name;
            npc.erase("push_yaw");
            npc.erase("push_force");
            o.npcPose = motion;
            recordStudio();
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Como ele está quando a casa abre. Um blueprint pode mudar depois. \"Caindo\" abre a cena com ele no chão.");
    if (pose == "Caindo") {
        float turn = npc.value("push_yaw",0.f);
        if (label("Direção do golpe",stored.changed("push_yaw"))) back({"push_yaw"});
        if (ImGui::DragFloat("##golpe_direcao",&turn,.5f,-180.f,180.f,"%.0f°",ImGuiSliderFlags_AlwaysClamp) && std::isfinite(turn)) {
            if (std::abs(turn) < .5f) npc.erase("push_yaw");
            else npc["push_yaw"] = std::round(double(turn));
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) recordStudio();
        float force = npc.value("push_force",0.f);
        if (label("Força do golpe",stored.changed("push_force"))) back({"push_force"});
        if (ImGui::DragFloat("##golpe_forca",&force,1.f,0.f,300.f,"%.0f N·s",ImGuiSliderFlags_AlwaysClamp) && std::isfinite(force)) {
            if (force < .5f) npc.erase("push_force");
            else npc["push_force"] = std::round(double(force));
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) recordStudio();
        if (ImGui::Button("Ver a queda")) fallReplay = o.id;
        ImGui::SetItemTooltip("Ele cai de novo a partir de pé, sem mudar nada na cena.");
    }
    float speed = npc.value("speed",NpcState::defaultSpeed);
    if (label("Ao andar",stored.changed("speed"))) back({"speed"});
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
    if (label("Voz",stored.changed("voice_actor"))) back({"voice_actor"});
    if (ImGui::BeginCombo("##voz",voice < 0 ? "Sem voz" : voiceLabel(voice).c_str())) {
        auto use = [&](int index) {
            if (index < 0) npc.erase("voice_actor");
            else npc["voice_actor"] = index;
            recordStudio();
        };
        if (ImGui::Selectable("Sem voz",voice < 0) && voice >= 0) use(-1);
        int unused = 0;
        for (const auto& [index,users] : voices) {
            if (ImGui::Selectable(voiceLabel(index).c_str(),voice == index) && voice != index) use(index);
            if (index == unused) ++unused;
        }
        if (unused < 255 && ImGui::Selectable("Nova voz")) use(unused);
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("As gravações são achadas pela voz e pelo texto da fala. Sem voz, a fala sai só na legenda.");
}

void Editor::faceFields(Object& o, std::function<void()>& after) {
    auto& npc = draft.at("npcs").at(o.id);
    const Stored stored{npc,entry(saved,"npcs",o.id)};
    auto row = [&](const char* text, const char* key) {
        if (!label(text,stored.changed(key))) return;
        stored.restore(key);
        after = [this] { recordStudio(); };
    };
    static constexpr const char* moodNames[] = {
#define VENN_MOOD(label, mood) label,
#include "moods.inc"
#undef VENN_MOOD
    };
    const auto mood = npc.value("mood",std::string(moodNames[0]));
    row("Expressão","mood");
    if (ImGui::BeginCombo("##humor",mood.c_str())) {
        for (const char* name : moodNames) {
            if (!ImGui::Selectable(name,mood == name) || mood == name) continue;
            if (name == moodNames[0]) npc.erase("mood");
            else npc["mood"] = name;
            recordStudio();
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Como está o rosto quando a casa abre. Um blueprint pode mudar depois.");
    static constexpr const char* gestureNames[] = {
#define VENN_GESTURE(label, gesture) label,
#include "gestures.inc"
#undef VENN_GESTURE
    };
    const auto gesture = npc.value("gesture",std::string(gestureNames[0]));
    row("Gesto","gesture");
    if (ImGui::BeginCombo("##gesto",gesture.c_str())) {
        for (const char* name : gestureNames) {
            if (!ImGui::Selectable(name,gesture == name) || gesture == name) continue;
            if (name == gestureNames[0]) npc.erase("gesture");
            else npc["gesture"] = name;
            recordStudio();
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("O que ele faz com as mãos. No automático, só gesticula ao falar, conforme a expressão.");
    auto drag = [&](const char* text, const char* key, float high, const char* help) {
        ImGui::PushID(key);
        row(text,key);
        float value = npc.value(key,1.f);
        if (ImGui::DragFloat("##valor",&value,high*.005f,0,high,"%.2f",ImGuiSliderFlags_AlwaysClamp) && std::isfinite(value)) {
            if (std::abs(value-1) < .005f) npc.erase(key);
            else npc[key] = std::round(double(value)*100)/100;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) recordStudio();
        ImGui::SetItemTooltip("%s",help);
        ImGui::PopID();
    };
    if (mood != moodNames[0]) drag("Intensidade","mood_amount",1,"Quanto da expressão aparece.");
    static constexpr const char* gazes[] = {"","jogador","frente"};
    int gaze = int(std::ranges::find(gazes,npc.value("gaze",std::string{}))-std::begin(gazes)) % 3;
    row("Olhar","gaze");
    if (ImGui::Combo("##olhar",&gaze,"Quem chega perto\0Segue o jogador\0Só à frente\0")) {
        if (gaze) npc["gaze"] = gazes[gaze];
        else npc.erase("gaze");
        recordStudio();
    }
    ImGui::SetItemTooltip("Aqui no editor, quem é olhado é a câmera.");
    drag("Vida do rosto","life",2,"Gestos pequenos, sobrancelha e cabeça que acompanham a voz, e a respiração. Zero deixa o rosto parado; a boca segue a fala assim mesmo.");
    drag("Luz na pele","skin",2,"Quanto a luz se espalha pela pele e atravessa orelhas e nariz.");
    drag("Brilho dos olhos","eyes",2,"O reflexo da lágrima sobre a íris.");
    drag("Luz no cabelo","hair",2,"O brilho ao longo dos fios e a luz que passa por eles.");
}

// Marcas no corpo do NPC: cada uma tem tipo, parte, lado e números; a lista inteira volta ao salvo.
void Editor::markFields(Object& o, std::function<void()>& after) {
    auto& npc = draft.at("npcs").at(o.id);
    const Stored stored{npc,entry(saved,"npcs",o.id)};
    const size_t count = npc.contains("marks") ? npc.at("marks").size() : 0;
    if (label("Marcas",stored.changed("marks"))) {
        stored.restore("marks");
        after = [this] { recordStudio(); };
        return;
    }
    ImGui::TextDisabled("%zu de %zu",count,MaxMarks);
    const auto bodies = actors->motionBodies();
    if (!std::ranges::any_of(bodies,[&](const MotionBody& body) { return body.id == o.npcModel; }))
        ImGui::TextDisabled("As marcas por parte só aparecem em corpo de gente.");
    const bool full = count >= MaxMarks;
    size_t removing = count, copying = count; // Ficam fora da lista enquanto nenhum botão foi usado.
    for (size_t i = 0; i < count; ++i) {
        Json& item = npc.at("marks").at(i);
        const auto kind = item.at("kind").get<std::string>();
        const auto part = item.at("part").get<std::string>();
        const auto side = item.at("side").get<std::string>();
        ImGui::PushID(int(i));
        const std::string title = std::to_string(i+1)+" · "+kind+" · "+part;
        if (ImGui::TreeNodeEx("marca",ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth,"%s",title.c_str())) {
            label("Tipo");
            if (ImGui::BeginCombo("##tipo",kind.c_str())) {
                for (const char* name : markKindNames)
                    if (ImGui::Selectable(name,kind == name) && kind != name) {
                        item["kind"] = name;
                        recordStudio();
                    }
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("Ferida, sangue, curativo ou sujeira: cada um tem o seu desenho.");
            label("Parte");
            if (ImGui::BeginCombo("##parte",part.c_str())) {
                for (const char* name : bodyPartNames)
                    if (ImGui::Selectable(name,part == name) && part != name) {
                        item["part"] = name;
                        recordStudio();
                    }
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("Onde no corpo a marca cai.");
            if (kind != "Curativo") {
                label("Lado");
                if (ImGui::BeginCombo("##lado",side.c_str())) {
                    for (const char* name : bodySideNames)
                        if (ImGui::Selectable(name,side == name) && side != name) {
                            item["side"] = name;
                            recordStudio();
                        }
                    ImGui::EndCombo();
                }
                ImGui::SetItemTooltip("De que lado da parte a marca aparece, com os braços ao longo do corpo.");
            }
            auto drag = [&](const char* text, const char* key, float low, float high, float scale, const char* format, const char* help) {
                ImGui::PushID(key);
                label(text);
                float value = item.at(key).get<float>()*scale;
                if (ImGui::DragFloat("##valor",&value,(high-low)*scale*.005f,low*scale,high*scale,format,ImGuiSliderFlags_AlwaysClamp) && std::isfinite(value))
                    item[key] = std::round(double(value/scale)*1000)/1000;
                if (ImGui::IsItemDeactivatedAfterEdit()) recordStudio();
                ImGui::SetItemTooltip("%s",help);
                ImGui::PopID();
            };
            drag("Altura","along",0,1,1,"%.2f","Do começo ao fim da parte: do quadril ao pescoço, do ombro ao cotovelo, do joelho ao pé.");
            drag("Raio","radius",leastMarkRadius,mostMarkRadius,100,"%.1f cm","Tamanho da marca. No curativo, metade da largura da faixa.");
            drag("Força","amount",0,1,1,"%.2f","Quanto da marca aparece.");
            if (kind == "Ferida" || kind == "Sangue") drag("Idade","age",0,1,1,"%.2f","Ferida e sangue: 0 fresco, 1 seco.");
            const float half = (ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)*.5f;
            if (act("Duplicar",full ? "Já são 8 marcas, o máximo por corpo." : "","Põe uma cópia desta marca logo depois.",half)) copying = i;
            ImGui::SameLine();
            if (act("Remover","","Tira esta marca do corpo.",half)) removing = i;
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    const bool adding = act("Adicionar marca",full ? "Já são 8 marcas, o máximo por corpo." : "",
                            "Põe uma ferida no tronco, de frente.",ImGui::GetContentRegionAvail().x);
    if (removing < count) {
        auto& list = npc.at("marks");
        list.erase(removing);
        if (list.empty()) npc.erase("marks");
        recordStudio();
    } else if (copying < count) {
        auto& list = npc.at("marks");
        const Json copy = list.at(copying);
        list.insert(list.begin()+static_cast<std::ptrdiff_t>(copying+1),copy);
        recordStudio();
    } else if (adding) {
        npc["marks"].push_back({{"kind","Ferida"},{"part","Tronco"},{"side","Frente"},{"along",.5},{"radius",.06},{"amount",1},{"age",0}});
        recordStudio();
    }
}

void Editor::motionFields(const std::string& key, const std::string& model, const char* heir, const View& view) {
    using Path = Json::json_pointer;
    const auto* now = entry(draft,"motion",key);
    const auto* was = entry(saved,"motion",key);
    Json own = now ? *now : Json::object();
    Json rest = draft.value("motion",Json::object());
    rest.erase(key);
    const Json given = actors->motionProfile(key,model,rest); // O que vale sem nada próprio.
    static const Json none;
    auto at = [](const Json& from, const Path& path) -> const Json& { return from.contains(path) ? from.at(path) : none; };
    auto value = [&](const Path& path) -> const Json& { return at(own.contains(path) ? own : given,path); };
    // Nulo volta a herdar; o que esvazia sai do rascunho.
    auto put = [&](const Path& path, Json next) {
        if (next.is_null()) {
            if (!own.contains(path)) return;
            auto& group = own.at(path.parent_pointer());
            group.erase(path.back());
            if (group.empty() && !path.parent_pointer().empty()) own.erase(path.parent_pointer().back());
        } else own[path] = std::move(next);
        if (!own.empty()) {
            draft["motion"][key] = own;
            return;
        }
        const auto table = draft.find("motion");
        if (table == draft.end()) return;
        table->erase(key);
        if (table->empty()) draft.erase(table);
    };
    auto set = [&](const Path& path, Json next) {
        const Json& inherited = at(given,path);
        const bool same = next == inherited || (next.empty() && inherited.empty());
        put(path,same ? Json{} : std::move(next));
    };
    auto back = [&](const char* text, const Path& path) {
        const Json& before = was ? at(*was,path) : none;
        if (!label(text,at(own,path) != before)) return;
        put(path,before);
        recordStudio();
    };
    const auto styles = actors->motionStyles();
    const auto tags = motion::tags();
    for (size_t t = 0; t < tags.size(); ++t) {
        const Path path = Path("/styles")/std::string(tags[t].key);
        ImGui::PushID(int(t));
        back(tags[t].text.data(),path);
        const Json chosen = value(path);
        const bool mine = own.contains(path), needed = t <= size_t(motion::Tag::Run);
        auto uses = [&](const std::string& id) { return std::ranges::find(chosen,Json(id)) != chosen.end(); };
        std::string shown;
        for (const auto& style : styles) if (uses(style.id)) shown += (shown.empty() ? "" : ", ")+style.label;
        if (shown.empty()) shown = "Nenhum";
        if (ImGui::BeginCombo("##estilos",(mine ? shown : heir+(" · "+shown)).c_str(),ImGuiComboFlags_HeightLarge)) {
            auto choose = [&](Json next) {
                set(path,std::move(next));
                recordStudio();
            };
            if (ImGui::Selectable(heir,!mine) && mine) choose({});
            if (!needed && ImGui::Selectable("Nenhum",mine && chosen.empty())) choose(Json::array());
            ImGui::Separator();
            const bool several = ImGui::GetIO().KeyCtrl;
            for (const auto& style : styles) {
                const bool used = uses(style.id);
                if (ImGui::Selectable(style.label.c_str(),used,several ? ImGuiSelectableFlags_NoAutoClosePopups : 0)) {
                    Json next = Json::array();
                    if (several) for (const auto& other : styles) {
                        if (uses(other.id) != (other.id == style.id)) next.push_back(other.id);
                    } else next.push_back(style.id);
                    if (!needed || !next.empty()) choose(std::move(next));
                }
                ImGui::SetItemTooltip("%s",style.description.c_str());
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Capturas de onde sai o movimento. Ctrl + clique soma ou tira um estilo.");
        ImGui::PopID();
    }
    auto number = [&](const Path& path) { const Json& v = value(path); return v.is_number() ? v.get<float>() : 0.f; };
    auto rounded = [](float v) { return std::round(double(v)*100)/100; };
    auto drag = [&](const char* text, const Path& path, float low, float high, const char* format, const char* hint) {
        ImGui::PushID(text);
        back(text,path);
        float v = number(path);
        if (ImGui::DragFloat("##valor",&v,.01f,low,high,format,ImGuiSliderFlags_AlwaysClamp) && std::isfinite(v)) set(path,rounded(v));
        if (ImGui::IsItemDeactivatedAfterEdit()) recordStudio();
        ImGui::SetItemTooltip("%s",hint);
        ImGui::PopID();
    };
    drag("Corre a partir de",Path("/speeds/run"),number(Path("/speeds/walk"))+.1f,8,"%.2f m/s","Abaixo desta velocidade ele anda.");
    const Path pace("/rate");
    back("Ritmo",pace);
    float limits[] = {number(pace/0),number(pace/1)};
    const float gap = px(4), width = std::floor((ImGui::GetContentRegionAvail().x-gap)/2);
    for (int i = 0; i < 2; ++i) {
        ImGui::PushID(i);
        if (i) ImGui::SameLine(0,gap);
        ImGui::SetNextItemWidth(width);
        if (ImGui::DragFloat("##ritmo",limits+i,.01f,i ? 1.f : .5f,i ? 2.f : 1.f,i ? "até %.2f x" : "de %.2f x",
                             ImGuiSliderFlags_AlwaysClamp) && std::isfinite(limits[i]))
            set(pace,{rounded(limits[0]),rounded(limits[1])});
        if (ImGui::IsItemDeactivatedAfterEdit()) recordStudio();
        ImGui::SetItemTooltip("Quanto a passada pode desacelerar ou acelerar para acompanhar o corpo.");
        ImGui::PopID();
    }
    drag("Desce ao agachar",Path("/depth"),0,.5f,"%.2f m","Quanto o corpo desce além da captura.");
    if (section("Pesos da escolha",false))
        for (const auto& weight : motion::weights())
            drag(weight.text.data(),Path("/weights")/std::string(weight.key),0,10,"%.2f",
                 "Quanto isto pesa na escolha do próximo trecho da captura.");

    ImGui::Spacing();
    auto& show = rehearsal;
    const bool on = show.running && show.id == key;
    int posture = int(show.posture);
    label("Postura");
    if (ImGui::Combo("##postura",&posture,"Normal\0Agachado\0Mancando\0Mirando\0")) {
        show.posture = Posture(posture);
        show.seconds = 0;
        show.cut = on;
    }
    if (ImGui::Button(on ? "Parar" : "Ver movimento",{-1,0})) {
        vec3 center{};
        if (!on && !entry(draft,"npcs",key) && !spawnPoint(view,center)) notify("Aponte a câmera para um piso livre.");
        else show = {key,model,center,show.posture,0,0,!on,true};
    }
    ImGui::SetItemTooltip("Ele anda, faz curva, corre, recua, vai de lado e vira, sem mudar nada na cena.");
    if (show.id == key) show.frame = ImGui::GetFrameCount();
}

void Editor::pieceInspector(View& view, std::function<void()>& after) {
    auto& o = objects[selected];
    // O blueprint pode refazer `objects`: o que vem depois dele usa cópias.
    const std::string id = o.id, room = o.room, resource = o.resource;
    const bool model = !o.isSwitch && !o.loose();
    auto show = [this] { request("show",house); };
    auto rebuild = [this] { if (request("restore",house)) recordStudio(); else draft = checkpoint; };

    nameField(o);
    ImGui::TextDisabled("%s  ·  %s",o.isSwitch ? "Interruptor" : o.isNpc ? "NPC" : o.isEmpty ? "Objeto vazio" :
                        o.isLight ? "Luz" : o.isSound ? "Som" : o.instance >= 0 ? "Modelo inserido" : "Modelo da casa",o.room.c_str());
    bool single = false;
    constexpr const char *focusText = "Focar", *copyText = "Duplicar", *backText = "Restaurar", *removeText = "Apagar";
    const float width = actionWidth({focusText,copyText,backText,removeText},single);
    if (act(focusText,"","Enquadra a peça na vista   F",width)) focus(view);
    ImGui::SameLine();
    if (act(copyText,refusal(Edit::Duplicate),"Ctrl+D",width)) after = [this] { editSelection(Edit::Duplicate); };
    if (single) ImGui::SameLine();
    if (act(backText,refusal(Edit::Restore),"Devolve a peça inteira ao que foi salvo",width)) after = [this] { editSelection(Edit::Restore); };
    ImGui::SameLine();
    redButton();
    if (act(removeText,refusal(Edit::Remove),model ? "Tira esta peça da cena; a Biblioteca mantém o modelo   Delete" :
                                                     "Tira esta peça da cena   Delete",width))
        after = [this] { editSelection(Edit::Remove); };
    ImGui::PopStyleColor(3);

    if (section("Posição")) {
        if (o.isSwitch) {
            const auto& at = o.switchBox.center;
            ImGui::Text("X %.3f m    Y %.3f m    Z %.3f m",at.x,at.y,at.z);
            ImGui::PushTextWrapPos();
            ImGui::TextDisabled("O interruptor acompanha a parede; mude-a na Planta.");
            ImGui::PopTextWrapPos();
        } else positionFields(o);
    }

    if (!o.isSwitch && !o.point() && section("Uso no jogo")) {
        constexpr struct { const char *key, *label; } categories[] = {
            {"","Nenhuma"},{"npc","NPC"},{"tv","TV"},{"amplificador","Amplificador"},{"gravador","Gravador"},
        };
        const auto* device = entry(draft,"devices",id);
        const std::string current = o.isNpc ? "npc" : device && device->is_string() ? device->get<std::string>() : "";
        const auto shown = std::ranges::find_if(categories,[&](const auto& c) { return current == c.key; });
        if (label("Função",linkChanged("devices",id))) {
            restoreLink("devices",id);
            after = rebuild;
        }
        if (ImGui::BeginCombo("##categoria",shown == std::end(categories) ? current.c_str() : shown->label)) {
            for (const auto& [key,text] : categories) {
                const bool chosen = current == key;
                // Um modelo com malha não vira NPC.
                const bool possible = std::string_view(key) != "npc" || !model;
                if (ImGui::Selectable(text,chosen,possible ? 0 : ImGuiSelectableFlags_Disabled) && !chosen) {
                    if (o.isNpc && DialoguePanel::hasDialogues(draft,id)) {
                        pendingCatId = id;
                        pendingCatTarget = key;
                        dialog = Dialog::Category;
                    } else after = [this,id,target = std::string(key)] {
                        arrange({{"op","category"},{"id",id},{"category",target}},{});
                    };
                }
                if (!possible && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("Um modelo de cenário não vira NPC. Use + Criar > Objeto vazio.");
            }
            ImGui::EndCombo();
        }
        if (o.isEmpty) {
            ImGui::PushTextWrapPos();
            ImGui::TextDisabled("A função define o que o objeto é. NPC abre o modelo 3D e as falas.");
            ImGui::PopTextWrapPos();
        }
        if (model) {
            const auto* material = entry(draft,"acoustics",id);
            if (label("Som",linkChanged("acoustics",id))) {
                restoreLink("acoustics",id);
                after = show;
            }
            if (const auto chosen = Finishes::soundMaterial(material ? *material : Json{})) {
                if (!chosen->empty()) draft["acoustics"][id] = *chosen;
                else {
                    draft.at("acoustics").erase(id);
                    if (draft.at("acoustics").empty()) draft.erase("acoustics");
                }
                after = show;
            }
            ImGui::SetItemTooltip("De que o objeto é feito para o som: o quanto ele abafa.");
        }
        if (o.instance >= 0) {
            auto& item = draft.at("instances").at(id);
            const Stored stored{item,entry(saved,"instances",id)};
            bool solid = item.at("solid"), light = item.contains("light");
            if (label("Colisão",stored.changed("solid"))) {
                stored.restore("solid");
                after = rebuild;
            }
            if (ImGui::Checkbox("##colisao",&solid)) {
                item["solid"] = solid;
                recordStudio();
            }
            // Ponto de pega: começa no centro da caixa do modelo; X, Y e Z vão a centímetros.
            if (label("Ponto de pega",stored.changed("grip"))) {
                stored.restore("grip");
                after = rebuild;
            }
            bool gripped = item.contains("grip");
            if (ImGui::Checkbox("Definir##gancho",&gripped)) {
                if (gripped) {
                    const auto& shape = mesh.studio->models[mesh.studio->instances[o.instance].model];
                    const auto centre = (shape.low+shape.high)*.5f;
                    item["grip"] = {centre.x,centre.y,centre.z};
                } else item.erase("grip");
                recordStudio();
            }
            ImGui::SetItemTooltip("Onde a mão de quem usa o objeto toca. Desligado, a mão vai ao ponto para onde a pessoa olha.");
            if (item.contains("grip")) {
                const auto& g = item.at("grip");
                float mark[3] = {g[0].get<float>(),g[1].get<float>(),g[2].get<float>()};
                bool started = false, ended = false;
                if (axes(mark,-3,3,started,ended,.01f)) item["grip"] = {mark[0],mark[1],mark[2]};
                if (ended) recordStudio();
            }
            const bool switched = stored.saved && stored.saved->contains("light") != light;
            if (label("Emitir luz",switched)) {
                stored.restore("light");
                after = rebuild;
            }
            if (ImGui::Checkbox("##luz",&light)) {
                if (light) item["light"] = {{"offset",{0,1,0}},{"power",1.2}};
                else item.erase("light");
                after = rebuild;
            }
        }
    }

    if (o.isLight && section("Luz")) {
        auto* own = ownLight(id);
        const auto* given = lightOverride(id);
        const bool direct = own && !given;
        Json settings = direct ? *own : given ? *given : Json::object();
        // Potência é obrigatória no registro próprio: restaurar volta ao valor de criação.
        const Json created{{"power",1.0}};
        if (Finishes::light(settings,direct ? created : entities.at(id),o.light != mesh.room->mainLight)) {
            if (direct) {
                if (!settings.contains("power")) settings["power"] = created.at("power");
                *own = std::move(settings);
            } else overrideLight(id,std::move(settings));
            after = show;
        }
    }

    if (o.isSound && section("Som")) {
        auto& item = draft.at("sounds").at(id);
        const Stored stored{item,entry(saved,"sounds",id)};
        bool changed = false;
        auto back = [&](const char* key, const char* text) {
            if (!label(text,stored.changed(key))) return;
            stored.restore(key);
            changed = true;
        };
        const auto current = item.at("clip").get<std::string>();
        back("clip","Som");
        if (ImGui::BeginCombo("##clipe",clips.value(current,current).c_str())) {
            for (const auto& [clip,text] : clips.items())
                if (ImGui::Selectable(text.get_ref<const std::string&>().c_str(),clip == current) && clip != current) {
                    item["clip"] = clip;
                    changed = true;
                }
            ImGui::EndCombo();
        }
        auto drag = [&](const char* key, const char* text, const char* format, float step, float low, float high) {
            ImGui::PushID(key);
            back(key,text);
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
        if (changed) after = show;
    }

    if (o.isNpc) {
        if (section("Aparência")) characterFields(o,after);
        if (actors && !o.npcModel.empty() && section("Rosto e pele")) faceFields(o,after);
        if (actors && !o.npcModel.empty() && section("Marcas no corpo")) markFields(o,after);
        if (actors && !o.npcModel.empty() && section("Movimento",false)) motionFields(id,o.npcModel,"Do personagem",view);
        if (dialoguePanel.draw(draft,id)) recordStudio();
    }

    if (model && catalog.contains(o.resource) && section("Materiais")) {
        ImGui::PushTextWrapPos();
        ImGui::TextDisabled("As cores desta peça vêm do modelo %s.",o.resource.c_str());
        ImGui::PopTextWrapPos();
        if (ImGui::Button("Ver na Biblioteca",{-1,0})) after = [this,name = o.resource] { showLibrary(name,false); };
    }

    if (!o.isEmpty && !o.point() && section("Blueprint")) blueprintSection(id);
    propertyFields(id);

    if (problems.about(id) && section("Problemas desta peça")) {
        ImGui::PushStyleColor(ImGuiCol_Text,warning);
        for (const auto& problem : problems.all()) if (problem.target == id) ImGui::TextWrapped("! %s",problem.text.c_str());
        ImGui::PopStyleColor();
    }

    if (section("Detalhes técnicos",false)) {
        ImGui::TextWrapped("%s",id.c_str());
        ImGui::TextDisabled("%s",room.c_str());
        ImGui::TextWrapped("%s",resource.c_str());
    }
}

void Editor::groupInspector(View& view, std::function<void()>& after) {
    ImGui::TextColored(amber,"%zu peças",selection.size());
    ImGui::TextDisabled("Ctrl + clique soma ou tira uma peça.");
    bool single = false;
    constexpr const char *focusText = "Focar", *copyText = "Duplicar", *removeText = "Apagar";
    const float width = actionWidth({focusText,copyText,removeText},single);
    if (act(focusText,selected < 0 ? "Escolha uma peça." : "","Enquadra a última peça escolhida   F",width)) focus(view);
    ImGui::SameLine();
    if (act(copyText,"","Duplica todas   Ctrl+D",width)) after = [this] { arrangeAll("duplicate"); };
    if (single) ImGui::SameLine();
    redButton();
    if (act(removeText,"","Tira todas da cena   Delete",width)) after = [this] { arrangeAll("remove"); };
    ImGui::PopStyleColor(3);

    if (section("Posição")) {
        std::vector<int> pieces;
        for (size_t i = 0; i < objects.size(); ++i)
            if (std::ranges::find(selection,objects[i].id) != selection.end()) pieces.push_back(int(i));
        bool started = false, ended = false, changed = false;
        label("Deslocar juntas");
        ImGui::NewLine();
        changed |= axes(&groupMove.x,-100,100,started,ended);
        auto common = [&](const char* text, float& value, float step, float low, float high, const char* format) {
            label(text);
            ImGui::PushID(text);
            changed |= ImGui::DragFloat("##valor",&value,step,low,high,format,ImGuiSliderFlags_AlwaysClamp) && std::isfinite(value);
            started |= ImGui::IsItemActivated();
            ended |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::PopID();
        };
        common("Somar giro",groupTurn,.5f,-360,360,"%+.1f°");
        common("Escalar",groupScale,.005f,.1f,10,"× %.3f");
        ImGui::PushTextWrapPos();
        ImGui::TextDisabled("Cada peça gira e escala no próprio lugar.");
        ImGui::PopTextWrapPos();
        if (started || groupStart.size() != pieces.size()) {
            groupStart.clear();
            for (int index : pieces) groupStart.push_back(objects[index].pose);
        }
        const auto scale = std::ranges::find(fields,"m",&Field::unit) == fields.end() ? fields.end() :
            std::ranges::find_if(fields,[](const Field& f) { return f.count == 1 && f.unit != "deg"; });
        if (changed) for (size_t k = 0; k < pieces.size(); ++k) {
            auto pose = groupStart[k];
            for (int axis = 0; axis < 3; ++axis) pose[axis] += groupMove[axis];
            pose[3] = std::remainder(pose[3]+groupTurn,360.f);
            pose[4] *= groupScale;
            if (scale != fields.end()) pose[4] = std::clamp(pose[4],scale->low,scale->high);
            transform(objects[pieces[k]],pose);
        }
        if (ended) {
            // Um registro por peça, todos no mesmo passo de desfazer.
            recordOccurrence(true);
            const size_t from = cursor;
            for (size_t k = 0; k < pieces.size(); ++k) {
                const auto& o = objects[pieces[k]];
                if (o.pose == groupStart[k]) continue;
                if (o.instance >= 0) storeInstance(o);
                else record({Change::Kind::Pose,{},pieces[k],groupStart[k],o.pose});
            }
            recordStudio();
            for (size_t k = from+1; k < cursor; ++k) edits[k].joined = true;
        }
        if (ended || !ImGui::IsAnyItemActive()) {
            groupStart.clear();
            groupMove = {};
            groupTurn = 0;
            groupScale = 1;
        }
    }
    ImGui::Spacing();
    if (ImGui::Button("Salvar como prefab...",{-1,0})) after = [this] { editSelection(Edit::Prefab); };
    if (section("Peças",false)) for (const auto& id : selection) ImGui::TextWrapped("%s",id.c_str());
}

void Editor::decalInspector(View& view, std::function<void()>& after) {
    ImGui::TextColored(amber,"Decalque %d",decal+1);
    ImGui::TextDisabled("Mancha projetada sobre as superfícies");
    bool single = false;
    constexpr const char *focusText = "Focar", *copyText = "Duplicar", *backText = "Restaurar", *removeText = "Apagar";
    const float width = actionWidth({focusText,copyText,backText,removeText},single);
    const auto& mark = draft.at("finishes").at(houses[house]).at("decals").at(size_t(decal));
    if (act(focusText,"","Leva a câmera até o decalque",width)) {
        const auto& p = mark.at("position");
        view.eye = vec3(p.at(0).get<float>(),p.at(1).get<float>(),p.at(2).get<float>())-
                   view.forward*std::max(.8f,mark.at("radius").get<float>()*3.f);
    }
    ImGui::SameLine();
    if (act(copyText,refusal(Edit::Duplicate),"Ctrl+D",width)) after = [this] { editSelection(Edit::Duplicate); };
    if (single) ImGui::SameLine();
    if (act(backText,refusal(Edit::Restore),"Devolve o decalque ao que foi salvo",width)) after = [this] { editSelection(Edit::Restore); };
    ImGui::SameLine();
    redButton();
    if (act(removeText,"","Delete",width)) after = [this] { editSelection(Edit::Remove); };
    ImGui::PopStyleColor(3);
    if (section("Decalque") && Finishes::decal(draft,houses[house],size_t(decal)))
        after = [this] { request("show",house); };
}

// Névoa e eco de um cômodo. O que fica igual ao padrão sai do rascunho no preparo.
void Editor::ambientSection(const View& view) {
    if (rooms.empty() || !section("Ambiente")) return;
    auto find = [&](const char* key, std::string_view value) -> const Json* {
        for (const auto& row : rooms) if (row.at(key).get_ref<const std::string&>() == value) return &row;
        return nullptr;
    };
    const Json* here = nullptr;
    if (const auto cut = element.find("/room/"); cut != std::string::npos)
        here = find("id",element.substr(0,cut)+"/"+element.substr(cut+6));
    if (!here && mesh.room)
        if (const auto* zone = mesh.room->zone(surface.layer < 0 ? view.eye : surface.point+surface.normal*.1f))
            here = find("zone",zone->name);
    if (const auto id = here ? here->at("id").get<std::string>() : std::string{}; id != ambience.seen) {
        ambience.seen = id;
        if (here) ambience.chosen = id;
    }
    const Json* room = find("id",ambience.chosen);
    label("Cômodo");
    if (ImGui::BeginCombo("##comodo",room ? room->at("name").get_ref<const std::string&>().c_str() : "Escolha um cômodo",
                          ImGuiComboFlags_HeightLarge)) {
        for (const auto& row : rooms) {
            const bool chosen = &row == room;
            if (ImGui::Selectable(row.at("name").get_ref<const std::string&>().c_str(),chosen)) ambience.chosen = row.at("id");
            if (chosen) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Acompanha a câmera e a superfície clicada. Escolha outro para ajustar de longe.");
    if (!room) return;
    const std::string id = room->at("id");
    const auto* now = entry(draft,"ambients",id);
    const auto* was = entry(saved,"ambients",id);
    Json own = now ? *now : Json::object();
    bool changed = false;
    ImGui::PushID(id.c_str());
    auto drag = [&](const char* text, const char* key, float standard, float high, const char* format, const char* help) {
        ImGui::PushID(key);
        const float before = was ? was->value(key,standard) : standard;
        float value = own.value(key,standard);
        if (label(text,value != before)) {
            own[key] = before;
            changed = true;
        }
        if (ImGui::DragFloat("##valor",&value,high*.005f,0,high,format,ImGuiSliderFlags_AlwaysClamp) && std::isfinite(value)) {
            own[key] = std::round(double(value)*100)/100;
            changed = true;
        }
        ImGui::SetItemTooltip("%s",help);
        ImGui::PopID();
    };
    constexpr RoomAir standard;
    drag("Névoa","fog",standard.fog,4,"%.2f x","Quanta névoa há no ar do cômodo, de 0 a 4. 1 é o normal; 0 deixa o ar limpo.");
    drag("Névoa baixa","low",standard.low,1,"%.2f","Onde a névoa fica, de 0 a 1. 0 espalha por toda a altura; 1 junta quase toda perto do piso.");
    drag("Luz das janelas","window",standard.window,4,"%.2f x","Quanto a luz do céu, do sol e da lua que entra pelas janelas aparece no ar, de 0 a 4. 1 é o normal; 0 desliga.");
    drag("Reverberação","reverb",standard.reverb,2,"%.2f x","Quanto o som ecoa no cômodo, de 0 a 2. 1 é o normal; 0 tira o eco.");
    drag("Desfoque","blur",standard.blur,2,"%.2f x","Quanto o fundo desfoca em conversa e foto, de 0 a 2. 1 é o normal; 0 deixa tudo nítido.\n"
         "Para ver aqui, ligue Vista > Profundidade de campo.");
    ImGui::BeginDisabled(!now);
    if (ImGui::Button("Restaurar ambiente",{-1,0})) {
        own = Json::object();
        changed = true;
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s",now ? "Volta este cômodo ao normal: névoa 1, névoa baixa 0, reverberação 1, desfoque 1 e luz das janelas 1." :
                                     "Este cômodo já está no normal.");
    ImGui::PopID();
    if (!changed) return;
    draft["ambients"][id] = std::move(own);
    request("show",house);
}

void Editor::startSection(View& view) {
    if (!section("Começo da partida",false)) return;
    const std::string id = houses[house];
    const auto* now = entry(draft,"start",id);
    const auto* was = entry(saved,"start",id);
    const bool fresh = (now && was) ? *now != *was : bool(now) != bool(was);
    const auto place = [&](Json value) {
        if (value.is_null()) {
            draft.at("start").erase(id);
            if (draft.at("start").empty()) draft.erase("start");
        } else draft["start"][id] = std::move(value);
        request("show",house);
    };
    const auto round = [](double value) { return std::round(value*100)/100; };
    const float half = std::floor((ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)*.5f);
    if (act("Usar esta vista","","O jogador começa embaixo da câmera, olhando para onde ela aponta",half)) {
        const vec3 feet = camera(view).stand()-vec3(0,standingEye,0);
        const double yaw = round(glm::degrees(std::atan2(view.forward.x,view.forward.z)));
        place({{"position",{round(feet.x),round(feet.y),round(feet.z)}},{"yaw",yaw}});
        return;
    }
    ImGui::SameLine();
    if (act("Voltar ao padrão",now ? "" : "Esta casa já usa o começo de fábrica.","Tira o começo marcado",half)) {
        place(nullptr);
        return;
    }
    if (!now) return;
    Json own = *now;
    bool changed = false;
    if (label("Posição",fresh) && was) {
        own = *was;
        changed = true;
    }
    float feet[]{own.at("position")[0].get<float>(),own.at("position")[1].get<float>(),own.at("position")[2].get<float>()};
    if (ImGui::DragFloat3("##comeco",feet,.02f,0,0,"%.2f m") && std::ranges::all_of(feet,[](float v) { return std::isfinite(v); })) {
        own["position"] = {round(feet[0]),round(feet[1]),round(feet[2])};
        changed = true;
    }
    ImGui::SetItemTooltip("Onde ficam os pés. Se houver um móvel ali, o jogo usa o ponto livre mais perto.");
    label("Direção");
    float yaw = own.at("yaw").get<float>();
    if (ImGui::DragFloat("##olhar",&yaw,1,-360,360,"%.0f°",ImGuiSliderFlags_AlwaysClamp) && std::isfinite(yaw)) {
        own["yaw"] = round(yaw);
        changed = true;
    }
    if (ImGui::Button("Ver do começo",{-1,0})) {
        const float turn = glm::radians(own.at("yaw").get<float>());
        view.eye = vec3(feet[0],feet[1]+standingEye,feet[2]);
        view.forward = {std::sin(turn),0,std::cos(turn)};
    }
    if (changed) place(std::move(own));
}

// Vida do bairro (sem rua escolhida) ou da rua escolhida: edita `draft["life"]` e refaz o Studio como as outras seções.
void Editor::lifeSection(bool street) {
    if (district.empty() || !district.contains("options")) return;
    std::string id;
    if (street) {
        const std::string& chosen = lots.chosen();
        const auto& rows = district.at("lots");
        const auto row = std::ranges::find_if(rows,[&](const Json& r) { return r.at("id") == chosen; });
        if (row == rows.end() || row->at("type") != "street") return;
        id = chosen;
    }
    static const Json nobody = Json::object();
    const Json& was = saved.contains("life") ? saved.at("life") : nobody;
    Json life = draft.contains("life") ? draft.at("life") : nobody;
    const Json& options = district.at("options").at("life");
    bool ended = false;
    const bool changed = street ? lifePanel.street(life,was,options,id,ended) : lifePanel.district(life,was,options,ended);
    if (!changed) return;
    LifePanel::trim(life,options);
    if (life.empty()) draft.erase("life");
    else draft["life"] = std::move(life);
    request("show",house);
    if (ended) recordStudio();
}

// Prévia de movimento: liga pessoas e carros na cena, vistos pela câmera. Não grava nada no bairro.
void Editor::previewSection() {
    if (!section("Prévia de movimento")) return;
    if (!renderer->room().city) {
        ImGui::TextDisabled("Dê vida ao bairro para ver gente e carros.");
        return;
    }
    ImGui::Checkbox("Ver em movimento",&motionPreview.on);
    ImGui::SetItemTooltip("Pessoas e carros do bairro andam na cena. Só a prévia; nada é gravado.");
    ImGui::BeginDisabled(!motionPreview.on);
    label("Hora");
    ImGui::SliderFloat("##hora",&motionPreview.hour,0.f,24.f,"%.1f h");
    ImGui::SetItemTooltip("Hora do dia na prévia: muda quanta gente e quantos carros há.");
    ImGui::EndDisabled();
}

// Itens do jogo: edita `draft["items"]` e refaz o Studio como a vida e os personagens.
void Editor::itemFields() {
    if (!section("Itens do jogo",false)) return;
    static const Json nobody = Json::object();
    Json items = draft.value("items",nobody);
    bool ended = false;
    if (!itemsPanel.draw(items,actors,ended)) return;
    if (items.empty()) draft.erase("items");
    else draft["items"] = std::move(items);
    request("show",house);
    if (ended) recordStudio();
}

// Ações do projeto: edita `draft["actions"]` e refaz o Studio.
void Editor::actionFields() {
    if (!section("Ações do jogador",false)) return;
    static const Json nobody = Json::object();
    Json actions = draft.value("actions",nobody);
    bool ended = false;
    if (!actionsPanel.draw(actions,ended)) return;
    if (actions.empty()) draft.erase("actions");
    else draft["actions"] = std::move(actions);
    request("show",house);
    if (ended) recordStudio();
}

// Personagens que se pode jogar nesta cena, por cima do de sempre.
void Editor::playerFields() {
    if (!section("Personagens jogáveis",false)) return;
    constexpr struct { const char *id, *text; bool counted; } gears[] = {
#define VENN_GEAR(id, text, gear) {id, text, Gear::gear >= Gear::Camera && Gear::gear <= Gear::SampleKit},
#include "gear.inc"
#undef VENN_GEAR
    };
    static const Json nobody = Json::object();
    const Json cast = draft.value("players",nobody);
    auto done = [&] {
        if (draft.contains("players") && draft.at("players").empty()) draft.erase("players");
        recordStudio();
        request("show",house);
    };
    auto named = [&](const std::string& id) { return cast.at(id).value("name",id); };
    // Só um joga; ninguém marcado, joga o de sempre.
    std::string lead;
    for (const auto& [id, row] : cast.items()) if (row.value("plays",false)) lead = id;
    auto play = [&](const std::string& id) {
        for (const auto& entry : cast.items()) draft["players"][entry.key()].erase("plays");
        if (!id.empty()) draft["players"][id]["plays"] = true;
        done();
    };
    const Playable& always = usualPlayable();
    label("Quem joga");
    if (ImGui::BeginCombo("##quem_joga",lead.empty() ? always.name.c_str() : named(lead).c_str())) {
        if (ImGui::Selectable(always.name.c_str(),lead.empty()) && !lead.empty()) play({});
        for (const auto& [id, row] : cast.items()) {
            ImGui::PushID(id.c_str());
            if (ImGui::Selectable(named(id).c_str(),id == lead) && id != lead) play(id);
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Com quem o Teste e as ocorrências deste lugar começam. Uma ocorrência pode escolher outro.");

    if (!cast.contains(player)) player = lead.empty() && !cast.empty() ? cast.begin().key() : lead;
    if (!cast.empty()) {
        label("Editar");
        if (ImGui::BeginCombo("##personagem_editado",named(player).c_str())) {
            for (const auto& [id, row] : cast.items()) {
                ImGui::PushID(id.c_str());
                if (ImGui::Selectable(named(id).c_str(),id == player)) player = id;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("O personagem mostrado abaixo.");
    }
    // O último corpo do pacote; o Novo começa com ele.
    std::string body;
    if (actors) for (const auto& info : actors->characters()) body = info.id;
    auto fresh = [&] {
        int n = 2;
        while (cast.contains("personagem-"+std::to_string(n))) ++n;
        return n;
    };
    const float third = std::floor((ImGui::GetContentRegionAvail().x-2*ImGui::GetStyle().ItemSpacing.x)/3);
    if (act("Novo",body.empty() ? "O elenco não foi carregado." : "","Cria um personagem em primeira pessoa",third)) {
        const auto number = std::to_string(fresh());
        Json carries = Json::array();
        for (const auto& gear : gears) if (std::string_view(gear.id) != "espingarda") carries.push_back(gear.id);
        player = "personagem-"+number;
        draft["players"][player] = {{"name","Personagem "+number},{"model",body},{"view","primeira"},{"eye",1.62},{"carries",carries}};
        done();
        return;
    }
    ImGui::SameLine();
    const char* none = cast.empty() ? "Crie um personagem primeiro." : "";
    if (act("Duplicar",none,"Copia o personagem mostrado",third)) {
        Json copy = cast.at(player);
        copy.erase("plays");
        copy["name"] = named(player)+" (cópia)";
        player = "personagem-"+std::to_string(fresh());
        draft["players"][player] = std::move(copy);
        done();
        return;
    }
    ImGui::SameLine();
    if (act("Apagar",none,"Tira o personagem mostrado desta cena",third)) {
        draft["players"].erase(player);
        player.clear();
        done();
        return;
    }
    if (cast.empty()) return;

    const std::string id = player;
    const Json& row = cast.at(id);
    const Json* was = saved.contains("players") && saved.at("players").contains(id) ? &saved.at("players").at(id) : nullptr;
    static const Json absent;
    auto field = [&](const Json& from, const char* key) -> const Json& { return from.contains(key) ? from.at(key) : absent; };
    auto put = [&](const char* key, Json value) { // Nulo volta ao padrão.
        Json& fields = draft["players"][id];
        if (value.is_null()) fields.erase(key);
        else fields[key] = std::move(value);
    };
    // Rótulo com o botão que volta ao valor salvo.
    auto back = [&](const char* text, const char* key) {
        const Json& before = was ? field(*was,key) : absent;
        if (label(text,was && field(row,key) != before)) { put(key,before); done(); }
    };
    ImGui::PushID(id.c_str());
    std::string name = named(id);
    back("Nome","name");
    if (inputText("##nome","Nome de quem joga",name) && !name.empty()) put("name",name);
    if (ImGui::IsItemDeactivatedAfterEdit()) done();
    ImGui::SetItemTooltip("Como este personagem aparece nas listas do editor.");

    const std::string model = row.value("model",std::string{});
    const CharacterInfo* info = actors ? actors->findCharacter(model) : nullptr;
    const bool usual = model.empty() || model == always.model; // Com o corpo de sempre.
    const bool armed = usual && always.model.empty(); // Corpo jogável do pacote: tem arma e só vista em terceira pessoa.
    auto has = [&](const char* key, std::string_view gear, bool missing) {
        const Json& list = field(row,key);
        return list.is_null() ? missing : std::ranges::any_of(list,[&](const Json& item) { return item == gear; });
    };
    auto carried = [&](std::string_view gear) { return has("carries",gear,true); };
    auto inHand = [&](std::string_view gear) { return has("starts",gear,gear == "kit_amostras"); };
    // Grava o que ele carrega e tira da mão o que deixou de carregar.
    auto carry = [&](auto&& keeps) {
        Json carries = Json::array(), starts = Json::array();
        for (const auto& gear : gears) {
            if (!keeps(std::string_view(gear.id))) continue;
            carries.push_back(gear.id);
            if (gear.counted && inHand(gear.id)) starts.push_back(gear.id);
        }
        put("carries",carries.size() == std::size(gears) ? Json{} : carries);
        put("starts",starts == Json::array({"kit_amostras"}) ? Json{} : starts);
    };
    back("Corpo","model");
    if (ImGui::BeginCombo("##corpo",usual ? always.name.c_str() : info ? info->name.c_str() : model.c_str())) {
        if (ImGui::Selectable(always.name.c_str(),usual) && !usual) {
            put("model",{});
            if (always.model.empty()) put("view",{}); // Esse corpo só tem vista em terceira pessoa.
            done();
        }
        if (actors) for (const auto& other : actors->characters())
            if (other.id != always.model && ImGui::Selectable(other.name.c_str(),other.id == model) && other.id != model) {
                put("model",other.id);
                carry([&](std::string_view gear) { return gear != "espingarda" && carried(gear); });
                done();
            }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("O modelo que aparece no jogo, nos espelhos e na sombra.");

    back("Vista","view");
    int view = row.value("view",std::string{}) == "primeira";
    ImGui::BeginDisabled(armed);
    if (ImGui::Combo("##vista",&view,"Terceira pessoa\0Primeira pessoa\0")) {
        put("view",view ? Json("primeira") : Json{});
        done();
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s",armed ? "Este corpo só tem vista em terceira pessoa." : "Se a câmera fica nos olhos ou atrás do ombro.");

    auto drag = [&](const char* text, const char* key, float standard, float low, float high, const char* unit, const char* help) {
        ImGui::PushID(key);
        back(text,key);
        float value = row.value(key,standard);
        if (ImGui::DragFloat("##valor",&value,(high-low)*.004f,low,high,unit,ImGuiSliderFlags_AlwaysClamp) && std::isfinite(value))
            put(key,std::abs(value-standard) < .005f ? Json{} : Json(std::round(double(value)*100)/100));
        if (ImGui::IsItemDeactivatedAfterEdit()) done();
        ImGui::SetItemTooltip("%s",help);
        ImGui::PopID();
    };
    const Playable standard{};
    drag("Olhos","eye",standard.eye,1.2f,2.1f,"%.2f m","Altura dos olhos em pé, a partir do piso.");
    drag("Agacha","stoop",standard.stoop,.3f,1.f,"%.2f m","Quanto os olhos descem ao agachar. Sobram ao menos 0,5 m até o piso.");
    drag("Anda","walk",standard.walk,.6f,3.f,"%.2f m/s","Velocidade ao andar.");
    drag("Corre","run",standard.run,1.5f,7.f,"%.2f m/s","Velocidade ao correr; precisa ser maior que a de andar.");
    drag("Agachado","sneak",standard.sneak,.3f,2.f,"%.2f m/s","Velocidade agachado.");
    drag("Balanço","sway",standard.sway,0.f,1.f,"%.2f","0 deixa a câmera firme; 1 é o andar inteiro. Não gira a mira.");

    back("Carrega","carries");
    ImGui::NewLine();
    const float half = ImGui::GetContentRegionAvail().x*.5f;
    // Duas colunas só se o maior nome, com a caixa e o espaçamento, cabe em meia largura; senão, uma por linha.
    auto twoColumns = [&] {
        float widest = 0;
        for (const auto& gear : gears) widest = std::max(widest,ImGui::CalcTextSize(gear.text).x);
        return widest+ImGui::GetFrameHeight()+ImGui::GetStyle().ItemInnerSpacing.x <= half-ImGui::GetStyle().ItemSpacing.x;
    };
    const bool pairs = twoColumns();
    int shown = 0;
    for (const auto& gear : gears) {
        const bool armless = !armed && std::string_view(gear.id) == "espingarda";
        if (shown++ % 2 && pairs) ImGui::SameLine(half);
        bool on = carried(gear.id) && !armless;
        ImGui::BeginDisabled(armless);
        if (ImGui::Checkbox(gear.text,&on)) {
            carry([&](std::string_view other) { return other == gear.id ? on : carried(other); });
            done();
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s",armless ? "O corpo escolhido não tem arma." : "Sem isto, ele não pega nem usa este equipamento.");
    }
    back("Já na mão","starts");
    ImGui::NewLine();
    shown = 0;
    for (const auto& gear : gears) {
        if (!gear.counted || !carried(gear.id)) continue;
        if (shown++ % 2 && pairs) ImGui::SameLine(half);
        bool on = inHand(gear.id);
        ImGui::PushID("mao");
        if (ImGui::Checkbox(gear.text,&on)) {
            Json starts = Json::array();
            for (const auto& other : gears)
                if (other.counted && carried(other.id) && (std::string_view(other.id) == gear.id ? on : inHand(other.id))) starts.push_back(other.id);
            put("starts",starts == Json::array({"kit_amostras"}) ? Json{} : starts);
            done();
        }
        ImGui::PopID();
        ImGui::SetItemTooltip("Começa com uma unidade; o resto fica na caçamba.");
    }
    ImGui::PopID();
}

// Procedimentos de socorro: só o que a cena muda fica no rascunho.
void Editor::treatmentFields() {
    if (!section("Socorro ao jogador",false)) return;
    Json own = draft.value("treatments",Json::object());
    bool ended = false;
    if (treatments.draw(own,ended)) {
        if (own.empty()) draft.erase("treatments");
        else draft["treatments"] = std::move(own);
        request("show",house);
    }
    if (ended) recordStudio();
}

void Editor::creaturesSection(const View& view) {
    const std::string_view home = area() ? std::string_view{} : houses[house];
    if (!creaturesPanel(draft,saved,creatures.listing(),view,home,!district.empty())) return;
    if (draft.contains("creatures") && draft.at("creatures").empty()) draft.erase("creatures");
    recordStudio();
    request("show",house);
}

void Editor::houseInspector(View& view) {
    if (area()) {
        reshape(lots.properties(district));
        ambientSection(view);
        creaturesSection(view);
        lifeSection(false);
        previewSection();
        return;
    }
    if (ruleInspector()) return;
    ImGui::TextColored(amber,"Casa %s",houses[house].c_str());
    ImGui::PushTextWrapPos();
    ImGui::TextDisabled("Clique numa peça ou superfície para ver os campos dela.");
    ImGui::PopTextWrapPos();
    if (section("Criar aqui")) {
        constexpr struct { const char *text, *op; bool stain; } items[] = {
            {"Objeto vazio","create_object",false},{"Luz","create_light",false},{"Som","create_sound",false},
            {"Decalque","create_decal",true},{"Mancha de água","create_water",true},{"Mancha de sangue","create_blood",true},
        };
        const float half = std::floor((ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)*.5f);
        const char* chosen = nullptr;
        for (size_t i = 0; i < std::size(items); ++i) {
            if (i % 2) ImGui::SameLine();
            const bool full = items[i].stain && Finishes::decalCount(draft,houses[house]) >= Finishes::decalLimit;
            if (act(items[i].text,full ? "Esta casa já tem 8 decalques." : "","Cria no centro da vista",half)) chosen = items[i].op;
        }
        if (chosen) {
            create(chosen,view);
            return;
        }
    }
    startSection(view);
    rulesSection();
    treatmentFields();
    ambientSection(view);
    bool changed = false;
    if (section("Exterior")) changed |= Finishes::exterior(draft,houses[house]);
    if (section("Distâncias")) changed |= Finishes::reach(draft,houses[house]);
    playerFields();
    itemFields();
    actionFields();
    creaturesSection(view);
    if (changed) request("show",house);
    if (actors && section("Movimento dos personagens",false)) {
        const auto bodies = actors->motionBodies();
        auto body = std::ranges::find(bodies,mover,&MotionBody::id);
        if (body == bodies.end()) body = bodies.begin();
        if (body == bodies.end()) return;
        label("Personagem");
        if (ImGui::BeginCombo("##personagem",body->name.data())) {
            for (auto other = bodies.begin(); other != bodies.end(); ++other)
                if (ImGui::Selectable(other->name.data(),other == body)) mover = other->id;
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Vale para todos com este corpo, em todas as casas deste lugar.");
        const std::string key(body->id);
        ImGui::PushID(key.c_str());
        motionFields(key,key,"Padrão",view);
        ImGui::PopID();
    }
}

void Editor::inspector(View& view) {
    if (workspace.inspector.size.x <= 0) return;
    ImGui::SetNextWindowPos(workspace.inspector.at);
    ImGui::SetNextWindowSize(workspace.inspector.size);
    ImGui::Begin("##inspetor",nullptr,fixed & ~ImGuiWindowFlags_NoScrollbar);
    std::function<void()> after;
    // Cada seleção tem o próprio estado: um campo aberto não passa para a peça seguinte.
    const std::string key = selected >= 0 ? objects[selected].id : decal >= 0 ? "decalque"+std::to_string(decal) : "";
    ImGui::PushID(key.c_str());
    ImGui::BeginDisabled(dragging);
    if (selection.size() > 1) groupInspector(view,after);
    else if (selected >= 0) pieceInspector(view,after);
    else if (decal >= 0) decalInspector(view,after);
    else if (surface.layer >= 0 || !element.empty()) {
        surfaceInspector();
        ambientSection(view);
    }
    else if (!occurrences.selection().empty()) {
        static const Json nobody = Json::object();
        occurrences.players(draft.contains("players") ? draft.at("players") : nobody);
        occurrences.rules(draft.contains("rules") ? draft.at("rules") : nobody,draft.at("bindings"));
        perform(occurrences.inspector(camera(view)));
    }
    else if (lots.active()) {
        reshape(lots.properties(district));
        lifeSection(true);
    }
    else if (!itemInspector()) houseInspector(view);
    ImGui::EndDisabled();
    ImGui::PopID();
    ImGui::End();
    if (after) after();
}
} // namespace venn
