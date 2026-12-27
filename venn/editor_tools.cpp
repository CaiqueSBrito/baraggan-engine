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
constexpr const char *magnetText = ICON_MAGNET "  Ímã", *settleText = ICON_ARROW_DOWN_TO_LINE "  Apoiar no piso",
                     *lightsText = ICON_LIGHTBULB "  Luzes", *doorsText = ICON_DOOR_OPEN "  Portas", *viewText = "Vista",
                     *aimText = ICON_CROSSHAIR "  Colocar na mira", *prepareText = ICON_HOURGLASS "  Preparar", *testText = ICON_PLAY "  Testar";
constexpr const char *periodIcons[] = {ICON_SUN,ICON_SUNSET,ICON_MOON}, *skyIcons[] = {ICON_CLOUD,ICON_CLOUD_RAIN,ICON_CLOUD_LIGHTNING};

// Escolha com o ícone do valor atual; a lista abre embaixo.
float pickWidth(std::span<const char* const> names) {
    float widest = 0;
    for (const char* name : names) widest = std::max(widest,ImGui::CalcTextSize(name).x);
    return widest+px(20)+2*ImGui::GetStyle().FramePadding.x;
}
void pick(const char* id, int& value, std::span<const char* const> icons, std::span<const char* const> names, float bottom) {
    const std::string text = std::string(icons[size_t(value)])+"  "+names[size_t(value)]+id;
    if (choice(text.c_str())) ImGui::OpenPopup(id);
    if (!ImGui::IsPopupOpen(id)) return;
    ImGui::SetNextWindowPos({ImGui::GetItemRectMin().x,bottom});
    if (!ImGui::BeginPopup(id)) return;
    for (int i = 0; i < int(names.size()); ++i)
        if (ImGui::MenuItem((std::string(icons[size_t(i)])+"  "+names[size_t(i)]).c_str(),nullptr,value == i)) value = i;
    ImGui::EndPopup();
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
    const float gap = px(2), bottom = area.at.y+area.size.y;
    const bool scene = workspace.space == Space::Scene, occurring = workspace.space == Space::Occurrences;
    const std::string shownAs = std::string("Perspectiva  ·  ")+debugViews[view.debug];

    // O que não couber passa para dentro de Vista, nesta ordem.
    enum { Doors, Lights, Sky, Period, Third, Second, First, Items };
    const char* const lead[] = {occurring ? aimText : scene ? shownAs.c_str() : "Prévia da partida",
                                occurring ? prepareText : scene ? magnetText : nullptr,
                                occurring ? testText : scene ? settleText : nullptr};
    std::array<float,Items> widths{buttonWidth(doorsText),buttonWidth(lightsText),pickWidth(skies),pickWidth(periods),
                                   lead[2] ? buttonWidth(lead[2]) : 0,lead[1] ? buttonWidth(lead[1]) : 0,
                                   scene ? menuWidth(lead[0]) : buttonWidth(lead[0])};
    std::array<bool,Items> shown;
    shown.fill(true);
    auto needed = [&](int from, int to) { // Largura do trecho [from,to), com o espaço depois de cada item.
        float w = 0;
        for (int i = from; i < to; ++i) if (shown[i]) w += widths[i]+gap;
        return w;
    };
    const float room = area.size.x-2*px(8)-px(12), last = menuWidth(viewText);
    for (bool& item : shown) {
        if (needed(0,Items)+last <= room) break;
        item = false;
    }

    const char* fixedPiece = "";
    if (selected < 0) fixedPiece = "Escolha uma peça.";
    else if (selection.size() > 1) fixedPiece = "Escolha uma peça só.";
    else if (objects[selected].isSwitch) fixedPiece = "O interruptor acompanha a parede.";
    else if (locked.contains(objects[selected].id)) fixedPiece = "A peça está travada na lista.";
    bool settle = false;
    auto magnetControl = [&] {
        if (choice(magnetText,snap)) snap = !snap;
        hint("Prende o arraste a 10 cm, 15° e 0,1×. Alt ignora.");
    };
    auto settleControl = [&] {
        ImGui::BeginDisabled(*fixedPiece);
        settle |= choice(settleText);
        ImGui::EndDisabled();
        hint(*fixedPiece ? fixedPiece : "Põe a base da peça no piso do cômodo ou no que houver logo abaixo.");
    };
    auto periodControl = [&] {
        pick("##hora",preview.period,periodIcons,periods,bottom);
        if (!ImGui::IsPopupOpen("##hora")) hint("Hora da cena e do começo do teste");
    };
    auto skyControl = [&] {
        pick("##clima",preview.sky,skyIcons,skies,bottom);
        if (!ImGui::IsPopupOpen("##clima")) hint("Clima da cena e do começo do teste");
    };
    auto lightsControl = [&] {
        if (choice(lightsText,preview.lights)) preview.lights = !preview.lights;
        hint("Só para olhar a cena. Desligado, mostra as luzes como o jogo começa.");
    };
    auto doorsControl = [&] {
        if (choice(doorsText,preview.doors)) preview.doors = !preview.doors;
        hint("Só para olhar a cena e a luz que passa. O jogo começa com as portas fechadas.");
    };

    ImGui::BeginDisabled(dragging || occurrences.interacting());
    if (scene) {
        if (shown[First]) {
            // Numa vista de diagnóstico a cena não mostra as cores do jogo: o botão avisa.
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,0);
            ImGui::PushStyleColor(ImGuiCol_Button,{});
            ImGui::PushStyleColor(ImGuiCol_Text,view.debug ? accent : skin::soft);
            if (menuArrow(shownAs.c_str(),0,true)) ImGui::OpenPopup("##imagem");
            ImGui::PopStyleColor(2);
            ImGui::PopStyleVar();
            if (ImGui::IsPopupOpen("##imagem")) {
                ImGui::SetNextWindowPos({ImGui::GetItemRectMin().x,bottom});
                if (ImGui::BeginPopup("##imagem")) {
                    for (int i = 0; i < int(std::size(debugViews)); ++i)
                        if (ImGui::MenuItem(debugViews[i],nullptr,view.debug == i)) view.debug = i;
                    ImGui::EndPopup();
                }
            } else hint("O que a vista mostra; só no editor");
            ImGui::SameLine(0,gap);
        }
        if (shown[Second]) {
            magnetControl();
            ImGui::SameLine(0,gap);
        }
        if (shown[Third]) {
            settleControl();
            ImGui::SameLine(0,gap);
        }
    } else if (occurring) {
        if (shown[First]) {
            ImGui::BeginDisabled(!occurrences.canAim());
            if (choice(aimText)) occurrences.aim(camera(view));
            ImGui::EndDisabled();
            hint(occurrences.canAim() ? "Põe o ponto escolhido na superfície do centro da vista." : "Escolha na lista um item que tem lugar na cena.");
            ImGui::SameLine(0,gap);
        }
        const auto operate = [&](const char* text, const char* operation, const char* what) {
            const auto why = occurrences.blocked(operation,dirty());
            ImGui::BeginDisabled(!why.empty());
            if (choice(text)) perform(occurrences.operate(operation));
            ImGui::EndDisabled();
            hint(why.empty() ? what : why.c_str());
            ImGui::SameLine(0,gap);
        };
        if (shown[Second]) operate(prepareText,"prepare","Gera a cena da ocorrência, com a luz dela");
        if (shown[Third]) operate(testText,"play","Joga a ocorrência em outra janela");
    } else if (shown[First]) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(skin::soft,"%s",lead[0]);
        ImGui::SameLine(0,gap);
    }

    ImGui::SameLine(area.size.x-px(8)-last-needed(0,Third));
    if (shown[Period]) {
        periodControl();
        ImGui::SameLine(0,gap);
    }
    if (shown[Sky]) {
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
    if (menuArrow(viewText,0,true)) ImGui::OpenPopup("##vista");
    hint("Imagem, símbolos e diagnóstico, só na vista do editor");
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
            ui::combo("##hora",&preview.period,periods);
        }
        if (!shown[Sky]) {
            label("Clima");
            ui::combo("##clima",&preview.sky,skies);
        }
        if (!shown[Lights]) {
            lightsControl();
            if (!shown[Doors]) ImGui::SameLine(column);
        }
        if (!shown[Doors]) doorsControl();
        if (scene && !shown[Second]) {
            magnetControl();
            ImGui::SameLine(column);
        }
        if (scene && !shown[Third]) settleControl();
        if (!shown[Doors]) ImGui::Separator(); // Portas é o primeiro a sair da barra.

        const auto& unavailable = renderer->upscaleUnavailable();
        const bool rebuilt = unavailable.empty() && preview.upscale;
        int upscale = rebuilt ? preview.upscale : 0;
        label("DLSS");
        ImGui::BeginDisabled(!unavailable.empty());
        if (ui::combo("##dlss",&upscale,upscaleNames)) preview.upscale = upscale;
        ImGui::EndDisabled();
        if (unavailable.empty()) hint(upscaleCredit);
        else {
            ImGui::PushTextWrapPos(0);
            ImGui::TextDisabled("%s",unavailable.c_str());
            ImGui::PopTextWrapPos();
        }
        label("Diagnóstico");
        ui::combo("##diagnostico",&view.debug,debugViews);
        ui::checkbox("Símbolos",&symbols);
        hint("Luzes, sons, NPCs e objetos vazios sobre a cena");

        ImGui::Separator();
        ui::checkbox("Adaptação ocular",&view.autoExposure);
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
        ui::checkbox("Sombras",&view.shadows);
        ImGui::SameLine(column);
        ui::checkbox("Luz indireta",&view.indirect);
        ui::checkbox("Reflexos",&view.reflections);
        ImGui::SameLine(column);
        ui::checkbox("Oclusão",&view.ao);
        const auto& flat = renderer->raysUnavailable();
        bool rays = view.rays && flat.empty();
        ImGui::BeginDisabled(!flat.empty() || !view.reflections);
        if (ui::checkbox("Reflexos por raios",&rays)) view.rays = rays;
        ImGui::EndDisabled();
        if (flat.empty()) hint("O reflexo mostra o que está fora da tela: gente, portas e móveis. Usa mais a placa de vídeo.");
        else {
            ImGui::PushTextWrapPos(0);
            ImGui::TextDisabled("%s",flat.c_str());
            ImGui::PopTextWrapPos();
        }
        ui::checkbox("Atmosfera",&view.atmosphere);
        ImGui::SameLine(column);
        ui::checkbox("Bloom",&view.bloom);
        ImGui::BeginDisabled(rebuilt);
        ui::checkbox("TAA",&view.temporal);
        ImGui::EndDisabled();
        if (rebuilt) hint("O DLSS já suaviza a imagem.");
        bool focusing = preview.aperture > 0;
        if (ui::checkbox("Profundidade de campo",&focusing)) preview.aperture = focusing ? Lens::talk : 0;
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
