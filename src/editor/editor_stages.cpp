#include "editor.hpp"
#include "../ui/editor_ui.hpp"
#include "../render/renderer.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <limits>
#include <string>

// Espaços Ocorrências e Teste, e o que flutua sobre a cena em todos os espaços 3D.
namespace venn {
using glm::vec3;
using namespace ui;
namespace {
struct Tool { const char *icon, *name, *key, *what; };
constexpr Tool tools[] = { // Mesma ordem de Editor::Handle.
    {ICON_MOUSE_POINTER_2,"Selecionar","","Escolhe a peça e a arrasta pelo piso"},
    {ICON_MOVE,"Mover","1","Setas nos eixos X, Y e Z"},
    {ICON_ROTATE_3D,"Girar","2","Anel em volta da peça"},
    {ICON_SCALING,"Escala","3","Alça que aumenta e diminui a peça por igual"},
};

void side(const Area& area, const char* name) {
    ImGui::SetNextWindowPos(area.at);
    ImGui::SetNextWindowSize(area.size);
    ImGui::Begin(name,nullptr,fixed & ~ImGuiWindowFlags_NoScrollbar);
}
} // namespace

void Editor::roomMap(View& view) {
    constexpr float storey = 3; // Altura de um pavimento da planta, em metros.
    const auto& rooms = sheet.at("rooms");
    int highest = 0;
    for (const auto& room : rooms) highest = std::max(highest,int(room.value("floor",0.0)));
    const int floor = std::clamp(int(std::floor(view.eye.y/storey)),0,highest);
    struct Cell { const Json* row; glm::vec2 low, high; };
    std::vector<Cell> cells;
    glm::vec2 least{std::numeric_limits<float>::max()}, most{-least};
    const Cell* here = nullptr;
    for (const auto& room : rooms) {
        if (int(room.value("floor",0.0)) != floor) continue;
        const auto& r = room.at("rect");
        const glm::vec2 a{r.at(0).get<float>(),r.at(1).get<float>()}, b{r.at(2).get<float>(),r.at(3).get<float>()};
        cells.push_back({&room,glm::min(a,b),glm::max(a,b)});
        least = glm::min(least,cells.back().low);
        most = glm::max(most,cells.back().high);
    }
    const glm::vec2 eye{view.eye.x,view.eye.z};
    for (const auto& cell : cells)
        if (glm::all(glm::greaterThanEqual(eye,cell.low)) && glm::all(glm::lessThanEqual(eye,cell.high))) here = &cell;

    const ImVec2 at{workspace.outline.at.x,ImGui::GetCursorScreenPos().y};
    const ImVec2 size{workspace.outline.size.x,workspace.outline.at.y+workspace.outline.size.y-at.y};
    auto& list = *ImGui::GetWindowDrawList();
    const float head = ImGui::GetFrameHeight(), pad = px(9), y = at.y+ImGui::GetStyle().FramePadding.y;
    list.AddRectFilled(at,{at.x+size.x,at.y+head},ImGui::GetColorU32(skin::band));
    char height[24];
    std::snprintf(height,sizeof(height),"%+.2f m",double(storey)*floor);
    if (floor == 0) std::snprintf(height,sizeof(height),"0,00 m");
    if (char* dot = std::strchr(height,'.')) *dot = ',';
    const float wide = ImGui::CalcTextSize(height).x;
    clipped({at.x+pad,y},at.x+size.x-wide-2*pad,ImGui::GetColorU32(skin::text),
            here ? here->row->value("name",std::string("Cômodo")) : floor ? std::to_string(floor)+"º andar" : "Térreo");
    list.AddText({at.x+size.x-wide-pad,y},ImGui::GetColorU32(skin::dim),height);
    if (cells.empty()) return;

    const ImVec2 room{size.x-2*pad,size.y-head-2*pad};
    const glm::vec2 span = glm::max(most-least,glm::vec2(1));
    const float scale = std::min(room.x/span.x,room.y/span.y);
    const ImVec2 origin{at.x+pad+(room.x-span.x*scale)*.5f,at.y+head+pad+(room.y-span.y*scale)*.5f};
    const auto place = [&](glm::vec2 p) { return ImVec2{origin.x+(p.x-least.x)*scale,origin.y+(p.y-least.y)*scale}; };
    const Json* chosen = nullptr;
    for (const auto& cell : cells) {
        const ImVec2 low = place(cell.low), high = place(cell.high);
        const std::string id = cell.row->at("id");
        ImGui::SetCursorScreenPos(low);
        ImGui::PushID(id.c_str());
        if (ImGui::InvisibleButton("##comodo",{std::max(1.f,high.x-low.x),std::max(1.f,high.y-low.y)})) chosen = cell.row;
        const bool over = ImGui::IsItemHovered();
        ImGui::SetItemTooltip("%s\nAbrir na Planta",cell.row->value("name",id).c_str());
        ImGui::PopID();
        list.AddRectFilled(low,high,ImGui::GetColorU32(&cell == here ? skin::primary : over ? skin::strip : skin::field));
        list.AddRect(low,high,ImGui::GetColorU32(id == element ? accent : skin::rgb(0x6b7a82)),0,0,px(1));
    }
    if (here) { // De onde se olha, e para onde.
        const ImVec2 p = place(eye);
        const glm::vec2 way = glm::vec2(view.forward.x,view.forward.z)*px(9)/std::max(.05f,glm::length(glm::vec2(view.forward.x,view.forward.z)));
        list.AddLine(p,{p.x+way.x,p.y+way.y},ImGui::GetColorU32(accent),px(1.4f));
        list.AddCircleFilled(p,px(2.6f),ImGui::GetColorU32(accent));
    }
    if (chosen) goTo(chosen->at("id").get_ref<const std::string&>(),view);
}

void Editor::canvasWidgets(View& view) {
    const float inset = px(10), square = px(27);
    if (canvas.size.x < px(160) || canvas.size.y < 6*square) return;
    if (workspace.space != Space::Test) {
        floating("##ferramentas da cena",{canvas.at.x+inset,canvas.at.y+inset},{},{px(3),px(3)});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{px(2),px(2)});
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{0,0});
        ImGui::BeginDisabled(dragging || occurrences.interacting());
        for (int i = 0; i < int(std::size(tools)); ++i) {
            const auto& tool = tools[i];
            ImGui::PushID(i);
            if (choice(tool.icon,int(handle) == i,{square,square})) handle = Handle(i);
            ImGui::SetItemTooltip(*tool.key ? "%s   %s\n%s" : "%s%s\n%s",tool.name,tool.key,tool.what);
            ImGui::PopID();
        }
        if (choice(ICON_SCAN,false,{square,square})) focus(view);
        ImGui::SetItemTooltip("Enquadrar   F");
        ImGui::EndDisabled();
        ImGui::PopStyleVar(2);
        ImGui::End();
    }

    // Dentro de uma casa do mundo, a volta fica à vista.
    if (worldProject && !area() && workspace.space != Space::Test) {
        floating("##volta ao mundo",{canvas.at.x+canvas.size.x*.5f,canvas.at.y+inset},{.5f,0},{px(3),px(3)});
        if (ImGui::Button(ICON_GLOBE "  Voltar ao mundo")) leaveHouse();
        ImGui::End();
    }

    // Os eixos do mundo vistos desta câmera; o que aponta para quem olha é desenhado por último.
    if (canvas.size.x > px(420)) {
        auto& list = *ImGui::GetBackgroundDrawList();
        const glm::vec3 right = glm::normalize(glm::cross(view.forward,glm::vec3(0,1,0))), up = glm::cross(right,view.forward);
        const ImVec2 middle{canvas.at.x+canvas.size.x-px(38),canvas.at.y+px(38)};
        struct Axis { const char* name; glm::vec3 way; ImVec4 color; };
        std::array<Axis,3> axes{{{"X",{1,0,0},skin::rgb(0xe07a68)},{"Y",{0,1,0},skin::rgb(0x78f5cb)},{"Z",{0,0,1},skin::rgb(0x7db4ea)}}};
        std::ranges::sort(axes,std::greater{},[&](const Axis& a) { return glm::dot(a.way,view.forward); });
        for (const auto& axis : axes) {
            const ImVec2 tip{middle.x+glm::dot(axis.way,right)*px(24),middle.y-glm::dot(axis.way,up)*px(24)};
            const ImU32 ink = ImGui::GetColorU32(axis.color);
            list.AddLine(middle,tip,ink,px(1.6f));
            list.AddCircleFilled(tip,px(7),ink);
            const float letter = px(11);
            const ImVec2 size = type.bold->CalcTextSizeA(letter,FLT_MAX,0,axis.name);
            list.AddText(type.bold,letter,{tip.x-size.x*.5f,tip.y-size.y*.5f},IM_COL32(14,20,24,255),axis.name);
        }
    }

    // Embaixo: o que está escolhido, ou de onde se olha.
    std::string first, second;
    const char* icon = ICON_BOX;
    if (workspace.space == Space::Test) {
        floating("##legenda da cena",{canvas.at.x+inset,canvas.at.y+canvas.size.y-inset},{0,1},{px(9),px(5)});
        if (choice((std::string(playKind())+"###destino_legenda").c_str())) playSelected(view);
        playHint();
        ImGui::End();
        return;
    }
    if (workspace.space == Space::Occurrences) {
        icon = ICON_FLAG;
        first = occurrences.active() ? occurrences.title() : "Nenhuma ocorrência aberta";
    } else if (selection.size() > 1) {
        icon = ICON_BOXES;
        first = std::to_string(selection.size())+" peças";
    } else if (selected >= 0) {
        const auto& o = objects[size_t(selected)];
        icon = iconOf(o);
        first = o.room;
        second = o.loose() ? o.resource : o.isSwitch ? "Interruptor" : o.name();
    }
    if (first.empty()) return;
    floating("##legenda da cena",{canvas.at.x+inset,canvas.at.y+canvas.size.y-inset},{0,1},{px(9),px(5)});
    if (second.empty()) {
        ImGui::TextColored(accent,"%s",icon);
        ImGui::SameLine();
        ImGui::TextUnformatted(first.c_str());
    } else {
        ImGui::TextColored(skin::soft,"%s   /",first.c_str());
        ImGui::SameLine();
        ImGui::TextColored(accent,"%s",icon);
        ImGui::SameLine();
        ImGui::TextUnformatted(second.c_str());
    }
    ImGui::End();
}

void Editor::occurrenceList(View& view) {
    if (workspace.outline.size.x <= 0) return;
    side(workspace.outline,"##ocorrencias");
    title("Ocorrências");
    const float square = ImGui::GetFrameHeight();
    ImGui::SameLine(workspace.outline.size.x-ImGui::GetStyle().WindowPadding.x-square);
    if (choice(ICON_PLUS "##criar",false,{square,0})) ImGui::OpenPopup("##criar");
    ImGui::SetItemTooltip("Pôr na ocorrência");
    if (ImGui::BeginPopup("##criar")) {
        perform(occurrences.createMenu(camera(view)));
        ImGui::EndPopup();
    }
    perform(occurrences.selector(-FLT_MIN));
    const float foot = ImGui::GetFrameHeightWithSpacing()+px(4);
    if (ImGui::BeginChild("##itens",{0,-foot})) perform(occurrences.outline());
    ImGui::EndChild();
    ImGui::Dummy({0,px(1)});
    if (ImGui::Button(ICON_PLUS "  Nova ocorrência",{-FLT_MIN,0})) perform({{"op","new"}});
    ImGui::SetItemTooltip("Começa no lugar aberto, com a abertura na câmera.");
    ImGui::End();
}

void Editor::testList(View& view) {
    if (workspace.outline.size.x <= 0) return;
    side(workspace.outline,"##teste");
    title("Teste");
    group("Destino de F5");
    struct Origin { Launch from; const char *icon, *name, *note; };
    const std::string open = occurrences.opened();
    const Origin origins[] = {{Launch::Scene,ICON_PLAY,worldProject ? "Mundo" : "Começo da cena",
                               worldProject ? "" : area() ? "Bairro" : "Casa"},
                              {Launch::Camera,ICON_VIDEO,"Câmera atual",""},
                              {Launch::Occurrence,ICON_FLAG,"Ocorrência",open.c_str()}};
    for (const auto& origin : origins) {
        if (row(origin.name,launch == origin.from,{.icon = origin.icon,.note = origin.note})) selectLaunch(origin.from);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",launchChoice(origin.from).c_str());
    }
    group("Inspeção");
    if (row("Estatísticas",false,{.icon = ICON_CHART_NO_AXES_COMBINED,.note = statistics ? "ligadas" : "",
                                  .tint = statistics ? accent : skin::dim})) statistics = !statistics;
    ImGui::SetItemTooltip("Tempo de quadro e memória durante o teste");
    if (row("Vistas de diagnóstico",false,{.icon = ICON_LAYERS,.note = view.debug ? debugViews[view.debug] : "",
                                           .tint = view.debug ? accent : skin::dim})) ImGui::OpenPopup("##diagnostico");
    if (ImGui::BeginPopup("##diagnostico")) {
        for (int i = 0; i < int(std::size(debugViews)); ++i)
            if (ImGui::MenuItem(debugViews[i],nullptr,view.debug == i)) view.debug = i;
        ImGui::EndPopup();
    }
    if (row("Validar a cena",false,{.icon = ICON_SHIELD})) {
        validate();
        shelf = Shelf::Problems;
        workspace.drawerOpen = true;
    }
    ImGui::SetItemTooltip("Confere a cena e a ocorrência aberta; o que houver aparece em Problemas");
    ImGui::End();
}

void Editor::testInspector(View& view) {
    if (workspace.inspector.size.x <= 0) return;
    side(workspace.inspector,"##inspetor do teste");
    const bool here = launch == Launch::Camera, occurrence = launch == Launch::Occurrence;
    const auto paragraph = [](const char* text) {
        ImGui::PushTextWrapPos();
        ImGui::TextColored(skin::soft,"%s",text);
        ImGui::PopTextWrapPos();
    };
    headline(occurrence ? ICON_FLAG : here ? ICON_VIDEO : ICON_PLAY,playLabel().c_str(),
             occurrence ? "Teste em outra janela" : worldProject ? "Campanha de teste em outra janela" :
             here ? "Começa onde a câmera está" : "Começa na abertura da cena");
    ImGui::Dummy({0,px(2)});
    const char* button = occurrence ? ICON_PLAY "  Jogar a ocorrência" : here ? ICON_PLAY "  Jogar daqui" : ICON_PLAY "  Jogar";
    if (primary(button,{-FLT_MIN,0})) playSelected(view);
    playHint();
    if (occurrence) {
        const auto why = occurrences.blocked("play",dirty());
        if (!why.empty()) paragraph(why.c_str());
        if (section("Origem")) {
            label("Ocorrência");
            perform(occurrences.selector(-FLT_MIN));
            paragraph("O jogo usa a cena e a ocorrência salvas. O preparo é automático.");
            const auto prepare = occurrences.blocked("prepare",dirty());
            ImGui::BeginDisabled(!prepare.empty());
            if (ImGui::Button("Preparar cena para teste###preparar",{-FLT_MIN,0})) perform(occurrences.operate("prepare"));
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s",prepare.empty() ? "Gera os pacotes sem abrir o jogo." : prepare.c_str());
        }
    } else {
        if (worldProject) {
            paragraph("Joga o mundo salvo, com as ocorrências. As partidas ficam em .umbra/campanha-teste, longe das suas.");
            if (ImGui::Button("Continuar campanha de teste",{-FLT_MIN,0})) continueCampaign();
            if (ImGui::Button("Simular o rascunho nesta janela",{-FLT_MIN,0})) play(here ? &view : nullptr);
            paragraph("A simulação não é a campanha: mostra só o lugar aberto, sem ocorrências.");
        }
        paragraph("A simulação usa o que está na tela, inclusive o que não foi salvo, e nada do que acontece nela é gravado.");
        if (!here && !area()) {
            startSection(view);
            playerFields();
        }
    }
    if (!occurrence && section("Antes de jogar")) {
        label("Hora");
        ui::combo("##hora",&preview.period,periods);
        label("Clima");
        ui::combo("##clima",&preview.sky,skies);
        label("Estatísticas");
        ui::checkbox("##estatisticas",&statistics);
    }
    ImGui::End();
}
} // namespace venn
