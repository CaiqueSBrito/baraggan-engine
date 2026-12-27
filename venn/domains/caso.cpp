#include "all.hpp"
#include "caso_partida.hpp"

#include "../audio.hpp"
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

class StoryScreen final : public Domain {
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
        notebook_.save(out["caderno"], systems_.session->file().parent_path().string());
    }
    void check(const Json& in) const override {
        state_.check(in);
        if (!in.contains("caderno") || !in["caderno"].is_object())
            throw std::invalid_argument("a parte \"caso\" do arquivo está errada");
        Notebook trial; // Um campo de outro tipo para aqui, com a partida de agora intacta.
        trial.load(in["caderno"], systems_.session->file().parent_path().string());
    }
    void load(const Json& in) override {
        open_ = Panel::None;
        state_.load(in);
        notebook_.reset();
        written_ = 0;
        if (!in.is_null()) {
            notebook_.load(in["caderno"], systems_.session->file().parent_path().string());
            written_ = state_.notes().size(); // Já estão no caderno que voltou.
        }
    }

    bool panel(std::string_view name, bool open) override {
        const Panel wanted = named(name);
        if (wanted == Panel::None) return false;
        if (open) show(wanted);
        else if (open_ == wanted) show(Panel::None);
        return true;
    }
    bool shows(std::string_view name) const override {
        if (name == "conversa") return !state_.talking().empty();
        const Panel wanted = named(name);
        return wanted != Panel::None && open_ == wanted;
    }
    Cover cover() const override {
        if (state_.question() || !state_.talking().empty() || open_ != Panel::None) return Cover::Panel;
        return state_.lesson() || !state_.objective().empty() || state_.times() != 1 ? Cover::Mark : Cover::None;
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
            if (leave) state_.hangUp();
            else if (!state_.answering()) {
                const auto topics = state_.topics();
                pick(scancode, int(topics.size()), [&](int row) { choose(topics[std::size_t(row)]); });
            }
            return true;
        }
        if (open_ == Panel::None) return false;
        if (open_ == Panel::Notebook && notebook_.editing()) return true;
        // A tecla que abriu também fecha.
        if (leave || pressed(scancode, open_ == Panel::Notebook ? "notebook" : open_ == Panel::Guide ? "guide" : "report"))
            show(Panel::None);
        else if (open_ == Panel::Notebook) {
            if (scancode != SDL_SCANCODE_N) notebook_.key(scancode);
        } else if (open_ == Panel::Guide && (scancode == SDL_SCANCODE_LEFT || scancode == SDL_SCANCODE_RIGHT))
            turnDifficulty(scancode == SDL_SCANCODE_LEFT ? -1 : 1);
        return true;
    }

    void draw(const View&) override {
        if (state_.question()) drawQuestion();
        else if (!state_.talking().empty()) drawTalk();
        else if (open_ == Panel::Notebook) drawNotebook();
        else if (open_ == Panel::Guide) drawGuide();
        else if (open_ == Panel::Report) drawReport();
        else drawMarks();
        if (cover() != Cover::Mark || state_.times() == 1) return;
        drawClock();
    }

private:
    enum class Panel : std::uint8_t { None, Notebook, Guide, Report };

    static Panel named(std::string_view name) {
        return name == "caderno" ? Panel::Notebook : name == "guia" ? Panel::Guide : name == "relatorio" ? Panel::Report : Panel::None;
    }
    void show(Panel next) {
        if (open_ == next) return;
        open_ = next;
        if (next == Panel::Notebook) notebook_.open();
        else notebook_.close();
        audio_.ui("ui_move", .3f);
    }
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
        audio_.ui("ui_move", .3f);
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

    void drawNotebook() {
        Notebook::Sources sources;
        sources.contract = "CADERNO DE CAMPO";
        sources.title = systems_.story->result().empty() ? "Em andamento" : resultName();
        sources.heading = "REGISTROS";
        sources.brief = state_.objective().empty() ? "Sem objetivo marcado." : "Objetivo: " + state_.objective();
        sources.clock = clockText(daySecond());
        sources.floors = floors();
        notebook_.draw(sources, renderer_, audio_);
        if (!notebook_.visible()) open_ = Panel::None; // Fechado pelo botão da janela.
        if (auto notice = notebook_.takeNotice(); notice && systems_.screen) systems_.screen->notice(*notice, 3);
    }

    // Os registros e as fotos novas entram no caderno no mesmo quadro: a partida salva leva os dois.
    void write() {
        for (Photo& photo : state_.takePhotos()) {
            notebook_.addPhoto(std::move(photo));
            notebook_.takeNotice(); // Quem avisa é o blueprint.
        }
        for (; written_ < state_.notes().size(); ++written_) {
            const auto& one = state_.notes()[written_];
            if (one.kind == "nota") notebook_.note(one.text);
            else notebook_.record(one.kind == "prova" ? Notebook::Kind::Evidence : one.kind == "relato" ? Notebook::Kind::Testimony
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
        if (beginSheet("##guia", {.03f, .06f}, {0, 0}, 640)) {
            ImGui::TextColored(theme::amber, "Guia");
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
                quiet(state_.difficulty() > 1 ? "As lições não aparecem nesta dificuldade." : "As lições aparecem na tela.");
                ImGui::Spacing();
            }
            const char* pad = padGuide();
            wrapped(pad ? pad : systems_.actions->guide());
            ImGui::Spacing();
            quiet(padHint("Esc fecha", "{B} fecha"));
        }
        endSheet();
    }

    std::string resultName() const {
        const auto result = state_.result();
        return result == "sucesso" ? "Concluído com sucesso" : result == "parcial" ? "Concluído em parte" : "Fracasso";
    }

    void drawReport() {
        if (beginSheet("##relatorio", {.03f, .06f}, {0, 0}, 560)) {
            ImGui::TextColored(theme::amber, "Relatório");
            ImGui::Spacing();
            wrapped(state_.result().empty() ? "Em andamento." : resultName() + ".");
            if (!state_.reason().empty()) quiet(state_.reason());
            if (const double paid = state_.received(); paid > 0) {
                ImGui::SeparatorText("Recebido");
                ImGui::Text("%.0f", paid);
            }
            for (const auto& line : state_.report()) {
                ImGui::SeparatorText(line.title.c_str());
                wrapped(line.text);
            }
            ImGui::Spacing();
            quiet(padHint("Esc fecha", "{B} fecha"));
        }
        endSheet();
    }

    void drawCard(const char* id, const char* heading, const std::string& text, std::string_view action, float& y) {
        const auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos({viewport->WorkPos.x + 24, y});
        ImGui::SetNextWindowBgAlpha(.86f);
        ImGui::Begin(id, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                                  ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
        ImGui::TextColored(theme::textMuted, "%s", heading);
        ImGui::PushTextWrapPos(std::min(380.f, viewport->WorkSize.x * .4f));
        ImGui::TextUnformatted(text.c_str());
        if (const auto label = systems_.actions->label(action); !label.empty())
            ImGui::TextColored(theme::amber, "%s", padKeys(std::string(label).c_str()));
        ImGui::PopTextWrapPos();
        y += ImGui::GetWindowSize().y + 10;
        ImGui::End();
    }

    void drawMarks() {
        float y = ImGui::GetMainViewport()->WorkPos.y + 24;
        if (!state_.objective().empty()) drawCard("##objetivo", "OBJETIVO", state_.objective(), state_.objectiveAction(), y);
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
    Notebook notebook_;
    std::size_t written_ = 0; // Registros que já estão no caderno.
    Panel open_ = Panel::None;
    int row_ = 0; // A linha com o foco na conversa ou na pergunta.
};
}  // namespace

std::unique_ptr<Domain> openStory(const SceneStage& stage) { return std::make_unique<StoryScreen>(stage); }

}  // namespace venn
