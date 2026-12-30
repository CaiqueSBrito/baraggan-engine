#pragma once

#include "../world/lights.hpp"
#include "../world/origin_frame.hpp"
#include "../gameplay/mark.hpp"
#include "nodes/node.hpp"
#include "systems.hpp"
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
enum class PinType : std::uint8_t { Exec, Number, Bool, Text, Variable, Light, Asset, Npc, Lugar, Target };

enum class LightAction : std::uint8_t { Off, On, Toggle };

class Navigator;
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
    std::string movement; // Vazio: automático (Normal).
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
    // `cited`: regras com "auto": false que esta partida usa.
    Machine(const nlohmann::json& data, std::span<const std::string> lights, std::span<const std::string> cited = {});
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
    // Luzes que só um alvo escolhido na partida alcança: começam acesas, como as que ninguém controla.
    LightMask wired() const;
    std::span<const NpcState> npcs() const;
    // Translada a máquina para uma base nova: alvos, NPCs, rotas e valores guardados somam `d`.
    void translate(glm::vec3 d);

    // De dentro de um sistema que um nó chamou, só `lay` e `put` podem mudar a máquina; consultar pode sempre.

    // Põe o NPC onde o corpo dele está. Só marca o NPC como controlado se o quadril mudou de fato.
    void lay(std::string_view npc, glm::vec3 feet);
    // Leva o NPC a outro lugar: `lay` e o fim da caminhada em curso, sem npc.chegou. Falso se ele não está na máquina.
    bool put(std::string_view npc, glm::vec3 feet);

    // Onde parou o primeiro erro devolvido pelo último avanço ou gatilho: nó vazio se não for conhecido.
    struct Halt { std::string graph, node, object; };
    const Halt& lastHalt() const;

    // Daqui a `resume`, nada é chamado de dentro de um nó, de um sistema ou de um Host que a máquina chamou: ela recusa
    // com std::logic_error. De lá, avise por Systems::signals.

    // Avança um quadro (tempo do jogo) e devolve o primeiro erro; a instância que falhou para.
    // Erros de `emit`, `request` e `resume` saem no próximo avanço ou gatilho.
    std::optional<std::string> advance(double gameSeconds, Host& host);
    std::optional<std::string> trigger(std::uint32_t instance, Host& host);
    std::optional<std::string> trigger(std::string_view object, Host& host);

    // Entrega um fato já e diz se alguém o recebeu.
    bool emit(const Signal& signal, Host& host);
    // Entrega já o que os sistemas avisaram desde o último avanço, em vez de no próximo quadro.
    void hear(Host& host);
    // Oferece a ação às regras, da maior prioridade à menor, e diz se alguma ficou com ela.
    // `early`: só as acima de 100, que vêm antes do uso normal da casa; senão, só as outras.
    bool request(ActionId action, const Aim& aim, Host& host, bool early);
    // Alguma instância em pé ouve acao.pedida e pode querer esta ação. Falso: `request` não teria a quem oferecer.
    bool awaits(ActionId action, const Actions* actions) const;
    // Continua o nó que esperava, pela saída `exec` de número `exit`, com `out` nas saídas de valor dele.
    // Falso se o fio não espera mais por este bilhete.
    bool resume(const Ticket& ticket, std::size_t exit, Host& host, std::span<const Value> out = {});

    // Executa só se o bilhete ainda pertence ao fio. Uma causa recusa o nó sem seguir a saída de sucesso.
    bool complete(const Ticket& ticket, Host& host, const std::function<std::string_view()>& apply);

    // Número gravado no alvo de ID `id`; zero se não há nada.
    double property(std::string_view id, std::string_view name) const;
    double shared(std::string_view name) const; // O número ou o sim (1) da variável de partida; 0 se nenhuma regra a tem.
    bool in(const Target& target, std::string_view group, const Targets& targets) const;

    // Sem `targets`, os alvos guardados nos fios saem vazios.
    void save(nlohmann::json& out, const Targets* targets, const OriginFrame& origin) const;
    // Valida tudo antes de trocar. Nulo é a partida anterior aos blueprints: tudo começa do zero e as regras já iniciadas.
    void restore(const nlohmann::json& in, const OriginFrame& origin);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace venn
