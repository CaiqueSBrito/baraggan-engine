#include "editor.hpp"
#include "editor_ui.hpp"
#include "renderer.hpp"
#include <imgui_internal.h> // Campo ativo, para gravar o que foi digitado quando ele muda.
#include <algorithm>
#include <cmath>
#include <numbers>

namespace venn {
using glm::vec3;
using namespace ui;

void Editor::graphSpace(View& view) {
    const int frame = ImGui::GetFrameCount();
    const std::string object = selected < 0 ? "" : objects[selected].id;
    if (frame > graphFrame+1) {
        framing.id.clear(); // A casa pode ter mudado fora daqui.
        const auto bound = draft.at("bindings").find(object);
        if (!area() && bound != draft.at("bindings").end()) graph.open(bound->at("graph"));
    }
    graphFrame = frame;
    const auto reply = graph.draw(draft,types,workspace,entities,area() ? std::string_view{} : houses[house],object);
    // Tab leva de um campo a outro sem soltar o mouse nem usar Enter.
    const auto field = ImGui::GetActiveID();
    if (reply.record || field != graphField) recordStudio();
    graphField = field;
    using Kind = GraphEditor::Reply::Kind;
    switch (reply.kind) {
    case Kind::None: break;
    case Kind::Ready: break; // Só o inspetor do objeto oferece.
    case Kind::Bind:
        if (!bindBlueprint(reply.object,reply.graph)) break;
        graph.open(reply.graph);
        [[fallthrough]];
    case Kind::Select:
        if (const auto at = std::ranges::find(objects,reply.object,&Object::id); reply.object != object && at != objects.end())
            select(int(at-objects.begin()));
        break;
    case Kind::Open: // Só aparece sem uma casa aberta: o Bairro abre ou cria uma.
        workspace.space = Space::Plan;
        districtMap = true;
        break;
    case Kind::Show:
        workspace.space = Space::Scene;
        workspace.clean = false;
        focus(view);
        break;
    case Kind::Test: play(); break;
    }
}

void Editor::blueprintSection(const std::string& id) {
    const auto reply = graph.section(draft,types,entities,ready,id);
    if (reply.record) recordStudio();
    if (reply.kind == GraphEditor::Reply::Bind) bindBlueprint(reply.object,reply.graph);
    else if (reply.kind == GraphEditor::Reply::Ready) useReady(reply.object,reply.graph);
    else if (reply.kind == GraphEditor::Reply::Open) openBlueprint(reply.object);
}

void Editor::showGraph(const std::string& name, std::string_view node) {
    graph.open(name,node);
    workspace.space = Space::Blueprint;
    workspace.clean = false;
    graphFrame = ImGui::GetFrameCount(); // Vale este grafo, não o do objeto selecionado.
}

void Editor::openBlueprint(const std::string& id) {
    const auto bound = draft.at("bindings").find(id);
    if (bound == draft.at("bindings").end()) return;
    if (const auto at = std::ranges::find(objects,id,&Object::id); at != objects.end() && selected != int(at-objects.begin()))
        select(int(at-objects.begin()));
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
    if (const auto why = GraphEditor::refusal(draft,types,entities,id,name); !why.empty()) {
        notify("O blueprint "+name+" não serve a este objeto: "+why+".");
        return false;
    }
    const auto bound = draft.at("bindings").find(id);
    if (bound != draft.at("bindings").end() && bound->at("graph") == name) return true;
    recordStudio(); // O que estava em edição é outro passo.
    GraphEditor::bind(draft,id,name);
    recordStudio();
    notify(draft.at("graphs").at(name).at("parameters").empty() ? "Blueprint "+name+" vinculado." :
           "Blueprint "+name+" vinculado. Escolha as referências deste objeto.");
    return true;
}

bool Editor::useReady(std::string id, std::string name) {
    const auto found = std::ranges::find_if(ready,[&](const Json& entry) { return entry.at("id") == name; });
    if (found == ready.end()) return false;
    const std::string title = found->at("titulo");
    if (const auto why = GraphEditor::refusal(found->at("graph"),types,entities,id); !why.empty()) {
        notify("O blueprint pronto \""+title+"\" não serve a este objeto: "+why+".");
        return false;
    }
    recordStudio(); // O que estava em edição é outro passo.
    if (!arrange({{"op","blueprint"},{"library",name},{"owner",id}},{})) return false;
    if (const auto at = std::ranges::find(objects,id,&Object::id); at != objects.end() && selected != int(at-objects.begin()))
        select(int(at-objects.begin()));
    notify("\""+title+"\" posto neste objeto. "+(found->at("graph").at("parameters").empty() ?
           "Ajuste no inspetor; Ctrl+S publica." : "Escolha as referências no inspetor."));
    return true;
}

void Editor::checkBlueprints() {
    problems.report("blueprints",graph.problems(draft,types,entities,area() ? std::string_view{} : houses[house]));
}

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
