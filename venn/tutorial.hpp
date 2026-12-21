#pragma once

#include "occurrence.hpp"
#include <SDL3/SDL_scancode.h>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>

namespace venn {

// Lições contextuais, modo de dificuldade, rota guiada e política de HUD.
// Não conhece Case: o integrador preenche Context a cada quadro, chama observe()
// e desenha com draw()/drawModes(). Textos e passos da rota vêm do chamador.
class Tutorial {
public:
    // A ordem define a prioridade das lições e faz parte do formato do save.
    enum class Lesson : int {
        SelfRescue = 0, Rubble, Critical, SetDown, Clinic, Defeat,
        Departure, Home, Corpse, Probe, Net, Seal, Hammer,
        Count, None = -1
    };

    // Ações compostas. Os bits 16..20 são gravados em concluídas.
    enum class Action : std::uint32_t {
        CorpseLift = 1u << 16u,
        CorpseMembrane = 1u << 17u,
        HomeRest = 1u << 18u,
        HomeClinic = 1u << 19u,
        HomeKit = 1u << 20u
    };

    // Passo da rota guiada. Os textos devem viver enquanto o Tutorial existir.
    struct RouteStep {
        std::string_view prompt;
        std::string_view keys;
    };

    static constexpr int lessonCount = static_cast<int>(Lesson::Count);
    static constexpr int modeCount = 4;

    // Sinais do estado do campo lidos a cada quadro. Cada flag já vem combinada
    // com a regra do caso, exatamente como o C# a calcula.
    struct Context {
        bool checking = false;              // verificação automática em curso: nada é registrado
        bool guideContext = true;           // página de guia/caderno, não menus de carregamento
        bool inField = false;               // página de campo
        bool fieldFocused = false;          // campo com foco do cursor
        bool cursorLocked = false;
        bool capturing = false;
        bool pageClinic = false;            // página da clínica do equipamento
        bool pageKit = false;               // página do kit

        // Bloqueios de campo (ContextualFieldUnobstructed)
        bool cabin = false;
        bool aiming = false;
        bool photo = false;
        bool peeking = false;
        bool seated = false;
        bool probing = false;
        bool handsOccupied = false;         // P03HandsOccupied
        bool usingInstrument = false;
        bool placing = false;
        bool watching = false;
        bool cameraPreview = false;         // prévia da câmera habilitada
        bool cameraPreviewZoomed = false;   // prévia ampliada: cartão da rota fica menor

        // Rota guiada. openingRoutePending: rota ainda não concluída.
        // openingStep: índice em route_, -1 fora da rota. routeOverride substitui o texto do passo
        // quando o estado do caso muda a fala (ex.: falha ao finalizar).
        bool openingRoutePending = false;
        int openingStep = -1;
        const RouteStep* routeOverride = nullptr;

        // Personagem principal
        bool away = false;                  // P06Away: fora do campo, em casa
        bool baneActive = false;            // P06Active
        bool baneBuried = false;            // p06Bane.buried
        bool baneBusy = false;              // P06BaneBusy
        bool carrying = false;              // P06Carrying
        bool caseBusy = false;              // P06CaseBusy
        bool wounded = false;               // s.wounds > 0
        bool canDepart = false;             // P06DepartureAvailable
        bool corpseResting = false;         // s.killed && P03CorpseResting && CreatureHit
        bool hammerEquipped = false;        // HammerEquipped && kit.hammer
        bool hammerCut = false;             // ContextualHammerCutInFocus
        bool canProbe = false;              // CanProbe
        bool hammerDiscount = false;        // ContextualDiscountApplies (troca a frase do Martelo)

        // Morador no campo (P06SharedFieldResident)
        bool victimInField = false;
        bool victimBuried = false;
        bool victimDead = false;
        bool victimCritical = false;
        bool victimSheltered = false;       // P06ResidentSheltered
    };

    Difficulty difficulty = Difficulty::Normal;
    bool easyTips = true;                   // "Instruções na Fácil": preferência do jogador, não vai no save
    bool promptsSetting = true;             // indicações de interação
    bool noticesSetting = true;             // avisos de campo

    // Guarda a rota e o título do cartão. Ambos devem viver enquanto o Tutorial existir.
    void setRoute(std::string_view title, std::span<const RouteStep> route);

    // Nova ocorrência: dificuldade volta a Normal, progresso contextual zera e as dicas
    // são desarmadas. easyTips e as preferências de HUD não mudam.
    void beginNew();

    // Só F2: pede o pulo da rota quando ela está aberta. Retorna true se consumiu a tecla.
    bool key(SDL_Scancode scancode);

    // Retorna true uma vez após key() aceitar F2. O chamador então encerra a rota e salva.
    bool takeSkip();

    // Muda a dificuldade em ciclo. O chamador toca "ui_move". As setas esquerda/direita
    // na página de guia chamam esta função.
    void cycleMode(int delta);

    // Desenha a linha "Dificuldade" (botões "<", nome do modo e ">") e, se threatActive,
    // a descrição do modo. Clique nos botões muda o modo. Retorna true se mudou.
    bool drawModes(ImDrawList& list, ImVec2 origin, ImVec2 size, bool threatActive);

    // Memoriza o contexto e avança o tutorial contextual. dt é o tempo de jogo do quadro
    // (zero com o jogo pausado). Deve ser chamado uma vez por quadro, antes de complete*.
    void observe(const Context& context, float dt);

    // Conclusões. Usam o Context do último observe(). Não fazem nada se o tutorial estiver
    // desligado (checking, ou dificuldade sem dicas).
    //   complete(Lesson::Hammer): quando o golpe abrir recorte novo (contagem de furos maior,
    //     parede não colapsada); o chamador calcula isso antes.
    //   complete(Lesson::SelfRescue/Rubble/Critical/SetDown/Departure/Clinic) nos pontos da regra.
    void complete(Lesson lesson);
    // Ações compostas de cadáver e casa: quando as ações do grupo estiverem todas concluídas,
    // a lição correspondente (Corpse ou Home) é concluída.
    void completeAction(Action action);
    // Sonda, rede e vedação: cutInFocus é ContextualHammerCutInFocus() no momento da ação.
    void completeCut(Lesson lesson, bool cutInFocus);
    // Pendência de Defeat. Ao limpar, use setPending(Lesson::Defeat, false).
    void setPending(Lesson lesson, bool pending);

    // Janela de dicas de 12 s. fieldEntered() arma só se ainda estiver desarmada e deve ser
    // chamado ao entrar no campo fora da cabine. armHints() e disarmHints() forçam o estado.
    void fieldEntered();
    void armHints();
    void disarmHints();

    // Indicações de interação, conforme a regra de janela e as configurações.
    // sinceSeen: tempo desde a última dica vista. Sempre falso em Extrema.
    bool promptsVisible(bool hasAction, bool seatedOrProbing, bool toolEquipped, float sinceSeen) const;

    // Dicas por dificuldade. Extrema oculta prompts e avisos de campo.
    bool showPrompts() const;
    bool showNotices(bool onField) const;

    // Cartão contextual e cartão da rota guiada, dentro de origin/size (referência 1600x900).
    void draw(ImDrawList& list, ImVec2 origin, ImVec2 size) const;

    // Chaves do save: "dificuldade", "ofertadas", "concluidas", "pendentes". load() ignora
    // chaves ausentes ou fora do formato e desarma a janela de dicas.
    void save(nlohmann::json& json) const;
    void load(const nlohmann::json& json);

    static const char* modeName(Difficulty mode);
    static const char* modeHelp(Difficulty mode);

private:
    static constexpr float hesitation = 2.25f;  // segundos antes de revelar a tecla (Normal)
    static constexpr float readTime = .75f;     // leitura para marcar a lição como oferecida
    static constexpr float turnTime = 5.f;      // duração de um turno legível

    bool contextualEnabled() const;
    float contextualDelay() const;
    bool routeOpen() const;
    bool guideVisible() const;
    const RouteStep* currentStep() const;
    const char* contextualKey() const;
    void resetTransient();
    std::uint32_t relevantLessons(const Context& context) const;
    static bool fieldUnobstructed(const Context& context);
    void advanceContextual(std::uint32_t relevant, float realSeconds, std::uint32_t suspended);

    void paintContextual(ImDrawList& list, ImVec2 origin, float scale) const;
    void paintGuide(ImDrawList& list, ImVec2 origin, float scale) const;

    std::string_view title_;
    std::span<const RouteStep> route_;
    Context last_;
    Difficulty syncedDifficulty_ = Difficulty::Normal;

    std::uint32_t offered_ = 0;
    std::uint32_t completed_ = 0;
    std::uint32_t pending_ = 0;
    std::uint32_t relevantMask_ = 0;
    std::array<float, lessonCount> exposure_{};
    Lesson selected_ = Lesson::None;
    bool contextualVisible_ = false;
    bool contextualAdvancing_ = false;

    bool skipPending_ = false;
    float now_ = 0.f;                                               // tempo de jogo acumulado
    float tutorialStart_ = std::numeric_limits<float>::infinity();  // +inf: janela desarmada
};

} // namespace venn
