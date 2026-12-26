#include "case.hpp"
#include "devices.hpp"
#include "dialogue.hpp"
#include "gamepad.hpp"
#include "audio.hpp"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace venn {
namespace {
constexpr ImVec4 ink{.93f, .90f, .84f, 1.f};
constexpr ImVec4 muted{.73f, .75f, .71f, 1.f};
constexpr ImVec4 amber{.96f, .76f, .48f, 1.f};
constexpr ImU32 hudInk = IM_COL32(245, 237, 220, 239);
constexpr ImU32 hudAmber = IM_COL32(249, 199, 131, 245);

struct Clock { int hour, minute; };

Clock clockAt(double seconds) {
    const int minute = int(std::fmod(seconds, 86400.) / 60.);
    return {minute / 60, minute % 60};
}

void hint(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, muted);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

// Caderno e inventário são janelas do mesmo painel: tamanho, cores, espaçamento e flags são os mesmos.
constexpr ImGuiWindowFlags panelFlags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                        ImGuiWindowFlags_NoNavInputs;

void pushPanelStyle(const ImGuiViewport& viewport) {
    const ImVec2 work = viewport.WorkSize;
    const float edge = std::clamp(work.x * .025f, 6.f, 24.f);
    ImGui::SetNextWindowPos({viewport.WorkPos.x + edge, viewport.WorkPos.y + edge});
    ImGui::SetNextWindowSize({std::max(1.f, std::min(work.x - 2.f * edge, 640.f)),
                              std::max(1.f, work.y - 2.f * edge)});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, {.082f, .102f, .101f, .98f});
    ImGui::PushStyleColor(ImGuiCol_Text, ink);
    ImGui::PushStyleColor(ImGuiCol_Button, {.17f, .24f, .24f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, {.25f, .34f, .33f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, {.38f, .29f, .20f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_Header, {.32f, .25f, .17f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, {.25f, .34f, .33f, 1.f});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {15.f, 12.f});
}

void popPanelStyle() {
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(7);
}

// Nome da ferramenta na mão; sem nada equipado, as mãos estão livres.
std::string_view handName(const Inventory& inventory) {
    const auto equipped = inventory.equipped();
    return equipped ? toolSpec(*equipped).name : "Mãos livres";
}

void heading(const char* text) {
    ImGui::Spacing();
    ImGui::SeparatorText(text);
}

void hudText(ImDrawList& list, ImVec2 position, const char* text, ImU32 color, float width = 0.f, float scale = 1.f) {
    ImFont* font = scale == 1.f ? nullptr : ImGui::GetFont();
    const float fontSize = scale == 1.f ? 0.f : ImGui::GetFontSize() * scale;
    list.AddText(font, fontSize, {position.x + 1.f, position.y + 1.f}, IM_COL32(5, 7, 7, 250), text, nullptr, width);
    list.AddText(font, fontSize, position, color, text, nullptr, width);
}

float hudCaption(ImDrawList& list, float center, float bottom, float width, const char* text, ImU32 color, float scale = 1.f) {
    const ImVec2 size = scale == 1.f
        ? ImGui::CalcTextSize(text, nullptr, false, width)
        : ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize() * scale, FLT_MAX, width, text);
    hudText(list, {center - size.x * .5f, bottom - size.y}, text, color, width, scale);
    return bottom - size.y - 4.f;
}

} // namespace

float Case::draw(glm::vec2 reticle, float subtitleScale) {
    electronics_.draw();
    settleRecorder(); // o painel do gravador apoia e recolhe
    cameras_.draw();
    CameraSurveillance::Export exported;
    while (cameras_.takeExport(exported)) {
        const Sample candidate{DeviceKind::Camera, exported.origin, exported.target,
                               exported.elapsed, exported.actor};
        const bool duplicate = std::ranges::any_of(album_, [&](const Sample& other) {
            return candidate.elapsed == other.elapsed && candidate.origin == other.origin &&
                   candidate.actor == other.actor;
        });
        const bool ok = !duplicate && album_.size() < maximumSamples;
        if (ok) album_.push_back(candidate);
        cameras_.exportResult(ok);
    }
    if (auto photo = cameras_.takePhoto())
        notebook_.addPhoto({std::move(photo->caption), photo->width, photo->height, std::move(photo->rgba)});
    if (audio_) for (std::string clip; !(clip = cameras_.takeSound()).empty();) audio_->ui(clip);
    const auto* viewport = ImGui::GetMainViewport();
    if (interview_) {
        const int resident = interviewResident_;
        int section = interviewSection_;
        bool closeRequested = false;
        const ImVec2 work = viewport->WorkSize;
        const float edge = std::clamp(work.x * .025f, 6.f, 24.f);
        ImGui::SetNextWindowPos({viewport->WorkPos.x + edge, viewport->WorkPos.y + edge});
        ImGui::SetNextWindowSize({std::max(1.f, std::min(work.x - 2.f * edge, 640.f)),
                                  std::max(1.f, work.y - 2.f * edge)});
        ImGui::PushStyleColor(ImGuiCol_WindowBg, {.082f, .102f, .101f, .98f});
        ImGui::PushStyleColor(ImGuiCol_Text, ink);
        ImGui::PushStyleColor(ImGuiCol_Button, {.17f, .24f, .24f, 1.f});
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, {.25f, .34f, .33f, 1.f});
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, {.38f, .29f, .20f, 1.f});
        ImGui::PushStyleColor(ImGuiCol_Header, {.32f, .25f, .17f, 1.f});
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, {.25f, .34f, .33f, 1.f});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {15.f, 12.f});
        constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                                           ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                           ImGuiWindowFlags_NoNavInputs;
        if (ImGui::Begin("Entrevista###venn_case_interview", nullptr, flags)) {
            ImGui::TextColored(amber, "Entrevista   ·   %s", speakers[resident]);
            ImGui::SameLine();
            if (ImGui::Button(padHint("Encerrar [Esc / E]", "Encerrar [{B}]"))) closeRequested = true;
            heading("Depoimento");
            if (interviewAnswer_.empty()) hint("Escolha uma pergunta abaixo.");
            else ImGui::TextWrapped("%s", interviewAnswer_.c_str());
            ImGui::Spacing();

            const int sectionCount = interviewSectionCount(resident);
            const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
            const auto& style = ImGui::GetStyle();
            for (int i = 0; i < sectionCount; ++i) {
                const char* name = interviewSectionName(i);
                const float buttonWidth = ImGui::CalcTextSize(name).x + 2.f * style.FramePadding.x;
                if (i > 0 && ImGui::GetItemRectMax().x + style.ItemSpacing.x + buttonWidth <= right)
                    ImGui::SameLine();
                const bool active = i == section;
                if (active) ImGui::PushStyleColor(ImGuiCol_Button, {.37f, .28f, .19f, 1.f});
                if (ImGui::Button(name)) {
                    selectInterviewSection(i);
                    section = interviewSection_;
                }
                if (active) ImGui::PopStyleColor();
            }
            hint(padHint("Esq./Dir.: trocar seção · Cima/Baixo + Enter ou 1 a 9: falar · Esc/E: encerrar",
                         "{LB}/{RB}: trocar seção · D-pad + {A}: falar · {B}: encerrar"));
            ImGui::Separator();

            ImGui::PushID(section);
            if (ImGui::BeginChild("perguntas", {0.f, 0.f}, ImGuiChildFlags_None)) {
                const int count = interviewTopicCount(resident, section);
                if (count == 0) {
                    if (section == int(Section::Evidence)) hint("Nenhum vestígio ou amostra para apresentar.");
                    else if (section == int(Section::Photo)) hint("Nenhuma fotografia para mostrar.");
                    else hint("Nenhuma pergunta disponível.");
                } else {
                    hint(padHint("Clique em uma pergunta ou use as teclas numéricas.", "Escolha uma pergunta com o D-pad."));
                    for (int i = 0; i < count; ++i) {
                        const auto* topic = interviewTopicAt(resident, section, i);
                        if (!topic || !topic->line) continue;
                        char label[256];
                        std::snprintf(label, sizeof label, "%d. %s", i + 1, topic->title ? topic->title : "");
                        ImGui::PushID(i);
                        if (ImGui::Selectable(label, interviewFocus_ == i)) {
                            interviewFocus_ = i;
                            sayLine(*topic->line, topic->title);
                        }
                        ImGui::PopID();
                    }
                }
            }
            ImGui::EndChild();
            ImGui::PopID();
        }
        ImGui::End();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(7);
        if (closeRequested) closeInterview();
        return viewport->WorkPos.y + viewport->WorkSize.y;
    }
    const auto time = clockAt(startSeconds + double(state.elapsed) * clockScale);
    const auto until = clockAt(watchTarget_);
    constexpr int rate[] = {1, 12, 60, 240};

    if (inventoryOpen_) drawInventory();
    if (notebook_.visible()) notebook_.draw(buildSources(), *renderer_, *audio_);
    if (clinicOpen_) clinic_.draw();
    if (reportOpen_) drawReport();
    if (guideOpen_) drawGuide();
    tutorial_.draw(*ImGui::GetForegroundDrawList(), viewport->Pos, viewport->Size);
    if (inventoryOpen_ || notebook_.visible() || clinicOpen_ || reportOpen_ || guideOpen_)
        return viewport->WorkPos.y + viewport->WorkSize.y;

    auto& list = *ImGui::GetForegroundDrawList();
    const ImVec2 top = viewport->Pos;
    const ImVec2 size = viewport->Size;
    const float line = ImGui::GetTextLineHeightWithSpacing();
    const float gutter = line;
    const float textWidth = std::max(20.f, size.x - gutter * 2.f);
    const ImVec2 center{top.x + size.x * reticle.x, top.y + size.y * reticle.y};
    char status[144];
    if (watch_)
        std::snprintf(status, sizeof status, "%02d:%02d   Vigília ×%d até %02d:%02d",
                      time.hour, time.minute, rate[speed_], until.hour, until.minute);
    else if (inCab_)
        std::snprintf(status, sizeof status, "%02d:%02d   Cabine da F-1000", time.hour, time.minute);
    else if (inventory_.equipped() == Tool::Shotgun)
        std::snprintf(status, sizeof status, "%02d:%02d   Espingarda   %d / %d%s",
                      time.hour, time.minute, loaded_, reserve_,
                      reloading_ > 0.f ? "   Recarregando" : braced_ ? "   Mira firme" : "");
    else {
        const std::string_view hand = handName(inventory_);
        std::snprintf(status, sizeof status, "%02d:%02d   %.*s", time.hour, time.minute, int(hand.size()), hand.data());
    }
    hudText(list, {top.x + gutter, top.y + gutter}, status, hudInk, textWidth);

    if (!inCab_ && !finished()) {
        const bool gun = inventory_.equipped() == Tool::Shotgun;
        const bool aimed = gun && braced_;
        const float offset = aimed ? 3.f : gun ? 5.f + 4.f * (1.f - clinic_.stamina()) : 5.f;
        const float length = aimed ? 4.f : 3.f;
        for (int sign : {-1, 1}) {
            const float a = sign * offset, b = sign * (offset + length);
            list.AddLine({center.x + a, center.y}, {center.x + b, center.y}, IM_COL32(0, 0, 0, 180), 3.f);
            list.AddLine({center.x, center.y + a}, {center.x, center.y + b}, IM_COL32(0, 0, 0, 180), 3.f);
            list.AddLine({center.x + a, center.y}, {center.x + b, center.y}, hudInk);
            list.AddLine({center.x, center.y + a}, {center.x, center.y + b}, hudInk);
        }
    }

    const int casualty = consequences_.fieldVictim();
    if (consequences_.caseBusy() && casualty >= 0) {
        char care[80];
        std::snprintf(care, sizeof care, "Socorrendo %s · %s", speakers[casualty],
                      padHint("solte [E] para interromper"));
        hudText(list, {top.x + gutter, top.y + size.y - line * 2.f}, care, hudAmber, textWidth);
    } else if (clinic_.stamina() < .25f) {
        hudText(list, {top.x + gutter, top.y + size.y - line * 2.f}, "Fôlego curto.", hudAmber, textWidth);
    }
    const float captionWidth = std::min(560.f, textWidth), middle = top.x + size.x * .5f;
    float bottom = top.y + size.y - line;
    if (!subtitle_.empty() && state.speaking >= 0 && state.speaking < Parasite) {
        char lineText[1152];
        std::snprintf(lineText, sizeof lineText, "%s: %s", speakers[state.speaking], subtitle_.c_str());
        bottom = hudCaption(list, middle, bottom, captionWidth, lineText, hudInk, subtitleScale);
    }
    const char* action = padHint(prompt_.c_str());
    if (finished() && collapseGrace_ <= 0.f && (inCab_ || prompt_.empty()))
        action = inCab_ ? padKeys("E Desembarcar · F6 Relatório")
                        : padHint("Ocorrência encerrada · F6 para consultar o relatório");
    else if (prompt_.empty() && inCab_) action = padKeys("E Desembarcar · X Vigiar");
    if (action && *action) bottom = hudCaption(list, middle, bottom, captionWidth, action, hudInk);
    if (feedbackHold_ > 0.f && !feedback_.empty())
        bottom = hudCaption(list, middle, bottom, captionWidth, padHint(feedback_.c_str()), hudAmber);
    return bottom;
}

void Case::drawInventory() {
    pushPanelStyle(*ImGui::GetMainViewport());
    if (ImGui::Begin("Inventário###venn_case_inventory", nullptr, panelFlags)) {
        ImGui::TextColored(amber, "Inventário da %s   ·   %s", spec_.upperId().c_str(),
                           padHint("Tab ou Esc fecha", "{B} fecha"));
        if (!feedback_.empty() && feedbackHold_ > 0.f) ImGui::TextWrapped("%s", padHint(feedback_.c_str()));
        if (!cargoReach_ && spec_.deposit) hint("Para retirar ou pôr na caçamba, vá até a caçamba, do outro lado da rua.");
        ImGui::Spacing();

        heading("Ferramentas");
        const auto equipped = inventory_.equipped();
        if (ImGui::BeginTable("ferramentas", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
            const ImGuiStyle& style = ImGui::GetStyle();
            const auto button = [&](const char* label) { return ImGui::CalcTextSize(label).x + 2.f * style.FramePadding.x; };
            const float actions = button("Retirar") + button("Pôr na caçamba") + button("Equipar") + 2.f * style.ItemSpacing.x + 2.f * style.CellPadding.x;
            ImGui::TableSetupColumn("Item", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Comigo", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("Comigo").x + 2.f * style.CellPadding.x);
            ImGui::TableSetupColumn("Na caçamba", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("sem quantidade").x + 2.f * style.CellPadding.x);
            ImGui::TableSetupColumn("Ações", ImGuiTableColumnFlags_WidthFixed, actions);
            ImGui::TableHeadersRow();
            std::array<Tool, kToolCount> order{};
            std::size_t orderCount = 0;
            if (equipped) order[orderCount++] = *equipped;
            for (std::size_t index = 0; index < kToolCount; ++index) {
                const Tool tool = static_cast<Tool>(index);
                if (equipped && *equipped == tool) continue;
                if (tool == Tool::Shotgun && !who_.can(Gear::Shotgun)) continue;
                if (tool == Tool::Hammer && !who_.can(Gear::Hammer)) continue;
                order[orderCount++] = tool;
            }
            for (std::size_t position = 0; position < orderCount; ++position) {
                const Tool tool = order[position];
                const ToolSpec& spec = toolSpec(tool);
                const bool stockable = std::size_t(tool) < kStockableCount;
                const bool equippedRow = equipped && *equipped == tool;
                const int inHand = stockable ? inventory_.inHand(tool) : 0;
                const int inDepot = stockable ? inventory_.inDepot(tool) : 0;
                ImGui::PushID(int(tool));
                ImGui::TableNextRow();
                if (equippedRow) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(ImGuiCol_Header));
                ImGui::TableSetColumnIndex(0);
                ImGui::TextWrapped("%.*s", int(spec.name.size()), spec.name.data());
                ImGui::TableSetColumnIndex(1);
                if (stockable) ImGui::Text("%d", inHand);
                else ImGui::TextUnformatted(equippedRow ? "Equipado" : "");
                ImGui::TableSetColumnIndex(2);
                if (stockable) ImGui::Text("%d", inDepot);
                else ImGui::TextUnformatted("sem quantidade");
                ImGui::TableSetColumnIndex(3);
                if (stockable) {
                    ImGui::BeginDisabled(!cargoReach_ || inDepot <= 0);
                    if (ImGui::Button("Retirar")) withdrawItem(tool);
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    ImGui::BeginDisabled(!cargoReach_ || inHand <= 0);
                    if (ImGui::Button("Pôr na caçamba")) storeItem(tool);
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                }
                ImGui::BeginDisabled(equippedRow || inHand <= 0 || (tool == Tool::Shotgun && !supplied_));
                if (ImGui::Button("Equipar")) equipItem(tool);
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        std::string noFunction;
        for (std::size_t index = 0; index < kToolCount; ++index) {
            const Tool tool = static_cast<Tool>(index);
            if (toolHasFunction(tool)) continue;
            if (!noFunction.empty()) noFunction += ", ";
            noFunction += toolSpec(tool).name;
        }
        if (!noFunction.empty()) hint(("Ainda não funciona nesta versão: " + noFunction + ".").c_str());

        heading("Preparo");
        ImGui::Text("Curativos: %d   ·   Antisséptico: %d   ·   Torniquete: %d",
                    clinic_.bandages(), clinic_.antiseptic(), clinic_.tourniquets());
        hint(padHint("I abre a clínica de campo para diagnóstico e procedimentos.",
                     "{LB}, Clínica: diagnóstico e procedimentos em campo."));
        heading("Dispositivos");
        ImGui::Text("Armadilha em estoque: %d", inventory_.trapStock());
        hint(padHint("Y na parede arma a armadilha.", "{LB}, Vedar / armadilha: na parede, arma a armadilha."));

        heading("Equipado");
        const std::string_view hand = handName(inventory_);
        ImGui::Text("%.*s", int(hand.size()), hand.data());
        ImGui::BeginDisabled(!inventory_.equipped());
        if (ImGui::Button("Desequipar")) stowTool();
        ImGui::EndDisabled();
    }
    ImGui::End();
    popPanelStyle();
}
} // namespace venn
