#include "editor.hpp"
#include "../ui/editor_ui.hpp"
#include "../render/renderer.hpp"
#include "../platform/text_input.hpp"
#include <imgui_internal.h> // Campo ativo, para gravar o que foi digitado quando ele muda.
#include <algorithm>
#include <cmath>
#include <numbers>

namespace venn {
using glm::vec3;
using namespace ui;

bool Editor::syncAnimationGraph() {
    for (auto job = animationGraph.read(); !job.is_null(); job = animationGraph.read())
        if (!request("animation",house,job)) return false;
    return true;
}

void Editor::animationSpace() {
    // O campo aberto já entregou o texto dele: o fim deste quadro ainda salva o que mais estiver pendente.
    if (command == Command::Save && settling == 1) animationGraph.requestSave();
    const AnimationGraph::Npc* chosen = nullptr;
    animated.clear();
    animated.reserve(objects.size()); // `chosen` aponta para dentro.
    for (const auto& o : objects) {
        if (!o.isNpc) continue;
        animated.push_back({o.id,o.resource,o.npcModel});
        if (selected >= 0 && &o == &objects[selected]) chosen = &animated.back();
    }
    const bool busy = terrainStep != TerrainStep::Idle || terrainTool.preview;
    const auto reply = animationGraph.draw(workspace,{actors ? actors->characters() : std::span<const CharacterInfo>{},animated,chosen,busy});
    graph.rest(animationGraph.escaped());
    if (!reply.job.is_null()) request("animation",house,reply.job);
    if (!busy) syncAnimationGraph();
    if (reply.gameplay) animating = false;
}

void Editor::graphSpace(View& view) {
    if (animating) return animationSpace();
    const int frame = ImGui::GetFrameCount();
    const std::string object = selected < 0 ? rule : objects[selected].id;
    if (frame > graphFrame+1) {
        framing.id.clear(); // A casa pode ter mudado fora daqui.
        const auto bound = draft.at("bindings").find(object);
        if (!area() && bound != draft.at("bindings").end()) graph.open(bound->at("graph"));
    }
    graphFrame = frame;
    const auto reply = graph.draw(draft,types,workspace,entities,ready,area() ? std::string_view{} : houses[house],object,projectMovements);
    // Tab leva de um campo a outro sem soltar o mouse nem usar Enter.
    const auto field = ImGui::GetActiveID();
    if (reply.record || field != graphField) recordStudio();
    graphField = field;
    using Kind = GraphEditor::Reply::Kind;
    if (reply.kind == Kind::Animation) animating = true;
    else if (reply.kind == Kind::Open && reply.object.empty()) { // Sem uma casa aberta: o Bairro abre ou cria uma.
        workspace.space = Space::Plan;
        districtMap = true;
    } else if (reply.kind == Kind::Show) {
        workspace.space = Space::Scene;
        workspace.clean = false;
        focus(view);
    } else if (reply.kind == Kind::Test) play();
    else answer(reply);
}

void Editor::answer(const GraphEditor::Reply& reply) {
    if (reply.record) recordStudio();
    using Kind = GraphEditor::Reply::Kind;
    switch (reply.kind) {
    case Kind::Bind:
        if (!bindBlueprint(reply.object,reply.graph)) break;
        graph.open(reply.graph);
        choose(reply.object);
        break;
    case Kind::Ready:
        if (reply.object.empty()) offerRule(reply.graph);
        else if (useReady(reply.object,reply.graph)) graph.open(draft.at("bindings").at(reply.object).at("graph"));
        break;
    case Kind::Select: choose(reply.object); break;
    case Kind::Open: openBlueprint(reply.object); break;
    case Kind::Arrange:
        recordStudio(); // O que estava em edição é outro passo.
        arrange(reply.action,{});
        break;
    default: break;
    }
}

void Editor::blueprintSection(const std::string& id) { answer(graph.section(draft,types,entities,ready,id)); }

void Editor::choose(std::string id) {
    if (entry(draft,"rules",id)) {
        if (rule == id) return;
        select(-1);
        lots.release();
        rule = std::move(id);
    } else if (const auto at = std::ranges::find(objects,id,&Object::id); at != objects.end() && selected != int(at-objects.begin()))
        select(int(at-objects.begin()));
}

void Editor::rulesSection() {
    arrive("Regras da cena");
    if (section("Regras da cena")) answer(graph.rules(draft,houses[house],rule));
}

bool Editor::ruleInspector() {
    if (rule.empty()) return false;
    const std::string id = rule; // Apagar a regra tira a escolha.
    ImGui::PushID(id.c_str());
    headline(ICON_WORKFLOW,"Regra da cena");
    if (ImGui::Button("Voltar à casa")) rule.clear();
    else answer(graph.rule(draft,id));
    if (rule == id) {
        arrive("Blueprint");
        if (section("Blueprint")) blueprintSection(id);
        propertyFields(id);
        problemsOf(id,"Problemas desta regra");
    }
    ImGui::PopID();
    return true;
}

void Editor::arrive(std::string_view section) {
    if (landing.empty() || landing != section) return;
    ImGui::GetStateStorage()->SetInt(ImGui::GetID(landing.c_str()),1); // O cabeçalho vem depois de um separador.
    ImGui::SetScrollHereY(0);
    landing.clear();
}

void Editor::problemsOf(const std::string& id, const char* title) {
    if (!problems.about(id) || !section(title)) return;
    for (const auto& problem : problems.all()) if (problem.target == id) {
        ImGui::PushStyleColor(ImGuiCol_Text,warning);
        ImGui::TextWrapped("! %s",problem.text.c_str());
        ImGui::PopStyleColor();
        if (!problem.fix.empty()) ImGui::TextWrapped("Como resolver: %s",problem.fix.c_str());
        ImGui::Spacing();
    }
}

std::string Editor::withNames(std::string text) const {
    std::vector<std::pair<std::string,std::string>> cited;
    for (const auto& [id,entity] : entities.items()) if (text.find(id) != text.npos) {
        const auto at = std::ranges::find(objects,id,&Object::id);
        auto name = entity.value("name",std::string{});
        if (name.empty() && at != objects.end()) name = at->loose() ? at->resource : at->name();
        if (!name.empty()) cited.emplace_back(id,std::move(name));
    }
    // Um ID pode ser o começo de outro: os longos primeiro.
    std::ranges::sort(cited,std::ranges::greater{},[](const auto& pair) { return pair.first.size(); });
    for (const auto& [id,name] : cited)
        for (size_t at = 0; (at = text.find(id,at)) != text.npos; at += name.size()) text.replace(at,id.size(),name);
    return text;
}

void Editor::propertyFields(const std::string& id) {
    if (!section("Propriedades")) return;
    static const Json none = Json::object();
    const auto* own = entry(draft,"properties",id);
    const auto& values = own ? *own : none;
    const auto blank = [](const std::string& name) { return name.find_first_not_of(" \t") == name.npos; };
    const float gap = ImGui::GetStyle().ItemSpacing.x, full = ImGui::GetContentRegionAvail().x, number = px(72);
    std::vector<Json> changes; // Aplicadas depois do laço: cada uma refaz o rascunho.
    const auto put = [&](const std::string& name, double value) {
        changes.push_back({{"op","property"},{"id",id},{"name",name},{"value",value}});
    };
    ImGui::PushID("propriedades");
    ImGui::PushTextWrapPos();
    ImGui::TextDisabled("Um número com nome, que os blueprints leem e gravam. O nome também serve de grupo neles.");
    ImGui::PopTextWrapPos();
    for (const auto& [key,stored] : values.items()) {
        ImGui::PushID(int(std::hash<std::string>{}(key))); // O nome pode conter "###".
        auto name = key;
        inputText("##nome","Nome",name,std::max(px(60),full-number-buttonWidth("Apagar")-2*gap));
        if (ImGui::IsItemDeactivatedAfterEdit() && name != key) {
            if (blank(name)) notify("A propriedade precisa de um nome.");
            else if (values.contains(name)) notify("Já existe uma propriedade com este nome aqui.");
            else {
                put(name,stored.get<double>());
                put(key,0);
            }
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(number);
        auto value = stored.get<double>();
        ImGui::InputDouble("##valor",&value,0,0,"%.6g");
        if (ImGui::IsItemDeactivatedAfterEdit() && std::isfinite(value) && value != stored.get<double>()) put(key,value);
        ImGui::SetItemTooltip("Zero apaga a propriedade.");
        ImGui::SameLine();
        if (ImGui::Button("Apagar")) put(key,0);
        ImGui::PopID();
    }
    const bool enter = inputText("##nova","Nome da nova propriedade",propertyName,
                                 std::max(px(60),full-buttonWidth("Acrescentar")-gap),ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    const char* why = blank(propertyName) ? "Escreva o nome antes." : values.contains(propertyName) ? "Já existe aqui." : nullptr;
    ImGui::BeginDisabled(why);
    const bool add = ImGui::Button("Acrescentar") || (enter && !why);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s",why ? why : "Começa valendo 1.");
    if (add) put(std::exchange(propertyName,{}),1);
    ImGui::PopID();
    if (changes.empty()) return;

    recordStudio(); // O que estava em edição é outro passo.
    if (changes.size() == 1) {
        arrange(std::move(changes.front()),{});
        return;
    }
    // Trocar o nome é gravar o novo e apagar o antigo, num passo só.
    if (std::ranges::all_of(changes,[&](const Json& change) { return request("arrange",house,change); }))
        notify("Propriedade renomeada. Ctrl+Z desfaz; Ctrl+S salva.");
    recordStudio();
}

void Editor::showGraph(const std::string& name, std::string_view node) {
    graph.open(name,node);
    animating = false;
    workspace.space = Space::Blueprint;
    workspace.clean = false;
    graphFrame = ImGui::GetFrameCount(); // Vale este grafo, não o do objeto selecionado.
}

void Editor::openBlueprint(const std::string& id) {
    const auto bound = draft.at("bindings").find(id);
    if (bound == draft.at("bindings").end()) return;
    choose(id);
    showGraph(bound->at("graph"));
}

bool Editor::openNode(std::string_view target) {
    constexpr std::string_view mark = "blueprint:";
    if (!target.starts_with(mark)) return false;
    target.remove_prefix(mark.size());
    // Grafo e nó podem ter '/' no ID: vale o grafo existente de nome mais longo.
    const std::string* best = nullptr;
    const auto& graphs = draft.at("graphs");
    for (auto it = graphs.begin(); it != graphs.end(); ++it) {
        const auto& name = it.key();
        if (target.starts_with(name) && (target.size() == name.size() || target[name.size()] == '/') &&
            (!best || name.size() > best->size())) best = &name;
    }
    if (best) {
        const std::string name = *best;
        showGraph(name,target.substr(std::min(target.size(),name.size()+1)));
    }
    return true;
}

bool Editor::bindBlueprint(const std::string& id, const std::string& name) {
    if (const auto refused = GraphEditor::refusal(draft,types,entities,id,name); !refused.empty()) {
        notify("O blueprint "+name+" não serve aqui: "+refused.why+". "+refused.fix);
        return false;
    }
    const auto bound = draft.at("bindings").find(id);
    if (bound != draft.at("bindings").end() && bound->at("graph") == name) return true;
    recordStudio(); // O que estava em edição é outro passo.
    GraphEditor::bind(draft,id,name);
    recordStudio();
    notify(draft.at("graphs").at(name).at("parameters").empty() ? "Blueprint "+name+" vinculado." :
           "Blueprint "+name+" vinculado. Escolha as referências dele.");
    return true;
}

bool Editor::useReady(std::string id, std::string name) {
    const auto found = std::ranges::find_if(ready,[&](const Json& entry) { return entry.at("id") == name; });
    if (found == ready.end()) return false;
    const std::string title = found->at("titulo");
    if (const auto refused = GraphEditor::refusal(*found,types,entities,id); !refused.empty()) {
        notify("O blueprint pronto \""+title+"\" não serve aqui: "+refused.why+". "+refused.fix);
        return false;
    }
    recordStudio(); // O que estava em edição é outro passo.
    if (!arrange({{"op","blueprint"},{"library",name},{"owner",id}},{})) return false;
    choose(id);
    notify("\""+title+"\" posto em uso. "+(found->at("graph").at("parameters").empty() ?
           "Ajuste no inspetor; Ctrl+S salva." : "Escolha as referências no inspetor."));
    return true;
}

bool Editor::offerRule(const std::string& name) {
    const auto found = std::ranges::find_if(ready,[&](const Json& entry) { return entry.at("id") == name; });
    if (found == ready.end()) return false;
    if (found->at("dono") == "conjunto") { // Cria uma regra por pronto que falta na casa, num passo só.
        recordStudio();
        if (request("arrange",house,{{"op","blueprint_set"},{"house",houses[house]},{"library",name}})) {
            recordStudio();
            notify("\""+found->at("titulo").get<std::string>()+"\" posto na casa, uma regra por blueprint. Ctrl+Z desfaz; Ctrl+S salva.");
        }
        return true;
    }
    if (found->at("dono") != "regra") return false;
    offered = name;
    dialogName = found->at("titulo");
    dialog = Dialog::Rule;
    return true;
}

void Editor::createRule(const std::string& name, const std::string& library) {
    recordStudio(); // O que estava em edição é outro passo.
    if (!request("arrange",house,{{"op","create_rule"},{"house",houses[house]},{"name",name}})) return;
    const bool bound = request("arrange",house,{{"op","blueprint"},{"library",library},{"owner",rule}});
    recordStudio(); // Recusado o blueprint, a regra criada vale; o motivo está em Problemas.
    if (!bound) return;
    notify("Regra \""+name+"\" criada com o blueprint. Ctrl+Z desfaz; Ctrl+S salva.");
    if (workspace.space == Space::Blueprint) openBlueprint(rule);
}

void Editor::checkBlueprints() {
    problems.report("blueprints",graph.problems(draft,types,entities,area() ? std::string_view{} : houses[house],projectMovements));
}

// Uma regra não tem lugar: a vista fica onde está.
View Editor::sceneView(const View& view) const {
    if (workspace.space != Space::Blueprint || selected < 0) return view;
    const auto& o = objects[selected];
    const auto box = extent(o);
    if (framing.id != o.id || framing.box.center != box.center || framing.box.half != box.half) {
        const float distance = std::max(.6f,glm::length(box.half)*2.3f);
        const float yaw = std::atan2(view.forward.x,view.forward.z);
        float best = -1;
        framing = {o.id,box,view.eye,view.forward};
        // Da direção atual para as opostas, de cima e depois de baixo: a primeira livre serve.
        for (const float pitch : {-.35f,.25f}) for (int turn = 0; turn < 8 && best < distance; ++turn) {
            const float angle = yaw+float((turn+1)/2*(turn%2 ? 1 : -1))*std::numbers::pi_v<float>/4;
            const vec3 forward(std::sin(angle)*std::cos(pitch),std::sin(pitch),std::cos(angle)*std::cos(pitch));
            // Sai da caixa do objeto, para a malha dele não contar como obstáculo.
            float exit = distance;
            for (int a = 0; a < 3; ++a)
                if (std::abs(forward[a]) > 1e-4f) exit = std::min(exit,box.half[a]/std::abs(forward[a]));
            float room = distance-exit;
            const bool blocked = room > 0 && pick(mesh,box.center-forward*exit,-forward,room) >= 0;
            const float reach = blocked ? exit+std::max(.05f,room-.1f) : distance;
            if (reach <= best) continue;
            best = reach;
            framing.eye = box.center-forward*reach;
            framing.forward = forward;
        }
    }
    View shown = view;
    shown.eye = framing.eye;
    shown.forward = framing.forward;
    return shown;
}
} // namespace venn
