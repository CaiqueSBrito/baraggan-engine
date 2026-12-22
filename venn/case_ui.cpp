#include "case.hpp"
#include "devices.hpp"
#include "dialogue.hpp"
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

void hudText(ImDrawList& list, ImVec2 position, const char* text, ImU32 color, float width = 0.f) {
    list.AddText(nullptr, 0.f, {position.x + 1.f, position.y + 1.f}, IM_COL32(5, 7, 7, 250), text, nullptr, width);
    list.AddText(nullptr, 0.f, position, color, text, nullptr, width);
}

float hudCaption(ImDrawList& list, float center, float bottom, float width, const char* text, ImU32 color) {
    const ImVec2 size = ImGui::CalcTextSize(text, nullptr, false, width);
    hudText(list, {center - size.x * .5f, bottom - size.y}, text, color, width);
    return bottom - size.y - 4.f;
}

// Planta relativa do registro em XZ, sem dados ao vivo nem indicação de objetivo.
void recordedPosition(glm::vec3 origin, glm::vec3 reading) {
    const float width = ImGui::GetContentRegionAvail().x;
    if (width < 80.f) return;
    const float height = ImGui::GetTextLineHeightWithSpacing() * 6.f;
    const ImVec2 top = ImGui::GetCursorScreenPos();
    const ImVec2 end{top.x + width, top.y + height};
    const ImVec2 center{top.x + width * .5f, top.y + height * .5f};
    const auto offset = reading - origin;
    const float scale = (height * .5f - 13.f) / std::max({2.f, std::abs(offset.x), std::abs(offset.z)});
    const ImVec2 hit{center.x + offset.x * scale, center.y - offset.z * scale};
    auto& list = *ImGui::GetWindowDrawList();
    list.AddRectFilled(top, end, IM_COL32(17, 22, 22, 255));
    list.AddLine({top.x + 8.f, center.y}, {end.x - 8.f, center.y}, IM_COL32(68, 78, 75, 255));
    list.AddLine({center.x, top.y + 8.f}, {center.x, end.y - 8.f}, IM_COL32(68, 78, 75, 255));
    list.AddText({end.x - 24.f, center.y + 3.f}, hudInk, "+X");
    list.AddText({center.x + 5.f, top.y + 4.f}, hudInk, "+Z");
    list.AddLine(center, hit, IM_COL32(168, 151, 115, 255));
    list.AddCircle(center, 4.f, hudInk, 12, 1.5f);
    list.AddCircleFilled(hit, 3.f, hudAmber, 12);
    ImGui::Dummy({width, height});
    ImGui::TextWrapped("Leitura relativa ao aparelho (m): X %+.1f   Y %+.1f   Z %+.1f",
                       offset.x, offset.y, offset.z);
}
} // namespace

void Case::draw() {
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
            if (ImGui::Button("Encerrar [Esc / I]")) closeRequested = true;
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
            hint("Esq./Dir.: trocar seção · Cima/Baixo + Enter ou 1–9: falar · Esc/I: encerrar");
            ImGui::Separator();

            ImGui::PushID(section);
            if (ImGui::BeginChild("perguntas", {0.f, 0.f}, ImGuiChildFlags_None)) {
                const int count = interviewTopicCount(resident, section);
                if (count == 0) {
                    if (section == int(Section::Evidence)) hint("Nenhum vestígio ou amostra para apresentar.");
                    else if (section == int(Section::Photo)) hint("Nenhuma fotografia para mostrar.");
                    else hint("Nenhuma pergunta disponível.");
                } else {
                    hint("Clique em uma pergunta ou use as teclas numéricas.");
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
        return;
    }
    const auto time = clockAt(startSeconds + double(state.elapsed) * clockScale);
    const auto until = clockAt(watchTarget_);
    constexpr int rate[] = {1, 12, 60, 240};

    if (inventoryOpen_) {
        drawInventory();
        return;
    }
    if (!notebook_) {
        auto& list = *ImGui::GetForegroundDrawList();
        const ImVec2 top = viewport->Pos;
        const ImVec2 size = viewport->Size;
        const float line = ImGui::GetTextLineHeightWithSpacing();
        const float gutter = line;
        const float textWidth = std::max(20.f, size.x - gutter * 2.f);
        const ImVec2 center{top.x + size.x * .5f, top.y + size.y * .5f};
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
        if (help_) hudText(list, {top.x + gutter, top.y + gutter + line}, "N Caderno   Tab Inventário   F2 Instruções   F3 Aparelhos", hudInk, textWidth);

        if (!inCab_ && !finished()) {
            const bool gun = inventory_.equipped() == Tool::Shotgun;
            const bool aimed = gun && braced_;
            const float offset = aimed ? 3.f : gun ? 5.f + 4.f * (1.f - breath_) : 5.f;
            const float length = aimed ? 4.f : 3.f;
            for (int sign : {-1, 1}) {
                const float a = sign * offset, b = sign * (offset + length);
                list.AddLine({center.x + a, center.y}, {center.x + b, center.y}, IM_COL32(0, 0, 0, 180), 3.f);
                list.AddLine({center.x, center.y + a}, {center.x, center.y + b}, IM_COL32(0, 0, 0, 180), 3.f);
                list.AddLine({center.x + a, center.y}, {center.x + b, center.y}, hudInk);
                list.AddLine({center.x, center.y + a}, {center.x, center.y + b}, hudInk);
            }
        }

        if (aid_ >= 0) {
            char care[80];
            std::snprintf(care, sizeof care, "Socorrendo %s · solte [E] para interromper", speakers[aid_]);
            hudText(list, {top.x + gutter, top.y + size.y - line * 2.f}, care, hudAmber, textWidth);
        } else if (breath_ < .25f) {
            hudText(list, {top.x + gutter, top.y + size.y - line * 2.f}, "Fôlego curto.", hudAmber, textWidth);
        }
        const float captionWidth = std::min(560.f, textWidth);
        float bottom = top.y + size.y - line;
        if (!subtitle_.empty() && state.speaking >= 0 && state.speaking < Parasite) {
            char lineText[1152];
            std::snprintf(lineText, sizeof lineText, "%s: %s", speakers[state.speaking], subtitle_.c_str());
            bottom = hudCaption(list, center.x, bottom, captionWidth, lineText, hudInk);
        }
        const char* action = prompt_;
        if (finished() && collapseGrace_ <= 0.f)
            action = inCab_ ? "E Desembarcar · N Balanço" : "Ocorrência encerrada · N para consultar o balanço";
        else if (!action && inCab_) action = "E Desembarcar · X Vigiar";
        if (action) bottom = hudCaption(list, center.x, bottom, captionWidth, action, hudInk);
        if (feedbackHold_ > 0.f && !feedback_.empty())
            hudCaption(list, center.x, bottom, captionWidth, feedback_.c_str(), hudAmber);
        return;
    }

    pushPanelStyle(*viewport);
    if (ImGui::Begin("Caderno de Bane###venn_case_notebook", nullptr, panelFlags)) {
        const auto actionButton = [&](const char* label, SDL_Scancode code) {
            if (ImGui::Button(label)) key(code);
        };
        ImGui::TextColored(amber, "%s · %s · %02d:%02d",
                           spec_.title.c_str(), spec_.upperId().c_str(), time.hour, time.minute);
        actionButton("Voltar [N]", SDL_SCANCODE_N);
        ImGui::SameLine();
        actionButton("Salvar [F5]", SDL_SCANCODE_F5);
        ImGui::SameLine();
        actionButton("Carregar [F9]", SDL_SCANCODE_F9);
        if (!feedback_.empty() && feedbackHold_ > 0.f) ImGui::TextWrapped("%s", feedback_.c_str());
        ImGui::Spacing();

        const char* pages[] = {"Contrato", spec_.venn() ? "Quadro" : "Provas", "Registros", "Preparo", "Balanço"};
        const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        const auto& style = ImGui::GetStyle();
        for (int i = 0; i < IM_ARRAYSIZE(pages); ++i) {
            const float buttonWidth = ImGui::CalcTextSize(pages[i]).x + 2.f * style.FramePadding.x;
            if (i > 0 && ImGui::GetItemRectMax().x + style.ItemSpacing.x + buttonWidth <= right)
                ImGui::SameLine();
            const bool active = i == notebookPage_;
            if (active) ImGui::PushStyleColor(ImGuiCol_Button, {.37f, .28f, .19f, 1.f});
            if (ImGui::Button(pages[i])) notebookPage_ = std::uint8_t(i);
            if (active) ImGui::PopStyleColor();
        }
        hint("PgUp / PgDn: trocar página");
        ImGui::Separator();

        ImGui::PushID(int(notebookPage_));
        if (ImGui::BeginChild("página", {0.f, 0.f}, ImGuiChildFlags_None)) {
            switch (notebookPage_) {
            case 0:
                heading("Termos do contrato");
                ImGui::Text("Contratante: %s", spec_.contractor.c_str());
                ImGui::Text("Cliente: %s", spec_.client.c_str());
                ImGui::Text("Local: %s", spec_.address.c_str());
                ImGui::Text("Valor combinado: R$ %d,00", agreedPayment);
                ImGui::TextWrapped("%s", spec_.request.c_str());
                if (spec_.venn()) {
                    heading("Quem mora na casa");
                    ImGui::TextWrapped("Mara trabalha numa lavanderia. Daren, seu marido, trabalha na construção. Lia tem 16 anos; Nilo, 8.");
                }
                heading("Condições");
                ImGui::TextWrapped("Se o serviço for pago e a casa tiver sofrido danos, há um único desconto de %d%%. O desconto não aumenta a cada dano.",
                                   spec_.damageDiscount);
                heading("Instruções");
                actionButton(help_ ? "Ocultar instruções [F2]" : "Mostrar instruções [F2]", SDL_SCANCODE_F2);
                if (help_) {
                    if (spec_.venn())
                        ImGui::TextWrapped("É possível investigar, preparar a casa ou observar sem seguir uma ordem. Use E para sair da cabine e I para bater à porta.");
                    else
                        ImGui::TextWrapped("Investigue o local e registre cada vestígio. Use O na mira do vestígio e I após encerrar o serviço para receber o pagamento.");
                    ImGui::TextWrapped("%s", controls);
                    ImGui::TextWrapped("%s", electronics_.controlsHelp());
                }
                break;
            case 1: {
                if (!spec_.venn()) {
                    heading("Provas");
                    hint("Mire no vestígio e pressione O para registrá-lo.");
                    for (std::size_t i = 0; i < spec_.traces.size(); ++i) {
                        ImGui::PushID(int(i));
                        if (traceCollected_[i]) {
                            ImGui::TextColored(amber, "%s", spec_.traces[i].title.c_str());
                            ImGui::TextWrapped("%s", spec_.traces[i].note.c_str());
                        } else ImGui::TextDisabled("* Vestígio pendente");
                        ImGui::PopID();
                    }
                    break;
                }
                heading("Cartões de investigação");
                if (!evidence_) {
                    hint("Nenhum cartão registrado. Converse com os moradores, examine objetos e colete vestígios.");
                } else {
                    hint("Setas Cima/Baixo: selecionar um cartão · Enter: marcar e depois ligar a outro.");
                    auto* storage = ImGui::GetStateStorage();
                    const auto focusKey = ImGui::GetID("foco anterior");
                    const int previousFocus = storage->GetInt(focusKey, -1);
                    for (int i = 0; i < int(Evidence::Count); ++i) {
                        if (!(evidence_ & (1u << i))) continue;
                        ImGui::PushID(i);
                        if (ImGui::Selectable(evidenceTitles[i], focusedEvidence_ == i)) focusedEvidence_ = i;
                        if (focusedEvidence_ == i) {
                            ImGui::TextWrapped("%s", evidenceNotes[i]);
                            if (i != previousFocus) ImGui::SetScrollHereY(.5f);
                        }
                        ImGui::PopID();
                    }
                    storage->SetInt(focusKey, focusedEvidence_);
                    if (selectedEvidence_ >= 0) ImGui::TextColored(amber, "Primeiro cartão: %s", evidenceTitles[selectedEvidence_]);
                    ImGui::BeginDisabled(focusedEvidence_ < 0 || focusedEvidence_ == selectedEvidence_);
                    actionButton(selectedEvidence_ < 0 ? "Marcar cartão [Enter]" : "Ligar cartões [Enter]", SDL_SCANCODE_RETURN);
                    ImGui::EndDisabled();
                }
                heading("Ligações de Bane");
                hint("São hipóteses, não respostas verificadas.");
                for (const auto link : links_)
                    ImGui::TextWrapped("%s  /  %s", evidenceTitles[int(link.first)], evidenceTitles[int(link.second)]);
                if (selectedEvidence_ >= 0) actionButton("Desmarcar [Backspace]", SDL_SCANCODE_BACKSPACE);
                else if (!links_.empty()) actionButton("Desfazer última [Backspace]", SDL_SCANCODE_BACKSPACE);
                break;
            }
            case 2: {
                const auto describe = [&](const Sample& frame) {
                    const auto when = clockAt(startSeconds + double(frame.elapsed) * clockScale);
                    ImGui::TextColored(amber, "%02d:%02d   %s", when.hour, when.minute, deviceNames[int(frame.kind)]);
                    if (frame.actor < 0) hint("Sem movimento identificado nesta leitura.");
                    else {
                        const char* observed = frame.kind == DeviceKind::Camera && frame.actor < Parasite ?
                            speakers[frame.actor] : "Movimento sem identificação";
                        ImGui::TextWrapped("%s", observed);
                        recordedPosition(frame.origin, frame.position);
                    }
                    ImGui::Text("Origem (m): X %+.1f   Y %+.1f   Z %+.1f", frame.origin.x, frame.origin.y, frame.origin.z);
                };
                heading("Monitor de gravações");
                if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_RightArrow))
                    ImGui::SetScrollHereY(0.f);
                if (samples_.empty()) {
                    hint("Nenhuma gravação disponível. Instale um aparelho e deixe-o observar o ambiente.");
                } else {
                    ImGui::BeginDisabled(sampleCursor_ <= 0);
                    actionButton("Anterior [Esq.]", SDL_SCANCODE_LEFT);
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    ImGui::BeginDisabled(sampleCursor_ >= int(samples_.size()) - 1);
                    actionButton("Próxima [Dir.]", SDL_SCANCODE_RIGHT);
                    ImGui::EndDisabled();
                    int cursor = std::clamp(sampleCursor_ + 1, 1, int(samples_.size()));
                    if (ImGui::SliderInt("Amostra", &cursor, 1, int(samples_.size()), "%d",
                                         ImGuiSliderFlags_NoInput))
                        sampleCursor_ = cursor - 1;
                    ImGui::Text("%d de %zu", cursor, samples_.size());
                    const auto& frame = samples_[std::size_t(cursor - 1)];
                    describe(frame);
                    ImGui::BeginDisabled(frame.kind != DeviceKind::Camera);
                    actionButton("Arquivar quadro [H]", SDL_SCANCODE_H);
                    ImGui::EndDisabled();
                }
                heading("Álbum");
                if (album_.empty()) {
                    hint("Arquive um quadro da câmera pelo Monitor. Ele permanece aqui mesmo quando a gravação é substituída.");
                } else {
                    const int last = int(album_.size()) - 1;
                    auto* storage = ImGui::GetStateStorage();
                    const auto albumKey = ImGui::GetID("quadro do álbum");
                    int back = std::clamp(storage->GetInt(albumKey), 0, last);
                    const bool older = ImGui::IsKeyPressed(ImGuiKey_Home, false);
                    const bool newer = ImGui::IsKeyPressed(ImGuiKey_End, false);
                    ImGui::BeginDisabled(back == last);
                    if (ImGui::Button("Anterior do álbum [Home]") || older) back = std::min(last, back + 1);
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    ImGui::BeginDisabled(back == 0);
                    if (ImGui::Button("Próximo do álbum [End]") || newer) back = std::max(0, back - 1);
                    ImGui::EndDisabled();
                    if (older || newer) ImGui::SetScrollHereY(.2f);
                    int number = last - back + 1;
                    if (ImGui::SliderInt("Quadro", &number, 1, last + 1, "%d", ImGuiSliderFlags_NoInput))
                        back = last + 1 - number;
                    storage->SetInt(albumKey, back);
                    ImGui::Text("%d de %zu", number, album_.size());
                    describe(album_[std::size_t(number - 1)]);
                }
                break;
            }
            case 3:
                heading("Inventário");
                ImGui::Text("Equipado: %.*s", int(handName(inventory_).size()), handName(inventory_).data());
                ImGui::Text("Munição: %d carregada · %d na reserva", loaded_, reserve_);
                ImGui::Text("Material de socorro: %d", medical_);
                ImGui::Text("%s em estoque: %d", deviceNames[0], inventory_.inHand(Tool::Camera));
                ImGui::Text("%s em estoque: %d", deviceNames[1], inventory_.inHand(Tool::Sensor));
                ImGui::Text("%s em estoque: %d", deviceNames[2], inventory_.trapStock());
                if (!supplied_ && spec_.deposit) hint("A caçamba da F-1000 guarda o restante do equipamento. Chegue perto e use J para retirar.");
                heading("Casa e aparelhos");
                ImGui::Text("Energia: %s", breakerOn_ ? "ligada" : "desligada");
                if (electronics_.deviceCount(venn::DeviceKind::Amplifier) > 0)
                    ImGui::Text("Amplificador: %s", !electronics_.carried(venn::DeviceKind::Amplifier).empty() ? "em mãos" :
                                                    !speakers_.empty() ? "ligado" : "desligado");
                ImGui::Text("Portas trancadas: %d   ·   Frestas vedadas: %d",
                            int(std::ranges::count(locked_, 1)), int(std::ranges::count(sealed_, 1)));
                if (devices_.empty()) hint("Nenhum aparelho instalado.");
                for (const auto& device : devices_)
                    ImGui::Text("%s %s · X %+.1f / Z %+.1f", deviceNames[int(device.kind)],
                                device.spent ? "acionado" : "instalado", device.position.x, device.position.z);
                if (state.evacuated) hint("Foi pedida a evacuação da família.");
                heading("Vigília");
                ImGui::Text("Vigiar até %02d:%02d   ·   Velocidade ×%d", until.hour, until.minute, rate[speed_]);
                hint("Em campo: [ / ] ajusta o horário, V muda a velocidade e X inicia ou interrompe a vigília.");
                break;
            case 4:
                heading("Desfecho da ocorrência");
                switch (outcome_) {
                case Outcome::Open: ImGui::TextUnformatted("Ocorrência em aberto"); break;
                case Outcome::Success: ImGui::TextColored(amber, "Serviço concluído"); break;
                case Outcome::Partial: ImGui::TextColored(amber, "Sucesso parcial"); break;
                case Outcome::Failure: ImGui::TextColored(amber, "Contrato fracassado"); break;
                }
                if (spec_.venn()) {
                    if (state.rescued) ImGui::TextUnformatted("Daren foi resgatado.");
                    for (int i = 0; i < Parasite; ++i) {
                        const auto& care = trauma_[i];
                        if (!state.actors[i].alive) ImGui::Text("%s: não sobreviveu", speakers[i]);
                        else if (care.buried) ImGui::Text("%s: sob os escombros", speakers[i]);
                        else if (i == Daren && state.critical) ImGui::TextUnformatted("Daren: em estado crítico");
                        else if (care.stabilized) ImGui::Text("%s: condição estabilizada", speakers[i]);
                        else if (care.deadline > 0.f) ImGui::Text("%s: precisa de socorro", speakers[i]);
                    }
                } else {
                    const auto registered = std::ranges::count(traceCollected_, 1);
                    ImGui::Text("Vestígios registrados: %d de %zu", int(registered), spec_.traces.size());
                }
                heading("Pagamento");
                ImGui::Text("Valor combinado: R$ %d,00", agreedPayment);
                if (state.damaged)
                    ImGui::TextWrapped("Dano material registrado. Se houver pagamento, o desconto único é de R$ %d,00 (%d%%).",
                                       agreedPayment - spec_.payout(true), spec_.damageDiscount);
                else ImGui::TextUnformatted("Sem desconto por dano material.");
                if (received_) {
                    ImGui::TextColored(amber, "Valor já recebido: R$ %d,00", received_);
                    hint("O contrato não será pago novamente.");
                } else if (finished()) {
                    if (payout_ == 0)
                        hint(playerFatal_ ? (spec_.venn() ? "O contrato não terá pagamento: Bane causou a morte de um morador." :
                                                            "O contrato não terá pagamento.") :
                                            "O contrato não terá pagamento.");
                    else {
                        ImGui::TextColored(amber, "A receber: R$ %d,00", payout_);
                        if (spec_.venn())
                            hint(state.actors[Mara].alive ? "Converse com Mara [I] para receber." : "Retire o valor no local combinado [I].");
                        else
                            hint("Feche o caderno e pressione [I] para receber.");
                    }
                } else hint("Pagamento pendente: a ocorrência ainda não foi encerrada.");
                break;
            }
        }
        ImGui::EndChild();
        ImGui::PopID();
    }
    ImGui::End();
    popPanelStyle();
}

void Case::drawInventory() {
    pushPanelStyle(*ImGui::GetMainViewport());
    if (ImGui::Begin("Inventário###venn_case_inventory", nullptr, panelFlags)) {
        ImGui::TextColored(amber, "Inventário da %s   ·   Tab ou Esc fecha", spec_.upperId().c_str());
        if (!feedback_.empty() && feedbackHold_ > 0.f) ImGui::TextWrapped("%s", feedback_.c_str());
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
                if (!equipped || *equipped != tool) order[orderCount++] = tool;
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

        heading("Dispositivos");
        ImGui::Text("Armadilha em estoque: %d", inventory_.trapStock());
        hint("Y na parede arma a armadilha.");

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
