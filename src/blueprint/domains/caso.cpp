#include "all.hpp"
#include "caso_partida.hpp"

#include "../../actors/actors.hpp"
#include "../../animation/avatar.hpp"
#include "../../audio/audio.hpp"
#include "../../render/renderer.hpp"
#include "../../ui/field_sheet.hpp"
#include "../../ui/dossier.hpp"
#include "../../gameplay/exploration.hpp"
#include "../../platform/gamepad.hpp"
#include "../nodes/tela.hpp"
#include "../../ui/notebook.hpp"
#include "../../ui/theme.hpp"
#include "../../ui/tutorial.hpp"

#include <glm/glm.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>

namespace venn {
namespace {
using Json = nlohmann::json;
using Topic = StoryState::Topic;

constexpr ImGuiWindowFlags sheetFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_NoNavInputs;

std::string clockText(double seconds) {
    const int minute = int(std::fmod(seconds, 86400) / 60);
    return std::format("{:02}:{:02}", minute / 60, minute % 60);
}

void wrapped(const std::string& text) {
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(text.c_str(), text.c_str() + text.size());
    ImGui::PopTextWrapPos();
}

void quiet(const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, theme::textMuted);
    wrapped(text);
    ImGui::PopStyleColor();
}

// Janela dos painéis desta partida: `at` e `pivot` em frações da tela.
bool beginSheet(const char* id, ImVec2 at, ImVec2 pivot, float width) {
    const auto* viewport = ImGui::GetMainViewport();
    const ImVec2 work = viewport->WorkSize;
    ImGui::SetNextWindowPos({viewport->WorkPos.x + work.x * at.x, viewport->WorkPos.y + work.y * at.y}, ImGuiCond_Always, pivot);
    ImGui::SetNextWindowSize({std::min(width, work.x * .9f), 0});
    ImGui::SetNextWindowSizeConstraints({0, 0}, {work.x * .9f, work.y * .8f});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(theme::background.x, theme::background.y, theme::background.z, .94f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {18, 16});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {12, 9});
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, {0, .5f});
    return ImGui::Begin(id, nullptr, sheetFlags);
}

void endSheet() {
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
}

class StoryScreen final : public Domain, Dossier {
public:
    explicit StoryScreen(const SceneStage& stage)
        : systems_(stage.systems), player_(stage.player), renderer_(stage.renderer), audio_(stage.audio),
          view_(stage.view), actors_(stage.actors), state_(stage.systems, stage.player) {
        systems_.story = &state_;
    }
    ~StoryScreen() override {
        if (framed_) view_.zoom = framed_->zoom;
    }

    std::string_view key() const override { return "caso"; }
    void translate(glm::vec3 d) override {
        if (framed_) framed_->face += d;
    }
    void advance(float) override {
        state_.advance();
        write();
        if (framed_ && state_.talking().empty()) {
            view_.forward = framed_->forward;
            view_.zoom = framed_->zoom;
            framed_.reset();
        }
    }
    void stance(Stance& pose) const override {
        if (state_.talking().empty()) return;
        pose.firstPerson = true; // O retrato é o rosto de quem fala, visto dos olhos do jogador.
        pose.speaker = state_.talking();
    }

    void save(Json& out) const override {
        state_.save(out);
        // Sem foto, nada além do JSON é gravado; a pasta é a do arquivo da partida.
        state_.notebook().save(out["caderno"], systems_.session->file().parent_path().string());
    }
    void check(const Json& in) const override {
        state_.check(in);
        if (!in.contains("caderno") || !in["caderno"].is_object())
            throw std::invalid_argument("a parte \"caso\" do arquivo está errada");
        Notebook trial; // Um campo de outro tipo para aqui, com a partida de agora intacta.
        trial.load(in["caderno"], systems_.session->file().parent_path().string());
    }
    void load(const Json& in) override {
        if (framed_) view_.zoom = framed_->zoom; // Para onde olhar é da partida que volta.
        framed_.reset();
        state_.turn({});
        state_.load(in);
        state_.notebook().reset();
        written_ = 0;
        if (!in.is_null()) {
            state_.notebook().load(in["caderno"], systems_.session->file().parent_path().string());
            written_ = state_.notes().size(); // Já estão no caderno que voltou.
        }
    }

    bool panel(std::string_view name, bool open) override {
        if (!std::ranges::contains(StoryState::pages, name)) return false;
        if (open) state_.turn(name);
        else if (state_.page() == name) state_.turn({});
        return true;
    }
    bool shows(std::string_view name) const override {
        return name == "conversa" ? !state_.talking().empty() : !name.empty() && state_.page() == name;
    }
    bool says(std::string_view npc, std::string_view speech) const override { return state_.shown(npc, speech); }
    Cover cover() const override {
        if (state_.question() || !state_.talking().empty() || !state_.page().empty()) return Cover::Panel;
        return state_.lesson() || (!state_.objective().empty() && !state_.dossier()) || clocked() ? Cover::Mark : Cover::None;
    }

    bool key(int code) override {
        const auto scancode = SDL_Scancode(code);
        const bool leave = scancode == SDL_SCANCODE_ESCAPE;
        if (state_.question()) {
            if (leave) answer(0);
            else pick(scancode, int(state_.question()->options.size()), [&](int row) { answer(row + 1); });
            return true;
        }
        if (!state_.talking().empty()) {
            if (state_.sectioned()) {
                switch (scancode) {
                case SDL_SCANCODE_ESCAPE:
                case SDL_SCANCODE_E:
                case SDL_SCANCODE_I:
                    state_.hangUp();
                    return true;
                case SDL_SCANCODE_LEFT:
                case SDL_SCANCODE_RIGHT: {
                    const auto secs = state_.sections();
                    if (secs.size() > 1) {
                        const auto it = std::ranges::find(secs, state_.talkSection());
                        const int cur = it == secs.end() ? 0 : int(it - secs.begin());
                        const int next = (cur + (scancode == SDL_SCANCODE_LEFT ? int(secs.size()) - 1 : 1)) % int(secs.size());
                        state_.selectSection(secs[std::size_t(next)]);
                    }
                    return true;
                }
                case SDL_SCANCODE_UP:
                case SDL_SCANCODE_DOWN: {
                    const auto topics = state_.sectionTopics();
                    if (!topics.empty()) {
                        const int count = int(topics.size());
                        const int focus = std::clamp(state_.talkFocus(), 0, count - 1);
                        state_.setFocus((focus + (scancode == SDL_SCANCODE_UP ? count - 1 : 1)) % count);
                    }
                    return true;
                }
                case SDL_SCANCODE_RETURN:
                case SDL_SCANCODE_KP_ENTER: {
                    const auto topics = state_.sectionTopics();
                    if (!topics.empty()) {
                        const int focus = std::clamp(state_.talkFocus(), 0, int(topics.size()) - 1);
                        state_.setFocus(focus);
                        choose(topics[std::size_t(focus)]);
                    }
                    return true;
                }
                case SDL_SCANCODE_1: case SDL_SCANCODE_2: case SDL_SCANCODE_3:
                case SDL_SCANCODE_4: case SDL_SCANCODE_5: case SDL_SCANCODE_6:
                case SDL_SCANCODE_7: case SDL_SCANCODE_8: case SDL_SCANCODE_9: {
                    const int index = int(scancode - SDL_SCANCODE_1);
                    const auto topics = state_.sectionTopics();
                    if (index >= 0 && index < int(topics.size())) {
                        state_.setFocus(index);
                        choose(topics[std::size_t(index)]);
                    }
                    return true;
                }
                default:
                    return false;
                }
            }
            if (leave) {
                state_.hangUp();
                return true;
            }
            if (scancode == SDL_SCANCODE_UP || scancode == SDL_SCANCODE_DOWN ||
                scancode == SDL_SCANCODE_RETURN || scancode == SDL_SCANCODE_KP_ENTER ||
                scancode == SDL_SCANCODE_E || (scancode >= SDL_SCANCODE_1 && scancode <= SDL_SCANCODE_9)) {
                if (!state_.answering()) {
                    const auto topics = state_.topics();
                    const auto pickCode = scancode == SDL_SCANCODE_KP_ENTER ? SDL_SCANCODE_RETURN : scancode;
                    pick(pickCode, int(topics.size()), [&](int row) { choose(topics[std::size_t(row)]); });
                }
                return true;
            }
            return false;
        }
        const auto page = state_.page();
        if (page.empty()) return false;
        if (state_.notebook().editing()) return true;
        if (leave) {
            state_.turn({});
            return true;
        }
        // A tecla que abriu também fecha. A de outro painel fecha este e segue, para abrir o dela.
        static constexpr std::pair<std::string_view, std::string_view> openers[]{
            {"notebook", "caderno"}, {"guide", "guia"}, {"report", "relatorio"}, {"inventory", ""}, {"clinic", ""}};
        for (const auto& [action, opens] : openers) if (pressed(scancode, action)) {
            state_.turn({});
            return opens == page;
        }
        if (page == "caderno") return scancode == SDL_SCANCODE_N || state_.notebook().key(scancode); // Lá, N fecharia o caderno por fora de `turn`.
        if (page != "guia" || (scancode != SDL_SCANCODE_LEFT && scancode != SDL_SCANCODE_RIGHT)) return false;
        turnDifficulty(scancode == SDL_SCANCODE_LEFT ? -1 : 1);
        return true;
    }

    void draw(const View&) override {
        if (state_.question()) drawQuestion();
        else if (!state_.talking().empty()) drawTalk();
        else if (state_.page() == "caderno") drawNotebook();
        else if (state_.page() == "guia") drawGuide();
        else if (state_.page() == "relatorio") drawReport();
        else drawMarks();
        if (cover() == Cover::Mark && clocked()) drawClock();
    }

private:
    bool clocked() const { return state_.times() != 1 && !state_.dossier(); } // A ocorrência mostra a própria hora.
    bool pressed(SDL_Scancode code, std::string_view action) const {
        const auto wanted = systems_.actions->find(action);
        return wanted && *wanted == ActionId(std::uint16_t(code));
    }
    double daySecond() const { return systems_.clock->start() + systems_.clock->now(); }

    // Setas, Enter e números numa lista de `count` linhas.
    template<class F> void pick(SDL_Scancode code, int count, F&& chosen) {
        if (count == 0) return;
        row_ = std::clamp(row_, 0, count - 1);
        if (code == SDL_SCANCODE_UP || code == SDL_SCANCODE_DOWN) {
            row_ = (row_ + (code == SDL_SCANCODE_UP ? count - 1 : 1)) % count;
            audio_.ui("ui_move", .25f);
        } else if (code == SDL_SCANCODE_RETURN || code == SDL_SCANCODE_E) chosen(row_);
        else if (const int digit = int(code) - int(SDL_SCANCODE_1); digit >= 0 && digit < std::min(count, 9)) chosen(digit);
    }
    void answer(int option) {
        audio_.ui("ui_confirm", .3f);
        row_ = 0;
        state_.answer(option);
    }
    void choose(const Topic& topic) {
        audio_.ui("ui_confirm", .3f);
        state_.choose(topic);
    }
    void turnDifficulty(int by) {
        if (!state_.chosenDifficulty()) return;
        state_.difficulty((state_.difficulty() + by + Tutorial::modeCount) % Tutorial::modeCount);
        audio_.ui("ui_move", .35f);
    }

    // Uma linha de lista, com o foco do teclado e do controle.
    bool choice(int row, const std::string& text) {
        const bool focused = row == row_;
        if (focused) ImGui::PushStyleColor(ImGuiCol_Button, theme::frameHovered);
        const auto size = ImGui::CalcTextSize(text.c_str(), nullptr, false, ImGui::GetContentRegionAvail().x - 24);
        ImGui::PushID(row);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const bool clicked = ImGui::Button("##linha", {-1, size.y + 18});
        if (ImGui::IsItemHovered() && (ImGui::GetIO().MouseDelta.x != 0 || ImGui::GetIO().MouseDelta.y != 0)) row_ = row;
        ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), ImGui::GetFontSize(), {at.x + 12, at.y + 9},
                                            ImGui::GetColorU32(focused ? theme::amber : theme::text), text.c_str(), nullptr, size.x + 1);
        ImGui::PopID();
        if (focused) ImGui::PopStyleColor();
        return clicked;
    }

    void drawQuestion() {
        const auto& question = *state_.question();
        int chosen = -1;
        row_ = std::clamp(row_, 0, int(question.options.size()) - 1);
        if (beginSheet("##pergunta", {.5f, .5f}, {.5f, .5f}, 520)) {
            wrapped(question.title);
            ImGui::Spacing();
            for (int i = 0; i < int(question.options.size()); ++i)
                if (choice(i, std::format("{}. {}", i + 1, question.options[std::size_t(i)]))) chosen = i;
            ImGui::Spacing();
            quiet(padHint("Enter escolhe · Esc fecha", "{A} escolhe · {B} fecha"));
        }
        endSheet();
        if (chosen >= 0) answer(chosen + 1);
    }

    // O rosto de quem fala fica à direita do texto, no tamanho de um retrato. A vista de antes volta no fim da conversa.
    void frameSpeaker(glm::vec3 feet) {
        const auto eyes = actors_ ? actors_->eyes(state_.talking()) : std::nullopt;
        const glm::vec3 face = eyes ? *eyes : feet + glm::vec3(0, 1.55f, 0);
        if (framed_ && framed_->who == state_.talking() && glm::distance(framed_->face, face) < .12f) return;
        const glm::vec3 way = face - view_.eye;
        const float away = glm::length(way);
        if (away < .2f || player_.focused()) return;
        if (!framed_) framed_ = Framed{.forward = view_.forward, .zoom = view_.zoom};
        framed_->who = state_.talking();
        framed_->face = face;
        const ImVec2 screen = ImGui::GetMainViewport()->Size;
        const float unit = std::min(screen.x / FieldSheet::wide, screen.y / FieldSheet::tall) / std::max(1.f, screen.y);
        const float natural = std::tan(glm::radians(renderer_.baseFov()) * .5f);
        // Meia altura da folha: 45 cm em volta do rosto, sem passar do alcance da lente.
        view_.zoom = std::clamp(natural * away * FieldSheet::tall * unit / .45f, 1.f, 2.6f);
        const float shown = natural / view_.zoom, side = 800 * unit * shown, above = 260 * unit * shown;
        const float yaw = std::atan2(way.x, -way.z) - std::atan(side);
        const float pitch = std::asin(way.y / away) - std::atan(above / std::sqrt(1 + side * side));
        view_.forward = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
    }

    void drawTalk() {
        const auto target = systems_.targets->named(state_.talking());
        const auto feet = target ? systems_.targets->at(*target) : std::nullopt;
        if (!feet) return state_.hangUp(); // Saiu da cena.
        frameSpeaker(*feet);
        const bool sectioned = state_.sectioned();
        const auto topics = state_.sectionTopics();
        const int count = int(topics.size());
        bool leaving = false;
        std::string section;
        const Topic* chosen = nullptr;
        {
            FieldSheet sheet("Entrevista###venn_case_interview");
            using Face = FieldSheet::Face;
            constexpr ImU32 ground = IM_COL32(8, 14, 20, 245);
            sheet.fill(sheet.left(), sheet.top(), 716 - sheet.left(), sheet.bottom() - sheet.top(), ground);
            sheet.fade(716, sheet.top(), 416, sheet.bottom() - sheet.top(), ground, FieldSheet::Side::Right);
            sheet.fade(sheet.left(), 650, sheet.right() - sheet.left(), sheet.bottom() - 650, IM_COL32(8, 16, 23, 240), FieldSheet::Side::Up);
            sheet.place(90, 58, sectioned ? "ENTREVISTA" : "CONVERSA");
            sheet.label(90, 99, 790, 76, systems_.targets->name(*target), 50);
            float down = 0; // Quanto a resposta mais alta que o normal empurra as seções. Sobram duas linhas de perguntas.
            if (sectioned) {
                const auto secs = state_.sections();
                const std::string_view answer = state_.talkAnswer();
                if (answer.empty()) sheet.text(90, 197, "Escolha uma pergunta abaixo.", 24, FieldSheet::muted, Face::Serif, 770);
                else {
                    const bool fresh = answer != told_;
                    if (fresh) told_ = answer;
                    const float size = 25 * theme::captionScale, tall = sheet.measure(answer, size, Face::Serif, 770).y + 6;
                    down = std::clamp(tall - 236, 0.f, 94.f);
                    sheet.openArea("##depoimento", 90, 197, 800, 236 + down, tall);
                    if (fresh) ImGui::SetScrollY(0);
                    sheet.text(0, 0, answer, size, FieldSheet::ivory, Face::Serif, 770);
                    sheet.closeArea();
                }
                if (const int picked = sheet.tabs(100, 449 + down, 817, 50, secs, state_.talkSection()); picked >= 0)
                    section = secs[std::size_t(picked)];
                sheet.rule(90, 499 + down, 840);
            }
            const float from = sectioned ? 524 + down : 212, view = 796 - from;
            if (count == 0)
                sheet.text(90, from + 14, sectioned ? state_.emptySectionHint() : "Nenhum assunto agora.", 24, FieldSheet::muted, Face::Serif, 770);
            else if (sectioned) {
                // Mais de quatro perguntas dividem a folha em duas colunas, sem esconder nenhuma antes da hora.
                const int columns = count > 4 ? 2 : 1, tall = (count + columns - 1) / columns;
                const float width = columns == 1 ? 840.f : 412.f;
                const int focus = state_.talkFocus();
                ImGui::PushID(state_.talkSection().data(), state_.talkSection().data() + state_.talkSection().size());
                sheet.openArea("##perguntas", 90, from, 852, view, float(tall) * 66);
                for (int i = 0; i < count; ++i) {
                    const float y = float(i % tall) * 66;
                    ImGui::PushID(i);
                    if (sheet.choice("##pergunta", float(i / tall) * 428, y, width, 62,
                                     std::format("{}. {}", i + 1, topics[std::size_t(i)].title), focus == i).clicked) {
                        state_.setFocus(i);
                        chosen = &topics[std::size_t(i)];
                    }
                    ImGui::PopID();
                    if (focus == i && focus != revealed_) sheet.reveal(y, 66);
                }
                revealed_ = focus;
                sheet.closeArea();
                ImGui::PopID();
            } else {
                row_ = std::clamp(row_, 0, count - 1);
                const auto opens = [&](int i) {
                    const auto& category = topics[std::size_t(i)].category;
                    return !category.empty() && (i == 0 || topics[std::size_t(i - 1)].category != category);
                };
                float content = 0;
                for (int i = 0; i < count; ++i) content += opens(i) ? 104.f : 66.f;
                const bool ready = !state_.answering();
                const ImVec2 moved = ImGui::GetIO().MouseDelta;
                sheet.openArea("##assuntos", 90, from, 802, view, content);
                float y = 0;
                for (int i = 0; i < count; ++i) {
                    const auto& one = topics[std::size_t(i)];
                    if (opens(i)) {
                        sheet.label(0, y, 790, 34, one.category, 18, FieldSheet::muted);
                        y += 38;
                    }
                    ImGui::PushID(i);
                    const auto hit = sheet.choice("##assunto", 0, y, 790, 62, state_.heard(one.id) ? one.title + "  · já ouvido" : one.title,
                                                  row_ == i, ready);
                    ImGui::PopID();
                    if (hit.clicked) chosen = &one;
                    if (row_ == i && row_ != revealed_) sheet.reveal(y, 66);
                    if (hit.hot && (moved.x != 0 || moved.y != 0)) row_ = i;
                    y += 66;
                }
                revealed_ = row_;
                sheet.closeArea();
            }
            leaving = sheet.keyButton("##voltar", 90, 822, padHint("Esc", "{B}"), "Encerrar");
            sheet.label(300, 822, 580, 40, sectioned ? padHint("Esq./Dir. Seção · Cima/Baixo + Enter ou 1 a 9 Falar", "{LB}/{RB} Seção · D-pad + {A} Falar")
                                                     : padHint("Cima/Baixo + Enter ou 1 a 9 Falar", "D-pad + {A} Falar"),
                        16, FieldSheet::muted, Face::Mono, FieldSheet::Align::Right);
        }
        if (leaving) state_.hangUp();
        else if (!section.empty()) state_.selectSection(section);
        else if (chosen) choose(*chosen);
    }

    Dossier& papers() { return state_.dossier() ? *state_.dossier() : *this; }

    // As folhas de uma partida sem ocorrência.
    std::string reportTitle() const override { return "Relatório"; }
    std::vector<Line> reportLines() const override {
        std::vector<Line> out{{Line::Kind::Text, state_.result().empty() ? "Em andamento." : resultName() + "."}};
        if (!state_.reason().empty()) out.push_back({Line::Kind::Quiet, state_.reason()});
        if (const double paid = state_.received(); paid > 0) {
            out.push_back({Line::Kind::Section, "Recebido"});
            out.push_back({Line::Kind::Text, std::format("{:.0f}", paid)});
        }
        return out;
    }
    Notebook::Sources sources() override {
        Notebook::Sources sources;
        sources.contract = "CADERNO DE CAMPO";
        sources.title = state_.result().empty() ? "Em andamento" : resultName();
        sources.heading = "REGISTROS";
        sources.brief = state_.objective().empty() ? "Sem objetivo marcado." : "Objetivo: " + std::string(state_.objective());
        sources.clock = clockText(daySecond());
        sources.floors = floors();
        return sources;
    }
    std::string controls() const override { return systems_.actions->guide(); }
    std::string stakes() const override {
        return state_.difficulty() > 1 ? "As lições não aparecem nesta dificuldade." : "As lições aparecem na tela.";
    }
    std::string tip() const override { return {}; }

    void drawNotebook() {
        Notebook& book = state_.notebook();
        book.draw(papers().sources(), renderer_, audio_);
        if (!book.visible()) state_.turn({}); // Fechado pelo botão da janela.
        if (auto notice = book.takeNotice(); notice && systems_.screen) systems_.screen->notice(*notice, 3);
    }

    // Os registros novos entram no caderno no mesmo quadro: a partida salva leva os dois.
    void write() {
        for (; written_ < state_.notes().size(); ++written_) {
            const auto& one = state_.notes()[written_];
            if (one.kind == "nota") state_.notebook().note(one.text);
            else state_.notebook().record(one.kind == "prova" ? Notebook::Kind::Evidence : one.kind == "relato" ? Notebook::Kind::Testimony
                                                                                 : Notebook::Kind::Sample, one.text);
        }
    }

    // Uma folha por altura de piso: contorno dos cômodos, com lajes e escadas em traço fino.
    std::vector<Notebook::PlanFloor> floors() const {
        const Room& room = player_.house();
        std::vector<float> levels;
        for (const Zone& zone : room.zones) if (!std::ranges::contains(levels, zone.floor)) levels.push_back(zone.floor);
        std::ranges::sort(levels);
        std::vector<Notebook::PlanFloor> out;
        for (const float level : levels) {
            Notebook::PlanFloor floor;
            floor.title = levels.size() == 1 ? "Planta" : std::format("Piso {}", out.size() + 1);
            floor.scale = 16;
            const auto box = [&](glm::vec2 low, glm::vec2 high, bool detail) {
                const glm::vec2 corners[]{low, {high.x, low.y}, high, {low.x, high.y}};
                for (int i = 0; i < 4; ++i) floor.lines.push_back({corners[i], corners[(i + 1) % 4], detail});
            };
            for (const Zone& zone : room.zones) if (zone.floor == level) box(zone.low, zone.high, false);
            for (const StairFlight& flight : room.flights)
                if (std::abs(flight.floor - level) <= .5f) box({flight.rect.x, flight.rect.z}, {flight.rect.y, flight.rect.w}, true);
            out.push_back(std::move(floor));
        }
        return out;
    }

    void drawGuide() {
        bool leaving = false;
        {
            FieldSheet sheet("Guia###guia");
            using Face = FieldSheet::Face;
            sheet.fill(sheet.left(), sheet.top(), sheet.right()-sheet.left(), sheet.bottom()-sheet.top(), IM_COL32(8,16,23,250));
            const auto source = papers().sources();
            sheet.place(140, 78, source.heading);
            sheet.label(140, 111, 1290, 94, "Guia de campo", 66);
            const char* pad = padGuide();
            const std::string controls = pad ? pad : papers().controls();
            std::vector<std::string_view> rows;
            std::string_view remaining = controls;
            while (!remaining.empty()) {
                const auto split = remaining.find_first_of("\n");
                auto line = remaining.substr(0, split);
                while (!line.empty()) {
                    const auto part = line.find(" · ");
                    if (!line.substr(0, part).empty()) rows.push_back(line.substr(0, part));
                    if (part == line.npos) break;
                    line.remove_prefix(part + 4);
                }
                if (split == remaining.npos) break;
                remaining.remove_prefix(split + 1);
            }
            const int perColumn = std::max(1, int((rows.size() + 2) / 3));
            const float content = std::max(408.f, float(perColumn) * 34.f);
            sheet.openArea("##controles", 140, 202, 1320, 422, content);
            for (int i = 0; i < int(rows.size()); ++i) {
                const float x = float(i / perColumn) * 452.f, y = float(i % perColumn) * 34.f;
                auto text = rows[std::size_t(i)];
                auto key = theme::splitKey(text);
                if (key.empty()) {
                    const auto space = text.find(' ');
                    if (space != text.npos) { key = text.substr(0, space); text.remove_prefix(space + 1); }
                }
                sheet.border(x, y + 1, 127, 31, FieldSheet::line);
                sheet.label(x, y + 1, 127, 31, key, 16, FieldSheet::amber, Face::Mono, FieldSheet::Align::Center);
                sheet.label(x + 137, y, 291, 34, text, 22);
                sheet.rule(x + 137, y + 33, 291);
            }
            sheet.closeArea();
            if (state_.chosenDifficulty()) {
                sheet.label(140, 666, 240, 58, "Dificuldade", 26);
                if (sheet.command("##anterior", 386, 670, 65, 50, "<")) turnDifficulty(-1);
                if (sheet.command("##modo", 452, 670, 216, 50, Tutorial::modeName(Difficulty(state_.difficulty())))) turnDifficulty(1);
                if (sheet.command("##proximo", 669, 670, 65, 50, ">")) turnDifficulty(1);
                sheet.text(140, 725, papers().stakes(), 23, FieldSheet::muted, Face::Serif, 1290);
                const auto tip = papers().tip();
                if (!tip.empty()) sheet.text(775, 657, tip, 19, FieldSheet::ivory, Face::Serif, 680);
            }
            leaving = sheet.keyButton("##voltar", 140, 822, padHint("Esc", "{B}"), "Voltar");
        }
        if (leaving) state_.turn({});
    }

    std::string resultName() const {
        const auto result = state_.result();
        return result == "sucesso" ? "Concluído com sucesso" : result == "parcial" ? "Concluído em parte" : "Fracasso";
    }

    void drawReport() {
        bool leaving = false, book = false;
        {
            FieldSheet sheet("Relatório###relatorio");
            using Face = FieldSheet::Face;
            sheet.fill(sheet.left(), sheet.top(), sheet.right()-sheet.left(), sheet.bottom()-sheet.top(), IM_COL32(8,16,23,250));
            const auto source = papers().sources();
            sheet.place(140, 78, source.heading);
            sheet.label(140, 111, 1290, 94, "Balanço do contrato", 66);
            sheet.label(140, 224, 600, 42, "REGISTROS", 18, FieldSheet::amber, Face::Mono);
            int evidence = 0, testimony = 0, samples = 0;
            for (const auto& note : state_.notes()) {
                if (note.kind == "prova") ++evidence;
                else if (note.kind == "relato") ++testimony;
                else if (note.kind == "amostra") ++samples;
            }
            const std::pair<const char*, int> counts[] = {{"Observações", evidence}, {"Depoimentos", testimony},
                {"Amostras", samples}, {"Fotografias", int(state_.notebook().photoCount())}, {"Gravações", int(source.tapes.size())}};
            for (int i = 0; i < int(std::size(counts)); ++i) {
                const float y = 265.f + 58.f * float(i);
                sheet.label(140, y, 484, 57, counts[i].first, 26);
                sheet.label(630, y, 110, 57, std::format("{:02}", counts[i].second), 18, FieldSheet::amber, Face::Mono);
                sheet.rule(140, y + 57, 551);
            }
            sheet.label(890, 224, 665, 42, papers().reportTitle(), 18, FieldSheet::amber, Face::Mono);
            sheet.label(890, 268, 610, 86, source.title, 44);
            sheet.text(890, 359, source.brief, 23, FieldSheet::ivory, Face::Serif, 579);
            const auto lines = papers().reportLines();
            float height = 0;
            for (const auto& line : lines) height += sheet.measure(line.text, line.kind == Line::Kind::Section ? 18 : 23, line.kind == Line::Kind::Section ? Face::Mono : Face::Serif, 570).y + 12;
            for (const auto& line : state_.report()) height += sheet.measure(line.title, 18, Face::Mono, 570).y + sheet.measure(line.text, 23, Face::Serif, 570).y + 24;
            sheet.openArea("##balanco", 890, 493, 590, 212, height);
            float y = 0;
            for (const auto& line : lines) {
                const bool section = line.kind == Line::Kind::Section;
                const std::string text = line.kind == Line::Kind::Item ? "• " + line.text : line.text;
                y += sheet.text(0, y, text, section ? 18 : 23, section ? FieldSheet::amber : line.kind == Line::Kind::Quiet ? FieldSheet::muted : FieldSheet::ivory, section ? Face::Mono : Face::Serif, 570) + 12;
            }
            for (const auto& line : state_.report()) {
                y += sheet.text(0, y, line.title, 18, FieldSheet::amber, Face::Mono, 570) + 12;
                y += sheet.text(0, y, line.text, 23, FieldSheet::ivory, Face::Serif, 570) + 12;
            }
            sheet.closeArea();
            book = sheet.command("##caderno", 890, 724, 450, 55, "N   Consultar o caderno");
            leaving = sheet.keyButton("##voltar", 140, 822, padHint("Esc", "{B}"), "Voltar");
        }
        if (book) state_.turn("caderno");
        else if (leaving) state_.turn({});
    }

    void drawCard(const char* id, const char* heading, std::string_view text, std::string_view action, float& y) {
        const auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos({viewport->WorkPos.x + 24, y});
        ImGui::SetNextWindowBgAlpha(.86f);
        ImGui::Begin(id, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                                  ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
        ImGui::TextColored(theme::textMuted, "%s", heading);
        ImGui::PushTextWrapPos(std::min(380.f, viewport->WorkSize.x * .4f));
        ImGui::TextUnformatted(text.data(), text.data() + text.size());
        const auto resolved = systems_.actions->label(action);
        const std::string_view shown = !resolved.empty() ? resolved : action;
        if (!shown.empty())
            ImGui::TextColored(theme::amber, "%s", padKeys(std::string(shown).c_str()));
        ImGui::PopTextWrapPos();
        y += ImGui::GetWindowSize().y + 10;
        ImGui::End();
    }

    void drawMarks() {
        float y = ImGui::GetMainViewport()->WorkPos.y + 24;
        if (!state_.objective().empty() && !state_.dossier()) drawCard("##objetivo", "OBJETIVO", state_.objective(), state_.objectiveAction(), y);
        if (const auto* lesson = state_.lesson()) drawCard("##licao", "LIÇÃO", lesson->text, lesson->action, y);
    }

    void drawClock() {
        const auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos({viewport->WorkPos.x + viewport->WorkSize.x * .5f, viewport->WorkPos.y + 24}, ImGuiCond_Always, {.5f, 0});
        ImGui::SetNextWindowBgAlpha(.86f);
        ImGui::Begin("##relogio", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                                           ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
        std::string text = std::format("{} · tempo {:g}×", clockText(daySecond()), state_.times());
        if (state_.until()) text += " até " + clockText(*state_.until());
        ImGui::TextColored(theme::amber, "%s", text.c_str());
        ImGui::End();
    }

    Systems& systems_;
    Exploration& player_;
    Renderer& renderer_;
    Audio& audio_;
    View& view_;
    Actors* actors_;
    StoryState state_;
    // De quem é o retrato e como o jogador olhava antes dele.
    struct Framed {
        std::string who;
        glm::vec3 face{}, forward{};
        float zoom = 1;
    };
    std::optional<Framed> framed_;
    std::string told_;   // A resposta à mostra: a nova volta ao começo.
    int revealed_ = -1;  // A linha que a rolagem já alcançou.
    std::size_t written_ = 0; // Registros que já estão no caderno.
    int row_ = 0; // A linha com o foco na conversa ou na pergunta.
};
}  // namespace

std::unique_ptr<Domain> openStory(const SceneStage& stage) { return std::make_unique<StoryScreen>(stage); }

}  // namespace venn
