#include "editor.hpp"
#include "../ui/editor_ui.hpp"
#include "../render/renderer.hpp"
#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_video.h>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <utility>

namespace venn {
using glm::vec3;
using namespace ui;
namespace {
constexpr double noticeTime = 5; // s

// A resposta do seletor pode vir de outra thread, até depois de o editor fechar.
struct Picker {
    std::mutex lock;
    bool open = false;
    std::optional<std::string> path, error;
} picker;

void SDLCALL chosen(void*, const char* const* files, int) {
    const std::scoped_lock guard(picker.lock);
    picker.open = false;
    if (!files) picker.error = SDL_GetError();
    else if (*files) picker.path = *files;
}

// Texto numa coluna de largura fixa, quebrado em linhas.
void column(ImVec2 at, float width, ImU32 color, std::string_view text) {
    ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(),ImGui::GetFontSize(),at,color,
                                        text.data(),text.data()+text.size(),width);
}

float height(std::string_view text, float width) {
    return ImGui::CalcTextSize(text.data(),text.data()+text.size(),false,width).y;
}
} // namespace

void Editor::notify(std::string text) {
    announcement = std::move(text);
    announced = ImGui::GetTime();
}

const std::string& Editor::notice() const {
    static const std::string none;
    return ImGui::GetTime()-announced < noticeTime ? announcement : none;
}

void Editor::fail(std::string source, std::string text, std::string target, std::string fix) {
    // Estes dois só saem quando um salvar, uma validação ou a própria luz der certo.
    const bool refusal = source != "cena/salvar" && source != "vista";
    problems.report(source,{{Problem::Level::Error,std::move(target),std::move(text),std::move(fix),{},refusal}});
    announced = -noticeTime;
}

void Editor::showLibrary(const std::string& name, bool prefab) {
    library.show(name,prefab);
    shelf = Shelf::Library;
    workspace.drawerOpen = true;
    workspace.clean = false;
}

bool Editor::itemInspector() {
    Json action;
    if (castPanel.inspector(insertBlocked(), action)) {
        if (!action.is_null()) useCast(std::move(action), View{});
        return true;
    }
    if (!library.inspector({catalog,draft,layers,clips,ready,insertBlocked()},action)) return false;
    if (!action.is_null()) importing = std::move(action);
    return true;
}

const char* Editor::insertBlocked() const {
    return area() ? "Abra uma casa do bairro para inserir ou importar." : nullptr;
}

void Editor::importModel(const std::string& target) {
    const bool forClips = target == "cast_model" || target == "cast_clips" ||
                          target == "animation" || target == "animation_reimport";
    if (const char* why = (target.empty() ? insertBlocked() : nullptr)) return notify(why);
    static constexpr SDL_DialogFileFilter filters[] = {{"Modelo glTF","glb;gltf"}},
        single[] = {{"Modelo glTF em um arquivo","glb"}},
        clipFilters[] = {{"Modelo ou animação 3D","glb;gltf;fbx"}};
    {
        const std::scoped_lock guard(picker.lock);
        if (picker.open) return;
        picker.open = true;
    }
    importTarget = target;
    importSpecies = creatures.opened();
    const auto id = SDL_WindowID(reinterpret_cast<std::intptr_t>(ImGui::GetMainViewport()->PlatformHandle));
    SDL_ShowOpenFileDialog(chosen,nullptr,SDL_GetWindowFromID(id),
                           forClips ? clipFilters : (target.empty() || target == "vehicle" ? filters : single),1,nullptr,false);
}

void Editor::importWindow() {
    std::optional<std::string> path, error;
    {
        const std::scoped_lock guard(picker.lock);
        path = std::exchange(picker.path,{});
        error = std::exchange(picker.error,{});
    }
    if (error) fail("seletor","O seletor de arquivos não abriu: "+*error,{},
                    "Confira se o xdg-desktop-portal está instalado e tente de novo.");
    const LibraryPanel::Contents contents{catalog,draft,layers,clips,ready};
    if (path) {
        problems.report("seletor",{});
        if (importTarget.empty()) library.offer(std::move(*path),contents);
        else if (importTarget == "vehicle") request("vehicle",house,library.inspectVehicle(std::move(*path)));
        else if (importTarget == "animation") request("animation",house,library.animations.inspect(std::move(*path)));
        else if (importTarget == "animation_reimport") {
            if (auto job = library.animations.reimport(std::move(*path)); !job.is_null())
                request("animation",house,job);
        }
        else if (importTarget == "cast_model" || importTarget == "cast_clips") offerCastFile(importTarget, std::move(*path));
        else if (creatures.opened() == importSpecies) speciesJob = {{"op","import"},{"alvo",importTarget},{"arquivo",*path}};
        else notify("Outra criatura foi aberta durante a escolha do arquivo. Importe de novo.");
    }
    if (auto action = library.importForm(contents); !action.is_null()) importing = std::move(action);
    if (importing.is_null()) return;

    const bool fresh = importing.at("op") == "import";
    const auto name = importing.at("name").get<std::string>();
    const std::string title = (fresh ? "Importar " : "Reimportar ")+name;
    // A importação ocupa o canal com o Python e para a janela: mostrar a tarefa antes de enviar.
    if (importDelay++ < 2) return tasks.update({Task::State::Running,"importar",title,"A janela para até o modelo ficar pronto."});
    importDelay = 0;
    const bool done = arrange(std::exchange(importing,{}),{});
    tasks.update({done ? Task::State::Done : Task::State::Failed,"importar",title,
                  done ? "Pronto. Ctrl+S salva." : "Nada mudou. Veja Problemas."});
    if (done && fresh) showLibrary(name,false);
}

void Editor::useLibrary(Json action, const View& view) {
    const std::string op = action.at("op");
    if (op == "intelligence") {
        go(Space::Intelligence);
        workspace.drawerOpen = false;
        return;
    }
    if (op == "vehicle_pick") return importModel("vehicle");
    if (op == "vehicle_arrival") {
        go(Space::Occurrences);
        if (occurrences.active()) occurrences.select("/abertura/olho");
        workspace.drawerOpen = false;
        return;
    }
    if (op == "animation_pick") return importModel(action.at("target"));
    if (op == "animation") {
        request("animation",house,action.at("request"));
        return;
    }
    if (op == "vehicle") {
        request("vehicle",house,action.at("request"));
        return;
    }
    if (op == "cast_inspect" || op == "cast_pick" || op == "cast_place" ||
        op == "check" || op == "add" || op == "set" || op == "remove" || op == "undo") {
        return useCast(std::move(action), view);
    }
    if (op == "inspect") {
        select(-1);
        return library.inspect();
    }
    if (op == "pick") return importModel();
    if (op == "species") return editSpecies(action.at("name"));
    if (op == "new_species") return createSpecies();
    if (op == "material") {
        if (surface.layer < 0) notify("Clique antes na superfície que vai receber o material.");
        else paint(action.at("name"));
        return;
    }
    if (op == "blueprint" || op == "ready") {
        const std::string owner = selected < 0 ? rule : objects[selected].id, name = action.at("name");
        // Um pronto de regra entra na regra escolhida só se ela ainda não tem blueprint; senão, pede uma nova.
        const bool vacant = !rule.empty() && !entry(draft,"bindings",rule);
        if (op == "ready" && (!vacant || name.starts_with('@')) && offerRule(name)) return;
        if (owner.empty()) notify("Selecione antes o objeto ou a regra que vai receber o blueprint.");
        else if (op == "ready") useReady(owner,name);
        else bindBlueprint(owner,name);
        return;
    }
    float depth = 80;
    if (pick(mesh,view.eye,view.forward,depth) < 0) depth = 2;
    const vec3 p = view.eye+view.forward*depth;
    if (op == "create_sound") action["position"] = {p.x,p.y,p.z};
    if (arrange(std::move(action),p)) workspace.space = Space::Scene;
}

void Editor::drawer(View& view) {
    importWindow();
    const auto& area = workspace.drawer;
    if (area.size.x <= 0 || area.size.y <= 0) return;
    ImGui::SetNextWindowPos(area.at);
    ImGui::SetNextWindowSize(area.size);
    ImGui::Begin("##gaveta",nullptr,fixed | ImGuiWindowFlags_NoScrollWithMouse);
    // A aba escolhida está no rodapé; aqui vai o nome dela e o que fecha a gaveta.
    const char* names[] = {"Biblioteca","Problemas","Tarefas"};
    title(names[int(shelf)]);
    const float square = ImGui::GetFrameHeight();
    ImGui::SameLine(area.size.x-ImGui::GetStyle().WindowPadding.x-square);
    if (choice(ICON_MINUS "##recolher",false,{square,0})) workspace.drawerOpen = false;
    ImGui::SetItemTooltip("Minimizar gaveta   Ctrl+B");

    if (ImGui::GetContentRegionAvail().y > px(40)) {
        if (ImGui::BeginChild("##conteudo")) {
            if (shelf == Shelf::Library) {
                auto action = library.draw({catalog,draft,layers,clips,ready,insertBlocked(),&creatures.listing(),
                                            occurrences.active() ? nullptr : "Abra uma ocorrência na aba Ocorrências para pôr uma criatura na cena.",
                                            &castPanel});
                if (!action.is_null()) useLibrary(std::move(action),view);
            } else if (shelf == Shelf::Problems) problemList(view);
            else taskList();
        }
        ImGui::EndChild();
    }
    ImGui::End();
}

void Editor::problemList(View& view) {
    const auto& all = problems.all();
    if (all.empty()) return ImGui::TextDisabled("Nenhum problema. O que impedir salvar ou precisar de atenção aparece aqui.");
    const float level = px(86), piece = px(190), pad = px(5);
    int chosen = -1, dismissed = -1;
    for (size_t i = 0; i < all.size(); ++i) {
        const auto& e = all[i];
        std::string_view name = e.target;
        std::string place;
        const auto object = std::ranges::find(objects,e.target,&Object::id);
        if (const auto mark = std::string_view("especie:"); name.starts_with(mark)) {
            const auto slash = std::min(name.find('/'),name.size());
            place = name.substr(mark.size(),slash-mark.size()) == creatures.opened() && slash < name.size() ?
                creatures.describe(name.substr(slash)) : std::string(name.substr(mark.size()));
            name = place;
        } else if (object != objects.end() || entry(draft,"rules",e.target)) name = place = withNames(e.target);
        else if (!name.starts_with('/')) name.remove_prefix(name.rfind('/')+1);
        ImGui::PushID(int(i));
        const auto at = ImGui::GetCursorScreenPos();
        const float button = e.refusal ? ImGui::CalcTextSize("Dispensar").x+px(24) : 0;
        const float phrase = std::max(px(80),ImGui::GetContentRegionAvail().x-level-piece-button-pad);
        const std::string fix = e.fix.empty() ? std::string{} : "Como resolver: "+e.fix;
        const float told = height(e.text,phrase), tall = std::max(told+(fix.empty() ? 0 : height(fix,phrase)),height(name,piece-pad))+2*pad;
        const bool error = e.level == Problem::Level::Error;
        if (ImGui::Selectable("##linha",false,ImGuiSelectableFlags_AllowOverlap,{0,tall})) chosen = int(i);
        if (!e.target.empty()) ImGui::SetItemTooltip("Clique para ir aonde se resolve.");
        column({at.x+pad,at.y+pad},level,ImGui::GetColorU32(error ? warning : skin::notice),error ? ICON_CIRCLE_ALERT "  Erro" : ICON_TRIANGLE_ALERT "  Aviso");
        column({at.x+level,at.y+pad},piece-pad,ImGui::GetColorU32(ImGuiCol_Text),name);
        column({at.x+level+piece,at.y+pad},phrase,ImGui::GetColorU32(ImGuiCol_Text),e.text);
        if (!fix.empty()) column({at.x+level+piece,at.y+pad+told},phrase,ImGui::GetColorU32(accent),fix);
        if (e.refusal) {
            ImGui::SameLine(ImGui::GetContentRegionMax().x-button+px(8));
            if (ImGui::SmallButton("Dispensar")) dismissed = int(i);
        }
        ImGui::PopID();
    }
    if (dismissed >= 0) problems.dismiss(size_t(dismissed));
    else if (chosen >= 0) {
        const auto [target,section] = std::pair(all[size_t(chosen)].target,all[size_t(chosen)].section);
        if (goTo(target,view)) landing = section;
    }
}

void Editor::taskList() {
    const auto& all = tasks.all();
    if (all.empty()) return ImGui::TextDisabled("Nenhuma tarefa nesta sessão. Luz, importação e preparo aparecem aqui.");
    const float state = px(130), title = px(240), pad = px(5);
    for (const auto& t : all) {
        const bool failed = t.state == Task::State::Failed, running = t.state == Task::State::Running;
        const auto at = ImGui::GetCursorScreenPos();
        const float detail = std::max(px(80),ImGui::GetContentRegionAvail().x-state-title-pad);
        ImGui::Dummy({ImGui::GetContentRegionAvail().x,std::max(height(t.title,title-pad),height(t.detail,detail))+2*pad});
        column({at.x+pad,at.y+pad},state,ImGui::GetColorU32(failed ? warning : running ? accent : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled)),
               failed ? ICON_CIRCLE_X "  Falhou" : running ? ICON_LOADER_CIRCLE "  Em andamento" : ICON_CHECK "  Concluída");
        column({at.x+state,at.y+pad},title-pad,ImGui::GetColorU32(ImGuiCol_Text),t.title);
        column({at.x+state+title,at.y+pad},detail,ImGui::GetColorU32(ImGuiCol_Text),t.detail);
    }
}
} // namespace venn
