// Caderno de papel: registros, notas, quadro de cartões, planta, álbum e gravações.
#include "notebook.hpp"
#include "gamepad.hpp"

#include "audio.hpp"
#include "renderer.hpp"

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_surface.h>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace venn {

struct Notebook::Context {
    const Sources& sources;
    Renderer& renderer;
    Audio& audio;
};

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

// Quadro: medidas da folha, sem a escala de exibição.
constexpr float cardScale = 1.31f;
constexpr float cardWidth = 183.f, cardHeight = 99.f;
constexpr float boardWidth = 814.f, boardHeight = 460.f, boardMargin = 12.f;
constexpr float boardColumnStep = 199.f, boardRowStep = 115.f;

// Planta: cada andar ocupa um retângulo centrado em planFirstX + n * planSpacing.
constexpr float planHalfWidth = 224.f, planHalfHeight = 160.f;
constexpr float planSpacing = 556.f, planFirstX = 248.f, planCentreY = 200.f, mapHeight = 460.f;
constexpr float pinRadius = 14.f, pinLabelWidth = 180.f;

// Cores de papel: sepia, carvão e douradas.
constexpr ImU32 paper = IM_COL32(231, 223, 201, 255);
constexpr ImU32 sepia = IM_COL32(116, 66, 43, 255);
constexpr ImU32 rule = IM_COL32(116, 66, 43, 76);
constexpr ImU32 tapeColor = IM_COL32(213, 188, 128, 160);
constexpr ImU32 photoPaper = IM_COL32(255, 250, 229, 255);
constexpr ImU32 charcoal = IM_COL32(8, 16, 23, 255);
constexpr ImU32 gold = IM_COL32(243, 189, 121, 255);
constexpr ImU32 mutedInk = IM_COL32(104, 96, 80, 255);
constexpr ImU32 cardPaper = IM_COL32(240, 226, 192, 255);
constexpr ImU32 wash = IM_COL32(116, 66, 43, 30);
constexpr ImU32 washMid = IM_COL32(116, 66, 43, 56);
constexpr ImU32 washStrong = IM_COL32(116, 66, 43, 92);
constexpr ImU32 shadow = IM_COL32(0, 0, 0, 41);

struct PaperColor {
    ImGuiCol color;
    ImU32 value;
};

constexpr PaperColor paperColors[] = {
    {ImGuiCol_WindowBg, paper},
    {ImGuiCol_PopupBg, paper},
    {ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0)},
    {ImGuiCol_Text, charcoal},
    {ImGuiCol_TextDisabled, mutedInk},
    {ImGuiCol_TextSelectedBg, rule},
    {ImGuiCol_TitleBg, paper},
    {ImGuiCol_TitleBgActive, paper},
    {ImGuiCol_Border, rule},
    {ImGuiCol_Separator, rule},
    {ImGuiCol_Button, wash},
    {ImGuiCol_ButtonHovered, washMid},
    {ImGuiCol_ButtonActive, washStrong},
    {ImGuiCol_Header, wash},
    {ImGuiCol_HeaderHovered, washMid},
    {ImGuiCol_HeaderActive, washStrong},
    {ImGuiCol_FrameBg, photoPaper},
    {ImGuiCol_Tab, wash},
    {ImGuiCol_TabHovered, washMid},
    {ImGuiCol_TabActive, washStrong},
    {ImGuiCol_ScrollbarGrab, rule},
};

// Aplica a paleta de papel durante a janela do caderno.
class PaperStyle {
public:
    PaperStyle() {
        for (const auto& entry : paperColors) ImGui::PushStyleColor(entry.color, entry.value);
    }
    ~PaperStyle() { ImGui::PopStyleColor(static_cast<int>(std::size(paperColors))); }
    PaperStyle(const PaperStyle&) = delete;
    PaperStyle& operator=(const PaperStyle&) = delete;
};

// Texto antes do separador; sem separador, o texto inteiro.
std::string titleOf(const std::string& text, std::string_view separator) {
    const auto at = text.find(separator);
    if (at == std::string::npos || at == 0) return text;
    return std::string(std::string_view(text).substr(0, at));
}

std::string_view trimmed(std::string_view text) {
    std::size_t first = 0, last = text.size();
    while (first < last && std::isspace(static_cast<unsigned char>(text[first]))) ++first;
    while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1]))) --last;
    return text.substr(first, last - first);
}

std::string twoDigits(int value) {
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "%02d", value);
    return buffer;
}

std::string fixed1(double value) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%.1f", value);
    return buffer;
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

// Ajusta o buffer do ImGui ao texto; o limite de caracteres é aplicado pelo chamador.
bool textEdit(const char* id, std::string& value, std::size_t limit, float width, float height, const char* hint) {
    value.resize(std::max(value.size(), limit) + 1);
    ImGui::SetNextItemWidth(width);
    const bool changed = height > 0.f
        ? ImGui::InputTextMultiline(id, value.data(), value.size(), ImVec2(width, height))
        : ImGui::InputTextWithHint(id, hint, value.data(), value.size());
    value.resize(std::strlen(value.c_str()));
    if (value.size() > limit) value.resize(limit);
    return changed;
}

bool paperButton(const char* label, bool active = false, float width = 0.f) {
    ImGui::PushStyleColor(ImGuiCol_Button, active ? washStrong : wash);
    const bool pressed = ImGui::Button(label, ImVec2(width, 0.f));
    ImGui::PopStyleColor();
    return pressed;
}

void mutedText(const char* text) {
    ImGui::TextDisabled("%s", text);
}

void largeText(const char* text) {
    ImGui::SetWindowFontScale(2.2f);
    ImGui::TextUnformatted(text);
    ImGui::SetWindowFontScale(1.f);
}

void bookHeading(const std::string& heading, const char* title) {
    mutedText(heading.c_str());
    largeText(title);
    ImGui::Spacing();
}

// Lista de textos com o mais recente primeiro; cada linha mostra só o título.
void lineList(const char* id, const std::vector<std::string>& lines, std::string_view separator, float height) {
    ImGui::BeginChild(id, ImVec2(0.f, height));
    if (lines.empty()) mutedText("Sem registros.");
    for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
        ImGui::TextWrapped("%s", titleOf(*it, separator).c_str());
    }
    ImGui::EndChild();
}

ImVec2 offset(ImVec2 point, float dx, float dy) {
    return ImVec2(point.x + dx, point.y + dy);
}

void drawTape(ImDrawList* list, ImVec2 min, ImVec2 size) {
    list->AddRectFilled(min, offset(min, size.x, size.y), tapeColor);
}

ImVec2 planPoint(ImVec2 centre, glm::vec2 point, float scale) {
    return offset(centre, point.x * scale, point.y * scale);
}

void drawFloor(ImDrawList* list, ImVec2 centre, const Notebook::PlanFloor& floor) {
    for (const auto& line : floor.lines) {
        if (line.detail) {
            list->AddLine(planPoint(centre, line.a, floor.scale), planPoint(centre, line.b, floor.scale), sepia, 1.f);
        } else {
            list->AddLine(planPoint(centre, line.a, floor.scale), planPoint(centre, line.b, floor.scale), charcoal, 4.f);
        }
    }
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
    editing_ = reviewing_ = expertMode_ = selectPending_ = boardScroll_ = false;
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
    tab_ = std::clamp(tab, 0, tabCount - 1);
    selectPending_ = true;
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

void Notebook::addDraftNote() {
    if (trimmed(draft_).empty()) return;
    note(draft_);
    draft_.clear();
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

void Notebook::mountPhoto(const Context& context, const Photo& photo, int key) {
    const float width = static_cast<float>(photo.width);
    const float height = static_cast<float>(photo.height);
    const float scale = std::min(436.f / width, 254.f / height);
    const ImVec2 image(width * scale, height * scale);
    const ImVec2 frame(image.x + 20.f, image.y + 36.f);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* list = ImGui::GetWindowDrawList();

    list->AddRectFilled(offset(origin, 3.f, 5.f), offset(origin, 3.f + frame.x, 5.f + frame.y), shadow);
    list->AddRectFilled(origin, offset(origin, frame.x, frame.y), photoPaper);
    list->AddRect(origin, offset(origin, frame.x, frame.y), rule);
    ImGui::SetCursorScreenPos(offset(origin, 10.f, 10.f));
    ImGui::Image(static_cast<ImTextureID>(showPhoto(context, photo, key)), image);
    drawTape(list, offset(origin, 40.f, -12.f), ImVec2(116.f, 32.f));
    drawTape(list, offset(origin, frame.x - 156.f, -12.f), ImVec2(116.f, 32.f));

    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(frame);
}

void Notebook::caseNotes(const Context& context) {
    ImGui::BeginGroup();
    mutedText(context.sources.contract.c_str());
    largeText(context.sources.title.c_str());
    ImGui::TextWrapped("%s", context.sources.brief.c_str());
    ImGui::Spacing();
    mutedText("HIPÓTESE DE CAMPO");
    textEdit("##hipotese", hypothesis_, hypothesisLimit, 490.f, 72.f, "Escreva sua hipótese.");
    mutedText("NOTAS");
    lineList("##notas", notes_, {}, 150.f);
    textEdit("##nova-anotacao", draft_, noteLimit, 490.f, 0.f, "Nova anotação");
    ImGui::SameLine();
    if (paperButton("Criar nota")) addDraftNote();
    ImGui::EndGroup();

    ImGui::SameLine(0.f, 40.f);
    ImGui::BeginGroup();
    mutedText("MODO DE REGISTRO");
    if (paperButton("Padrão", !expertMode_)) setExpertMode(context, false);
    ImGui::SameLine();
    if (paperButton("Investigador Experiente", expertMode_)) setExpertMode(context, true);
    if (context.sources.cover.empty()) mutedText("Nenhuma fotografia.");
    else mountPhoto(context, context.sources.cover, coverKey);
    mutedText("OBSERVAÇÕES");
    lineList("##observacoes", evidence_, separatorOf(Kind::Evidence), 200.f);
    ImGui::EndGroup();
}

void Notebook::entries(const Context& context, Kind kind) {
    const auto& list = journal(kind);
    bookHeading(context.sources.heading, tabNames[tab_]);
    if (expertMode_ && paperButton(reviewing_ ? "Voltar aos registros" : "Escolher o que registrar", reviewing_)) {
        reviewing_ = !reviewing_;
    }
    if (reviewing_) {
        reviewDiscoveries(kind);
        return;
    }
    if (list.empty()) {
        mutedText("Sem registros.");
        return;
    }

    const int count = static_cast<int>(list.size());
    if (entry_ < 0 || entry_ >= count) entry_ = count - 1;

    ImGui::BeginChild("##registros", ImVec2(320.f, 420.f));
    for (int i = count - 1; i >= 0; --i) {
        ImGui::PushID(i);
        if (ImGui::Selectable(titleOf(list[i], separatorOf(kind)).c_str(), entry_ == i)) entry_ = i;
        ImGui::PopID();
    }
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("##detalhe-registro", ImVec2(500.f, 420.f));
    if (!expertMode_) mutedText(("REGISTRO " + twoDigits(count - entry_) + " / " + twoDigits(count)).c_str());
    ImGui::SetWindowFontScale(1.4f);
    ImGui::TextWrapped("%s", list[entry_].c_str());
    ImGui::SetWindowFontScale(1.f);
    ImGui::EndChild();
}

void Notebook::reviewDiscoveries(Kind kind) {
    std::optional<std::size_t> chosen;
    bool any = false;
    ImGui::BeginChild("##pendentes", ImVec2(0.f, 420.f));
    for (std::size_t i = 0; i < discoveries_.size(); ++i) {
        if (discoveries_[i].kind != kind) continue;
        any = true;
        ImGui::PushID(static_cast<int>(i));
        ImGui::TextWrapped("%s", discoveries_[i].text.c_str());
        if (paperButton("Registrar")) chosen = i;
        ImGui::Spacing();
        ImGui::PopID();
    }
    if (!any) mutedText("Nada descoberto por registrar.");
    ImGui::EndChild();
    if (chosen) archive(*chosen);
}

void Notebook::album(const Context& context) {
    bookHeading(context.sources.heading, tabNames[tab_]);
    const int total = static_cast<int>(photos_.size());
    if (total == 0) {
        mutedText("Nenhuma fotografia.");
        return;
    }
    if (album_ < 0 || album_ >= total) album_ = total - 1;

    ImGui::BeginChild("##album-lista", ImVec2(320.f, 420.f));
    for (int i = 0; i < total; ++i) {
        ImGui::PushID(i);
        const std::string label = twoDigits(i + 1) + " / " + photos_[i].caption;
        if (ImGui::Selectable(label.c_str(), album_ == i)) album_ = i;
        ImGui::PopID();
    }
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginGroup();
    mountPhoto(context, photos_[album_], album_);
    if (paperButton("Anterior")) album_ = (album_ + total - 1) % total;
    ImGui::SameLine();
    if (paperButton("Próxima")) album_ = (album_ + 1) % total;
    ImGui::SameLine();
    mutedText(("Fotografia " + twoDigits(album_ + 1) + " de " + twoDigits(total)).c_str());
    ImGui::EndGroup();
}

void Notebook::board(const Context& context) {
    bookHeading(context.sources.heading, tabNames[tab_]);
    textEdit("##quadro-nova-anotacao", draft_, noteLimit, -FLT_MIN, 0.f, "Nova anotação");
    ImGui::SameLine();
    if (paperButton("Adicionar")) {
        addDraftNote();
        boardScroll_ = true;
    }
    syncCards();

    const float s = cardScale;
    const int count = static_cast<int>(cards_.size());
    // Altura da folha em unidades do quadro: o mínimo da janela ou o último cartão mais a margem.
    float sheetHeight = boardHeight;
    for (const auto& card : cards_) sheetHeight = std::max(sheetHeight, card.at.y + cardHeight + boardMargin);
    const float contentWidth = boardWidth * s;
    const float contentHeight = sheetHeight * s;

    ImGui::BeginChild("##quadro-tabuleiro", ImVec2(0.f, boardHeight));
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##quadro-area", ImVec2(contentWidth, contentHeight), ImGuiButtonFlags_MouseButtonLeft);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = ImGui::GetMousePos();
    const glm::vec2 pointer(mouse.x - origin.x, mouse.y - origin.y);

    // O último cartão sob o ponteiro é o de cima.
    int hover = -1;
    if (hovered) {
        for (int i = 0; i < count; ++i) {
            const glm::vec2 min = cards_[i].at * s;
            if (pointer.x >= min.x && pointer.x <= min.x + cardWidth * s && pointer.y >= min.y &&
                pointer.y <= min.y + cardHeight * s) {
                hover = i;
            }
        }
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

    const auto screen = [&origin](glm::vec2 point) { return ImVec2(origin.x + point.x, origin.y + point.y); };
    const glm::vec2 half(cardWidth * s / 2.f, cardHeight * s / 2.f);
    ImDrawList* list = ImGui::GetWindowDrawList();
    for (const auto& link : links_) {
        list->AddLine(screen(cards_[link.x].at * s + half), screen(cards_[link.y].at * s + half), sepia, 3.f);
    }
    for (int i = 0; i < count; ++i) {
        const Card& card = cards_[i];
        const glm::vec2 min = card.at * s;
        const ImVec2 a = screen(min);
        const ImVec2 b = screen(min + glm::vec2(cardWidth * s, cardHeight * s));
        list->AddRectFilled(a, b, i == selectedCard_ ? gold : cardPaper);
        list->AddRect(a, b, rule);
        const ImVec4 clip(a.x, a.y, b.x, b.y);
        list->AddText(ImGui::GetFont(), ImGui::GetFontSize() * s, ImVec2(a.x + 6.f * s, a.y + 6.f * s), charcoal,
                      card.text.c_str(), nullptr, (cardWidth - 12.f) * s, &clip);
        drawTape(list, ImVec2(a.x + cardWidth * s / 2.f - 37.f, a.y - 8.f), ImVec2(74.f, 20.f));
    }

    if (hover >= 0) {
        const std::string& text = cards_[hover].text;
        const float textHeight = ImGui::GetFont()
                                     ->CalcTextSizeA(ImGui::GetFontSize() * s, FLT_MAX, (cardWidth - 12.f) * s, text.c_str())
                                     .y;
        if (textHeight > cardHeight * s) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(488.f);
            ImGui::TextUnformatted(text.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }

    if (boardScroll_) {
        ImGui::SetScrollY(ImGui::GetScrollMaxY());
        boardScroll_ = false;
    }
    ImGui::EndChild();
}

void Notebook::map(const Context& context) {
    bookHeading(context.sources.heading, tabNames[tab_]);
    const auto& floors = context.sources.floors;
    if (floors.empty()) {
        mutedText("Sem planta.");
        return;
    }
    textEdit("##marca-anotacao", annotation_, annotationLimit, 320.f, 0.f,
             "Escreva uma anotação e clique na planta para marcar.");

    const int count = static_cast<int>(floors.size());
    ImGui::BeginChild("##planta", ImVec2(0.f, mapHeight), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##planta-area", ImVec2(planSpacing * static_cast<float>(count), mapHeight),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    const bool leftClick = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    const bool rightClick = ImGui::IsItemClicked(ImGuiMouseButton_Right);
    const ImVec2 mouse = ImGui::GetMousePos();
    const auto centreOf = [&origin](int index) {
        return ImVec2(origin.x + planFirstX + planSpacing * static_cast<float>(index), origin.y + planCentreY);
    };

    int hoverFloor = -1;
    if (hovered) {
        for (int i = 0; i < count; ++i) {
            const ImVec2 c = centreOf(i);
            if (mouse.x >= c.x - planHalfWidth && mouse.x <= c.x + planHalfWidth && mouse.y >= c.y - planHalfHeight &&
                mouse.y <= c.y + planHalfHeight) {
                hoverFloor = i;
            }
        }
    }
    if (hoverFloor >= 0) {
        const auto& plan = floors[hoverFloor];
        const ImVec2 c = centreOf(hoverFloor);
        if (plan.scale > 0.f && leftClick && !trimmed(annotation_).empty()) {
            pins_.push_back(Pin{glm::vec2(mouse.x - c.x, mouse.y - c.y) / plan.scale, std::string(trimmed(annotation_)),
                                hoverFloor});
        }
        if (plan.scale > 0.f && rightClick) {
            // Remove a marca mais recente do andar sob o clique.
            for (auto it = pins_.rbegin(); it != pins_.rend(); ++it) {
                if (it->floor != hoverFloor) continue;
                const glm::vec2 delta(c.x + it->at.x * plan.scale - mouse.x, c.y + it->at.y * plan.scale - mouse.y);
                if (delta.x * delta.x + delta.y * delta.y < pinRadius * pinRadius) {
                    pins_.erase(std::next(it).base());
                    break;
                }
            }
        }
    }

    ImDrawList* list = ImGui::GetWindowDrawList();
    for (int i = 0; i < count; ++i) {
        const ImVec2 c = centreOf(i);
        const auto& plan = floors[i];
        list->AddRectFilled(offset(c, -planHalfWidth, -planHalfHeight), offset(c, planHalfWidth, planHalfHeight), photoPaper);
        list->AddRect(offset(c, -planHalfWidth - 8.f, -planHalfHeight - 8.f), offset(c, planHalfWidth + 8.f, planHalfHeight + 8.f),
                      sepia);
        drawFloor(list, c, plan);
        list->AddText(offset(c, -planHalfWidth, planHalfHeight + 12.f), charcoal, plan.title.c_str());
        for (const auto& pin : pins_) {
            if (pin.floor != i) continue;
            const ImVec2 p = planPoint(c, pin.at, plan.scale);
            list->AddCircleFilled(p, 4.f, charcoal);
            const ImVec2 size = ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, pinLabelWidth, pin.text.c_str());
            const float top = std::max(c.y - planHalfHeight, std::min(p.y - size.y / 2.f, c.y + planHalfHeight - size.y));
            list->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(p.x + 8.f, top), charcoal, pin.text.c_str(), nullptr,
                          pinLabelWidth);
        }
    }
    ImGui::EndChild();
}

void Notebook::recordings(const Context& context) {
    const auto& tapes = context.sources.tapes;
    if (tapes.empty()) {
        mutedText("Arquive uma gravação para ouvi-la aqui.");
        return;
    }
    const int total = static_cast<int>(tapes.size());

    ImGui::BeginChild("##fitas", ImVec2(420.f, 420.f));
    for (int i = 0; i < total; ++i) {
        ImGui::PushID(i);
        const std::string label = tapes[i].title + " / " + fixed1(tapes[i].duration) + " s";
        if (ImGui::Selectable(label.c_str(), context.sources.playingTape == i)) {
            context.audio.ui("tape_play");
            if (context.sources.playTape) context.sources.playTape(i);
        }
        ImGui::PopID();
    }
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginGroup();
    const int playing = context.sources.playingTape;
    if (playing >= 0 && playing < total) {
        const auto& tape = tapes[playing];
        mutedText("REPRODUÇÃO");
        ImGui::TextUnformatted(tape.title.c_str());
        float fraction = 0.f;
        if (tape.duration > 0.0) {
            fraction = std::clamp(static_cast<float>(context.sources.tapeTime / tape.duration), 0.f, 1.f);
        }
        const std::string overlay = fixed1(context.sources.tapeTime) + " / " + fixed1(tape.duration) + " s";
        ImGui::ProgressBar(fraction, ImVec2(360.f, 0.f), overlay.c_str());
        if (paperButton("Parar") && context.sources.playTape) context.sources.playTape(-1);
    } else {
        mutedText(("Gravações arquivadas: " + twoDigits(total)).c_str());
    }
    ImGui::EndGroup();
}

void Notebook::draw(const Sources& sources, Renderer& renderer, Audio& audio) {
    if (!visible_) {
        selectPending_ = false;
        return;
    }
    const Context context{sources, renderer, audio};
    PaperStyle style;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(.5f, .5f));
    const ImVec2 screen = ImGui::GetMainViewport()->WorkSize;
    ImGui::SetNextWindowSize(ImVec2(std::min(1240.f, screen.x - 40.f), std::min(800.f, screen.y - 40.f)), ImGuiCond_Appearing);
    const bool open = ImGui::Begin("Caderno###venn_notebook", &visible_,
                                   ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    if (open) {
        if (ImGui::BeginTabBar("abas-do-caderno")) {
            const int wanted = tab_; // A aba ainda visível escreve em tab_ antes de a pedida ser desenhada.
            for (int i = 0; i < tabCount; ++i) {
                const ImGuiTabItemFlags flags =
                    selectPending_ && i == wanted ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
                if (ImGui::BeginTabItem(tabNames[i], nullptr, flags)) {
                    tab_ = i;
                    mutedText(i == mapTab ? padHint(tabHints[i], "{LT} sobre a marca para remover.") : tabHints[i]);
                    switch (i) {
                    case 0: caseNotes(context); break;
                    case 1: entries(context, Kind::Evidence); break;
                    case 2: entries(context, Kind::Testimony); break;
                    case 3: board(context); break;
                    case 4: map(context); break;
                    case 5: album(context); break;
                    case 6: entries(context, Kind::Sample); break;
                    default: recordings(context); break;
                    }
                    ImGui::EndTabItem();
                }
            }
            ImGui::EndTabBar();
        }
        mutedText(sources.clock.c_str());
    }
    ImGui::End();
    editing_ = ImGui::GetIO().WantTextInput;
    selectPending_ = false;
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
