#include "editor.hpp"
#include "editor_ui.hpp"
#include "text_input.hpp"
#include "navigation.hpp"
#include "renderer.hpp"
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_misc.h>
#include <imgui_internal.h> // Encerrar o campo em edição, fechar só o último menu e cortar texto.
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string_view>

namespace venn {
using glm::vec3;
using namespace ui;
namespace {
constexpr const char* sizes[] = {"100%","125%","150%"};

struct Tab { Space space; const char *icon, *name, *shortcut; };
constexpr Tab tabs[] = {
    {Space::Scene,ICON_BOX,"Cena","Ctrl+1"},{Space::Plan,ICON_PANELS_TOP_LEFT,"Planta","Ctrl+2"},
    {Space::Blueprint,ICON_WORKFLOW,"Blueprint","Ctrl+3"},{Space::Creatures,ICON_BUG,"Criaturas","Ctrl+4"},
    {Space::Test,ICON_PLAY,"Teste","Ctrl+5"},{Space::Occurrences,ICON_FLAG,"Ocorrências","Ctrl+6"},
};

struct Key { const char *keys, *what; };
constexpr Key keys[] = {
    {"Ctrl+S","Salvar a cena, a ocorrência e a criatura"},
    {"Ctrl+Z   /   Ctrl+Y ou Ctrl+Shift+Z","Desfazer e refazer"},
    {"Ctrl+K","Buscar uma peça ou executar um comando"},
    {"Ctrl+D   /   Delete   /   F2","Duplicar, apagar e renomear a seleção"},
    {"W A S D, Q e E","Voar na cena; Shift acelera"},
    {"Botão direito","Olhar em volta"},
    {"F","Enquadrar a seleção, o bairro todo ou o modelo da criatura"},
    {"Ctrl + clique","Somar uma peça à seleção"},
    {"Alt + clique","Escolher a peça que está atrás"},
    {"1   /   2   /   3","Mover, girar e escala; repetir a tecla solta a ferramenta"},
    {"Alt no arraste","Ignorar o ímã"},
    {"Ctrl+1   a   6","Cena, Planta, Blueprint, Criaturas, Teste e Ocorrências"},
    {"Ctrl+B","Abrir ou recolher a gaveta"},
    {"Ctrl+Espaço","Só a cena, sem painéis"},
    {"F5   /   Shift+F5","Jogar do início ou daqui"},
    {"F6   /   Esc","No teste: pausar e parar"},
#ifdef VIGILIA_DEVELOPMENT
    {"F8","Recarregar os shaders"},
#endif
    {"Esc","Desfaz um passo: campo, menu, gesto, espaço e seleção"},
    {"Ctrl+Q","Sair do editor"},
};

std::filesystem::path manual() {
    const char* base = SDL_GetBasePath();
    return base ? std::filesystem::path(base)/"../../VIGILIA_Engine.md" : std::filesystem::path{};
}

bool named(std::string_view name) {
    return !name.empty() && name.find('/') == name.npos && name.front() != ' ' && name.back() != ' ';
}

// Na janela estreita, a lista e a gaveta ficam por cima do centro mesmo depois de um clique nele.
void front(const Area& area) {
    if (area.size.x <= 0) return;
    for (auto* window : ImGui::GetCurrentContext()->Windows)
        if (window->Active && !window->ParentWindow && window->Pos.x == area.at.x && window->Pos.y == area.at.y) {
            ImGui::BringWindowToDisplayFront(window);
            return;
        }
}

// Texto numa linha só, cortado com reticências e com o texto inteiro na dica.
// `tip` substitui o texto inteiro na dica.
bool textLine(const char* id, const std::string& text, const ImVec4& color, float width, bool button, const std::string& tip = {}) {
    const ImVec2 size{width,ImGui::GetFrameHeight()};
    const bool pressed = ImGui::InvisibleButton(id,size);
    const bool over = ImGui::IsItemHovered();
    const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax(), full = ImGui::CalcTextSize(text.c_str());
    auto& list = *ImGui::GetWindowDrawList();
    if (button && over) list.AddRectFilled(low,high,ImGui::GetColorU32(ImGuiCol_ButtonHovered),3);
    const float inset = button ? px(6) : 0, y = low.y+(size.y-full.y)*.5f;
    ImGui::PushStyleColor(ImGuiCol_Text,color);
    ImGui::RenderTextEllipsis(&list,{low.x+inset,y},{high.x-inset,high.y},high.x-inset,high.x-inset,text.c_str(),
                              text.c_str()+text.size(),nullptr);
    ImGui::PopStyleColor();
    if (over && (!tip.empty() || full.x > width-2*inset) && ImGui::BeginTooltip()) {
        ImGui::PushTextWrapPos(px(420));
        ImGui::TextUnformatted((tip.empty() ? text : tip).c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    return button && pressed;
}

// Aba do rodapé que chama atenção: a cor do texto vem de quem a desenha.
bool tintedChoice(const char* text) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,0);
    ImGui::PushStyleColor(ImGuiCol_Button,{});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,skin::hover);
    const bool pressed = ImGui::Button(text);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    return pressed;
}
} // namespace

// O que não é painel nem cena: as linhas escuras entre as áreas.
void Editor::lines() const {
    const auto& at = workspace.center.at;
    const ImVec2 low{0,0}, high = ImGui::GetIO().DisplaySize, end{at.x+workspace.center.size.x,at.y+workspace.center.size.y};
    auto& list = *ImGui::GetBackgroundDrawList();
    const ImU32 ink = ImGui::GetColorU32(skin::edge);
    list.AddRectFilled(low,{high.x,at.y},ink);
    list.AddRectFilled({low.x,end.y},high,ink);
    list.AddRectFilled({low.x,at.y},{at.x,end.y},ink);
    list.AddRectFilled({end.x,at.y},{high.x,end.y},ink);
}

OccurrencePanel::Camera Editor::camera(View& view) {
    auto stand = [&] {
        const auto* zone = mesh.room->zone(view.eye);
        float depth = 80.f;
        const float floor = zone ? zone->floor :
            pick(mesh,view.eye,vec3(0,-1,0),depth) < 0 ? 0.f : view.eye.y-depth;
        return vec3(view.eye.x,floor+standingEye,view.eye.z);
    };
    auto aim = [&] {
        float depth = 80.f;
        if (pick(mesh,view.eye,view.forward,depth) < 0) depth = 2.f;
        return view.eye+view.forward*(depth-.02f); // À frente da superfície, sem ficar dentro dela.
    };
    return {view.eye,view.forward,stand,aim};
}

void Editor::go(Space space) {
    workspace.space = space;
    if (space != Space::Occurrences || !occurrences.selection().empty()) return;
    select(-1);
    occurrences.select("/contrato");
}

void Editor::play(const View* here) {
    if (!request("preview",house)) return;
    if (here) {
        // Quem começa dentro de um volume não consegue sair dele, como sob a câmera acima de um telhado.
        const auto& room = *mesh.room;
        const auto* zone = room.zone(here->eye);
        const float floor = zone ? zone->floor : 0.f;
        for (int i = 0; i < int(room.bodies.size()); ++i) {
            const auto& body = room.bodies[i];
            if (!room.collides(i) || body.top <= floor+underfoot || body.bottom >= floor+Exploration::standing) continue;
            const auto away = xz(here->eye)-body.center;
            if (std::abs(glm::dot(away,body.axis)) >= body.half.x ||
                std::abs(glm::dot(away,across(body.axis))) >= body.half.y) continue;
            notify("Não há espaço para ficar em pé sob a câmera. Leve-a a um ponto livre ou jogue do início.");
            return;
        }
    }
    playHere = here;
    creatures.hush(); // O jogo abre o próprio som.
    mode = Playing;
}

void Editor::validate() {
    request("preview",house);
    perform(occurrences.check());
}

void Editor::create(std::string_view op, View& view) {
    workspace.space = Space::Scene;
    if (op == "create_decal" || op == "create_water" || op == "create_blood") {
        // Nasce na superfície do centro da vista; numa peça solta, virado para cima.
        float depth = 80.f;
        const int batch = pick(mesh,view.eye,view.forward,depth);
        if (batch < 0) {
            notify("Aponte a câmera para a superfície que vai receber o decalque.");
            return;
        }
        const bool found = chooseSurface(batch,view.eye,view.forward,depth);
        const vec3 normal = found ? surface.normal : vec3(0,1,0);
        const Stain stain = op == "create_water" ? Stain::Water : op == "create_blood" ? Stain::Blood : Stain::Dirt;
        const auto index = Finishes::addDecal(draft,houses[house],view.eye+view.forward*depth,normal,stain);
        select(-1);
        if (!request("show",house)) {
            draft = checkpoint;
            return;
        }
        recordStudio();
        decal = int(index);
        return;
    }
    vec3 p;
    if (!spawnPoint(view,p)) {
        notify("Nenhum piso visível dentro de um cômodo à frente da câmera; gire ou aproxime a câmera.");
        return;
    }
    Json action{{"op",op}};
    if (op == "create_object") action["yaw"] = glm::degrees(std::atan2(-view.forward.x,-view.forward.z));
    else p.y += op == "create_light" ? 2.2f : 1.f;
    action["position"] = {p.x,p.y,p.z};
    arrange(std::move(action),p);
}

const char* Editor::refusal(Edit edit) const {
    const bool chosen = selected >= 0;
    if (edit == Edit::Prefab) return selection.empty() ? "Escolha na cena os modelos do prefab, com Ctrl + clique." : "";
    if (decal >= 0) {
        if (edit == Edit::Rename) return "O decalque não tem nome.";
        if (edit == Edit::Duplicate && Finishes::decalCount(draft,houses[house]) >= Finishes::decalLimit)
            return "Esta casa já tem 8 decalques.";
        if (edit == Edit::Restore) {
            const auto path = Json::json_pointer("/finishes")/houses[house]/"decals"/size_t(decal);
            if (!saved.contains(path)) return "Este decalque ainda não foi salvo.";
            if (saved.at(path) == draft.at(path)) return "Está igual ao que foi salvo.";
        }
        return "";
    }
    if (!chosen && lots.chosenBounds())
        return edit == Edit::Duplicate || edit == Edit::Remove ? "" : "Ruas, construções e casas mudam no inspetor.";
    if (!chosen) return "Escolha uma peça.";
    const auto& o = objects[selected];
    if (o.isSwitch) return edit == Edit::Rename ? "O interruptor não tem nome próprio." :
        "O interruptor faz parte da planta: ele acompanha a parede e a porta.";
    if (edit == Edit::Rename) {
        return o.isNpc || o.isEmpty || o.isSound || (o.isLight && entry(draft,"lights",o.id)) ? "" :
            o.isLight ? "Esta luz usa o nome da planta ou do modelo que a emite." :
                        "O nome deste modelo identifica a peça na casa e não muda.";
    }
    if (edit == Edit::Remove && o.isLight && !lightRecord(draft,o.id))
        return "Esta luz pertence à planta. Para apagá-la, use potência 0.";
    if (edit == Edit::Restore) {
        const char* section = o.isNpc ? "npcs" : o.isEmpty ? "objects" : o.isSound ? "sounds" : o.isLight ? "lights" : "instances";
        if (entry(draft,section,o.id) && !entry(saved,section,o.id)) return "Esta peça ainda não foi salva.";
        if (!unsaved(o)) return "Está igual ao que foi salvo.";
    }
    return "";
}

void Editor::arrangeAll(const char* op) {
    const auto pieces = selection;
    std::vector<std::string> made;
    for (const auto& id : pieces) {
        Json action{{"op",op},{"id",id}};
        if (action.at("op") == "duplicate") action["offset"] = {.35,0.,0.};
        if (!request("arrange",house,action)) {
            recordStudio(); // O que já foi aceito vale; a recusa está em Problemas.
            return;
        }
        if (selected >= 0 && action.at("op") == "duplicate") made.push_back(objects[selected].id);
    }
    recordStudio();
    notify(std::string(made.empty() ? "Peças apagadas do mapa." : "Peças duplicadas.")+" Ctrl+Z para desfazer.");
    if (made.empty()) return;
    select(-1);
    for (size_t i = 0; i < objects.size(); ++i)
        if (std::ranges::find(made,objects[i].id) != made.end()) select(int(i),true);
}

void Editor::reshape(const Json& action) {
    if (action.is_null()) return;
    if (action.at("op") == "open") visit({{"source",source},{"casa",action.at("id")}});
    else if (request("district",house,action)) recordStudio();
}

void Editor::editSelection(Edit edit) {
    if (const char* why = refusal(edit); *why) {
        notify(why);
        return;
    }
    if (edit == Edit::Prefab) {
        dialogName.clear();
        dialog = Dialog::Prefab;
        return;
    }
    if (edit == Edit::Rename) {
        renaming = workspace.inspectorOpen = true;
        workspace.clean = false;
        return;
    }
    if (selected < 0 && decal < 0) { // Lote do bairro, escolhido na cena.
        if (edit == Edit::Duplicate) lots.duplicate();
        else reshape({{"op","remove"},{"id",lots.chosen()}});
        return;
    }
    if (decal >= 0) {
        auto& decals = draft.at("finishes").at(houses[house]).at("decals");
        const size_t index = size_t(decal);
        if (edit == Edit::Duplicate) {
            Json copy = decals.at(index);
            copy.at("position").at(0) = copy.at("position").at(0).get<double>()+.35;
            decals.push_back(std::move(copy));
        } else if (edit == Edit::Restore)
            decals.at(index) = saved.at("finishes").at(houses[house]).at("decals").at(index);
        else Finishes::removeDecal(draft,houses[house],index);
        if (!request("show",house)) {
            draft = checkpoint;
            return;
        }
        recordStudio();
        decal = edit == Edit::Duplicate ? int(Finishes::decalCount(draft,houses[house]))-1 : edit == Edit::Restore ? decal : -1;
        return;
    }
    if (edit == Edit::Restore) {
        auto& o = objects[selected];
        const std::string id = o.id;
        const size_t from = cursor;
        if (o.instance < 0 && !o.loose()) { // A posição de um móvel da planta não está no rascunho.
            start = o.pose;
            transform(o,o.saved);
            finishEdit();
        }
        for (const char* section : {"instances","npcs","objects","lights","sounds","devices","acoustics","motion","bindings","properties"})
            if (entry(draft,section,id) || entry(saved,section,id)) restoreLink(section,id);
        if (o.isLight) {
            const auto fixed = Json::json_pointer("/finishes")/houses[house]/"lights"/id;
            overrideLight(id,saved.contains(fixed) ? saved.at(fixed) : Json::object());
            if (const auto* was = lightRecord(saved,id)) if (auto* now = ownLight(id)) *now = *was;
        }
        if (draft == checkpoint) return;
        if (request("restore",house)) recordStudio();
        else draft = checkpoint;
        for (size_t k = from+1; k < cursor; ++k) edits[k].joined = true;
        return;
    }
    const char* op = edit == Edit::Duplicate ? "duplicate" : "remove";
    if (selection.size() > 1) arrangeAll(op);
    else {
        Json action{{"op",op},{"id",objects[selected].id}};
        if (edit == Edit::Duplicate) action["offset"] = {.35,0.,0.};
        arrange(std::move(action),{});
    }
}

std::vector<Editor::Action> Editor::actions(View& view) {
    std::vector<Action> list;
    auto add = [&](const char* menu, std::string text, const char* shortcut, std::function<void()> run,
                   const char* why = "", bool checked = false) {
        list.push_back({menu,std::move(text),shortcut,!*why,std::move(run),why,checked});
    };
    for (const auto& place : occurrences.places()) {
        const auto& file = place.source;
        add("Arquivo/Abrir casa ou bairro",file,"",[this,file] { visit({{"source",file}}); },
            file == source ? "Já está aberto." : "",file == source);
    }
    add("Arquivo","Novo bairro...","",[this] { dialogName.clear(); dialog = Dialog::District; });
    add("Arquivo","Nova criatura...","",[this] { createSpecies(); });
    add("Arquivo","Importar modelo...","",[this] { importModel(); });
    add("Arquivo","Importar personagem...","",[this] { castPanel.openImport(); });
    add("Arquivo","Exportar jogo","",[this] {
        if (request("occurrence",house,{{"op","export"}})) notify("Exportando o jogo. Acompanhe em Tarefas.");
    },modified() ? "Salve antes de exportar." : occurrences.exporting() ? "Já está exportando." : "");
    add("Arquivo","Projetos...","",[this] { visit({{"op","projects"}}); });
    add("Arquivo","Salvar","Ctrl+S",[this] { save(); },modified() ? "" : "Não há alterações.");
    add("Arquivo","Validar","",[this] { validate(); });
    add("Arquivo","Reabrir do disco","",[this] { reopen(); });
    add("Arquivo","Sair","Ctrl+Q",[this] { closing = true; });

    add("Editar","Desfazer","Ctrl+Z",[this] { history(false); },canUndo() ? "" : "Nada a desfazer.");
    add("Editar","Refazer","Ctrl+Y",[this] { history(true); },canRedo() ? "" : "Nada a refazer.");
    const bool scene = workspace.scenic();
    auto edit = [&](const char* text, const char* shortcut, Edit what) {
        add("Editar",text,shortcut,[this,what] { editSelection(what); },
            scene ? refusal(what) : "Volte ao espaço Cena para mexer na peça.");
    };
    edit("Duplicar","Ctrl+D",Edit::Duplicate);
    edit("Apagar","Delete",Edit::Remove);
    edit("Renomear","F2",Edit::Rename);
    edit("Voltar ao que foi salvo","",Edit::Restore);
    edit("Agrupar em prefab...","",Edit::Prefab);

    const char* closed = area() ? "Abra uma casa para criar peças." : "";
    auto make = [&](const char* text, const char* op, const char* why) {
        add("Criar",text,"",[this,op,&view] { create(op,view); },why);
    };
    make("Objeto vazio","create_object",closed);
    make("Luz","create_light",closed);
    make("Som","create_sound",closed);
    add("Criar","Regra da cena","",[this] {
        if (workspace.space != Space::Blueprint) workspace.space = Space::Scene;
        recordStudio();
        arrange({{"op","create_rule"},{"house",houses[house]}},{});
    },closed);
    const char* stain = *closed ? closed : Finishes::decalCount(draft,houses[house]) >= Finishes::decalLimit ?
        "Esta casa já tem 8 decalques." : "";
    make("Decalque","create_decal",stain);
    make("Mancha de água","create_water",stain);
    make("Mancha de sangue","create_blood",stain);
    const char* alone = district.empty() ? "Abra um bairro para criar casas, construções e ruas." : "";
    auto found = [&](const char* text, DistrictPanel::Start what) {
        add("Criar",text,"",[this,what] {
            select(-1);
            if (workspace.space != Space::Plan || !districtMap) workspace.space = Space::Scene;
            lots.begin(what);
        },alone);
    };
    found("Casa no bairro",DistrictPanel::Start::House);
    found("Construção de cenário",DistrictPanel::Start::Scenery);
    found("Rua",DistrictPanel::Start::Street);

    for (const auto& tab : tabs)
        add("Ver",tab.name,tab.shortcut,[this,space = tab.space] { go(space); },"",workspace.space == tab.space);
    auto& shown = workspace;
    add("Ver","Lista","",[&shown] { shown.outlineOpen = shown.clean || !shown.outlineOpen; shown.clean = false; },"",
        shown.outlineOpen && !shown.clean);
    add("Ver","Inspetor","",[&shown] { shown.inspectorOpen = shown.clean || !shown.inspectorOpen; shown.clean = false; },"",
        shown.inspectorOpen && !shown.clean);
    add("Ver","Gaveta","Ctrl+B",[&shown] { shown.drawerOpen = shown.clean || !shown.drawerOpen; shown.clean = false; },"",
        shown.drawerOpen && !shown.clean);
    add("Ver","Tela limpa","Ctrl+Espaço",[&shown] { shown.clean = !shown.clean; },"",shown.clean);
    add("Ver","Restaurar disposição","",[&shown] { shown.restore(); });
    for (int i = 0; i < int(std::size(sizes)); ++i)
        add("Ver/Tamanho do texto",std::string("Texto a ")+sizes[i],"",[&shown,i] { shown.textSize = i; },"",shown.textSize == i);
    for (int i = 0; i < int(std::size(debugViews)); ++i)
        add("Ver/Vistas de diagnóstico",debugViews[i],"",[&view,i] { view.debug = i; },"",view.debug == i);
#ifdef VIGILIA_DEVELOPMENT
    add("Ver","Recarregar shaders","F8",[this] { request("shaders",house); });
#endif

    add("Jogar",area() ? "Jogar o bairro" : "Jogar a casa","F5",[this] { play(); });
    add("Jogar","Jogar daqui","Shift+F5",[this,&view] { play(&view); });

    add("Ajuda","Atalhos","F1",[this] { dialog = Dialog::Shortcuts; });
    std::error_code missing;
    add("Ajuda","Manual","",[this] {
        const auto file = std::filesystem::weakly_canonical(manual());
        if (!SDL_OpenURL(("file://"+file.string()).c_str())) notify(std::string("Não foi possível abrir o manual: ")+SDL_GetError());
    },std::filesystem::exists(manual(),missing) ? "" : "O manual não está ao lado desta instalação.");
    add("Ajuda","Sobre a engine","",[this] { dialog = Dialog::About; });
    return list;
}

void Editor::shortcuts(const View& view) {
    const auto& io = ImGui::GetIO();
    if (io.WantCaptureKeyboard || dragging || occurrences.interacting() ||
        ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup)) return;
    auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key,false); };
    if (io.KeyCtrl) {
        if (pressed(ImGuiKey_B)) {
            workspace.drawerOpen = workspace.clean || !workspace.drawerOpen;
            workspace.clean = false;
        }
        if (pressed(ImGuiKey_Space)) workspace.clean = !workspace.clean;
        const bool back = ImGui::IsKeyPressed(ImGuiKey_Z) && !io.KeyShift;
        const bool forward = ImGui::IsKeyPressed(ImGuiKey_Y) || (ImGui::IsKeyPressed(ImGuiKey_Z) && io.KeyShift);
        if (back && canUndo()) history(false);
        if (forward && canRedo()) history(true);
        if (pressed(ImGuiKey_D) && workspace.scenic()) editSelection(Edit::Duplicate);
        for (const auto& tab : tabs)
            if (pressed(ImGuiKey(ImGuiKey_0+(tab.shortcut[5]-'0')))) go(tab.space);
        return;
    }
    if (pressed(ImGuiKey_F1)) dialog = Dialog::Shortcuts;
    if (pressed(ImGuiKey_F5)) play(io.KeyShift ? &view : nullptr);
#ifdef VIGILIA_DEVELOPMENT
    if (pressed(ImGuiKey_F8)) request("shaders",house);
#endif
    if (!workspace.scenic()) return;
    if (pressed(ImGuiKey_F2)) editSelection(Edit::Rename);
    if (pressed(ImGuiKey_Delete) && (selected >= 0 || decal >= 0 || lots.chosenBounds())) editSelection(Edit::Remove);
    for (const auto& [key,tool] : {std::pair{ImGuiKey_1,Handle::Move},{ImGuiKey_2,Handle::Turn},{ImGuiKey_3,Handle::Scale}})
        if (pressed(key)) handle = handle == tool ? Handle::None : tool;
}

// Item de menu, ou submenu quando `menu` traz mais um nível.
void Editor::menuEntries(std::string_view menu, View& view, std::function<void()>& run) {
    const auto table = actions(view);
    auto entry = [&](const Action& action) {
        if (ImGui::MenuItem(action.text.c_str(),*action.shortcut ? action.shortcut : nullptr,action.checked,action.enabled))
            run = action.run;
        if (*action.why && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s",action.why);
    };
    for (size_t i = 0; i < table.size(); ++i) {
        const std::string_view place = table[i].menu;
        if (place == menu) entry(table[i]);
        else if (place.size() > menu.size() && place.starts_with(menu) && place[menu.size()] == '/') {
            const bool shown = ImGui::BeginMenu(table[i].menu+menu.size()+1);
            for (; i < table.size() && table[i].menu == place; ++i) if (shown) entry(table[i]);
            --i;
            if (shown) ImGui::EndMenu();
        }
    }
}

// O menu nasce logo abaixo do botão que o abriu.
template<class Body> void Editor::popup(const char* id, const Area& under, Body&& body) {
    if (!ImGui::IsPopupOpen(id)) return;
    const float room = ImGui::GetIO().DisplaySize.x;
    const bool right = ImGui::GetItemRectMin().x > room*.6f;
    ImGui::SetNextWindowPos({right ? ImGui::GetItemRectMax().x : ImGui::GetItemRectMin().x,under.at.y+under.size.y},
                            ImGuiCond_Always,{right ? 1.f : 0.f,0});
    if (!ImGui::BeginPopup(id)) return;
    body();
    ImGui::EndPopup();
}

void Editor::bar(View& view) {
    panel(workspace.bar,"##barra",centered(workspace.bar),skin::bar);
    const auto& style = ImGui::GetStyle();
    const float gap = style.ItemSpacing.x, height = workspace.bar.size.y;
    constexpr const char* menus[] = {"Arquivo","Editar","Ver","Ajuda"};
    constexpr const char *more = "Menu", *hint = "Comandos", *searchKey = "Ctrl K", *saveLabel = ICON_SAVE "  Salvar",
                         *playText = ICON_PLAY "  Jogar", *playKey = "F5";
    const float square = ImGui::GetFrameHeight();
    auto& mono = *type.mono;
    const auto monoWidth = [&](const char* text) { return mono.CalcTextSizeA(mono.FontSize,FLT_MAX,0,text).x; };

    // Do que cede lugar primeiro ao que cede por último, até caber na largura da janela.
    bool showSearch = true, showKey = true, showSave = true, showSteps = true, showIcons = true, showMenus = true, showTabs = true;
    const float logo = px(22);
    auto left = [&] {
        float w = logo+gap*2;
        if (showMenus) for (const char* name : menus) w += buttonWidth(name);
        else w += menuWidth(more);
        return w;
    };
    const auto tabWidth = [&](const Tab& tab) {
        return ImGui::CalcTextSize(tab.name).x+px(20)+(showIcons ? px(20) : 0);
    };
    float tabMenu = 0; // As abas num menu só: cabe o nome mais longo.
    for (const auto& tab : tabs) tabMenu = std::max(tabMenu,menuWidth(tab.name));
    auto middle = [&] {
        if (!showTabs) return tabMenu;
        float w = 0;
        for (const auto& tab : tabs) w += tabWidth(tab);
        return w;
    };
    const float searchWidth = px(28)+ImGui::CalcTextSize(hint).x+px(18)+monoWidth(searchKey)+px(8);
    auto playWidth = [&] {
        ImGui::PushFont(type.bold);
        const float w = buttonWidth(playText);
        ImGui::PopFont();
        return w+(showKey ? monoWidth(playKey)+px(8) : 0);
    };
    auto right = [&] {
        return (showSearch ? searchWidth : square)+(showSteps ? 2*square+gap : 0)+gap+(showSave ? buttonWidth(saveLabel) : square)+gap+
               playWidth()+px(1)+square;
    };
    const float room = workspace.bar.size.x-2*style.WindowPadding.x;
    for (bool* item : {&showKey,&showSearch,&showSave,&showIcons,&showSteps,&showMenus,&showTabs}) {
        if (left()+middle()+right()+4*gap <= room) break;
        *item = false;
    }

    std::function<void()> run;
    auto& list = *ImGui::GetWindowDrawList();
    ImGui::BeginDisabled(dragging || occurrences.interacting());
    if (ImGui::InvisibleButton("##projetos",{logo,square})) visit({{"op","projects"}});
    ImGui::SetItemTooltip("Baraggan Engine   Voltar aos projetos");
    {
        const ImVec2 low = ImGui::GetItemRectMin();
        list.AddText(type.mark,type.mark->FontSize,{low.x,low.y+(square-type.mark->FontSize)*.5f},ImGui::GetColorU32(accent),ICON_BRAND);
        const float x = low.x+logo+gap;
        list.AddLine({x,low.y+px(4)},{x,low.y+square-px(4)},ImGui::GetColorU32(skin::line));
    }
    ImGui::SameLine(0,gap*2);
    if (showMenus) {
        const bool browsing = std::ranges::any_of(menus,[](const char* name) { return ImGui::IsPopupOpen(name); });
        for (const char* name : menus) {
            if (choice(name,ImGui::IsPopupOpen(name)) || (browsing && !ImGui::IsPopupOpen(name) &&
                    ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup))) ImGui::OpenPopup(name);
            popup(name,workspace.bar,[&] { menuEntries(name,view,run); });
            ImGui::SameLine(0,0);
        }
    } else {
        if (menuArrow(more,0,true)) ImGui::OpenPopup("##mais");
        popup("##mais",workspace.bar,[&] {
            for (const char* name : menus) if (ImGui::BeginMenu(name)) {
                menuEntries(name,view,run);
                ImGui::EndMenu();
            }
        });
        ImGui::SameLine(0,0);
    }

    // As abas ficam no meio da janela enquanto os vizinhos deixam.
    const float from = ImGui::GetCursorPosX()+gap, rightAt = workspace.bar.size.x-style.WindowPadding.x-right();
    ImGui::SetCursorPosX(std::max(from,std::min((workspace.bar.size.x-middle())*.5f,rightAt-middle()-gap)));
    if (showTabs) for (const auto& tab : tabs) {
        const bool chosen = workspace.space == tab.space;
        const float y = ImGui::GetCursorPosY(), width = tabWidth(tab);
        ImGui::SetCursorPosY(0);
        if (ImGui::InvisibleButton(tab.name,{width,height})) go(tab.space);
        ImGui::SetItemTooltip("%s",tab.shortcut);
        const ImVec2 low = ImGui::GetItemRectMin();
        const bool over = ImGui::IsItemHovered();
        // De alto a baixo: a faixa da aba passa do recuo da barra.
        list.PushClipRect(low,{low.x+width,low.y+height});
        if (chosen || over) list.AddRectFilled(low,{low.x+width,low.y+height},ImGui::GetColorU32(chosen ? skin::strip : skin::rgb(0x1f2428)));
        if (chosen) list.AddRectFilled(low,{low.x+width,low.y+px(2)},ImGui::GetColorU32(accent));
        const float top = low.y+std::floor((height-ImGui::GetFontSize())*.5f);
        float x = low.x+px(10);
        if (showIcons) {
            list.AddText({x,top},ImGui::GetColorU32(chosen ? accent : skin::soft),tab.icon);
            x += px(20);
        }
        list.AddText({x,top},ImGui::GetColorU32(chosen || over ? skin::text : skin::soft),tab.name);
        list.PopClipRect();
        ImGui::SameLine(0,0);
        ImGui::SetCursorPosY(y);
    } else {
        const auto now = std::ranges::find(tabs,workspace.space,&Tab::space);
        if (menuArrow(now->name,tabMenu)) ImGui::OpenPopup("##espacos");
        popup("##espacos",workspace.bar,[&] {
            for (const auto& tab : tabs)
                if (ImGui::MenuItem(tab.name,tab.shortcut,workspace.space == tab.space)) go(tab.space);
        });
        ImGui::SameLine();
    }

    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),rightAt));
    if (showSearch) {
        ImGui::PushStyleColor(ImGuiCol_Button,skin::rgb(0x20252a));
        if (ImGui::Button("##buscar",{searchWidth,0})) openPalette();
        ImGui::PopStyleColor();
        const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        const float y = low.y+style.FramePadding.y;
        const ImU32 faint = ImGui::GetColorU32(skin::dim);
        list.AddText({low.x+px(7),y},faint,ICON_SEARCH);
        list.AddText({low.x+px(27),y},faint,hint);
        list.AddText(&mono,mono.FontSize,{high.x-px(8)-monoWidth(searchKey),y+px(1)},faint,searchKey);
    } else if (choice(ICON_SEARCH "##buscar",false,{square,0})) openPalette();
    ImGui::SetItemTooltip("Buscar uma peça ou executar um comando   Ctrl+K");
    ImGui::SameLine();
    if (showSteps) for (const bool forward : {false,true}) {
        ImGui::BeginDisabled(forward ? !canRedo() : !canUndo());
        if (choice(forward ? ICON_REDO_2 "##refazer" : ICON_UNDO_2 "##desfazer",false,{square,0})) history(forward);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(forward ? "Refazer   Ctrl+Y" : "Desfazer   Ctrl+Z");
        ImGui::SameLine(0,forward ? gap : 0);
    }
    const bool pendingWork = modified();
    ImGui::BeginDisabled(!pendingWork);
    if (showSave ? choice(saveLabel) : choice(ICON_SAVE "##salvar",false,{square,0})) save();
    if (pendingWork) {
        const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        list.AddCircleFilled({showSave ? low.x+px(21) : high.x-px(4),low.y+px(6)},px(3),ImGui::GetColorU32(skin::notice));
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(pendingWork ? "Salvar   Ctrl+S" : "Tudo está salvo.");
    ImGui::SameLine(0,gap);

    ImGui::PushStyleColor(ImGuiCol_Button,skin::rgb(0x263932));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,skin::primary);
    ImGui::PushStyleColor(ImGuiCol_Border,skin::rgb(0x385348));
    ImGui::PushStyleColor(ImGuiCol_Text,skin::rgb(0xcaf4e5));
    ImGui::PushFont(type.bold);
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign,{0,.5f});
    if (ImGui::Button(playText,{playWidth(),0})) play();
    ImGui::PopStyleVar();
    ImGui::PopFont();
    if (showKey) {
        const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        list.AddText(&mono,mono.FontSize,{high.x-px(8)-monoWidth(playKey),low.y+style.FramePadding.y+px(1)},ImGui::GetColorU32(skin::dim),playKey);
    }
    ImGui::SetItemTooltip("Testa %s, inclusive o que não foi salvo   F5",area() ? "o bairro" : "a casa");
    ImGui::SameLine(0,px(1));
    if (ImGui::Button(ICON_CHEVRON_DOWN "##jogar",{square,0})) ImGui::OpenPopup("##formas");
    ImGui::PopStyleColor(4);
    popup("##formas",workspace.bar,[&] {
        menuEntries("Jogar",view,run);
        ImGui::Separator();
        perform(occurrences.playMenu(dirty()));
    });
    ImGui::EndDisabled();
    ImGui::End();
    if (run) run();
}

// O lugar aberto, no alto da lista, e o título do inspetor.
void Editor::headers(View& view) {
    std::function<void()> run;
    if (workspace.place.size.x > 0) {
        panel(workspace.place,"##lugar",centered(workspace.place));
        const std::string home = area() ? "Bairro inteiro" : "Casa "+houses[house];
        const std::string file = std::filesystem::path(source).stem().string();
        ImGui::BeginDisabled(dragging || occurrences.interacting());
        const ImVec2 low = ImGui::GetCursorScreenPos();
        const float width = std::max(1.f,ImGui::GetContentRegionAvail().x), height = ImGui::GetFrameHeight();
        if (choice("##casas_abrir",ImGui::IsPopupOpen("##casas"),{width,0})) ImGui::OpenPopup("##casas");
        ImGui::SetItemTooltip("%s",source.c_str());
        popup("##casas",workspace.place,[&] {
            if (!district.empty() && ImGui::MenuItem("Bairro inteiro",nullptr,area()) && !area())
                visit({{"source",source},{"casa",nullptr}});
            for (uint32_t i = 0; i < houses.size(); ++i)
                if (ImGui::MenuItem(("Casa "+houses[i]).c_str(),nullptr,house == i) && house != i)
                    visit({{"source",source},{"casa",houses[i]}});
            ImGui::SeparatorText("Outros arquivos");
            for (const auto& place : occurrences.places()) {
                if (place.source != source && ImGui::MenuItem(place.source.c_str())) visit({{"source",place.source}});
            }
        });
        auto& list = *ImGui::GetWindowDrawList();
        const float y = low.y+std::floor((height-ImGui::GetFontSize())*.5f), end = low.x+width-px(22);
        list.AddText({low.x+px(2),y},ImGui::GetColorU32(skin::rgb(0xdcc39a)),ICON_FOLDER_OPEN);
        list.AddText({low.x+width-px(18),y},ImGui::GetColorU32(skin::soft),ICON_CHEVRON_DOWN);
        const std::string shown = home+"   "+file;
        ImGui::RenderTextEllipsis(&list,{low.x+px(24),y},{end,low.y+height},end,end,shown.c_str(),nullptr,nullptr);
        ImGui::EndDisabled();
        ImGui::End();
    }
    if (workspace.heading.size.x > 0) {
        panel(workspace.heading,"##titulo do inspetor",centered(workspace.heading));
        title(workspace.space == Space::Creatures ? creatures.heading().c_str() : "Inspetor");
        const float side = ImGui::GetFrameHeight();
        ImGui::SameLine(workspace.heading.size.x-ImGui::GetStyle().WindowPadding.x-side);
        if (choice(ICON_SLIDERS_HORIZONTAL "##disposicao",false,{side,0})) ImGui::OpenPopup("##disposicao");
        ImGui::SetItemTooltip("Painéis e tamanho do texto");
        popup("##disposicao",workspace.heading,[&] {
            for (const auto& action : actions(view)) {
                const std::string_view menu = action.menu;
                const bool layout = menu == "Ver" && (action.text == "Lista" || action.text == "Inspetor" ||
                                                      action.text == "Tela limpa" || action.text == "Restaurar disposição");
                if (!layout && menu != "Ver/Tamanho do texto") continue;
                if (ImGui::MenuItem(action.text.c_str(),*action.shortcut ? action.shortcut : nullptr,action.checked)) run = action.run;
            }
        });
        ImGui::End();
    }
    if (run) run();
}

void Editor::playBar() {
    panel(workspace.bar,"##barra do teste",centered(workspace.bar),skin::bar);
    const auto& style = ImGui::GetStyle();
    const bool paused = mode == Paused;
    constexpr const char *back = ICON_ARROW_LEFT "  Voltar ao editor", *pause = ICON_PAUSE "  Pausar  F6", *proceed = ICON_PLAY "  Retomar  F6",
                         *stop = ICON_SQUARE "  Parar  Esc", *numbers = ICON_CHART_NO_AXES_COMBINED "  Estatísticas";
    const float wide = std::max(buttonWidth(pause),buttonWidth(proceed));
    const float at = workspace.bar.size.x-style.WindowPadding.x-buttonWidth(numbers)-wide-buttonWidth(stop)-2*style.ItemSpacing.x;
    auto& list = *ImGui::GetWindowDrawList();
    list.AddRectFilled(workspace.bar.at,{workspace.bar.at.x+workspace.bar.size.x,workspace.bar.at.y+px(2)},ImGui::GetColorU32(paused ? skin::notice : skin::jade));
    const ImVec2 low = ImGui::GetCursorScreenPos();
    list.AddText(type.mark,type.mark->FontSize,{low.x,low.y+(ImGui::GetFrameHeight()-type.mark->FontSize)*.5f},ImGui::GetColorU32(accent),ICON_BRAND);
    ImGui::Dummy({px(26),ImGui::GetFrameHeight()});
    ImGui::SameLine();
    const bool leave = choice(back);
    ImGui::SameLine(0,px(12));
    const std::string where = std::string(paused ? "Pausado" : "Teste no editor")+"  ·  "+
        (area() ? std::string("Bairro inteiro") : "Casa "+houses[house])+"  ·  Nada do que acontece aqui é gravado";
    textLine("##onde",where,paused ? skin::notice : skin::soft,std::max(px(20),at-ImGui::GetCursorPosX()-px(8)),false);
    ImGui::SameLine(at);
    if (choice(numbers,statistics)) statistics = !statistics;
    ImGui::SameLine();
    if (ImGui::Button(paused ? proceed : pause,{wide,0}) || ImGui::IsKeyPressed(ImGuiKey_F6,false))
        mode = paused ? Playing : Paused;
    ImGui::SameLine();
    redButton();
    if (ImGui::Button(stop) || leave || closing) mode = Editing;
    ImGui::PopStyleColor(4);
    ImGui::End();
}

void Editor::dividers() {
    workspace.resizing = false;
    constexpr const char* names[] = {"##divisória da lista","##divisória do inspetor","##divisória da gaveta"};
    for (int i = 0; i < Workspace::Edges; ++i) {
        const auto [area,vertical] = workspace.dividers[i];
        if (area.size.x <= 0 || area.size.y <= 0) continue;
        panel(area,names[i],{0,0},skin::edge);
        ImGui::InvisibleButton("##arrastar",area.size);
        const bool active = ImGui::IsItemActive(), over = active || ImGui::IsItemHovered();
        if (over) {
            ImGui::SetMouseCursor(vertical ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
            ImGui::GetWindowDrawList()->AddRectFilled(area.at,{area.at.x+area.size.x,area.at.y+area.size.y},
                                                      ImGui::GetColorU32(active ? accent : skin::jade));
        }
        if (active) {
            const auto mouse = ImGui::GetIO().MousePos;
            workspace.resizing = true;
            if (ImGui::IsMouseDragging(0,1)) workspace.drag(Workspace::Edge(i),vertical ? mouse.x : mouse.y);
        }
        ImGui::End();
    }
    if (!workspace.remember()) notify("Não foi possível guardar a disposição dos painéis.");
}

void Editor::statusBar() {
    panel(workspace.status,"##estado",centered(workspace.status),skin::foot);
    const bool pendingWork = modified();
    if (const double now = ImGui::GetTime(); !pendingWork) unsavedItems = 0;
    else if (unsavedItems == 0 || now >= counted+.3) {
        counted = now;
        unsavedItems = std::max(1,countUnsaved()+int(occurrences.dirty())+int(creatures.dirty()));
    }
    const float gap = px(12), end = workspace.status.size.x-ImGui::GetStyle().WindowPadding.x;
    const auto divide = [&] {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine({at.x,at.y+px(4)},{at.x,at.y+ImGui::GetFrameHeight()-px(4)},ImGui::GetColorU32(skin::line));
        ImGui::Dummy({px(1),ImGui::GetFrameHeight()});
        ImGui::SameLine(0,gap);
    };

    // As gavetas: a mesma aba fecha a que está aberta.
    size_t errors = 0;
    for (const auto& entry : problems.all()) errors += entry.level == Problem::Level::Error;
    const size_t amount = problems.all().size();
    const Task* task = nullptr;
    for (const auto& entry : tasks.all()) if (entry.state == Task::State::Running) task = &entry;
    const auto tab = [&](Shelf which, const std::string& text, const ImVec4* tint) {
        const bool open = workspace.drawerOpen && !workspace.clean && shelf == which;
        if (tint) ImGui::PushStyleColor(ImGuiCol_Text,*tint);
        const bool pressed = tint && !open ? tintedChoice(text.c_str()) : choice(text.c_str(),open);
        if (tint) ImGui::PopStyleColor();
        ImGui::SameLine(0,px(2));
        if (!pressed) return;
        shelf = which;
        workspace.drawerOpen = !open;
        workspace.clean = false;
    };
    tab(Shelf::Library,ICON_LIBRARY "  Biblioteca###biblioteca",nullptr);
    tab(Shelf::Problems,ICON_TRIANGLE_ALERT "  Problemas"+(amount ? "  "+std::to_string(amount) : std::string())+"###problemas",
        errors ? &warning : amount ? &skin::notice : nullptr);
    if (problems.all().size()) {
        const auto worst = std::ranges::find(problems.all(),errors ? Problem::Level::Error : Problem::Level::Notice,&Problem::level);
        ImGui::SetItemTooltip("%s%s%s",worst->text.c_str(),worst->fix.empty() ? "" : "\n\nComo resolver: ",worst->fix.c_str());
    }
    tab(Shelf::Tasks,ICON_LIST_CHECKS "  Tarefas"+(task ? "  "+task->title : std::string())+"###tarefas",task ? &accent : nullptr);
    ImGui::SameLine(0,gap);
    divide();

    // Da direita para a esquerda: gravação, atalhos, ocorrência e projeto.
    const std::string saving = !pendingWork ? ICON_CHECK "  Em disco" : unsavedItems == 1 ? "1 alteração não salva" :
        std::to_string(unsavedItems)+" alterações não salvas";
    constexpr const char* keysText = ICON_KEYBOARD "  Atalhos";
    const std::string file = std::filesystem::path(source).stem().string(), open = occurrences.opened();
    const std::string where = open.empty() ? file : file+"   /   "+open;
    const float stateWidth = ImGui::CalcTextSize(saving.c_str()).x, whereWidth = ImGui::CalcTextSize(where.c_str()).x;
    const float tail = whereWidth+buttonWidth(keysText)+stateWidth+4*gap;

    const std::string& now = Editor::notice();
    std::string text = now;
    if (text.empty()) switch (workspace.space) {
    case Space::Plan: text = districtMap ? "Roda: zoom  ·  Botão do meio: deslocar  ·  Esc: cancelar ou voltar à Cena" :
                                           "Medidas em metros  ·  Roda: zoom  ·  Botão do meio: deslocar  ·  Esc: cancelar ou voltar à Cena"; break;
    case Space::Blueprint: text = "Ligue a saída de um nó à entrada de outro  ·  Esc: cancelar a ligação ou voltar à Cena"; break;
    case Space::Creatures: text = "Arraste: girar  ·  Roda: zoom  ·  Botão do meio: deslocar  ·  F: enquadrar  ·  "
                                  "Esc: parar de marcar ou voltar à Cena"; break;
    default:
        if (selected >= 0 && gripAllowed(0)) {
            switch (handle) {
            case Handle::None: text = "Arraste a peça para mover"; break;
            case Handle::Move: text = "Arraste a seta X, Y ou Z"; break;
            case Handle::Turn: text = gripAllowed(3) ? "Arraste o anel para girar" : "Esta peça não gira"; break;
            case Handle::Scale: text = gripAllowed(4) ? "Arraste a alça para mudar a escala" : "Esta peça não muda de escala"; break;
            }
            text += snap ? "  ·  Alt: sem ímã  ·  " : "  ·  ";
        } else if (selected >= 0 && locked.contains(objects[selected].id)) text = "Peça travada  ·  ";
        if (lots.chosenBounds()) text = "Arraste para mover  ·  Puxe os cantos para mudar o tamanho  ·  ";
        if (selected >= 0 || lots.chosenBounds()) text += "F: enquadrar  ·  ";
        if (selected >= 0 || !rule.empty() || decal >= 0 || !element.empty() || surface.layer >= 0 ||
            !occurrences.selection().empty() || lots.active())
            text += "Esc: soltar a seleção  ·  ";
        else text = area() ? "Clique numa casa, construção ou rua  ·  F: ver o bairro todo  ·  " : "Clique numa peça ou superfície  ·  ";
        text += "Botão direito: olhar  ·  WASD, Q e E: voar";
    }
    const float free = end-ImGui::GetCursorPosX()-gap;
    const bool full = free-tail > px(160);
    const float space = free-(full ? tail : stateWidth+gap);
    if (space > px(40)) {
        textLine("##aviso",text,now.empty() ? skin::dim : skin::text,space,false);
        ImGui::SameLine(0,gap);
    }
    if (full) {
        ImGui::SetCursorPosX(end-tail+gap);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(skin::soft,"%s",where.c_str());
        ImGui::SameLine(0,gap);
        divide();
        if (choice(keysText)) dialog = Dialog::Shortcuts;
        ImGui::SetItemTooltip("F1");
    }
    ImGui::SameLine(end-stateWidth);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(pendingWork ? skin::notice : skin::rgb(0x9abfb0),"%s",saving.c_str());
    ImGui::End();
}

void Editor::dialogs() {
    const auto size = ImGui::GetIO().DisplaySize;
    auto modal = [&](const char* title, bool now, auto&& body) {
        if (now) ImGui::OpenPopup(title);
        ImGui::SetNextWindowPos({size.x*.5f,size.y*.5f},ImGuiCond_Always,{.5f,.5f});
        ImGui::SetNextWindowSizeConstraints({px(420),0},{size.x*.94f,size.y*.92f});
        bool open = true; // O X do título também fecha.
        if (!ImGui::BeginPopupModal(title,&open,ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) return;
        body();
        ImGui::EndPopup();
    };
    auto danger = [](const char* text) {
        redButton();
        const bool pressed = ImGui::Button(text);
        ImGui::PopStyleColor(4);
        return pressed;
    };
    // Nome digitado, com o motivo visível enquanto não serve.
    auto ask = [&](const char* text, const char* confirm, const char* problem) {
        ImGui::TextUnformatted(text);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool enter = inputText("##nome","Nome",dialogName,-FLT_MIN,ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::TextDisabled("%s",*problem ? problem : " ");
        foot({"Cancelar",confirm});
        if (choice("Cancelar")) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        ImGui::BeginDisabled(*problem);
        const bool accepted = (primary(confirm) || enter) && !*problem;
        ImGui::EndDisabled();
        if (accepted) ImGui::CloseCurrentPopup();
        return accepted;
    };

    modal("Atalhos",dialog == Dialog::Shortcuts,[&] {
        if (ImGui::BeginTable("##teclas",2,ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
            for (const auto& [combination,what] : keys) {
                ImGui::TableNextColumn();
                ImGui::PushFont(type.mono);
                ImGui::TextColored(accent,"%s",combination);
                ImGui::PopFont();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(what);
            }
            ImGui::EndTable();
        }
        foot({"Fechar"});
        if (primary("Fechar")) ImGui::CloseCurrentPopup();
    });
    bool asked = dialog == Dialog::About;
    ui::about(asked,VIGILIA_VERSION,"Vulkan");
    modal("Novo bairro",dialog == Dialog::District,[&] {
        const std::string file = dialogName+".json";
        const bool taken = std::ranges::any_of(occurrences.places(),[&](const auto& place) { return place.source == file; });
        if (ask("O bairro nasce com uma casa jogável.","Criar",
                !named(dialogName) ? "Informe um nome sem barras nem espaços nas pontas." : taken ? "Já existe um arquivo com este nome." : ""))
            visit({{"new",dialogName}});
    });
    modal("Salvar como prefab",dialog == Dialog::Prefab,[&] {
        const auto prefabs = draft.find("prefabs");
        const std::string text = selection.size() == 1 ? "1 modelo selecionado" : std::to_string(selection.size())+" modelos selecionados";
        if (ask(text.c_str(),"Salvar",!named(dialogName) ? "Informe um nome sem barras nem espaços nas pontas." :
                prefabs != draft.end() && prefabs->contains(dialogName) ? "Já existe um prefab com este nome." : ""))
            arrange({{"op","prefab"},{"name",dialogName},{"selection",selection}},{});
    });
    modal("Criar regra da cena",dialog == Dialog::Rule,[&] {
        if (ask("Este pronto vale para a cena inteira. Ele entra numa regra nova da casa.","Criar regra",
                dialogName.find_first_not_of(" \t") == dialogName.npos ? "Informe o nome da regra." : ""))
            createRule(dialogName,offered);
    });
    modal("Confirmar troca de categoria",dialog == Dialog::Category,[&] {
        ImGui::TextUnformatted("Este NPC possui falas cadastradas.");
        ImGui::TextUnformatted("Trocar de categoria vai apagar as falas deste objeto.");
        foot({"Cancelar","Trocar e apagar falas"});
        if (choice("Cancelar")) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (danger("Trocar e apagar falas")) {
            arrange({{"op","category"},{"id",pendingCatId},{"category",pendingCatTarget}},{});
            ImGui::CloseCurrentPopup();
        }
    });
    dialog = Dialog::None;

    const bool pendingWork = modified(), leaving = closing;
    closing = false;
    if (!pendingWork && leaving) quit = true;
    modal("Sair do editor?",pendingWork && leaving,[&] {
        std::string where;
        int left = int(dirty())+int(occurrences.dirty())+int(creatures.dirty());
        for (const auto& [unsaved,name] : {std::pair{dirty(),"na cena"},{occurrences.dirty(),"na ocorrência"},{creatures.dirty(),"na criatura"}})
            if (unsaved) where += std::string(where.empty() ? "" : left == 1 ? " e " : ", ")+name, --left;
        ImGui::Text("Há alterações não salvas %s.",where.c_str());
        foot({"Cancelar","Descartar","Salvar e sair"});
        if (choice("Cancelar")) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (danger("Descartar")) {
            ImGui::CloseCurrentPopup();
            quit = true;
        }
        ImGui::SameLine();
        if (primary("Salvar e sair")) {
            ImGui::CloseCurrentPopup();
            quit = save();
        }
    });
}

void Editor::draw(View& view) {
    auto& io = ImGui::GetIO();
    if (mode != Editing) {
        if (workspace.space != Space::Play) {
            resume = workspace.space;
            problems.report("teste",{}); // Começou outro teste.
            applyHidden(); // Teste: as peças ocultas no editor voltam.
        }
        workspace.space = Space::Play;
    } else if (workspace.space == Space::Play) {
        workspace.space = resume;
        applyHidden();
    }
    if (area()) districtMap = true;
    else if (district.empty()) districtMap = false;
    type = fonts[size_t(workspace.textSize)];
    ImGui::PushFont(type.text);
    const ImGuiStyle game = ImGui::GetStyle(); // O jogo desenha a interface dele com outro estilo.
    skin::apply(ImGui::GetStyle(),px(1));
    workspace.arrange(io.DisplaySize,px(1));
    frameScene(view);

    // Cada Esc desfaz um só passo; um campo em edição consome o seu.
    bool escape = !ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape,false);
    if (escape && ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup)) {
        ImGui::ClosePopupToLevel(ImGui::GetCurrentContext()->OpenPopupStack.Size-1,true);
        escape = false;
    } else if (escape && dragging) {
        transform(objects[selected],start);
        dragging = escape = false;
    }
    if (mode == Editing && io.KeyCtrl && !dragging && !occurrences.interacting() && !ImGui::GetTopMostPopupModal()) {
        const bool leaving = ImGui::IsKeyPressed(ImGuiKey_Q,false);
        if (leaving || ImGui::IsKeyPressed(ImGuiKey_S,false)) {
            command = leaving ? Command::Quit : Command::Save;
            settling = 2;
            ImGui::ClearActiveID();
        }
    }
    if (moved && !dragging && !ImGui::IsAnyItemActive()) {
        moved = false; // Uma recusa não se repete a cada quadro.
        request("show",house);
    }
    if (pending && ImGui::GetTime() >= nextCheck && !dragging && !ImGui::IsAnyItemActive()) {
        nextCheck = ImGui::GetTime()+.25;
        if (request("ready",house)) {
            pending = false;
            request("show",house);
        }
    }

    if (mode != Editing) {
        playBar();
        if (escape) mode = Editing;
        if (mode == Editing && !sheet.is_null() && !sheet.at("damage").at("hits").empty())
            request("construct",house,{{"op","resetDamage"}});
    } else {
        shortcuts(view);
        bar(view);
    }
    if (mode == Editing && workspace.space != Space::Play) {
        lines();
        headers(view);
        if (workspace.strip.size.x > 0) {
            panel(workspace.strip,"##faixa",{px(3),px(4)});
            const float side = workspace.strip.size.x-px(6);
            if (choice(ICON_LIST "##lista",workspace.outlineOpen,{side,side})) workspace.outlineOpen = !workspace.outlineOpen;
            ImGui::SetItemTooltip("Lista");
            ImGui::End();
        }
        if (workspace.space == Space::Plan) {
            Workspace drawing = workspace;
            if (workspace.outline.size.x > 0) { // O título e o que a planta mostra ficam no alto da lista.
                Area top = workspace.outline;
                const auto& style = ImGui::GetStyle();
                top.size.y = std::min(top.size.y,style.WindowPadding.y+ImGui::GetFrameHeight()*(district.empty() ? 1.f : 2.f)+style.ItemSpacing.y);
                panel(top,"##mapa",style.WindowPadding,skin::panel);
                title("Planta");
                if (!district.empty()) for (const bool all : {false,true}) {
                    ImGui::BeginDisabled(!all && area());
                    if (choice(all ? ICON_MAP "  Bairro" : ICON_HOUSE "  Casa",districtMap == all)) districtMap = all;
                    ImGui::EndDisabled();
                    if (!all && area() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        ImGui::SetTooltip("Abra uma casa para ver a planta dela.");
                    ImGui::SameLine(0,px(2));
                }
                ImGui::End();
                drawing.outline.at.y += top.size.y;
                drawing.outline.size.y -= top.size.y;
            }
            if (districtMap) {
                reshape(lots.draw(district,true,drawing));
            } else {
                const std::string before = element;
                const auto action = plan.draw(sheet,view,drawing,element);
                if (!action.is_null()) {
                    if (action.at("op") == "focus") {
                        chooseElement(element);
                        workspace.space = Space::Scene;
                        focus(view);
                    } else construct(action);
                }
                if (element != before && (action.is_null() || action.at("op") != "focus")) chooseElement(element);
                viewport(view);
            }
        } else if (workspace.space == Space::Blueprint) graphSpace(view);
        else if (workspace.space == Space::Creatures) creatureSpace();
        else {
            sceneTools(view);
            viewport(view);
            canvasWidgets(view);
            if (workspace.space == Space::Test) {
                testList(view);
                testInspector(view);
            } else {
                if (workspace.space == Space::Occurrences) occurrenceList(view);
                else outline(view);
                inspector(view);
            }
        }
        drawer(view);
        if (workspace.compact && !ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup))
            for (const auto* area : {&workspace.place,&workspace.outline,&workspace.drawer}) front(*area);
        palette(view);
        if (dialoguePanel.expanded(draft)) recordStudio();
        if (ImGui::IsMouseReleased(0) || ImGui::IsKeyPressed(ImGuiKey_Enter,false)) recordStudio();
        if (command != Command::None && --settling == 0) {
            recordStudio();
            if (command == Command::Quit) closing = true;
            else if (modified()) save();
            command = Command::None;
        }
        statusBar();
        dividers();
        if (escape) {
            if ((workspace.space == Space::Blueprint && graph.cancelConnection()) || plan.cancelInteraction() ||
                lots.cancelInteraction() || occurrences.cancelInteraction() ||
                (workspace.space == Space::Creatures && creatures.cancelInteraction())) {}
            else if (workspace.compact && (workspace.outlineOpen || workspace.drawerOpen))
                workspace.outlineOpen = workspace.drawerOpen = false;
            else if (workspace.space != Space::Scene) workspace.space = Space::Scene;
            else if (selected >= 0 || !rule.empty() || decal >= 0 || !element.empty() || surface.layer >= 0 ||
                     !occurrences.selection().empty())
                select(-1);
            else if (lots.active()) lots.release();
            else {
                select(-1); // Solta também o item da Biblioteca.
                workspace.clean = false;
            }
        }
        if (!occurrences.selection().empty()) rule.clear(); // Um ponto da ocorrência toma o inspetor.
        switching(view);
        arrivalBanner();
        followCreatures();
        followCast(view);
    }
    dialogs();
    ImGui::GetStyle() = game;
    ImGui::PopFont();
}
} // namespace venn
