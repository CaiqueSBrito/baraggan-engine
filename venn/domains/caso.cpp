#include "all.hpp"
#include "caso_partida.hpp"

#include "../audio.hpp"
#include "../dossier.hpp"
#include "../exploration.hpp"
#include "../gamepad.hpp"
#include "../nodes/tela.hpp"
#include "../notebook.hpp"
#include "../theme.hpp"
#include "../tutorial.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>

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

// Folha de guia ou de relatório: presa à borda esquerda, com a altura da tela.
bool beginPaper(const char* id, float width) {
    const auto* viewport = ImGui::GetMainViewport();
    const ImVec2 work = viewport->WorkSize;
    const float edge = std::clamp(work.x * .025f, 6.f, 24.f);
    ImGui::SetNextWindowPos({viewport->WorkPos.x + edge, viewport->WorkPos.y + edge});
    ImGui::SetNextWindowSize({std::max(1.f, std::min(work.x - 2.f * edge, width)), std::max(1.f, work.y - 2.f * edge)});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, {0.016f, 0.016f, 0.024f, 0.855f});
    ImGui::PushStyleColor(ImGuiCol_Border, {0.7f, 0.585f, 0.35f, 0.545f});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 11.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {14.f, 12.f});
    return ImGui::Begin(id, nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                                     ImGuiWindowFlags_NoSavedSettings);
}

void endPaper() {
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

class StoryScreen final : public Domain, Dossier {
public:
    explicit StoryScreen(const SceneStage& stage)
        : systems_(stage.systems), player_(stage.player), renderer_(stage.renderer), audio_(stage.audio),
          state_(stage.systems, stage.player) {
        systems_.story = &state_;
    }

    std::string_view key() const override { return "caso"; }
    void advance(float) override {
        state_.advance();
        write();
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

    void drawTalk() {
        const auto target = systems_.targets->named(state_.talking());
        if (!target || !systems_.targets->at(*target)) return state_.hangUp(); // Saiu da cena.
        if (state_.sectioned()) {
            bool closeRequested = false;
            std::string chosenSection;
            std::optional<Topic> chosen;
            const auto secs = state_.sections();
            const std::string_view activeSection = state_.talkSection();
            theme::pushField();
            if (ImGui::Begin("Entrevista###venn_case_interview", nullptr, theme::fieldFlags)) {
                ImGui::TextColored(theme::fieldAmber, "Entrevista   ·   %s", std::string(systems_.targets->name(*target)).c_str());
                ImGui::SameLine();
                if (ImGui::Button(padHint("Encerrar [Esc / E]", "Encerrar [{B}]"))) closeRequested = true;
                theme::fieldHeading("Depoimento");
                const std::string_view answer = state_.talkAnswer();
                if (answer.empty()) theme::fieldHint("Escolha uma pergunta abaixo.");
                else ImGui::TextWrapped("%.*s", int(answer.size()), answer.data());
                ImGui::Spacing();

                const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
                const auto& style = ImGui::GetStyle();
                for (int i = 0; i < int(secs.size()); ++i) {
                    const std::string& name = secs[std::size_t(i)];
                    const float buttonWidth = ImGui::CalcTextSize(name.c_str()).x + 2.f * style.FramePadding.x;
                    if (i > 0 && ImGui::GetItemRectMax().x + style.ItemSpacing.x + buttonWidth <= right)
                        ImGui::SameLine();
                    const bool active = name == activeSection;
                    if (active) ImGui::PushStyleColor(ImGuiCol_Button, {.37f, .28f, .19f, 1.f});
                    if (ImGui::Button(name.c_str())) chosenSection = name;
                    if (active) ImGui::PopStyleColor();
                }
                theme::fieldHint(padHint("Esq./Dir.: trocar seção · Cima/Baixo + Enter ou 1 a 9: falar · Esc/E: encerrar",
                             "{LB}/{RB}: trocar seção · D-pad + {A}: falar · {B}: encerrar"));
                ImGui::Separator();

                ImGui::PushID(activeSection.data(), activeSection.data() + activeSection.size());
                if (ImGui::BeginChild("perguntas", {0.f, 0.f}, ImGuiChildFlags_None)) {
                    const auto topics = state_.sectionTopics();
                    if (topics.empty()) {
                        theme::fieldHint(state_.emptySectionHint());
                    } else {
                        theme::fieldHint(padHint("Clique em uma pergunta ou use as teclas numéricas.", "Escolha uma pergunta com o D-pad."));
                        const int focus = state_.talkFocus();
                        for (int i = 0; i < int(topics.size()); ++i) {
                            const auto& one = topics[std::size_t(i)];
                            const std::string label = std::format("{}. {}", i + 1, one.title);
                            ImGui::PushID(i);
                            if (ImGui::Selectable(label.c_str(), focus == i)) {
                                state_.setFocus(i);
                                chosen = one;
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
            if (closeRequested) state_.hangUp();
            else if (!chosenSection.empty()) state_.selectSection(chosenSection);
            else if (chosen) choose(*chosen);
            return;
        }
        const auto topics = state_.topics();
        const Topic* chosen = nullptr;
        row_ = std::clamp(row_, 0, std::max(0, int(topics.size()) - 1));
        // À esquerda: quem fala continua à vista, e a legenda, embaixo.
        if (beginSheet("##conversa", {.03f, .1f}, {0, 0}, 420)) {
            ImGui::TextColored(theme::amber, "%s", std::string(systems_.targets->name(*target)).c_str());
            ImGui::Spacing();
            if (topics.empty()) quiet("Nenhum assunto agora.");
            ImGui::BeginDisabled(state_.answering());
            const std::string* category = nullptr;
            for (int i = 0; i < int(topics.size()); ++i) {
                const auto& one = topics[std::size_t(i)];
                if (!one.category.empty() && (!category || *category != one.category)) quiet(one.category);
                category = &one.category;
                if (choice(i, state_.heard(one.id) ? one.title + "  · já ouvido" : one.title)) chosen = &one;
            }
            ImGui::EndDisabled();
            ImGui::Spacing();
            quiet(padHint("Enter pergunta · Esc encerra a conversa", "{A} pergunta · {B} encerra a conversa"));
        }
        endSheet();
        if (chosen) choose(*chosen);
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
        if (beginPaper("Guia###guia", 640)) {
            const std::string top = std::format("Guia de campo · {} fecha", systems_.actions->key("guide"));
            wrapped(padHint(top.c_str(), "Guia de campo · {B} fecha"));
            ImGui::Spacing();
            if (state_.chosenDifficulty()) {
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted("Dificuldade");
                ImGui::SameLine();
                if (ImGui::Button("<")) turnDifficulty(-1);
                ImGui::SameLine();
                ImGui::TextUnformatted(Tutorial::modeName(Difficulty(state_.difficulty())));
                ImGui::SameLine();
                if (ImGui::Button(">")) turnDifficulty(1);
                if (const auto text = papers().stakes(); !text.empty()) quiet(text);
            }
            ImGui::SeparatorText("Controles");
            const char* pad = padGuide();
            wrapped(pad ? pad : papers().controls());
            if (state_.chosenDifficulty()) {
                std::string keys = "Setas esquerda/direita trocam a dificuldade";
                if (const auto more = papers().tip(); !more.empty()) keys += " · " + more;
                ImGui::Spacing();
                quiet(padHint(keys.c_str(), "{LB}/{RB} trocam a dificuldade"));
            }
        }
        endPaper();
    }

    std::string resultName() const {
        const auto result = state_.result();
        return result == "sucesso" ? "Concluído com sucesso" : result == "parcial" ? "Concluído em parte" : "Fracasso";
    }

    void drawReport() {
        if (beginPaper("Relatório###relatorio", 560)) {
            wrapped(papers().reportTitle());
            ImGui::Spacing();
            for (const auto& line : papers().reportLines()) switch (line.kind) {
            case Line::Kind::Section: ImGui::SeparatorText(line.text.c_str()); break;
            case Line::Kind::Text: wrapped(line.text); break;
            case Line::Kind::Item: ImGui::BulletText("%s", line.text.c_str()); break;
            case Line::Kind::Quiet: quiet(line.text); break;
            }
            for (const auto& line : state_.report()) {
                ImGui::SeparatorText(line.title.c_str());
                wrapped(line.text);
            }
            ImGui::Spacing();
            const std::string closes = std::string(systems_.actions->key("report")) + " fecha";
            quiet(padHint(closes.c_str(), "{B} fecha"));
        }
        endPaper();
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
    StoryState state_;
    std::size_t written_ = 0; // Registros que já estão no caderno.
    int row_ = 0; // A linha com o foco na conversa ou na pergunta.
};
}  // namespace

std::unique_ptr<Domain> openStory(const SceneStage& stage) { return std::make_unique<StoryScreen>(stage); }

}  // namespace venn
