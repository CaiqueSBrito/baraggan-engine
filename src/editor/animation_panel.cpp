#include "animation_panel.hpp"
#include "../platform/text_input.hpp"
#include "../ui/editor_ui.hpp"
#ifdef VIGILIA_DEVELOPMENT
#include "../actors/actors.hpp"
#include "../gameplay/exploration.hpp"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>

namespace venn {
namespace {
using Json = nlohmann::json;
using ui::px;

Json action(Json request) {
    return {{"op","animation"},{"request",std::move(request)}};
}

const std::string& str(const Json& row, const char* key) {
    return row.at(key).get_ref<const std::string&>();
}

bool textField(const char* label, Json& row, const char* key) {
    auto& value = row[key];
    if (value.is_null()) value = "";
    return inputText(label,"",value.get_ref<std::string&>(),px(200));
}

bool number(const char* label, double& value) {
    ImGui::SetNextItemWidth(px(92));
    return ImGui::InputDouble(label,&value,0,0,"%.3f");
}

bool flag(const char* label, Json& row, const char* key) {
    bool value = row.at(key).get<bool>();
    if (!ImGui::Checkbox(label,&value)) return false;
    row[key] = value;
    return true;
}

bool creditFields(Json& credits) {
    bool changed = textField("Autor",credits,"autor");
    changed |= textField("Licença",credits,"licenca");
    changed |= textField("URL",credits,"url");
    changed |= textField("Notas",credits,"notas");
    return changed;
}
} // namespace

void AnimationPanel::Thumbnail::clear() {
    points.clear();
    rotations.clear();
    rest.clear();
    restRotations.clear();
    mesh.clear();
    showRest = showMesh = false;
}

void AnimationPanel::Thumbnail::load(const Json& preview) {
    clear();
    parents = preview.at("parents").get<std::vector<int>>();
    names = preview.at("names").get<std::vector<std::string>>();
    duration = preview.at("duration").get<double>();
    loop = preview.at("loop").get<bool>();
    began = ImGui::GetTime();
    glm::vec3 low{std::numeric_limits<float>::max()}, high{-low};
    const auto readPoints = [&](const Json& frame, auto& target) {
        for (const auto& joint : frame) {
            const glm::vec3 p{joint[0].get<float>(),joint[1].get<float>(),joint[2].get<float>()};
            low = glm::min(low,p);
            high = glm::max(high,p);
            target.push_back(p);
        }
    };
    const auto readRotations = [](const Json& frame, auto& target) {
        for (const auto& q : frame)
            target.emplace_back(q[3].get<float>(),q[0].get<float>(),q[1].get<float>(),q[2].get<float>());
    };
    const auto& frames = preview.at("frames");
    points.reserve(frames.size()*parents.size());
    for (const auto& frame : frames) readPoints(frame,points);
    if (preview.contains("rotations")) {
        rotations.reserve(points.size());
        for (const auto& frame : preview.at("rotations")) readRotations(frame,rotations);
        readPoints(preview.at("rest"),rest);
        readRotations(preview.at("rest_rotations"),restRotations);
    }
    if (preview.contains("mesh")) {
        const auto& surface = preview.at("mesh");
        meshFrame = surface.at("frame").get<int>();
        readPoints(surface.at("positions"),mesh);
        showMesh = recookMesh = !mesh.empty();
    }
    if (!points.empty()) {
        center = .5f*(low+high);
        extent = std::max(glm::length(high-low),.001f);
    }
}

void AnimationPanel::Thumbnail::draw(const std::string& focused) {
    if (points.empty()) return;
    if (ImGui::Button("Reproduzir")) { began = ImGui::GetTime(); showMesh = showRest = false; }
    if (!rest.empty() && !showMesh) {
        ImGui::SameLine();
        ImGui::Checkbox("Repouso",&showRest);
    }
    if (!rotations.empty()) {
        ImGui::SameLine();
        ImGui::Checkbox("Eixos",&showAxes);
    }
    if (!mesh.empty()) {
        ImGui::SameLine();
        ImGui::Checkbox("Malha",&showMesh);
    }
    const auto at = ImGui::GetCursorScreenPos();
    const ImVec2 size{std::min(px(350),ImGui::GetContentRegionAvail().x),px(140)};
    if (size.x <= 0) return;
    const ImVec2 end{at.x+size.x,at.y+size.y};
    ImGui::InvisibleButton("##girar_animacao",size);
    ImGui::SetItemTooltip("Arraste para girar o esqueleto.");
    if (ImGui::IsItemActive()) {
        const auto delta = ImGui::GetIO().MouseDelta;
        if (delta.x != 0.f || delta.y != 0.f) {
            yaw += delta.x*.012f;
            pitch = std::clamp(pitch+delta.y*.012f,-1.5f,1.5f);
            recookMesh = true;
        }
    }

    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    const auto view = [&](glm::vec3 p) {
        p -= center;
        const float z = cy*p.z-sy*p.x;
        return glm::vec3{cy*p.x+sy*p.z,cp*p.y-sp*z,sp*p.y+cp*z};
    };
    const ImVec2 eye{at.x+size.x*.5f,at.y+size.y*.5f};
    const float scale = .91f*std::min(size.x,size.y)/extent;
    const auto screen = [&](glm::vec3 p) { return ImVec2{eye.x+p.x*scale,eye.y-p.y*scale}; };

    auto& draw = *ImGui::GetWindowDrawList();
    draw.AddRectFilled(at,end,ImGui::GetColorU32(ImGuiCol_FrameBg),px(4));
    draw.PushClipRect(at,end,true);
    const std::size_t count = points.size()/parents.size();
    const double phase = duration > 0 ? (ImGui::GetTime()-began)/duration : 0.;
    const double progress = loop ? std::fmod(phase,1.) : std::min(phase,1.);
    const int frame = showMesh ? meshFrame : showRest ? -1 : int(std::lround(progress*double(count-1)));
    const auto offset = frame < 0 ? 0 : std::size_t(frame)*parents.size();
    const glm::vec3* pose = frame < 0 ? rest.data() : points.data()+offset;
    const glm::quat* orientation = nullptr;
    if (frame < 0 && !restRotations.empty()) orientation = restRotations.data();
    if (frame >= 0 && !rotations.empty()) orientation = rotations.data()+offset;
    if (showMesh) {
        if (recookMesh) {
            projected.resize(mesh.size());
            order.clear();
            order.reserve(mesh.size()/3);
            for (std::size_t i = 0; i < mesh.size(); ++i) projected[i] = view(mesh[i]);
            for (std::size_t i = 0; i < mesh.size(); i += 3) {
                const auto a = projected[i], b = projected[i+1], c = projected[i+2];
                const auto normal = glm::cross(b-a,c-a);
                const float length = glm::length(normal);
                if (length > 0.f) order.push_back({a.z+b.z+c.z,.32f+.52f*std::abs(normal.z)/length,i});
            }
            std::ranges::sort(order,{},&Face::depth);
            recookMesh = false;
        }
        const auto base = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        for (const auto& face : order) {
            const std::size_t i = face.first;
            const ImVec4 ink{base.x*face.shade,base.y*face.shade,base.z*face.shade,base.w};
            draw.AddTriangleFilled(screen(projected[i]),screen(projected[i+1]),screen(projected[i+2]),ImGui::GetColorU32(ink));
        }
    }
    const auto color = ImGui::GetColorU32(ImGuiCol_Text);
    const auto mark = ImGui::GetColorU32(ImGuiCol_CheckMark);
    for (std::size_t i = 0; i < parents.size(); ++i) {
        const auto joint = screen(view(pose[i]));
        if (parents[i] >= 0) draw.AddLine(joint,screen(view(pose[parents[i]])),color,px(1.5f));
        draw.AddCircleFilled(joint,px(2.2f),mark);
        if (orientation && ((showAxes && focused.empty()) || names[i] == focused)) {
            constexpr glm::vec3 directions[] = {{1,0,0},{0,1,0},{0,0,1}};
            constexpr ImU32 tint[] = {IM_COL32(220,108,100,255),IM_COL32(121,204,145,255),IM_COL32(107,169,236,255)};
            for (int axis = 0; axis < 3; ++axis) {
                const auto tip = pose[i]+orientation[i]*directions[axis]*(extent*.065f);
                draw.AddLine(joint,screen(view(tip)),tint[axis],px(1.7f));
            }
        }
    }
    draw.PopClipRect();
}

Json AnimationPanel::inspect(std::string file) const {
    return {{"op","inspect"},{"file",std::move(file)}};
}

Json AnimationPanel::reimport(std::string file) const {
    return {{"op","reimport"},{"source",reimportSource},{"file",std::move(file)}};
}

void AnimationPanel::refuse(const Json& request, std::string message) {
    if (str(request,"op") == "retarget" && request.contains("character")) {
        bodyTrialError = "Não foi possível ensaiar "+str(request,"clip")+" em "+str(request,"character")+": "+message;
        bodyTrialReveal = true;
        return;
    }
    notice = std::move(message);
}

void AnimationPanel::select(const Json& clip) {
    draft = clip;
    selected = str(clip,"id");
    retarget.selectSource(str(clip,"source"));
    retargetFrames = 0;
    previewBody.clear();
    markers = clip.at("markers");
    trimmed = !clip.at("trim").is_null();
    first = trimmed ? clip.at("trim")[0].get<double>() : 0.;
    last = trimmed ? clip.at("trim")[1].get<double>() : clip.at("length").get<double>();
    credits = shelf.at("sources").at(str(clip,"source")).at("credits");
    clipDirty = creditDirty = false;
    thumb.clear();
}

void AnimationPanel::reply(const Json& request, Json result) {
    const auto& op = str(request,"op");
    if (op == "retarget" && request.contains("character")) {
        bodyTrial.load(result.at("preview"));
        bodyTrialSummary = str(result,"character_name")+" ("+str(result,"character")+") · "+str(result,"clip")
            +"\nCorpo: "+str(result,"body")+" · Perfil: "
            +(result.at("profile").is_null() ? "sugestão validada" : str(result,"profile"));
        bodyTrialError.clear();
        bodyTrialReveal = true;
        return;
    }
    notice.clear();
    if (op == "inspect") {
        inspection = std::move(result);
        sourceFile = str(request,"file");
        include.clear();
        const auto& linked = inspection.at("linked");
        for (const auto& clip : inspection.at("clips"))
            include.push_back(clip.at("problem").is_null() && std::ranges::find(linked,clip.at("name")) == linked.end());
        importCategory.clear();
        credits = Json::object();
        if (const auto& copyright = str(inspection,"copyright"); !copyright.empty()) credits["notas"] = copyright;
        asking = true;
        return;
    }
    if (op == "preview" || op == "retarget") {
        const auto& preview = result.at("preview");
        thumb.load(preview);
        retargetFrames = op == "retarget" ? int(preview.at("frames").size()) : 0;
        previewBody = op == "retarget" ? str(request,"body") : std::string{};
        return;
    }
    if (op == "bodies" || op == "suggest" || op == "check" || op == "profile-show") {
        retarget.reply(request,result);
        return;
    }
    if (op == "profile-save") retarget.reply(request,result);
    if (op == "undo") retarget.selectSource("");
    if (op == "verify") {
        if (result.at("ok").get<bool>()) notice = "Fontes de animação conferidas.";
        else for (const auto& problem : result.at("problems")) {
            if (!notice.empty()) notice += '\n';
            notice += str(problem,"cause")+' '+str(problem,"fix");
        }
        return;
    }
    if (op == "import" || op == "reimport") asking = false;
    shelf = std::move(result);
    const auto& clips = shelf.at("clips");
    const auto iter = std::ranges::find_if(clips,[&](const Json& clip) { return clip.at("id") == selected; });
    if (iter != clips.end()) {
        if (op == "credits") creditDirty = false;
        else select(*iter);
    } else {
        selected.clear();
        draft = nullptr;
        thumb.clear();
        retargetFrames = 0;
        previewBody.clear();
    }
}

Json AnimationPanel::importForm() {
    ImGui::TextWrapped("%s",sourceFile.c_str());
    if (ImGui::Button("Cancelar importação")) {
        asking = false;
        if (!draft.is_null()) select(draft);
        return {};
    }
    const bool known = inspection.at("imported_as").is_string();
    if (!known) {
        inputText("Categoria","Ex.: gestos",importCategory,px(200));
        if (ImGui::TreeNode("Créditos da fonte")) {
            creditFields(credits);
            ImGui::TreePop();
        }
    }
    if (ImGui::TreeNode("Esqueletos da fonte")) {
        const auto& skeletons = inspection.at("skeletons");
        if (skeletons.empty()) ImGui::TextDisabled("A fonte não declara um skin.");
        for (const auto& skeleton : skeletons) {
            ImGui::TextUnformatted(str(skeleton,"name").c_str());
            for (const auto& bone : skeleton.at("bones")) {
                const auto& parent = bone.at("parent");
                if (parent.is_string()) ImGui::BulletText("%s  ←  %s",str(bone,"name").c_str(),
                                                         parent.get_ref<const std::string&>().c_str());
                else ImGui::BulletText("%s",str(bone,"name").c_str());
            }
        }
        ImGui::TreePop();
    }
    for (const auto& warning : inspection.at("warnings")) ImGui::TextWrapped("%s",warning.get_ref<const std::string&>().c_str());
    const auto& linked = inspection.at("linked");
    for (std::size_t i = 0; i < include.size(); ++i) {
        const auto& clip = inspection.at("clips")[i];
        const bool present = std::ranges::find(linked,clip.at("name")) != linked.end();
        ImGui::PushID(static_cast<int>(i));
        bool checked = include[i];
        const auto& problem = clip.at("problem");
        ImGui::BeginDisabled(present || !problem.is_null());
        if (ImGui::Checkbox("##incluir",&checked)) include[i] = checked;
        ImGui::SameLine();
        ImGui::Text("%s  ·  %.2f s",str(clip,"name").c_str(),clip.at("length").get<double>());
        ImGui::EndDisabled();
        if (present) ImGui::TextDisabled("Já importado");
        else if (problem.is_string()) ImGui::TextWrapped("%s",problem.get_ref<const std::string&>().c_str());
        ImGui::PopID();
    }
    ImGui::BeginDisabled(std::ranges::none_of(include,[](unsigned char value) { return value != 0; }));
    const bool submit = ui::primary(known ? "Adicionar clipes à fonte" : "Importar clipes selecionados");
    ImGui::EndDisabled();
    if (submit) {
        Json selectedClips = Json::array();
        for (std::size_t i = 0; i < include.size(); ++i)
            if (include[i]) selectedClips.push_back(inspection.at("clips")[i].at("name"));
        if (known) {
            return action({{"op","reimport"},{"source",inspection.at("imported_as")},{"file",sourceFile},
                           {"add",std::move(selectedClips)}});
        }
        return action({{"op","import"},{"file",sourceFile},{"clips",std::move(selectedClips)},
                       {"category",importCategory},{"credits",credits}});
    }
    return {};
}

Json AnimationPanel::clipAction(const char* op) const {
    return action({{"op",op},{"id",selected},{"name",draft.at("name")},{"category",draft.at("category")},
                   {"speed",draft.at("speed")},{"reverse",draft.at("reverse")},{"loop",draft.at("loop")},
                   {"root_motion",draft.at("root_motion")},{"markers",markers},
                   {"trim",trimmed ? Json::array({first,last}) : Json(nullptr)}});
}

Json AnimationPanel::clipForm() {
    if (!previewBody.empty()) ImGui::TextWrapped("Prévia no corpo: %s",previewBody.c_str());
    thumb.draw(retarget.focusedBone());
    const auto& source = shelf.at("sources").at(str(draft,"source"));
    const double length = draft.at("length").get<double>();
    ImGui::Text("%.2f s na fonte",length);
    ImGui::TextWrapped("%s",str(source,"file").c_str());
    clipDirty |= textField("Nome",draft,"name");
    clipDirty |= textField("Categoria",draft,"category");
    clipDirty |= ImGui::Checkbox("Recortar",&trimmed);
    if (trimmed) {
        clipDirty |= number("Início (s)",first);
        clipDirty |= number("Fim (s)",last);
    }
    double speed = draft.at("speed").get<double>();
    if (number("Velocidade (×)",speed)) {
        draft["speed"] = speed;
        clipDirty = true;
    }
    clipDirty |= flag("Inverter",draft,"reverse");
    ImGui::SameLine();
    clipDirty |= flag("Repetir",draft,"loop");
    ImGui::SameLine();
    clipDirty |= flag("Movimento da raiz",draft,"root_motion");
    if (ImGui::Button("Ensaiar clipe")) return clipAction("preview");
    ImGui::SameLine();
    ImGui::BeginDisabled(!clipDirty);
    const bool save = ui::primary("Salvar ajustes");
    ImGui::EndDisabled();
    if (save) return clipAction("set");
    if (ImGui::TreeNode("Marcadores")) {
        for (std::size_t i = 0; i < markers.size(); ++i) {
            auto& marker = markers[i];
            ImGui::PushID(static_cast<int>(i));
            clipDirty |= textField("Nome",marker,"name");
            double time = marker.at("time").get<double>();
            if (number("Tempo na fonte (s)",time)) {
                marker["time"] = time;
                clipDirty = true;
            }
            ImGui::SameLine();
            const bool remove = ImGui::Button("Remover marcador");
            ImGui::PopID();
            if (remove) {
                markers.erase(i);
                clipDirty = true;
                break;
            }
        }
        if (ImGui::Button("Adicionar marcador")) {
            markers.push_back({{"name",""},{"time",trimmed ? first : 0.}});
            clipDirty = true;
        }
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Experimentar em outro corpo")) {
        auto request = retarget.draw(draft,shelf.at("profiles"),retargetFrames);
        ImGui::TreePop();
        if (!request.is_null()) return action(std::move(request));
    }
    Json result;
    if (ImGui::TreeNode("Fonte e créditos")) {
        ImGui::TextWrapped("Origem: %s",str(source,"origin").c_str());
        creditDirty |= creditFields(credits);
        ImGui::BeginDisabled(!creditDirty);
        const bool saveCredits = ImGui::Button("Salvar créditos");
        ImGui::EndDisabled();
        if (saveCredits) result = action({{"op","credits"},{"source",draft.at("source")},{"credits",credits}});
        if (ImGui::Button("Reimportar origem")) result = action({{"op","reimport"},{"source",draft.at("source")}});
        if (ImGui::Button("Escolher outra versão")) {
            reimportSource = str(draft,"source");
            result = {{"op","animation_pick"},{"target","animation_reimport"}};
        }
        ImGui::TreePop();
    }
    return result;
}

Json AnimationPanel::listAction() const {
    return action({{"op","list"},{"search",search},{"category",category}});
}

void AnimationPanel::drawBodyTrial() {
    if (bodyTrialSummary.empty() && bodyTrialError.empty()) return;
    if (std::exchange(bodyTrialReveal,false)) ImGui::SetNextItemOpen(true);
    if (ImGui::TreeNode("Ensaio no personagem")) {
        if (!bodyTrialError.empty()) ImGui::TextWrapped("%s",bodyTrialError.c_str());
        if (!bodyTrialSummary.empty()) {
            ImGui::TextWrapped("%s",bodyTrialSummary.c_str());
            bodyTrial.draw({});
        }
        ImGui::TreePop();
    }
}

Json AnimationPanel::draw() {
    // Um ajuste em edição não é trocado pela leitura.
    if ((shelf.is_null() && notice.empty()) || (outdated && !asking && !clipDirty && !creditDirty)) {
        outdated = false;
        return listAction();
    }
    if (!notice.empty()) ImGui::TextWrapped("%s",notice.c_str());
    if (asking) return importForm();
    bool searchNow = inputText("##busca_clipe","Buscar clipe",search,px(148),ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(px(148));
    if (!shelf.is_null() && ImGui::BeginCombo("##categoria_clipe",category.empty() ? "Todas as categorias" : category.c_str())) {
        if (ImGui::Selectable("Todas as categorias",category.empty())) {
            category.clear();
            searchNow = true;
        }
        for (const auto& item : shelf.at("categories")) {
            const auto& name = item.get_ref<const std::string&>();
            if (ImGui::Selectable(name.c_str(),name == category)) {
                category = name;
                searchNow = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Buscar") || searchNow) return listAction();
    if (ImGui::Button("Importar animações")) return {{"op","animation_pick"},{"target","animation"}};
    ImGui::SameLine();
    if (ImGui::Button("Verificar fontes")) return action({{"op","verify"}});
    if (shelf.is_null()) return {};
    ImGui::SameLine();
    ImGui::BeginDisabled(!shelf.at("can_undo").get<bool>());
    const bool undo = ImGui::Button("Desfazer");
    ImGui::EndDisabled();
    if (undo) return action({{"op","undo"}});
    const auto& clips = shelf.at("clips");
    if (clips.empty()) {
        ImGui::TextDisabled("Nenhum clipe nesta busca.");
        drawBodyTrial();
        return {};
    }
    Json chosen;
    if (ImGui::BeginChild("##clipes",{std::min(px(214),ImGui::GetContentRegionAvail().x*.47f),0},ImGuiChildFlags_Borders)) {
        for (const auto& clip : clips) {
            const auto& id = str(clip,"id");
            ImGui::PushID(id.c_str());
            if (ImGui::Selectable("##clipe",id == selected,0,{0,ImGui::GetTextLineHeightWithSpacing()*2})) {
                select(clip);
                chosen = action({{"op","preview"},{"id",id}});
            }
            if (ImGui::BeginDragDropSource()) { // Envia o clipe ao grafo ou ao cartão de personagem.
                ImGui::SetDragDropPayload("VENN_CLIP",id.c_str(),id.size()+1);
                ImGui::TextUnformatted(str(clip,"name").c_str());
                ImGui::TextDisabled("Solte no grafo ou mantenha sobre Personagens.");
                ImGui::EndDragDropSource();
            }
            const ImVec2 p = ImGui::GetItemRectMin();
            auto& draw = *ImGui::GetWindowDrawList();
            draw.AddText(p,ImGui::GetColorU32(ImGuiCol_Text),str(clip,"name").c_str());
            char timing[64];
            std::snprintf(timing,sizeof(timing),"%.2f s%s",clip.at("duration").get<double>(),
                          clip.at("loop").get<bool>() ? " · Repetir" : "");
            draw.AddText({p.x,p.y+ImGui::GetTextLineHeightWithSpacing()},ImGui::GetColorU32(ImGuiCol_TextDisabled),timing);
            const auto& group = str(clip,"category");
            if (!group.empty()) ImGui::SetItemTooltip("%s",group.c_str());
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    if (!chosen.is_null()) return chosen;
    ImGui::SameLine();
    Json result;
    if (ImGui::BeginChild("##detalhes")) {
        drawBodyTrial();
        if (!draft.is_null()) result = clipForm();
        else ImGui::TextDisabled("Selecione um clipe para ensaiar.");
    }
    ImGui::EndChild();
    return result;
}
#ifdef VIGILIA_DEVELOPMENT
Json inspectNpcAnimation(const Exploration* player, const Actors* actors,
                         std::span<const PlacedActor> npcs, std::string_view npc) {
    const std::string id(npc);
    if (!player) return {{"ok",false},{"npc",id},{"error","Nenhuma partida em execução."}};
    if (npc.empty() || std::ranges::find(npcs,npc,&PlacedActor::id) == npcs.end())
        return {{"ok",false},{"npc",id},{"error","NPC inexistente: " + id}};

    Json result = {{"controller",nullptr},{"parameters",Json::object()},{"states",Json::array()},
                   {"transition",nullptr},{"layers",Json::array()},{"events",Json::array()}};
    if (const auto* controller = player->controller(npc)) result = controller->inspect();
    result.update({{"ok",true},{"npc",id},{"pose",nullptr},{"contacts",nullptr},{"ik",nullptr}});
    const auto motion = actors ? actors->motionDebug(npc,true) : std::nullopt;
    result["pose_status"] = !motion ? "absent" : !motion->poseEvaluated ? "reused" : "evaluated";
    if (motion && motion->poseEvaluated) {
        Json matching = nullptr;
        if (motion->clip != ~0u)
            matching = {{"clip",motion->clip},{"frame",motion->frame},{"style",std::string(motion->style)},
                        {"mirrored",motion->mirrored},{"gait",motion->gait},{"rate",motion->rate}};
        result["pose"] = {{"feet",{motion->feet.x,motion->feet.y,motion->feet.z}},
                          {"yaw",motion->yaw},{"motion_matching",std::move(matching)}};
        const auto foot = [&](std::size_t side) -> Json {
            return {{"weight",motion->footContact[side]},{"held",motion->footHeld[side]},
                    {"stepping",motion->footStepping[side]}};
        };
        result["contacts"] = {{"left",foot(0)},{"right",foot(1)}};
        result["ik"] = {{"feet",{{"active",motion->footIk},{"weight",motion->footing},{"sink",motion->sink}}}};
    }
    return result;
}

void drawAnimationInspection(const Exploration& player, const Actors* actors,
                             std::span<const PlacedActor> npcs, bool left, float top, float bottom) {
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float inset = std::min(px(24),screen.x*.1f);
    const float width = std::min(px(370),screen.x*.39f);
    const float height = std::min(px(420),bottom-top);
    if (width <= 0 || height <= 0) return;
    ImGui::SetNextWindowPos({left ? inset : screen.x-inset,top},ImGuiCond_Always,{left ? 0.f : 1.f,0.f});
    ImGui::SetNextWindowSize({width,height},ImGuiCond_Always);
    ImGui::SetNextWindowCollapsed(true,ImGuiCond_Once);
    constexpr auto flags = ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                           ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing |
                           ImGuiWindowFlags_NoBringToFrontOnFocus;
    if (!ImGui::Begin("Animação em execução",nullptr,flags)) {
        ImGui::End();
        return;
    }
    if (npcs.empty()) {
        ImGui::TextUnformatted("Nenhum NPC neste lugar.");
        ImGui::End();
        return;
    }

    static std::string selected;
    if (selected.empty()) selected = npcs.front().id;
    Json snapshot = inspectNpcAnimation(&player,actors,npcs,selected);
    if (!snapshot.at("ok").get<bool>()) {
        selected = npcs.front().id;
        snapshot = inspectNpcAnimation(&player,actors,npcs,selected);
    }
    if (ImGui::BeginCombo("NPC",selected.c_str())) {
        for (const auto& npc : npcs) {
            const bool current = npc.id == selected;
            if (ImGui::Selectable(npc.id.c_str(),current) && !current) {
                selected = npc.id;
                snapshot = inspectNpcAnimation(&player,actors,npcs,selected);
            }
            if (current) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    const auto show = [](const Json& object, const char* key, const char* label) {
        const auto it = object.find(key);
        if (it == object.end() || it->is_null()) return;
        const std::string value = it->is_string() ? it->get<std::string>() : it->dump();
        ImGui::TextWrapped("%s: %s",label,value.c_str());
    };
    if (snapshot.at("controller").is_null()) ImGui::TextUnformatted("Sem controlador — movimento nativo");
    else show(snapshot,"controller","Controlador");

    if (ImGui::CollapsingHeader("Estados")) {
        for (const auto& state : snapshot.at("states")) {
            show(state,"id","ID");
            show(state,"active","Ativo");
            show(state,"execution","Execução");
            show(state,"weight","Peso");
            show(state,"seconds","Segundos");
            show(state,"phase","Fase");
            show(state,"sources","Fontes");
            ImGui::Separator();
        }
    }
    if (ImGui::CollapsingHeader("Transição")) {
        const auto& transition = snapshot.at("transition");
        if (!transition.is_null()) {
            show(transition,"from","De");
            show(transition,"to","Para");
            show(transition,"progress","Progresso linear");
            show(transition,"curve","Curva");
            show(transition,"weight","Peso");
        }
    }
    if (ImGui::CollapsingHeader("Camadas")) {
        for (const auto& layer : snapshot.at("layers")) {
            show(layer,"id","ID");
            show(layer,"weight","Peso");
            show(layer,"target","Peso alvo");
            show(layer,"seconds","Relógio");
            ImGui::Separator();
        }
    }
    if (ImGui::CollapsingHeader("Parâmetros")) {
        for (const auto& [id,parameter] : snapshot.at("parameters").items()) {
            ImGui::TextWrapped("ID: %s",id.c_str());
            show(parameter,"type","Tipo");
            show(parameter,"value","Valor");
            ImGui::Separator();
        }
    }
    const auto& status = str(snapshot,"pose_status");
    if (status == "reused") ImGui::TextWrapped("Sem pose avaliada neste quadro (reutilizada)");
    else if (status == "absent") ImGui::TextWrapped("Sem corpo avaliado neste quadro");
    else {
        if (ImGui::CollapsingHeader("Pose")) {
            const auto& pose = snapshot.at("pose");
            show(pose,"feet","Pés");
            show(pose,"yaw","Yaw (rad)");
            const auto& matching = pose.at("motion_matching");
            if (!matching.is_null()) {
                ImGui::TextUnformatted("Motion Matching");
                show(matching,"clip","Clipe");
                show(matching,"frame","Quadro");
                show(matching,"style","Estilo");
                show(matching,"mirrored","Espelhado");
                show(matching,"gait","Marcha");
                show(matching,"rate","Taxa");
            }
        }
        if (ImGui::CollapsingHeader("Contatos e IK")) {
            const auto& contacts = snapshot.at("contacts");
            for (const auto& [key,label] : {std::pair{"left","Esquerdo"},std::pair{"right","Direito"}}) {
                ImGui::TextUnformatted(label);
                const auto& foot = contacts.at(key);
                show(foot,"weight","Peso");
                show(foot,"held","Fixo");
                show(foot,"stepping","Passo");
            }
            const auto& ik = snapshot.at("ik").at("feet");
            show(ik,"active","IK ativo");
            show(ik,"weight","Peso IK");
            show(ik,"sink","Ajuste vertical");
        }
    }
    if (ImGui::CollapsingHeader("Eventos")) {
        for (const auto& event : snapshot.at("events")) {
            show(event,"kind","Tipo");
            show(event,"source","Fonte");
            show(event,"marker","Marcador");
            show(event,"execution","Execução");
            show(event,"cycle","Ciclo");
            ImGui::Separator();
        }
    }
    ImGui::End();
}
#endif
} // namespace venn
