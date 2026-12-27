#include "case.hpp"
#include "devices.hpp"
#include "dialogue.hpp"
#include "gamepad.hpp"
#include "audio.hpp"
#include "theme.hpp"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>

namespace venn {
namespace {
constexpr ImU32 hudInk = IM_COL32(245, 237, 220, 239);
constexpr ImU32 hudAmber = IM_COL32(249, 199, 131, 245);

struct Clock { int hour, minute; };

Clock clockAt(double seconds) {
    const int minute = int(std::fmod(seconds, 86400.) / 60.);
    return {minute / 60, minute % 60};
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
    CameraSurveillance::Export exported;
    while (cameras().takeExport(exported)) {
        const Sample candidate{0, exported.origin, exported.target,
                               exported.elapsed, exported.actor};
        const bool duplicate = std::ranges::any_of(album_, [&](const Sample& other) {
            return candidate.elapsed == other.elapsed && candidate.origin == other.origin &&
                   candidate.actor == other.actor;
        });
        const bool ok = !duplicate && album_.size() < maximumSamples;
        if (ok) album_.push_back(candidate);
        cameras().exportResult(ok);
    }
    const auto* viewport = ImGui::GetMainViewport();
    if (interview_) {
        const int resident = interviewResident_;
        int section = interviewSection_;
        bool closeRequested = false;
        theme::pushField();
        if (ImGui::Begin("Entrevista###venn_case_interview", nullptr, theme::fieldFlags)) {
            ImGui::TextColored(theme::fieldAmber, "Entrevista   ·   %s", speakers[resident]);
            ImGui::SameLine();
            if (ImGui::Button(padHint("Encerrar [Esc / E]", "Encerrar [{B}]"))) closeRequested = true;
            theme::fieldHeading("Depoimento");
            if (interviewAnswer_.empty()) theme::fieldHint("Escolha uma pergunta abaixo.");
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
            theme::fieldHint(padHint("Esq./Dir.: trocar seção · Cima/Baixo + Enter ou 1 a 9: falar · Esc/E: encerrar",
                         "{LB}/{RB}: trocar seção · D-pad + {A}: falar · {B}: encerrar"));
            ImGui::Separator();

            ImGui::PushID(section);
            if (ImGui::BeginChild("perguntas", {0.f, 0.f}, ImGuiChildFlags_None)) {
                const int count = interviewTopicCount(resident, section);
                if (count == 0) {
                    if (section == int(Section::Evidence)) theme::fieldHint("Nenhum vestígio ou amostra para apresentar.");
                    else if (section == int(Section::Photo)) theme::fieldHint("Nenhuma fotografia para mostrar.");
                    else theme::fieldHint("Nenhuma pergunta disponível.");
                } else {
                    theme::fieldHint(padHint("Clique em uma pergunta ou use as teclas numéricas.", "Escolha uma pergunta com o D-pad."));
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
        theme::popField();
        if (closeRequested) closeInterview();
        return viewport->WorkPos.y + viewport->WorkSize.y;
    }
    const auto time = clockAt(startSeconds + double(state.elapsed) * clockScale);

    tutorial_.draw(*ImGui::GetForegroundDrawList(), viewport->Pos, viewport->Size);
    if (items().bagOpen() || careOpen() || !page().empty())
        return viewport->WorkPos.y + viewport->WorkSize.y;

    auto& list = *ImGui::GetForegroundDrawList();
    const ImVec2 top = viewport->Pos;
    const ImVec2 size = viewport->Size;
    const float line = ImGui::GetTextLineHeightWithSpacing();
    const float gutter = line;
    const float textWidth = std::max(20.f, size.x - gutter * 2.f);
    const ImVec2 center{top.x + size.x * reticle.x, top.y + size.y * reticle.y};
    char status[144];
    if (const auto until = story().until()) {
        const auto end = clockAt(*until);
        std::snprintf(status, sizeof status, "%02d:%02d   Vigília ×%g até %02d:%02d",
                      time.hour, time.minute, story().times(), end.hour, end.minute);
    }
    else if (seated())
        std::snprintf(status, sizeof status, "%02d:%02d   Cabine da F-1000", time.hour, time.minute);
    else if (items().wielded() == "espingarda")
        std::snprintf(status, sizeof status, "%02d:%02d   Espingarda   %d / %d%s",
                      time.hour, time.minute, loaded(), reserve(),
                      items().reloading().left > 0.f ? "   Recarregando" : items().braced() ? "   Mira firme" : "");
    else {
        const std::string_view held = items().wielded(), hand = held.empty() ? "Mãos livres" : items().title(held);
        std::snprintf(status, sizeof status, "%02d:%02d   %.*s", time.hour, time.minute, int(hand.size()), hand.data());
    }
    hudText(list, {top.x + gutter, top.y + gutter}, status, hudInk, textWidth);

    if (!seated() && !finished()) {
        const bool gun = items().wielded() == "espingarda";
        const bool aimed = gun && items().braced();
        const float offset = aimed ? 3.f : gun ? 5.f + 4.f * (1.f - clinic().stamina()) : 5.f;
        const float length = aimed ? 4.f : 3.f;
        for (int sign : {-1, 1}) {
            const float a = sign * offset, b = sign * (offset + length);
            list.AddLine({center.x + a, center.y}, {center.x + b, center.y}, IM_COL32(0, 0, 0, 180), 3.f);
            list.AddLine({center.x, center.y + a}, {center.x, center.y + b}, IM_COL32(0, 0, 0, 180), 3.f);
            list.AddLine({center.x + a, center.y}, {center.x + b, center.y}, hudInk);
            list.AddLine({center.x, center.y + a}, {center.x, center.y + b}, hudInk);
        }
    }

    if (const int casualty = aid() ? slotOf(aid()->who) : -1; casualty >= 0 && casualty < Parasite) {
        char care[80];
        std::snprintf(care, sizeof care, "Socorrendo %s · %s", speakers[casualty],
                      padHint("solte [E] para interromper"));
        hudText(list, {top.x + gutter, top.y + size.y - line * 2.f}, care, hudAmber, textWidth);
    } else if (clinic().stamina() < .25f) {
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
    if (finished() && collapseGrace_ <= 0.f && (seated() || prompt_.empty()))
        action = seated() ? padKeys("E Desembarcar · F6 Relatório")
                        : padHint("Ocorrência encerrada · F6 para consultar o relatório");
    else if (prompt_.empty() && seated()) action = padKeys("E Desembarcar · X Vigiar");
    if (action && *action) bottom = hudCaption(list, middle, bottom, captionWidth, action, hudInk);
    if (feedbackHold_ > 0.f && !feedback_.empty())
        bottom = hudCaption(list, middle, bottom, captionWidth, padHint(feedback_.c_str()), hudAmber);
    return bottom;
}

std::string Case::bagTitle() const { return "Inventário da " + spec_.upperId(); }

BagSheet::Row Case::bagRow(std::string_view item, int held) const {
    if (item == "espingarda") return who_.can(Gear::Shotgun) ? Row::Apart : Row::Hidden;
    if (item == "martelo") return who_.can(Gear::Hammer) ? Row::Apart : Row::Hidden;
    if (item == "armadilha" || item == "municao" || item == "bandagem" || item == "antisseptico") return Row::Hidden; // A folha os conta mais abaixo e no canto da tela.
    return held > 0 || gearNamed(item) ? Row::Counted : Row::Hidden;
}

std::vector<Dossier::Line> Case::bagLines() const {
    using enum Line::Kind;
    std::string unused;
    for (const ItemDef& one : room_.items) if (!toolHasFunction(one.id)) {
        if (!unused.empty()) unused += ", ";
        unused += one.name;
    }
    return {
        {Quiet, "Ainda não funciona nesta versão: " + unused + "."},
        {Section, "Preparo"},
        {Text, std::format("Curativos: {}   ·   Antisséptico: {}   ·   Torniquete: {}", clinic().bandages(), clinic().antiseptic(), clinic().tourniquets())},
        {Quiet, padHint("I abre a clínica de campo para diagnóstico e procedimentos.", "{LB}, Clínica: diagnóstico e procedimentos em campo.")},
        {Section, "Dispositivos"},
        {Text, std::format("Armadilha em estoque: {}", items().count("armadilha", Items::hand))},
        {Quiet, padHint("Y na parede arma a armadilha.", "{LB}, Vedar / armadilha: na parede, arma a armadilha.")},
    };
}
} // namespace venn
