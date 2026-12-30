#pragma once

#include "theme.hpp"

#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <string_view>

namespace venn {

// Folha da interface do jogo em coordenadas de 1600 × 900, centrada na tela e sem distorção. As áreas de clique são itens
// invisíveis do ImGui: o mouse e o cursor do controle as usam como qualquer botão.
class FieldSheet {
public:
    enum class Face : std::uint8_t { Serif, Mono };
    enum class Align : std::uint8_t { Left, Center, Right };
    enum class Side : std::uint8_t { Left, Right, Up, Down };
    struct Press { bool clicked, hot; };

    static constexpr float wide = 1600, tall = 900;
    static constexpr ImU32 ivory = theme::ivoryInk, amber = theme::amberInk, graphite = theme::graphite, line = theme::hairline;
    static constexpr ImU32 muted = IM_COL32(186, 189, 173, 255), faint = IM_COL32(186, 189, 173, 120);

    // Da tela toda, atrás dos avisos. Aberta até o fim do escopo.
    explicit FieldSheet(const char* id) : window_(true) {
        const ImGuiViewport& screen = *ImGui::GetMainViewport();
        fit(screen.Pos, screen.Size);
        ImGui::SetNextWindowPos(screen.Pos);
        ImGui::SetNextWindowSize(screen.Size);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, std::max(6.f, 9 * scale_));
        ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1); // Cada peça escolhe a própria cor quando não vale.
        ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, 0);
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, line);
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, amber);
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, amber);
        ImGui::Begin(id, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                  ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNavInputs | ImGuiWindowFlags_NoScrollWithMouse |
                                  ImGuiWindowFlags_NoBringToFrontOnFocus);
    }
    // Só desenha, por cima do jogo.
    explicit FieldSheet(ImDrawList& list) : list_(&list) {
        const ImGuiViewport& screen = *ImGui::GetMainViewport();
        fit(screen.Pos, screen.Size);
    }
    ~FieldSheet() {
        if (!window_) return;
        ImGui::End();
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(4);
    }
    FieldSheet(const FieldSheet&) = delete;
    FieldSheet& operator=(const FieldSheet&) = delete;

    // As bordas da tela, que passam das da folha quando ela não é 16:9.
    float left() const { return left_; }
    float top() const { return top_; }
    float right() const { return wide - left_; }
    float bottom() const { return tall - top_; }

    void fill(float x, float y, float w, float h, ImU32 color) const { list().AddRectFilled(at(x, y), at(x + w, y + h), color); }
    void border(float x, float y, float w, float h, ImU32 color) const { list().AddRect(at(x, y), at(x + w, y + h), color); }
    void rule(float x, float y, float w, ImU32 color = line) const { bar(x, y, w, 1, color); }
    // Traço que nunca some, por menor que seja a tela.
    void bar(float x, float y, float w, float h, ImU32 color) const {
        const ImVec2 low = at(x, y);
        list().AddRectFilled(low, {low.x + std::max(1.f, std::round(w * scale_)), low.y + std::max(1.f, std::round(h * scale_))}, color);
    }
    // A cor cheia vai sumindo para o lado pedido.
    void fade(float x, float y, float w, float h, ImU32 color, Side to) const {
        constexpr int steps = 8;
        const float alpha = float(color >> IM_COL32_A_SHIFT);
        const auto shade = [&](int step) {
            const float t = float(step) / steps, kept = 1 - t * t * (3 - 2 * t);
            return (color & ~IM_COL32_A_MASK) | (ImU32(alpha * kept + .5f) << IM_COL32_A_SHIFT);
        };
        for (int i = 0; i < steps; ++i) {
            const ImU32 full = shade(i), gone = shade(i + 1);
            const float a = float(i) / steps, b = float(i + 1) / steps;
            switch (to) {
            case Side::Right: list().AddRectFilledMultiColor(at(x + w * a, y), at(x + w * b, y + h), full, gone, gone, full); break;
            case Side::Left: list().AddRectFilledMultiColor(at(x + w * (1 - b), y), at(x + w * (1 - a), y + h), gone, full, full, gone); break;
            case Side::Down: list().AddRectFilledMultiColor(at(x, y + h * a), at(x + w, y + h * b), full, full, gone, gone); break;
            case Side::Up: list().AddRectFilledMultiColor(at(x, y + h * (1 - b)), at(x + w, y + h * (1 - a)), gone, gone, full, full); break;
            }
        }
    }
    void image(std::uint64_t texture, float x, float y, float w, float h, float crop = 0) const {
        list().AddImage(static_cast<ImTextureID>(texture), at(x, y), at(x + w, y + h), {crop, crop}, {1 - crop, 1 - crop});
    }
    // Cantos de visor em volta de um quadro.
    void corners(float x, float y, float w, float h, float arm, ImU32 color) const {
        for (const float px : {x, x + w - 2}) for (const float py : {y, y + h - 2}) {
            bar(px == x ? x : x + w - arm, py, arm, 2, color);
            bar(px, py == y ? y : y + h - arm, 2, arm, color);
        }
    }

    ImVec2 measure(std::string_view text, float size, Face face = Face::Serif, float wrap = 0) const {
        const ImVec2 pixels = theme::measure(font(face,px(size)), px(size), text, wrap * scale_);
        return {pixels.x / scale_, pixels.y / scale_};
    }
    // Devolve a altura escrita.
    float text(float x, float y, std::string_view text, float size, ImU32 color = ivory, Face face = Face::Serif, float wrap = 0) const {
        theme::ink(list(), font(face,px(size)), px(size), at(x, y), color, text, wrap * scale_);
        // AddText não participa automaticamente da captura de texto do ImGui.
        if (!text.empty()) ImGui::LogText("%.*s\n", int(text.size()), text.data());
        return measure(text, size, face, wrap).y;
    }
    // Uma linha no meio da altura da caixa. O texto que não cabe encolhe.
    void label(float x, float y, float w, float h, std::string_view text, float size, ImU32 color = ivory, Face face = Face::Serif,
               Align align = Align::Left) const {
        ImVec2 taken = measure(text, size, face);
        if (taken.x > w && taken.x > 0) {
            size *= w / taken.x;
            taken = measure(text, size, face);
        }
        const float slack = align == Align::Left ? 0 : align == Align::Right ? w - taken.x : (w - taken.x) * .5f;
        this->text(x + std::max(0.f, slack), y + (h - taken.y) * .5f, text, size, color, face);
    }
    // Onde a folha está, com o traço que abre toda página.
    void place(float x, float y, std::string_view text, float w = 900) const {
        bar(x, y + 15, 46, 2, amber);
        label(x + 62, y, w - 62, 32, text, 17, amber, Face::Mono);
    }

    Press press(const char* id, float x, float y, float w, float h) const {
        ImGui::SetCursorScreenPos(at(x, y));
        const bool clicked = ImGui::InvisibleButton(id, {std::max(1.f, w * scale_), std::max(1.f, h * scale_)});
        return {clicked, ImGui::IsItemHovered()};
    }
    // Linha de lista.
    Press choice(const char* id, float x, float y, float w, float h, std::string_view text, bool selected, bool enabled = true) const {
        ImGui::BeginDisabled(!enabled);
        const Press hit = press(id, x, y, w, h);
        ImGui::EndDisabled();
        row(x, y, w, h, hit.hot || selected);
        label(x + 14, y, w - 26, h, text, 18, !enabled ? muted : hit.hot || selected ? amber : ivory, Face::Mono);
        return hit;
    }
    void row(float x, float y, float w, float h, bool lit) const {
        fill(x, y, w, h, lit ? IM_COL32(8, 15, 23, 204) : IM_COL32(8, 15, 23, 107));
        if (lit) bar(x, y + 6, 3, h - 12, amber);
        rule(x, y + h - 1, w);
    }
    bool command(const char* id, float x, float y, float w, float h, std::string_view text, bool enabled = true, bool on = false) const {
        ImGui::BeginDisabled(!enabled);
        const Press hit = press(id, x, y, w, h);
        ImGui::EndDisabled();
        fill(x, y, w, h, hit.hot ? IM_COL32(20, 32, 42, 235) : IM_COL32(8, 15, 23, 178));
        const ImU32 color = !enabled ? faint : hit.hot || on ? amber : ivory;
        bar(x, y + h - 1, w, 1, enabled && (hit.hot || on) ? amber : line);
        label(x + 6, y, w - 12, h, text, 18, color, Face::Serif, Align::Center);
        return hit.clicked;
    }
    // Tecla ou botão numa caixa, com o que ela faz. Devolve a largura.
    float key(float x, float y, std::string_view name, std::string_view does, bool hot = false) const {
        const float box = std::max(34.f, measure(name, 16, Face::Mono).x + 16);
        border(x, y + 5, box, 30, hot ? amber : line);
        label(x, y + 5, box, 30, name, 16, amber, Face::Mono, Align::Center);
        const float width = measure(does, 17, Face::Mono).x;
        label(x + box + 12, y, width + 1, 40, does, 17, hot ? amber : ivory, Face::Mono);
        return box + 12 + width;
    }
    // A mesma, para clicar.
    bool keyButton(const char* id, float x, float y, std::string_view name, std::string_view does) const {
        const float width = std::max(34.f, measure(name, 16, Face::Mono).x + 16) + 12 + measure(does, 17, Face::Mono).x;
        const Press hit = press(id, x, y, width, 40);
        key(x, y, name, does, hit.hot);
        return hit.clicked;
    }
    // Seções numa faixa. Devolve a escolhida agora, ou -1.
    template<class Names> int tabs(float x, float y, float w, float h, const Names& names, std::string_view active) const {
        const int count = int(names.size());
        float used = 0, size = 18;
        for (const auto& name : names) used += measure(name, size, Face::Mono).x;
        const float least = 28.f * float(std::max(0, count - 1));
        if (used + least > w && used > 0) {
            const float shrink = std::max(.1f, (w - least) / used);
            size *= shrink;
            used *= shrink;
        }
        const float gap = count > 1 ? std::clamp((w - used) / float(count - 1), 24.f, 72.f) : 0;
        int picked = -1;
        for (int i = 0; i < count; ++i) {
            const std::string_view name = names[std::size_t(i)];
            const float width = measure(name, size, Face::Mono).x;
            ImGui::PushID(i);
            const Press hit = press("##secao", x - 11, y, width + 22, h);
            ImGui::PopID();
            if (hit.clicked) picked = i;
            const bool on = name == active;
            label(x, y, width + 1, h, name, size, on || hit.hot ? amber : ivory, Face::Mono);
            if (on) bar(x - 11, y + h - 2, width + 22, 2, amber);
            x += width + gap;
        }
        return picked;
    }
    // Linha do tempo de `count` quadros. Devolve o quadro escolhido agora, ou -1.
    int timeline(const char* id, float x, float y, float w, float h, int frame, int count) const {
        const Press hit = press(id, x - 8, y, w + 16, h);
        const bool dragging = ImGui::IsItemActive();
        const float middle = y + h * .5f;
        bar(x, middle - 1, w, 2, line);
        int picked = -1;
        if (dragging && count > 1) {
            const float along = std::clamp((ImGui::GetIO().MousePos.x - at(x, y).x) / (w * scale_), 0.f, 1.f);
            const int wanted = int(std::lround(along * float(count - 1)));
            if (wanted != frame) picked = frame = wanted;
        }
        bar(x + (w - 6) * float(frame) / float(std::max(1, count - 1)), middle - 9, 6, 18, hit.hot || dragging ? ivory : amber);
        return picked;
    }

    // Região que rola. Até `closeArea`, as coordenadas partem do canto do conteúdo, que tem `content` de altura.
    void openArea(const char* id, float x, float y, float w, float h, float content) {
        ImGui::SetCursorScreenPos(at(x, y));
        ImGui::BeginChild(id, {w * scale_, h * scale_}, ImGuiChildFlags_None, ImGuiWindowFlags_NoNavInputs | ImGuiWindowFlags_NoBackground);
        outer_ = origin_;
        origin_ = ImGui::GetCursorScreenPos();
        content_ = content;
    }
    // Rola só o bastante para a linha aparecer inteira.
    void reveal(float y, float h) const {
        const float from = ImGui::GetScrollY(), view = ImGui::GetWindowHeight();
        if (y * scale_ < from) ImGui::SetScrollY(y * scale_);
        else if ((y + h) * scale_ > from + view) ImGui::SetScrollY((y + h) * scale_ - view);
    }
    void closeArea() {
        ImGui::SetCursorScreenPos(origin_);
        ImGui::Dummy({1, std::max(1.f, std::floor(content_ * scale_))});
        ImGui::EndChild();
        origin_ = outer_;
    }

private:
    ImVec2 at(float x, float y) const { return {std::floor(origin_.x + x * scale_), std::floor(origin_.y + y * scale_)}; }
    ImDrawList& list() const { return window_ ? *ImGui::GetWindowDrawList() : *list_; } // Uma região que rola tem a sua.
    float px(float size) const { return std::max(11.f, size * scale_); }
    static ImFont* font(Face face, float pixels) {
        ImFont* chosen = face == Face::Mono ? theme::mono :
                         pixels >= 32.f && theme::display ? theme::display : theme::serif;
        return chosen ? chosen : ImGui::GetFont();
    }
    void fit(ImVec2 low, ImVec2 size) {
        scale_ = std::max(.01f, std::min(size.x / wide, size.y / tall));
        origin_ = {low.x + (size.x - wide * scale_) * .5f, low.y + (size.y - tall * scale_) * .5f};
        left_ = (low.x - origin_.x) / scale_;
        top_ = (low.y - origin_.y) / scale_;
    }

    bool window_ = false;
    ImDrawList* list_ = nullptr;
    ImVec2 origin_{}, outer_{};
    float scale_ = 1, left_ = 0, top_ = 0, content_ = 0;
};

} // namespace venn
