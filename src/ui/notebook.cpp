// Caderno de papel: registros, notas, quadro de cartões, planta, álbum e gravações.
#include "notebook.hpp"
#include "theme.hpp"
#include "../platform/gamepad.hpp"

#include "../audio/audio.hpp"
#include "../render/renderer.hpp"

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_surface.h>
#include <glm/common.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace venn {
namespace {

constexpr const char* tabNames[] = {"Caso", "Vestígios", "Depoimentos", "Quadro", "Mapa", "Álbum", "Amostras", "Áudio"};
constexpr const char* tabHints[] = {
    "Anote sua hipótese e crie notas.",
    "Escolha um vestígio para ler.",
    "Escolha um depoimento para ler.",
    "Selecione dois cartões para ligar ou separar.",
    "Botão direito sobre a marca para remover.",
    "Selecione uma fotografia ou folheie o álbum.",
    "Escolha uma amostra para ler.",
    "Selecione uma fita para ouvir.",
};
constexpr int tabCount = static_cast<int>(std::size(tabNames)), mapTab = 4;
static_assert(std::size(tabHints) == std::size(tabNames), "Cada aba precisa de uma dica.");

// Textura de foto compartilha o slot 3; os slots 0-2 são da câmera.
constexpr std::uint32_t albumSlot = 3;
constexpr std::uint32_t maximumSide = 2048;
constexpr std::size_t hypothesisLimit = 4000, noteLimit = 180, annotationLimit = 55;

// Desenho em uma tela de 1600 x 900; só a faixa central, com o livro, precisa caber na largura.
constexpr float canvasWidth = 1600.f, canvasHeight = 900.f;
constexpr float bookLeft = 200.f, bookTop = 100.f, bookRight = 1400.f, bookBottom = 800.f, bookFold = 800.f;
constexpr float lineStep = 36.f;
constexpr float leftPage = 254.f, rightPage = 854.f, column = 490.f, paneWidth = 500.f;
constexpr float indexTop = 304.f, indexHeight = 376.f;
constexpr float photoX = 1100.f, photoY = 304.f, photoWidth = 436.f, photoHeight = 254.f;

// Alturas de letra na mesma tela. Abaixo de `smallestType` pixels não se lê.
constexpr float tagType = 21.f, bodyType = 24.f, readingType = 28.f, cardType = 23.f, headingType = 50.f;
constexpr float smallestType = 13.f;

// Quadro: medidas da folha, sem a escala de exibição.
constexpr float cardScale = 1.31f;
constexpr float cardWidth = 183.f, cardHeight = 99.f;
constexpr float boardWidth = 814.f, boardMargin = 12.f, boardPane = 460.f;
constexpr float boardColumnStep = 199.f, boardRowStep = 115.f;

// Planta: os andares ficam lado a lado, cada um num retângulo de meia largura por meia altura.
constexpr float planHalfWidth = 224.f, planHalfHeight = 160.f, planFrame = 8.f;
constexpr float planTop = 240.f, planPane = 424.f, planCentreY = 174.f, planFirstX = 268.f, planSpacing = 556.f;
constexpr float pinRadius = 19.f, pinLabelWidth = 360.f;

// Cores de papel: sépia, carvão e douradas.
constexpr ImU32 clear = IM_COL32(0, 0, 0, 0);
constexpr ImU32 paper = IM_COL32(231, 223, 201, 255);
constexpr ImU32 photoPaper = IM_COL32(255, 250, 229, 255);
constexpr ImU32 cardPaper = IM_COL32(240, 226, 192, 255);
constexpr ImU32 cover = IM_COL32(49, 38, 29, 255);
constexpr ImU32 pageEdge = IM_COL32(168, 153, 126, 255);
constexpr ImU32 sepia = IM_COL32(116, 66, 43, 255);
constexpr ImU32 rule = IM_COL32(116, 66, 43, 76);
constexpr ImU32 ruledLine = IM_COL32(116, 66, 43, 20);
constexpr ImU32 highlight = IM_COL32(166, 108, 52, 31);
constexpr ImU32 tapeColor = IM_COL32(213, 188, 128, 160);
constexpr ImU32 charcoal = theme::graphite;
constexpr ImU32 mutedInk = IM_COL32(82, 70, 56, 255);
constexpr ImU32 pageShadow = IM_COL32(41, 23, 10, 33);
constexpr ImU32 foldShadow = IM_COL32(0, 0, 0, 60);

ImFont* serif() { return theme::serif ? theme::serif : ImGui::GetFont(); }
ImFont* mono() { return theme::mono ? theme::mono : ImGui::GetFont(); }

// Leva a tela de desenho à janela: escala única, centrada, sem distorção nem corte.
struct Page {
    ImVec2 origin{};
    float k = 1.f;

    explicit Page(const ImGuiViewport& screen) {
        k = std::max(.2f, std::min(screen.WorkSize.x / canvasWidth, screen.WorkSize.y / canvasHeight));
        origin = ImVec2(screen.WorkPos.x + (screen.WorkSize.x - canvasWidth * k) * .5f,
                        screen.WorkPos.y + (screen.WorkSize.y - canvasHeight * k) * .5f);
    }
    ImVec2 at(float x, float y) const { return ImVec2(std::floor(origin.x + x * k), std::floor(origin.y + y * k)); }
    ImVec2 size(float width, float height) const {
        return ImVec2(std::max(1.f, std::round(width * k)), std::max(1.f, std::round(height * k)));
    }
    float type(float height) const { return std::max(smallestType, std::round(height * k)); }
};

struct PaperColor {
    ImGuiCol color;
    ImU32 value;
};

constexpr PaperColor paperColors[] = {
    {ImGuiCol_ChildBg, clear},
    {ImGuiCol_FrameBg, clear},
    {ImGuiCol_Text, charcoal}, // Também é a cor do cursor de texto.
    {ImGuiCol_TextDisabled, mutedInk},
    {ImGuiCol_TextSelectedBg, IM_COL32(166, 108, 52, 90)},
    {ImGuiCol_ScrollbarBg, clear},
    {ImGuiCol_ScrollbarGrab, rule},
    {ImGuiCol_ScrollbarGrabHovered, IM_COL32(116, 66, 43, 140)},
    {ImGuiCol_ScrollbarGrabActive, sepia},
};

// Aplica a paleta de papel e tira margens, bordas e cantos do ImGui: quem mede é a página.
class PaperStyle {
public:
    explicit PaperStyle(const Page& page) {
        for (const auto& entry : paperColors) ImGui::PushStyleColor(entry.color, entry.value);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2());
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2());
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.f);
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, 0.f);
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, std::max(8.f, 10.f * page.k));
    }
    ~PaperStyle() {
        ImGui::PopStyleVar(10);
        ImGui::PopStyleColor(static_cast<int>(std::size(paperColors)));
    }
    PaperStyle(const PaperStyle&) = delete;
    PaperStyle& operator=(const PaperStyle&) = delete;
};

// Fonte e altura dos itens do ImGui na janela atual.
class Face {
public:
    Face(ImFont* font, float height) {
        ImGui::PushFont(font);
        ImGui::SetWindowFontScale(height / ImGui::GetFontSize());
    }
    ~Face() {
        ImGui::SetWindowFontScale(1.f);
        ImGui::PopFont();
    }
    Face(const Face&) = delete;
    Face& operator=(const Face&) = delete;
};

// Gira em torno de `centre` tudo o que foi desenhado durante a sua vida.
class Tilt {
public:
    Tilt(ImDrawList& list, ImVec2 centre, float degrees)
        : list_(list), first_(list.VtxBuffer.Size), centre_(centre),
          cos_(std::cos(degrees * std::numbers::pi_v<float> / 180.f)),
          sin_(std::sin(degrees * std::numbers::pi_v<float> / 180.f)) {}
    ~Tilt() {
        for (int i = first_; i < list_.VtxBuffer.Size; ++i) {
            ImVec2& point = list_.VtxBuffer[i].pos;
            const float x = point.x - centre_.x, y = point.y - centre_.y;
            point = ImVec2(centre_.x + x * cos_ - y * sin_, centre_.y + x * sin_ + y * cos_);
        }
    }
    Tilt(const Tilt&) = delete;
    Tilt& operator=(const Tilt&) = delete;

private:
    ImDrawList& list_;
    int first_;
    ImVec2 centre_;
    float cos_, sin_;
};

// Texto antes do separador; sem separador, o texto inteiro.
std::string_view titleOf(std::string_view text, std::string_view separator) {
    const auto at = text.find(separator);
    if (at == std::string_view::npos || at == 0) return text;
    text = text.substr(0, at);
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    return text;
}

std::string_view trimmed(std::string_view text) {
    std::size_t first = 0, last = text.size();
    while (first < last && std::isspace(static_cast<unsigned char>(text[first]))) ++first;
    while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1]))) --last;
    return text.substr(first, last - first);
}

std::string_view separatorOf(Notebook::Kind kind) {
    return kind == Notebook::Kind::Testimony ? "\n" : "\xC2\xB7";
}

bool validKind(int value) {
    return value >= 0 && value <= static_cast<int>(Notebook::Kind::Sample);
}

bool contains(const std::vector<std::string>& values, const std::string& text) {
    return std::find(values.begin(), values.end(), text) != values.end();
}

// Array JSON pelo nome; ausente ou de outro tipo vira uma lista vazia.
const nlohmann::json& arrayOf(const nlohmann::json& json, const char* key) {
    static const nlohmann::json none = nlohmann::json::array();
    const auto found = json.find(key);
    return found != json.end() && found->is_array() ? *found : none;
}

std::vector<std::string> stringsOf(const nlohmann::json& json, const char* key) {
    std::vector<std::string> values;
    for (const auto& item : arrayOf(json, key)) {
        if (item.is_string()) values.push_back(item.get<std::string>());
    }
    return values;
}

ImVec2 offset(ImVec2 point, float dx, float dy) {
    return ImVec2(point.x + dx, point.y + dy);
}

ImU32 faded(ImU32 color, float strength) {
    const auto alpha = static_cast<ImU32>(static_cast<float>(color >> IM_COL32_A_SHIFT) * strength);
    return (color & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
}

void hairline(ImDrawList& list, ImVec2 at, float width, ImU32 color, float thickness = 1.f) {
    list.AddRectFilled(at, offset(at, width, thickness), color);
}

enum class Edge { Left, Right, Top, Bottom };

// Sombra que nasce em `edge` e some suavemente até o lado oposto.
void shade(ImDrawList& list, ImVec2 min, ImVec2 max, ImU32 color, Edge edge) {
    constexpr int steps = 6;
    const auto at = [](int step) { return static_cast<float>(step) / static_cast<float>(steps); };
    const auto strength = [](float t) { return 1.f - t * t * (3.f - 2.f * t); };
    const float width = max.x - min.x, height = max.y - min.y;
    for (int i = 0; i < steps; ++i) {
        const float near = at(i), far = at(i + 1);
        const ImU32 a = faded(color, strength(near)), b = faded(color, strength(far));
        switch (edge) {
        case Edge::Left:
            list.AddRectFilledMultiColor({min.x + width * near, min.y}, {min.x + width * far, max.y}, a, b, b, a);
            break;
        case Edge::Right:
            list.AddRectFilledMultiColor({max.x - width * far, min.y}, {max.x - width * near, max.y}, b, a, a, b);
            break;
        case Edge::Top:
            list.AddRectFilledMultiColor({min.x, min.y + height * near}, {max.x, min.y + height * far}, a, a, b, b);
            break;
        case Edge::Bottom:
            list.AddRectFilledMultiColor({min.x, max.y - height * far}, {max.x, max.y - height * near}, b, b, a, a);
            break;
        }
    }
}

// Uma linha centrada na altura da caixa. Encolhe até 70% para caber; o que ainda sobra termina em reticências.
void line(ImDrawList& list, ImFont* font, float height, ImVec2 min, ImVec2 box, ImU32 color, std::string_view text,
          float align = 0.f) {
    if (text.empty()) return;
    constexpr std::string_view dots = "...";
    float width = theme::measure(font, height, text).x;
    if (width > box.x) {
        height *= std::max(.7f, box.x / width);
        width = theme::measure(font, height, text).x;
    }
    const bool cut = width > box.x + 1.f;
    if (cut) {
        const char* rest = nullptr;
        const float room = std::max(1.f, box.x - theme::measure(font, height, dots).x);
        width = font->CalcTextSizeA(height, room, 0.f, text.data(), text.data() + text.size(), &rest).x;
        text = text.substr(0, static_cast<std::size_t>(rest - text.data()));
        align = 0.f;
    }
    const ImVec2 at(std::floor(min.x + (box.x - width) * align), std::floor(min.y + (box.y - height) * .5f));
    theme::ink(list, font, height, at, color, text);
    if (cut) theme::ink(list, font, height, offset(at, width, 0.f), color, dots);
}

// Parágrafo centrado na altura da caixa; mostra só linhas inteiras.
void block(ImDrawList& list, ImFont* font, float height, ImVec2 min, ImVec2 box, ImU32 color, std::string_view text) {
    if (text.empty()) return;
    const float room = std::max(1.f, std::floor(box.y / height)) * height;
    const float tall = std::min(room, theme::measure(font, height, text, box.x).y);
    const ImVec2 at(min.x, std::floor(min.y + std::max(0.f, (box.y - tall) * .5f)));
    const ImVec4 clip(at.x, at.y, min.x + box.x, at.y + tall);
    list.AddText(font, height, at, color, text.data(), text.data() + text.size(), box.x, &clip);
}

// Parágrafo centrado nos dois sentidos; mostra só linhas inteiras.
void centredBlock(ImDrawList& list, ImFont* font, float height, ImVec2 min, ImVec2 box, ImU32 color, std::string_view text) {
    const float tall = theme::measure(font, height, text, box.x).y;
    const float bottom = min.y + box.y + .5f;
    float y = min.y + std::max(0.f, (box.y - tall) * .5f);
    const char* at = text.data();
    const char* const end = at + text.size();
    while (at < end && y + height <= bottom) {
        const char* const stop = std::find(at, end, '\n');
        const char* const cut = font->CalcWordWrapPositionA(height / font->FontSize, at, stop, box.x);
        const std::string_view row(at, static_cast<std::size_t>(cut - at));
        theme::ink(list, font, height, {min.x + (box.x - theme::measure(font, height, row).x) * .5f, y}, color, row);
        at = cut;
        while (at < end && (*at == ' ' || *at == '\t')) ++at;
        if (at < end && *at == '\n') ++at;
        y += height;
    }
}

void tag(const Page& page, float x, float y, float width, float height, std::string_view text) {
    line(*ImGui::GetWindowDrawList(), mono(), page.type(tagType), page.at(x, y), page.size(width, height), sepia, text);
}

void heading(const Page& page, float y, float width, std::string_view title) {
    line(*ImGui::GetWindowDrawList(), serif(), page.type(headingType), page.at(leftPage, y), page.size(width, 74.f), charcoal,
         title);
}

void bookHeading(const Page& page, std::string_view label, std::string_view title) {
    tag(page, leftPage, 142.f, column, 36.f, label);
    heading(page, 182.f, column, title);
    hairline(*ImGui::GetWindowDrawList(), page.at(leftPage, 270.f), column * page.k, rule);
}

void statement(const Page& page, float x, float y, std::string_view text) {
    block(*ImGui::GetWindowDrawList(), serif(), page.type(bodyType), page.at(x, y), page.size(column, 72.f), charcoal, text);
}

// Item escrito à mão, com fio na base. O ativo ganha a marca de sépia à esquerda.
bool paperButton(const Page& page, const char* id, ImVec2 min, ImVec2 size, std::string_view label, bool active = false) {
    ImGui::SetCursorScreenPos(min);
    const bool pressed = ImGui::InvisibleButton(id, size);
    const bool hot = ImGui::IsItemHovered();
    ImDrawList& list = *ImGui::GetWindowDrawList();
    const ImVec2 max = offset(min, size.x, size.y);
    if (hot || active) list.AddRectFilled(min, max, highlight);
    if (ImGui::IsItemActive()) list.AddRectFilled(min, max, highlight);
    if (active) {
        list.AddRectFilled(offset(min, 0.f, 6.f * page.k), ImVec2(min.x + std::max(2.f, 3.f * page.k), max.y - 6.f * page.k), sepia);
    }
    hairline(list, ImVec2(min.x, max.y - 1.f), size.x, hot ? sepia : rule);
    block(list, mono(), page.type(tagType), offset(min, 9.f * page.k, 0.f), ImVec2(std::max(1.f, size.x - 14.f * page.k), size.y),
          sepia, label);
    return pressed;
}

bool paperButton(const Page& page, const char* label, float x, float y, float width, float height, bool active = false) {
    return paperButton(page, label, page.at(x, y), page.size(width, height), label, active);
}

// Área rolável da página. Fecha com ImGui::EndChild.
void beginPane(const Page& page, const char* id, float x, float y, float width, float height, bool fresh,
               ImGuiWindowFlags flags = ImGuiWindowFlags_None) {
    if (fresh) ImGui::SetNextWindowScroll(ImVec2());
    ImGui::SetCursorScreenPos(page.at(x, y));
    ImGui::BeginChild(id, page.size(width, height), ImGuiChildFlags_None, flags);
}

void wrappedText(const Page& page, std::string_view text) {
    ImGui::PushTextWrapPos(std::max(1.f, ImGui::GetContentRegionAvail().x - 6.f * page.k));
    ImGui::TextUnformatted(text.data(), text.data() + text.size());
    ImGui::PopTextWrapPos();
}

void paragraph(const Page& page, const char* id, float x, float y, float height, float type, std::string_view text, bool fresh) {
    beginPane(page, id, x, y, paneWidth, height, fresh);
    {
        const Face face(serif(), page.type(type));
        wrappedText(page, text);
    }
    ImGui::EndChild();
}

// Textos com o mais recente primeiro, separados por fios.
void paperLines(const Page& page, const char* id, float x, float y, float height, const std::vector<std::string>& lines,
                bool fresh) {
    beginPane(page, id, x, y, paneWidth, height, fresh);
    {
        const Face face(serif(), page.type(bodyType));
        if (lines.empty()) ImGui::TextUnformatted("Sem registros.");
        for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
            wrappedText(page, *it);
            hairline(*ImGui::GetWindowDrawList(), offset(ImGui::GetCursorScreenPos(), 0.f, 8.f * page.k),
                     ImGui::GetContentRegionAvail().x - 6.f * page.k, rule);
            ImGui::Dummy(ImVec2(1.f, 18.f * page.k));
        }
    }
    ImGui::EndChild();
}

// Índice da página esquerda. `label` escreve em `buffer`, se precisar, e devolve o texto da linha.
// Devolve a linha clicada ou -1; `reveal` rola até uma linha.
template <class Label>
int indexList(const Page& page, const char* id, int count, int selected, float height, bool fresh, int reveal, Label&& label) {
    int clicked = -1;
    beginPane(page, id, leftPage, indexTop, paneWidth, indexHeight, fresh);
    const ImVec2 row(std::max(1.f, ImGui::GetContentRegionAvail().x - 12.f * page.k), page.size(1.f, height).y);
    if (reveal >= 0) {
        const float top = static_cast<float>(reveal) * row.y;
        ImGui::SetScrollY(std::clamp(ImGui::GetScrollY(), top + row.y - ImGui::GetWindowHeight(), top));
    }
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    std::array<char, 256> buffer;
    ImGuiListClipper clipper;
    clipper.Begin(count, row.y);
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            ImGui::PushID(i);
            if (paperButton(page, "##linha", offset(origin, 0.f, static_cast<float>(i) * row.y), row, label(i, buffer), i == selected)) {
                clicked = i;
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    return clicked;
}

// Buffer do ImGui com folga até o limite; `edit` recebe o texto e o tamanho.
template <class Edit>
void editText(std::string& value, std::size_t limit, Edit&& edit) {
    value.resize(std::max(value.size(), limit) + 1);
    edit(value.data(), value.size());
    value.resize(std::strlen(value.c_str()));
}

void fieldLine(const Page& page, float x, float y, float width, float height, bool hot) {
    const float thickness = hot ? 2.f : 1.f;
    hairline(*ImGui::GetWindowDrawList(), offset(page.at(x, y + height), 0.f, -thickness), width * page.k, sepia, thickness);
}

// Campo de uma linha, escrito sobre a pauta.
void bookField(const Page& page, const char* id, std::string& value, std::size_t limit, float x, float y, float width,
               float height, const char* hint) {
    const float type = page.type(bodyType);
    ImGui::SetCursorScreenPos(page.at(x, y));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.f, std::max(0.f, (height * page.k - type) * .5f)));
    {
        const Face face(serif(), type);
        ImGui::SetNextItemWidth(width * page.k);
        editText(value, limit, [&](char* data, std::size_t size) { ImGui::InputTextWithHint(id, hint, data, size); });
    }
    ImGui::PopStyleVar();
    fieldLine(page, x, y, width, height, ImGui::IsItemHovered() || ImGui::IsItemActive());
}

// Campo de várias linhas. O InputTextMultiline não quebra linhas: fora da escrita o texto aparece como parágrafo, e um
// clique nele abre a edição com o cursor no fim.
void bookArea(const Page& page, const char* id, std::string& value, std::size_t limit, float x, float y, float width,
              float height, const char* hint) {
    enum Stage : int { Reading, Asked, Waiting, Writing };
    const ImGuiID key = ImGui::GetID(id);
    int stage = ImGui::GetStateStorage()->GetInt(key, Reading);
    bool hot = true;
    if (stage == Reading) {
        beginPane(page, "##leitura", x, y, width, height, false);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float type = page.type(bodyType), wrap = std::max(1.f, ImGui::GetContentRegionAvail().x - 6.f * page.k);
        const std::string_view shown = value.empty() ? std::string_view(hint) : std::string_view(value);
        const float tall = std::max(ImGui::GetWindowHeight(), theme::measure(serif(), type, shown, wrap).y);
        if (ImGui::InvisibleButton("##escrever", ImVec2(wrap, tall))) stage = Asked;
        hot = ImGui::IsItemHovered();
        if (hot) ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
        theme::ink(*ImGui::GetWindowDrawList(), serif(), type, at, value.empty() ? mutedInk : charcoal, shown, wrap);
        ImGui::EndChild();
    } else {
        ImGui::SetCursorScreenPos(page.at(x, y));
        if (stage == Asked) {
            ImGui::SetKeyboardFocusHere();
            stage = Waiting;
        }
        const auto begin = [](ImGuiInputTextCallbackData* data) {
            int& now = *static_cast<int*>(data->UserData);
            if (now == Waiting) {
                data->CursorPos = data->SelectionStart = data->SelectionEnd = data->BufTextLen;
                now = Writing;
            }
            return 0;
        };
        const Face face(serif(), page.type(bodyType));
        editText(value, limit, [&](char* data, std::size_t size) {
            ImGui::InputTextMultiline(id, data, size, page.size(width, height), ImGuiInputTextFlags_CallbackAlways, begin, &stage);
        });
        if (stage == Writing && !ImGui::IsItemActive()) stage = Reading;
    }
    ImGui::GetStateStorage()->SetInt(key, stage);
    fieldLine(page, x, y, width, height, hot);
}

ImVec2 planPoint(ImVec2 centre, glm::vec2 point, float scale) {
    return offset(centre, point.x * scale, point.y * scale);
}

// Pixels por unidade da planta. A escala pedida só diminui quando o andar passaria da moldura.
float planScale(const Page& page, const Notebook::PlanFloor& floor) {
    glm::vec2 reach(0.f);
    for (const auto& one : floor.lines) reach = glm::max(reach, glm::max(glm::abs(one.a), glm::abs(one.b)));
    float scale = floor.scale;
    if (reach.x > 0.f) scale = std::min(scale, (planHalfWidth - 2.f) / reach.x);
    if (reach.y > 0.f) scale = std::min(scale, (planHalfHeight - 2.f) / reach.y);
    return scale * page.k;
}

void drawFloor(ImDrawList& list, const Page& page, ImVec2 centre, const Notebook::PlanFloor& floor, float scale) {
    const float wall = std::max(2.f, 4.f * page.k);
    for (const auto& one : floor.lines) {
        list.AddLine(planPoint(centre, one.a, scale), planPoint(centre, one.b, scale), one.detail ? sepia : charcoal,
                     one.detail ? 1.f : wall);
    }
}

void drawBackdrop(ImDrawList& list, const Page& page, const ImGuiViewport& screen) {
    const ImVec2 min = screen.Pos, max = offset(min, screen.Size.x, screen.Size.y);
    list.AddRectFilled(min, max, IM_COL32(5, 10, 17, 150));
    shade(list, min, max, charcoal, Edge::Left);
    shade(list, min, ImVec2(max.x, page.at(0.f, 160.f).y), charcoal, Edge::Top); // Fundo das abas.
    shade(list, ImVec2(min.x, page.at(0.f, 595.f).y), max, charcoal, Edge::Bottom);
}

void drawBook(ImDrawList& list, const Page& page) {
    const auto fill = [&](float x, float y, float width, float height, ImU32 color, float rounding = 0.f) {
        list.AddRectFilled(page.at(x, y), page.at(x + width, y + height), color, rounding * page.k);
    };
    const auto fold = [&](float left, float right, ImU32 color, Edge edge) {
        shade(list, page.at(left, bookTop), page.at(right, bookBottom), color, edge);
    };
    constexpr float width = bookRight - bookLeft, height = bookBottom - bookTop;
    fill(187.f, 87.f, 1226.f, 732.f, cover);
    fill(bookLeft, bookTop + 6.f, width, height, pageEdge);
    fill(bookLeft, bookTop + 3.f, width, height, photoPaper);
    fill(bookLeft, bookTop, width, height, paper);
    for (float y = bookTop + lineStep; y < bookBottom; y += lineStep) {
        hairline(list, page.at(bookLeft, y), width * page.k, ruledLine);
    }
    fold(bookLeft, bookLeft + 96.f, pageShadow, Edge::Left);
    fold(bookRight - 96.f, bookRight, pageShadow, Edge::Right);
    fold(bookFold - 104.f, bookFold, pageShadow, Edge::Right);
    fold(bookFold, bookFold + 100.f, pageShadow, Edge::Left);
    fold(bookFold - 32.f, bookFold, foldShadow, Edge::Right);
    fold(bookFold, bookFold + 24.f, foldShadow, Edge::Left);
    const ImVec2 crease = page.at(bookFold, bookTop);
    const float tall = page.at(bookFold, bookBottom).y - crease.y;
    list.AddRectFilled(offset(crease, -1.f, 0.f), offset(crease, 1.f, tall), rule);
    list.AddRectFilled(offset(crease, 1.f, 0.f), offset(crease, 2.f, tall), IM_COL32(255, 255, 255, 115));
}

// Abas espalhadas pela largura do livro. Devolve a escolhida.
int sectionTabs(const Page& page, int active) {
    constexpr float left = 214.f, top = 20.f, width = 1172.f, height = 50.f, pad = 12.f;
    float type = page.type(tagType), total = 0.f;
    std::array<float, tabCount> widths;
    for (int i = 0; i < tabCount; ++i) total += widths[i] = theme::measure(mono(), type, tabNames[i]).x;
    const float room = (width - 2.f * pad * static_cast<float>(tabCount)) * page.k;
    if (total > room) {
        const float shrink = room / total;
        type *= shrink;
        total *= shrink;
        for (float& one : widths) one *= shrink;
    }
    const float gap = (width * page.k - total) / static_cast<float>(tabCount - 1);
    ImDrawList& list = *ImGui::GetWindowDrawList();
    ImVec2 at = offset(page.at(left, top), -pad * page.k, 0.f);
    int chosen = active;
    for (int i = 0; i < tabCount; ++i) {
        const ImVec2 size(widths[i] + 2.f * pad * page.k, page.size(1.f, height).y);
        ImGui::SetCursorScreenPos(at);
        if (ImGui::InvisibleButton(tabNames[i], size)) chosen = i;
        const bool hot = i == active || ImGui::IsItemHovered();
        theme::ink(list, mono(), type, offset(at, pad * page.k, std::floor((size.y - type) * .5f)),
                   hot ? theme::amberInk : theme::ivoryInk, tabNames[i]);
        if (i == active) hairline(list, offset(at, 0.f, size.y - 2.f), size.x, theme::amberInk, 2.f);
        at.x += widths[i] + gap;
    }
    return chosen;
}

// Tecla e palavra de volta, fora da folha. Devolve true quando clicadas.
bool backButton(const Page& page) {
    const char* const key = padHint("Esc", "{B}");
    const float type = page.type(tagType);
    const float inner = theme::measure(mono(), type, key).x;
    const ImVec2 at = page.at(bookLeft, 826.f);
    const ImVec2 box(std::max(34.f * page.k, inner + 14.f * page.k), std::max(30.f * page.k, type + 4.f));
    const float text = box.x + 12.f * page.k;
    const ImVec2 size(text + theme::measure(mono(), type, "Voltar").x, std::max(box.y, 40.f * page.k));
    ImGui::SetCursorScreenPos(at);
    const bool pressed = ImGui::InvisibleButton("##voltar", size);
    const ImU32 color = ImGui::IsItemHovered() ? theme::amberInk : theme::ivoryInk;
    ImDrawList& list = *ImGui::GetWindowDrawList();
    const ImVec2 corner = offset(at, 0.f, std::floor((size.y - box.y) * .5f));
    list.AddRect(corner, offset(corner, box.x, box.y), ImGui::IsItemHovered() ? theme::amberInk : theme::hairline);
    line(list, mono(), type, corner, box, theme::amberInk, key, .5f);
    line(list, mono(), type, offset(at, text, 0.f), ImVec2(size.x, size.y), color, "Voltar");
    return pressed;
}

void writePng(const Photo& photo, const std::string& path) {
    SDL_Surface* surface = SDL_CreateSurfaceFrom(static_cast<int>(photo.width), static_cast<int>(photo.height),
                                                 SDL_PIXELFORMAT_RGBA32, const_cast<std::uint8_t*>(photo.pixels.data()),
                                                 static_cast<int>(photo.width * 4u));
    if (!surface) throw std::runtime_error(SDL_GetError());
    const bool saved = SDL_SavePNG(surface, path.c_str());
    const std::string error = saved ? std::string() : SDL_GetError();
    SDL_DestroySurface(surface);
    if (!saved) throw std::runtime_error(error);
}

// Lê o PNG em RGBA8; falta, formato inválido ou lados fora do limite devolvem vazio.
std::optional<Photo> readPng(const std::string& path, std::string caption) {
    SDL_Surface* loaded = SDL_LoadPNG(path.c_str());
    if (!loaded) return std::nullopt;
    SDL_Surface* surface = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(loaded);
    if (!surface) return std::nullopt;

    std::optional<Photo> result;
    if (surface->w >= 1 && surface->h >= 1 && surface->w <= static_cast<int>(maximumSide) &&
        surface->h <= static_cast<int>(maximumSide)) {
        Photo photo;
        photo.caption = std::move(caption);
        photo.width = static_cast<std::uint32_t>(surface->w);
        photo.height = static_cast<std::uint32_t>(surface->h);
        const std::size_t row = static_cast<std::size_t>(photo.width) * 4;
        photo.pixels.resize(row * photo.height);
        const auto* source = static_cast<const std::uint8_t*>(surface->pixels);
        for (std::uint32_t y = 0; y < photo.height; ++y) {
            std::memcpy(photo.pixels.data() + y * row, source + static_cast<std::size_t>(y) * surface->pitch, row);
        }
        result = std::move(photo);
    }
    SDL_DestroySurface(surface);
    return result;
}

} // namespace

struct Notebook::Context {
    const Sources& sources;
    Renderer& renderer;
    Audio& audio;
    const Page& page;
    bool turned; // Primeiro quadro da aba: rolagens voltam ao início.
};

void Notebook::reset() {
    clearContent();
    visible_ = false;
}

void Notebook::clearContent() {
    hypothesis_.clear();
    draft_.clear();
    annotation_.clear();
    evidence_.clear();
    testimonies_.clear();
    samples_.clear();
    notes_.clear();
    discoveries_.clear();
    cards_.clear();
    links_.clear();
    pins_.clear();
    photos_.clear();
    notice_.reset();
    editing_ = reviewing_ = expertMode_ = turned_ = boardScroll_ = false;
    tab_ = entry_ = album_ = 0;
    selectedCard_ = movingCard_ = -1;
    dragOffset_ = {};
    shownTexture_ = 0;
    shownKey_ = noKey;
}

void Notebook::open() {
    visible_ = true;
}

void Notebook::close() {
    visible_ = false;
    editing_ = false;
    movingCard_ = -1;
}

void Notebook::toggle() {
    if (visible_) close();
    else open();
}

bool Notebook::key(SDL_Scancode scancode) {
    if (scancode == SDL_SCANCODE_N && !editing_) {
        toggle();
        return true;
    }
    if (!visible_ || editing_) return false;
    if (scancode == SDL_SCANCODE_ESCAPE) {
        close();
        return true;
    }
    if (scancode == SDL_SCANCODE_LEFT) {
        setTab(tab_ - 1);
        return true;
    }
    if (scancode == SDL_SCANCODE_RIGHT) {
        setTab(tab_ + 1);
        return true;
    }
    const int digit = static_cast<int>(scancode) - static_cast<int>(SDL_SCANCODE_1);
    if (digit >= 0 && digit < tabCount) {
        setTab(digit);
        return true;
    }
    return false;
}

void Notebook::setTab(int tab) {
    tab = std::clamp(tab, 0, tabCount - 1);
    if (tab == tab_) return;
    tab_ = tab;
    turned_ = true;
}

void Notebook::record(Kind kind, const std::string& text) {
    const std::string value(trimmed(text));
    if (value.empty() || recorded(kind, value)) return;
    if (expertMode_) discoveries_.push_back(Discovery{kind, value});
    else journal(kind).push_back(value);
}

bool Notebook::recorded(Kind kind, const std::string& text) const {
    const std::string value(trimmed(text));
    if (contains(journal(kind), value)) return true;
    return std::any_of(discoveries_.begin(), discoveries_.end(),
                       [&](const Discovery& discovery) { return discovery.kind == kind && discovery.text == value; });
}

void Notebook::note(const std::string& text) {
    const std::string value(trimmed(text));
    if (!value.empty()) notes_.push_back(value);
}

void Notebook::addPhoto(Photo photo) {
    const std::size_t expected = static_cast<std::size_t>(photo.width) * photo.height * 4;
    if (photo.empty() || photo.width > maximumSide || photo.height > maximumSide || photo.pixels.size() != expected) {
        throw std::runtime_error("Fotografia inválida no caderno");
    }
    photos_.push_back(std::move(photo));
    album_ = static_cast<int>(photos_.size()) - 1;
    notice_ = "Fotografia no álbum";
}

std::optional<std::string> Notebook::takeNotice() {
    return std::exchange(notice_, std::nullopt);
}

std::vector<std::string>& Notebook::journal(Kind kind) {
    if (kind == Kind::Evidence) return evidence_;
    if (kind == Kind::Testimony) return testimonies_;
    return samples_;
}

const std::vector<std::string>& Notebook::journal(Kind kind) const {
    if (kind == Kind::Evidence) return evidence_;
    if (kind == Kind::Testimony) return testimonies_;
    return samples_;
}

// Move a descoberta para o diário; sem som, porque quem arquiva é o próprio jogador.
void Notebook::archive(std::size_t index) {
    if (index >= discoveries_.size()) return;
    const Discovery found = discoveries_[index];
    discoveries_.erase(std::next(discoveries_.begin(), static_cast<std::ptrdiff_t>(index)));
    auto& list = journal(found.kind);
    if (!contains(list, found.text)) list.push_back(found.text);
}

void Notebook::setExpertMode(const Context& context, bool expert) {
    if (expertMode_ == expert) return;
    expertMode_ = expert;
    reviewing_ = false;
    if (!expert) {
        while (!discoveries_.empty()) archive(0);
    }
    context.audio.ui("paper_mark", 0.43f);
}

// Cartões são uma projeção do diário: um por texto, na ordem de registro.
void Notebook::syncCards() {
    const auto add = [this](const std::string& text) {
        for (const auto& card : cards_) {
            if (card.text == text) return;
        }
        const std::size_t n = cards_.size();
        const glm::vec2 at(boardMargin + static_cast<float>(n % 4) * boardColumnStep,
                           boardMargin + static_cast<float>(n / 4) * boardRowStep);
        cards_.push_back(Card{at, text});
    };
    for (const auto& text : evidence_) add(text);
    for (const auto& text : testimonies_) add(text);
    for (const auto& text : samples_) add(text);
    for (const auto& text : notes_) add(text);
}

std::uint64_t Notebook::showPhoto(const Context& context, const Photo& photo, int key) {
    if (key != shownKey_) {
        shownTexture_ = context.renderer.uploadFeedTexture(albumSlot, photo.width, photo.height, photo.pixels.data());
        shownKey_ = key;
    }
    return shownTexture_;
}

// Foto presa à página direita com duas fitas.
void Notebook::mountPhoto(const Context& context, const Photo& photo, int key) {
    const float k = context.page.k;
    const float scale = std::min(photoWidth / static_cast<float>(photo.width), photoHeight / static_cast<float>(photo.height));
    const ImVec2 image(static_cast<float>(photo.width) * scale * k, static_cast<float>(photo.height) * scale * k);
    const ImVec2 min = offset(context.page.at(photoX, photoY), -image.x * .5f - 10.f * k, -image.y * .5f - 10.f * k);
    const ImVec2 max = offset(min, image.x + 20.f * k, image.y + 36.f * k);
    ImDrawList& list = *ImGui::GetWindowDrawList();
    {
        const Tilt tilt(list, ImVec2((min.x + max.x) * .5f, (min.y + max.y) * .5f), -2.f);
        for (float spread = 6.f; spread >= 0.f; spread -= 3.f) {
            const float grow = spread * k;
            list.AddRectFilled(offset(min, 3.f * k - grow, 6.f * k - grow), offset(max, 3.f * k + grow, 6.f * k + grow),
                               IM_COL32(0, 0, 0, 16), grow);
        }
        list.AddRectFilled(min, max, photoPaper);
        const ImVec2 corner = offset(min, 10.f * k, 10.f * k);
        list.AddImage(static_cast<ImTextureID>(showPhoto(context, photo, key)), corner, offset(corner, image.x, image.y));
    }
    const auto tape = [&](ImVec2 centre) {
        const Tilt tilt(list, centre, -34.f);
        list.AddRectFilled(offset(centre, -58.f * k, -16.f * k), offset(centre, 58.f * k, 16.f * k), tapeColor);
    };
    tape(offset(min, 18.f * k, 32.f * k));
    tape(offset(max, -20.f * k, -28.f * k));
}

bool Notebook::newNote(const Context& context, float y, float width, const char* action) {
    constexpr float height = 46.f, button = 162.f;
    bookField(context.page, "##nova-anotacao", draft_, noteLimit, leftPage, y, width - button - 16.f, height, "Nova anotação");
    if (!paperButton(context.page, action, leftPage + width - button, y, button, height) || trimmed(draft_).empty()) return false;
    note(draft_);
    draft_.clear();
    context.audio.ui("paper_mark", .43f);
    return true;
}

void Notebook::caseNotes(const Context& context) {
    const Page& page = context.page;
    bookHeading(page, context.sources.contract, context.sources.title);
    paragraph(page, "##resumo", leftPage, 282.f, 180.f, bodyType, context.sources.brief, context.turned);
    tag(page, leftPage, 472.f, column, 34.f, "HIPÓTESE DE CAMPO");
    bookArea(page, "##hipotese", hypothesis_, hypothesisLimit, leftPage, 507.f, column, 72.f, "Escreva sua hipótese.");
    tag(page, leftPage, 583.f, column, 34.f, "NOTAS");
    const bool added = newNote(context, 718.f, column, "Criar nota");
    paperLines(page, "##notas", leftPage, 621.f, 89.f, notes_, context.turned || added);

    // Sem capa, o resto da página direita sobe para o lugar dela.
    const float lift = context.sources.cover.empty() ? 318.f : 0.f;
    if (!context.sources.cover.empty()) mountPhoto(context, context.sources.cover, coverKey);
    tag(page, rightPage, 460.f - lift, column, 36.f, "MODO DE REGISTRO");
    if (paperButton(page, "Padrão", rightPage, 500.f - lift, 150.f, 48.f, !expertMode_)) setExpertMode(context, false);
    if (paperButton(page, "Investigador Experiente", 1017.f, 500.f - lift, 327.f, 48.f, expertMode_)) setExpertMode(context, true);
    tag(page, rightPage, 552.f - lift, column, 40.f, "OBSERVAÇÕES");
    paperLines(page, "##observacoes", rightPage, 594.f - lift, 170.f + lift, evidence_, context.turned);
}

void Notebook::entries(const Context& context, Kind kind) {
    const Page& page = context.page;
    const auto& list = journal(kind);
    bookHeading(page, context.sources.heading, tabNames[tab_]);
    bool fresh = context.turned;
    if (expertMode_) {
        if (paperButton(page, "##registrar", page.at(rightPage, 142.f), page.size(480.f, 46.f),
                        reviewing_ ? "Voltar aos registros" : "Escolher o que registrar", reviewing_)) {
            reviewing_ = !reviewing_;
            fresh = true;
        }
        if (reviewing_) {
            reviewDiscoveries(context, kind, fresh);
            return;
        }
    }
    if (list.empty()) {
        statement(page, leftPage, 292.f, "Sem registros.");
        return;
    }

    // O índice mostra o mais recente primeiro; `entry_` é a posição no diário.
    const int count = static_cast<int>(list.size());
    if (entry_ < 0 || entry_ >= count) entry_ = count - 1;
    const std::string_view separator = separatorOf(kind);
    const int clicked = indexList(page, "##registros", count, count - 1 - entry_, 76.f, context.turned, -1,
                                  [&](int row, auto&) { return titleOf(list[count - 1 - row], separator); });
    if (clicked >= 0 && count - 1 - clicked != entry_) {
        entry_ = count - 1 - clicked;
        fresh = true;
        context.audio.ui("paper_turn", .34f);
    }
    if (!expertMode_) {
        char position[48];
        std::snprintf(position, sizeof position, "REGISTRO %02d / %02d", count - entry_, count);
        tag(page, rightPage, 142.f, column, 36.f, position);
    }
    paragraph(page, "##detalhe-registro", rightPage, 202.f, 552.f, readingType, list[entry_], fresh);
}

void Notebook::reviewDiscoveries(const Context& context, Kind kind, bool fresh) {
    const Page& page = context.page;
    std::optional<std::size_t> chosen;
    bool any = false;
    beginPane(page, "##pendentes", rightPage, 202.f, paneWidth, 552.f, fresh);
    {
        const Face face(serif(), page.type(bodyType));
        for (std::size_t i = 0; i < discoveries_.size(); ++i) {
            if (discoveries_[i].kind != kind) continue;
            any = true;
            ImGui::PushID(static_cast<int>(i));
            wrappedText(page, discoveries_[i].text);
            if (paperButton(page, "##registrar", offset(ImGui::GetCursorScreenPos(), 0.f, 3.f * page.k), page.size(180.f, 42.f),
                            "Registrar")) {
                chosen = i;
            }
            ImGui::Dummy(ImVec2(1.f, 14.f * page.k));
            ImGui::PopID();
        }
        if (!any) ImGui::TextUnformatted("Nada descoberto por registrar.");
    }
    ImGui::EndChild();
    if (!chosen) return;
    archive(*chosen);
    context.audio.ui("paper_mark", .43f);
}

void Notebook::album(const Context& context) {
    const Page& page = context.page;
    bookHeading(page, context.sources.heading, tabNames[tab_]);
    const int total = static_cast<int>(photos_.size());
    if (total == 0) {
        statement(page, leftPage, 292.f, "Nenhuma fotografia.");
        return;
    }
    if (album_ < 0 || album_ >= total) album_ = total - 1;

    const int before = album_;
    if (paperButton(page, "Anterior", leftPage, 704.f, 162.f, 52.f)) album_ = (album_ + total - 1) % total;
    if (paperButton(page, "Próxima", 582.f, 704.f, 162.f, 52.f)) album_ = (album_ + 1) % total;
    const int reveal = context.turned || album_ != before ? album_ : -1;
    const int clicked = indexList(page, "##album-lista", total, album_, 72.f, context.turned, reveal, [&](int row, auto& buffer) {
        std::snprintf(buffer.data(), buffer.size(), "%02d / %s", row + 1, photos_[row].caption.c_str());
        return std::string_view(buffer.data());
    });
    if (clicked >= 0) album_ = clicked;
    if (album_ != before) context.audio.ui("paper_turn", .34f);

    const Photo& photo = photos_[album_];
    mountPhoto(context, photo, album_);
    ImDrawList& list = *ImGui::GetWindowDrawList();
    block(list, mono(), page.type(tagType), page.at(rightPage, 496.f), page.size(column, 70.f), sepia, photo.caption);
    char position[64];
    std::snprintf(position, sizeof position, "Fotografia %02d de %02d", album_ + 1, total);
    line(list, serif(), page.type(readingType), page.at(rightPage, 580.f), page.size(column, 44.f), charcoal, position);
}

void Notebook::board(const Context& context) {
    const Page& page = context.page;
    heading(page, 116.f, 1050.f, "Quadro de indícios");
    if (newNote(context, 662.f, 1090.f, "Adicionar")) boardScroll_ = true;
    line(*ImGui::GetWindowDrawList(), serif(), page.type(bodyType), page.at(leftPage, 716.f), page.size(1090.f, 54.f), charcoal,
         "Arraste para mover. Selecione dois cartões para ligar ou separar.");
    syncCards();

    const float s = cardScale * page.k;
    const int count = static_cast<int>(cards_.size());
    // Altura da folha em unidades do quadro: a janela ou o último cartão mais a margem.
    float sheetHeight = boardPane / cardScale;
    for (const auto& card : cards_) sheetHeight = std::max(sheetHeight, card.at.y + cardHeight + boardMargin);
    const ImVec2 card(cardWidth * s, cardHeight * s);

    beginPane(page, "##quadro-tabuleiro", 258.f, 196.f, 1090.f, boardPane, false);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##quadro-area", ImVec2(boardWidth * s, std::floor(sheetHeight * s)), ImGuiButtonFlags_MouseButtonLeft);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = ImGui::GetMousePos();
    const glm::vec2 pointer(mouse.x - origin.x, mouse.y - origin.y);

    // O último cartão sob o ponteiro é o de cima.
    int hover = -1;
    for (int i = count - 1; hovered && hover < 0 && i >= 0; --i) {
        const glm::vec2 min = cards_[i].at * s;
        if (pointer.x >= min.x && pointer.x <= min.x + card.x && pointer.y >= min.y && pointer.y <= min.y + card.y) hover = i;
    }

    if (hover >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        movingCard_ = hover;
        dragOffset_ = pointer - cards_[hover].at * s;
    }
    if (movingCard_ >= 0 && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        glm::vec2 position = (pointer - dragOffset_) / s;
        position.x = std::clamp(position.x, 0.f, boardWidth - cardWidth);
        position.y = std::clamp(position.y, 0.f, sheetHeight - cardHeight);
        cards_[movingCard_].at = position;
    } else if (movingCard_ >= 0) {
        // Primeiro cartão solto fica selecionado; o segundo liga ou separa os dois.
        if (selectedCard_ < 0) {
            selectedCard_ = movingCard_;
        } else {
            if (movingCard_ != selectedCard_) {
                const glm::ivec2 edge(std::min(movingCard_, selectedCard_), std::max(movingCard_, selectedCard_));
                const auto found = std::find(links_.begin(), links_.end(), edge);
                if (found != links_.end()) links_.erase(found);
                else links_.push_back(edge);
            }
            selectedCard_ = -1;
        }
        movingCard_ = -1;
        context.audio.ui("paper_card", 0.42f);
    }

    ImDrawList& list = *ImGui::GetWindowDrawList();
    const auto corner = [&](int index) { return offset(origin, cards_[index].at.x * s, cards_[index].at.y * s); };
    for (const auto& link : links_) {
        list.AddLine(offset(corner(link.x), card.x * .5f, card.y * .5f), offset(corner(link.y), card.x * .5f, card.y * .5f), sepia,
                     std::max(1.5f, 3.f * page.k));
    }
    const float type = page.type(cardType);
    const ImVec2 inset(10.f * page.k, 13.f * page.k);
    const ImVec2 body(std::max(1.f, card.x - 2.f * inset.x), std::max(1.f, card.y - inset.y - 7.f * page.k));
    for (int i = 0; i < count; ++i) {
        const ImVec2 min = corner(i), max = offset(min, card.x, card.y);
        const float spill = 12.f * page.k; // Fita, sombra e giro passam da borda do cartão.
        if (!ImGui::IsRectVisible(offset(min, -spill, -spill), offset(max, spill, spill))) continue;
        const float middle = (min.x + max.x) * .5f;
        const Tilt tilt(list, ImVec2(middle, (min.y + max.y) * .5f), i % 2 == 0 ? -2.f : 2.f);
        const float drop = 4.f * page.k;
        list.AddRectFilled(offset(min, -drop * .25f, drop * .5f), offset(max, drop * 1.5f, drop * 1.75f), IM_COL32(0, 0, 0, 16), drop);
        list.AddRectFilled(offset(min, drop * .5f, drop), offset(max, drop * .75f, drop), IM_COL32(0, 0, 0, 24));
        list.AddRectFilled(min, max, i == selectedCard_ ? theme::amberInk : cardPaper);
        list.AddRect(min, max, i == hover ? sepia : rule);
        list.AddRectFilled({middle - 37.f * page.k, min.y - 8.f * page.k}, {middle + 37.f * page.k, min.y + 12.f * page.k}, tapeColor);
        centredBlock(list, serif(), type, offset(min, inset.x, inset.y), body, charcoal, cards_[i].text);
    }

    // Um texto maior que o cartão pode ser lido sem abrir outra aba nem mover o cartão.
    if (hover >= 0 && movingCard_ < 0) {
        const std::string& text = cards_[hover].text;
        if (theme::measure(serif(), type, text, body.x).y > body.y) {
            const ImVec2 pane = ImGui::GetWindowPos(), area = ImGui::GetWindowSize();
            const float wrap = 488.f * page.k, padX = 18.f * page.k, padY = 16.f * page.k, margin = 8.f * page.k;
            const float room = area.y - 2.f * (margin + padY);
            float height = page.type(bodyType);
            float tall = theme::measure(serif(), height, text, wrap).y;
            while (tall > room && height > 8.f) {
                height -= 1.f;
                tall = theme::measure(serif(), height, text, wrap).y;
            }
            const float width = wrap + 2.f * padX;
            const float x = mouse.x < pane.x + area.x * .5f ? pane.x + area.x - width - margin : pane.x + margin;
            const ImVec2 min(x, pane.y + margin), max(x + width, min.y + tall + 2.f * padY);
            list.AddRectFilled(min, max, photoPaper);
            list.AddRect(min, max, rule);
            theme::ink(list, serif(), height, offset(min, padX, padY), charcoal, text, wrap);
        }
    }

    if (boardScroll_) {
        ImGui::SetScrollY(std::floor(sheetHeight * s));
        boardScroll_ = false;
    }
    ImGui::EndChild();
}

void Notebook::map(const Context& context) {
    const Page& page = context.page;
    const float k = page.k;
    char title[256];
    std::snprintf(title, sizeof title, "%s / Planta", context.sources.title.c_str());
    heading(page, 126.f, column * 2.f + 110.f, title);
    const auto& floors = context.sources.floors;
    if (floors.empty()) {
        statement(page, leftPage, 292.f, "Sem planta.");
        return;
    }
    // Antes da planta: no quadro do clique que marca, o campo já soltou o texto e pode ser limpo.
    bookField(page, "##marca-anotacao", annotation_, annotationLimit, leftPage, 700.f, 1090.f, 50.f,
              "Escreva uma anotação e clique na planta para marcar.");

    const int count = static_cast<int>(floors.size());
    beginPane(page, "##planta", leftPage, planTop, 1092.f, planPane, context.turned, ImGuiWindowFlags_HorizontalScrollbar);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float room = ImGui::GetContentRegionAvail().x;
    const float span = (2.f * (planHalfWidth + planFrame) + planSpacing * static_cast<float>(count - 1) + 36.f) * k;
    ImGui::InvisibleButton("##planta-area", ImVec2(std::max(room, span), page.size(1.f, planPane - 16.f).y),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    const bool leftClick = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    const bool rightClick = ImGui::IsItemClicked(ImGuiMouseButton_Right);
    const ImVec2 mouse = ImGui::GetMousePos();
    const ImVec2 half(planHalfWidth * k, planHalfHeight * k);

    ImDrawList& list = *ImGui::GetWindowDrawList();
    for (int i = 0; i < count; ++i) {
        const auto& plan = floors[i];
        const float x = count == 1 ? room * .5f : (planFirstX + planSpacing * static_cast<float>(i)) * k;
        const ImVec2 c = offset(origin, std::floor(x), std::floor(planCentreY * k));
        const ImVec2 min = offset(c, -half.x, -half.y), max = offset(c, half.x, half.y);
        const float scale = planScale(page, plan);
        const bool over = hovered && scale > 0.f && mouse.x >= min.x && mouse.x <= max.x && mouse.y >= min.y && mouse.y <= max.y;

        if (over && leftClick && !trimmed(annotation_).empty()) {
            pins_.push_back(Pin{glm::vec2(mouse.x - c.x, mouse.y - c.y) / scale, std::string(trimmed(annotation_)), i});
            annotation_.clear();
            context.audio.ui("paper_mark", .43f);
        }
        if (over && rightClick) {
            // Remove a marca mais recente do andar sob o clique.
            const float reach = pinRadius * k;
            for (auto it = pins_.rbegin(); it != pins_.rend(); ++it) {
                if (it->floor != i) continue;
                const ImVec2 p = planPoint(c, it->at, scale);
                const glm::vec2 delta(p.x - mouse.x, p.y - mouse.y);
                if (delta.x * delta.x + delta.y * delta.y < reach * reach) {
                    pins_.erase(std::next(it).base());
                    context.audio.ui("paper_mark", .38f);
                    break;
                }
            }
        }

        list.AddRect(offset(min, -planFrame * k, -planFrame * k), offset(max, planFrame * k, planFrame * k), sepia);
        drawFloor(list, page, c, plan, scale);
        line(list, mono(), page.type(tagType), ImVec2(min.x, c.y + 194.f * k), ImVec2(2.f * half.x, 38.f * k), sepia, plan.title, .5f);

        const float type = page.type(bodyType);
        for (const auto& pin : pins_) {
            if (pin.floor != i) continue;
            const ImVec2 p = planPoint(c, pin.at, scale);
            const ImVec2 size = theme::measure(serif(), type, pin.text, pinLabelWidth * k);
            const float gap = 18.f * k;
            const float left = p.x + gap + size.x < max.x ? p.x + gap : std::max(min.x, p.x - gap - size.x);
            const float top = std::max(min.y, std::min(p.y - size.y * .5f, max.y - size.y));
            list.AddRectFilled({left - 3.f * k, top}, {left + size.x + 3.f * k, top + size.y}, paper);
            theme::ink(list, serif(), type, ImVec2(left, top), sepia, pin.text, pinLabelWidth * k);
            const float arm = 6.f * k, thickness = std::max(1.5f, 2.5f * k);
            list.AddCircleFilled(p, 12.f * k, paper);
            list.AddLine(offset(p, -arm, -arm), offset(p, arm, arm), sepia, thickness);
            list.AddLine(offset(p, -arm, arm), offset(p, arm, -arm), sepia, thickness);
        }
    }
    ImGui::EndChild();
}

void Notebook::recordings(const Context& context) {
    const Page& page = context.page;
    const auto& tapes = context.sources.tapes;
    const int total = static_cast<int>(tapes.size()), playing = context.sources.playingTape;
    bookHeading(page, context.sources.heading, tabNames[tab_]);
    if (total == 0) {
        statement(page, leftPage, 292.f, "Arquive uma gravação para ouvi-la aqui.");
    } else {
        const int clicked = indexList(page, "##fitas", total, playing, 72.f, context.turned, -1, [&](int row, auto& buffer) {
            std::snprintf(buffer.data(), buffer.size(), "%s / %.1f s", tapes[row].title.c_str(), tapes[row].duration);
            return std::string_view(buffer.data());
        });
        if (clicked >= 0) {
            context.audio.ui("tape_play");
            if (context.sources.playTape) context.sources.playTape(clicked);
        }
    }

    tag(page, rightPage, 142.f, column, 36.f, "REPRODUÇÃO");
    char text[64];
    if (playing < 0 || playing >= total) {
        std::snprintf(text, sizeof text, "Gravações arquivadas: %02d", total);
        statement(page, rightPage, 184.f, text);
        return;
    }
    const auto& tape = tapes[playing];
    ImDrawList& list = *ImGui::GetWindowDrawList();
    block(list, serif(), page.type(34.f), page.at(rightPage, 190.f), page.size(column, 76.f), charcoal, tape.title);
    const float played =
        tape.duration > 0.0 ? std::clamp(static_cast<float>(context.sources.tapeTime / tape.duration), 0.f, 1.f) : 0.f;
    const float thickness = std::max(2.f, 3.f * page.k);
    hairline(list, page.at(rightPage, 280.f), column * page.k, rule, thickness);
    hairline(list, page.at(rightPage, 280.f), column * page.k * played, sepia, thickness);
    std::snprintf(text, sizeof text, "%.1f / %.1f s", context.sources.tapeTime, tape.duration);
    tag(page, rightPage, 300.f, column, 48.f, text);
    if (paperButton(page, "Parar", rightPage, 370.f, 134.f, 52.f) && context.sources.playTape) context.sources.playTape(-1);
}

void Notebook::draw(const Sources& sources, Renderer& renderer, Audio& audio) {
    if (!visible_) {
        turned_ = false;
        return;
    }
    const ImGuiViewport& screen = *ImGui::GetMainViewport();
    const Page page(screen);
    const PaperStyle style(page);
    ImGui::SetNextWindowPos(screen.Pos);
    ImGui::SetNextWindowSize(screen.Size);
    // Sempre atrás: avisos e legendas em janela própria continuam legíveis sobre o livro.
    ImGui::Begin("Caderno###venn_notebook", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImDrawList& list = *ImGui::GetWindowDrawList();
    drawBackdrop(list, page, screen);

    setTab(sectionTabs(page, tab_));
    const Context context{sources, renderer, audio, page, std::exchange(turned_, false)};
    if (context.turned) {
        entry_ = movingCard_ = -1; // Volta ao registro mais recente.
        audio.ui("paper_turn", .4f);
    }

    drawBook(list, page);
    switch (tab_) {
    case 0: caseNotes(context); break;
    case 1: entries(context, Kind::Evidence); break;
    case 2: entries(context, Kind::Testimony); break;
    case 3: board(context); break;
    case mapTab: map(context); break;
    case 5: album(context); break;
    case 6: entries(context, Kind::Sample); break;
    default: recordings(context); break;
    }

    if (backButton(page)) visible_ = false;
    const float type = page.type(tagType);
    line(list, mono(), type, page.at(360.f, 826.f), page.size(385.f, 40.f), theme::amberInk, sources.clock);
    const char* const hint = tab_ == mapTab ? padHint(tabHints[tab_], "{LT} sobre a marca para remover.") : tabHints[tab_];
    line(list, mono(), type, page.at(760.f, 826.f), page.size(640.f, 40.f), ImGui::GetColorU32(theme::textMuted), hint, 1.f);
    ImGui::End();
    editing_ = visible_ && ImGui::GetIO().WantTextInput;
}

void Notebook::save(nlohmann::json& json, const std::string& directory) const {
    std::filesystem::create_directories(directory);
    json = nlohmann::json::object();
    json["hipotese"] = hypothesis_;
    json["notas"] = notes_;
    json["evidencias"] = evidence_;
    json["depoimentos"] = testimonies_;
    json["amostras"] = samples_;
    json["modoExperiente"] = expertMode_;

    auto pending = nlohmann::json::array();
    for (const auto& discovery : discoveries_) {
        pending.push_back(nlohmann::json{{"tipo", static_cast<int>(discovery.kind)}, {"texto", discovery.text}});
    }
    json["pendentes"] = pending;

    auto cards = nlohmann::json::array();
    for (const auto& card : cards_) {
        cards.push_back(nlohmann::json{{"x", card.at.x}, {"y", card.at.y}, {"texto", card.text}});
    }
    json["cartoes"] = cards;

    auto links = nlohmann::json::array();
    for (const auto& link : links_) links.push_back(nlohmann::json::array({link.x, link.y}));
    json["ligacoes"] = links;

    auto marks = nlohmann::json::array();
    for (const auto& pin : pins_) {
        marks.push_back(nlohmann::json{{"andar", pin.floor}, {"x", pin.at.x}, {"y", pin.at.y}, {"texto", pin.text}});
    }
    json["marcas"] = marks;

    auto photos = nlohmann::json::array();
    for (std::size_t i = 0; i < photos_.size(); ++i) {
        const std::string file = "caderno-foto-" + std::to_string(i) + ".png";
        writePng(photos_[i], (std::filesystem::path(directory) / file).string());
        photos.push_back(nlohmann::json{{"legenda", photos_[i].caption}, {"arquivo", file}});
    }
    json["fotos"] = photos;
}

void Notebook::load(const nlohmann::json& json, const std::string& directory) {
    clearContent();
    if (!json.is_object()) return;

    hypothesis_ = json.value("hipotese", std::string{});
    notes_ = stringsOf(json, "notas");
    evidence_ = stringsOf(json, "evidencias");
    testimonies_ = stringsOf(json, "depoimentos");
    samples_ = stringsOf(json, "amostras");
    expertMode_ = json.value("modoExperiente", false);

    for (const auto& item : arrayOf(json, "pendentes")) {
        if (!item.is_object()) continue;
        const int kind = item.value("tipo", -1);
        const std::string text = item.value("texto", std::string{});
        if (!validKind(kind) || text.empty()) continue;
        discoveries_.push_back(Discovery{static_cast<Kind>(kind), text});
    }

    for (const auto& item : arrayOf(json, "cartoes")) {
        if (!item.is_object()) continue;
        const std::string text = item.value("texto", std::string{});
        if (text.empty()) continue;
        cards_.push_back(Card{glm::vec2(item.value("x", 0.f), item.value("y", 0.f)), text});
    }

    // Ligações dependem dos índices dos cartões já carregados.
    const auto cardCount = cards_.size();
    for (const auto& item : arrayOf(json, "ligacoes")) {
        if (!item.is_array() || item.size() != 2 || !item[0].is_number_integer() || !item[1].is_number_integer()) continue;
        const int a = item[0].get<int>();
        const int b = item[1].get<int>();
        if (a == b || a < 0 || b < 0 || static_cast<std::size_t>(a) >= cardCount || static_cast<std::size_t>(b) >= cardCount) {
            continue;
        }
        const glm::ivec2 edge(std::min(a, b), std::max(a, b));
        if (std::find(links_.begin(), links_.end(), edge) == links_.end()) links_.push_back(edge);
    }

    for (const auto& item : arrayOf(json, "marcas")) {
        if (!item.is_object()) continue;
        const std::string text = item.value("texto", std::string{});
        if (text.empty()) continue;
        pins_.push_back(Pin{glm::vec2(item.value("x", 0.f), item.value("y", 0.f)), text, item.value("andar", 0)});
    }

    for (const auto& item : arrayOf(json, "fotos")) {
        if (!item.is_object()) continue;
        const std::string file = item.value("arquivo", std::string{});
        const std::string caption = item.value("legenda", std::string{});
        if (auto photo = readPng((std::filesystem::path(directory) / file).string(), caption)) {
            photos_.push_back(std::move(*photo));
        }
    }

    syncCards();
}

} // namespace venn
