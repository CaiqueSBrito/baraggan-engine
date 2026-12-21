#pragma once

#include "tv_screen.hpp"

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
class Audio;
struct Exploration;
struct GameState;
struct Room;
struct View;

// Tipos genéricos de aparelhos interativos da ocorrência.
enum class DeviceKind : std::uint8_t {
    Television = 0,
    Amplifier,
    Recorder
};

struct DevicePlacement {
    std::string id;
    DeviceKind kind = DeviceKind::Television;
    glm::vec3 position{};
    float yaw = 0.f;
    glm::vec3 scale{1.f};
};

// Eletrônicos domésticos da ocorrência: TVs, amplificadores com microfone e
// gravadores de fita. Opera sobre uma lista de aparelhos identificada por id.
// Zero aparelhos é válido. Não contém posições nem nomes de nenhuma casa.
class Devices {
public:
    static constexpr int channelCount = 3;
    static constexpr int dialCount = 5;
    static constexpr int maxTapeCues = 512;
    static constexpr int maxArchive = 32;
    static constexpr double maxTapeSeconds = 180.0;
    static constexpr double minTapeSeconds = 0.25;
    static constexpr int transportRates[4] = {1, 5, 10, 30};

    enum class CueKind : std::uint8_t {
        Footstep = 0, Breath, Parasite, Television, Amplifier, Microphone, Voice, Impact, Door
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

    void reset();

    // Configuração e consulta por objeto.
    void setDevices(const std::vector<DevicePlacement>& placements, bool includePortableRecorder = false);
    bool setDeviceTransform(std::string_view id, glm::vec3 position, float yaw, glm::vec3 scale = glm::vec3{1.f});
    std::size_t deviceCount() const;
    std::size_t deviceCount(DeviceKind kind) const;
    std::vector<DevicePlacement> devices() const;
    std::optional<DevicePlacement> device(std::string_view id) const;
    std::string nearestDevice(DeviceKind kind, glm::vec3 position, float maxDistance) const;
    void openPanelFor(std::string_view id);

    // Ponte da Etapa A para chamadores singulares (primeiro aparelho de cada tipo).
    void setFixtures(glm::vec3 television, glm::vec3 amplifier);
    glm::vec3 televisionPosition() const;
    glm::vec3 amplifierPosition() const;
    void setAmplifierPosition(glm::vec3 position);

    // Rede elétrica da casa; puxar a tomada é independente do disjuntor.
    void setMains(bool powered);
    bool mains() const;

    // TV por id.
    bool tvPowered(std::string_view id) const;
    int tvChannel(std::string_view id) const;
    int tvVolume(std::string_view id) const;
    bool tvProgramAudible(std::string_view id) const;
    bool setTvOn(std::string_view id, bool on);
    bool setTvPlugged(std::string_view id, bool plugged);
    bool setTvChannel(std::string_view id, int channel);
    bool setTvVolume(std::string_view id, int volume);
    bool setTvWhistle(std::string_view id, int whistle);
    std::optional<tv::Screen> televisionScreen(std::string_view id) const;
    std::vector<tv::Screen> televisionScreens() const;

    // TV (ponte para a primeira TV).
    bool tvOn() const;
    bool tvPlugged() const;
    bool tvPowered() const;
    int tvChannel() const;
    int tvVolume() const;      // 0..100 do programa, independente do apito.
    int tvWhistle() const;     // 0..100 do apito residual.
    void setTvOn(bool on);
    void setTvPlugged(bool plugged);
    void setTvChannel(int channel);
    void setTvVolume(int volume);
    void setTvWhistle(int whistle);
    void tvNextChannel();
    const ChannelInfo& channelInfo() const;
    bool tvProgramAudible() const;

    // Amplificador por id.
    bool ampOn(std::string_view id) const;
    bool ampPlugged(std::string_view id) const;
    bool ampCarried(std::string_view id) const;
    bool ampPowered(std::string_view id) const;
    float ampFeedback(std::string_view id) const;
    bool ampFeedbackActive(std::string_view id) const;
    bool setAmpOn(std::string_view id, bool on);
    bool setAmpPlugged(std::string_view id, bool plugged);
    bool setAmpCarried(std::string_view id, bool carried);
    bool setAmpPosition(std::string_view id, glm::vec3 position);

    // Amplificador (ponte para o primeiro amplificador).
    bool ampOn() const;
    bool ampPlugged() const;
    bool ampCarried() const;
    bool ampMic() const;
    int ampDistanceCm() const;
    int ampDial(int index) const;
    bool ampPowered() const;
    float ampFeedback() const;      // Nível atual [0,1].
    bool ampFeedbackActive() const; // Estado com histerese.
    void setAmpOn(bool on);
    void setAmpPlugged(bool plugged);
    void setAmpCarried(bool carried);
    void setAmpMic(bool mic);
    void setAmpDistanceCm(int cm);
    void setAmpDial(int index, int value);
    bool ampPoweredForCase() const; // Caixa pronta para operar na ocorrência.

    // Gravador por id.
    bool recorderCarried(std::string_view id) const;
    bool recorderPlaced(std::string_view id) const;
    glm::vec3 recorderPosition(std::string_view id) const;
    bool placeRecorder(std::string_view id, glm::vec3 position);
    bool recoverRecorder(std::string_view id);

    // Gravador e fitas (ponte para o primeiro gravador).
    bool recorderCarried() const;
    bool recorderPlaced() const;
    glm::vec3 recorderPosition() const;
    void setRecorderCarried(bool carried);
    void setRecorderPosition(glm::vec3 position);
    bool placeRecorder(glm::vec3 position);
    bool recoverRecorder();
    bool recording() const;
    bool playing() const;
    bool looping() const;
    int transportRate() const;
    double tapeTime() const;
    const Tape& tape() const;
    const std::vector<Tape>& archive() const;
    int selectedArchive() const;
    void selectArchive(int index);

    // Transporte (também usado pelos atalhos 1..5 do painel).
    bool startRecording();
    bool startPlayback(bool repeat);
    bool toggleRepeat();
    void stopTransport();
    bool archiveCurrentTape();
    bool loadArchiveTape(int index);
    bool eraseCurrentTape();

    // Eventos do mundo filtrados por alcance/oclusão em cada gravador ativo.
    bool recordEvent(CueKind kind, glm::vec3 position, float strength, const char* label = nullptr);
    float recordedFeedback() const;
    bool recordedFeedbackActive() const;

    // Tick da simulação. Deve ser chamado uma vez por avanço do Case.
    void advance(const Room& room, const View& view, GameState& state, Audio& audio, float dt, bool mains);
    // Fecha o painel quando o jogador muda de contexto (cabine/caderno/ajuda).
    void setContext(bool inCab, bool notebook, bool help);

    // Interface ImGui e teclado. key() devolve true quando consumiu a tecla.
    void draw();
    bool key(int scancode);
    bool windowOpen() const;
    bool pointerOpen() const;
    void openPanel();
    void openPanel(int tab);
    void closePanel();
    const char* prompt() const;
    const char* controlsHelp() const;

    // Persistência opcional (chave "aparelhos"). Grava versão 2; lê versões 1 e 2.
    nlohmann::json save() const;
    void load(const nlohmann::json& data);
    void adopt(Devices&& staged);
    // Interrompe todos os laços de rádio/microfonia antes de recarregar o estado.
    void stopAudio(Audio& audio);

private:
    void queueUi(const char* clip, float level);
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace venn
