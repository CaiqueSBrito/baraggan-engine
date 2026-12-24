#include "tutorial.hpp"
#include "gamepad.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <limits>

namespace venn {
namespace {

using Lesson = Tutorial::Lesson;
using Action = Tutorial::Action;

constexpr int lessonCount = Tutorial::lessonCount;
constexpr float designWidth = 1600.f;
constexpr float designHeight = 900.f;
constexpr float promptWindow = 12.f;    // segundos de dica após armar
constexpr float promptSeenHold = .3f;   // segundos após uma dica vista

// Cores e sombra do case_ui.cpp (ink, muted, amber, hudInk, hudAmber, sombra de hudText).
constexpr ImU32 inkColor = IM_COL32(237, 230, 214, 255);
constexpr ImU32 mutedColor = IM_COL32(186, 191, 181, 255);
constexpr ImU32 amberColor = IM_COL32(245, 194, 122, 255);
constexpr ImU32 shadowColor = IM_COL32(5, 7, 7, 250);
constexpr ImU32 charcoal = IM_COL32(8, 16, 23, 240);
constexpr ImU32 fineLine = IM_COL32(232, 222, 199, 56);

constexpr int lessonIndex(Lesson lesson) { return static_cast<int>(lesson); }

constexpr std::uint32_t lessonBit(Lesson lesson) {
    return lesson == Lesson::None ? 0u : 1u << static_cast<unsigned>(lessonIndex(lesson));
}

constexpr std::uint32_t lessonsMask = (1u << static_cast<unsigned>(lessonCount)) - 1u;
constexpr std::uint32_t actionsMask = 0x1Fu << 16u;
constexpr std::uint32_t validMask = lessonsMask | actionsMask;
constexpr std::uint32_t emergencyMask = (lessonBit(Lesson::Defeat) << 1u) - 1u;
constexpr std::uint32_t corpseActions = static_cast<std::uint32_t>(Action::CorpseLift) |
                                        static_cast<std::uint32_t>(Action::CorpseMembrane);
constexpr std::uint32_t homeActions = static_cast<std::uint32_t>(Action::HomeRest) |
                                      static_cast<std::uint32_t>(Action::HomeClinic) |
                                      static_cast<std::uint32_t>(Action::HomeKit);

struct LessonText {
    const char* key;
    const char* phrase;
};

// Mesma ordem de Tutorial::Lesson. Teclas exibidas seguem o mapa de controles nativo.
constexpr LessonText lessonTexts[] = {
    {"Segure E", "Preciso continuar cavando para sair dos escombros."},
    {"Segure E", "Preciso retirar a vítima dos escombros. Depois ainda falta socorrê-la."},
    {"Segure E · Shift+E · Shift+G", "Preciso de tempo para socorrer. Também posso carregar a vítima e acomodá-la."},
    {"Shift+G", "Posso acomodar a vítima agora."},
    {"Tab → I", "Posso examinar e tratar o ferimento na clínica do equipamento."},
    {nullptr, "Dois dias se passaram. A ocorrência continua."},
    {"F7", "Posso sair da propriedade e voltar depois. A ocorrência continua sem mim."},
    {"X · I · Tab", "Em casa, posso repousar, ir à clínica ou abrir o equipamento."},
    {"Shift+E · G", "Posso levantar o cadáver ou remover uma membrana em área abrigada."},
    {"C", "Posso passar a sonda pelo recorte."},
    {"T", "Posso armar ou recolher a rede no recorte."},
    {"Z", "Posso vedar ou reabrir o recorte."},
    {"Botão esquerdo", "Um golpe na parede abre um recorte."},
};
static_assert(std::size(lessonTexts) == static_cast<std::size_t>(lessonCount));

constexpr const char* hammerDiscountText =
    "Um golpe na parede abre um recorte. Danos à casa descontam 10% uma só vez de um contrato válido.";

constexpr const char* modeNames[] = {"Fácil", "Normal", "Difícil", "Extrema"};
constexpr const char* modeHelps[] = {
    "Instruções de campo. A criatura não foge nem derrota Bane.",
    "Primeira noite guiada. A criatura não foge nem derrota Bane.",
    "Fuga e mortes possíveis. A recuperação de Bane leva dois dias.",
    "Sem avisos de campo. Fuga e mortes possíveis.",
};

constexpr const char* skipLabel = "F2 · Pular instruções e salvar";

Difficulty cycled(Difficulty mode, int delta) {
    const int count = Tutorial::modeCount;
    return static_cast<Difficulty>((static_cast<int>(mode) + delta + count) % count);
}

struct Frame {
    ImVec2 origin;
    float scale;
};

// Centraliza a referência de 1600x900 na área dada, sem distorção.
Frame frameFor(ImVec2 origin, ImVec2 size) {
    const float scale = std::min(size.x / designWidth, size.y / designHeight);
    return {{origin.x + (size.x - designWidth * scale) * .5f, origin.y + (size.y - designHeight * scale) * .5f},
            scale};
}

struct Canvas {
    ImDrawList& list;
    Frame frame;

    ImVec2 at(float x, float y) const {
        return {frame.origin.x + x * frame.scale, frame.origin.y + y * frame.scale};
    }

    void fill(float x, float y, float width, float height, ImU32 color) const {
        list.AddRectFilled(at(x, y), at(x + width, y + height), color);
    }

    void outline(float x, float y, float width, float height, ImU32 color) const {
        list.AddRect(at(x, y), at(x + width, y + height), color, 0.f, 0, std::max(1.f, frame.scale));
    }

    // Texto com sombra deslocada de um pixel, no estilo de hudText do case_ui.cpp.
    void text(float x, float y, float width, float size, ImU32 color, std::string_view value) const {
        if (value.empty()) return;
        const ImVec2 pos = at(x, y);
        const float fontSize = size * frame.scale;
        const float wrap = width * frame.scale;
        const char* begin = value.data();
        const char* end = begin + value.size();
        list.AddText(ImGui::GetFont(), fontSize, {pos.x + frame.scale, pos.y + frame.scale}, shadowColor,
                     begin, end, wrap);
        list.AddText(ImGui::GetFont(), fontSize, pos, color, begin, end, wrap);
    }

    // Altura, em referência, de um texto quebrado na largura dada.
    float height(float size, float width, std::string_view value) const {
        if (value.empty()) return 0.f;
        const ImVec2 box = ImGui::GetFont()->CalcTextSizeA(size * frame.scale, std::numeric_limits<float>::max(),
                                                           width * frame.scale, value.data(),
                                                           value.data() + value.size());
        return box.y / frame.scale;
    }
};

} // namespace

void Tutorial::setRoute(std::string_view title, std::span<const RouteStep> route) {
    title_ = title;
    route_ = route;
}

void Tutorial::beginNew() {
    difficulty = Difficulty::Normal;
    offered_ = 0;
    completed_ = 0;
    pending_ = 0;
    resetTransient();
    syncedDifficulty_ = difficulty;
    skipPending_ = false;
    disarmHints();
}

bool Tutorial::key(SDL_Scancode scancode) {
    if (scancode != SDL_SCANCODE_F2 || !routeOpen()) return false;
    skipPending_ = true;
    return true;
}

bool Tutorial::takeSkip() {
    const bool taken = skipPending_;
    skipPending_ = false;
    return taken;
}

void Tutorial::cycleMode(int delta) { difficulty = cycled(difficulty, delta); }

bool Tutorial::drawModes(ImDrawList& list, ImVec2 origin, ImVec2 size, bool threatActive) {
    const Canvas canvas{list, frameFor(origin, size)};
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);

    // Botões "<", nome do modo e ">", nas coordenadas de referência do guia.
    constexpr float buttonX[] = {386.f, 452.f, 669.f};
    constexpr float buttonWidth[] = {65.f, 216.f, 65.f};
    constexpr int buttonDelta[] = {-1, 1, 1};
    constexpr float buttonY = 670.f;
    constexpr float buttonHeight = 50.f;

    bool changed = false;
    const auto inside = [&](int i) {
        const ImVec2 min = canvas.at(buttonX[i], buttonY);
        const ImVec2 max = canvas.at(buttonX[i] + buttonWidth[i], buttonY + buttonHeight);
        return mouse.x >= min.x && mouse.x <= max.x && mouse.y >= min.y && mouse.y <= max.y;
    };
    for (int i = 0; i < 3; ++i) {
        if (clicked && inside(i)) {
            cycleMode(buttonDelta[i]);
            changed = true;
        }
    }

    canvas.text(140, 666, 240, 22, inkColor, "Dificuldade");
    for (int i = 0; i < 3; ++i) {
        const bool hot = inside(i);
        if (hot) canvas.fill(buttonX[i], buttonY, buttonWidth[i], buttonHeight, charcoal);
        canvas.outline(buttonX[i], buttonY, buttonWidth[i], buttonHeight, hot ? amberColor : fineLine);
        const char* label = i == 0 ? "<" : i == 1 ? modeName(difficulty) : ">";
        canvas.text(buttonX[i] + 14, buttonY + 12, buttonWidth[i] - 28, 24, hot ? amberColor : inkColor, label);
    }

    if (threatActive) canvas.text(140, 725, 1290, 23, mutedColor, modeHelp(difficulty));
    return changed;
}

void Tutorial::observe(const Context& context, float dt) {
    last_ = context;
    if (difficulty != syncedDifficulty_) {
        syncedDifficulty_ = difficulty;
        resetTransient();
    }
    now_ += dt;
    contextualVisible_ = false;
    if (!contextualEnabled()) {
        contextualAdvancing_ = false;
        return;
    }

    if (context.baneActive && context.pageClinic && context.wounded) complete(Lesson::Clinic);
    if (context.away && (context.pageClinic || context.pageKit))
        completeAction(context.pageClinic ? Action::HomeClinic : Action::HomeKit);

    const bool focusOk = context.inField && context.fieldFocused && context.cursorLocked && !context.capturing;
    const bool stateOk = context.away || (context.baneActive && context.baneBuried) || fieldUnobstructed(context);
    if (!focusOk || !stateOk) {
        contextualAdvancing_ = false;
        return;
    }

    std::uint32_t relevant = relevantLessons(context);
    std::uint32_t suspended = 0;
    // O bloqueio de mãos não encerra lições ainda pertinentes após a emergência.
    if (context.baneActive && !context.away && (context.baneBusy || context.caseBusy || context.carrying)) {
        suspended = relevantMask_ & ~relevant;
        relevant |= suspended;
    }
    advanceContextual(relevant, contextualAdvancing_ ? dt : 0.f, suspended);
    contextualAdvancing_ = true;
}

void Tutorial::complete(Lesson lesson) {
    if (contextualEnabled()) completed_ |= lessonBit(lesson);
}

void Tutorial::completeAction(Action action) {
    if (!contextualEnabled()) return;
    completed_ |= static_cast<std::uint32_t>(action);
    switch (action) {
    case Action::CorpseLift:
    case Action::CorpseMembrane:
        if ((completed_ & corpseActions) == corpseActions) complete(Lesson::Corpse);
        break;
    case Action::HomeRest:
    case Action::HomeClinic:
    case Action::HomeKit:
        if ((completed_ & homeActions) == homeActions) complete(Lesson::Home);
        break;
    }
}

void Tutorial::completeCut(Lesson lesson, bool cutInFocus) {
    if (contextualEnabled() && cutInFocus) complete(lesson);
}

void Tutorial::setPending(Lesson lesson, bool pending) {
    if (!pending) {
        pending_ &= ~lessonBit(lesson);
        return;
    }
    if (contextualEnabled()) pending_ |= lessonBit(lesson);
}

void Tutorial::fieldEntered() {
    if (std::isinf(tutorialStart_)) tutorialStart_ = now_;
}

void Tutorial::armHints() { tutorialStart_ = now_; }

void Tutorial::disarmHints() { tutorialStart_ = std::numeric_limits<float>::infinity(); }

bool Tutorial::promptsVisible(bool hasAction, bool seatedOrProbing, bool toolEquipped, float sinceSeen) const {
    // Com a janela desarmada (+inf), now_ - tutorialStart_ é -inf, e a janela permanece aberta,
    // igual ao C# (Time.time - tutorialStart < 12).
    const bool window = now_ - tutorialStart_ < promptWindow;
    return showPrompts() &&
           (hasAction || window || sinceSeen < promptSeenHold || seatedOrProbing || toolEquipped);
}

bool Tutorial::showPrompts() const {
    return promptsSetting && difficulty != Difficulty::Extreme;
}

bool Tutorial::showNotices(bool onField) const {
    return !onField || (noticesSetting && difficulty != Difficulty::Extreme);
}

void Tutorial::draw(ImDrawList& list, ImVec2 origin, ImVec2 size) const {
    const Frame frame = frameFor(origin, size);
    if (contextualVisible_ && contextualEnabled()) paintContextual(list, frame.origin, frame.scale);
    paintGuide(list, frame.origin, frame.scale);
}

void Tutorial::save(nlohmann::json& json) const {
    json["dificuldade"] = static_cast<int>(difficulty);
    json["ofertadas"] = offered_;
    json["concluidas"] = completed_;
    json["pendentes"] = pending_;
}

void Tutorial::load(const nlohmann::json& json) {
    if (!json.is_object()) return;

    if (const auto it = json.find("dificuldade"); it != json.end() && it->is_number_integer()) {
        const int value = it->get<int>();
        if (value >= 0 && value < modeCount) difficulty = static_cast<Difficulty>(value);
    }

    const auto readMask = [&json](const char* key, std::uint32_t& target) {
        const auto it = json.find(key);
        if (it == json.end() || !it->is_number_unsigned()) return;
        const std::uint64_t value = it->get<std::uint64_t>();
        if (value <= std::numeric_limits<std::uint32_t>::max())
            target = static_cast<std::uint32_t>(value) & validMask;
    };
    readMask("ofertadas", offered_);
    readMask("concluidas", completed_);
    readMask("pendentes", pending_);

    syncedDifficulty_ = difficulty;
    resetTransient();
    disarmHints();
}

const char* Tutorial::modeName(Difficulty mode) { return modeNames[static_cast<std::size_t>(mode)]; }

const char* Tutorial::modeHelp(Difficulty mode) { return modeHelps[static_cast<std::size_t>(mode)]; }

bool Tutorial::contextualEnabled() const {
    return !last_.checking &&
           (difficulty == Difficulty::Normal || (difficulty == Difficulty::Easy && easyTips));
}

float Tutorial::contextualDelay() const {
    return difficulty == Difficulty::Easy ? 0.f : hesitation;
}

bool Tutorial::routeOpen() const {
    return last_.openingRoutePending && difficulty < Difficulty::Hard && last_.openingStep >= 0 &&
           static_cast<std::size_t>(last_.openingStep) < route_.size();
}

// Mesmo critério de ShowOpeningGuide: Fácil só mostra o guia com as dicas ligadas.
bool Tutorial::guideVisible() const {
    return last_.guideContext && routeOpen() && (difficulty != Difficulty::Easy || easyTips);
}

const Tutorial::RouteStep* Tutorial::currentStep() const {
    if (!routeOpen()) return nullptr;
    if (last_.routeOverride) return last_.routeOverride;
    return &route_[static_cast<std::size_t>(last_.openingStep)];
}

const char* Tutorial::contextualKey() const {
    if (!contextualVisible_) return nullptr;
    const int index = lessonIndex(selected_);
    if (exposure_[index] < contextualDelay()) return nullptr;
    return lessonTexts[index].key;
}

void Tutorial::resetTransient() {
    relevantMask_ = 0;
    exposure_.fill(0.f);
    selected_ = Lesson::None;
    contextualVisible_ = false;
    contextualAdvancing_ = false;
}

std::uint32_t Tutorial::relevantLessons(const Context& c) const {
    if (c.away) return lessonBit(Lesson::Home) | (pending_ & lessonBit(Lesson::Defeat));
    if (c.baneActive && c.baneBuried) return lessonBit(Lesson::SelfRescue);

    std::uint32_t relevant = 0;
    if (c.baneActive) {
        if (c.carrying) return lessonBit(Lesson::SetDown);
        if (c.victimInField) {
            if (c.victimBuried && !c.victimDead) relevant |= lessonBit(Lesson::Rubble);
            else if (c.victimCritical && !c.victimSheltered) relevant |= lessonBit(Lesson::Critical);
        }
        if (c.baneBusy || c.caseBusy) return relevant;
        if (c.wounded) relevant |= lessonBit(Lesson::Clinic);
        if (c.canDepart) relevant |= lessonBit(Lesson::Departure);
        if (c.corpseResting) relevant |= lessonBit(Lesson::Corpse);
    }
    if (c.hammerEquipped) relevant |= lessonBit(Lesson::Hammer);
    if (c.hammerCut) {
        relevant |= lessonBit(Lesson::Seal);
        if (c.canProbe) relevant |= lessonBit(Lesson::Probe) | lessonBit(Lesson::Net);
    }
    return relevant;
}

bool Tutorial::fieldUnobstructed(const Context& c) {
    return !c.cabin && !c.aiming && !c.photo && !c.peeking && !c.seated && !c.probing &&
           !c.handsOccupied && !c.usingInstrument && !c.placing && !c.watching && !c.cameraPreview;
}

void Tutorial::advanceContextual(std::uint32_t relevant, float realSeconds, std::uint32_t suspended) {
    const Lesson previous = selected_;
    Lesson next = Lesson::None;
    Lesson retained = Lesson::None;
    const float delay = contextualDelay();
    std::uint32_t waiting = 0;

    // Um turno legível basta para passar a vez. Só uma urgência nova interrompe um turno em curso.
    // A suspensão por interface não entra aqui e não consome tempo nem descarta o turno.
    for (int i = 0; i < lessonCount; ++i) {
        const std::uint32_t bit = 1u << static_cast<unsigned>(i);
        if ((relevant & bit) == 0 || (completed_ & bit) != 0) {
            exposure_[i] = 0.f;
            relevant &= ~bit;
            continue;
        }
        if ((offered_ & bit & ~relevantMask_) != 0) {
            relevant &= ~bit;
            continue;
        }
        if ((suspended & bit) != 0) continue;
        if (retained == Lesson::None) retained = static_cast<Lesson>(i);
        if (exposure_[i] < delay + turnTime) {
            if (waiting == 0) next = static_cast<Lesson>(i);
            waiting |= bit;
        }
    }
    relevantMask_ = relevant;

    const std::uint32_t current = lessonBit(previous);
    const bool preempt = (waiting & emergencyMask) != 0 && lessonIndex(next) < lessonIndex(previous);
    if ((current & relevant & ~suspended) == 0 || (waiting != 0 && ((current & waiting) == 0 || preempt)))
        selected_ = waiting != 0 ? next : retained;

    contextualVisible_ = selected_ != Lesson::None;
    if (!contextualVisible_) return;

    const int index = lessonIndex(selected_);
    if (selected_ == previous) {
        // O intervalo anterior à revelação não conta como leitura da tecla.
        const float end = exposure_[index] < delay ? delay : delay + turnTime;
        exposure_[index] = std::min(end, exposure_[index] + realSeconds);
    }
    if (exposure_[index] >= delay + readTime) offered_ |= lessonBit(selected_);
}

void Tutorial::paintContextual(ImDrawList& list, ImVec2 origin, float scale) const {
    const Canvas canvas{list, {origin, scale}};
    const bool away = last_.away;
    const float x = away ? 790.f : 620.f;
    const float y = away ? 404.f : 218.f;
    const float width = away ? 714.f : 884.f;
    constexpr float height = 146.f;

    canvas.fill(x, y, width, height, charcoal);
    canvas.outline(x, y, width, height, fineLine);
    canvas.fill(x, y, 3.f, height, amberColor);

    const char* phrase = lessonTexts[lessonIndex(selected_)].phrase;
    if (selected_ == Lesson::Hammer && last_.hammerDiscount) phrase = hammerDiscountText;
    canvas.text(x + 20, y + 8, width - 40, 22, inkColor, phrase);
    if (const char* key = contextualKey()) canvas.text(x + 20, y + 101, width - 40, 19, amberColor, padKeys(key));
}

void Tutorial::paintGuide(ImDrawList& list, ImVec2 origin, float scale) const {
    if (!guideVisible()) return;
    const RouteStep* step = currentStep();
    const Canvas canvas{list, {origin, scale}};

    const bool field = last_.inField;
    const bool cameraPreview = field && last_.cameraPreview;
    const bool zoomed = cameraPreview && last_.cameraPreviewZoomed;
    // A prévia pequena e o painel contextual ocupam cantos separados da área de mira.
    const bool left = field && ((cameraPreview && !zoomed) || (contextualVisible_ && !last_.away));

    constexpr float inset = 18.f;
    const float width = zoomed ? 274.f : 382.f;
    const float inner = width - inset * 2.f;
    const float bodyHeight = canvas.height(25.f, inner, step->prompt);
    // Os passos são literais do caso, terminados em zero.
    const char* keys = padKeys(step->keys.data());
    const char* skipText = padHint(skipLabel, "{LB} · Pular instruções e salvar");
    const float keysHeight = canvas.height(18.f, inner, keys);
    const float skipHeight = canvas.height(17.f, inner, skipText);
    const float x = left ? 28.f : designWidth - width - 28.f;
    const float y = field ? 24.f : 234.f;
    const float height = 86.f + bodyHeight + keysHeight + skipHeight;

    canvas.fill(x, y, width, height, charcoal);
    canvas.outline(x, y, width, height, fineLine);
    canvas.fill(x + inset, y + 17.f, 28.f, 2.f, amberColor);
    canvas.text(x + inset + 39.f, y + 3.f, inner - 39.f, 18.f, amberColor, title_);
    canvas.text(x + inset, y + 44.f, inner, 25.f, inkColor, step->prompt);
    canvas.text(x + inset, y + 55.f + bodyHeight, inner, 18.f, amberColor, keys);

    const float skipY = y + 67.f + bodyHeight + keysHeight;
    canvas.fill(x + inset, skipY, inner, 1.f, fineLine);
    canvas.text(x + inset, skipY + 6.f, inner, 17.f, mutedColor, skipText);
}

} // namespace venn
