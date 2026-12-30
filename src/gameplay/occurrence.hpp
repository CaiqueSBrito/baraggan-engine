#pragma once

#include "../animation/gesture.hpp"
#include "mark.hpp"
#include "../audio/utterance.hpp"
#include <glm/vec3.hpp>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>
#include <string_view>

namespace venn {
struct CastMember {
    std::string_view id;  // No canal local e nos corpos caídos; a criatura usa o da ficha dela.
    const char* name;
    float height, radius;
    std::string_view npc; // Final do ID do NPC da planta que ele encarna; vazio: nenhum.
    float criticalHurt{};
    bool creature{};
};
enum class Difficulty : uint8_t { Easy, Normal, Hard, Extreme };          // s.difficulty 0..3 do Unity
enum class Cause : uint8_t { None, Creature, Shot, PlayerCollapse, Accident }; // P06Cause
enum class Physical : uint8_t { Healthy, Injured, Critical, Stabilized, Dead }; // P06Physical
struct Hit { glm::vec3 at{}; int victim = -1; Cause cause{}; bool piercing{}; }; // victim -1 = jogador
struct Actor {
    glm::vec3 feet{};
    float yaw{}, speed{}, talk{}, blink{}, hurt{};
    bool visible = true, alive = true;
    std::span<const Mark> marks; // Do dono do estado; duram até o próximo Actors::animate.
    Utterance mouth;
    std::optional<Grip> reach; // Ponto que a mão pega agora: a maçaneta da porta que ele abre.
    int door = -1; // Porta que ele abre agora; -1: nenhuma. Transitório, fora do save.
    std::string_view action; // Chave de `movimento.clipes`; vazia, anda ou fica parada pela velocidade. Transitório.
};
struct GameState {
    // A ficha pertence ao caso. O catálogo livre usa apenas os slots de animação.
    explicit GameState(size_t count) : actors(count), physical(count), support(count, -1) {}
    explicit GameState(std::span<const CastMember> cast) : GameState(cast.size()) { members = cast; }
    std::span<const CastMember> members;
    std::vector<Actor> actors;
    float elapsed{}, noise{}, feedback{};
    bool evacuated{}, expelled{}, rescued{}, critical{};
    bool damaged{}, breached{}; // Casa danificada pelo jogador, que perde parte do pagamento, e por criatura.
    int speaking = -1;
    Difficulty difficulty = Difficulty::Normal;
    std::array<Hit,8> hits{}; uint8_t hitCount{};
    std::vector<Physical> physical;
    std::vector<int8_t> support;
    int carried = -1;
    bool baneAway{};
    bool nodeExposed{}, creatureFled{};
    float distrust{}, grief{};
};
}
