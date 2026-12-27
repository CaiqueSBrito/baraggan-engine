#include "editor.hpp"
#include "editor_ui.hpp"
#include "lens.hpp"
#include "renderer.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <span>
#include <string>
#include <string_view>

namespace venn {
using glm::vec3;
using namespace ui;
namespace {
struct Tool { const char *name, *key, *what; };
constexpr Tool tools[] = { // Mesma ordem de Editor::Handle.
    {"Selecionar","","Escolhe a peça e a arrasta pelo piso"},
    {"Mover","1","Setas nos eixos X, Y e Z"},
    {"Girar","2","Anel em volta da peça"},
    {"Escala","3","Alça que aumenta e diminui a peça por igual"},
};
constexpr const char *magnetText = "Ímã", *settleText = "Apoiar no piso", *lightsText = "Luzes", *doorsText = "Portas",
                     *viewText = "Vista";

float comboWidth(std::span<const char* const> names) {
    float widest = 0;
    for (const char* name : names) widest = std::max(widest,ImGui::CalcTextSize(name).x);
    return widest+2*ImGui::GetStyle().FramePadding.x+ImGui::GetFrameHeight();
}

float checkWidth(const char* text) {
    return ImGui::GetFrameHeight()+ImGui::GetStyle().ItemInnerSpacing.x+ImGui::CalcTextSize(text).x;
}

// Dica do último item, também quando ele está apagado.
void hint(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s",text);
}
} // namespace

void Editor::sceneTools(View& view) {
    const Area& area = workspace.tools;
    if (area.size.x <= 0 || area.size.y <= 0) return;
    panel(area,"##ferramentas",centered(area));
    const float gap = px(12), tight = px(2);

    // O que não couber passa para dentro de Vista, nesta ordem. As ferramentas viram um menu só no fim.
    enum { Doors, Lights, Sky, Period, Settle, Magnet, Tools, Items };
    float buttons = -tight, menu = 0;
    for (const auto& tool : tools) {
        buttons += buttonWidth(tool.name)+tight;
        menu = std::max(menu,menuWidth(tool.name));
    }
    const std::array<float,Items> widths{checkWidth(doorsText),checkWidth(lightsText),comboWidth(skies),comboWidth(periods),
                                         buttonWidth(settleText),checkWidth(magnetText),buttons};
    std::array<bool,Items> shown;
    shown.fill(true);
    auto needed = [&](int from, int to) { // Largura do trecho [from,to), com o espaço depois de cada item.
        float w = 0;
        for (int i = from; i < to; ++i) if (shown[i]) w += widths[i]+gap;
        return w;
    };
    const float room = area.size.x-2*px(12), last = menuWidth(viewText);
    for (bool& item : shown) {
        if (needed(0,Items)+(shown[Tools] ? 0 : menu+gap)+last <= room) break;
        item = false;
    }

    const char* fixedPiece = "";
    if (selected < 0) fixedPiece = "Escolha uma peça.";
    else if (selection.size() > 1) fixedPiece = "Escolha uma peça só.";
    else if (objects[selected].isSwitch) fixedPiece = "O interruptor acompanha a parede.";
    else if (locked.contains(objects[selected].id)) fixedPiece = "A peça está travada na lista.";
    bool settle = false;
    auto magnetControl = [&] {
        ImGui::Checkbox(magnetText,&snap);
        hint("Prende o arraste a 10 cm, 15° e 0,1×. Alt ignora.");
    };
    auto settleControl = [&] {
        ImGui::BeginDisabled(*fixedPiece);
        settle |= ImGui::Button(settleText);
        ImGui::EndDisabled();
        hint(*fixedPiece ? fixedPiece : "Põe a base da peça no piso do cômodo ou no que houver logo abaixo.");
    };
    auto periodControl = [&] {
        ImGui::Combo("##hora",&preview.period,periods,IM_ARRAYSIZE(periods));
        hint("Hora da cena e do começo do teste");
    };
    auto skyControl = [&] {
        ImGui::Combo("##clima",&preview.sky,skies,IM_ARRAYSIZE(skies));
        hint("Clima da cena e do começo do teste");
    };
    auto lightsControl = [&] {
        ImGui::Checkbox(lightsText,&preview.lights);
        hint("Só para olhar a cena. Desligado, mostra as luzes como o jogo começa.");
    };
    auto doorsControl = [&] {
        ImGui::Checkbox(doorsText,&preview.doors);
        hint("Só para olhar a cena e a luz que passa. O jogo começa com as portas fechadas.");
    };

    ImGui::BeginDisabled(dragging || occurrences.interacting());
    if (shown[Tools]) for (int i = 0; i < int(std::size(tools)); ++i) {
        const auto& tool = tools[i];
        const bool active = int(handle) == i;
        if (i) ImGui::SameLine(0,tight);
        ImGui::PushStyleColor(ImGuiCol_Button,ImGui::GetStyleColorVec4(active ? ImGuiCol_Header : ImGuiCol_Button));
        ImGui::PushStyleColor(ImGuiCol_Text,active ? amber : ImGui::GetStyleColorVec4(ImGuiCol_Text));
        if (ImGui::Button(tool.name)) handle = Handle(i);
        ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(*tool.key ? "%s   %s" : "%s",tool.what,tool.key);
    } else {
        if (menuArrow(tools[int(handle)].name,menu)) ImGui::OpenPopup("##ferramenta");
        hint(tools[int(handle)].what);
        if (ImGui::IsPopupOpen("##ferramenta")) {
            ImGui::SetNextWindowPos({ImGui::GetItemRectMin().x,area.at.y+area.size.y});
            if (ImGui::BeginPopup("##ferramenta")) {
                for (int i = 0; i < int(std::size(tools)); ++i)
                    if (ImGui::MenuItem(tools[i].name,tools[i].key,int(handle) == i)) handle = Handle(i);
                ImGui::EndPopup();
            }
        }
    }
    if (shown[Magnet]) {
        ImGui::SameLine(0,gap);
        magnetControl();
    }
    if (shown[Settle]) {
        ImGui::SameLine(0,gap);
        settleControl();
    }

    ImGui::SameLine(area.size.x-px(12)-last-needed(0,Settle));
    if (shown[Period]) {
        ImGui::SetNextItemWidth(widths[Period]);
        periodControl();
        ImGui::SameLine(0,gap);
    }
    if (shown[Sky]) {
        ImGui::SetNextItemWidth(widths[Sky]);
        skyControl();
        ImGui::SameLine(0,gap);
    }
    if (shown[Lights]) {
        lightsControl();
        ImGui::SameLine(0,gap);
    }
    if (shown[Doors]) {
        doorsControl();
        ImGui::SameLine(0,gap);
    }
    // Numa vista de diagnóstico a cena não mostra as cores do jogo: o botão avisa.
    ImGui::PushStyleColor(ImGuiCol_Text,view.debug ? amber : ImGui::GetStyleColorVec4(ImGuiCol_Text));
    if (menuArrow(viewText)) ImGui::OpenPopup("##vista");
    ImGui::PopStyleColor();
    hint(view.debug ? debugViews[view.debug] : "Imagem, símbolos e diagnóstico, só na vista do editor");
    ImGui::EndDisabled();

    if (ImGui::IsPopupOpen("##vista")) {
        const ImVec2 window = ImGui::GetIO().DisplaySize;
        const float wide = std::min(px(340),window.x), top = area.at.y+area.size.y;
        ImGui::SetNextWindowPos({std::max(ImGui::GetItemRectMax().x,wide),top},ImGuiCond_Always,{1,0});
        ImGui::SetNextWindowSizeConstraints({wide,0},{wide,std::max(px(120),window.y-top-px(8))});
    }
    if (ImGui::BeginPopup("##vista")) {
        const float column = px(172);
        if (!shown[Period]) {
            label("Hora");
            periodControl();
        }
        if (!shown[Sky]) {
            label("Clima");
            skyControl();
        }
        if (!shown[Lights]) {
            lightsControl();
            if (!shown[Doors]) ImGui::SameLine(column);
        }
        if (!shown[Doors]) doorsControl();
        if (!shown[Magnet]) {
            magnetControl();
            ImGui::SameLine(column);
        }
        if (!shown[Settle]) settleControl();
        if (!shown[Doors]) ImGui::Separator(); // Portas é o primeiro a sair da barra.

        const auto& unavailable = renderer->upscaleUnavailable();
        const bool rebuilt = unavailable.empty() && preview.upscale;
        int upscale = rebuilt ? preview.upscale : 0;
        label("DLSS");
        ImGui::BeginDisabled(!unavailable.empty());
        if (ImGui::Combo("##dlss",&upscale,upscaleNames.data(),int(upscaleNames.size()))) preview.upscale = upscale;
        ImGui::EndDisabled();
        if (unavailable.empty()) hint(upscaleCredit);
        else {
            ImGui::PushTextWrapPos(0);
            ImGui::TextDisabled("%s",unavailable.c_str());
            ImGui::PopTextWrapPos();
        }
        label("Diagnóstico");
        ImGui::Combo("##diagnostico",&view.debug,debugViews,IM_ARRAYSIZE(debugViews));
        ImGui::Checkbox("Símbolos",&symbols);
        hint("Luzes, sons, NPCs e objetos vazios sobre a cena");

        ImGui::Separator();
        ImGui::Checkbox("Adaptação ocular",&view.autoExposure);
        label(view.autoExposure ? "Compensação" : "Exposição");
        ImGui::SliderFloat("##exposicao",&view.exposure,.15f,3.f,"%.2fx",ImGuiSliderFlags_AlwaysClamp);
        const bool lamp = mesh.room->mainLight >= 0;
        label("Lâmpada");
        ImGui::BeginDisabled(!lamp || !view.lamp);
        ImGui::SliderFloat("##lampada",&view.bulbOffset,-.10f,.14f,"%+.2f m",ImGuiSliderFlags_AlwaysClamp);
        ImGui::EndDisabled();
        hint(!lamp ? "Este lugar não tem lâmpada principal." :
             !view.lamp ? "A lâmpada principal está apagada. Marque Luzes para acendê-la." : "Altura da lâmpada principal");

        ImGui::Separator();
        ImGui::Checkbox("Sombras",&view.shadows);
        ImGui::SameLine(column);
        ImGui::Checkbox("Luz indireta",&view.indirect);
        ImGui::Checkbox("Reflexos",&view.reflections);
        ImGui::SameLine(column);
        ImGui::Checkbox("Oclusão",&view.ao);
        const auto& flat = renderer->raysUnavailable();
        bool rays = view.rays && flat.empty();
        ImGui::BeginDisabled(!flat.empty() || !view.reflections);
        if (ImGui::Checkbox("Reflexos por raios",&rays)) view.rays = rays;
        ImGui::EndDisabled();
        if (flat.empty()) hint("O reflexo mostra o que está fora da tela: gente, portas e móveis. Usa mais a placa de vídeo.");
        else {
            ImGui::PushTextWrapPos(0);
            ImGui::TextDisabled("%s",flat.c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::Checkbox("Atmosfera",&view.atmosphere);
        ImGui::SameLine(column);
        ImGui::Checkbox("Bloom",&view.bloom);
        ImGui::BeginDisabled(rebuilt);
        ImGui::Checkbox("TAA",&view.temporal);
        ImGui::EndDisabled();
        if (rebuilt) hint("O DLSS já suaviza a imagem.");
        bool focusing = preview.aperture > 0;
        if (ImGui::Checkbox("Profundidade de campo",&focusing)) preview.aperture = focusing ? Lens::talk : 0;
        if (focusing) {
            label("Abertura");
            float width = preview.aperture*1000;
            if (ImGui::SliderFloat("##abertura",&width,5,60,"%.0f mm",ImGuiSliderFlags_AlwaysClamp)) preview.aperture = width*.001f;
        }
        static const auto lenses = std::format("Foca o centro da vista. No jogo, a conversa usa {:.0f} mm e a foto, {:.0f} mm.",
                                               Lens::talk*1000,Lens::photo*1000);
        hint(lenses.c_str());

        ImGui::Separator();
        if (ImGui::Button("Restaurar vista")) {
            const View plain{};
            view.debug = plain.debug;
            view.autoExposure = plain.autoExposure;
            view.exposure = plain.exposure;
            view.bulbOffset = plain.bulbOffset;
            view.shadows = plain.shadows;
            view.indirect = plain.indirect;
            view.reflections = plain.reflections;
            view.rays = plain.rays;
            view.ao = plain.ao;
            view.atmosphere = plain.atmosphere;
            view.bloom = plain.bloom;
            view.temporal = plain.temporal;
            preview.upscale = 0;
            preview.aperture = 0;
            symbols = true;
        }
        hint("Volta a imagem, o diagnóstico e os símbolos ao padrão. Hora, clima, luzes e portas ficam.");
        ImGui::EndPopup();
    }
    ImGui::End();
    if (!settle) return;

    auto& o = objects[selected];
    const auto box = extent(o);
    const vec3 rise(0,box.half.y,0);
    const auto* zone = mesh.room->zone(box.center);
    if (!zone) zone = mesh.room->zone(box.center+rise); // Quase toda enterrada no piso.
    float level = 0;
    if (zone) level = zone->floor;
    else {
        // A própria peça sai da procura; a escolhida pode estar oculta e continua assim.
        const bool own = o.instance < 0 && !o.loose() && !hidden.contains(o.id);
        const auto batches = own ? mesh.batches.subspan(o.range.batch,o.range.count) : std::span<Batch>{};
        for (auto& batch : batches) batch.flags |= Batch::Hidden;
        float depth = 80.f;
        const bool found = pick(mesh,box.center,vec3(0,-1,0),depth) >= 0;
        for (auto& batch : batches) batch.flags &= ~uint32_t(Batch::Hidden);
        if (!found) return notify("Não há piso embaixo desta peça.");
        level = box.center.y-depth;
    }
    const float move = level-(box.center.y-box.half.y);
    if (std::abs(move) < 1e-3f) return notify("A peça já está apoiada.");
    start = o.pose;
    auto pose = o.pose;
    pose[1] += move;
    transform(o,pose);
    finishEdit();
}

// O texto já cita o objeto; o alvo leva ao nó, ou ao grafo quando o nó não é conhecido.
void Editor::halted(std::string_view graph, std::string_view node, std::string_view, std::string_view text) {
    constexpr std::string_view origin = "teste";
    std::string target = "blueprint:"+std::string(graph);
    if (!node.empty()) (target += '/') += node;
    // "causa. Correção."; sem a segunda frase, o que resta é olhar o nó.
    const auto cut = text.find(". ");
    const auto cause = withNames(std::string(text.substr(0,cut == text.npos ? cut : cut+1)));
    std::vector<Problem> found;
    for (const auto& entry : problems.all()) {
        if (entry.source != origin) continue;
        if (entry.target == target && entry.text == cause) return;
        found.push_back(entry);
    }
    found.push_back({Problem::Level::Error,std::move(target),cause,
                     cut == text.npos ? "Clique aqui para abrir o nó em que o blueprint parou e confira as entradas dele." :
                                        withNames(std::string(text.substr(cut+2)))});
    problems.report(origin,std::move(found));
}
} // namespace venn
