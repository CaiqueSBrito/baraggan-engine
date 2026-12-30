#pragma once

#include "../world/origin_frame.hpp"

#include "../world/placement.hpp"
#include "../render/tv_screen.hpp"
#include <functional>
#include <glm/glm.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
class Acoustics;
class Audio;
struct Exploration;
struct Room;
struct HeightGrid;
struct View;

// Onde fica o que o aparelho mostra, toca ou ouve: a tela, o alto-falante ou o microfone. O meio do modelo é outro lugar.
inline glm::vec3 centerOf(const DevicePlacement& one) {
    switch (one.kind) {
    case DeviceKind::Television: return tv::screen(one.position, one.yaw, one.scale, 0, false).center;
    case DeviceKind::Amplifier: return one.position + glm::vec3{0.f, .27f * one.scale.y, 0.f};
    case DeviceKind::Recorder: return one.position + glm::vec3{0.f, .03f * one.scale.y, 0.f};
    }
    return one.position;
}
// Do objeto `id`, com a base em `base`; nulo se ele não é um aparelho da casa.
inline std::optional<glm::vec3> centerOf(std::span<const DevicePlacement> all, std::string_view id, glm::vec3 base) {
    for (const DevicePlacement& one : all)
        if (one.id == id) return centerOf(one) + base - one.position;
    return std::nullopt;
}

// Eletrônicos domésticos da ocorrência: TVs, amplificadores com microfone e
// gravadores de fita. Opera sobre uma lista de aparelhos identificada por id.
// Zero aparelhos é válido. Não contém posições nem nomes de nenhuma casa.
class Devices {
public:
    static constexpr const char* portable = "__gravador_portatil__"; // O gravador que o jogador traz: fora da planta e sem modelo.
    static constexpr int channelCount = 3;
    static constexpr int dialCount = 5;
    static constexpr int maxTapeCues = 512;
    static constexpr int maxArchive = 32;
    static constexpr double maxTapeSeconds = 180.0;
    static constexpr double minTapeSeconds = 0.25;
    static constexpr int transportRates[4] = {1, 5, 10, 30};

    enum class CueKind : std::uint8_t {
        Footstep = 0, Breath, Creature, Television, Amplifier, Microphone, Voice, Impact, Door
    };

    struct Cue {
        double time = 0.0;          // Segundos desde o início da fita.
        CueKind kind = CueKind::Footstep;
        glm::vec3 position{};
        float strength = 0.0f;      // Amplitude normalizada [0,1].
        std::string label;          // Rótulo curto da fonte (até 48 bytes).
    };

    struct Tape {
        double duration = 0.0;      // Duração real gravada em segundos.
        double recordedAt = 0.0;    // Relógio da ocorrência, em segundos.
        std::vector<Cue> cues;
    };

    struct ChannelInfo {
        const char* label;
        const char* signal;
        const char* caption;
        bool program;
    };

    Devices();
    ~Devices();
    Devices(Devices&&) noexcept;
    Devices& operator=(Devices&&) noexcept;
    Devices(const Devices&) = delete;
    Devices& operator=(const Devices&) = delete;

    // Aparelhos da casa. Ids iguais preservam o estado; o que o jogador moveu fica onde está.
    void setDevices(const std::vector<DevicePlacement>& placements, bool includePortableRecorder, const OriginFrame& origin, const HeightGrid* grid);
    void translate(glm::vec3 d);
    std::size_t deviceCount(DeviceKind kind) const;
    // Primeiro aparelho fora das mãos cujo centro passa no teste; vazio se nenhum passar.
    std::string_view find(DeviceKind kind, const std::function<bool(glm::vec3)>& test) const;
    // Aparelho deste tipo nas mãos do jogador; vazio se nenhum.
    std::string_view carried(DeviceKind kind) const;
    // Tela, alto-falante ou microfone; a posição do objeto é a base do modelo.
    glm::vec3 center(std::string_view id) const;
    // Aparelhos da casa no lugar em que estão agora; o gravador portátil não tem modelo na cena.
    void placed(const std::function<void(const DevicePlacement&, bool carried)>& visit) const;
    void openPanelFor(std::string_view id, bool alone = false); // `alone`: os controles são só deste aparelho.

    // Qualquer aparelho pelo id. Falso ou vazio: ele não existe, ou não é do tipo que faz isso.
    bool on(std::string_view id) const;      // TV e caixa ligadas; gravador com a fita a correr.
    bool plugged(std::string_view id) const; // Na tomada; o gravador usa pilha.
    bool setOn(std::string_view id, bool on);
    bool take(std::string_view id);                 // Caixa ou gravador, com as mãos livres.
    void put(std::string_view id, glm::vec3 base);  // Apoiado aqui, fora das mãos.
    glm::vec3 base(std::string_view id) const;
    void select(std::string_view id);               // O transporte e o painel passam a ser deste.
    std::string_view tape(std::string_view id) const; // gravando, tocando, repetindo ou parada.
    std::size_t archived(std::string_view id) const;

    // Rede elétrica da casa; puxar a tomada é independente do disjuntor.
    void setMains(bool powered);

    void televisionScreens(std::vector<tv::Screen>& out) const;

    // Amplificadores. Só um cabe nas mãos.
    bool ampOn(std::string_view id) const;
    bool ampPlugged(std::string_view id) const;
    bool setAmpOn(std::string_view id, bool on);
    bool setAmpCarried(std::string_view id, bool carried);
    bool placeAmplifier(std::string_view id, glm::vec3 base);
    // Centros das caixas apoiadas, ligadas e com energia.
    void liveAmplifiers(std::vector<glm::vec3>& out) const;

    // Gravador que o jogador traz consigo; os gravadores da casa não mudam.
    bool recorderPlaced() const;            // apoiado no cenário
    void setRecorderCarried(bool carried);  // em mãos ou guardado; nos dois casos, fora do cenário

    // Transporte do gravador selecionado (também usado pelos atalhos 1..5 do painel).
    bool startRecording();
    bool startPlayback(bool repeat);
    bool toggleRepeat();
    void stopTransport();
    bool archiveCurrentTape();
    bool loadArchiveTape(int index);
    // Fitas arquivadas e transporte do gravador selecionado, para o caderno da ocorrência.
    struct ArchivedTape { double duration = 0.0; double recordedAt = 0.0; };
    std::vector<ArchivedTape> archivedTapes();
    // Devolve o índice da fita de arquivo no transporte (-1 quando é gravação nova)
    // e preenche playing/time; -2 quando não há gravador selecionado.
    int tapeInTransport(bool& playing, double& time);

    // Eventos do mundo filtrados por alcance/oclusão em cada gravador ativo.
    bool recordEvent(CueKind kind, glm::vec3 position, float strength, const char* label = nullptr);

    // Tick da simulação, uma vez por avanço do jogo. `elapsed`: segundos do jogo, para datar as fitas.
    void advance(const Acoustics& acoustics, const View& view, double elapsed, Audio& audio, float dt, bool mains);
    float feedback() const; // A força da microfonia que alguma fita tocou no último avanço.
    // Fecha o painel quando o jogador muda de contexto (cabine/caderno/ajuda).
    void setContext(bool inCab, bool notebook, bool help);

    // Interface ImGui e teclado. key() devolve true quando consumiu a tecla.
    void draw();
    bool key(int scancode);
    bool windowOpen() const;
    bool pointerOpen() const;
    void closePanel();
    const char* prompt() const;
    const char* controlsHelp() const;

    // Persistência opcional (chave "aparelhos"). Grava versão 2; lê versões 1 e 2.
    // A lista vem de setDevices: o save só traz o estado de cada aparelho e o lugar dos que foram movidos.
    nlohmann::json save(const OriginFrame& origin) const;
    void load(const nlohmann::json& data, const OriginFrame& origin, const HeightGrid* grid);
    // Interrompe todos os laços de rádio/microfonia antes de recarregar o estado.
    void stopAudio(Audio& audio);

private:
    void queueUi(const char* clip, float level);
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace venn
