#pragma once
#include "utterance.hpp"
#include "../platform/pool_stats.hpp"
#include <glm/vec3.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string_view>

namespace venn {
struct Room;
class Acoustics;
// Motor, buzina, pneus e rádio do veículo, sintetizados. Volumes de 0 a 1; o estado padrão cala.
struct VehicleSound {
    glm::vec3 position{};
    float motorHz = 0, hornHz = 0;
    float motor = 0, skid = 0, radio = 0;
    bool horn = false, cabin = false;
    float opening = 0.f; // Porta próxima do ouvinte, de 0 a 1.
};
class Audio {
public:
    Audio();
    struct Prepare {};
    Audio(Prepare, const Audio& active);
    // Lê metadados de falas e efeitos sem saída de áudio.
    struct WithoutDevice {};
    Audio(WithoutDevice, const std::filesystem::path& package);
    void publishFrom(Audio& previous) noexcept;
    ~Audio();
    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;
    void update(glm::vec3 eye, glm::vec3 forward, float rain, bool muted, const VehicleSound& vehicle = {});
    void translate(glm::vec3 d);
    std::uint64_t thunder(float delay, float volume);
    void cancelThunder();
#ifdef VIGILIA_DEVELOPMENT
    struct ThunderStart { std::uint64_t serial, blockNS; int offset, frames, rate; };
    static bool thunderTraceEnabled();
    ThunderStart takeThunderStart();
#endif
    // Liga as fontes de som da casa e o caminho do som até o ouvinte.
    void setRoom(const Room& room, const Acoustics& acoustics);
    // Sons que a engine faz sem gravação, pelo lugar em `effectNames`.
    static constexpr std::array<std::string_view, 4> effectNames{"batida", "tiro", "desabamento", "estalo"};
    static int effectNamed(std::string_view name) { // -1: nenhum deles.
        const auto found = std::ranges::find(effectNames, name);
        return found == effectNames.end() ? -1 : int(found - effectNames.begin());
    }
    void effect(int kind, glm::vec3 position, float level = 1.f);
    void feedback(glm::vec3 position, float strength);
    // Duração da gravação de uma fala, ou 0 sem ela.
    float seconds(int actor, std::string_view text) const;
    // Segue a legenda da simulação; devolve a boca de quem fala neste instante.
    Utterance voice(int actor, glm::vec3 position, const char* text, float remaining);
    void cutVoice(int actor) const;
    void step(glm::vec3 foot, bool soft, float strength);
    // Passo ou arrasto de um corpo de `height` metros, com o material e o lado achados pelo contato e pela
    // normal do apoio. `loudness` vai de 0 a 1.
    void tread(glm::vec3 contact, glm::vec3 up, float loudness, float height);
    // Cabeça num vão fechado, como uma cabine ou escombros: soa pequena e quase seca.
    void setEnclosed(bool enclosed);
    bool play(std::string_view clip, glm::vec3 position, float level = .6f, float pitch = 1.f);
    bool ui(std::string_view clip, float level = .3f);
    bool has(std::string_view clip) const; // O pacote deste jogo tem o efeito. Sem catálogo, sempre verdadeiro.
    int loop(std::string_view clip, glm::vec3 position, bool spatial = true);
    bool setLoop(int id, float level, float pitch = 1.f, glm::vec3 position = {});
    void stopLoop(int id);
    struct Volumes { float master = 1.f, voice = 1.f, effects = 1.f, ambient = 1.f; };
    void setVolumes(Volumes volumes);
    void setPaused(bool paused);
    void reset();
    struct Pools { PoolStats shots, ui, loops, effects; };
    Pools poolStats() const;
    std::size_t ownedBytes() const;
private:
    struct State;
    State* state_ = nullptr;
};
} // namespace venn
