#pragma once

#include "lights.hpp"
#include "mark.hpp"
#include <nlohmann/json.hpp>
#include <glm/vec3.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
// Tipos de valor e de pino do catálogo; `variavel` assume o tipo da variável escolhida no nó.
enum class PinType : std::uint8_t { Exec, Number, Bool, Text, Variable, Light, Asset, Npc, Lugar };

enum class LightAction : std::uint8_t { Off, On, Toggle };

class Navigator;
struct Systems;
// Leitura do estado de um NPC controlado, para desenho e fala.
struct NpcState {
    std::string id, pose, mood; // `mood` vazio: a expressão configurada no NPC.
    glm::vec3 feet{};
    float yaw = 0.f, speechRemaining = 0.f;
    static constexpr float defaultSpeed = 1.45f; // m/s ao andar.
    float poseSeconds = 0.f; // Negativo na pose inicial, em que o NPC já está quando a casa abre.
    std::optional<std::string> speech;
    bool walking = false;
    std::string gesture; // Vazio: o gesto configurado no NPC.
    int door = -1;       // Porta que ele está abrindo agora; -1: nenhuma.
    float rising{};      // Tempo que falta para levantar antes de andar.
    std::optional<int> voice;
    MarkList marks; // Começam com as da planta; `npc.marcar` e `npc.limpar_marcas` mudam.
    glm::vec3 push{}; // Golpe que derrubou o NPC, em N·s no mundo; zera quando a pose muda.
};

// Golpe no mundo para um NPC virado `yaw` radianos. `angle` é o giro a partir da frente dele: 0 empurra para a frente.
inline glm::vec3 kick(float yaw, float angle, float force) {
    const float a = yaw + angle;
    return {std::sin(a) * force, 0.f, std::cos(a) * force};
}

// Ações do jogo chamadas pela máquina; o chamador decide como aplicar luz e ligação.
struct Host {
    virtual void light(std::uint32_t light, LightAction action) = 0;
    virtual void connect(std::uint32_t target) = 0;
    // Suporte opcional: sem ele o nó de NPC para com erro claro.
    virtual std::optional<glm::vec3> player() { return std::nullopt; }
    virtual Navigator* navigator() { return nullptr; }
    virtual Systems* systems() { return nullptr; } // Sistemas da cena para os nós de nodes/; nulo: nenhum.
    virtual void door(int) {} // Porta que um NPC empurra neste passo.
    virtual bool npcBusy(std::string_view) { return false; }
    // Duração real da gravação de uma fala, ou a estimativa sem ela.
    virtual float speechSeconds(int, std::string_view, float estimate) { return estimate; }
    virtual ~Host() = default;
};

// Impressão do grafo: 16 dígitos hex de FNV-1a 64 sobre o JSON sem posições.
std::string graphFingerprint(const nlohmann::json& graph);

// Máquina de blueprints no formato 2: uma instância por vínculo, estado salvo por objeto.
class Machine {
public:
    static constexpr std::uint32_t kMaxSteps = 4096;
    static constexpr std::uint32_t kNoInstance = ~std::uint32_t{0};

    Machine();
    Machine(const nlohmann::json& data, std::span<const std::string> lights);
    ~Machine();
    Machine(Machine&&) noexcept;
    Machine& operator=(Machine&&) noexcept;
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;

    bool empty() const;
    std::size_t size() const;
    std::uint32_t find(std::string_view object) const;
    std::string_view object(std::uint32_t instance) const;
    bool playable(std::uint32_t instance) const;
    bool playable(std::string_view object) const;
    LightMask controlled() const;
    std::span<const NpcState> npcs() const;
    // Põe o NPC onde o corpo dele está. Só marca o NPC como controlado se o quadril mudou de fato.
    void lay(std::string_view npc, glm::vec3 feet);
    // Onde o primeiro erro do último avanço ou gatilho parou: nó vazio se não for conhecido.
    struct Halt { std::string graph, node, object; };
    const Halt& lastHalt() const;

    // Avança um quadro (tempo do jogo) e devolve o primeiro erro; a instância que falhou para.
    std::optional<std::string> advance(double gameSeconds, Host& host);
    std::optional<std::string> trigger(std::uint32_t instance, Host& host);
    std::optional<std::string> trigger(std::string_view object, Host& host);

    void save(nlohmann::json& out) const;
    void restore(const nlohmann::json& in);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace venn
